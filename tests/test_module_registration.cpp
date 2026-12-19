#include <algorithm>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <utility>

#include "ark/core/loader.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark_api.h"
#include "ark_sdk.hpp"
#include "ark_runtime_services_api.h"
#include "gameplay_service/gameplay_c_abi_bridge.hpp"
#include "host/kernel_modules.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/runtime_services_port.hpp"
#include "host/script_debug_port.hpp"
#include "host/service_locator.hpp"
#include "host/typed_event_bus.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "host/registry_port.hpp"
#include "host/reflect_host_port.hpp"
#include "c_abi_bridge/runtime_services_facade.hpp"
#include "registry_service/registry_service.hpp"
#include "safety_service/crash_guard.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_assert.hpp"
#include "support/test_dso.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_runtime_config.hpp"
#include "ui_service/settings_ui_injector.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "host/generated/ark_events.generated.hpp"

namespace ark::tests {
namespace fs = std::filesystem;

namespace {
struct ProbeService {
    int magic = 801;
};

class CustomProbeModule final : public runtime::IRuntimeModule {
public:
    std::string_view id() const noexcept override { return "custom_probe"; }
    std::vector<std::string_view> depends_on() const override { return {"registry"}; }

    bool on_init(runtime::RuntimeContext& ctx) override {
        probe_ = std::make_unique<ProbeService>();
        ctx.publish->provide_service(probe_.get());
        ctx.publish->set_flag("custom_probe_flag", true);
        return true;
    }

    std::vector<std::string> provided_capabilities() const override {
        return {"custom_probe_cap"};
    }

private:
    std::unique_ptr<ProbeService> probe_;
};
} // namespace

void test_module_registry_dag_and_lifecycle() {
    using namespace ark::core;
    using namespace ark::runtime;

    // ModuleRegistry DAG orchestration
    {
        struct EventLog {
            std::vector<std::string> events;
        };

        class TestModule final : public IRuntimeModule {
        public:
            TestModule(std::string id,
                       std::vector<std::string> deps,
                       EventLog* log,
                       bool safe_req = false,
                       bool fail_init = false,
                       bool fail_hook = false,
                       std::vector<std::string> caps = {})
                : id_(std::move(id)),
                  deps_storage_(std::move(deps)),
                  log_(log),
                  safe_req_(safe_req),
                  fail_init_(fail_init),
                  fail_hook_(fail_hook),
                  caps_(std::move(caps)) {}

            std::string_view id() const noexcept override { return id_; }
            std::vector<std::string_view> depends_on() const override {
                std::vector<std::string_view> out;
                out.reserve(deps_storage_.size());
                for (const auto& d : deps_storage_) out.push_back(d);
                return out;
            }
            bool required_in_safe_mode() const noexcept override { return safe_req_; }
            bool on_init(RuntimeContext& ctx) override {
                log_->events.push_back("init:" + id_);
                if (!fail_init_ && ctx.events) {
                    subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                        log_->events.push_back("sb:" + id_ + ":" + std::to_string(static_cast<int>(ev.mode)));
                    }, event_priority::kSandboxModule);
                    subs_.subscribe<NetworkModeChangedEvent>(*ctx.events, [this](const NetworkModeChangedEvent& ev) {
                        log_->events.push_back("net:" + id_ + ":" + std::to_string(static_cast<int>(ev.mode)));
                    });
                    subs_.subscribe<FrameTickEvent>(*ctx.events, [this](const FrameTickEvent&) {
                        log_->events.push_back("tick:" + id_);
                    }, event_priority::kFrameModule);
                    subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                        log_->events.push_back("unload:" + id_ + ":" + std::string(ev.mod_id));
                    }, ctx.mod_unload_priority());
                }
                return !fail_init_;
            }
            bool install_hooks(RuntimeContext&) override {
                log_->events.push_back("hook:" + id_);
                return !fail_hook_;
            }
            void on_gl_ready(RuntimeContext&) override { log_->events.push_back("gl:" + id_); }
            void shutdown() override {
                subs_.clear();
                log_->events.push_back("shutdown:" + id_);
            }
            std::vector<std::string> provided_capabilities() const override { return caps_; }

        private:
            EventSubscriptionScope subs_;
            std::string id_;
            std::vector<std::string> deps_storage_;
            EventLog* log_;
            bool safe_req_;
            bool fail_init_;
            bool fail_hook_;
            std::vector<std::string> caps_;
        };

        // Diamond DAG: leaf D depends on B & C; B & C depend on A (registered out of order)
        EventLog log;
        ModuleRegistry reg;
        std::string err;
        ARK_CHECK(!reg.register_module(nullptr, &err));
        ARK_CHECK(reg.register_module(std::make_unique<TestModule>("D", std::vector<std::string>{"B", "C"}, &log, false, false, false, std::vector<std::string>{"cap_d", "cap_shared"}), &err));
        ARK_CHECK(reg.register_module(std::make_unique<TestModule>("B", std::vector<std::string>{"A"}, &log, true, false, false, std::vector<std::string>{"cap_b"}), &err));
        ARK_CHECK(reg.register_module(std::make_unique<TestModule>("C", std::vector<std::string>{"A"}, &log, false, false, true, std::vector<std::string>{"cap_shared"}), &err));
        ARK_CHECK(reg.register_module(std::make_unique<TestModule>("A", std::vector<std::string>{}, &log, true, false, false, std::vector<std::string>{"cap_a"}), &err));
        ARK_CHECK(!reg.register_module(std::make_unique<TestModule>("A", std::vector<std::string>{}, &log), &err)); // Duplicate rejected

        RuntimeContext ctx{};
        ctx.platform = "host-test";
        const auto st = reg.start(ctx);
        ARK_CHECK(st.ok && st.initialized == 4 && st.hooks_installed == 3 && st.failed_hooks.size() == 1);
        ARK_CHECK(st.failed_hooks[0] == "C");
        ARK_CHECK(st.startup_order.size() == 4 && st.startup_order[0] == "A" &&
                  st.startup_order[1] == "B" && st.startup_order[2] == "C" && st.startup_order[3] == "D");
        ARK_CHECK(reg.find("B") != nullptr && reg.find("missing") == nullptr);
        ARK_CHECK(!reg.register_module(std::make_unique<TestModule>("E", std::vector<std::string>{}, &log), &err));

        ARK_CHECK(reg.collect_capabilities().empty());
        reg.notify_runtime_ready(ctx);
        const auto caps = reg.collect_capabilities();
        ARK_CHECK(caps.size() == 4); // cap_a, cap_b, cap_shared (deduped), cap_d

        log.events.clear();
        reg.notify_gl_ready(ctx);
        reg.notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
        reg.notify_network_mode_changed(ARK_NET_MODE_COMMUNITY);
        reg.notify_mod_unload("demo.mod");
        reg.shutdown();

        // Forward order for gl/sandbox/net, strict REVERSE order for mod_unload & shutdown!
        ARK_CHECK(log.events.size() == 20);
        ARK_CHECK(log.events[0] == "gl:A" && log.events[3] == "gl:D");
        ARK_CHECK(log.events[4] == "sb:A:1" && log.events[7] == "sb:D:1");
        ARK_CHECK(log.events[8] == "net:A:1" && log.events[11] == "net:D:1");
        ARK_CHECK(log.events[12] == "unload:D:demo.mod" && log.events[15] == "unload:A:demo.mod");
        ARK_CHECK(log.events[16] == "shutdown:D" && log.events[19] == "shutdown:A");

        // Safe Mode skips non-required modules' install_hooks()
        EventLog safe_log;
        ModuleRegistry safe_reg;
        ARK_CHECK(safe_reg.register_module(std::make_unique<TestModule>("core", std::vector<std::string>{}, &safe_log, true)));
        ARK_CHECK(safe_reg.register_module(std::make_unique<TestModule>("extra", std::vector<std::string>{"core"}, &safe_log, false)));
        RuntimeContext safe_ctx{};
        safe_ctx.safe_mode = true;
        const auto sst = safe_reg.start(safe_ctx);
        ARK_CHECK(sst.ok && sst.initialized == 2 && sst.hooks_installed == 1 && sst.skipped_safe_mode == 1);

        // Roll back the failing module itself before its initialized providers.
        EventLog rb_log;
        ModuleRegistry rb_reg;
        ARK_CHECK(rb_reg.register_module(std::make_unique<TestModule>("m1", std::vector<std::string>{}, &rb_log)));
        ARK_CHECK(rb_reg.register_module(std::make_unique<TestModule>("m2", std::vector<std::string>{"m1"}, &rb_log)));
        ARK_CHECK(rb_reg.register_module(std::make_unique<TestModule>("m3", std::vector<std::string>{"m2"}, &rb_log, false, true)));
        RuntimeContext rb_ctx{};
        const auto rbst = rb_reg.start(rb_ctx);
        ARK_CHECK(!rbst.ok && !rb_reg.is_started());
        ARK_CHECK((rb_log.events == std::vector<std::string>{
            "init:m1", "init:m2", "init:m3", "shutdown:m3", "shutdown:m2", "shutdown:m1"}));

        // Cycle & missing dependency detection
        EventLog err_log;
        ModuleRegistry cyc_reg;
        ARK_CHECK(cyc_reg.register_module(std::make_unique<TestModule>("x", std::vector<std::string>{"y"}, &err_log)));
        ARK_CHECK(cyc_reg.register_module(std::make_unique<TestModule>("y", std::vector<std::string>{"x"}, &err_log)));
        std::vector<std::string_view> order;
        ARK_CHECK(!cyc_reg.resolve_order(order, &err) && err.find("cycle") != std::string::npos);

        ModuleRegistry miss_reg;
        ARK_CHECK(miss_reg.register_module(std::make_unique<TestModule>("orphan", std::vector<std::string>{"ghost"}, &err_log)));
        ARK_CHECK(!miss_reg.resolve_order(order, &err) && err.find("missing") != std::string::npos);
    }
}

void test_independent_kernel_modules_and_unified_locator() {
    using namespace ark::runtime;

    files::ScopedTempDir workspace("ark_m8_1_modules");
    const auto& tmp = workspace.path();

    // 1. Unified ServiceLocator shares services & flags across ModuleRegistry and LuaScriptHost
    //    AND adding a custom kernel module requires zero changes to RuntimeHost.
    auto cfg = make_test_runtime_config(tmp, {
        .with_extensions = true,
#ifdef ARK_EXT_REPLAY_PLUGIN_PATH
        .open_extension_dsos = true,
#endif
        .writable_vtable_hooks = false,
    });
    cfg.register_kernel_modules = [](ModuleRegistry& reg, std::string& err) {
        return register_default_kernel_modules(reg, err) &&
               reg.register_module(std::make_unique<CustomProbeModule>(), &err);
    };

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty());
    ARK_CHECK(host.is_started());

    // Default kernel modules + 1 custom_probe (0 in-process extensions)
    ARK_CHECK(host.module_registry().module_count() == manifests::kKernelModuleCount + 1u);
    ARK_CHECK(host.module_registry().find("note_pipeline") != nullptr);
    ARK_CHECK(host.module_registry().find("c_abi_bridge") != nullptr);
    ARK_CHECK(host.module_registry().find("custom_probe") != nullptr);

    // Single ServiceLocator: service published once in on_init() is visible to BOTH RuntimeHost
    // AND LuaScriptHost without duplicate reg.provide_service()!
    auto* probe_from_registry = host.service<ProbeService>();
    auto* probe_from_lua = host.lua_host()->service<ProbeService>();
    ARK_CHECK(probe_from_registry != nullptr);
    ARK_CHECK(probe_from_registry == probe_from_lua);
    ARK_CHECK(probe_from_lua->magic == 801);
    ARK_CHECK(&host.module_registry().services() == &host.lua_host()->services());
    ARK_CHECK(host.lua_host()->flag("custom_probe_flag"));
    ARK_CHECK(!host.lua_host()->flag("nonexistent_flag"));

    // Custom module capability automatically propagated into HostProfile via RegistryModule::on_runtime_ready()
    ARK_CHECK(host.registry_service() != nullptr);
    const auto& caps = host.registry_service()->host_profile().supported_capabilities;
    bool found_probe_cap = false;
    for (const auto& c : caps) {
        if (c == "custom_probe_cap") found_probe_cap = true;
    }
    ARK_CHECK(found_probe_cap);

    // Lua runtime sees all self-registered namespaces & metadata cleanly
    std::string lua_err;
    const bool lua_ok = host.lua_host()->execute_script("test.m8_1", 0, R"LUA(
        local meta = ark.registry.api_metadata()
        assert(type(meta) == "table" and #meta >= 660, "expected >= 660 Lua bindings")
        local hp = ark.registry.host_profile()
        assert(hp.platform == "host-test")
    )LUA", &lua_err);
    if (!lua_ok) std::cerr << lua_err << "\n";
    ARK_CHECK(lua_ok);

    host.shutdown();
    ARK_CHECK(!host.is_started());
    ARK_CHECK(host.service<ProbeService>() == nullptr);
}

void test_host_registration_lifetimes() {
    using namespace ark::runtime;

    // Inspect teardown before ModuleRegistry clears the locator and event bus.
    // The dependency order keeps providers alive while the probe checks them.
    struct Observations {
        bool fail_ready = false;
        bool assembled = false;
        bool detached = false;
        size_t frame_listeners = 0;
        size_t sandbox_listeners = 0;
        std::function<ArkSandboxMode()> read_mode;
    };

    class BindingProbe final : public IRuntimeModule {
    public:
        BindingProbe(RuntimeHost& host, Observations& seen) : host_(host), seen_(seen) {}
        std::string_view id() const noexcept override { return "registration_probe"; }
        uint8_t boot_phase() const noexcept override { return 2; }
        std::vector<std::string_view> depends_on() const override {
            return {"c_abi_bridge", "platform_bridge", "native_menu"};
        }

        bool on_init(RuntimeContext& ctx) override {
            settings_ = host_.service<SettingsUiInjector>();
            facade_ = dynamic_cast<RuntimeServicesFacade*>(host_.service<IRuntimeServicesRegistryPort>());
            if (!settings_ || !facade_ || !ctx.events || settings_->has_file_pick_handler()) return false;
            settings_->set_text_input_handler([](const auto&, const auto&, const auto&, auto) {});
            events_ = ctx.events;
            return true;
        }

        void on_runtime_ready(RuntimeContext& ctx) override {
            seen_.read_mode = ctx.effective_sandbox_mode;
            seen_.frame_listeners = events_->subscriber_count<FrameTickEvent>();
            seen_.sandbox_listeners = events_->subscriber_count<SandboxChangedEvent>();
            const auto& ops = facade_->manager_ops();
            ArkCrashStatusSnapshot status{};
            seen_.assembled = ops.ctx && ops.get_crash_status && ops.get_crash_status(ops.ctx, &status) &&
                status.struct_size == sizeof(status) && settings_->has_text_input_handler() &&
                settings_->has_file_pick_handler() && host_.service<WasmHostService>() &&
                host_.service<LuaScriptHost>() == host_.lua_host() &&
                host_.service<HotReloadManager>() == host_.hot_reload() &&
                host_.service<CrashGuard>() == host_.crash_guard() &&
                host_.service<IScriptDebugPort>() && host_.service<IReflectHostPort>() &&
                host_.loader()->native_lua_bridge() && host_.loader()->native_event_bridge();
            if (seen_.fail_ready) throw std::runtime_error("registration rollback probe");
        }

        void shutdown() override {
            if (!seen_.assembled) return;
            seen_.detached = settings_->has_text_input_handler() && !settings_->has_file_pick_handler() &&
                !facade_->manager_ops().ctx && !facade_->manager_ops().reload_all &&
                !host_.service<WasmHostService>() && !host_.service<HotReloadManager>() &&
                !host_.service<CrashGuard>() && !host_.service<LuaScriptHost>() &&
                !host_.service<IScriptDebugPort>() && !host_.service<IReflectHostPort>() &&
                !host_.loader()->native_lua_bridge() && !host_.loader()->native_event_bridge() &&
                events_->subscriber_count<FrameTickEvent>() < seen_.frame_listeners &&
                events_->subscriber_count<SandboxChangedEvent>() < seen_.sandbox_listeners;
        }

    private:
        RuntimeHost& host_;
        Observations& seen_;
        SettingsUiInjector* settings_ = nullptr;
        RuntimeServicesFacade* facade_ = nullptr;
        TypedEventBus* events_ = nullptr;
    };

    files::ScopedTempDir workspace("ark_host_registrations");
    const auto& root = workspace.path();
    Observations seen;
    RuntimeHost host;
    for (int pass = 0; pass < 3; ++pass) {
        seen = {};
        seen.fail_ready = pass == 0;
        auto cfg = make_test_runtime_config(root / std::to_string(pass));
        cfg.register_extensions = [&](ModuleRegistry& registry, std::string& error) {
            return registry.register_module(std::make_unique<BindingProbe>(host, seen), &error);
        };
        const auto boot = host.start(std::move(cfg));
        ARK_CHECK(seen.assembled && seen.read_mode);
        if (seen.fail_ready) {
            ARK_CHECK(!boot.healthy && !host.is_started());
            ARK_CHECK(boot.error.find("registration rollback probe") != std::string::npos);
        } else {
            ARK_CHECK(boot.error.empty() && host.is_started());
            ARK_CHECK(seen.read_mode() == host.hot_reload()->effective_sandbox_mode());
            host.notify_external_archive_dropped("pending.amod");
            ARK_CHECK(host.main_thread()->pending_count() > 0);
            host.shutdown();
        }
        ARK_CHECK(seen.detached);
        ARK_CHECK(seen.read_mode() == ARK_SANDBOX_STANDARD);
        ARK_CHECK(host.module_registry().events().total_subscriptions() == 0);
        ARK_CHECK(!host.main_thread() && !host.lua_host() && !host.hot_reload() && !host.crash_guard());
        ARK_CHECK(host.loader() && core::ArkLoader::active_instance() != host.loader());
        ARK_CHECK(!host.loader()->profile_source() && !host.binding_profile());
        ARK_CHECK(!host.loader()->native_lua_bridge() && !host.loader()->native_event_bridge());
        ArkModApiExport removed{};
        ARK_CHECK(!host.loader()->mod_bus().import_native_api("ark", "shadow_vtable", 0, &removed));
        ARK_CHECK(!host.execute_escape_hatch_action(EscapeHatchAction::SafeModeRestart).ok);
        host.notify_external_archive_dropped("late.amod");
        host.shutdown();
    }
}

void test_di_convergence_and_multi_instance_isolation() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Stack-safe ServiceInstanceSlot<T>::Guard supports LIFO nesting, FIFO out-of-order, and moves
    {
        struct DummySlotTarget {
            int id = 0;
        };
        DummySlotTarget a{1}, b{2}, c{3};
        ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == nullptr);

        // LIFO nested restoration
        {
            ServiceInstanceSlot<DummySlotTarget>::Guard ga(&a);
            ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == &a);
            {
                ServiceInstanceSlot<DummySlotTarget>::Guard gb(&b);
                ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == &b);
                // Move-construct while active keeps slot bound and cleanly restores `a` on destruction
                ServiceInstanceSlot<DummySlotTarget>::Guard gb_moved(std::move(gb));
                ARK_CHECK(!gb.active() && gb_moved.active());
                ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == &b);
            }
            ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == &a);
        }
        ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == nullptr);

        // FIFO out-of-order destruction (middle & head unlinked without dangling pointer restoration)
        {
            ServiceInstanceSlot<DummySlotTarget>::Guard ga(&a);
            ServiceInstanceSlot<DummySlotTarget>::Guard gb(&b);
            ServiceInstanceSlot<DummySlotTarget>::Guard gc(&c);
            ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == &c);
            gb.reset();
            ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == &c);
            ga.reset();
            ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == &c);
            gc.reset();
            ARK_CHECK(ServiceInstanceSlot<DummySlotTarget>::get() == nullptr);
        }
    }

    // 2. Concurrent multi-instance RuntimeHost isolation & automatic C-ABI slot restoration
    files::ScopedTempDir workspace("ark_m11_5_multi_host");
    const auto& tmp = workspace.path();
    std::error_code ec;

    auto make_cfg = [&](const fs::path& sub) {
        fs::create_directories(sub / "mods", ec);
        fs::create_directories(sub / "cache", ec);
        fs::create_directories(sub / "logs", ec);
        return make_test_runtime_config(sub, {.with_mock_node_ops = false});
    };

    ARK_CHECK(RuntimeHost::active_instance() == nullptr);
    ARK_CHECK(ArkLoader::active_instance() == nullptr);
    ARK_CHECK(GameplayCAbiBridge::active_instance() == nullptr);

    RuntimeHost host_a;
    const auto sum_a = host_a.start(make_cfg(tmp / "host_a"));
    ARK_CHECK(sum_a.error.empty() && host_a.is_started());
    ARK_CHECK(RuntimeHost::active_instance() == &host_a);
    ARK_CHECK(ArkLoader::active_instance() == host_a.loader());
    ARK_CHECK(GameplayCAbiBridge::active_instance() == host_a.gameplay_c_abi_bridge());

    const auto* rs_a = ark::sdk::import_api<ArkRuntimeServicesAPI>(
        &host_a.loader()->host_api(),
        ARK_RUNTIME_SERVICES_API_MOD_ID,
        ARK_RUNTIME_SERVICES_API_NAME,
        ARK_RUNTIME_SERVICES_API_VERSION);
    ARK_CHECK(rs_a != nullptr && rs_a->storage_set_string && rs_a->storage_get_string);
    ARK_CHECK(rs_a->storage_set_string("m115.iso", "owner", "host_a"));

    // Start nested Host B while Host A remains live
    {
        RuntimeHost host_b;
        const auto sum_b = host_b.start(make_cfg(tmp / "host_b"));
        ARK_CHECK(sum_b.error.empty() && host_b.is_started());
        ARK_CHECK(RuntimeHost::active_instance() == &host_b);
        ARK_CHECK(ArkLoader::active_instance() == host_b.loader());
        ARK_CHECK(GameplayCAbiBridge::active_instance() == host_b.gameplay_c_abi_bridge());

        const auto* rs_b = ark::sdk::import_api<ArkRuntimeServicesAPI>(
            &host_b.loader()->host_api(),
            ARK_RUNTIME_SERVICES_API_MOD_ID,
            ARK_RUNTIME_SERVICES_API_NAME,
            ARK_RUNTIME_SERVICES_API_VERSION);
        ARK_CHECK(rs_b != nullptr);
        ARK_CHECK(rs_b->storage_set_string("m115.iso", "owner", "host_b"));

        char buf[32]{};
        ARK_CHECK(rs_b->storage_get_string("m115.iso", "owner", buf, sizeof(buf), nullptr));
        ARK_CHECK(std::string_view(buf) == "host_b");

        // Host A's internal storage service was completely untouched by Host B
        auto* storage_a = host_a.module_registry().service<IModStoragePort>();
        ARK_CHECK(storage_a != nullptr);
        const auto val_a = storage_a->get_string("m115.iso", "owner");
        ARK_CHECK(val_a.has_value() && *val_a == "host_a");

        host_b.shutdown();
    }

    // After Host B shuts down, ALL active C-ABI slots cleanly restore to Host A!
    ARK_CHECK(RuntimeHost::active_instance() == &host_a);
    ARK_CHECK(ArkLoader::active_instance() == host_a.loader());
    ARK_CHECK(GameplayCAbiBridge::active_instance() == host_a.gameplay_c_abi_bridge());
    {
        char buf[32]{};
        ARK_CHECK(rs_a->storage_get_string("m115.iso", "owner", buf, sizeof(buf), nullptr));
        ARK_CHECK(std::string_view(buf) == "host_a");
    }

    host_a.shutdown();
    ARK_CHECK(RuntimeHost::active_instance() == nullptr);
    ARK_CHECK(ArkLoader::active_instance() == nullptr);
    ARK_CHECK(GameplayCAbiBridge::active_instance() == nullptr);

    // 3. Sequential re-instantiation starts completely clean with zero stale slot contamination
    {
        RuntimeHost host_c;
        const auto sum_c = host_c.start(make_cfg(tmp / "host_c"));
        ARK_CHECK(sum_c.error.empty() && host_c.is_started());
        ARK_CHECK(RuntimeHost::active_instance() == &host_c);
        const auto* rs_c = ark::sdk::import_api<ArkRuntimeServicesAPI>(
            &host_c.loader()->host_api(),
            ARK_RUNTIME_SERVICES_API_MOD_ID,
            ARK_RUNTIME_SERVICES_API_NAME,
            ARK_RUNTIME_SERVICES_API_VERSION);
        ARK_CHECK(rs_c != nullptr);
        char buf[32]{};
        ARK_CHECK(!rs_c->storage_get_string("m115.iso", "owner", buf, sizeof(buf), nullptr));
        host_c.shutdown();
    }
    ARK_CHECK(RuntimeHost::active_instance() == nullptr);
    ARK_CHECK(ArkLoader::active_instance() == nullptr);

}

ARK_REGISTER_TEST(runtime_contracts, test_module_registry_dag_and_lifecycle);
ARK_REGISTER_TEST(runtime_contracts, test_independent_kernel_modules_and_unified_locator);
ARK_REGISTER_TEST(runtime_contracts, test_host_registration_lifetimes);
ARK_REGISTER_TEST(runtime_contracts, test_di_convergence_and_multi_instance_isolation);

} // namespace ark::tests
