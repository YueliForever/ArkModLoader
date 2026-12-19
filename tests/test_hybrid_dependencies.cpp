#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <utility>

#include "ark/core/json.hpp"
#include "ark/core/loader.hpp"
#include "ark_api.h"
#include "ark_host_lifecycle_api.h"
#include "gameplay_service/gameplay_c_abi_bridge.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "host/c_abi_event_projection.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/runtime_host.hpp"
#include "host/typed_event_bus.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "net_service/net_service.hpp"
#include "safety_service/crash_guard.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_runtime_config.hpp"
#include "ark/core/vfs.hpp"
#include "host/generated/ark_events.generated.hpp"

namespace ark::tests {
namespace fs = std::filesystem;

void test_hybrid_refresh_preserves_resident_provider() {
    using namespace ark::core;
    using namespace ark::runtime;
    files::ScopedTempDir root("ark_hybrid_refresh");
    const auto mod = root / "mods/demo.hybrid";
    files::write_text_file(mod / "mod.json", R"({
        "manifest_version":3,"id":"demo.hybrid","version":"1.0.0","loader_api":"^1.2.0",
        "type":"VIS","sandbox":false,"native_entry":"libdemo.so","entry_script":"main.lua",
        "provided_capabilities":["declared_service"]
    })");
    files::write_text_file(mod / "main.lua", "loaded = true");
    files::write_text_file(root / "system/ark.mod_manager/mod.json",
        R"({"id":"ark.mod_manager","version":"1.0.0","entry_script":"main.lua"})");
    files::write_text_file(root / "system/ark.mod_manager/main.lua", "error('system entry rejected')");

    TestLuaHost lua(TestLuaBindings{});
    MainThreadDispatcher main;
    main.bind_current_thread_as_main();
    auto published = std::make_shared<CapabilitySnapshot>();
    HotReloadConfig config;
    config.mods_root_dir = (root / "mods").generic_string();
    config.system_mods_root_dir = (root / "system").generic_string();
    config.state_file_path = (root / "mods_state.dat").generic_string();
    config.main_thread = &main;
    config.script_engine = &lua;
    config.published_capabilities = published;
    int starts = 0;
    config.load_native_mod = [&](const ModManifest&, std::string&) {
        ++starts;
        return published->add_registered({"runtime_service"});
    };
    // The fixture holds a resident image but owns no native instance or callbacks.
    config.has_native_instance = [](const OwnerToken&) { return false; };
    HotReloadManager manager(std::move(config));
    ARK_CHECK(manager.load_initial_mods().loaded == 1);
    const auto package = manager.activation_owner("demo.hybrid", Backend::Package);
    const auto native = manager.activation_owner("demo.hybrid", Backend::Native);
    const auto first = manager.activation_owner("demo.hybrid", Backend::Lua);
    ARK_CHECK(package && first && native && first != native);
    ARK_CHECK(native->instance_id == package->instance_id && first->instance_id == package->instance_id);
    ARK_CHECK(published->load() && published->load()->has_capability("runtime_service"));

    int native_hits = 0;
    int stale_hits = 0;
    {
        OwnerScope scope(native);
        manager.report_mod_high_risk_edit(native->mod_id, "native edit");
        ARK_CHECK(main.post([&] { ++native_hits; }, native->mod_id) != 0);
    }
    {
        OwnerScope scope(first);
        manager.report_mod_high_risk_edit(first->mod_id, "retiring Lua edit");
        ARK_CHECK(main.post([&] { ++stale_hits; }, first->mod_id) != 0);
    }
    const auto refresh = manager.reload_all_mods();
    ARK_CHECK(refresh.loaded == 1 && starts == 1 && refresh.effective_sandbox == ARK_SANDBOX_OFFLINE);
    ARK_CHECK(published->load()->has_capability("runtime_service") &&
              published->load()->has_capability("declared_service"));
    const auto next = manager.activation_owner("demo.hybrid", Backend::Lua);
    ARK_CHECK(next && next->active() && !first->active() && next->owner_id != first->owner_id);
    ARK_CHECK(package == manager.activation_owner("demo.hybrid", Backend::Package) &&
              native == manager.activation_owner("demo.hybrid", Backend::Native));
    ARK_CHECK(next->instance_id == native->instance_id && next->generation == native->generation);
    main.drain();
    ARK_CHECK(native_hits == 1 && stale_hits == 0);
    {
        OwnerScope late(first);
        manager.report_mod_high_risk_edit(first->mod_id, "late edit");
        manager.clear_mod_high_risk_edit(first->mod_id);
        ARK_CHECK(!manager.rollback_and_quarantine(first->mod_id, "stale Lua failure"));
    }
    const auto states = manager.list_mods();
    const auto system = std::ranges::find(states, "ark.mod_manager", &ModRuntimeState::id);
    const auto user = std::ranges::find(states, "demo.hybrid", &ModRuntimeState::id);
    ARK_CHECK(user != states.end() && user->high_risk_edit && user->risk_reason == "native edit");
    ARK_CHECK(system != states.end() && !system->loaded &&
              system->last_error.find("system entry rejected") != std::string::npos);

    // A changed manifest cannot trick recovery into stopping only one child.
    files::write_text_file(mod / "mod.json",
        R"({"id":"demo.hybrid","version":"2.0.0","entry_script":"main.lua"})");
    std::string disabled;
    ARK_CHECK(manager.disable_most_recent_mod(&disabled) && disabled == "demo.hybrid");
    ARK_CHECK(!package->active() && !native->active() && !next->active());
    ARK_CHECK(!published->load()->has_capability("runtime_service") &&
              !published->load()->has_capability("declared_service"));
    const auto consumer = root / "mods/demo.consumer";
    files::write_text_file(consumer / "mod.json",
        R"({"id":"demo.consumer","version":"1.0.0","entry_script":"main.lua","dependencies":{"demo.hybrid":"1.0.0"}})");
    files::write_text_file(consumer / "main.lua", "error('a resident image is not a provider')");
    const auto rejected = manager.reload_mod("demo.consumer");
    ARK_CHECK(!rejected.ok && rejected.error.find("demo.hybrid") != std::string::npos);
    ARK_CHECK(!manager.activation_owner("demo.consumer", Backend::Lua));
}

void test_hybrid_update_retains_files_until_restart() {
    using namespace ark::core;
    using namespace ark::runtime;
    files::ScopedTempDir root("ark_hybrid_restart");
    const auto dir = root / "mods/resident";
    files::write_text_file(dir / "mod.json",
        R"({"id":"resident","version":"1.0.0","native_entry":"lib.so","entry_script":"main.lua"})");
    files::write_text_file(dir / "main.lua", "version=1");
    files::write_text_file(root / "incoming/mod.json",
        R"({"id":"resident","version":"2.0.0","native_entry":"lib.so","entry_script":"main.lua"})");
    files::write_text_file(root / "incoming/main.lua", "version=2");
    HotReloadConfig cfg;
    TestLuaHost lua(TestLuaBindings{});
    cfg.script_engine = &lua;
    cfg.mods_root_dir = (root / "mods").generic_string();
    cfg.state_file_path = (root / "mods_state.dat").generic_string();
    int starts = 0;
    cfg.load_native_mod = [&](const ModManifest&, std::string&) { ++starts; return true; };
    cfg.has_native_instance = [](const OwnerToken&) { return false; };
    std::string error;
    {
        HotReloadManager live(cfg);
        ARK_CHECK(live.load_initial_mods().loaded == 1);
        const auto owner = live.activation_owner("resident", Backend::Native);
        ARK_CHECK(live.import_mod((root / "incoming").generic_string(), &error) && !error.empty());
        ARK_CHECK(files::read_text_file(dir / "main.lua") == "version=1" && starts == 1);
        const auto states = live.list_mods();
        ARK_CHECK(states.size() == 1 && states[0].requires_restart && states[0].installed_version == "2.0.0");
        ARK_CHECK(states[0].running_version == "1.0.0" && states[0].resident_version == "1.0.0");
        ARK_CHECK(live.reload_all_mods().requires_restart && owner->active());
        ARK_CHECK(live.reload_mod("resident").requires_restart && owner->active());
        ARK_CHECK(live.list_mods().at(0).desired_version == "2.0.0");
        ARK_CHECK(lua.execute_script("resident", 0, "assert(version==1)", &error));
    }
    HotReloadManager cold(cfg);
    ARK_CHECK(cold.load_initial_mods().loaded == 1 && starts == 2);
    ARK_CHECK(files::read_text_file(dir / "main.lua") == "version=2");
    ARK_CHECK(lua.execute_script("resident", 0, "assert(version==2)", &error));
    for (const auto& file : std::filesystem::directory_iterator(root / "mods"))
        ARK_CHECK(!file.path().filename().string().starts_with(".ark_tx_"));
}

void test_hybrid_revocation_retires_dependent_activations() {
    using namespace ark::core;
    using namespace ark::runtime;
    files::ScopedTempDir root("ark_hybrid_revoke_dependents");
    files::write_text_file(root / "mods/demo.provider/mod.json", R"({
        "manifest_version":2,"id":"demo.provider","version":"1.0.0","entry_script":"main.lua",
        "permissions":["community_server"]
    })");
    files::write_text_file(root / "mods/demo.provider/main.lua", "provided = true");
    files::write_text_file(root / "mods/demo.consumer/mod.json", R"({
        "id":"demo.consumer","version":"1.0.0","entry_script":"main.lua",
        "native_entry":"libconsumer.so","dependencies":{"demo.provider":"1.0.0"}
    })");
    files::write_text_file(root / "mods/demo.consumer/main.lua", "consumed = true");
    HotReloadConfig config;
    config.mods_root_dir = (root / "mods").generic_string();
    config.state_file_path = (root / "mods_state.dat").generic_string();
    {
        HotReloadManager install(config);
        (void)install.load_initial_mods();
        ARK_CHECK(install.grant_mod_permissions("demo.provider", ARK_CAP_COMMUNITY_SERVER, false));
    }
    TestLuaHost lua(TestLuaBindings{});
    CrashGuard guard((root / "cache").generic_string());
    (void)guard.begin_boot();
    std::vector<std::string> stopped;
    config.on_mod_unload = [&](std::string_view id) { stopped.emplace_back(id); };
    config.load_native_mod = [](const ModManifest&, std::string&) { return true; };
    // The fixture holds a resident image but owns no native instance or callbacks.
    config.has_native_instance = [](const OwnerToken&) { return false; };
    config.script_engine = &lua;
    config.crash_guard = &guard;
    // A refresh cannot unload a resident consumer to replace its provider.
    // Explicit revocation below must still retire both exactly once.
    {
        auto isolated = config;
        isolated.crash_guard = nullptr;
        HotReloadManager refresh(std::move(isolated));
        ARK_CHECK(refresh.load_initial_mods().loaded == 2);
        auto resident = refresh.activation_owner("demo.consumer", Backend::Native);
        const auto entry = root / "mods/demo.provider/main.lua";
        files::write_text_file(entry, "error('provider failed')");
        const auto failed = refresh.reload_all_mods();
        ARK_CHECK(failed.loaded == 2 && failed.requires_restart && resident && resident->active());
        ARK_CHECK(stopped.empty());
        std::string err;
        ARK_CHECK(lua.execute_script("demo.provider", 0, "assert(provided)", &err));
        files::write_text_file(entry, "provided = true");
    }
    stopped.clear();
    HotReloadManager manager(std::move(config));
    ARK_CHECK(manager.load_initial_mods().loaded == 2);
    const auto native = manager.activation_owner("demo.consumer", Backend::Native);
    const auto script = manager.activation_owner("demo.consumer", Backend::Lua);
    const auto provider = manager.activation_owner("demo.provider", Backend::Lua);
    ARK_CHECK(native && script && provider && provider->permits(ARK_CAP_COMMUNITY_SERVER));
    ARK_CHECK(manager.revoke_mod_permissions("demo.provider", false));
    const std::vector<std::string> expected{"demo.consumer", "demo.provider"};
    ARK_CHECK(stopped == expected && !native->active() && !script->active() && !provider->active());
    ARK_CHECK(!provider->permits(ARK_CAP_COMMUNITY_SERVER) && lua.mod_env_count() == 0);
    const auto states = manager.list_mods();
    const auto retired = std::ranges::find(states, "demo.consumer", &ModRuntimeState::id);
    ARK_CHECK(retired != states.end() && !retired->loaded && retired->native_active && retired->requires_restart);
    ARK_CHECK(manager.grant_mod_permissions("demo.provider"));
    const auto renewed = manager.activation_owner("demo.provider", Backend::Lua);
    ARK_CHECK(renewed && renewed->instance_id != provider->instance_id && renewed->generation != provider->generation);

    // The guard records a fatal error before it requests immediate rollback.
    ARK_CHECK(guard.record_mod_error("demo.provider", "fatal callback", true));
    ARK_CHECK(manager.rollback_and_quarantine("demo.provider", "fatal callback"));
    const auto record = guard.quarantine_info("demo.provider");
    ARK_CHECK(record && record->error_count == 1 && !renewed->active());
}

void test_hybrid_mod_lua_failure_native_teardown_and_fallback() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    files::ScopedTempDir workspace("ark_test_hybrid_native_teardown");
    const auto& tmp = workspace.path();
    std::error_code ec;

    // Part A: Real ArkLoader + CAbiEventProjection + LuaScriptHost + HotReloadManager with revocable native instance.
    {
        const fs::path sub = tmp / "revocable";
        const fs::path mods_dir = sub / "mods";
        const fs::path mod_dir = mods_dir / "demo.hybrid_revoke";
        fs::create_directories(mod_dir, ec);
        std::ofstream(mod_dir / "mod.json") << R"({
            "manifest_version": 2,
            "id": "demo.hybrid_revoke",
            "name": "Hybrid Revoke",
            "version": "1.0.0",
            "loader_api": "^1.2.0",
            "type": "VIS",
            "sandbox": false,
            "native_entry": "libhybrid_revoke.so",
            "entry_script": "main.lua"
        })";
        std::ofstream(mod_dir / "main.lua") << "error('intentional lua startup failure')\n";

        struct RevokeProbe {
            int init_calls = 0;
            int shutdown_calls = 0;
            int bus_events = 0;
            int frame_events = 0;
            const ArkModContext* captured_ctx = nullptr;
            const ArkHostAPI* captured_host = nullptr;
        };
        static RevokeProbe* g_probe = nullptr;
        RevokeProbe probe{};
        g_probe = &probe;

        static const ArkModMetadata kMeta{"demo.hybrid_revoke", "Hybrid Revoke", "1.0.0", ARK_CAP_NONE, 0};
        static const uint32_t kFakeApiTable = 0x12345678u;

        auto init_fn = +[](const ArkModContext* ctx, const ArkHostAPI* host, const ArkModMetadata** out) -> bool {
            g_probe->init_calls++;
            g_probe->captured_ctx = ctx;
            g_probe->captured_host = host;
            *out = &kMeta;
            const bool exported = host->export_mod_api(ctx, "hybrid_api", 0x00010000u, &kFakeApiTable, sizeof(kFakeApiTable));
            const uint64_t bus_sub = host->subscribe_mod_event(
                ctx, "hybrid.ping",
                +[](const char*, const char*, const char*, void*) { g_probe->bus_events++; }, nullptr);
            ArkModApiExport ev_exp{};
            uint64_t frame_sub = 0;
            if (host->import_mod_api("ark", "lifecycle", ARK_HOST_LIFECYCLE_API_VERSION, &ev_exp) && ev_exp.api_table) {
                const auto* ev_api = static_cast<const ArkHostLifecycleAPI*>(ev_exp.api_table);
                frame_sub = ev_api->subscribe_frame_tick(ctx, +[](float, void*) { g_probe->frame_events++; }, nullptr);
            }
            return exported && bus_sub != 0 && frame_sub != 0;
        };
        auto shutdown_fn = +[]() {
            g_probe->shutdown_calls++;
        };

        ArkLoader loader(std::make_unique<DummyBinaryImage>(),
                         std::make_unique<WritableVTableHookBackend>(),
                         std::make_unique<ConsoleLogger>(),
                         std::make_unique<TempDirectoryStorage>(sub));
        (void)loader.early_init();

        TypedEventBus bus;
        CAbiEventProjection c_abi_events;
        c_abi_events.bind(bus, &loader.scene_handles());
        loader.set_native_event_bridge(&c_abi_events);

        CrashGuard cg((sub / "cache").generic_string());
        (void)cg.begin_boot();

        ark::tests::TestLuaBindings sb;
        sb.vfs = &loader.vfs();
        sb.sandbox_mode = ARK_SANDBOX_STANDARD;
        ark::tests::TestLuaHost lua(std::move(sb));

        HotReloadConfig hrc;
        hrc.mods_root_dir = mods_dir.generic_string();
        hrc.state_file_path = (sub / "mods_state.dat").generic_string();
        hrc.vfs = &loader.vfs();
        hrc.crash_guard = &cg;
        hrc.script_engine = &lua;
        hrc.load_native_mod = [&](const ModManifest& m, std::string& err) {
            return loader.initialize_native_mod(m, init_fn, shutdown_fn, err);
        };
        hrc.shutdown_native_mod = [&](std::string_view mod_id) {
            return loader.shutdown_native_mod(mod_id);
        };

        HotReloadManager mgr(std::move(hrc));
        const auto init_res = mgr.load_initial_mods();
        ARK_CHECK(init_res.quarantined == 1u);
        ARK_CHECK(probe.init_calls == 1);
        ARK_CHECK(probe.shutdown_calls == 1);
        ARK_CHECK(!loader.is_native_mod_active("demo.hybrid_revoke"));

        // Revoked context, ModBus export, ModBus subscription, and C-ABI frame subscription MUST all be gone!
        ARK_CHECK(probe.captured_host->get_mod_id(probe.captured_ctx) == nullptr);
        ARK_CHECK(!probe.captured_host->export_mod_api(
            probe.captured_ctx, "after_revoke", 0x00010000u, &kFakeApiTable, sizeof(kFakeApiTable)));
        ArkModApiExport check_exp{};
        ARK_CHECK(!loader.mod_bus().import_native_api("demo.hybrid_revoke", "hybrid_api", 0x00010000u, &check_exp));

        loader.mod_bus().publish("host", "hybrid.ping", "{}");
        bus.publish(FrameTickEvent{0.016f});
        ARK_CHECK(probe.bus_events == 0);
        ARK_CHECK(probe.frame_events == 0);

        // Manager state reflects clean revocation and allows deleting the failed mod directory.
        bool found = false;
        for (const auto& m : mgr.list_mods()) {
            if (m.id == "demo.hybrid_revoke") {
                found = true;
                ARK_CHECK(!m.loaded && !m.native_active && m.quarantined && !m.requires_restart);
                ARK_CHECK(m.last_error.find("intentional lua startup failure") != std::string::npos);
            }
        }
        ARK_CHECK(found);
        std::string del_err;
        ARK_CHECK(mgr.delete_mod("demo.hybrid_revoke", &del_err));
        ARK_CHECK(!fs::exists(mod_dir));

        loader.set_native_event_bridge(nullptr);
        c_abi_events.unbind();
        loader.shutdown();
        g_probe = nullptr;
    }

    // Part B: Fallback when native instance cannot be revoked (shutdown_native_mod absent or returns false):
    //         manager MUST keep native_active & active_native_mods_, require restart, enforce sandbox, and block delete/replace.
    {
        const fs::path sub = tmp / "non_revocable";
        const fs::path mods_dir = sub / "mods";
        const fs::path mod_dir = mods_dir / "demo.hybrid_sticky";
        const fs::path replacement_dir = sub / "replacement";
        fs::create_directories(mod_dir, ec);
        fs::create_directories(replacement_dir, ec);

        std::ofstream(mod_dir / "mod.json") << R"({
            "manifest_version": 2,
            "id": "demo.hybrid_sticky",
            "name": "Hybrid Sticky",
            "version": "1.0.0",
            "loader_api": "^1.2.0",
            "type": "HACK",
            "sandbox": true,
            "native_entry": "libsticky.so",
            "entry_script": "main.lua"
        })";
        std::ofstream(mod_dir / "main.lua") << "error('sticky lua failure')\n";

        std::ofstream(replacement_dir / "mod.json") << R"({
            "manifest_version": 2,
            "id": "demo.hybrid_sticky",
            "name": "Hybrid Sticky",
            "version": "2.0.0",
            "loader_api": "^1.2.0",
            "type": "VIS",
            "sandbox": false,
            "entry_script": "main.lua"
        })";
        std::ofstream(replacement_dir / "main.lua") << "-- replaced\n";

        VirtualFileSystem vfs;
        CrashGuard cg((sub / "cache").generic_string());
        (void)cg.begin_boot();

        ark::tests::TestLuaBindings sb;
        sb.vfs = &vfs;
        sb.sandbox_mode = ARK_SANDBOX_STANDARD;
        ark::tests::TestLuaHost lua(std::move(sb));

        int native_load_count = 0;
        HotReloadConfig hrc;
        hrc.mods_root_dir = mods_dir.generic_string();
        hrc.state_file_path = (sub / "mods_state.dat").generic_string();
        hrc.vfs = &vfs;
        hrc.crash_guard = &cg;
        hrc.script_engine = &lua;
        hrc.load_native_mod = [&](const ModManifest&, std::string&) {
            ++native_load_count;
            return true;
        };
        hrc.shutdown_native_mod = [](std::string_view) { return false; };
        // Only the image remains resident. No plugin context can call into the host.
        hrc.has_native_instance = [](const OwnerToken&) { return false; };

        HotReloadManager mgr(std::move(hrc));
        const auto init = mgr.load_initial_mods();
        ARK_CHECK(native_load_count == 1);
        ARK_CHECK(init.effective_sandbox == ARK_SANDBOX_OFFLINE);
        ARK_CHECK(init.quarantined == 1u);

        auto find_sticky = [&]() -> std::optional<ModRuntimeState> {
            for (const auto& m : mgr.list_mods()) {
                if (m.id == "demo.hybrid_sticky") return m;
            }
            return std::nullopt;
        };

        const auto st1 = find_sticky();
        ARK_CHECK(st1 && !st1->loaded && st1->native_active && st1->quarantined && st1->requires_restart);
        ARK_CHECK(st1->last_error.find("restart required") != std::string::npos);

        // Delete & replace MUST be blocked while native part remains active!
        std::string err;
        ARK_CHECK(!mgr.delete_mod("demo.hybrid_sticky", &err));
        ARK_CHECK(err.find("restart") != std::string::npos);
        ARK_CHECK(fs::exists(mod_dir));

        err.clear();
        ARK_CHECK(!mgr.import_mod(replacement_dir.generic_string(), &err));
        ARK_CHECK(err.find("restart") != std::string::npos);

        // Subsequent reload keeps consistent state & offline sandbox protection.
        const auto r2 = mgr.reload_all_mods();
        ARK_CHECK(r2.effective_sandbox == ARK_SANDBOX_OFFLINE);
        const auto st2 = find_sticky();
        ARK_CHECK(st2 && !st2->loaded && st2->native_active && st2->quarantined && st2->requires_restart);
    }

}

void test_partial_dependency_resolution_and_host_provided_extensions() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Unit-level verification of ModResolver::resolve_partial:
    //    missing dep, version mismatch, inactive host dep, transitive pruning, and partial cycles
    //    must ONLY reject offending/dependent mods while unrelated mods stay ordered and runnable.
    {
        auto mk = [](std::string id, SemVer ver, std::vector<ModDependency> deps = {}) {
            ModManifest m{};
            m.id = std::move(id);
            m.name = m.id;
            m.version = ver;
            m.dependencies = std::move(deps);
            return m;
        };

        const std::vector<ProvidedDependency> provided{
            {"ark.modes", SemVer{1, 2, 0}, true, {}},
            {"ark.story", SemVer{1, 0, 0}, false, "Quarantined by CrashGuard"},
        };
        const std::vector<ModManifest> batch{
            mk("user.unrelated", {1, 0, 0}),
            mk("user.uses_modes", {1, 0, 0}, {{"ark.modes", {1, 0, 0}}}),
            mk("user.modes_too_new", {1, 0, 0}, {{"ark.modes", {2, 0, 0}}}),
            mk("user.uses_story", {1, 0, 0}, {{"ark.story", {1, 0, 0}}}),
            mk("user.missing", {1, 0, 0}, {{"nonexistent.lib", {0, 0, 0}}}),
            mk("user.missing_child", {1, 0, 0}, {{"user.missing", {1, 0, 0}}}),
            mk("user.cyc_a", {1, 0, 0}, {{"user.cyc_b", {1, 0, 0}}}),
            mk("user.cyc_b", {1, 0, 0}, {{"user.cyc_a", {1, 0, 0}}}),
        };

        const auto plan = ModResolver::resolve_partial(batch, provided);
        ARK_CHECK(plan.ordered_mods.size() == 2u);
        ARK_CHECK(plan.ordered_mods[0].id == "user.unrelated");
        ARK_CHECK(plan.ordered_mods[1].id == "user.uses_modes");
        ARK_CHECK(plan.rejected_mods.size() == 6u);

        std::unordered_map<std::string, std::string> rej_map;
        for (const auto& r : plan.rejected_mods) rej_map[r.id] = r.reason;
        ARK_CHECK(rej_map["user.modes_too_new"].find("1.2.0 < required 2.0.0") != std::string::npos);
        ARK_CHECK(rej_map["user.uses_story"].find("Quarantined by CrashGuard") != std::string::npos);
        ARK_CHECK(rej_map["user.missing"].find("Missing required dependency 'nonexistent.lib'") != std::string::npos);
        ARK_CHECK(rej_map["user.missing_child"].find("user.missing") != std::string::npos);
        ARK_CHECK(rej_map["user.cyc_a"].find("cycle") != std::string::npos);
        ARK_CHECK(rej_map["user.cyc_b"].find("cycle") != std::string::npos);
    }

    // 2. Full RuntimeHost end-to-end across cold boot, reload_all_mods, and reload_mod:
    //    one user mod with a missing/version-mismatched dep must NEVER block unrelated user mods,
    //    user mods depending on active first-party extension "ark.modes" must load, and when
    //    "ark.modes" is quarantined all 3 load paths report consistent unavailability reasons.
    files::ScopedTempDir workspace("ark_test_partial_deps_host_ext");
    const auto& tmp = workspace.path();
    std::error_code ec;

    auto write_mod = [&](std::string_view folder, std::string_view manifest_json, std::string_view lua_src) {
        const fs::path dir = tmp / "mods" / std::string(folder);
        fs::create_directories(dir, ec);
        std::ofstream(dir / "mod.json") << manifest_json;
        std::ofstream(dir / "main.lua") << lua_src;
    };

    write_mod("user.unrelated",
              R"({"manifest_version":2,"id":"user.unrelated","name":"Unrelated","version":"1.0.0","loader_api":"^1.2.0","type":"VIS","sandbox":false,"entry_script":"main.lua"})",
              "UNRELATED_RUNS = (UNRELATED_RUNS or 0) + 1\n");
    write_mod("user.uses_modes",
              R"({"manifest_version":2,"id":"user.uses_modes","name":"Uses Modes","version":"1.0.0","loader_api":"^1.2.0","type":"VIS","sandbox":false,"dependencies":{"ark.modes":"1.0.0"},"entry_script":"main.lua"})",
              "USES_MODES_OK = true\n");
    write_mod("user.modes_v2",
              R"({"manifest_version":2,"id":"user.modes_v2","name":"Needs Modes v2","version":"1.0.0","loader_api":"^1.2.0","type":"VIS","sandbox":false,"dependencies":{"ark.modes":"2.0.0"},"entry_script":"main.lua"})",
              "MODES_V2_OK = true\n");
    write_mod("user.missing_dep",
              R"({"manifest_version":2,"id":"user.missing_dep","name":"Broken Dep","version":"1.0.0","loader_api":"^1.2.0","type":"VIS","sandbox":false,"dependencies":{"ghost.lib":"1.0.0"},"entry_script":"main.lua"})",
              "MISSING_DEP_OK = true\n");

    static const ArkModMetadata kModesMeta{"ark.modes", "Modes", "1.0.0", ARK_CAP_NONE, 0};
    auto stub_min_abi = +[]() -> uint32_t { return ARK_API_VERSION_PACKED; };
    auto stub_shutdown = +[]() {};
    auto init_modes = +[](const ArkModContext*, const ArkHostAPI*, const ArkModMetadata** out) -> bool {
        *out = &kModesMeta;
        return true;
    };

    auto make_cfg = [&]() {
        auto cfg = make_test_runtime_config(tmp);
        ModManifest modes_mf{};
        modes_mf.manifest_version = 3;
        modes_mf.id = "ark.modes";
        modes_mf.name = "Modes";
        modes_mf.version = SemVer{1, 0, 0};
        modes_mf.loader_api = "^1.2.0";
        modes_mf.loader_api_range = SemVerRange::parse(modes_mf.loader_api);
        modes_mf.abi_min = "2.0";
        modes_mf.abi_min_packed = ARK_API_VERSION_PACKED;
        modes_mf.entry_script = "libark_modes_ext.so";
        modes_mf.provided_capabilities = {"composable_modifiers"};
        cfg.first_party_extensions = {modes_mf};
        cfg.open_first_party_extension = [&](const ModManifest&, LoadedFirstPartyExtension& out, std::string&) {
            out.min_api_version = stub_min_abi;
            out.init = init_modes;
            out.shutdown = stub_shutdown;
            return true;
        };
        return cfg;
    };

    auto find_state = [](HotReloadManager* mgr, std::string_view id) -> std::optional<ModRuntimeState> {
        for (const auto& m : mgr->list_mods()) {
            if (m.id == id) return m;
        }
        return std::nullopt;
    };

    // 2a. Boot with active ark.modes v1.0.0: user.unrelated & user.uses_modes MUST load despite
    //     user.missing_dep & user.modes_v2 failing dependency resolution!
    {
        RuntimeHost host;
        const auto s = host.start(make_cfg());
        ARK_CHECK(host.is_started() && s.error.empty());
        ARK_CHECK(s.reload.loaded == 2u);
        ARK_CHECK(s.reload.quarantined == 0u); // Missing deps must NOT quarantine mods!

        auto* mgr = host.hot_reload();
        const auto st_unrel = find_state(mgr, "user.unrelated");
        const auto st_modes = find_state(mgr, "user.uses_modes");
        const auto st_v2 = find_state(mgr, "user.modes_v2");
        const auto st_miss = find_state(mgr, "user.missing_dep");
        ARK_CHECK(st_unrel && st_unrel->loaded);
        ARK_CHECK(st_modes && st_modes->loaded);
        ARK_CHECK(st_v2 && !st_v2->loaded && !st_v2->quarantined &&
                  st_v2->last_error.find("1.0.0 < required 2.0.0") != std::string::npos);
        ARK_CHECK(st_miss && !st_miss->loaded && !st_miss->quarantined &&
                  st_miss->last_error.find("Missing required dependency 'ghost.lib'") != std::string::npos);

        // Full reload keeps user.unrelated & user.uses_modes live and produces identical errors!
        const std::string boot_miss_err = st_miss->last_error;
        const std::string boot_v2_err = st_v2->last_error;
        const auto r_all = mgr->reload_all_mods();
        ARK_CHECK(r_all.loaded == 2u);
        ARK_CHECK(find_state(mgr, "user.missing_dep")->last_error == boot_miss_err);
        ARK_CHECK(find_state(mgr, "user.modes_v2")->last_error == boot_v2_err);

        // Single-mod reload produces IDENTICAL errors for missing/version-mismatched deps and
        // succeeds for user.uses_modes while leaving user.unrelated untouched!
        const auto r_miss = mgr->reload_mod("user.missing_dep");
        ARK_CHECK(!r_miss.ok && r_miss.error == boot_miss_err);
        ARK_CHECK(std::ranges::find(r_miss.unaffected_ids, "user.unrelated") != r_miss.unaffected_ids.end());

        const auto r_v2 = mgr->reload_mod("user.modes_v2");
        ARK_CHECK(!r_v2.ok && r_v2.error == boot_v2_err);

        const auto r_modes = mgr->reload_mod("user.uses_modes");
        ARK_CHECK(r_modes.ok && r_modes.reloaded_ids.size() == 1u && r_modes.reloaded_ids[0] == "user.uses_modes");
        ARK_CHECK(std::ranges::find(r_modes.unaffected_ids, "user.unrelated") != r_modes.unaffected_ids.end());

        // Mark boot stable, then quarantine ark.modes for next boot check.
        std::string err;
        ARK_CHECK(host.lua_host()->execute_script("ark.mod_manager", 0, "assert(ark.manager.mark_boot_stable())", &err));
        host.shutdown();
    }

    // 2b. Quarantine ark.modes -> on next boot, user.uses_modes explains ark.modes is quarantined
    //     consistently across cold boot, reload_all_mods, and reload_mod, while user.unrelated STILL loads!
    {
        CrashGuard cg((tmp / "cache").generic_string());
        (void)cg.begin_boot();
        (void)cg.record_mod_error("ark.modes", "simulated crash", true);
        cg.mark_boot_stable();
    }
    {
        RuntimeHost host;
        const auto s = host.start(make_cfg());
        ARK_CHECK(host.is_started() && s.error.empty());
        ARK_CHECK(s.reload.loaded == 1u);

        auto* mgr = host.hot_reload();
        const auto st_unrel = find_state(mgr, "user.unrelated");
        const auto st_modes = find_state(mgr, "user.uses_modes");
        ARK_CHECK(st_unrel && st_unrel->loaded);
        ARK_CHECK(st_modes && !st_modes->loaded && !st_modes->quarantined);
        ARK_CHECK(st_modes->last_error.find("ark.modes") != std::string::npos);
        ARK_CHECK(st_modes->last_error.find("Quarantined by CrashGuard") != std::string::npos);

        const std::string cold_err = st_modes->last_error;
        const auto r_all = mgr->reload_all_mods();
        ARK_CHECK(r_all.loaded == 1u);
        ARK_CHECK(find_state(mgr, "user.uses_modes")->last_error == cold_err);

        const auto r_one = mgr->reload_mod("user.uses_modes");
        ARK_CHECK(!r_one.ok && r_one.error == cold_err);

        host.shutdown();
    }

}

ARK_REGISTER_TEST(runtime_contracts, test_hybrid_refresh_preserves_resident_provider);
ARK_REGISTER_TEST(runtime_contracts, test_hybrid_update_retains_files_until_restart);
ARK_REGISTER_TEST(runtime_contracts, test_hybrid_revocation_retires_dependent_activations);
ARK_REGISTER_TEST(runtime_contracts, test_hybrid_mod_lua_failure_native_teardown_and_fallback);
ARK_REGISTER_TEST(runtime_contracts, test_partial_dependency_resolution_and_host_provided_extensions);

} // namespace ark::tests
