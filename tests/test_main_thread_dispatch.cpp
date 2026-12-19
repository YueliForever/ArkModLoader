#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <utility>

#include "ark/core/json.hpp"
#include "ark_api.h"
#include "ark_input_pipeline_api.h"
#include "chart_service/live_catalog_service.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "host/kernel_modules.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/script_engine.hpp"
#include "host/typed_event_bus.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "lua_projection/lua_projection.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "net_service/net_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "host/reflect_host_port.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_runtime_config.hpp"
#include "ark/core/vfs.hpp"
#include "host/generated/ark_events.generated.hpp"
#include "ui_service/cocos_bridge.hpp"

namespace ark::tests {
namespace fs = std::filesystem;

void test_main_thread_dispatcher_concurrency_and_isolation() {
    using namespace ark::core;
    using namespace ark::runtime;

    // MainThreadDispatcher thread-safety, cancellation, re-entrancy & fault isolation
    {
        MainThreadDispatcher dispatcher(8);
        std::vector<int> trace;
        const uint64_t t1 = dispatcher.post([&]() {
            trace.push_back(1);
            // Re-entrant post during drain must NOT deadlock
            (void)dispatcher.post([&]() { trace.push_back(99); }, "mod.a");
        }, "mod.a");
        const uint64_t t2 = dispatcher.post([&]() { trace.push_back(2); }, "mod.b");
        const uint64_t t3 = dispatcher.post([&]() { throw std::runtime_error("boom"); }, "mod.a");
        const uint64_t t4 = dispatcher.post([&]() { trace.push_back(4); }, "mod.b");
        const uint64_t t5 = dispatcher.post([&]() { trace.push_back(5); }, "mod.c");
        ARK_CHECK(t1 != 0 && t2 != 0 && t3 != 0 && t4 != 0 && t5 != 0);
        ARK_CHECK(dispatcher.cancel(t5));
        ARK_CHECK(dispatcher.cancel_for_owner("mod.b") == 2); // cancels t2 & t4
        ARK_CHECK(dispatcher.pending_count() == 2);

        // Drain budget = 2 executes t1 (which posts 99) and t3 (throwing, caught)
        ARK_CHECK(dispatcher.drain(2) == 2);
        ARK_CHECK(trace.size() == 1 && trace[0] == 1);
        ARK_CHECK(dispatcher.pending_count() == 1); // re-entrant task 99 pending
        ARK_CHECK(dispatcher.drain(0) == 1);
        ARK_CHECK(trace.size() == 2 && trace[1] == 99);
        const auto st = dispatcher.stats();
        ARK_CHECK(st.executed_total == 3 && st.cancelled_total == 3 && st.exceptions_caught == 1);

        // Bounded queue drop + concurrent multi-thread producers
        MainThreadDispatcher small_q(4);
        ARK_CHECK(small_q.post([]() {}) != 0);
        ARK_CHECK(small_q.post([]() {}) != 0);
        ARK_CHECK(small_q.post([]() {}) != 0);
        ARK_CHECK(small_q.post([]() {}) != 0);
        ARK_CHECK(small_q.post([]() {}) == 0); // full -> dropped
        ARK_CHECK(small_q.stats().dropped_total == 1);
        small_q.clear();
        ARK_CHECK(small_q.pending_count() == 0);

        MainThreadDispatcher mt_q(256);
        std::atomic<int> counter{0};
        std::thread p1([&]() {
            for (int i = 0; i < 40; ++i) (void)mt_q.post([&]() { counter.fetch_add(1); }, "mt.1");
        });
        std::thread p2([&]() {
            for (int i = 0; i < 40; ++i) (void)mt_q.post([&]() { counter.fetch_add(1); }, "mt.2");
        });
        p1.join();
        p2.join();
        ARK_CHECK(mt_q.drain(0) == 80 && counter.load() == 80);

        MainThreadDispatcher reload_queue;
        std::vector<int> reload_trace;
        reload_queue.begin_mod_generation("mod.reload");
        ARK_CHECK(reload_queue.post([&] {
            ARK_CHECK(reload_queue.end_mod_generation("mod.reload") == 2);
            ARK_CHECK(reload_queue.post([&] { reload_trace.push_back(-1); }, "mod.reload") == 0);
            reload_queue.begin_mod_generation("mod.reload");
            ARK_CHECK(reload_queue.post([&] { reload_trace.push_back(2); }, "mod.reload") != 0);
        }, "mod.manager") != 0);
        ARK_CHECK(reload_queue.post([&] { reload_trace.push_back(-2); }, "mod.reload") != 0);
        ARK_CHECK(reload_queue.post([&] { reload_trace.push_back(-3); }, "mod.reload") != 0);
        ARK_CHECK(reload_queue.post([&] { reload_trace.push_back(1); }, "mod.other") != 0);
        ARK_CHECK(reload_queue.drain(0) == 2);
        ARK_CHECK(reload_trace == std::vector<int>({1}));
        ARK_CHECK(reload_queue.drain(0) == 1);
        ARK_CHECK(reload_trace == std::vector<int>({1, 2}));
        ARK_CHECK(reload_queue.stats().cancelled_total == 2);
    }
}

void test_main_thread_consolidation_and_cycle_breaking() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. MainThreadDispatcher::post_and_wait() cross-thread execution, timeout cancel & immediate clear wakeup
    {
        MainThreadDispatcher dispatcher;
        bool ran_unbound = false;
        std::string unbound_error;
        const auto unbound_task = [&](std::string*) { ran_unbound = true; return true; };
        ARK_CHECK(!dispatcher.post_and_wait(unbound_task, std::chrono::milliseconds(5), {}, &unbound_error));
        ARK_CHECK(!ran_unbound && unbound_error.find("not been bound") != std::string::npos);
        ARK_CHECK(dispatcher.pending_count() == 0);

        dispatcher.bind_current_thread_as_main();
        ARK_CHECK(dispatcher.post_and_wait(unbound_task) && ran_unbound);
        ARK_CHECK(dispatcher.pending_count() == 0);
        ARK_CHECK(dispatcher.has_main_thread());
        ARK_CHECK(dispatcher.is_main_thread());

        std::thread::id executed_on{};
        std::atomic<bool> worker_ok{false};
        std::thread worker([&]() {
            ARK_CHECK(!dispatcher.is_main_thread());
            std::string err;
            const bool ok = dispatcher.post_and_wait(
                [&](std::string*) {
                    executed_on = std::this_thread::get_id();
                    return true;
                },
                std::chrono::milliseconds(2000), "mod.sync", &err);
            worker_ok.store(ok, std::memory_order_release);
        });

        for (int i = 0; i < 100 && dispatcher.pending_count() == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(dispatcher.drain() == 1);
        worker.join();
        ARK_CHECK(worker_ok.load(std::memory_order_acquire));
        ARK_CHECK(executed_on == std::this_thread::get_id());

        // Timeout must cancel queued task rather than leaving stale work in queue
        std::atomic<bool> timeout_res{true};
        std::string timeout_err;
        std::thread t_timeout([&]() {
            timeout_res.store(dispatcher.post_and_wait(
                                  [](std::string*) { return true; },
                                  std::chrono::milliseconds(30), "mod.timeout", &timeout_err),
                              std::memory_order_release);
        });
        t_timeout.join();
        ARK_CHECK(!timeout_res.load(std::memory_order_acquire));
        ARK_CHECK(timeout_err.find("Timed out") != std::string::npos);
        ARK_CHECK(dispatcher.pending_count() == 0);

        // clear() must wake blocked post_and_wait immediately (<< 5000ms)
        const auto t0 = std::chrono::steady_clock::now();
        std::atomic<bool> clear_res{true};
        std::string clear_err;
        std::thread t_clear([&]() {
            clear_res.store(dispatcher.post_and_wait(
                                [](std::string*) { return true; },
                                std::chrono::milliseconds(5000), "mod.cleared", &clear_err),
                            std::memory_order_release);
        });
        for (int i = 0; i < 100 && dispatcher.pending_count() == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        dispatcher.clear();
        t_clear.join();
        const auto elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        ARK_CHECK(!clear_res.load(std::memory_order_acquire));
        ARK_CHECK(elapsed_ms < 2000);
    }

    // 2. PlatformBridgeService & NetService route async deliveries through ONE shared MainThreadDispatcher
    {
        files::ScopedTempDir workspace("ark_m7_4_dispatch_test");
        const auto& tmp = workspace.path();
        std::error_code ec;

        MainThreadDispatcher dispatcher;
        dispatcher.bind_current_thread_as_main();

        PlatformBridgeService pb((tmp / "store").string(), (tmp / "stage").string(), nullptr, &dispatcher);
        std::string dlg_text;
        bool dlg_called = false;
        const uint64_t req1 = pb.show_alert(
            "mod.alpha", "Title", "Body", "OK",
            [&](uint64_t, bool, const std::string& text) {
                dlg_called = true;
                dlg_text = text;
            });
        ARK_CHECK(req1 != 0);
        ARK_CHECK(!dlg_called); // Deferred to MainThreadDispatcher, not run inline!
        ARK_CHECK(dispatcher.pending_count() == 1);

        // Second request owned by mod.beta that gets cancelled on mod unload before drain
        bool beta_called = false;
        const uint64_t req2 = pb.show_alert(
            "mod.beta", "T2", "B2", "OK",
            [&](uint64_t, bool, const std::string&) { beta_called = true; });
        ARK_CHECK(req2 != 0);
        ARK_CHECK(dispatcher.pending_count() == 2);
        ARK_CHECK(dispatcher.cancel_for_owner("mod.beta") == 1);
        pb.unregister_mod("mod.beta");

        // NetService async transport + mock callback delivered strictly via shared MainThreadDispatcher
        const fs::path net_cfg = tmp / "net_endpoints.cfg";
        {
            std::ofstream ofs(net_cfg);
            ofs << "mod.alpha api https://community.example.org/api\n";
        }
        std::atomic<bool> transport_ran{false};
        NetService net(
            net_cfg.string(),
            [&](const std::string& url, const NetRequest&) -> NetResponse {
                transport_ran.store(true, std::memory_order_release);
                return NetResponse{200, "url=" + url, ""};
            },
            &dispatcher);

        std::thread::id net_cb_thread{};
        std::string net_body;
        std::string net_err;
        const uint64_t nid = net.submit(
            "mod.alpha", NetRequest{"api", "GET", "/ping", ""}, net_err,
            [&](uint64_t, const NetResponse& resp) {
                net_cb_thread = std::this_thread::get_id();
                net_body = resp.body;
            });
        ARK_CHECK(nid != 0);

        for (int i = 0; i < 100 && (!transport_ran.load(std::memory_order_acquire) || dispatcher.pending_count() < 2); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(net_body.empty()); // Worker thread never invokes callback off-thread!
        ARK_CHECK(dispatcher.drain() >= 2);
        ARK_CHECK(dlg_called && !dlg_text.empty());
        ARK_CHECK(!beta_called);
        ARK_CHECK(net_cb_thread == std::this_thread::get_id());
        ARK_CHECK(net_body == "url=https://community.example.org/api/ping");

        MainThreadDispatcher busy(1);
        NetService crowded_net(net_cfg.string(), [](const std::string&, const NetRequest&) {
            return NetResponse{202, "queued completion", ""};
        }, &busy);
        bool ran_filler = false;
        ARK_CHECK(busy.post([&] { ran_filler = true; }) != 0);
        unsigned completions = 0;
        ARK_CHECK(crowded_net.submit("mod.alpha", NetRequest{"api", "GET", "/busy", ""}, net_err,
            [&](uint64_t, const NetResponse& resp) {
                ARK_CHECK(busy.is_main_thread());
                ARK_CHECK(resp.status == 202 && resp.body == "queued completion");
                ++completions;
            }) != 0);
        for (int i = 0; i < 200 && busy.pending_count() < 2; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(busy.pending_count() == 2 && completions == 0);
        ARK_CHECK(busy.drain() == 1 && ran_filler && completions == 0);
        ARK_CHECK(busy.drain() == 1 && completions == 1);
        ARK_CHECK(busy.drain() == 0);

        crowded_net.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        ARK_CHECK(crowded_net.set_network_mode(ARK_NET_MODE_OFFLINE, net_err));
        const NetRequest cancel_mock{"api", "GET", "/cancel-busy", ""};
        ARK_CHECK(crowded_net.register_mock("mod.alpha", cancel_mock, NetResponse{200, "mock", ""}, net_err));
        ARK_CHECK(busy.post([] {}) != 0);
        const auto cancel_id = crowded_net.submit("mod.alpha", cancel_mock, net_err,
            [&](uint64_t, const NetResponse&) { ++completions; });
        ARK_CHECK(cancel_id != 0 && busy.pending_count() == 2);
        ARK_CHECK(crowded_net.cancel_request("mod.alpha", cancel_id));
        ARK_CHECK(busy.drain() == 1 && completions == 1);
        ARK_CHECK(busy.pending_count() == 0);

        // Lua ark.net.request(req, cb) also routes through MainThreadDispatcher!
        net.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        ARK_CHECK(net.set_network_mode(ARK_NET_MODE_OFFLINE, net_err));
        ARK_CHECK(net.register_mock("mod.lua_net", NetRequest{"api", "GET", "/hello", ""},
                                    NetResponse{201, "hi_lua", ""}, net_err));
        ark::tests::TestLuaBindings sb;
        sb.net = &net;
        sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
        ark::tests::TestLuaHost lua(std::move(sb));
        lua.set_mod_capabilities("mod.lua_net", ARK_CAP_NET_ROUTE);
        std::string lua_err;
        ARK_CHECK(lua.execute_script("mod.lua_net", 10, R"LUA(
            GOT_STATUS = 0
            GOT_BODY = ""
            local id, err = ark.net.request(
                { endpoint = "api", method = "GET", path = "/hello" },
                function(resp, rid)
                    assert(rid ~= nil and rid > 0)
                    GOT_STATUS = resp.status
                    GOT_BODY = resp.body
                end
            )
            assert(id ~= nil and err == nil)
            assert(GOT_STATUS == 0) -- Must wait for main thread drain
        )LUA", &lua_err));
        ARK_CHECK(dispatcher.drain() == 1);
        ARK_CHECK(lua.execute_script("mod.lua_net", 10, R"LUA(
            assert(GOT_STATUS == 201 and GOT_BODY == "hi_lua")
        )LUA", &lua_err));

        // LiveCatalogService cross-thread call routes via shared MainThreadDispatcher::post_and_wait()
        VirtualFileSystem vfs(nullptr);
        OnlineSyncIsolator iso;
        LiveCatalogService live_cat(&vfs, nullptr, nullptr, &iso, nullptr, &dispatcher);
        std::atomic<bool> cat_done{false};
        std::thread cat_worker([&]() {
            LivePackSpec pspec;
            pspec.owner_mod_id = "mod.alpha";
            pspec.pack_id = "m74_pack";
            pspec.pack_json = R"({"id":"m74_pack","name_localized":{"en":"M74"}})";
            std::string perr;
            (void)live_cat.hot_register_pack(pspec, &perr);
            cat_done.store(true, std::memory_order_release);
        });
        for (int i = 0; i < 100 && dispatcher.pending_count() == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(dispatcher.pending_count() == 1);
        ARK_CHECK(dispatcher.drain() == 1);
        cat_worker.join();
        ARK_CHECK(cat_done.load(std::memory_order_acquire));
        ARK_CHECK(live_cat.list_live_custom_pack_ids().size() == 1);

        // IpcBridgeService binds directly to shared MainThreadDispatcher (no separate drain needed)
        IpcBridgeService ipc(nullptr, &dispatcher);
        std::string ipc_err;
        ARK_CHECK(ipc.start_server(0, "mod.alpha", &ipc_err));
        ARK_CHECK(ipc.bound_port() > 0);
        ARK_CHECK(ipc.stop_server("mod.alpha"));

    }

    // 3. GameplayContext <-> IGameplayInputDelegate decoupling (no AdvancedInputService needed!)
    {
        class MockInputDelegate final : public IGameplayInputDelegate {
        public:
            int touch_begins = 0;
            void on_touch_begin(void*, int32_t, float, float) override { ++touch_begins; }
            bool has_dynamic_area(const void*) const override { return true; }
            bool evaluate_dynamic_area_for_note(const void*, int32_t, ArkDynamicAreaBounds& out) const override {
                out = {1, 1, {0, 0}, -100.0f, 100.0f, 0.0f, 300.0f};
                return true;
            }
            std::optional<std::pair<float, float>> arctap_span_for(const void*) const override {
                return std::pair<float, float>{0.0f, 150.0f};
            }
        };

        MockInputDelegate delegate;
        GameplayContext gctx;
        gctx.bind_input_delegate(&delegate);
        ARK_CHECK(IGameplayInputDelegate::authored_arctap_half_width(446.25f, 1.0f) == 302.0f);
        ARK_CHECK(delegate.has_dynamic_area(nullptr));
        MockInputDelegate replacement;
        gctx.bind_input_delegate(&replacement);
        ARK_CHECK(!gctx.unbind_input_delegate(delegate));
        ARK_CHECK(gctx.unbind_input_delegate(replacement));
        ARK_CHECK(!gctx.unbind_input_delegate(replacement));
        ARK_CHECK(gctx.set_blank_sandbox_state_callback(&delegate, [](bool) {}));
        ARK_CHECK(gctx.set_blank_sandbox_state_callback(&replacement, [](bool) {}));
        ARK_CHECK(!gctx.set_blank_sandbox_state_callback(&delegate, {}));
        ARK_CHECK(gctx.set_blank_sandbox_state_callback(&replacement, {}));
        ARK_CHECK(!gctx.set_blank_sandbox_state_callback(&replacement, {}));
    }

    // 4. HotReloadManager <-> IScriptEngine decoupling + ModuleRegistry::notify_mod_unload() reverse DAG teardown
    {
        class MockScriptEngine final : public IScriptEngine {
        public:
            int reset_calls = 0;
            std::vector<std::string> executed_mods;
            std::vector<std::string> unloaded_mods;
            ArkSandboxMode last_sandbox = ARK_SANDBOX_STANDARD;

            void set_sandbox_mode(ArkSandboxMode mode) override { last_sandbox = mode; }
            void set_mod_capabilities(std::string_view, uint32_t) override {}
            void reset_vm() override { ++reset_calls; }
            void remove_callbacks_for_mod(std::string_view mod_id) override {
                unloaded_mods.emplace_back(mod_id);
            }
            bool execute_file(std::string_view mod_id, int32_t, std::string_view, std::string*) override {
                executed_mods.emplace_back(mod_id);
                return true;
            }
        };

        class UnloadProbeModule final : public IRuntimeModule {
        public:
            UnloadProbeModule(std::string id, std::vector<std::string_view> deps, std::vector<std::string>* log)
                : id_(std::move(id)), deps_(std::move(deps)), log_(log) {}
            std::string_view id() const noexcept override { return id_; }
            std::vector<std::string_view> depends_on() const override { return deps_; }
            bool on_init(RuntimeContext& ctx) override {
                if (ctx.events) {
                    subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                        log_->push_back(id_ + ":" + std::string(ev.mod_id));
                    }, ctx.mod_unload_priority());
                }
                return true;
            }
            void shutdown() override { subs_.clear(); }
        private:
            EventSubscriptionScope subs_;
            std::string id_;
            std::vector<std::string_view> deps_;
            std::vector<std::string>* log_;
        };

        files::ScopedTempDir workspace("ark_m7_4_hotreload_decoupled");
        const auto& tmp = workspace.path();
        std::error_code ec;
        const fs::path mod_dir = tmp / "mods" / "demo.decoupled";
        fs::create_directories(mod_dir, ec);
        std::ofstream(mod_dir / "mod.json")
            << R"({"id":"demo.decoupled","name":"Decoupled","version":"1.0.0","entry_script":"main.lua"})";
        std::ofstream(mod_dir / "main.lua") << "-- stub\n";

        ModuleRegistry reg;
        std::vector<std::string> unload_log;
        ARK_CHECK(reg.register_module(std::make_unique<UnloadProbeModule>("base_svc", std::vector<std::string_view>{}, &unload_log)));
        ARK_CHECK(reg.register_module(std::make_unique<UnloadProbeModule>("top_svc", std::vector<std::string_view>{"base_svc"}, &unload_log)));
        RuntimeContext rctx{};
        ARK_CHECK(reg.start(rctx).ok);

        MainThreadDispatcher dispatcher;
        MockScriptEngine fake_engine;
        bool purged_vfs = false;

        HotReloadConfig hrc;
        hrc.mods_root_dir = (tmp / "mods").generic_string();
        hrc.state_file_path = (tmp / "mods_state.dat").generic_string();
        hrc.module_registry = &reg;
        hrc.main_thread = &dispatcher;
        hrc.script_engine = &fake_engine;
        hrc.purge_vfs_cache = [&]() { purged_vfs = true; };

        HotReloadManager mgr(std::move(hrc));
        const auto init = mgr.load_initial_mods();
        ARK_CHECK(init.loaded == 1);
        ARK_CHECK(fake_engine.reset_calls == 1);
        ARK_CHECK(fake_engine.executed_mods.size() == 1 && fake_engine.executed_mods[0] == "demo.decoupled");
        ARK_CHECK(purged_vfs);

        // Queue a pending main-thread task owned by demo.decoupled, then disable mod -> must cancel & reverse-teardown!
        (void)dispatcher.post([]() {}, "demo.decoupled");
        ARK_CHECK(dispatcher.pending_count() == 1);
        ARK_CHECK(mgr.set_mod_enabled("demo.decoupled", false));
        ARK_CHECK(dispatcher.pending_count() == 0);
        ARK_CHECK(fake_engine.unloaded_mods.size() == 1 && fake_engine.unloaded_mods[0] == "demo.decoupled");
        ARK_CHECK(unload_log.size() == 2);
        ARK_CHECK(unload_log[0] == "top_svc:demo.decoupled");
        ARK_CHECK(unload_log[1] == "base_svc:demo.decoupled");

    }
}

ARK_REGISTER_TEST(runtime_contracts, test_main_thread_dispatcher_concurrency_and_isolation);
ARK_REGISTER_TEST(runtime_contracts, test_main_thread_consolidation_and_cycle_breaking);

} // namespace ark::tests
