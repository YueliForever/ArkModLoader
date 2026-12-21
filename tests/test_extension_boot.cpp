#include <algorithm>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include <utility>

#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/loader.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark_api.h"
#include "ark_host_vfs_api.h"
#include "ark_runtime_services_api.h"
#include "hook_service/hook_arbitration_port.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/service_locator.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "host/registry_port.hpp"
#include "host/reflect_host_port.hpp"
#include "registry_service/registry_service.hpp"
#include "safety_service/crash_guard.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_runtime_config.hpp"
#include "extensions/first_party_extensions.hpp"
#include "game/targets.hpp"

namespace ark::tests {
namespace fs = std::filesystem;

template <bool Mounted>
static bool init_safe_mode_vfs_fixture(const ArkModContext* ctx, const ArkHostAPI* host, const ArkModMetadata** out) {
    static const ArkModMetadata meta{"ark.boot_vfs", "Boot VFS", "1.0.0", ARK_CAP_VFS_OVERLAY, 0};
    *out = &meta;
    if constexpr (Mounted) {
        ArkModApiExport vfs_exp{};
        if (!host->import_mod_api(ARK_HOST_VFS_API_MOD_ID, ARK_HOST_VFS_API_NAME,
                                  ARK_HOST_VFS_API_VERSION, &vfs_exp)) {
            return false;
        }
        const auto* vfs = static_cast<const ArkHostVfsAPI*>(vfs_exp.api_table);
        if (!vfs || !vfs->mount_file ||
            !vfs->mount_file(ctx, std::numeric_limits<int32_t>::min(),
                             "audio/bgm_title.ogg", "/external/audio/bgm_title.ogg")) {
            return false;
        }
    }
    return true;
}

void test_first_party_extension_boot_guard_and_safe_mode_lifecycle() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    files::ScopedTempDir workspace("ark_test_ext_boot_guard_safe_mode");
    const auto& tmp = workspace.path();
    std::error_code ec;
    fs::create_directories(tmp / "mods" / "user.hello", ec);
    fs::create_directories(tmp / "cache", ec);

    {
        std::ofstream(tmp / "mods" / "user.hello" / "mod.json") << R"({
            "manifest_version": 2,
            "id": "user.hello",
            "name": "User Hello",
            "version": "1.0.0",
            "loader_api": "^1.2.0",
            "type": "VIS",
            "sandbox": false,
            "entry_script": "main.lua"
        })";
        std::ofstream(tmp / "mods" / "user.hello" / "main.lua") << "USER_HELLO_LOADED = true\n";
    }

    auto make_ext_manifest = [](std::string id,
                                std::vector<std::string> deps,
                                std::vector<std::string> caps,
                                bool safe_mode_required = false,
                                int32_t priority = 0) {
        ModManifest m{};
        m.manifest_version = 3;
        m.id = std::move(id);
        m.name = m.id;
        m.version = SemVer{1, 0, 0};
        m.loader_api = "^1.2.0";
        m.loader_api_range = SemVerRange::parse(m.loader_api);
        m.abi_min = "2.0";
        m.abi_min_packed = ARK_API_VERSION_PACKED;
        m.entry_script = "libstub.so";
        m.provided_capabilities = std::move(caps);
        m.safe_mode_required = safe_mode_required;
        m.capabilities = (m.id == "ark.boot_vfs") ? ARK_CAP_VFS_OVERLAY : ARK_CAP_NONE;
        m.priority = priority;
        for (const auto& d : deps) {
            m.dependencies.push_back(ModDependency{d, SemVer{0, 0, 0}});
        }
        return m;
    };

    static const ArkModMetadata kModesMeta{"ark.modes", "Modes", "1.0.0", ARK_CAP_NONE, 0};
    static const ArkModMetadata kReplayMeta{"ark.replay", "Replay", "1.0.0", ARK_CAP_NONE, 0};
    static const ArkModMetadata kWorldMeta{"ark.world", "World", "1.0.0", ARK_CAP_NONE, 0};
    static const ArkModMetadata kBootDepMeta{"ark.boot_dep", "Boot Dep", "1.0.0", ARK_CAP_NONE, 0};

    auto stub_min_abi = +[]() -> uint32_t { return ARK_API_VERSION_PACKED; };
    auto stub_shutdown = +[]() {};
    auto init_modes = +[](const ArkModContext*, const ArkHostAPI*, const ArkModMetadata** out) -> bool {
        *out = &kModesMeta;
        return true;
    };
    auto init_replay = +[](const ArkModContext*, const ArkHostAPI*, const ArkModMetadata** out) -> bool {
        *out = &kReplayMeta;
        return true;
    };
    auto init_world = +[](const ArkModContext*, const ArkHostAPI*, const ArkModMetadata** out) -> bool {
        *out = &kWorldMeta;
        return true;
    };
    auto init_boot_dep = +[](const ArkModContext*, const ArkHostAPI*, const ArkModMetadata** out) -> bool {
        *out = &kBootDepMeta;
        return true;
    };

    class SafeModeInlineCapableBackend final : public IHookBackend {
    public:
        bool supports_strategy(HookStrategy s) const noexcept override {
            return s == HookStrategy::VTableSlot || s == HookStrategy::InlineCode;
        }
        ark::core::HookHandle hook_vtable_slot(void** slot, void* detour) override {
            return inner_.hook_vtable_slot(slot, detour);
        }
        ark::core::HookHandle hook_inline(void* target, void*) override {
            ark::core::HookHandle h{};
            h.id = next_inline_id_++;
            h.strategy = HookStrategy::InlineCode;
            h.original_fn = target;
            return h;
        }
        bool unhook(const ark::core::HookHandle& handle) override {
            return handle.strategy == HookStrategy::InlineCode ? true : inner_.unhook(handle);
        }
    private:
        WritableVTableHookBackend inner_;
        uint64_t next_inline_id_ = 9000;
    };

    auto make_host_cfg = [&](std::vector<std::string>& opened_ids,
                             std::string& observed_breadcrumb_during_world_open, bool mounted = false) {
        auto cfg = make_test_runtime_config(tmp, {.auto_provision_builtin_manager = true});
        cfg.hook_backend = std::make_unique<SafeModeInlineCapableBackend>();
        // Intentionally register ark.replay before ark.modes to exercise topological ordering.
        cfg.first_party_extensions = {
            make_ext_manifest("ark.replay", {"ark.modes"}, {"replay_recorder"}),
            make_ext_manifest("ark.modes", {}, {"composable_modifiers"}),
            make_ext_manifest("ark.world", {}, {"world"}),
            make_ext_manifest("ark.boot_dep", {"ark.boot_vfs"}, {"boot_dep"}, true, -10000),
            make_ext_manifest("ark.boot_vfs", {}, {"boot_vfs"}, true,
                              std::numeric_limits<int32_t>::min()),
        };
        cfg.open_first_party_extension = [&, mounted](const ModManifest& m,
                                             LoadedFirstPartyExtension& out,
                                             std::string& err) -> bool {
            opened_ids.push_back(m.id);
            if (m.id == "ark.world") {
                char report[256]{};
                const size_t n = CrashBreadcrumb::format_crash_report(11, report, sizeof(report));
                observed_breadcrumb_during_world_open.assign(report, n);
                out.min_api_version = stub_min_abi;
                out.init = init_world;
                out.shutdown = stub_shutdown;
                return true;
            }
            if (m.id == "ark.boot_vfs") {
                out.min_api_version = stub_min_abi;
                out.init = mounted ? &init_safe_mode_vfs_fixture<true> : &init_safe_mode_vfs_fixture<false>;
                out.shutdown = stub_shutdown;
                return true;
            }
            if (m.id == "ark.boot_dep") {
                out.min_api_version = stub_min_abi;
                out.init = init_boot_dep;
                out.shutdown = stub_shutdown;
                return true;
            }
            if (m.id == "ark.modes") {
                out.min_api_version = stub_min_abi;
                out.init = init_modes;
                out.shutdown = stub_shutdown;
                return true;
            }
            if (m.id == "ark.replay") {
                out.min_api_version = stub_min_abi;
                out.init = init_replay;
                out.shutdown = stub_shutdown;
                return true;
            }
            err = "Unknown extension";
            return false;
        };
        return cfg;
    };

    // 1. Simulate a prior boot crash attributed to first-party extension "ark.modes".
    {
        CrashGuard cg((tmp / "cache").generic_string());
        (void)cg.begin_boot();
        cg.set_active_loading_mod("ark.modes");
        // Abort without mark_boot_stable(): next boot quarantines "ark.modes" (1 crash -> normal boot).
    }

    // 2. Normal boot with "ark.modes" quarantined:
    //    - Neither "ark.modes" nor dependent "ark.replay" may open their DSOs.
    //    - Unrelated "ark.world" opens with active crash breadcrumb and initializes normally.
    //    - CapabilityGraph & Lua host_profile() report exact reasons for both modes and replay.
    {
        std::vector<std::string> opened;
        std::string world_bc;
        RuntimeHost host;
        const auto summary = host.start(make_host_cfg(opened, world_bc));
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(!summary.safe_mode);
        ARK_CHECK(opened.size() == 3u);
        ARK_CHECK(opened[0] == "ark.boot_vfs" && opened[1] == "ark.boot_dep");
        ARK_CHECK(opened[2] == "ark.world");
        ARK_CHECK(world_bc.find("mod_id=ark.world") != std::string::npos);
        ARK_CHECK(world_bc.find("phase=boot.load_extension") != std::string::npos);

        const auto* modes_node = summary.capability_graph.find_module("ark.modes");
        const auto* replay_node = summary.capability_graph.find_module("ark.replay");
        const auto* world_node = summary.capability_graph.find_module("ark.world");
        ARK_CHECK(modes_node && modes_node->state == ModuleActivationState::DegradedQuarantined);
        ARK_CHECK(modes_node->reason.find("Quarantined by CrashGuard") != std::string::npos);
        ARK_CHECK(replay_node && replay_node->state == ModuleActivationState::DegradedHookFailed);
        ARK_CHECK(replay_node->reason.find("ark.modes") != std::string::npos);
        ARK_CHECK(replay_node->reason.find("Quarantined by CrashGuard") != std::string::npos);
        ARK_CHECK(world_node && world_node->state == ModuleActivationState::Active);
        ARK_CHECK(summary.capability_graph.has_capability("world"));
        ARK_CHECK(summary.capability_graph.has_capability("boot_vfs"));
        ARK_CHECK(summary.capability_graph.has_capability("boot_dep"));
        ARK_CHECK(!summary.capability_graph.has_capability("composable_modifiers"));
        ARK_CHECK(!summary.capability_graph.has_capability("replay_recorder"));

        std::string err;
        ARK_CHECK(host.lua_host()->execute_script(
            "ark.mod_manager", 0,
            R"LUA(
                local hp = ark.registry.host_profile()
                local mc = hp.module_capabilities
                assert(mc["ark.modes"] and mc["ark.modes"].state == "degraded_quarantined" and not mc["ark.modes"].active)
                assert(mc["ark.modes"].reason:find("Quarantined by CrashGuard", 1, true) ~= nil)
                assert(mc["ark.replay"] and not mc["ark.replay"].active)
                assert(mc["ark.replay"].reason:find("ark.modes", 1, true) ~= nil)
                assert(mc["ark.world"] and mc["ark.world"].active)
            )LUA",
            &err));

        // Do NOT mark boot stable -> trigger another incomplete boot to escalate into Safe Mode next.
        host.shutdown();
    }

    {
        std::vector<std::string> opened;
        std::string world_bc;
        RuntimeHost host;
        const auto summary = host.start(make_host_cfg(opened, world_bc));
        ARK_CHECK(host.is_started() && summary.safe_mode);
        ARK_CHECK(host.loader()->is_native_mod_active("ark.boot_vfs"));
        const auto& hooks = host.loader()->hook_registry();
        ARK_CHECK(!hooks.is_inline_hooking_available());
        ARK_CHECK(!hooks.is_safe_mode_essential_inline_hooking_available());
        host.shutdown();
    }

    // 3. Safe Mode boot with mounted resources ("ark.modes" stays quarantined):
    //    - Only safe-mode-required first-party extensions are opened.
    //    - User mod "user.hello" is not loaded.
    //    - Calling ark.manager.exit_safe_mode() schedules next-boot exit WITHOUT desynchronizing
    //      core ArkLoader::is_safe_mode(), HostAPI::is_safe_mode(), or HotReloadManager::in_safe_mode().
    {
        std::vector<std::string> opened;
        std::string world_bc;
        RuntimeHost host;
        const auto summary = host.start(make_host_cfg(opened, world_bc, true));
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(summary.safe_mode);
        ARK_CHECK(host.loader()->is_safe_mode());
        ARK_CHECK(host.loader()->host_api().is_safe_mode());
        ARK_CHECK(host.hot_reload()->in_safe_mode());
        ARK_CHECK(!host.loader()->hook_registry().is_inline_hooking_available());
        ARK_CHECK(host.loader()->hook_registry().is_safe_mode_essential_inline_hooking_available());
        ARK_CHECK(opened.size() == 2u);
        ARK_CHECK(opened[0] == "ark.boot_vfs" && opened[1] == "ark.boot_dep");

        for (const char* ext_id : {"ark.modes", "ark.replay", "ark.world"}) {
            const auto* node = summary.capability_graph.find_module(ext_id);
            ARK_CHECK(node && node->state == ModuleActivationState::DegradedSafeMode);
            ARK_CHECK(node->reason.find("Safe Mode") != std::string::npos);
        }
        for (const char* ext_id : {"ark.boot_vfs", "ark.boot_dep"}) {
            const auto* node = summary.capability_graph.find_module(ext_id);
            ARK_CHECK(node && node->state == ModuleActivationState::Active);
        }

        auto eval_before = host.lua_host()->eval_repl("user.hello", "USER_HELLO_LOADED");
        ARK_CHECK(eval_before.ok && eval_before.result == "nil");

        std::string err;
        ARK_CHECK(host.lua_host()->execute_script(
            "ark.mod_manager", 0,
            R"LUA(
                local cs0 = ark.manager.crash_status()
                assert(cs0.safe_mode == true and cs0.safe_mode_exit_scheduled == false)
                local res = ark.manager.exit_safe_mode()
                assert(res.safe_mode == true)
                assert(res.requires_restart == true)
                assert(res.safe_mode_exit_scheduled == true)
                assert(ark.manager.in_safe_mode() == true)
                local cs1 = ark.manager.crash_status()
                assert(cs1.safe_mode == true and cs1.safe_mode_exit_scheduled == true)
                local r2 = ark.manager.reload_all()
                assert(r2.safe_mode == true and r2.safe_mode_exit_scheduled == true)
            )LUA",
            &err));

        // Core, native C-ABI, and HotReloadManager remain 100% consistent in Safe Mode until restart.
        ARK_CHECK(host.loader()->is_safe_mode());
        ARK_CHECK(host.loader()->host_api().is_safe_mode());
        ARK_CHECK(host.hot_reload()->in_safe_mode());
        auto eval_after = host.lua_host()->eval_repl("user.hello", "USER_HELLO_LOADED");
        ARK_CHECK(eval_after.ok && eval_after.result == "nil");
        host.shutdown();
    }

    // 4. Restart after scheduling Safe Mode exit:
    //    - Host boots in normal mode (safe_mode == false), kernel hooks & user.hello & ark.world load.
    //    - Existing quarantine on "ark.modes" is STILL enforced (and "ark.replay" stays degraded).
    {
        std::vector<std::string> opened;
        std::string world_bc;
        RuntimeHost host;
        const auto summary = host.start(make_host_cfg(opened, world_bc));
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(!summary.safe_mode);
        ARK_CHECK(!host.loader()->is_safe_mode());
        ARK_CHECK(!host.loader()->host_api().is_safe_mode());
        ARK_CHECK(!host.hot_reload()->in_safe_mode());
        ARK_CHECK(opened.size() == 3u);
        ARK_CHECK(opened[0] == "ark.boot_vfs" && opened[1] == "ark.boot_dep");
        ARK_CHECK(opened[2] == "ark.world");

        const auto* timing_node = summary.capability_graph.find_module("timing");
        ARK_CHECK(timing_node && timing_node->state != ModuleActivationState::DegradedSafeMode);
        const auto* modes_node = summary.capability_graph.find_module("ark.modes");
        const auto* replay_node = summary.capability_graph.find_module("ark.replay");
        ARK_CHECK(modes_node && modes_node->state == ModuleActivationState::DegradedQuarantined);
        ARK_CHECK(replay_node && replay_node->state == ModuleActivationState::DegradedHookFailed);

        auto eval_user = host.lua_host()->eval_repl("user.hello", "USER_HELLO_LOADED");
        ARK_CHECK(eval_user.ok && eval_user.result == "true");

        // Clear quarantine for "ark.modes" and mark boot stable -> next boot loads everything.
        std::string err;
        ARK_CHECK(host.lua_host()->execute_script(
            "ark.mod_manager", 0,
            R"LUA(
                assert(ark.manager.clear_quarantine("ark.modes") == true)
                assert(ark.manager.mark_boot_stable() == true)
            )LUA",
            &err));
        host.shutdown();
    }

    // 5. Boot after clearing quarantine: all 5 first-party extensions load cleanly.
    {
        std::vector<std::string> opened;
        std::string world_bc;
        RuntimeHost host;
        const auto summary = host.start(make_host_cfg(opened, world_bc));
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(!summary.safe_mode);
        ARK_CHECK(opened.size() == 5u);
        ARK_CHECK(summary.capability_graph.has_capability("composable_modifiers"));
        ARK_CHECK(summary.capability_graph.has_capability("replay_recorder"));
        ARK_CHECK(summary.capability_graph.has_capability("world"));
        host.shutdown();
    }

}

void test_extension_capability_rollback() {
    using namespace ark::runtime;
    using namespace ark::core;
    files::ScopedTempDir workspace("ark_extension_publication");
    const auto& tmp = workspace.path();
    static const ArkModMetadata meta{"ark.registration", "Registration", "1.0.0", ARK_CAP_NONE, 0};
    static int scenario, closed, stopped;
    static bool staged;
    closed = stopped = 0;
    RuntimeHost host;
    for (scenario = 0; scenario != 4; ++scenario) {
        staged = false;
        auto config = make_test_runtime_config(tmp);
        ModManifest manifest;
        manifest.manifest_version = 3;
        manifest.id = meta.id;
        manifest.name = meta.name;
        manifest.version = SemVer{1, 0, 0};
        manifest.abi_min_packed = ARK_API_VERSION_PACKED;
        manifest.entry_script = "registration.so";
        manifest.provided_capabilities = {"manifest_fact"};
        config.first_party_extensions = {manifest};
        config.open_first_party_extension = [](const ModManifest&, LoadedFirstPartyExtension& out, std::string&) {
            out.close_library = [] { ++closed; };
            if (scenario == 0) return false;
            out.min_api_version = []() -> uint32_t { return ARK_API_VERSION_PACKED; };
            out.init = [](const ArkModContext*, const ArkHostAPI* api, const ArkModMetadata** metadata) {
                ArkModApiExport table{};
                if (!api->import_mod_api(ARK_RUNTIME_SERVICES_API_MOD_ID, ARK_RUNTIME_SERVICES_API_NAME,
                                         ARK_RUNTIME_SERVICES_API_VERSION, &table)) return false;
                const auto* services = static_cast<const ArkRuntimeServicesAPI*>(table.api_table);
                const char* tags[] = {"dynamic_fact"};
                staged = services->registry_add_host_capabilities(tags, 1) &&
                         !services->registry_has_capability(tags[0]);
                if (scenario == 1) throw std::runtime_error("partial extension");
                *metadata = &meta;
                return scenario == 3;
            };
            out.shutdown = [] { ++stopped; };
            return true;
        };
        const auto result = host.start(std::move(config));
        ARK_CHECK(host.is_started() && result.error.empty());
        const auto source = host.module_registry().capability_snapshot();
        const auto view = source->load();
        ARK_CHECK(staged == (scenario != 0));
        ARK_CHECK(view->has_capability("manifest_fact") == (scenario == 3));
        ARK_CHECK(view->has_capability("dynamic_fact") == (scenario == 3));
        ARK_CHECK(view->is_module_active(meta.id) == (scenario == 3));
        ARK_CHECK(closed == scenario + (scenario < 3));
        ARK_CHECK(!source->add_registered({"late_tag"}));
        host.crash_guard()->mark_boot_stable();
        host.shutdown();
        ARK_CHECK(closed == scenario + 1 && stopped == scenario);
        ARK_CHECK(!source->load()->has_capability("dynamic_fact"));
        ARK_CHECK(view->has_capability("dynamic_fact") == (scenario == 3));
    }
}

ARK_REGISTER_TEST(runtime_contracts, test_first_party_extension_boot_guard_and_safe_mode_lifecycle);
ARK_REGISTER_TEST(runtime_contracts, test_extension_capability_rollback);

} // namespace ark::tests
