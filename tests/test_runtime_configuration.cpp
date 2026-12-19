#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <unordered_map>

#include "ark/core/binding_profile.hpp"
#include "ark/core/loader.hpp"
#include "ark_diagnostics_api.h"
#include "ark_live_art_api.h"
#include "ark_modes_api.h"
#include "ark_partner_api.h"
#include "ark_replay_api.h"
#include "ark_story_vn_api.h"
#include "ark_updater_api.h"
#include "extensions/first_party_extensions.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "host/runtime_host.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "registry_service/registry_service.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_assert.hpp"
#include "support/test_dso.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_runtime_config.hpp"

namespace ark::tests {

namespace {

namespace fs = std::filesystem;

void check_configuration(const fs::path& root, bool enable_first_party) {
    using namespace runtime;
    const bool presentation = enable_first_party && ARK_EXT_PRESENTATION;
    const bool play = enable_first_party && ARK_EXT_PLAY;
    const bool ops = enable_first_party && ARK_EXT_OPS;
    RuntimeHostConfig config;
    if (enable_first_party) {
        configure_first_party_extensions(config);
#ifdef ARK_EXT_REPLAY_PLUGIN_PATH
        if (!config.open_first_party_extension) {
            config.open_first_party_extension = make_test_first_party_dso_opener();
        }
#endif
    }
    config.platform = "host-test";
    config.base_files_dir = root.generic_string();
    config.auto_provision_builtin_manager = false;
    config.image = std::make_unique<DummyBinaryImage>();
    config.hook_backend = std::make_unique<NullHookBackend>();
    config.storage = std::make_unique<TempDirectoryStorage>(root);

    // Failure unwinding must shut down the native owner before closing the DSO.
    ScopedDynamicLibrary standalone_replay_dso;
    RuntimeHost host;
    const auto summary = host.start(std::move(config));
    if (!summary.error.empty()) std::cerr << summary.error << '\n';
    ARK_CHECK(summary.error.empty() && host.is_started());
    auto& modules = host.module_registry();
    ARK_CHECK(modules.find("gameplay"));
    // First-party C-ABI extensions use the native loader lifecycle outside the kernel module graph.
    for (const auto* id : {"live_art", "partners", "story", "world", "modes", "replay", "diagnostics", "updater"}) {
        ARK_CHECK(modules.find(id) == nullptr);
    }

    const auto caps = host.registry_service()->host_profile().supported_capabilities;
    const auto supports = [&](std::string_view name) {
        return std::ranges::find(caps, name) != caps.end();
    };
    ARK_CHECK(supports("runtime_host_modules"));
    ARK_CHECK(supports("live_art") == presentation);
    ARK_CHECK(supports("partners") == presentation);
    ARK_CHECK(supports("world") == presentation);
    ARK_CHECK(supports("story_graph_injection") == presentation);
    ARK_CHECK(supports("custom_courses") == play);
    ARK_CHECK(supports("replay_recorder") == play);
    ARK_CHECK(supports("diagnostics_collector") == ops);
    ARK_CHECK(supports("community_updater") == ops);

    auto& bus = host.loader()->mod_bus();
    ArkModApiExport live_art{}, partners{}, story_vn{}, modes{}, replay{}, diagnostics{}, updater{};
    ARK_CHECK(bus.import_native_api("ark", "live_art", ARK_LIVE_ART_API_VERSION, &live_art) == presentation);
    ARK_CHECK(bus.import_native_api(ARK_PARTNER_API_MOD_ID, ARK_PARTNER_API_NAME, ARK_PARTNER_API_VERSION, &partners) == presentation);
    ARK_CHECK(bus.import_native_api(ARK_STORY_VN_API_MOD_ID, ARK_STORY_VN_API_NAME, 0, &story_vn) == presentation);
    ARK_CHECK(bus.import_native_api("ark", "modes", 0x00010000u, &modes) == play);
    ARK_CHECK(bus.import_native_api("ark", "replay", ARK_REPLAY_API_VERSION, &replay) == play);
    ARK_CHECK(bus.import_native_api(ARK_DIAGNOSTICS_API_MOD_ID, ARK_DIAGNOSTICS_API_NAME, ARK_DIAGNOSTICS_API_VERSION, &diagnostics) == ops);
    ARK_CHECK(bus.import_native_api(ARK_UPDATER_API_MOD_ID, ARK_UPDATER_API_NAME, ARK_UPDATER_API_VERSION, &updater) == ops);

    std::string script = "local presentation = ";
    script += presentation ? "true\n" : "false\n";
    script += play ? "local play = true\n" : "local play = false\n";
    script += ops ? "local ops = true\n" : "local ops = false\n";
    script += R"LUA(
        assert(type(ark.ui.tree) == "table")
        assert(type(ark.scenes) == "table")
        for _, name in ipairs({"live_art", "partners", "story", "world"}) do
            assert((type(ark[name]) == "table") == presentation, name)
        end
        for _, name in ipairs({"modes", "replay"}) do
            assert((type(ark[name]) == "table") == play, name)
        end
        for _, name in ipairs({"diagnostics", "updater"}) do
            assert((type(ark[name]) == "table") == ops, name)
        end
    )LUA";
    std::string error;
    auto run = [&](std::string_view lua) {
        const bool ok = host.lua_host()->execute_script("test.runtime_configuration", 0, lua, &error);
        if (!ok) std::cerr << error << '\n';
        return ok;
    };
    ARK_CHECK(run(script));

    if (play) {
        ARK_CHECK(modes.api_version >= ARK_MODES_API_MODIFIER_VISITOR_VERSION);
        ARK_CHECK(modes.struct_size >= sizeof(ArkModesAPI));
        modules.notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
        host.lua_host()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        host.loader()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        const auto& modes_api = *static_cast<const ArkModesAPI*>(modes.api_table);
        const auto& replay_api = *static_cast<const ArkReplayAPI*>(replay.api_table);
        host.main_thread()->bind_current_thread_as_main();
        ARK_CHECK(modes_api.set_modifier_enabled("ark:mirror", true, false));
        replay_api.set_auto_record(true);
        modules.events().publish(ChartReadyEvent{
            RuntimeChartEvent{nullptr, kInvalidNodeHandle, "fixture", 2, 17}});
        ARK_CHECK(run(R"LUA(
            local result = assert(ark.replay.stop_recording(false))
            assert(result.song_id == "fixture" and result.chart_revision == 17)
            assert(#result.active_modifiers == 1 and result.active_modifiers[1] == "ark:mirror")
        )LUA"));
        ARK_CHECK(run(R"LUA(
            assert(ark.replay.start_recording("fixture", 2, 18))
            local result = assert(ark.replay.stop_recording(false))
            assert(result.chart_revision == 18 and result.active_modifiers[1] == "ark:mirror")
        )LUA"));
    }

    if (!play) {
#ifdef ARK_EXT_REPLAY_PLUGIN_PATH
        // M8.4: Even in a pure kernel-only build (ARK_EXT_PLAY=OFF), standalone C-ABI replay
        // shared library dynamically loads via ArkHostAPI v0.7 and provides ("ark", "replay").
        std::string dso_err;
        ARK_CHECK(standalone_replay_dso.open(ARK_EXT_REPLAY_PLUGIN_PATH, &dso_err));
        auto min_ver = standalone_replay_dso.symbol<ArkModApiVersionFn>("ark_mod_min_api_version");
        auto init_fn = standalone_replay_dso.symbol<ArkModInitFn>("ark_mod_init");
        auto shutdown_fn = standalone_replay_dso.symbol<ArkModShutdownFn>("ark_mod_shutdown");
        ARK_CHECK(min_ver && init_fn && shutdown_fn);
        ARK_CHECK(min_ver() == ARK_API_MAKE_VERSION(2u, 0u));

        core::ModManifest mf;
        mf.id = "ark.replay";
        mf.name = "Ark Replay & Ghost Extension";
        mf.version = {1, 0, 0};
        mf.capabilities = static_cast<uint32_t>(ARK_CAP_HUD_OVERLAY | ARK_CAP_TIMELINE_CONTROL | ARK_CAP_SONG_SELECT);
        std::string load_err;
        ARK_CHECK(host.loader()->initialize_first_party_extension(mf, init_fn, shutdown_fn, load_err));
        ARK_CHECK(bus.import_native_api("ark", "replay", ARK_REPLAY_API_VERSION, &replay));
        const auto* rapi = static_cast<const ArkReplayAPI*>(replay.api_table);
        ARK_CHECK(rapi && rapi->is_ready && rapi->is_ready());
        ARK_CHECK(rapi->start_recording("kernel_only_song", 2));
        ARK_CHECK(rapi->is_recording());
        char saved_id[128]{};
        ARK_CHECK(rapi->stop_and_save_recording(saved_id, sizeof(saved_id)));
        ARK_CHECK(saved_id[0] != '\0');
        // M9.2: Loading standalone ark_replay_ext dynamically exposes `ark.replay.*` to Lua even in kernel-only builds!
        ARK_CHECK(run(R"LUA(
            assert(type(ark.replay) == "table" and ark.replay.is_ready())
            assert(ark.replay.start_recording("kernel_lua_song", 2, 5))
            local s = assert(ark.replay.stop_recording(false))
            assert(s.song_id == "kernel_lua_song" and s.chart_revision == 5)
        )LUA"));
#endif
    }

    host.shutdown();
    ARK_CHECK(!modules.is_started() && modules.module_count() == 0);
    ARK_CHECK(!bus.import_native_api("ark", "live_art", 0, &live_art));
    ARK_CHECK(!bus.import_native_api(ARK_PARTNER_API_MOD_ID, ARK_PARTNER_API_NAME, 0, &partners));
    ARK_CHECK(!bus.import_native_api(ARK_STORY_VN_API_MOD_ID, ARK_STORY_VN_API_NAME, 0, &story_vn));
    ARK_CHECK(!bus.import_native_api("ark", "modes", 0, &modes));
    ARK_CHECK(!bus.import_native_api("ark", "replay", 0, &replay));
    standalone_replay_dso.close();
}

} // namespace

void test_runtime_selected_configuration() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = fs::temp_directory_path() / ("ark-runtime-selected-" + std::to_string(stamp));
    check_configuration(root, true);
    std::error_code ec;
    fs::remove_all(root, ec);
}

void test_runtime_kernel_only_configuration() {
    if constexpr (ARK_EXT_PRESENTATION || ARK_EXT_PLAY || ARK_EXT_OPS) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto root = fs::temp_directory_path() / ("ark-runtime-kernel-" + std::to_string(stamp));
        check_configuration(root, false);
        std::error_code ec;
        fs::remove_all(root, ec);
    }
}

void test_module_manifest_single_source_invariants() {
    using namespace runtime;

    // 1. Generated ModuleManifest table invariants (single source of truth from module.yaml)
    static_assert(!manifests::kAllManifests.empty());
    static_assert(manifests::kExtensionModuleCount == 0u);
    static_assert(manifests::kAllManifests.size() ==
                  manifests::kKernelModuleCount + manifests::kExtensionModuleCount);

    std::unordered_map<std::string_view, size_t> topo_index;
    for (size_t i = 0; i < manifests::kAllManifests.size(); ++i) {
        const ModuleManifest* m = manifests::kAllManifests[i];
        ARK_CHECK(m != nullptr && !m->id.empty());
        ARK_CHECK(manifests::find_module_manifest(m->id) == m);
        ARK_CHECK(topo_index.emplace(m->id, i).second);
        if (m->kind == ModuleKind::Kernel) {
            ARK_CHECK(m->group.empty());
        } else {
            ARK_CHECK(m->group == "presentation" || m->group == "play");
        }
    }

    std::unordered_map<std::string_view, std::string_view> providers;
    for (const ModuleManifest* m : manifests::kAllManifests) {
        for (const auto port : m->provides_ports) {
            ARK_CHECK(providers.emplace(port, m->id).second);
        }
    }

    for (size_t i = 0; i < manifests::kAllManifests.size(); ++i) {
        const ModuleManifest* m = manifests::kAllManifests[i];
        auto check_target = [&](std::string_view dep) {
            ARK_CHECK(dep != m->id);
            const auto it = topo_index.find(dep);
            ARK_CHECK(it != topo_index.end());
            if (m->kind == ModuleKind::Kernel) {
                ARK_CHECK(manifests::kAllManifests[it->second]->kind == ModuleKind::Kernel);
            }
        };

        // Build visibility is disjoint. Only the startup graph constrains
        // factory order, hook phases and reverse teardown.
        std::set<std::string_view> links;
        for (auto bucket : {m->public_depends, m->private_depends}) {
            for (const auto dep : bucket) {
                ARK_CHECK(links.insert(dep).second);
                check_target(dep);
            }
        }
        auto check_startup = [&](std::string_view dep) {
            check_target(dep);
            ARK_CHECK(topo_index.contains(dep));
            const size_t index = topo_index.at(dep);
            ARK_CHECK(index < i);
            ARK_CHECK(manifests::kAllManifests[index]->boot_phase <= m->boot_phase);
        };
        std::set<std::string_view> ordered;
        for (const auto dep : m->depends_on) {
            ARK_CHECK(ordered.insert(dep).second);
            check_startup(dep);
        }
        std::set<std::string_view> ports;
        for (auto bucket : {m->requires_ports, m->optional_ports}) {
            for (const auto port : bucket) {
                ARK_CHECK(ports.insert(port).second);
                ARK_CHECK(providers.contains(port));
                check_startup(providers.at(port));
            }
        }

        auto is_valid_binding_key = [](std::string_view key) noexcept {
            return key.starts_with("symbol:") || key.starts_with("vtable_slot:") ||
                   key.starts_with("struct_offset:") || key.starts_with("data_rva:") ||
                   key.starts_with("rtti:") || key.starts_with("code_patch:");
        };
        for (const std::string_view key : m->required_binding_keys) {
            ARK_CHECK(is_valid_binding_key(key));
        }
        for (const auto& cap_spec : m->capability_binding_keys) {
            ARK_CHECK(!cap_spec.capability.empty());
            ARK_CHECK(std::ranges::find(m->declared_capabilities, cap_spec.capability) !=
                      m->declared_capabilities.end());
            for (const std::string_view key : cap_spec.required_binding_keys) {
                ARK_CHECK(is_valid_binding_key(key));
            }
        }
    }

    // 2. Live RuntimeHost registration: every built-in IRuntimeModule is backed by its manifest
    //    and every runtime capability it reports is declared in its manifest.
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = fs::temp_directory_path() / ("ark-module-manifests-" + std::to_string(stamp));
    RuntimeHostConfig config;
    configure_first_party_extensions(config);
    config.platform = "host-test";
    config.base_files_dir = root.generic_string();
    config.auto_provision_builtin_manager = false;
    config.image = std::make_unique<DummyBinaryImage>();
    config.hook_backend = std::make_unique<NullHookBackend>();
    config.storage = std::make_unique<TempDirectoryStorage>(root);

    RuntimeHost host;
    const auto summary = host.start(std::move(config));
    ARK_CHECK(summary.error.empty() && host.is_started());
    auto& modules = host.module_registry();
    const auto order = modules.startup_order();
    ARK_CHECK(order.size() >= manifests::kKernelModuleCount);

    for (size_t i = 0; i < manifests::kKernelModuleCount; ++i) {
        ARK_CHECK(order[i] == manifests::kAllManifests[i]->id);
    }
    for (const std::string_view mod_id : order) {
        const IRuntimeModule* mod = modules.find(mod_id);
        ARK_CHECK(mod != nullptr);
        const ModuleManifest* mf = mod->manifest();
        ARK_CHECK(mf != nullptr);
        ARK_CHECK(mf == manifests::find_module_manifest(mod_id));
        ARK_CHECK(mod->id() == mf->id);
        ARK_CHECK(mod->required_in_safe_mode() == mf->required_in_safe_mode);

        const auto runtime_deps = mod->depends_on();
        ARK_CHECK(runtime_deps.size() == mf->depends_on.size());
        for (size_t idx = 0; idx < runtime_deps.size(); ++idx) {
            ARK_CHECK(runtime_deps[idx] == mf->depends_on[idx]);
        }

        const auto runtime_caps = mod->provided_capabilities();
        for (const std::string& cap : runtime_caps) {
            const bool declared =
                std::ranges::find(mf->declared_capabilities, std::string_view(cap)) !=
                mf->declared_capabilities.end();
            ARK_CHECK(declared);
        }
    }

    host.shutdown();
    std::error_code ec;
    fs::remove_all(root, ec);
}

void test_extension_manifest_v3_and_unified_topo_loader() {
    using namespace ark::core;
    using namespace ark::runtime;

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("ark-m103-ext-v3-" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    // 1. configure_first_party_extensions() sources directly from extensions/*/mod.json (Manifest v3)
    {
        RuntimeHostConfig probe_cfg;
        configure_first_party_extensions(probe_cfg);
        const size_t expected_count =
            (ARK_EXT_PRESENTATION ? 4u : 0u) +
            (ARK_EXT_PLAY ? 2u : 0u) + (ARK_EXT_OPS ? 2u : 0u);
        ARK_CHECK(probe_cfg.first_party_extensions.size() == expected_count);
        for (const auto& mf : probe_cfg.first_party_extensions) {
            ARK_CHECK(mf.manifest_version == 3u);
            const bool needs_scene_init = mf.id == "ark.partners" || mf.id == "ark.live_art";
            const bool needs_v21 = mf.id == "ark.story" || mf.id == "ark.updater";
            const uint32_t minor = needs_scene_init ? 2u : needs_v21 ? 1u : 0u;
            ARK_CHECK(mf.abi_min == "2." + std::to_string(minor));
            ARK_CHECK(mf.abi_min_packed == ARK_API_MAKE_VERSION(2u, minor));
            ARK_CHECK(!mf.provided_capabilities.empty());
            if (mf.id == "ark.story") {
                ARK_CHECK(mf.dependencies.size() == 1u && mf.dependencies[0].id == "ark.live_art");
                ARK_CHECK(!mf.required_binding_keys.empty());
            } else if (mf.id == "ark.replay") {
                ARK_CHECK(mf.dependencies.size() == 1u && mf.dependencies[0].id == "ark.modes");
            } else if (mf.id == "ark.partners") {
                ARK_CHECK(!mf.required_binding_keys.empty());
            }
            if (probe_cfg.open_first_party_extension) {
                LoadedFirstPartyExtension entry;
                std::string error;
                ARK_CHECK(probe_cfg.open_first_party_extension(mf, entry, error));
                ARK_CHECK(entry.min_api_version && entry.min_api_version() == ARK_API_MAKE_VERSION(2u, 0u));
                ARK_CHECK(entry.init && entry.shutdown && !entry.close_library);
            }
        }
        if (probe_cfg.open_first_party_extension) {
            ModManifest unknown;
            unknown.id = "ark.unknown_test_extension";
            LoadedFirstPartyExtension entry;
            std::string error;
            ARK_CHECK(!probe_cfg.open_first_party_extension(unknown, entry, error));
            ARK_CHECK(!error.empty() && !entry.init);
        }
    }

    // 2. Reverse-order Kahn topological sort + pre-flight abi_min/cycle/missing-dep rejection
    //    proves ordering comes purely from Manifest v3 `depends`, NEVER registration order.
    {
        const fs::path sub = root / "kahn_reverse";
        fs::create_directories(sub, ec);

        auto parse_v3 = [](std::string_view json) -> ModManifest {
            std::string err;
            auto parsed = ModScanner::parse_manifest_json(json, "", &err);
            if (!parsed) {
                throw std::runtime_error("Manifest v3 parse failed in test: " + err);
            }
            return std::move(parsed->manifest);
        };

        std::vector<ModManifest> reversed;
        // Deliberately push dependents BEFORE dependencies!
        reversed.push_back(parse_v3(R"({
            "manifest_version": 3, "id": "ark.story", "name": "Story", "version": "1.0.0",
            "loader_api": "^1.2.0", "abi_min": "2.1", "entry_script": "libark_story_ext.so",
            "permissions": ["vfs_overlay", "hud_overlay", "story_script", "audio_control", "song_select", "native_hook"],
            "depends": ["ark.live_art"], "provided_capabilities": ["story_graph_injection"]
        })"));
        reversed.push_back(parse_v3(R"({
            "manifest_version": 3, "id": "ark.replay", "name": "Replay", "version": "1.0.0",
            "loader_api": "^1.2.0", "abi_min": "2.0", "entry_script": "libark_replay_ext.so",
            "permissions": ["hud_overlay", "timeline_control", "song_select"],
            "depends": ["ark.modes"], "provided_capabilities": ["replay_recorder"]
        })"));
        reversed.push_back(parse_v3(R"({
            "manifest_version": 3, "id": "ark.live_art", "name": "LiveArt", "version": "1.0.0",
            "loader_api": "^1.2.0", "abi_min": "2.2", "entry_script": "libark_live_art_ext.so",
            "permissions": ["hud_overlay", "native_hook", "song_select"],
            "depends": [], "provided_capabilities": ["live_art"]
        })"));
        reversed.push_back(parse_v3(R"({
            "manifest_version": 3, "id": "ark.modes", "name": "Modes", "version": "1.0.0",
            "loader_api": "^1.2.0", "abi_min": "2.0", "entry_script": "libark_modes_ext.so",
            "permissions": ["hud_overlay", "custom_chart", "song_select"],
            "depends": [], "provided_capabilities": ["custom_courses"]
        })"));
        // Invalid extras that must degrade cleanly BEFORE dlopen:
        reversed.push_back(parse_v3(R"({
            "manifest_version": 3, "id": "ext.legacy_abi", "name": "LegacyABI", "version": "1.0.0",
            "loader_api": "^1.2.0", "abi_min": "1.2", "entry_script": "liblegacy.so",
            "permissions": [], "depends": [], "provided_capabilities": ["legacy_cap"]
        })"));
        reversed.push_back(parse_v3(R"({
            "manifest_version": 3, "id": "ext.future_abi", "name": "FutureABI", "version": "1.0.0",
            "loader_api": "^1.2.0", "abi_min": "2.99", "entry_script": "libfuture.so",
            "permissions": [], "depends": [], "provided_capabilities": ["future_cap"]
        })"));
        reversed.push_back(parse_v3(R"({
            "manifest_version": 3, "id": "ext.orphan", "name": "Orphan", "version": "1.0.0",
            "loader_api": "^1.2.0", "abi_min": "2.0", "entry_script": "liborphan.so",
            "permissions": [], "depends": ["ext.nonexistent"], "provided_capabilities": ["orphan_cap"]
        })"));
        reversed.push_back(parse_v3(R"({
            "manifest_version": 3, "id": "ext.cyc_a", "name": "CycA", "version": "1.0.0",
            "loader_api": "^1.2.0", "abi_min": "2.0", "entry_script": "libcyca.so",
            "permissions": [], "depends": ["ext.cyc_b"], "provided_capabilities": ["cyc_a_cap"]
        })"));
        reversed.push_back(parse_v3(R"({
            "manifest_version": 3, "id": "ext.cyc_b", "name": "CycB", "version": "1.0.0",
            "loader_api": "^1.2.0", "abi_min": "2.0", "entry_script": "libcycb.so",
            "permissions": [], "depends": ["ext.cyc_a"], "provided_capabilities": ["cyc_b_cap"]
        })"));

        std::vector<std::string> open_order;
        auto real_opener = make_test_first_party_dso_opener();

        RuntimeHostConfig cfg;
        cfg.first_party_extensions = std::move(reversed);
        cfg.open_first_party_extension = [&](const ModManifest& mf, LoadedFirstPartyExtension& out, std::string& err) {
            open_order.push_back(mf.id);
            return real_opener(mf, out, err);
        };
        cfg.platform = "host-test";
        cfg.base_files_dir = sub.generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.image = std::make_unique<DummyBinaryImage>();
        cfg.hook_backend = std::make_unique<NullHookBackend>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(sub);

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(summary.error.empty() && host.is_started());

        auto pos_of = [&](std::string_view id) -> size_t {
            for (size_t i = 0; i < open_order.size(); ++i) {
                if (open_order[i] == id) return i;
            }
            return open_order.size();
        };
        // Only the 4 valid extensions were opened, strictly in Kahn dependency order!
        ARK_CHECK(open_order.size() == 4u);
        ARK_CHECK(pos_of("ark.live_art") < pos_of("ark.story"));
        ARK_CHECK(pos_of("ark.modes") < pos_of("ark.replay"));

        // Invalid extensions NEVER reached dlopen and were recorded as degraded in CapabilityGraph!
        for (const char* bad_id : {"ext.legacy_abi", "ext.future_abi", "ext.orphan", "ext.cyc_a", "ext.cyc_b"}) {
            ARK_CHECK(pos_of(bad_id) == open_order.size());
            ARK_CHECK(summary.capability_graph.is_module_degraded(bad_id));
        }
        ARK_CHECK(summary.capability_graph.is_capability_degraded("legacy_cap"));
        ARK_CHECK(summary.capability_graph.is_capability_degraded("future_cap"));
        ARK_CHECK(summary.capability_graph.is_capability_degraded("orphan_cap"));
        ARK_CHECK(summary.capability_graph.is_capability_degraded("cyc_a_cap"));
        ARK_CHECK(summary.has_capability("story_graph_injection"));
        ARK_CHECK(summary.has_capability("replay_recorder"));
        host.shutdown();
    }

    // 3. Unified third-party native extension path through HotReloadManager:
    //    missing required_binding_keys degrades to DegradedMissingBindings BEFORE load_native_mod,
    //    while a satisfied third-party Manifest v3 native extension loads and contributes capabilities!
    {
        const fs::path sub = root / "third_party_v3";
        const fs::path prof_dir = sub / "profiles";
        const fs::path mods_dir = sub / "mods";
        fs::create_directories(prof_dir, ec);
        fs::create_directories(mods_dir / "ext.tp_degraded", ec);
        fs::create_directories(mods_dir / "ext.tp_ok", ec);

        const BindingProfile* base_prof = BindingProfileLoader::baseline_profile();
        ARK_CHECK(base_prof != nullptr);
        BindingProfile partial = *base_prof;
        partial.profile_id = "android-arm64-m103-tp";
        partial.build_id = "11223344556677889900aabbccddeeff11223344";
        partial.symbols["GameModel::seek"].disabled = true;
        {
            std::ofstream ofs(prof_dir / "partial.profile.json");
            ofs << partial.to_json();
        }
        {
            std::ofstream ofs(mods_dir / "ext.tp_degraded" / "mod.json");
            ofs << R"({
                "manifest_version": 3,
                "id": "ext.tp_degraded",
                "name": "Third Party Degraded Native",
                "version": "1.0.0",
                "loader_api": "^1.2.0",
                "abi_min": "2.0",
                "entry_script": "libtp_degraded.so",
                "permissions": [],
                "depends": [],
                "required_binding_keys": ["symbol:GameModel::seek"],
                "provided_capabilities": ["tp_degraded_cap"]
            })";
        }
        {
            std::ofstream ofs(mods_dir / "ext.tp_ok" / "mod.json");
            ofs << R"({
                "manifest_version": 3,
                "id": "ext.tp_ok",
                "name": "Third Party Active Native",
                "version": "1.0.0",
                "loader_api": "^1.2.0",
                "abi_min": "2.0",
                "entry_script": "libtp_ok.so",
                "permissions": [],
                "depends": [],
                "required_binding_keys": ["struct_offset:StorySeams.StoryEntryIdOffset"],
                "provided_capabilities": ["tp_active_cap"]
            })";
        }

        RuntimeHostConfig cfg;
        cfg.platform = "android-arm64";
        cfg.arch = "arm64-v8a";
        cfg.base_files_dir = sub.generic_string();
        cfg.profiles_dir = prof_dir.generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.enforce_binding_coverage = true;
        cfg.image = std::make_unique<DummyBinaryImage>(partial.build_id, "libcocos2dcpp.so", 0x100000);
        cfg.hook_backend = std::make_unique<NullHookBackend>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(sub);

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(summary.error.empty() && host.is_started());

        // Exercise HotReloadManager's unified Manifest v3 third-party native extension pre-flight
        // directly against the live ModuleRegistry (with enforce_binding_coverage active).
        std::vector<std::string> native_loader_calls;
        HotReloadConfig hrc;
        hrc.mods_root_dir = mods_dir.generic_string();
        hrc.module_registry = &host.module_registry();
        hrc.published_capabilities = host.module_registry().capability_snapshot();
        hrc.enforce_permission_consent = false;
        hrc.load_native_mod = [&](const core::ModManifest& m, std::string&) -> bool {
            native_loader_calls.push_back(m.id);
            return true;
        };
        HotReloadManager hrm(std::move(hrc));
        const auto reload = hrm.load_initial_mods();
        ARK_CHECK(reload.discovered == 2u && reload.loaded == 1u && reload.quarantined == 0u);

        // ext.tp_degraded NEVER reached load_native_mod (and was NOT falsely quarantined);
        // ext.tp_ok loaded and joined CapabilityGraph + HostProfile!
        ARK_CHECK(native_loader_calls.size() == 1u && native_loader_calls[0] == "ext.tp_ok");
        const auto& cg = host.module_registry().capability_graph();
        const auto* deg_node = cg.find_module("ext.tp_degraded");
        ARK_CHECK(deg_node && deg_node->state == ModuleActivationState::DegradedMissingBindings);
        ARK_CHECK(deg_node && deg_node->missing_bindings.size() == 1u &&
                  deg_node->missing_bindings[0] == "symbol:GameModel::seek");
        ARK_CHECK(cg.is_capability_degraded("tp_degraded_cap"));

        const auto* ok_node = cg.find_module("ext.tp_ok");
        ARK_CHECK(ok_node && ok_node->is_active());
        ARK_CHECK(cg.has_capability("tp_active_cap"));
        ARK_CHECK(host.registry_service()->has_host_capability("tp_active_cap"));
        ARK_CHECK(!host.registry_service()->has_host_capability("tp_degraded_cap"));
        host.shutdown();
    }

    fs::remove_all(root, ec);
}

void test_native_extension_pre_init_abi_rejection() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path root = fs::temp_directory_path() / "ark_test_pre_init_abi_rejection";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    auto make_manifest = [](std::string id, std::string abi_min, std::string cap) {
        ModManifest m{};
        m.manifest_version = 3;
        m.id = std::move(id);
        m.name = m.id;
        m.version = {1, 0, 0};
        m.loader_api = "^1.2.0";
        m.loader_api_range = SemVerRange::parse(m.loader_api);
        m.abi_min = std::move(abi_min);
        m.abi_min_packed = ModManifest::parse_abi_version(m.abi_min);
        m.provided_capabilities = {std::move(cap)};
        return m;
    };

    static bool forbidden_init_called = false;
    static bool valid_init_called = false;
    static bool valid_shutdown_called = false;
    static const ArkModMetadata kValidMeta{"ark.abi_valid", "ark.abi_valid", "1.0.0", 0u, 0};

    forbidden_init_called = false;
    valid_init_called = false;
    valid_shutdown_called = false;

    auto forbidden_init = [](const ArkModContext*, const ArkHostAPI*, const ArkModMetadata**) -> bool {
        forbidden_init_called = true;
        return true;
    };
    auto noop_shutdown = []() {};
    auto valid_init = [](const ArkModContext*, const ArkHostAPI*, const ArkModMetadata** out_meta) -> bool {
        valid_init_called = true;
        if (out_meta) *out_meta = &kValidMeta;
        return true;
    };
    auto valid_shutdown = []() { valid_shutdown_called = true; };

    auto abi_v1 = []() -> uint32_t { return ARK_API_MAKE_VERSION(1u, 0u); };
    auto abi_v3 = []() -> uint32_t { return ARK_API_MAKE_VERSION(3u, 0u); };
    auto abi_v2_99 = []() -> uint32_t { return ARK_API_MAKE_VERSION(2u, 99u); };
    auto abi_v2_2 = []() -> uint32_t { return ARK_API_MAKE_VERSION(2u, 2u); };
    auto abi_v2_0 = []() -> uint32_t { return ARK_API_MAKE_VERSION(2u, 0u); };

    int closed_count = 0;

    RuntimeHostConfig cfg;
    cfg.first_party_extensions = {
        make_manifest("ark.abi_missing_fn", "2.0", "cap_missing_fn"),
        make_manifest("ark.abi_v1_binary", "2.0", "cap_v1_binary"),
        make_manifest("ark.abi_v3_binary", "2.0", "cap_v3_binary"),
        make_manifest("ark.abi_v2_99_binary", "2.0", "cap_v2_99_binary"),
        make_manifest("ark.abi_exceeds_manifest", "2.0", "cap_exceeds_manifest"),
        make_manifest("ark.abi_valid", "2.0", "cap_valid"),
    };
    cfg.open_first_party_extension = [&](const ModManifest& mf,
                                         LoadedFirstPartyExtension& out,
                                         std::string& /*err*/) -> bool {
        out.init = forbidden_init;
        out.shutdown = noop_shutdown;
        out.close_library = [&]() { ++closed_count; };
        if (mf.id == "ark.abi_missing_fn") {
            out.min_api_version = nullptr;
            return true;
        }
        if (mf.id == "ark.abi_v1_binary") {
            out.min_api_version = abi_v1;
            return true;
        }
        if (mf.id == "ark.abi_v3_binary") {
            out.min_api_version = abi_v3;
            return true;
        }
        if (mf.id == "ark.abi_v2_99_binary") {
            out.min_api_version = abi_v2_99;
            return true;
        }
        if (mf.id == "ark.abi_exceeds_manifest") {
            out.min_api_version = abi_v2_2;
            return true;
        }
        if (mf.id == "ark.abi_valid") {
            out.min_api_version = abi_v2_0;
            out.init = valid_init;
            out.shutdown = valid_shutdown;
            return true;
        }
        return false;
    };
    cfg.platform = "host-test";
    cfg.base_files_dir = root.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::make_unique<DummyBinaryImage>();
    cfg.hook_backend = std::make_unique<NullHookBackend>();
    cfg.storage = std::make_unique<TempDirectoryStorage>(root);

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());

    // None of the 5 unverified/incompatible binaries may ever reach ark_mod_init().
    ARK_CHECK(!forbidden_init_called);
    ARK_CHECK(valid_init_called);
    ARK_CHECK(closed_count == 5);

    const std::string host_abi = std::to_string(ARK_API_VERSION_MAJOR) + "." + std::to_string(ARK_API_VERSION_MINOR);

    const auto* n_missing = summary.capability_graph.find_module("ark.abi_missing_fn");
    ARK_CHECK(n_missing && n_missing->state == ModuleActivationState::DegradedHookFailed);
    ARK_CHECK(n_missing->reason.find("ark_mod_min_api_version") != std::string::npos);
    ARK_CHECK(n_missing->reason.find("host ABI " + host_abi) != std::string::npos);

    const auto* n_v1 = summary.capability_graph.find_module("ark.abi_v1_binary");
    ARK_CHECK(n_v1 && n_v1->state == ModuleActivationState::DegradedHookFailed);
    ARK_CHECK(n_v1->reason.find("1.0") != std::string::npos &&
              n_v1->reason.find("host ABI " + host_abi) != std::string::npos);

    const auto* n_v3 = summary.capability_graph.find_module("ark.abi_v3_binary");
    ARK_CHECK(n_v3 && n_v3->state == ModuleActivationState::DegradedHookFailed);
    ARK_CHECK(n_v3->reason.find("3.0") != std::string::npos &&
              n_v3->reason.find("host ABI " + host_abi) != std::string::npos);

    const auto* n_v299 = summary.capability_graph.find_module("ark.abi_v2_99_binary");
    ARK_CHECK(n_v299 && n_v299->state == ModuleActivationState::DegradedHookFailed);
    ARK_CHECK(n_v299->reason.find("2.99") != std::string::npos &&
              n_v299->reason.find("host ABI " + host_abi) != std::string::npos);

    const auto* n_exceeds = summary.capability_graph.find_module("ark.abi_exceeds_manifest");
    ARK_CHECK(n_exceeds && n_exceeds->state == ModuleActivationState::DegradedHookFailed);
    ARK_CHECK(n_exceeds->reason.find("2.2") != std::string::npos &&
              n_exceeds->reason.find("2.0") != std::string::npos);

    ARK_CHECK(summary.is_module_active("ark.abi_valid"));
    ARK_CHECK(summary.has_capability("cap_valid"));

    host.shutdown();
    ARK_CHECK(valid_shutdown_called);
    ARK_CHECK(closed_count == 6);
    fs::remove_all(root, ec);
}

void test_module_stage_rollback_and_restart() {
    using namespace runtime;
    enum class Fault { None, Bind, Reject, Init, Hook, Runtime, Gl, Cancel };
    struct Provider { int value = 71; };
    struct Consumer {};
    struct State {
        Fault fault = Fault::None;
        int ticks = 0;
        int runtime = 0;
        int gl = 0;
        int hooks = 0;
        std::string stopped;
        std::vector<ModuleStage> observed;
    } state;
    static constexpr std::array<std::string_view, 1> after{"provider"};
    static constexpr std::array<std::string_view, 1> caps{"test.deferred"};
    static constexpr ModuleManifest consumer{
        .id = "consumer", .depends_on = after, .declared_capabilities = caps, .boot_phase = 1};
    static constexpr ModuleManifest provider{.id = "provider"};

    struct Probe final : ManifestRuntimeModule {
        Probe(const ModuleManifest& mf, ModuleRegistry& reg, State& state)
            : ManifestRuntimeModule(mf), registry(reg), seen(state) {}

        void bind_dependencies(const ServiceLocator& services, const core::CoreFacetBundle&) override {
            if (id() != "consumer") return;
            seen.observed.push_back(registry.stage(id()).value());
            borrowed = services.get<Provider>();
            if (seen.fault == Fault::Bind) throw std::runtime_error("bad binding");
        }
        bool on_init(RuntimeContext& ctx) override {
            if (id() == "provider") {
                ctx.publish->provide_service(&service);
                return true;
            }
            seen.observed.push_back(registry.stage(id()).value());
            ARK_EXPECT(borrowed && borrowed->value == 71);
            ARK_EXPECT(!registry.is_module_active(id()));
            ARK_EXPECT(!registry.start(ctx).ok);
            ctx.publish->provide_service(&marker);
            ctx.publish->set_flag("probe.flag", true);
            subs.subscribe<FrameTickEvent>(*ctx.events, [this](const auto&) { ++seen.ticks; });
            if (seen.fault == Fault::Init) throw std::runtime_error("bad init");
            if (seen.fault == Fault::Cancel) registry.shutdown();
            return seen.fault != Fault::Reject;
        }
        bool install_hooks(RuntimeContext&) override {
            if (id() != "consumer") return true;
            ++seen.hooks;
            if (seen.fault == Fault::Hook) throw std::runtime_error("bad hooks");
            return true;
        }
        void on_runtime_ready(RuntimeContext& ctx) override {
            if (id() != "consumer") return;
            ++seen.runtime;
            registry.notify_runtime_ready(ctx);
            if (seen.fault == Fault::Runtime) throw std::runtime_error("bad runtime");
        }
        void on_gl_ready(RuntimeContext& ctx) override {
            if (id() != "consumer") return;
            ++seen.gl;
            registry.notify_gl_ready(ctx);
            if (seen.fault == Fault::Gl) throw std::runtime_error("bad gl");
        }
        void shutdown() override {
            ARK_EXPECT(registry.stage(id()) == ModuleStage::Stopping);
            ARK_EXPECT(!registry.is_started() && !registry.is_module_active(id()));
            ARK_EXPECT(!registry.service<Consumer>() && !registry.flag("probe.flag"));
            if (id() == "consumer") {
                ARK_EXPECT(borrowed && borrowed == registry.service<Provider>() && borrowed->value == 71);
                borrowed = nullptr;
                seen.stopped += "C";
            } else {
                ARK_EXPECT(!registry.service<Provider>());
                seen.stopped += "P";
            }
            subs.clear();
            registry.shutdown();
        }

        ModuleRegistry& registry;
        State& seen;
        Provider service;
        Provider* borrowed = nullptr;
        Consumer marker;
        EventSubscriptionScope subs;
    };

    ModuleRegistry reg;
    RuntimeContext ctx;
    ARK_CHECK(reg.register_module(std::make_unique<Probe>(consumer, reg, state)));
    ARK_CHECK(reg.register_module(std::make_unique<Probe>(provider, reg, state)));
    ARK_CHECK(reg.stage("consumer") == ModuleStage::Registered && !reg.stage("missing"));
    ctx.defer_phase1_hooks_to_gl_ready = true;
    for (const auto fault : {Fault::Bind, Fault::Reject, Fault::Init, Fault::Cancel,
                             Fault::Runtime, Fault::Hook, Fault::Gl, Fault::None}) {
        state = {};
        state.fault = fault;
        const auto result = reg.start(ctx);
        ARK_CHECK(!ctx.publish);
        if (fault == Fault::Bind) {
            ARK_CHECK((state.observed == std::vector{ModuleStage::Binding}));
        } else {
            ARK_CHECK((state.observed == std::vector{ModuleStage::Binding, ModuleStage::Bound}));
        }
        if (fault == Fault::Bind || fault == Fault::Reject || fault == Fault::Init || fault == Fault::Cancel) {
            ARK_CHECK(!result.ok && !result.error.empty());
        } else {
            ARK_CHECK(result.ok && result.deferred_hook_modules == 1);
            ARK_CHECK(reg.start(ctx).ok && reg.has_pending_deferred_hooks());
            ARK_CHECK(reg.stage("provider") == ModuleStage::Initialized);
            ARK_CHECK(reg.stage("consumer") == ModuleStage::Deferred);
            ARK_CHECK(!reg.is_module_active("provider") && !reg.is_module_active("consumer"));
            ARK_CHECK(reg.service<Consumer>() && reg.flag("probe.flag"));
            reg.notify_gl_ready(ctx);
            ARK_CHECK(state.gl == 0 && state.hooks == 0);
            bool threw = false;
            try {
                reg.notify_runtime_ready(ctx);
                reg.notify_runtime_ready(ctx);
                ARK_CHECK(state.runtime == 1);
                ARK_CHECK(reg.stage("provider") == ModuleStage::RuntimeReady && reg.is_module_active("provider"));
                ARK_CHECK(reg.stage("consumer") == ModuleStage::WaitingForGl && !reg.is_module_active("consumer"));
                const auto before = ctx.published_capabilities->load();
                ARK_CHECK(before && !before->has_capability("test.deferred"));
                reg.notify_gl_ready(ctx);
                reg.notify_gl_ready(ctx);
                ARK_CHECK(reg.stage("consumer") == ModuleStage::GlReady && reg.is_module_active("consumer"));
                ARK_CHECK(ctx.published_capabilities->load()->has_capability("test.deferred"));
                ARK_CHECK(!before->has_capability("test.deferred"));
                ARK_CHECK(state.gl == 1 && state.hooks == 1 && !reg.has_pending_deferred_hooks());
                reg.notify_frame_tick(0.01f);
                ARK_CHECK(state.ticks == 1);
            } catch (const std::runtime_error&) {
                threw = true;
            }
            ARK_CHECK(threw == (fault != Fault::None));
            ARK_CHECK(reg.is_started() == (fault == Fault::None));
        }
        reg.shutdown();
        reg.shutdown();
        ARK_CHECK(state.stopped == "CP" && !reg.has_pending_deferred_hooks());
        ARK_CHECK(reg.stage("consumer") == (fault == Fault::None ? ModuleStage::Stopped : ModuleStage::Failed));
        ARK_CHECK(reg.events().total_subscriptions() == 0 && !reg.service<Consumer>() && !reg.service<Provider>());
        ARK_CHECK(!reg.flag("probe.flag") && !reg.is_module_active("consumer"));
    }

    // Retire a pending boot, including a dispatch copied before shutdown.
    state = {};
    ARK_CHECK(reg.start(ctx).ok);
    reg.notify_runtime_ready(ctx);
    const auto channel = reg.events().bind_channel<FrameTickEvent>();
    const auto old_snapshot = reg.capability_snapshot();
    reg.events().subscribe<FrameTickEvent>([&](const auto&) { reg.shutdown(); }, 1000);
    ARK_CHECK(channel.publish({}) == 1);
    ARK_CHECK(state.ticks == 0 && state.stopped == "CP" && !channel.bound());
    reg.notify_gl_ready(ctx);
    ARK_CHECK(!state.gl && !state.hooks);
    ARK_CHECK(reg.start(ctx).ok);
    reg.notify_runtime_ready(ctx);
    reg.notify_gl_ready(ctx);
    ARK_CHECK(reg.capability_snapshot() != old_snapshot);
    ARK_CHECK(channel.publish({}) == 0 && !state.ticks);
    reg.notify_frame_tick(0.01f);
    ARK_CHECK(state.ticks == 1);
    reg.shutdown();
}

void test_module_publication_ownership() {
    using namespace runtime;
    static constexpr std::array<std::string_view, 1> promised{"probe.port"};
    static constexpr ModuleManifest manifest{.id = "probe", .provides_ports = promised};
    ModuleRegistry reg;
    int stale = 1;
    const auto type = std::type_index(typeid(int*));
    reg.services().provide_port_raw("probe.port", type, &stale);
    ARK_CHECK(reg.register_module(std::make_unique<ManifestRuntimeModule>(manifest)));
    RuntimeContext ctx;
    const auto failed = reg.start(ctx);
    ARK_CHECK(!failed.ok && failed.error.find("did not publish declared port") != std::string::npos);
    ARK_CHECK(!reg.has_port("probe.port") && !reg.service<int>());

    // Same address reused by a replacement must still be distinguished by owner.
    int owner = 0;
    int replacement = 0;
    auto& locator = reg.services();
    locator.provide_port_raw("probe.port", type, &stale, &owner);
    locator.provide_port_raw("probe.port", type, &stale, &replacement);
    locator.provide_port_raw("probe.port", type, nullptr, &owner);
    locator.withdraw_owner(&owner);
    ARK_CHECK(locator.owns_port("probe.port", &replacement) && locator.get<int>() == &stale);
    locator.withdraw_owner(&replacement);
    ARK_CHECK(!locator.has_port("probe.port") && !locator.get<int>());
}

void test_host_gl_rollback_and_restart() {
    using namespace runtime;
    enum class Fault { StopInInit, StopInLua, Pending, Platform, Hook, Gl, StopInGl, None };
    struct Observations {
        std::function<void()> gl;
        std::function<void(float)> frame;
        std::string calls;
        int ticks = 0;
        int stopped = 0;
    } seen;

    struct Probe final : IRuntimeModule {
        Probe(RuntimeHost& runtime, Observations& observations, Fault fault)
            : host(runtime), state(observations), fail(fault) {}
        std::string_view id() const noexcept override { return "host_gl_probe"; }
        uint8_t boot_phase() const noexcept override { return 2; }
        std::vector<std::string> provided_capabilities() const override { return {"host_gl_probe_cap"}; }
        bool on_init(RuntimeContext& ctx) override {
            state.gl = ctx.on_gl_ready;
            state.frame = ctx.on_director_frame;
            ctx.publish->provide_service(this);
            subs.subscribe<FrameTickEvent>(*ctx.events, [this](const auto&) { ++state.ticks; });
            if (fail == Fault::StopInInit) request_stop();
            return true;
        }
        void register_lua(ILuaBindingRegistrar&) override {
            if (fail == Fault::StopInLua) request_stop();
        }
        bool install_hooks(RuntimeContext&) override {
            state.calls += "H";
            if (fail == Fault::Hook) throw std::runtime_error("probe hook failed");
            return true;
        }
        void on_gl_ready(RuntimeContext&) override {
            state.calls += "G";
            state.gl(); // Nested platform delivery must not re-enter the batch.
            if (fail == Fault::Gl) throw std::runtime_error("probe gl failed");
            if (fail == Fault::StopInGl) request_stop();
        }
        void request_stop() {
            host.shutdown();
            host.shutdown();
            ARK_EXPECT(state.stopped == 0 && host.main_thread() && host.service<Probe>() == this);
            ARK_EXPECT(host.binding_profile());
        }
        void shutdown() override {
            ++state.stopped;
            ARK_EXPECT(host.module_registry().stage(id()) == ModuleStage::Stopping);
            ARK_EXPECT(!host.service<Probe>() && host.main_thread());
            subs.clear();
        }
        RuntimeHost& host;
        Observations& state;
        Fault fail;
        EventSubscriptionScope subs;
    };

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = fs::temp_directory_path() / ("ark-host-gl-" + std::to_string(stamp));
    {
        RuntimeHost host;
        int pass = 0;
        for (const auto fault : {Fault::StopInInit, Fault::StopInLua, Fault::Pending, Fault::Platform,
                                 Fault::Hook, Fault::Gl, Fault::StopInGl, Fault::None}) {
            auto previous = std::move(seen);
            seen = {};
            auto cfg = make_test_runtime_config(root / std::to_string(++pass));
            cfg.defer_phase1_hooks_to_gl_ready = true;
            cfg.register_extensions = [&](ModuleRegistry& modules, std::string& error) {
                return modules.register_module(std::make_unique<Probe>(host, seen, fault), &error);
            };
            cfg.on_gl_ready_platform = [&] {
                seen.calls += "P";
                host.notify_gl_ready();
                if (fault == Fault::Platform) throw std::runtime_error("probe platform failed");
            };
            const auto boot = host.start(std::move(cfg));
            auto& modules = host.module_registry();
            const auto snapshot = modules.capability_snapshot();
            ARK_CHECK(seen.gl && seen.frame);
            if (fault == Fault::StopInInit || fault == Fault::StopInLua) {
                ARK_CHECK(!boot.error.empty() && !boot.healthy && !host.is_started());
            } else {
                ARK_CHECK(boot.error.empty() && host.is_started() && !boot.boot_timings.phase1_hooks_completed);
                ARK_CHECK(modules.stage("host_gl_probe") == ModuleStage::WaitingForGl);
                ARK_CHECK(!boot.has_capability("host_gl_probe_cap") && modules.has_pending_deferred_hooks());
                // An old platform callback cannot advance a new boot of the same host.
                previous.gl();
                previous.frame(0.01f);
                ARK_CHECK(seen.calls.empty() && !seen.ticks && modules.has_pending_deferred_hooks());
                if (fault == Fault::Pending) {
                    host.shutdown();
                } else {
                    seen.gl();
                    const auto after = host.summary();
                    ARK_CHECK(seen.calls == (fault == Fault::Platform ? "P" : fault == Fault::Hook ? "PH" : "PHG"));
                    if (fault == Fault::None) {
                        ARK_CHECK(host.is_started() && after.error.empty() && after.boot_timings.phase1_hooks_completed);
                        ARK_CHECK(after.has_capability("host_gl_probe_cap") && !boot.has_capability("host_gl_probe_cap"));
                        ARK_CHECK(modules.stage("host_gl_probe") == ModuleStage::GlReady);
                        ARK_CHECK(host.registry_service()->host_profile().supported_capabilities ==
                                  after.capability_graph.active_capabilities);
                        seen.gl();
                        host.notify_gl_ready();
                        seen.frame(0.01f);
                        ARK_CHECK(seen.calls == "PHG" && seen.ticks == 1);
                    } else {
                        ARK_CHECK(!host.is_started() && !after.healthy && !after.error.empty());
                        ARK_CHECK(!after.has_capability("host_gl_probe_cap"));
                    }
                }
            }
            host.shutdown();
            host.shutdown();
            const auto calls = seen.calls;
            const auto ticks = seen.ticks;
            seen.gl();
            seen.frame(0.01f);
            host.notify_gl_ready();
            ARK_CHECK(seen.calls == calls && seen.ticks == ticks && seen.stopped == 1);
            const auto retired = snapshot->load();
            ARK_CHECK(retired && retired->modules.empty() && retired->active_capabilities.empty());
            ARK_CHECK(!modules.module_count() && !modules.events().total_subscriptions());
            ARK_CHECK(!host.main_thread() && !host.lua_host() && !host.hot_reload() && !host.service<Probe>());
            ARK_CHECK(!host.loader()->native_event_bridge() && !host.loader()->native_lua_bridge());
        }
    }
    seen.gl();
    seen.frame(0.01f);
    ARK_CHECK(seen.calls == "PHG" && seen.ticks == 1 && seen.stopped == 1);
    std::error_code ec;
    fs::remove_all(root, ec);
}

ARK_REGISTER_TEST(configuration, test_host_gl_rollback_and_restart);
ARK_REGISTER_TEST(configuration, test_module_stage_rollback_and_restart);
ARK_REGISTER_TEST(configuration, test_module_publication_ownership);
ARK_REGISTER_TEST(configuration, test_runtime_selected_configuration);
ARK_REGISTER_TEST(configuration, test_runtime_kernel_only_configuration);
ARK_REGISTER_TEST(configuration, test_module_manifest_single_source_invariants);
ARK_REGISTER_TEST(configuration, test_extension_manifest_v3_and_unified_topo_loader);
ARK_REGISTER_TEST(configuration, test_native_extension_pre_init_abi_rejection);

} // namespace ark::tests
