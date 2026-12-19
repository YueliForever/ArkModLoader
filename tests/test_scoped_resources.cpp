#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <utility>

#include "ark/core/binding_profile.hpp"
#include "ark/core/crypto.hpp"
#include "ark/core/loader.hpp"
#include "ark/core/vfs.hpp"
#include "ark_api.h"
#include "ark_host_vfs_api.h"
#include "ark_platform_bridge_api.h"
#include "ark_runtime_services_api.h"
#include "game/embedded_profile_source.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/script_engine.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "net_service/net_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "webview_service/webview_service.hpp"
#include "script_host/lua_script_host.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "storage_service/settings_registry.hpp"
#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"
#include "support/test_runtime_config.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/settings_ui_injector.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "vfs_service/vfs_hook_service.hpp"
#include "game/resolved_bindings.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"
#include "cocos312/node_abi.hpp"

namespace ark::tests {
namespace fs = std::filesystem;

void test_scoped_vfs_dynamic_settings_forms_files_and_lifecycle() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    files::ScopedTempDir workspace("ark_sdk_closure_test");
    const auto& tmp = workspace.path();
    std::error_code ec;
    fs::create_directories(tmp / "dir_a", ec);
    fs::create_directories(tmp / "dir_b", ec);
    {
        std::ofstream(tmp / "dir_a" / "song.aff") << "AudioOffset:0\n";
        std::ofstream(tmp / "dir_b" / "song.aff") << "AudioOffset:42\n";
    }

    // 1. Verify all 3 embedded BindingProfiles carry verified StartScene + TextureCache symbols & alloc sizes
    {
        const auto& profiles = BindingProfileLoader::load_embedded_profiles(
            &bindings::arcaea_embedded_profile_source());
        size_t checked = 0;
        for (const auto& p : profiles) {
            if (p.profile_id == "android-arm64-74c3213a" ||
                p.profile_id == "android-arm64-831159a0" ||
                p.profile_id == "android-arm64-bddf7389") {
                ARK_CHECK(p.symbols.count("StartScene::StartScene") == 1u);
                ARK_CHECK(p.symbols.count("cocos2d::TextureCache::removeUnusedTextures") == 1u);
                const size_t alloc_sz = p.struct_offset("CustomSceneFactorySignatures.StartSceneAllocSize", 0u);
                if (p.profile_id == "android-arm64-74c3213a") {
                    ARK_CHECK(alloc_sz == 1024u);
                } else {
                    ARK_CHECK(alloc_sz == 1056u);
                }
                ++checked;
            }
        }
        ARK_CHECK(checked == 3u);
    }

    // 2. Full RuntimeHost verification for VFS v1.1, Settings v1.3 + Submenus, Forms v1.1, Jailed Files & Lifecycle
    {
        auto cfg = make_test_runtime_config(tmp);

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && summary.error.empty());

        ArkLoader& loader = *host.loader();
        auto& bus = loader.mod_bus();
        auto& vfs = loader.vfs();

        // 2a. ArkHostVfsAPI v1.1 scoped directory mount + single directory unmount
        ArkModApiExport vfs_exp{};
        ARK_CHECK(bus.import_native_api(ARK_HOST_VFS_API_MOD_ID, ARK_HOST_VFS_API_NAME, ARK_HOST_VFS_API_VERSION, &vfs_exp));
        const auto* vfs_api = static_cast<const ArkHostVfsAPI*>(vfs_exp.api_table);
        ARK_CHECK(vfs_api && vfs_api->api_version == ARK_HOST_VFS_API_VERSION &&
                  vfs_api->struct_size == sizeof(ArkHostVfsAPI));

        const ArkModContext* ctx_vfs = loader.issue_test_mod_context("mod.vfs_test", ARK_CAP_VFS_OVERLAY);
        ARK_CHECK(ctx_vfs != nullptr);
        ARK_CHECK(vfs_api->mount_directory_scoped(ctx_vfs, "srv_a", 10, "songs/custom_a", (tmp / "dir_a").generic_string().c_str()));
        ARK_CHECK(vfs_api->mount_directory_scoped(ctx_vfs, "srv_b", 10, "songs/custom_b", (tmp / "dir_b").generic_string().c_str()));
        ARK_CHECK(vfs.resolve("songs/custom_a/song.aff").has_value());
        ARK_CHECK(vfs.resolve("songs/custom_b/song.aff").has_value());
        vfs_api->unmount_scoped(ctx_vfs, "srv_a");
        ARK_CHECK(!vfs.resolve("songs/custom_a/song.aff").has_value());
        ARK_CHECK(vfs.resolve("songs/custom_b/song.aff").has_value());
        vfs_api->unmount_mod(ctx_vfs);
        ARK_CHECK(!vfs.resolve("songs/custom_b/song.aff").has_value());

        // Also test direct unmount_directory
        ARK_CHECK(vfs_api->mount_directory(ctx_vfs, 10, "songs/direct", (tmp / "dir_a").generic_string().c_str()));
        ARK_CHECK(vfs.resolve("songs/direct/song.aff").has_value());
        ARK_CHECK(vfs_api->unmount_directory(ctx_vfs, "songs/direct"));
        ARK_CHECK(!vfs.resolve("songs/direct/song.aff").has_value());
        // Same public name and scope, distinct backend identities. Explicit
        // unmount and final revocation must only touch the caller's overlays.
        const auto* sibling = loader.issue_test_mod_context("mod.vfs_test", ARK_CAP_VFS_OVERLAY);
        ARK_CHECK(sibling && sibling != ctx_vfs);
        ARK_CHECK(vfs_api->mount_directory_scoped(ctx_vfs, "same", 10, "songs/old", (tmp / "dir_a").generic_string().c_str()));
        ARK_CHECK(vfs_api->mount_directory_scoped(sibling, "same", 10, "songs/new", (tmp / "dir_b").generic_string().c_str()));
        vfs_api->unmount_scoped(ctx_vfs, "same");
        ARK_CHECK(!vfs.resolve("songs/old/song.aff") && vfs.resolve("songs/new/song.aff"));
        ARK_CHECK(vfs_api->mount_directory_scoped(ctx_vfs, "same", 10, "songs/old", (tmp / "dir_a").generic_string().c_str()));
        loader.revoke_mod_context(ctx_vfs);
        ARK_CHECK(!vfs.resolve("songs/old/song.aff") && vfs.resolve("songs/new/song.aff"));
        vfs_api->unmount_mod(ctx_vfs);
        ARK_CHECK(vfs.resolve("songs/new/song.aff").has_value());
        loader.revoke_mod_context(sibling);
        ARK_CHECK(!vfs.resolve("songs/new/song.aff"));

        // 2b. ArkRuntimeServicesAPI v1.3: dynamic settings, TextInput, Submenu, and lifecycle APIs
        ArkModApiExport rs_exp{};
        ARK_CHECK(bus.import_native_api(ARK_RUNTIME_SERVICES_API_MOD_ID, ARK_RUNTIME_SERVICES_API_NAME,
                                        ARK_RUNTIME_SERVICES_API_VERSION, &rs_exp));
        const auto* rs_api = static_cast<const ArkRuntimeServicesAPI*>(rs_exp.api_table);
        ARK_CHECK(rs_api && rs_api->api_version == ARK_RUNTIME_SERVICES_API_VERSION &&
                  rs_api->struct_size == sizeof(ArkRuntimeServicesAPI));

        ARK_CHECK(rs_api->settings_mod_register_category("mod.cfg_demo", "servers", "Servers", 10));
        ARK_CHECK(rs_api->settings_mod_register_text(
            "mod.cfg_demo", "api_url", "servers", "API URL", "Community endpoint",
            "https://default.example", "Enter URL", true, "", nullptr, nullptr));
        ARK_CHECK(rs_api->settings_mod_register_submenu(
            "mod.cfg_demo", "sub_adv", "servers", "Advanced", "Open submenu",
            "adv_page", "Open", "", nullptr, nullptr));
        ARK_CHECK(rs_api->settings_mod_register_slider(
            "mod.cfg_demo", "timeout_s", "servers", "Timeout", "Seconds",
            5.0f, 120.0f, 30.0f, "adv_page", nullptr, nullptr));

        auto* settings = host.module_registry().service<ISettingsPort>();
        ARK_CHECK(settings != nullptr);
        ARK_CHECK(settings->get_mod_text("mod.cfg_demo", "api_url") == std::optional<std::string>("https://default.example"));
        ARK_CHECK(settings->set_mod_text("mod.cfg_demo", "api_url", "https://updated.example"));
        ARK_CHECK(settings->get_mod_text("mod.cfg_demo", "api_url") == std::optional<std::string>("https://updated.example"));
        ARK_CHECK(settings->mod_item_snapshots_in_submenu("mod.cfg_demo", "servers", "").size() == 2u);
        ARK_CHECK(settings->mod_item_snapshots_in_submenu("mod.cfg_demo", "servers", "adv_page").size() == 1u);

        // Persist and reload TextInput values in settings.cfg
        auto* settings_reg = host.module_registry().service<SettingsRegistry>();
        ARK_CHECK(settings_reg != nullptr);
        const std::string cfg_file = (tmp / "settings_text_test.cfg").generic_string();
        ARK_CHECK(settings_reg->save_to_file(cfg_file));
        {
            SettingsRegistry reloaded;
            ARK_CHECK(reloaded.load_from_file(cfg_file));
            SettingItemSpec sp{};
            sp.id = "api_url";
            sp.owner_mod_id = "mod.cfg_demo";
            sp.target = SettingTarget::ModConfig;
            sp.category = "servers";
            sp.title = "API URL";
            sp.type = SettingControlType::TextInput;
            sp.default_text = "https://default.example";
            ARK_CHECK(reloaded.register_mod_item(std::move(sp)));
            ARK_CHECK(reloaded.get_mod_text("mod.cfg_demo", "api_url") == std::optional<std::string>("https://updated.example"));
        }

        // SettingsUiInjector 2-level submenu navigation
        auto* inj = host.module_registry().service<SettingsUiInjector>();
        auto* ui = host.module_registry().service<IUiBridgePort>();
        ARK_CHECK(inj && ui);
        MockNode fake_scene_node{};
        const ArkNodeHandle fake_root = ui->register_scene_root(&fake_scene_node, "SettingsLayerV2");
        ARK_CHECK(inj->open_mod_config("mod.cfg_demo", fake_root, "Cfg Demo"));
        ARK_CHECK(inj->current_submenu().empty());
        ARK_CHECK(inj->open_submenu("adv_page", "Advanced"));
        ARK_CHECK(inj->current_submenu() == "adv_page");
        ARK_CHECK(inj->go_back());
        ARK_CHECK(inj->current_submenu().empty());
        inj->close_modal();

        // Dynamic remove & clear via C-ABI
        ARK_CHECK(rs_api->settings_mod_remove_item("mod.cfg_demo", "timeout_s"));
        ARK_CHECK(rs_api->settings_mod_clear_items("mod.cfg_demo", "servers", "") == 2u);

        // Lifecycle C-ABI v1.3: purge caches works, return_to_start degrades cleanly to false when unbound
        ARK_CHECK(rs_api->lifecycle_purge_caches());
        ARK_CHECK(!rs_api->lifecycle_return_to_start_scene());
        (void)rs_api->catalog_reload();

        // 2c. ArkPlatformBridgeAPI v1.1 multi-field form + Lua ark.platform.show_form + jailed ark.storage files
        ArkModApiExport pb_exp{};
        ARK_CHECK(bus.import_native_api(ARK_PLATFORM_BRIDGE_API_MOD_ID, ARK_PLATFORM_BRIDGE_API_NAME,
                                        ARK_PLATFORM_BRIDGE_API_VERSION, &pb_exp));
        const auto* pb_api = static_cast<const ArkPlatformBridgeAPI*>(pb_exp.api_table);
        ARK_CHECK(pb_api && pb_api->api_version == ARK_PLATFORM_BRIDGE_API_VERSION &&
                  pb_api->struct_size == sizeof(ArkPlatformBridgeAPI));

        auto* pb = host.module_registry().service<PlatformBridgeService>();
        ARK_CHECK(pb != nullptr);
        uint64_t last_form_req_id = 0;
        std::string last_form_fields_json;
        PlatformBridgeService::JniDispatch mock_jni{};
        mock_jni.show_form = [&](uint64_t req_id, const std::string&, const std::string&,
                                 const std::string& fields_json, const std::string&, const std::string&) {
            last_form_req_id = req_id;
            last_form_fields_json = fields_json;
        };
        const auto publication = host.module_registry().capability_snapshot();
        const auto initial = publication->load();
        ARK_CHECK(!initial->has_capability("platform_jni_bridge"));
        ARK_CHECK(!initial->has_capability("webview_platform_backend"));
        pb->bind_jni_dispatch(mock_jni);
        const auto forms = publication->load();
        ARK_CHECK(forms->version == initial->version + 1 && forms->has_capability("platform_jni_bridge"));
        ARK_CHECK(rs_api->registry_has_capability("platform_jni_bridge"));
        pb->bind_jni_dispatch(mock_jni);
        ARK_CHECK(publication->load() == forms);
        auto* web = host.module_registry().service<WebViewService>();
        ARK_CHECK(web != nullptr);
        WebViewBackend backend{};
        backend.open = [](const WebViewBackendOpenRequest&, std::string&) { return true; };
        web->bind_backend(backend);
        const auto both = publication->load();
        ARK_CHECK(both->version == forms->version + 1 && both->has_capability("webview_platform_backend"));
        ARK_CHECK(both->has_capability("platform_jni_bridge"));
        web->bind_backend(backend);
        ARK_CHECK(publication->load() == both);
        pb->bind_jni_dispatch({});
        ARK_CHECK(!rs_api->registry_has_capability("platform_jni_bridge"));
        ARK_CHECK(rs_api->registry_has_capability("webview_platform_backend"));
        web->bind_backend({});
        const auto withdrawn = publication->load();
        ARK_CHECK(withdrawn->version == both->version + 2 && withdrawn->has_capability("webview_service"));
        ARK_CHECK(!withdrawn->has_capability("webview_platform_backend"));
        ARK_CHECK(both->has_capability("webview_platform_backend") && both->has_capability("platform_jni_bridge"));
        pb->bind_jni_dispatch(std::move(mock_jni));

        // C-ABI show_form test
        bool capi_form_ok = false;
        std::string capi_form_text;
        ArkFormFieldSpec cfields[2]{
            {"api_url", "API URL", "https://...", "https://api.example", 0, {0, 0, 0}},
            {"cdn_url", "CDN URL", "https://...", "https://cdn.example", 0, {0, 0, 0}},
        };
        std::pair<bool*, std::string*> cb_ud{&capi_form_ok, &capi_form_text};
        const uint64_t cf_id = pb_api->show_form(
            "native.form", "Server Setup", "Enter endpoints", cfields, 2, "Save", "Cancel",
            [](uint64_t, int32_t accepted, const char* text, void* ud) {
                auto* pair = static_cast<std::pair<bool*, std::string*>*>(ud);
                *pair->first = (accepted != 0);
                if (text) *pair->second = text;
            },
            &cb_ud);
        ARK_CHECK(cf_id != 0 && last_form_req_id == cf_id);
        ARK_CHECK(last_form_fields_json.find("api_url") != std::string::npos);
        pb->post_dialog_result(cf_id, true, R"({"api_url":"https://a.test","cdn_url":"https://c.test"})");
        pb->drain_on_main_thread();
        ARK_CHECK(capi_form_ok && capi_form_text.find("https://a.test") != std::string::npos);

        // Lua integration: ark.platform.show_form, ark.storage file jail, ark.mod_settings dynamic ops, ark.scenes lifecycle
        host.lua_host()->set_mod_capabilities(
            "lua.bundle_mod", ARK_CAP_PLATFORM_UI | ARK_CAP_FILE_IMPORT | ARK_CAP_VFS_OVERLAY);
        std::string lua_err;
        ARK_CHECK(host.lua_host()->execute_script("lua.bundle_mod", 0, R"LUA(
            -- Jailed per-mod file management
            local d = ark.storage.data_dir()
            assert(type(d) == "string" and #d > 0)
            local ok, err = ark.storage.write_file("packs/test.txt", "hello-community-bundle")
            assert(ok, tostring(err))
            local content, rerr = ark.storage.read_file("packs/test.txt")
            assert(content == "hello-community-bundle", tostring(rerr))
            local st = ark.storage.dir_stats("packs")
            assert(st and st.file_count == 1 and st.total_bytes == 22)
            local lst = ark.storage.list_files("packs")
            assert(#lst == 1 and lst[1].path == "packs/test.txt")
            -- Path traversal and executable (.so / ELF) MUST be rejected
            local bad1 = ark.storage.write_file("../escape.txt", "nope")
            assert(bad1 == false)
            local bad2 = ark.storage.write_file("evil.so", string.char(127, 69, 76, 70) .. "xxxx")
            assert(bad2 == false)
            -- ark.platform.sha256_file allowed inside mod private data_dir
            local hex, herr = ark.platform.sha256_file(d .. "/packs/test.txt")
            assert(type(hex) == "string" and #hex == 64, tostring(herr))
            assert(ark.storage.delete_file("packs/test.txt") == true)
            assert(ark.storage.clear_dir("") == true)

            -- Multi-field native form via Lua
            _G.form_api = nil
            local fid = ark.platform.show_form({
                title = "Add Server",
                message = "Configure 3 URLs",
                fields = {
                    { key = "api", label = "API", initial = "https://api.example" },
                    { key = "cdn", label = "CDN", initial = "https://cdn.example" },
                    { key = "auth", label = "Auth", initial = "https://auth.example" },
                }
            }, function(accepted, vals)
                if accepted and type(vals) == "table" then
                    _G.form_api = vals.api .. "|" .. vals.cdn .. "|" .. vals.auth
                end
            end)
            assert(type(fid) == "number" and fid > 0)

            -- Dynamic unified settings controls
            assert(ark.settings.add_category("srv", "Servers", 1))
            assert(ark.settings.add_text("info", "srv", "Status", "Connected", "Online"))
            assert(ark.settings.add_text_input("url", "srv", "Endpoint", "URL", "https://a.test"))
            assert(ark.settings.add_submenu("sub", "srv", "Details", "", "sub1"))
            assert(ark.settings.update_item({ id = "info", title = "Status2", text = "Synced" }))
            assert(ark.settings.get_text("url") == "https://a.test")
            assert(ark.settings.set_text("url", "https://b.test"))
            assert(ark.settings.get_text("url") == "https://b.test")
            assert(ark.settings.clear_items("srv") == 3)

            -- Lifecycle Lua APIs
            assert(ark.scenes.purge_caches() == true)
            assert(ark.scenes.return_to_start(true) == false)
        )LUA", &lua_err));

        pb->post_dialog_result(last_form_req_id, true,
                               R"({"api":"https://api.ok","cdn":"https://cdn.ok","auth":"https://auth.ok"})");
        pb->drain_on_main_thread();
        auto f_res = host.lua_host()->eval_repl("lua.bundle_mod", "form_api");
        ARK_CHECK(f_res.ok && f_res.result == "https://api.ok|https://cdn.ok|https://auth.ok");

        host.shutdown();
    }

}

void test_activation_identity_and_resource_revoke() {
    using namespace ark::core;
    ModManifest mod;
    mod.id = "test.hybrid";
    mod.version = {3, 3, 1};
    mod.manifest_version = 2;
    mod.capabilities = ARK_CAP_LOCAL_IPC;
    mod.lua_memory_limit_mib = 12;
    mod.wasm_memory_limit_mib = 24;
    auto package = issue_owner(mod, Backend::Package, 77);
    auto native = issue_owner(mod, Backend::Native, 77, package);
    auto lua = issue_owner(mod, Backend::Lua, 0, package, Authority::Manager);
    auto wasm = issue_owner(mod, Backend::Wasm, 0, package);
    ARK_CHECK(native && lua && wasm && lua->instance_id == package->instance_id);
    ARK_CHECK(native->instance_id == lua->instance_id && wasm->instance_id == native->instance_id);
    ARK_CHECK(lua->owner_id != native->owner_id && lua->owner_id != wasm->owner_id);
    ARK_CHECK(lua->generation == 77 && lua->version == mod.version && lua->authority == Authority::User);
    ARK_CHECK(lua->memory_limit_mib == 12 && wasm->memory_limit_mib == 24);
    ARK_CHECK(!issue_owner(mod, Backend::Lua, 78, package));
    auto forged = mod;
    ++forged.version.patch;
    ARK_CHECK(!issue_owner(forged, Backend::Native, 77, package));
    forged = mod;
    ++forged.lua_memory_limit_mib;
    ARK_CHECK(!issue_owner(forged, Backend::Lua, 77, package));
    forged = mod;
    forged.capabilities |= ARK_CAP_COMMUNITY_SERVER;
    ARK_CHECK(!issue_owner(forged, Backend::Wasm, 77, package));

    ResourceDomain first, last, producer;
    std::string calls;
    {
        OwnerScope scope(lua);
        ARK_CHECK(!is_manager() && lua->permits(ARK_CAP_LOCAL_IPC));
        ARK_CHECK(!first.track("other", [](auto) {}, 2));
        ARK_CHECK(first.track(mod.id, [&](auto) { calls += 'a'; }, 2));
        ARK_CHECK(first.track(mod.id, [&](auto) { calls += 'x'; }, 2));
        ARK_CHECK(last.track(mod.id, [&](auto) { calls += 'b'; lua->revoke(); }, 2));
        ARK_CHECK(producer.track(mod.id, [&](auto id) {
            ARK_EXPECT(id == mod.id && current_owner() == lua && !lua->active());
            calls += 'p';
        }, 3, ResourceThread::Any));
        ResourceDomain transient;
        ARK_CHECK(transient.track(mod.id, [&](auto) { calls += 'x'; }, 1));
    }
    ARK_CHECK(lua->resource_count(ResourceThread::MainGl) == 3 && lua->resource_count() == 4);
    {
        OwnerScope scope(wasm);
        lua->revoke();
        ARK_CHECK(current_owner() == wasm && wasm->active() && native->active());
    }
    lua->revoke();
    ARK_CHECK(!current_owner() && calls == "pba" && !lua->permits(ARK_CAP_LOCAL_IPC));
    ARK_CHECK(lua->resource_count() == 0 && lua->cleanup_failures() == 0);
    {
        OwnerScope stale(lua);
        ARK_CHECK(!producer.track(mod.id, [](auto) {}, 1));
    }
    auto replacement = issue_owner(mod, Backend::Lua, 0, package);
    ARK_CHECK(replacement && replacement->owner_id != lua->owner_id);
    {
        ModManifest service;
        service.id = "test.service";
        auto executor = issue_owner(service, Backend::Native);
        OwnerScope scope(replacement);
        NativeLuaScope bridge(executor);
        ARK_CHECK(native_resource_owner(mod.id) == replacement);
        ARK_CHECK(native_resource_owner(service.id) == executor);
        executor->revoke();
        ARK_CHECK(!native_resource_owner(mod.id)->active());
    }
    package->revoke();
    ARK_CHECK(!issue_owner(mod, Backend::Lua, 0, package));
    ARK_CHECK(!native->active() && !replacement->active() && !wasm->active());
    ARK_CHECK(!native->permits(ARK_CAP_LOCAL_IPC) && !replacement->permits(ARK_CAP_LOCAL_IPC));
    {
        OwnerScope stale(native);
        ARK_CHECK(!first.track(mod.id, [](auto) {}, 2));
    }
}

void test_activation_queued_work_isolation() {
    using namespace ark::core;
    ark::runtime::MainThreadDispatcher queue;
    ModManifest mod;
    mod.id = "queue.test";
    const auto epoch = queue.begin_mod_generation(mod.id);
    auto root = issue_owner(mod, Backend::Package, epoch);
    auto stale = issue_owner(mod, Backend::Lua, epoch, root);
    auto fresh = issue_owner(mod, Backend::Lua, epoch, root);
    uint64_t fresh_task = 0;
    int seen = 0;
    {
        OwnerScope scope(fresh);
        fresh_task = queue.post([&] {
            ARK_EXPECT(current_owner() == fresh);
            ++seen;
        });
    }
    {
        OwnerScope scope(stale);
        ARK_CHECK(fresh_task != 0 && !queue.cancel(fresh_task));
        ARK_CHECK(queue.cancel_for_owner(mod.id) == 0);
        ARK_CHECK(queue.post([&] { ++seen; }, "queue.service") != 0);
        stale->revoke();
        ARK_CHECK(!queue.post([&] { ++seen; }));
    }
    ARK_CHECK(queue.pending_count() == 1 && queue.drain() == 1 && seen == 1);
    {
        OwnerScope scope(fresh);
        ARK_CHECK(queue.post([&] { ++seen; }, "queue.service") != 0);
    }
    const auto next = queue.begin_mod_generation(mod.id);
    ARK_CHECK(queue.pending_count() == 0);
    {
        OwnerScope scope(fresh);
        ARK_CHECK(!queue.post([&] { ++seen; }, "queue.service"));
        ARK_CHECK(!queue.post_and_wait([&](std::string*) { ++seen; return true; }));
    }
    auto next_root = issue_owner(mod, Backend::Package, next);
    ARK_CHECK(next != epoch && next_root->instance_id != root->instance_id);
    {
        OwnerScope scope(next_root);
        ARK_CHECK(queue.post([&] { ++seen; }) != 0);
    }
    ARK_CHECK(queue.end_mod_generation(mod.id, epoch) == 0);
    ARK_CHECK(queue.drain() == 1 && seen == 2 && !current_owner());
}

ARK_REGISTER_TEST(runtime_contracts, test_scoped_vfs_dynamic_settings_forms_files_and_lifecycle);
ARK_REGISTER_TEST(runtime_contracts, test_activation_identity_and_resource_revoke);
ARK_REGISTER_TEST(runtime_contracts, test_activation_queued_work_isolation);

} // namespace ark::tests
