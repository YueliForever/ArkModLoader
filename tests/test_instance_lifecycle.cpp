#include <algorithm>
#include <latch>
#include <thread>
#include <stdexcept>

#include "mod_discovery/hot_reload_manager.hpp"
#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_runtime_config.hpp"

namespace ark::tests {
namespace {
using namespace core;
using namespace runtime;

struct Packages {
    files::ScopedTempDir root{"ark_retirement"};
    TestLuaHost lua{TestLuaBindings{}};
    std::vector<std::string> stopped;
    HotReloadConfig config;

    Packages() {
        config.mods_root_dir = (root / "mods").generic_string();
        config.state_file_path = (root / "mods_state.dat").generic_string();
        config.script_engine = &lua;
        config.on_mod_unload = [this](std::string_view id) { stopped.emplace_back(id); };
    }

    void add(const std::string& id, const std::string& fields = {}) {
        const auto dir = root / "mods" / id;
        files::write_text_file(dir / "mod.json", R"({"id":")" + id +
            R"(","version":"1.0.0","entry_script":"main.lua")" + fields + "}");
        files::write_text_file(dir / "main.lua", "value = 42");
    }
};

void test_reload_from_own_callback() {
    Packages mods;
    mods.add("demo.self");
    mods.add("demo.other");
    HotReloadManager manager(mods.config);
    ARK_CHECK(manager.load_initial_mods().loaded == 2);
    auto old = manager.activation_owner("demo.self", Backend::Lua);
    auto other = manager.activation_owner("demo.other", Backend::Lua);
    ARK_CHECK(old && other);
    std::string calls;
    ARK_CHECK(old->track(&mods, 1000, ResourceThread::Any, [&] {
        calls += 'd';
        old->revoke(); // Disconnecting an event source can reenter resource cleanup.
    }));
    ARK_CHECK(old->track(&mods, 100, ResourceThread::MainGl, [&] {
        calls += 'r';
        ARK_EXPECT(manager.activation_stage("demo.self") == InstanceStage::Releasing);
        ARK_EXPECT(manager.reload_all_mods().busy);
    }));
    {
        OwnerScope callback(old);
        ARK_CHECK(callback.entered());
        const auto result = manager.reload_mod("demo.self");
        ARK_CHECK(!result.ok && !old->active() && !old->drained());
        ARK_CHECK(manager.activation_stage("demo.self") == InstanceStage::Stopping);
        manager.poll_retirements();
        ARK_CHECK(calls == "d" && mods.stopped.empty() && mods.lua.mod_env_count() == 2);
        ARK_CHECK(!manager.reload_mod("demo.self").ok && other->active());
    }
    manager.poll_retirements();
    manager.poll_retirements();
    auto next = manager.activation_owner("demo.self", Backend::Lua);
    ARK_CHECK(next && next->active() && next->generation != old->generation);
    ARK_CHECK(manager.activation_owner("demo.other", Backend::Lua) == other);
    ARK_CHECK(calls == "dr" && mods.stopped == std::vector<std::string>{"demo.self"});
    OwnerScope delayed(old);
    ARK_CHECK(!delayed.entered() && manager.activation_stage("demo.self") == InstanceStage::Ready);
}

void test_retired_provider_during_rescan() {
    Packages mods;
    mods.add("demo.provider");
    HotReloadManager manager(mods.config);
    ARK_CHECK(manager.load_initial_mods().loaded == 1);
    {
        OwnerScope scope(manager.activation_owner("demo.provider", Backend::Lua));
        ARK_CHECK(scope.entered() && !manager.reload_mod("demo.provider").ok);
        files::write_text_file(mods.root / "mods" / "demo.provider" / "mod.json", "{");
    }
    manager.poll_retirements();
    ARK_CHECK(manager.activation_stage("demo.provider") == InstanceStage::Stopped);
    mods.add("demo.consumer", R"(,"dependencies":{"demo.provider":"1.0.0"})");
    const auto result = manager.reload_mod("demo.consumer");
    ARK_CHECK(!result.ok && !result.error.empty() && result.unaffected_ids.empty());
    ARK_CHECK(mods.lua.mod_env_count() == 0);
    mods.add("demo.provider");
    ARK_CHECK(manager.reload_mod("demo.provider").ok && mods.lua.mod_env_count() == 2);
}

void test_batch_disable_borrowed_consumer() {
    Packages mods;
    mods.add("demo.left");
    mods.add("demo.right");
    mods.add("demo.other");
    mods.add("demo.consumer", R"(,"native_entry":"libdemo.so","dependencies":{"demo.left":"1.0.0","demo.right":"1.0.0"})");
    int stops = 0;
    mods.config.load_native_mod = [](const ModManifest&, std::string&) { return true; };
    mods.config.shutdown_native_mod = [&](std::string_view id) {
        ++stops;
        return id == "demo.consumer";
    };
    HotReloadManager manager(mods.config);
    ARK_CHECK(manager.load_initial_mods().loaded == 4);
    auto native = manager.activation_owner("demo.consumer", Backend::Native);
    auto left = manager.activation_owner("demo.left", Backend::Lua);
    auto other = manager.activation_owner("demo.other", Backend::Lua);
    ARK_CHECK(native && left && other);
    ARK_CHECK(!manager.disable_mods({"demo.left", "ark.mod_manager"}));
    ARK_CHECK(left->active() && native->active());
    std::latch entered(1), release(1);
    std::jthread worker([&] {
        OwnerScope call(native);
        entered.count_down();
        release.wait();
    });
    entered.wait();
    std::string reason;
    ARK_EXPECT(!manager.disable_mods({"demo.left", "demo.right", "demo.left"}, &reason));
    ARK_EXPECT(!reason.empty() && !native->active() && !left->active() && other->active());
    ARK_EXPECT(mods.stopped.empty() && stops == 0 && mods.lua.mod_env_count() == 4);
    release.count_down();
    worker.join();
    manager.poll_retirements();
    ARK_CHECK(mods.stopped.size() == 3 && mods.stopped.front() == "demo.consumer" && stops == 1);
    ARK_CHECK(std::ranges::count(mods.stopped, "demo.left") == 1);
    ARK_CHECK(std::ranges::count(mods.stopped, "demo.right") == 1);
    ARK_CHECK(mods.lua.mod_env_count() == 1 && other->active());
    ARK_CHECK(manager.release_activations() && manager.release_activations());
    ARK_CHECK(!other->active() && stops == 1 && mods.lua.mod_env_count() == 0);
}

void test_native_retention_blocks_reactivation() {
    for (bool has_probe : {true, false}) {
        Packages mods;
        mods.add("demo.provider");
        mods.add("demo.native", R"(,"native_entry":"libdemo.so","dependencies":{"demo.provider":"1.0.0"})");
        int stops = 0;
        mods.config.load_native_mod = [](const ModManifest&, std::string&) { return true; };
        mods.config.shutdown_native_mod = [&](std::string_view) { ++stops; return false; };
        if (has_probe) mods.config.has_native_instance = [](const OwnerToken&) { return true; };
        HotReloadManager manager(mods.config);
        ARK_CHECK(manager.load_initial_mods().loaded == 2);
        auto provider = manager.activation_owner("demo.provider", Backend::Lua);
        ARK_CHECK(provider && !manager.release_activations());
        ARK_CHECK(!manager.release_activations() && !provider->active() && stops == 1);
        ARK_CHECK(manager.reload_all_mods().busy && mods.lua.mod_env_count() == 2);
        const auto states = manager.list_mods();
        auto it = std::ranges::find(states, "demo.native", &ModRuntimeState::id);
        ARK_CHECK(it != states.end() && it->requires_restart && !it->loaded && !it->last_error.empty());
    }
}

void test_cleanup_failure_prevents_reuse() {
    Packages mods;
    mods.add("demo.fault");
    HotReloadManager manager(mods.config);
    ARK_CHECK(manager.load_initial_mods().loaded == 1);
    auto owner = manager.activation_owner("demo.fault", Backend::Lua);
    int releases = 0;
    ARK_CHECK(owner && owner->track(&mods, 100, ResourceThread::Any, [&] {
        ++releases;
        throw std::runtime_error("release failed");
    }));
    const auto result = manager.reload_mod("demo.fault");
    ARK_CHECK(!result.ok && result.requires_restart && !result.error.empty());
    ARK_CHECK(manager.reload_all_mods().loaded == 0);
    const auto states = manager.list_mods();
    ARK_CHECK(states.size() == 1 && states[0].cleanup_failures == 1 && states[0].requires_restart);
    ARK_CHECK(!owner->active() && releases == 1 && mods.lua.mod_env_count() == 0);
}

void test_shutdown_during_assembly_and_first_frame() {
    files::ScopedTempDir root("ark_boot_stop");
    RuntimeHost host;
    auto config = make_test_runtime_config(root);
    config.register_extensions = [&](ModuleRegistry&, std::string&) {
        host.shutdown();
        ARK_EXPECT(!host.stopped() && host.main_thread());
        return true;
    };
    const auto result = host.start(std::move(config));
    ARK_CHECK(!result.healthy && !result.error.empty() && host.stopped() && !host.main_thread());
    (void)host.start(make_test_runtime_config(root));
    ARK_CHECK(host.is_started());
    {
        MainThreadDispatcher::Activity worker(host.main_thread());
        auto ticket = host.main_thread()->accept_request({}, "write", std::chrono::milliseconds(20));
        ARK_CHECK(ticket.commit() && ticket.await_confirmation());
        host.shutdown();
        ARK_CHECK(!host.stopped() && !host.main_thread()->accepting());
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        host.shutdown();
        ARK_CHECK(!host.stopped() && ticket.phase() == RequestPhase::Unconfirmed);
        ARK_CHECK(!ticket.finish(RequestPhase::Succeeded));
    }
    std::jthread first_frame([&] { host.handle_director_frame(0.01f); });
    first_frame.join();
    ARK_CHECK(host.stopped() && !host.main_thread());
}

void test_host_shutdown_while_dispatching() {
    files::ScopedTempDir root("ark_frame_stop");
    RuntimeHost host;
    (void)host.start(make_test_runtime_config(root));
    ARK_CHECK(host.is_started() && host.main_thread());
    auto* queue = host.main_thread();
    bool invoked = false;
    {
        MainThreadDispatcher::Activity active(queue);
        ARK_CHECK(queue->post([&] {
            host.shutdown();
            invoked = true;
            ARK_EXPECT(!host.stopped() && !queue->accepting() && !queue->post([] {}));
        }));
        host.handle_director_frame(0.01f);
        ARK_CHECK(invoked && !host.stopped() && host.main_thread() == queue);
    }
    host.handle_director_frame(0.01f);
    ARK_CHECK(host.stopped() && !host.main_thread());
    host.shutdown();
    (void)host.start(make_test_runtime_config(root));
    ARK_CHECK(host.is_started() && host.main_thread()->accepting());
}

} // namespace
ARK_REGISTER_TEST(lifecycle, test_reload_from_own_callback);
ARK_REGISTER_TEST(lifecycle, test_retired_provider_during_rescan);
ARK_REGISTER_TEST(lifecycle, test_batch_disable_borrowed_consumer);
ARK_REGISTER_TEST(lifecycle, test_native_retention_blocks_reactivation);
ARK_REGISTER_TEST(lifecycle, test_host_shutdown_while_dispatching);
ARK_REGISTER_TEST(lifecycle, test_shutdown_during_assembly_and_first_frame);
ARK_REGISTER_TEST(lifecycle, test_cleanup_failure_prevents_reuse);
} // namespace ark::tests
