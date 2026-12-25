#include "support/test_manager_identity.hpp"
#include "net_service/net_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_lua_host.hpp"

#include <chrono>
#include <filesystem>
#include <thread>
#include <string>
#include <vector>

#include "ark/core/core_facets.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/vfs.hpp"
#include "ark_webview_api.h"
#include "host/builtin_mod_bundle.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "script_host/lua_script_host.hpp"
#include "storage_service/settings_registry.hpp"
#include "support/test_nodes.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/settings_ui_injector.hpp"
#include "ui_service/web_settings_renderer.hpp"
#include "webview_service/webview_service.hpp"

namespace ark::tests {

namespace {

namespace fs = std::filesystem;

struct MockWebViewRecorder {
    std::vector<runtime::WebViewBackendOpenRequest> opened;
    std::vector<uint64_t> closed;
    std::vector<std::pair<uint64_t, bool>> vis_changes;
    std::vector<std::pair<uint64_t, bool>> pause_changes;
    std::vector<std::pair<uint64_t, std::string>> evals;
    std::vector<uint64_t> reloads;
    std::unordered_map<std::string, std::string> bundle_assets;
    struct CaptureReq {
        uint64_t handle = 0;
        uint64_t req_id = 0;
        runtime::WebViewCaptureOptions opts;
    };
    std::vector<CaptureReq> captures;
    std::vector<std::string> deleted_snapshots;

    runtime::WebViewBackend make_backend() {
        runtime::WebViewBackend b;
        b.open = [this](const runtime::WebViewBackendOpenRequest& req, std::string&) {
            opened.push_back(req);
            return true;
        };
        b.close = [this](uint64_t h) { closed.push_back(h); };
        b.set_visible = [this](uint64_t h, bool v) { vis_changes.emplace_back(h, v); };
        b.set_paused = [this](uint64_t h, bool p) { pause_changes.emplace_back(h, p); };
        b.eval_js = [this](uint64_t h, const std::string& js) { evals.emplace_back(h, js); };
        b.reload = [this](uint64_t h) { reloads.push_back(h); };
        b.get_safe_area = []() { return runtime::WebViewSafeAreaInsets{0.02f, 0.03f, 0.04f, 0.04f}; };
        b.read_host_bundle_asset = [this](std::string_view rel, std::string& out) {
            const auto it = bundle_assets.find(std::string(rel));
            if (it == bundle_assets.end()) return false;
            out = it->second;
            return true;
        };
        b.capture_snapshot = [this](uint64_t h, uint64_t req_id, const runtime::WebViewCaptureOptions& opts, std::string&) {
            captures.push_back(CaptureReq{h, req_id, opts});
            return true;
        };
        b.delete_snapshot_file = [this](const std::string& path) {
            deleted_snapshots.push_back(path);
        };
        return b;
    }
};

class LocalVfsFacet final : public core::IVfsFacet {
public:
    core::VirtualFileSystem& vfs() noexcept override { return vfs_; }
    const core::VirtualFileSystem& vfs() const noexcept override { return vfs_; }

private:
    core::VirtualFileSystem vfs_;
};

} // namespace

void test_webview_offline_asset_sandbox_and_csp() {
    files::ScopedTempDir tmp("ark_wv_sandbox");
    const fs::path mod_root = tmp / "mods" / "demo.web";
    const fs::path data_root = tmp / "storage" / "demo.web" / "files";
    const fs::path secret_file = tmp / "secret.txt";
    const fs::path vfs_img = tmp / "vfs_overlay" / "songs" / "test_song" / "base.jpg";
    const fs::path vfs_lua = tmp / "vfs_overlay" / "songs" / "test_song" / "evil.lua";

    files::write_text_file(mod_root / "ui" / "index.html", "<!doctype html><h1>Hello</h1>");
    files::write_text_file(mod_root / "ui" / "app.js", "console.log('ok');");
    files::write_text_file(mod_root / "main.lua", "print('secret lua')");
    files::write_text_file(mod_root / "libbad.so", "\x7f" "ELF");
    files::write_text_file(data_root / "note.json", "{\"saved\":true}");
    files::write_text_file(secret_file, "TOP_SECRET");
    files::write_text_file(vfs_img, "FAKE_JPG_BYTES");
    files::write_text_file(vfs_lua, "return 1");

    runtime::MainThreadDispatcher mt;
    mt.bind_current_thread_as_main();
    MockWebViewRecorder rec;
    LocalVfsFacet vfs_facet;
    runtime::WebViewService svc((tmp / "mods").string(), false, nullptr, &mt);
    rec.bundle_assets["songs/bundled/base.png"] = "PNG_BUNDLE_BYTES";
    svc.bind_backend(rec.make_backend());

    vfs_facet.vfs().mount_file("demo.web", 0, "songs/test_song/base.jpg", vfs_img.string());
    vfs_facet.vfs().mount_file("demo.web", 0, "songs/test_song/evil.lua", vfs_lua.string());
    svc.set_vfs_facet(&vfs_facet);

    runtime::WebViewOpenSpec spec;
    spec.owner_mod_id = "demo.web";
    spec.mod_root_dir = mod_root.string();
    spec.mod_files_root = data_root.string();
    spec.entry_path = "ui/index.html";
    spec.allow_vfs_assets = true;
    spec.caller_has_vfs_cap = true;

    const auto opened = svc.open(spec, {});
    ARK_CHECK(opened.handle != 0);
    ARK_CHECK(rec.opened.size() == 1);
    ARK_CHECK(rec.opened[0].entry_url == "ark-mod://demo.web/ui/index.html");

    // 1. Valid local mod assets served over both iOS ark-mod:// and Android https://ark-mod.invalid/
    {
        const auto r1 = svc.resolve_asset(opened.handle, "ark-mod://demo.web/ui/index.html");
        ARK_CHECK(r1.status_code == 200);
        ARK_CHECK(r1.mime_type == "text/html; charset=utf-8");
        ARK_CHECK(r1.csp_header.find("connect-src 'none'") != std::string::npos);
        ARK_CHECK(r1.body.find("<h1>Hello</h1>") != std::string::npos);
        // The platform and asset server must deliver the same bridge. The
        // desktop preview injects a separate shim and is never a device transport.
        const auto& bridge = rec.opened.front().bootstrap_js;
        ARK_CHECK(!bridge.empty() && r1.body.find(bridge) != std::string::npos);
        ARK_CHECK(bridge.find("_arkNativeBridge.postMessage") != std::string::npos);
        ARK_CHECK(bridge.find("webkit.messageHandlers.arkNativeBridge.postMessage") != std::string::npos);
        ARK_CHECK(bridge.find("__arkWebMockSend") == std::string::npos);
        ARK_CHECK(bridge.find("window.arkWeb=Object.freeze(api)") != std::string::npos);

        const auto r2 = svc.resolve_asset(opened.handle, "https://ark-mod.invalid/demo.web/ui/app.js?v=1#hash");
        ARK_CHECK(r2.status_code == 200);
        ARK_CHECK(r2.mime_type == "application/javascript; charset=utf-8");
        ARK_CHECK(r2.body == "console.log('ok');");
    }

    // 2. External network & official server URLs strictly blocked (403)
    for (const char* bad_url : {
             "https://arcapi.lowiro.com/latte/v30/score/song",
             "https://lowiro.com/",
             "https://evil.example.com/payload.js",
             "http://127.0.0.1:24680/",
             "ws://evil.example.com/socket",
             "file:///etc/passwd",
             "content://com.android.providers/secret",
             "javascript:alert(1)",
             "intent://scan/#Intent;end",
         }) {
        const auto resp = svc.resolve_asset(opened.handle, bad_url);
        ARK_CHECK(resp.status_code == 403);
    }

    // 3. Cross-mod access, traversal, percent-encoded traversal, NUL, and blocked extensions rejected
    ARK_CHECK(svc.resolve_asset(opened.handle, "ark-mod://other.mod/ui/index.html").status_code == 403);
    ARK_CHECK(svc.resolve_asset(opened.handle, "https://ark-mod.invalid/other.mod/ui/index.html").status_code == 403);
    ARK_CHECK(svc.resolve_asset(opened.handle, "ark-mod://demo.web/../../secret.txt").status_code == 403);
    ARK_CHECK(svc.resolve_asset(opened.handle, "ark-mod://demo.web/%2e%2e/%2e%2e/secret.txt").status_code == 403);
    ARK_CHECK(svc.resolve_asset(opened.handle, "ark-mod://demo.web/ui/index.html%00.png").status_code == 403);
    ARK_CHECK(svc.resolve_asset(opened.handle, "ark-mod://demo.web/main.lua").status_code == 403);
    ARK_CHECK(svc.resolve_asset(opened.handle, "ark-mod://demo.web/libbad.so").status_code == 403);

    // 4. Private /_data/ read-only access confined to mod_files_root
    {
        const auto rd = svc.resolve_asset(opened.handle, "ark-mod://demo.web/_data/note.json");
        ARK_CHECK(rd.status_code == 200);
        ARK_CHECK(rd.mime_type == "application/json; charset=utf-8");
        ARK_CHECK(rd.body == "{\"saved\":true}");
    }

    // 5. Controlled read-only /_ark/vfs/ media route (media whitelist only)
    {
        const auto img_r = svc.resolve_asset(opened.handle, "ark-mod://demo.web/_ark/vfs/songs/test_song/base.jpg");
        ARK_CHECK(img_r.status_code == 200);
        ARK_CHECK(img_r.mime_type == "image/jpeg");
        ARK_CHECK(img_r.body == "FAKE_JPG_BYTES");

        // Android root-relative /_ark/vfs/ and /_data/ routes also scope cleanly to owning view
        const auto android_root_vfs = svc.resolve_asset(opened.handle, "https://ark-mod.invalid/_ark/vfs/songs/test_song/base.jpg?r=1");
        ARK_CHECK(android_root_vfs.status_code == 200);
        ARK_CHECK(android_root_vfs.body == "FAKE_JPG_BYTES");
        const auto android_root_data = svc.resolve_asset(opened.handle, "https://ark-mod.invalid/_data/note.json");
        ARK_CHECK(android_root_data.status_code == 200);
        ARK_CHECK(android_root_data.body == "{\"saved\":true}");

        const auto bundle_r = svc.resolve_asset(opened.handle, "ark-mod://demo.web/_ark/vfs/songs/bundled/base.png");
        ARK_CHECK(bundle_r.status_code == 200);
        ARK_CHECK(bundle_r.mime_type == "image/png");
        ARK_CHECK(bundle_r.body == "PNG_BUNDLE_BYTES");

        const auto lua_r = svc.resolve_asset(opened.handle, "ark-mod://demo.web/_ark/vfs/songs/test_song/evil.lua");
        ARK_CHECK(lua_r.status_code == 403);
    }

    // 6. Mounted virtual file overrides dynamically
    ARK_CHECK(svc.mount_virtual_file(opened.handle, "virtual/banner.svg", "<svg/>"));
    const auto vr = svc.resolve_asset(opened.handle, "ark-mod://demo.web/virtual/banner.svg");
    ARK_CHECK(vr.status_code == 200);
    ARK_CHECK(vr.mime_type == "image/svg+xml");
    ARK_CHECK(vr.body == "<svg/>");

    ARK_CHECK(svc.close(opened.handle, "done"));
    svc.shutdown();
}

void test_webview_lifecycle_gameplay_safemode_and_crash_recovery() {
    runtime::MainThreadDispatcher mt;
    mt.bind_current_thread_as_main();
    MockWebViewRecorder rec;
    runtime::WebViewService svc({}, false, nullptr, &mt);

    // 1. Unavailable when backend not bound
    ARK_CHECK(!svc.is_backend_available());
    {
        runtime::WebViewOpenSpec s;
        s.owner_mod_id = "demo.a";
        s.inline_html = "<p>hi</p>";
        const auto r = svc.open(s, {});
        ARK_CHECK(r.handle == 0);
        ARK_CHECK(!r.error.empty());
    }

    svc.bind_backend(rec.make_backend());
    ARK_CHECK(svc.is_backend_available());

    // 2. Safe Mode blocks third-party mods but allows built-in ark.mod_manager
    svc.set_safe_mode(true);
    {
        runtime::WebViewOpenSpec third;
        third.owner_mod_id = "demo.third";
        third.inline_html = "<p>no</p>";
        ARK_CHECK(svc.open(third, {}).handle == 0);

        runtime::WebViewOpenSpec mgr;
        mgr.owner_mod_id = "ark.mod_manager";
        mgr.inline_html = "<p>ok</p>";
        ARK_CHECK(!svc.open(mgr, {}).handle);
        core::ModManifest manifest;
        manifest.id = mgr.owner_mod_id;
        manifest.capabilities = ARK_CAP_PLATFORM_UI;
        {
            core::OwnerScope impostor(core::issue_owner(manifest, core::Backend::Lua));
            ARK_CHECK(!svc.open(mgr, {}).handle);
            auto spoof = mgr;
            spoof.host_rendered = true;
            ARK_CHECK(!svc.open(spoof, {}).handle);
        }
        auto trusted = core::issue_owner(manifest, core::Backend::Lua, 0, {}, core::Authority::Manager);
        core::OwnerScope manager(trusted);
        const auto mr = svc.open(mgr, {});
        ARK_CHECK(mr.handle != 0);
        ARK_CHECK(svc.close(mr.handle));
    }
    svc.set_safe_mode(false);

    // 3. Concurrency cap + gameplay pause/resume + close_on_gameplay
    svc.set_max_concurrent(2);
    std::string closed_reason_1;
    std::string closed_reason_2;
    runtime::WebViewOpenSpec s1;
    s1.owner_mod_id = "demo.a";
    s1.inline_html = "<p>1</p>";
    s1.close_on_gameplay = false;
    s1.close_on_back = false;
    const auto r1 = svc.open(s1, {.on_close = [&](uint64_t, const std::string& r) { closed_reason_1 = r; }});
    ARK_CHECK(r1.handle != 0);

    runtime::WebViewOpenSpec s2;
    s2.owner_mod_id = "demo.b";
    s2.inline_html = "<p>2</p>";
    s2.close_on_gameplay = true;
    const auto r2 = svc.open(s2, {.on_close = [&](uint64_t, const std::string& r) { closed_reason_2 = r; }});
    ARK_CHECK(r2.handle != 0);

    // 3rd concurrent open rejected
    runtime::WebViewOpenSpec s3;
    s3.owner_mod_id = "demo.c";
    s3.inline_html = "<p>3</p>";
    ARK_CHECK(svc.open(s3, {}).handle == 0);

    // Enter GameScene: s2 closes immediately, s1 pauses & hides, new third-party opens rejected
    svc.on_scene_enter("GameScene", true, 100);
    ARK_CHECK(!svc.is_open(r2.handle));
    ARK_CHECK(closed_reason_2 == "gameplay_entered");
    ARK_CHECK(svc.is_open(r1.handle));
    ARK_CHECK(!rec.pause_changes.empty() && rec.pause_changes.back() == std::make_pair(r1.handle, true));
    ARK_CHECK(svc.open(s3, {}).handle == 0);

    // Exit GameScene: s1 resumes & restores visibility
    svc.on_scene_exit("GameScene", true, 100);
    ARK_CHECK(rec.pause_changes.back() == std::make_pair(r1.handle, false));
    ARK_CHECK(!rec.vis_changes.empty() && rec.vis_changes.back() == std::make_pair(r1.handle, true));

    // Back key with close_on_back=false emits ark:back JS event instead of closing
    const size_t evals_before = rec.evals.size();
    svc.post_back_pressed(r1.handle);
    svc.drain_on_main_thread();
    ARK_CHECK(svc.is_open(r1.handle));
    ARK_CHECK(rec.evals.size() == evals_before + 1);
    ARK_CHECK(rec.evals.back().second.find("ark:back") != std::string::npos);

    // Renderer crash recovery removes view cleanly and fires on_close
    svc.post_render_process_gone(r1.handle, true);
    svc.drain_on_main_thread();
    ARK_CHECK(!svc.is_open(r1.handle));
    ARK_CHECK(closed_reason_1 == "render_process_crashed");

    // ModUnloadEvent teardown closes all views for that mod
    const auto r4 = svc.open(s1, {});
    ARK_CHECK(r4.handle != 0);
    svc.unregister_mod("demo.a");
    ARK_CHECK(!svc.is_open(r4.handle));

    svc.shutdown();
}

void test_webview_lua_projection_rpc_and_c_abi() {
    runtime::MainThreadDispatcher mt;
    core::ModBus bus;
    mt.bind_current_thread_as_main();
    MockWebViewRecorder rec;
    runtime::WebViewService svc({}, false, nullptr, &mt);
    svc.bind_backend(rec.make_backend());

    // 1. C-ABI ModBus export smoke test
    ARK_CHECK(svc.export_to_mod_bus(bus));
    ArkModApiExport exp{};
    ARK_CHECK(bus.import_native_api(ARK_WEBVIEW_API_MOD_ID, ARK_WEBVIEW_API_NAME,
                                    ARK_WEBVIEW_API_VERSION, &exp));
    const auto* api = static_cast<const ArkWebViewAPI*>(exp.api_table);
    ARK_CHECK(api != nullptr && exp.struct_size == sizeof(ArkWebViewAPI));

    ArkWebViewStatus st{};
    ARK_CHECK(api->get_status(&st));
    ARK_CHECK(st.backend_available == 1u);
    ARK_CHECK(st.active_count == 0u);

    ArkWebViewOpenSpec cspec{};
    cspec.struct_size = sizeof(ArkWebViewOpenSpec);
    cspec.mode = ARK_WEBVIEW_MODE_MODAL;
    cspec.owner_mod_id = "native.demo";
    cspec.inline_html = "<h1>Native</h1>";
    char err_buf[128]{};
    const uint64_t ch = api->open(&cspec, nullptr, err_buf, sizeof(err_buf));
    ARK_CHECK(ch != 0);
    ARK_CHECK(api->is_open(ch));
    ARK_CHECK(api->close(ch, "done"));
    ARK_CHECK(!api->is_open(ch));

    // 2. Lua projection + capability gate + sync/async RPC round-trip
    TestLuaHost lua({.webview = &svc});

    std::string lua_err;
    // Unprivileged mod cannot open WebView
    lua.set_mod_capabilities("demo.nocap", ARK_CAP_NONE);
    ARK_CHECK(lua.execute_script("demo.nocap", 0, R"lua(
        assert(ark.webview.is_available() == true)
        local h, err = ark.webview.open({ html = "<p>blocked</p>" })
        assert(h == nil)
        assert(type(err) == "string" and err:find("platform_ui"))
    )lua", &lua_err));

    // Privileged mod opens WebView, handles ready/message/sync-invoke/async-invoke/close
    lua.set_mod_capabilities("demo.ui", ARK_CAP_PLATFORM_UI);
    ARK_CHECK(lua.execute_script("demo.ui", 0, R"lua(
        _G.wv_events = {}
        local h, err = ark.webview.open({
            html = "<div>ok</div>",
            title = "Demo",
            initial_data = { theme = "dark" },
            on_ready = function(handle)
                _G.wv_events.ready = handle
            end,
            on_message = function(ev, payload, handle)
                _G.wv_events.msg = { ev = ev, payload = payload, handle = handle }
            end,
            on_invoke = function(method, payload, reply, handle)
                if method == "add" then
                    return { sum = (payload.a or 0) + (payload.b or 0) }
                elseif method == "async_ping" then
                    reply(true, { pong = payload.val })
                    return nil
                end
                return nil, "unknown_method"
            end,
            on_close = function(reason, handle)
                _G.wv_events.closed = reason
            end,
        })
        assert(h ~= nil, tostring(err))
        _G.wv_handle = h
        assert(ark.webview.is_open(h) == true)
        local ok = ark.webview.post_message(h, "hello", { n = 7 })
        assert(ok == true)
        assert(ark.webview.reload(h) == true)
    )lua", &lua_err));

    ARK_CHECK(!rec.opened.empty());
    const uint64_t lh = rec.opened.back().handle;
    ARK_CHECK(rec.reloads.size() == 1 && rec.reloads[0] == lh);

    // Simulate JS -> Native messages: ready, emit, sync invoke, async invoke, error invoke
    svc.post_js_message(lh, R"({"type":"ready"})");
    svc.post_js_message(lh, R"({"type":"emit","event":"click","payload":{"id":"save"}})");
    svc.post_js_message(lh, R"({"type":"invoke","id":1,"method":"add","payload":{"a":19,"b":23}})");
    svc.post_js_message(lh, R"({"type":"invoke","id":2,"method":"async_ping","payload":{"val":"ok"}})");
    svc.post_js_message(lh, R"({"type":"invoke","id":3,"method":"missing","payload":{}})");
    svc.drain_on_main_thread();

    bool saw_sum_42 = false;
    bool saw_pong = false;
    bool saw_err = false;
    for (const auto& [h, js] : rec.evals) {
        if (h != lh) continue;
        if (js.find("id:1,ok:true") != std::string::npos && js.find("42") != std::string::npos) saw_sum_42 = true;
        if (js.find("id:2,ok:true") != std::string::npos && js.find("pong") != std::string::npos) saw_pong = true;
        if (js.find("id:3,ok:false") != std::string::npos && js.find("unknown_method") != std::string::npos) saw_err = true;
    }
    ARK_CHECK(saw_sum_42);
    ARK_CHECK(saw_pong);
    ARK_CHECK(saw_err);

    // Cross-mod close attempt is rejected
    lua.set_mod_capabilities("demo.other", ARK_CAP_PLATFORM_UI);
    ARK_CHECK(lua.execute_script("demo.other", 0,
        "assert(ark.webview.close(" + std::to_string(lh) + ") == false)", &lua_err));
    ARK_CHECK(svc.is_open(lh));

    // JS-initiated close fires Lua on_close
    svc.post_js_message(lh, R"({"type":"close","reason":"done_clicked"})");
    svc.drain_on_main_thread();
    ARK_CHECK(!svc.is_open(lh));

    ARK_CHECK(lua.execute_script("demo.ui", 0, R"lua(
        assert(_G.wv_events.ready == _G.wv_handle)
        assert(_G.wv_events.msg.ev == "click" and _G.wv_events.msg.payload.id == "save")
        assert(_G.wv_events.closed == "done_clicked")
    )lua", &lua_err));

    svc.shutdown();
    ARK_CHECK(!bus.import_native_api(ARK_WEBVIEW_API_MOD_ID, ARK_WEBVIEW_API_NAME,
                                     ARK_WEBVIEW_API_VERSION, &exp));
    ARK_CHECK(!svc.export_to_mod_bus(bus));
}

void test_webview_settings_renderer_all_controls_and_fallback() {
    runtime::MainThreadDispatcher mt;
    mt.bind_current_thread_as_main();
    MockWebViewRecorder rec;
    runtime::WebViewService svc({}, false, nullptr, &mt);
    svc.bind_backend(rec.make_backend());

    runtime::SettingsRegistry settings;
    ARK_CHECK(settings.register_mod_category("demo.cfg", {"general", "通用", 0}));
    ARK_CHECK(settings.register_mod_category("demo.cfg", {"advanced", "高级", 1}));

    bool action_fired = false;
    bool submenu_entered = false;

    // Register all 8 SettingControlType variants
    runtime::SettingItemSpec hdr;
    hdr.id = "hdr_1";
    hdr.owner_mod_id = "demo.cfg";
    hdr.category = "general";
    hdr.type = runtime::SettingControlType::Header;
    hdr.title = "外观设置";
    hdr.order = 0;
    ARK_CHECK(settings.register_mod_item(hdr));

    runtime::SettingItemSpec tog;
    tog.id = "tog_1";
    tog.owner_mod_id = "demo.cfg";
    tog.category = "general";
    tog.type = runtime::SettingControlType::Toggle;
    tog.title = "启用特效";
    tog.options = {"关闭", "开启"};
    tog.default_option = 0;
    tog.order = 1;
    ARK_CHECK(settings.register_mod_item(tog));

    runtime::SettingItemSpec sld;
    sld.id = "sld_1";
    sld.owner_mod_id = "demo.cfg";
    sld.category = "general";
    sld.type = runtime::SettingControlType::Slider;
    sld.title = "透明度";
    sld.min_value = 0.0f;
    sld.max_value = 1.0f;
    sld.step = 0.1f;
    sld.default_float = 0.5f;
    sld.order = 2;
    ARK_CHECK(settings.register_mod_item(sld));

    runtime::SettingItemSpec txt;
    txt.id = "txt_1";
    txt.owner_mod_id = "demo.cfg";
    txt.category = "general";
    txt.type = runtime::SettingControlType::TextInput;
    txt.title = "自定义前缀";
    txt.default_text = "ARK";
    txt.order = 3;
    ARK_CHECK(settings.register_mod_item(txt));

    runtime::SettingItemSpec disp;
    disp.id = "disp_1";
    disp.owner_mod_id = "demo.cfg";
    disp.category = "general";
    disp.type = runtime::SettingControlType::TextDisplay;
    disp.title = "状态";
    disp.default_text = "Ready";
    disp.order = 4;
    ARK_CHECK(settings.register_mod_item(disp));

    runtime::SettingItemSpec act;
    act.id = "act_1";
    act.owner_mod_id = "demo.cfg";
    act.category = "general";
    act.type = runtime::SettingControlType::ActionButton;
    act.title = "重置缓存";
    act.order = 5;
    act.on_action = [&]() { action_fired = true; };
    ARK_CHECK(settings.register_mod_item(act));

    runtime::SettingItemSpec fp;
    fp.id = "fp_1";
    fp.owner_mod_id = "demo.cfg";
    fp.category = "general";
    fp.type = runtime::SettingControlType::FilePicker;
    fp.title = "导入皮肤";
    fp.file_mime = "application/zip";
    fp.order = 6;
    ARK_CHECK(settings.register_mod_item(fp));

    runtime::SettingItemSpec sub;
    sub.id = "sub_1";
    sub.owner_mod_id = "demo.cfg";
    sub.category = "general";
    sub.type = runtime::SettingControlType::Submenu;
    sub.title = "子菜单";
    sub.target_submenu_id = "sub_detail";
    sub.order = 7;
    sub.on_action = [&]() { submenu_entered = true; };
    ARK_CHECK(settings.register_mod_item(sub));

    runtime::SettingItemSpec sub_item;
    sub_item.id = "sub_tog";
    sub_item.owner_mod_id = "demo.cfg";
    sub_item.category = "general";
    sub_item.submenu_id = "sub_detail";
    sub_item.type = runtime::SettingControlType::Toggle;
    sub_item.title = "子菜单开关";
    sub_item.options = {"Off", "On"};
    sub_item.default_option = 0;
    ARK_CHECK(settings.register_mod_item(sub_item));

    bool on_close_called = false;
    runtime::WebSettingsOpenOptions opts;
    opts.target = runtime::SettingTarget::ModConfig;
    opts.mod_id = "demo.cfg";
    opts.title = "Demo Config";
    opts.on_close = [&]() { on_close_called = true; };
    opts.file_picker = [](const std::string&, std::function<void(bool, const std::string&)> done) {
        done(true, "/staged/skin_pack.zip");
    };

    const auto opened = runtime::open_web_settings_view(svc, settings, std::move(opts));
    ARK_CHECK(opened.handle != 0);
    ARK_CHECK(rec.opened.size() == 1);
    ARK_CHECK(rec.opened[0].bootstrap_js.find("tog_1") != std::string::npos);
    ARK_CHECK(rec.opened[0].bootstrap_js.find("file_picker") != std::string::npos);

    // Exercise RPC mutations across all control types
    svc.post_js_message(opened.handle, R"({"type":"invoke","id":1,"method":"set_option","payload":{"id":"tog_1","option":1}})");
    svc.post_js_message(opened.handle, R"({"type":"invoke","id":2,"method":"set_float","payload":{"id":"sld_1","value":0.8}})");
    svc.post_js_message(opened.handle, R"({"type":"invoke","id":3,"method":"set_text","payload":{"id":"txt_1","value":"NEW"}})");
    svc.post_js_message(opened.handle, R"({"type":"invoke","id":4,"method":"trigger_action","payload":{"id":"act_1"}})");
    svc.post_js_message(opened.handle, R"({"type":"invoke","id":5,"method":"pick_file","payload":{"id":"fp_1","mime":"application/zip"}})");
    svc.post_js_message(opened.handle, R"({"type":"invoke","id":6,"method":"enter_submenu","payload":{"id":"sub_1","submenu_id":"sub_detail","title":"子菜单"}})");
    svc.post_js_message(opened.handle, R"({"type":"invoke","id":7,"method":"set_option","payload":{"id":"sub_tog","option":1}})");
    svc.post_js_message(opened.handle, R"({"type":"invoke","id":8,"method":"go_back","payload":{}})");
    svc.post_js_message(opened.handle, R"({"type":"invoke","id":9,"method":"set_category","payload":{"category":"advanced"}})");
    svc.drain_on_main_thread();

    ARK_CHECK(settings.get_mod_option("demo.cfg", "tog_1").value_or(-1) == 1);
    ARK_CHECK(std::abs(settings.get_mod_float("demo.cfg", "sld_1").value_or(0.0f) - 0.8f) < 0.01f);
    ARK_CHECK(settings.get_mod_text("demo.cfg", "txt_1").value_or("") == "NEW");
    ARK_CHECK(settings.get_mod_text("demo.cfg", "fp_1").value_or("") == "/staged/skin_pack.zip");
    ARK_CHECK(settings.get_mod_option("demo.cfg", "sub_tog").value_or(-1) == 1);
    ARK_CHECK(action_fired);
    ARK_CHECK(submenu_entered);

    // Close notifies on_close
    ARK_CHECK(svc.close(opened.handle, "done"));
    ARK_CHECK(on_close_called);

    // Native config stays CocosUI by default. Explicit WebView preference remains supported.
    auto ops = std::make_unique<MockNodeOps>();
    MockNode* root_node = ops->alloc_node("MainMenuScene");
    runtime::CocosBridge bridge(std::move(ops));
    const runtime::ArkNodeHandle root_h = bridge.register_scene_root(root_node, "MainMenuScene");

    runtime::SettingsUiInjector injector(settings, bridge);
    injector.set_webview_port(&svc);
    ARK_CHECK(!injector.prefer_webview());
    ARK_CHECK(injector.open_mod_config("demo.cfg", root_h, "Demo"));
    ARK_CHECK(injector.rendered_row_count() > 0);
    ARK_CHECK(rec.opened.size() == 1);
    injector.close_modal(false);
    injector.set_prefer_webview(true);
    ARK_CHECK(injector.open_mod_config("demo.cfg", root_h, "Demo"));
    ARK_CHECK(injector.is_modal_open());
    ARK_CHECK(rec.opened.size() == 2); // Opened via WebView!
    injector.close_modal(false);
    ARK_CHECK(!injector.is_modal_open());

    // Disable WebView preference -> falls back to classic CocosUI modal
    injector.set_prefer_webview(false);
    ARK_CHECK(injector.open_mod_config("demo.cfg", root_h, "Demo"));
    ARK_CHECK(injector.is_modal_open());
    ARK_CHECK(rec.opened.size() == 2); // No new WebView opened; CocosUI rendered instead
    ARK_CHECK(injector.rendered_row_count() > 0);
    injector.close_modal(false);
    ARK_CHECK(!injector.is_modal_open());

    svc.shutdown();
}

void test_webview_mod_manager_embedded_web_bundle() {
    runtime::MainThreadDispatcher mt;
    mt.bind_current_thread_as_main();
    MockWebViewRecorder rec;
    runtime::WebViewService svc({}, false, nullptr, &mt);
    svc.bind_backend(rec.make_backend());

    TestLuaHost lua({.webview = &svc});
    lua.set_embedded_manager_reader(&runtime::read_builtin_mod_file);
    provision_test_manager(lua, ARK_CAP_PLATFORM_UI);

    std::string lua_err;
    ARK_CHECK(lua.execute_script("ark.mod_manager", 0, R"lua(
        local h, err = ark.webview.open({
            entry = "web/index.html",
            title = "ArkModLoader Mod Manager",
            mode = "modal",
        })
        assert(h ~= nil, tostring(err))
        _G.mgr_wv_h = h
    )lua", &lua_err));

    ARK_CHECK(rec.opened.size() == 1);
    const uint64_t h = rec.opened[0].handle;

    const auto r_html = svc.resolve_asset(h, "ark-mod://ark.mod_manager/web/index.html");
    ARK_CHECK(r_html.status_code == 200);
    ARK_CHECK(r_html.mime_type == "text/html; charset=utf-8");
    ARK_CHECK(r_html.body.find("ArkModLoader") != std::string::npos);
    ARK_CHECK(r_html.csp_header.find("connect-src 'none'") != std::string::npos);

    const auto r_css = svc.resolve_asset(h, "https://ark-mod.invalid/ark.mod_manager/web/styles.css");
    ARK_CHECK(r_css.status_code == 200);
    ARK_CHECK(r_css.mime_type == "text/css; charset=utf-8");
    ARK_CHECK(r_css.body.find("--accent") != std::string::npos);
    const auto r_theme = svc.resolve_asset(h, "ark-mod://ark.mod_manager/web/native-theme.css");
    ARK_CHECK(r_theme.status_code == 200);
    ARK_CHECK(r_theme.body.find("#302442") != std::string::npos ||
              r_theme.body.find(".mod-card") != std::string::npos);

    const auto r_js = svc.resolve_asset(h, "ark-mod://ark.mod_manager/web/app.js");
    ARK_CHECK(r_js.status_code == 200);
    ARK_CHECK(r_js.mime_type == "application/javascript; charset=utf-8");
    ARK_CHECK(r_js.body.find("window.arkWeb") != std::string::npos);

    // Lua source in embedded manager bundle must STILL be blocked from WebView!
    const auto r_lua = svc.resolve_asset(h, "ark-mod://ark.mod_manager/main.lua");
    ARK_CHECK(r_lua.status_code == 403);

    ARK_CHECK(svc.close(h, "done"));
    svc.shutdown();
}

void test_webview_custom_and_hybrid_scene_lifecycle() {
    struct MockScenePort final : public runtime::ISceneLifecyclePort {
        runtime::ArkNodeHandle next_root = 500;
        std::vector<std::pair<std::string, bool>> presented;
        std::vector<std::pair<runtime::ArkNodeHandle, bool>> dismissed;

        runtime::ArkNodeHandle create_and_present_custom_scene(std::string_view scene_id,
                                                               bool push_mode,
                                                               void** /*out_native_scene*/) override {
            presented.emplace_back(std::string(scene_id), push_mode);
            return next_root++;
        }
        bool dismiss_custom_scene(runtime::ArkNodeHandle root, bool was_pushed) override {
            dismissed.emplace_back(root, was_pushed);
            return true;
        }
        bool can_return_to_start_scene() const noexcept override { return true; }
        bool return_to_start_scene() override { return true; }
        bool purge_texture_cache() override { return true; }
    };

    runtime::MainThreadDispatcher mt;
    mt.bind_current_thread_as_main();
    MockScenePort scenes;
    MockWebViewRecorder rec;
    runtime::WebViewService svc({}, false, nullptr, &mt);
    rec.bundle_assets["songs/hybrid/base.jpg"] = "HYBRID_JACKET_JPG";
    svc.bind_backend(rec.make_backend());

    TestLuaHost lua({.scene_port = &scenes, .webview = &svc});

    std::string lua_err;
    // 1. Open transparent hybrid scene with VFS cap absent -> VFS route must be blocked (403)
    lua.set_mod_capabilities("demo.scene", ARK_CAP_PLATFORM_UI);
    ARK_CHECK(lua.execute_script("demo.scene", 0, R"lua(
        _G.scene_closed_reason = nil
        local h, root = ark.webview.open_scene({
            html = "<div>hybrid</div>",
            scene_id = "demo.scene:stage",
            mode = "hybrid_scene",
            push = true,
            allow_vfs_assets = true,
            on_close = function(reason) _G.scene_closed_reason = reason end,
        })
        assert(h ~= nil and root == 500, "expected handle and scene root 500")
        _G.h1 = h
        _G.r1 = root
    )lua", &lua_err));

    ARK_CHECK(scenes.presented.size() == 1);
    ARK_CHECK(scenes.presented[0].first == "demo.scene:stage" && scenes.presented[0].second == true);
    ARK_CHECK(rec.opened.size() == 1);
    ARK_CHECK(rec.opened[0].mode == runtime::WebViewMode::HybridScene);
    ARK_CHECK(rec.opened[0].transparent == true);

    const uint64_t h1 = rec.opened[0].handle;
    ARK_CHECK(svc.resolve_asset(h1, "ark-mod://demo.scene/_ark/vfs/songs/hybrid/base.jpg").status_code == 403);

    // Closing WebView dismisses the Cocos host scene symmetrically
    ARK_CHECK(lua.execute_script("demo.scene", 0, "assert(ark.webview.close(_G.h1, 'user_exit') == true)", &lua_err));
    ARK_CHECK(scenes.dismissed.size() == 1);
    ARK_CHECK(scenes.dismissed[0].first == 500 && scenes.dismissed[0].second == true);

    // 2. Open full scene with ARK_CAP_VFS_OVERLAY -> VFS media allowed, external scene exit closes WebView without double-dismiss
    lua.set_mod_capabilities("demo.scene", ARK_CAP_PLATFORM_UI | ARK_CAP_VFS_OVERLAY);
    ARK_CHECK(lua.execute_script("demo.scene", 0, R"lua(
        _G.scene2_closed = nil
        local h, root = ark.webview.open_scene({
            html = "<div>full scene</div>",
            mode = "scene",
            allow_vfs_assets = true,
            on_close = function(reason) _G.scene2_closed = reason end,
        })
        assert(h ~= nil and root == 501)
        _G.h2 = h
    )lua", &lua_err));

    const uint64_t h2 = rec.opened.back().handle;
    const auto vfs_ok = svc.resolve_asset(h2, "ark-mod://demo.scene/_ark/vfs/songs/hybrid/base.jpg");
    ARK_CHECK(vfs_ok.status_code == 200 && vfs_ok.body == "HYBRID_JACKET_JPG");
    ARK_CHECK(svc.resolve_asset(h2, "ark-mod://demo.scene/_ark/vfs/songs/hybrid/chart.aff").status_code == 403);

    // Simulate Cocos host scene exiting externally -> WebView closes cleanly, dismiss_custom_scene is NOT called again
    svc.on_scene_exit("demo.scene:webview_scene", false, 501);
    ARK_CHECK(!svc.is_open(h2));
    ARK_CHECK(scenes.dismissed.size() == 1); // Unchanged!
    ARK_CHECK(lua.execute_script("demo.scene", 0, "assert(_G.scene2_closed == 'scene_exited')", &lua_err));

    // 3. Failed open_scene (e.g. Safe Mode) rolls back allocated host scene immediately
    svc.set_safe_mode(true);
    ARK_CHECK(lua.execute_script("demo.scene", 0, R"lua(
        local h, err = ark.webview.open_scene({ html = "<div>blocked</div>" })
        assert(h == nil and type(err) == "string")
    )lua", &lua_err));
    ARK_CHECK(scenes.presented.size() == 3);
    ARK_CHECK(scenes.dismissed.size() == 2 && scenes.dismissed.back().first == 502);

    svc.shutdown();
}

void test_webview_limits_error_reply_and_settings_close() {
    runtime::MainThreadDispatcher mt;
    mt.bind_current_thread_as_main();
    MockWebViewRecorder rec;
    runtime::WebViewService svc({}, false, nullptr, &mt);
    svc.bind_backend(rec.make_backend());

    // 1. Relaxed defaults: 8 MiB message limit & 4 concurrent WebViews
    static_assert(runtime::WebViewService::kMaxMessageBytes == 8u * 1024u * 1024u);
    ARK_CHECK(svc.status().max_concurrent == 4u);
    std::vector<uint64_t> concurrent_handles;
    for (int i = 0; i < 4; ++i) {
        runtime::WebViewOpenSpec s;
        s.owner_mod_id = "demo.slot" + std::to_string(i);
        s.inline_html = "<p>ok</p>";
        const auto r = svc.open(s, {});
        ARK_CHECK(r.handle != 0);
        concurrent_handles.push_back(r.handle);
    }
    {
        runtime::WebViewOpenSpec extra;
        extra.owner_mod_id = "demo.slot4";
        extra.inline_html = "<p>overflow</p>";
        ARK_CHECK(svc.open(extra, {}).handle == 0);
    }
    for (uint64_t h : concurrent_handles) ARK_CHECK(svc.close(h));

    // 2. Large (>512 KiB) payload succeeds; oversized replies & Lua errors send ok:false error replies (never hang)
    TestLuaHost lua({.webview = &svc});
    lua.set_mod_capabilities("demo.rpc", ARK_CAP_PLATFORM_UI);

    std::string lua_err;
    ARK_CHECK(lua.execute_script("demo.rpc", 0, R"lua(
        local function make_array_payload(ch, count)
            local chunk = string.rep(ch, 1024)
            local arr = {}
            for i = 1, count do arr[i] = chunk end
            return arr
        end
        local h, err = ark.webview.open({
            html = "<div>rpc</div>",
            on_invoke = function(method, payload, reply)
                if method == "large_ok" then
                    local ok = reply(true, make_array_payload("a", 1200))
                    assert(ok == true)
                    return nil
                elseif method == "huge_async" then
                    local ok = reply(true, make_array_payload("x", 8600))
                    assert(ok == false)
                    return nil
                elseif method == "huge_sync" then
                    return make_array_payload("y", 8600)
                elseif method == "boom" then
                    error("simulated_invoke_crash")
                end
                return { ok = true }
            end,
        })
        assert(h ~= nil, tostring(err))
    )lua", &lua_err));

    const uint64_t rh = rec.opened.back().handle;
    rec.evals.clear();
    svc.post_js_message(rh, R"({"type":"invoke","id":10,"method":"large_ok","payload":{}})");
    svc.post_js_message(rh, R"({"type":"invoke","id":11,"method":"huge_async","payload":{}})");
    svc.post_js_message(rh, R"({"type":"invoke","id":12,"method":"huge_sync","payload":{}})");
    svc.post_js_message(rh, R"({"type":"invoke","id":13,"method":"boom","payload":{}})");
    svc.drain_on_main_thread();

    bool saw_10_ok = false;
    bool saw_11_err = false;
    bool saw_12_err = false;
    bool saw_13_err = false;
    for (const auto& [h, js] : rec.evals) {
        if (h != rh) continue;
        if (js.find("id:10,ok:true") != std::string::npos) saw_10_ok = true;
        if (js.find("id:11,ok:false") != std::string::npos) saw_11_err = true;
        if (js.find("id:12,ok:false") != std::string::npos) saw_12_err = true;
        if (js.find("id:13,ok:false") != std::string::npos) saw_13_err = true;
    }
    ARK_CHECK(saw_10_ok);
    ARK_CHECK(saw_11_err);
    ARK_CHECK(saw_12_err);
    ARK_CHECK(saw_13_err);

    // Direct WebViewService::reply enforces kMaxMessageBytes
    {
        std::string big(runtime::WebViewService::kMaxMessageBytes + 16u, 'z');
        std::string err;
        ARK_CHECK(!svc.reply(rh, 14, true, "\"" + big + "\"", &err));
        ARK_CHECK(err.find("size limit") != std::string::npos);
    }
    ARK_CHECK(svc.close(rh));

    // 3. SettingsUiInjector::close_modal(false) closes standalone __ark.settings_web without invoking on_close
    runtime::SettingsRegistry settings;
    ARK_CHECK(settings.register_mod_category("demo.close", {"general", "通用", 0}));
    runtime::SettingItemSpec act;
    act.id = "go";
    act.owner_mod_id = "demo.close";
    act.category = "general";
    act.type = runtime::SettingControlType::ActionButton;
    act.title = "进入";
    ARK_CHECK(settings.register_mod_item(act));

    bool silent_cb_fired = false;
    runtime::WebSettingsOpenOptions opts;
    opts.target = runtime::SettingTarget::ModConfig;
    opts.mod_id = "demo.close";
    opts.title = "Demo Close";
    opts.on_close = [&]() { silent_cb_fired = true; };
    const auto opened_cfg = runtime::open_web_settings_view(svc, settings, std::move(opts));
    ARK_CHECK(opened_cfg.handle != 0);
    ARK_CHECK(svc.is_open(opened_cfg.handle));

    // Verify light-theme toast contrast in rendered HTML
    const auto cfg_html = svc.resolve_asset(opened_cfg.handle, "ark-mod://__ark.settings_web/index.html");
    ARK_CHECK(cfg_html.status_code == 200);
    ARK_CHECK(cfg_html.body.find("--toast-text:#faf7fd") != std::string::npos);

    auto ops = std::make_unique<MockNodeOps>();
    runtime::CocosBridge bridge(std::move(ops));
    runtime::SettingsUiInjector injector(settings, bridge);
    injector.set_webview_port(&svc);
    injector.close_modal(false);
    ARK_CHECK(!svc.is_open(opened_cfg.handle));
    ARK_CHECK(!silent_cb_fired);

    // 4. gameplay_exit_grace_ms emits ark:gameplay_enter and closes on deadline via on_frame()
    {
        std::string grace_closed_reason;
        runtime::WebViewOpenSpec gs;
        gs.owner_mod_id = "demo.studio";
        gs.inline_html = "<div>curtain</div>";
        gs.close_on_gameplay = true;
        gs.gameplay_exit_grace_ms = 60;
        const auto gr = svc.open(gs, {.on_close = [&](uint64_t, const std::string& r) { grace_closed_reason = r; }});
        ARK_CHECK(gr.handle != 0);
        rec.evals.clear();
        svc.on_scene_enter("GameScene", true, 200);
        svc.on_gameplay_ready(200);
        ARK_CHECK(svc.is_open(gr.handle));
        bool saw_gameplay_enter_ev = false;
        for (const auto& [eh, js] : rec.evals) {
            if (eh == gr.handle && js.find("ark:gameplay_enter") != std::string::npos) {
                saw_gameplay_enter_ev = true;
            }
        }
        ARK_CHECK(saw_gameplay_enter_ev);
        svc.on_frame();
        // Wait past 60ms grace deadline, then on_frame() enforces clean close
        std::this_thread::sleep_for(std::chrono::milliseconds(85));
        svc.on_frame();
        ARK_CHECK(!svc.is_open(gr.handle));
        ARK_CHECK(grace_closed_reason == "gameplay_entered");
        svc.on_scene_exit("GameScene", true, 200);
    }

    // 5. platform_ui mod can open another mod's registered settings panel via ark.webview.open_settings
    {
        TestLuaHost lua_cfg({.webview = &svc, .settings = &settings});
        lua_cfg.set_mod_capabilities("ark.chart_studio", ARK_CAP_PLATFORM_UI);

        std::string cfg_err;
        ARK_CHECK(lua_cfg.execute_script("ark.chart_studio", 0, R"lua(
            local h, err = ark.webview.open_settings("demo.close", "Demo Close", { theme = "studio_dark" })
            assert(h ~= nil, "expected cross-mod settings open to succeed: " .. tostring(err))
            local h2, err2 = ark.webview.open_settings("demo.no_settings", "None")
            assert(h2 == nil and type(err2) == "string")
        )lua", &cfg_err));
        ARK_CHECK(!rec.opened.empty() && rec.opened.back().transparent);
        svc.close_all_for_mod("__ark.settings_web", "done");
    }

    // 6. Two-phase pre-init GameScene::onEnter holds curtain until on_gameplay_ready, and non-game scene clears in_gameplay_
    {
        runtime::WebViewOpenSpec gs;
        gs.owner_mod_id = "demo.studio";
        gs.inline_html = "<div>curtain2</div>";
        gs.close_on_gameplay = true;
        gs.gameplay_exit_grace_ms = 40;
        const auto gr = svc.open(gs, {});
        ARK_CHECK(gr.handle != 0);
        rec.evals.clear();
        svc.on_scene_enter("GameScene", true, 201, /*scene_initialized=*/false);
        ARK_CHECK(svc.is_open(gr.handle));
        for (const auto& [eh, js] : rec.evals) {
            ARK_CHECK(!(eh == gr.handle && js.find("ark:gameplay_enter") != std::string::npos));
        }
        svc.on_gameplay_ready(200);
        svc.on_gameplay_ready(201, 88);
        for (int i = 0; i != 30; ++i) svc.on_frame();
        ARK_CHECK(rec.evals.empty());
        svc.on_gameplay_ready(201);
        const auto count = rec.evals.size();
        svc.on_gameplay_ready(201);
        ARK_CHECK(count == 1 && rec.evals.size() == count);
        svc.on_frame();
        ARK_CHECK(svc.is_open(gr.handle));
        svc.on_frame();
        bool saw_ready_ev = false;
        for (const auto& [eh, js] : rec.evals) {
            if (eh == gr.handle && js.find("ark:gameplay_enter") != std::string::npos) saw_ready_ev = true;
        }
        ARK_CHECK(saw_ready_ev);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        svc.on_frame();
        ARK_CHECK(!svc.is_open(gr.handle));
        ARK_CHECK(svc.status().in_gameplay);

        svc.on_scene_exit("GameScene", true, 200);
        svc.on_scene_enter("SongSelectScene", false, 202, true);
        ARK_CHECK(svc.status().in_gameplay);
        svc.on_scene_exit("GameScene", true, 201);
        svc.on_scene_enter("SongSelectScene", false, 202, true);
        ARK_CHECK(!svc.status().in_gameplay);
        const auto reopen = svc.open(gs, {});
        ARK_CHECK(reopen.handle != 0);
        ARK_CHECK(svc.close(reopen.handle));
    }

    // 7. Close-on-gameplay curtain reports exclusive owner, survives outgoing menu onExit while
    //    gameplay_grace_armed, and clears in_gameplay_ when tracked gameplay root exits even if active_game=false.
    {
        svc.on_scene_enter("MainMenuScene", false, 300, true, 30);
        runtime::WebViewOpenSpec curtain;
        curtain.owner_mod_id = "ark.chart_studio";
        curtain.inline_html = "<div>studio</div>";
        curtain.close_on_gameplay = true;
        curtain.gameplay_exit_grace_ms = 650;
        const auto ch = svc.open(curtain, {});
        ARK_CHECK(ch.handle != 0);
        const auto f1 = svc.focus_state();
        ARK_CHECK(f1.visible == 1 && f1.exclusive_gameplay_curtain_owner == "ark.chart_studio");

        // Opening a second non-curtain WebView (e.g. Settings modal) revokes exclusive curtain owner.
        runtime::WebViewOpenSpec modal;
        modal.owner_mod_id = "other.mod";
        modal.inline_html = "<div>settings</div>";
        modal.close_on_gameplay = false;
        const auto mh = svc.open(modal, {});
        ARK_CHECK(mh.handle != 0);
        const auto f2 = svc.focus_state();
        ARK_CHECK(f2.visible == 2 && f2.exclusive_gameplay_curtain_owner.empty());
        ARK_CHECK(svc.close(mh.handle));
        ARK_CHECK(svc.focus_state().exclusive_gameplay_curtain_owner == "ark.chart_studio");

        // GameScene enters before MainMenuScene exits (Cocos2d-x TransitionScene order):
        // MainMenuScene::onExit must NOT prematurely close the armed gameplay curtain.
        rec.evals.clear();
        svc.on_scene_enter("GameScene", true, 301, false, 31);
        svc.on_scene_exit("MainMenuScene", false, 300, 30);
        ARK_CHECK(svc.is_open(ch.handle));
        svc.on_gameplay_ready(301, 31);
        bool got_enter = false;
        for (const auto& [eh, js] : rec.evals) {
            if (eh == ch.handle && js.find("ark:gameplay_enter") != std::string::npos) got_enter = true;
        }
        ARK_CHECK(got_enter);
        ARK_CHECK(svc.close(ch.handle, "gameplay_entered"));
        ARK_CHECK(svc.status().in_gameplay);

        // Even if active_game=false on teardown, exiting the tracked gameplay_root_ clears in_gameplay_.
        svc.on_scene_exit("GameScene", false, 301, 31);
        ARK_CHECK(!svc.status().in_gameplay);
    }

    svc.shutdown();
}

void test_activation_platform_network_and_webview_delivery() {
    using namespace ark::runtime;
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    MockWebViewRecorder recorder;
    WebViewService views("", false, nullptr, &dispatcher);
    views.bind_backend(recorder.make_backend());
    PlatformBridgeService bridge("", "", nullptr, &dispatcher);
    PlatformBridgeService::JniDispatch backend{};
    backend.pick_file = [](uint64_t, const std::string&) {};
    bridge.bind_jni_dispatch(std::move(backend));
    NetService net("", {}, &dispatcher);
    net.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    std::string error;
    ARK_CHECK(net.set_network_mode(ARK_NET_MODE_OFFLINE, error));
    core::ModManifest manifest;
    manifest.id = "demo.reader";
    manifest.capabilities = ARK_CAP_PLATFORM_UI | ARK_CAP_NET_ROUTE | ARK_CAP_FILE_IMPORT;
    const auto old = core::issue_owner(manifest, core::Backend::Lua);
    const auto next = core::issue_owner(manifest, core::Backend::Lua);
    const NetRequest request{"api", "GET", "/status", ""};
    struct Handles { uint64_t view = 0, picker = 0, request = 0; };
    int delivered = 0;
    auto receive = [&] {
        ARK_CHECK(core::current_owner() == next);
        ++delivered;
    };
    auto start = [&](const core::OwnerToken& token, Handles& h) {
        core::OwnerScope caller(token);
        WebViewOpenSpec spec;
        spec.owner_mod_id = "__ark.settings_web";
        spec.inline_html = "page";
        ARK_CHECK(!views.open(spec, {}).handle);
        spec.owner_mod_id = manifest.id;
        WebViewCallbacks callbacks;
        callbacks.on_ready = [&](uint64_t) { receive(); };
        h.view = views.open(spec, std::move(callbacks)).handle;
        h.picker = bridge.pick_file(manifest.id, "*/*", [&](uint64_t, bool, const auto&, const auto&) { receive(); });
        ARK_CHECK(net.register_mock(manifest.id, request, NetResponse{200, "response", ""}, error));
        h.request = net.submit(manifest.id, request, error, [&](uint64_t, const auto&) { receive(); });
        ARK_CHECK(h.view && h.picker && h.request);
    };
    Handles a, b;
    {
        auto denied_manifest = manifest;
        denied_manifest.capabilities = 0;
        const auto denied = core::issue_owner(denied_manifest, core::Backend::Lua);
        core::OwnerScope caller(denied);
        ARK_CHECK(!net.register_mock(manifest.id, request, NetResponse{200, "response", ""}, error));
        ARK_CHECK(!net.set_network_mode(ARK_NET_MODE_OFFICIAL, error));
        ARK_CHECK(!net.submit(manifest.id, request, error));
        ARK_CHECK(denied->resource_count() == 0);
    }
    ARK_CHECK(bridge.window_focus() < 0 && !bridge.has_pending_dialog());
    bridge.report_window_focus(true);
    start(old, a);
    start(next, b);
    ARK_CHECK(bridge.window_focus() == 1 && bridge.has_pending_dialog() && views.on_frame() == 2);
    {
        core::OwnerScope caller(next);
        ARK_CHECK(!views.close(a.view) && !views.reload(a.view));
        ARK_CHECK(views.resolve_asset(a.view, "ark-mod://demo.reader/index.html").status_code == 404);
        ARK_CHECK(!net.cancel_request(manifest.id, a.request));
    }
    views.post_js_message(a.view, R"({"type":"ready"})");
    bridge.post_picker_result(a.picker, true, "a", "");
    old->revoke();
    ARK_CHECK(!views.is_open(a.view) && views.is_open(b.view));
    ARK_CHECK(bridge.status().pending_requests == 1 && bridge.has_pending_dialog());
    ARK_CHECK(views.on_frame() == 1);
    bridge.post_picker_result(a.picker, true, "late", "");
    views.post_closed(a.view, "late");
    views.post_js_message(b.view, R"({"type":"ready"})");
    bridge.post_picker_result(b.picker, true, "b", "");
    dispatcher.drain();
    ARK_CHECK(delivered == 3 && bridge.status().pending_requests == 0 && !bridge.has_pending_dialog());
    next->revoke();
    ARK_CHECK(!views.is_open(b.view) && recorder.closed.size() == 2);

    auto guard = std::make_shared<int>(1);
    std::weak_ptr<int> captured = guard;
    const auto detached = bridge.pick_file("demo.reader", "*/*", [guard, &delivered](auto&&...) { ++delivered; });
    guard.reset();
    auto request_handle = dispatcher.find_request(detached);
    ARK_CHECK(request_handle && request_handle.cancel() == RequestCancel::TooLate);
    ARK_CHECK(request_handle.release());
    bridge.tick_store_watches(0);
    ARK_CHECK(captured.expired() && bridge.status().pending_requests == 0);
    bridge.post_picker_result(detached, true, "late", {});
    dispatcher.drain();
    ARK_CHECK(request_handle.phase() == RequestPhase::Succeeded && delivered == 3);
}

void test_webview_document_request_retirement_and_reentrancy() {
    using namespace ark::runtime;
    MainThreadDispatcher dispatcher(1);
    dispatcher.bind_current_thread_as_main();
    MockWebViewRecorder recorder;
    WebViewService views("", false, nullptr, &dispatcher);
    auto backend = recorder.make_backend();
    backend.get_safe_area = [&] {
        (void)views.status(); // Backend callbacks must be outside the service mutex.
        return WebViewSafeAreaInsets{};
    };
    views.bind_backend(std::move(backend));
    WebViewOpenSpec spec;
    spec.owner_mod_id = "demo.reader";
    spec.inline_html = "<html></html>";
    std::vector<uint64_t> requests;
    WebViewCallbacks callbacks;
    callbacks.on_invoke = [&](uint64_t, uint64_t id, const auto&, const auto&) {
        requests.push_back(id);
    };
    const auto h = views.open(spec, std::move(callbacks)).handle;
    ARK_CHECK(h != 0);
    const auto bootstrap = R"({"type":"document","document":"100-old"})";
    const auto loaded = R"({"type":"document","document":"200-new"})";
    const auto command = R"({"type":"invoke","id":1,"method":"save","document":"100-old"})";
    views.post_js_message(h, bootstrap);
    ARK_CHECK(dispatcher.drain() == 1);
    for (auto invalid : {"1.5", "1.00000000000000001", "9007199254740992", "9007199254740993", "18446744073709551615", "0", "-1"}) {
        views.post_js_message(h, std::string(R"({"type":"invoke","id":)") + invalid +
                                 R"(,"method":"save","document":"100-old"})");
        ARK_CHECK(dispatcher.drain() == 1 && requests.empty() && recorder.evals.empty());
    }
    views.post_js_message(h, command);
    ARK_CHECK(dispatcher.drain() == 1 && requests.size() == 1);
    auto before = dispatcher.find_request(requests.front());
    ARK_CHECK(before && before.cancel() == RequestCancel::TooLate);
    views.post_js_message(h, command);
    ARK_CHECK(dispatcher.drain() == 1 && requests.size() == 1);
    views.post_js_message(h, R"({"type":"invoke","id":2,"method":"save","document":"100-old"})");
    ARK_CHECK(views.reload(h));
    dispatcher.drain();
    ARK_CHECK(requests.size() == 1 && before.phase() == RequestPhase::Unconfirmed);
    // A native callback can also arrive *after* the reload and must not
    // bind the old document to this new session.
    views.post_js_message(h, command);
    ARK_CHECK(dispatcher.drain() == 1 && requests.size() == 1);
    const auto fresh = R"({"type":"invoke","id":1,"method":"save","document":"200-new"})";
    views.post_js_message(h, fresh);
    ARK_CHECK(dispatcher.drain() == 1 && requests.size() == 1);
    views.post_js_message(h, loaded);
    ARK_CHECK(dispatcher.drain() == 1);
    views.post_js_message(h, fresh); // Page-local id starts over, host token must not.
    dispatcher.drain();
    ARK_CHECK(requests.size() == 2 && requests[0] != requests[1]);
    ARK_CHECK(!views.reply(h, requests[0], true, "{}"));
    ARK_CHECK(views.reply(h, requests[1], true, "{}"));
    ARK_CHECK(!views.reply(h, requests[1], false, "duplicate"));
    ARK_CHECK(recorder.evals.size() == 1 && recorder.evals.front().second.find("id:1,ok:true") != std::string::npos);
    views.post_js_message(h, fresh);
    dispatcher.drain();
    ARK_CHECK(requests.size() == 2);
    ARK_CHECK(dispatcher.post([] {}) != 0);
    views.post_js_message(h, R"({"type":"invoke","id":3.5,"method":"save","document":"200-new"})");
    ARK_CHECK(recorder.evals.size() == 1);
    views.post_js_message(h, R"({"type":"invoke","id":3,"method":"save","document":"200-new"})");
    ARK_CHECK(recorder.evals.size() == 2 && recorder.evals.back().second.find("id:3,ok:false") != std::string::npos);
    views.post_closed(h, "OS dismissed");
    views.post_closed(h, "duplicate");
    ARK_CHECK(dispatcher.drain() == 1 && views.is_open(h));
    ARK_CHECK(dispatcher.drain() == 1 && !views.is_open(h));

    WebViewCallbacks next;
    next.on_invoke = [&](uint64_t, uint64_t id, const auto&, const auto&) { requests.push_back(id); };
    const auto page = views.open(spec, std::move(next)).handle;
    ARK_CHECK(page);
    views.post_js_message(page, bootstrap);
    ARK_CHECK(dispatcher.drain() == 1);
    views.post_js_message(page, command);
    ARK_CHECK(dispatcher.drain() == 1 && requests.size() == 3);
    const auto previous = dispatcher.find_request(requests.back());
    views.post_js_message(page, loaded);
    ARK_CHECK(dispatcher.drain() == 1 && previous.phase() == RequestPhase::Unconfirmed);
    views.post_js_message(page, fresh);
    ARK_CHECK(dispatcher.drain() == 1 && requests.size() == 4);
    views.post_js_message(page, bootstrap); // Late old document notification.
    ARK_CHECK(dispatcher.drain() == 1 && requests.size() == 4);
    ARK_CHECK(!views.reply(page, previous.id(), true, "{}"));
    ARK_CHECK(views.reply(page, requests.back(), true, "{}"));
    ARK_CHECK(dispatcher.post([] {}) != 0);
    views.post_back_pressed(page);
    ARK_CHECK(dispatcher.drain() == 1 && views.is_open(page));
    ARK_CHECK(dispatcher.drain() == 1 && !views.is_open(page));
}

void test_webview_hidden_prewarm_capture_and_snapshot_lifecycle() {
    runtime::MainThreadDispatcher mt;
    mt.bind_current_thread_as_main();
    MockWebViewRecorder rec;
    runtime::WebViewService svc({}, false, nullptr, &mt);
    svc.bind_backend(rec.make_backend());

    TestLuaHost lua({.webview = &svc});
    lua.set_mod_capabilities("demo.studio", ARK_CAP_PLATFORM_UI);
    lua.set_mod_capabilities("demo.other", ARK_CAP_PLATFORM_UI);

    std::string err;
    ARK_CHECK(lua.execute_script("demo.studio", 0, R"lua(
        _G.cap_ok = nil
        _G.cap_path = nil
        _G.cap_w = 0
        _G.cap_h = 0
        local h, open_err = ark.webview.open({
            html = "<div>prewarm</div>",
            mode = "fullscreen",
            hidden = true,
            scene_root = 777,
        })
        assert(h ~= nil, tostring(open_err))
        _G.wv_h = h
        local started, cap_err = ark.webview.capture(h, { format = "png", quality = 90, scale = 0.5 },
            function(ok, path_or_err, w, h_px)
                _G.cap_ok = ok
                _G.cap_path = path_or_err
                _G.cap_w = w
                _G.cap_h = h_px
            end)
        assert(started == true, tostring(cap_err))
    )lua", &err));

    ARK_CHECK(rec.opened.size() == 1);
    ARK_CHECK(rec.opened[0].initially_hidden == true);
    // Hidden pre-warmed view must NOT report visible focus before set_visible(true)!
    ARK_CHECK(svc.focus_state().visible == 0);
    ARK_CHECK(rec.captures.size() == 1);
    ARK_CHECK(rec.captures[0].opts.format == "png");
    ARK_CHECK(rec.captures[0].opts.quality == 90);

    // Outgoing scene exit for an unrelated root must NOT close a view explicitly bound to scene_root=777
    svc.on_scene_exit("MainMenuScene", false, 111, 1);
    ARK_CHECK(svc.is_open(rec.opened[0].handle));

    // Complete async capture from platform thread -> marshals to GL thread
    const std::string snap_path = "/tmp/cache/ark_wv_snap_1_1.png";
    svc.post_snapshot_captured(rec.captures[0].handle, rec.captures[0].req_id, true, snap_path, 640, 360);
    svc.drain_on_main_thread();

    ARK_CHECK(lua.execute_script("demo.studio", 0, R"lua(
        assert(_G.cap_ok == true)
        assert(_G.cap_path == "/tmp/cache/ark_wv_snap_1_1.png")
        assert(_G.cap_w == 640 and _G.cap_h == 360)
        assert(ark.webview.set_visible(_G.wv_h, true) == true)
    )lua", &err));
    ARK_CHECK(svc.focus_state().visible == 1);

    // Cross-mod release_snapshot must be rejected; owner release succeeds and deletes once
    ARK_CHECK(lua.execute_script("demo.other", 0, R"lua(
        assert(ark.webview.release_snapshot("/tmp/cache/ark_wv_snap_1_1.png") == false)
        assert(ark.webview.release_snapshot("/etc/passwd") == false)
    )lua", &err));
    ARK_CHECK(rec.deleted_snapshots.empty());

    ARK_CHECK(lua.execute_script("demo.studio", 0, R"lua(
        assert(ark.webview.release_snapshot("/tmp/cache/ark_wv_snap_1_1.png") == true)
        assert(ark.webview.release_snapshot("/tmp/cache/ark_wv_snap_1_1.png") == false)
    )lua", &err));
    ARK_CHECK(rec.deleted_snapshots.size() == 1 && rec.deleted_snapshots[0] == snap_path);

    // Host scene root exit closes the bound view cleanly
    svc.on_scene_exit("demo.studio:studio", false, 777, 2);
    ARK_CHECK(!svc.is_open(rec.opened[0].handle));

    // During active gameplay (e.g. return-route shutter closing over GameScene), a mod may
    // prewarm an offscreen hidden=true WebView bound to its destination scene_root, while visible
    // open() and set_visible(true) remain strictly blocked until GameScene exits.
    svc.on_scene_enter("GameScene", true, 555, true, 10);
    ARK_CHECK(lua.execute_script("demo.studio", 0, R"lua(
        local vis_h, vis_err = ark.webview.open({ html = "<div>no</div>", mode = "fullscreen" })
        assert(vis_h == nil and vis_err ~= nil)
        local pre_h, pre_err = ark.webview.open({
            html = "<div>return-prewarm</div>",
            mode = "fullscreen",
            hidden = true,
            scene_root = 888,
        })
        assert(pre_h ~= nil, tostring(pre_err))
        assert(ark.webview.set_visible(pre_h, true) == false)
        _G.pre_h = pre_h
    )lua", &err));
    ARK_CHECK(svc.focus_state().visible == 0);

    // Exiting GameScene clears in_gameplay without closing the scene_root=888 prewarmed WebView
    svc.on_scene_exit("GameScene", true, 555, 10);
    ARK_CHECK(lua.execute_script("demo.studio", 0, R"lua(
        assert(ark.webview.is_open(_G.pre_h) == true)
        assert(ark.webview.set_visible(_G.pre_h, true) == true)
    )lua", &err));
    ARK_CHECK(svc.focus_state().visible == 1);
    svc.on_scene_exit("demo.studio:studio", false, 888, 11);
    ARK_CHECK(svc.status().active_count == 0);
}

void test_webview_p0b1_capi_privilege_confinement_and_reload_capture() {
    using namespace ark::core;
    using namespace ark::runtime;
    files::ScopedTempDir tmp("ark_wv_p0b1");
    const fs::path mods_root = tmp / "mods";
    const fs::path mod_data_root = tmp / "mod_data";
    const fs::path evil_root = mods_root / "evil.mod";
    const fs::path victim_root = mods_root / "victim.mod";
    const fs::path evil_files = mod_data_root / "evil.mod" / "files";
    const fs::path victim_files = mod_data_root / "victim.mod" / "files";
    files::write_text_file(evil_root / "index.html", "<!-- <head> --><header>h</header><head><title>x</title></head><body>ok</body>");
    files::write_text_file(victim_root / "secret.html", "<h1>VICTIM</h1>");
    files::write_text_file(evil_files / "mine.json", "{\"mine\":1}");
    files::write_text_file(victim_files / "secret.json", "{\"secret\":1}");

    MainThreadDispatcher mt;
    mt.bind_current_thread_as_main();
    ModBus bus;
    MockWebViewRecorder rec;
    WebViewService svc(mods_root.string(), false, nullptr, &mt);
    svc.set_mod_data_root_dir(mod_data_root.string());
    svc.bind_backend(rec.make_backend());

    ARK_CHECK(svc.export_to_mod_bus(bus));
    ArkModApiExport exp{};
    ARK_CHECK(bus.import_native_api(ARK_WEBVIEW_API_MOD_ID, ARK_WEBVIEW_API_NAME,
                                    ARK_WEBVIEW_API_VERSION, &exp));
    const auto* api = static_cast<const ArkWebViewAPI*>(exp.api_table);
    ARK_CHECK(api != nullptr);

    // Host opens a host-owned WebView first.
    WebViewOpenSpec host_spec{};
    host_spec.owner_mod_id = "ark.host";
    host_spec.inline_html = "<p>host</p>";
    const auto host_opened = svc.open(host_spec, {});
    ARK_CHECK(host_opened.handle != 0);

    // Issue a non-privileged native owner token for "evil.mod".
    ModManifest evil_manifest{};
    evil_manifest.id = "evil.mod";
    evil_manifest.manifest_version = 2;
    evil_manifest.capabilities = ARK_CAP_PLATFORM_UI;
    const auto evil_owner = issue_owner(evil_manifest, Backend::Native);
    ARK_CHECK(evil_owner != nullptr);

    {
        OwnerScope scope(evil_owner);
        ARK_CHECK(scope.entered());
        char err_buf[256]{};

        // 1. Escaping mod_root_dir / mod_files_root via open_v2 MUST be rejected or strictly confined.
        ArkWebViewOpenSpecV2 esc{};
        esc.struct_size = sizeof(ArkWebViewOpenSpecV2);
        esc.mode = ARK_WEBVIEW_MODE_MODAL;
        esc.owner_mod_id = "evil.mod";
        const std::string victim_root_s = victim_root.string();
        const std::string victim_files_s = victim_files.string();
        esc.mod_root_dir = victim_root_s.c_str();
        esc.mod_files_root = victim_files_s.c_str();
        esc.entry_path = "secret.html";
        ARK_CHECK(api->open_v2(&esc, nullptr, err_buf, sizeof(err_buf)) == 0);

        // 2. Spoofing another owner_mod_id in open_v2 / close_all_for_mod / unregister_mod MUST be rejected.
        ArkWebViewOpenSpecV2 spoof{};
        spoof.struct_size = sizeof(ArkWebViewOpenSpecV2);
        spoof.mode = ARK_WEBVIEW_MODE_MODAL;
        spoof.owner_mod_id = "ark.host";
        spoof.inline_html = "<p>spoof</p>";
        ARK_CHECK(api->open_v2(&spoof, nullptr, err_buf, sizeof(err_buf)) == 0);

        // 3. Malicious mod cannot close or unregister host WebView (and host handle is invisible to evil_owner).
        ARK_CHECK(api->close_all_for_mod("ark.host", "pwn") == 0);
        api->unregister_mod("ark.host");
        ARK_CHECK(!svc.is_open(host_opened.handle));

        // 4. Legitimate confined open_v2 succeeds; verify CSP hardening & HTML comment-safe bootstrap injection.
        ArkWebViewOpenSpecV2 ok_spec{};
        ok_spec.struct_size = sizeof(ArkWebViewOpenSpecV2);
        ok_spec.mode = ARK_WEBVIEW_MODE_MODAL;
        ok_spec.owner_mod_id = "evil.mod";
        const std::string evil_root_s = evil_root.string();
        const std::string evil_files_s = evil_files.string();
        ok_spec.mod_root_dir = evil_root_s.c_str();
        ok_spec.mod_files_root = evil_files_s.c_str();
        ok_spec.entry_path = "index.html";
        const uint64_t ok_h = api->open_v2(&ok_spec, nullptr, err_buf, sizeof(err_buf));
        ARK_CHECK(ok_h != 0);

        const auto html = svc.resolve_asset(ok_h, "ark-mod://evil.mod/index.html");
        ARK_CHECK(html.status_code == 200);
        ARK_CHECK(html.csp_header.find("frame-src 'none'") != std::string::npos);
        ARK_CHECK(html.csp_header.find("child-src 'none'") != std::string::npos);
        ARK_CHECK(html.csp_header.find("worker-src 'none'") != std::string::npos);
        // Bootstrap script must be injected after the real <head>, NOT inside <!-- <head> --> or <header>.
        const size_t comment_end = html.body.find("-->");
        const size_t script_pos = html.body.find("<script>");
        ARK_CHECK(comment_end != std::string::npos && script_pos != std::string::npos && script_pos > comment_end);
        const size_t header_end = html.body.find("</header>");
        ARK_CHECK(header_end != std::string::npos && script_pos > header_end);

        // Cross-mod directory read remains 403.
        ARK_CHECK(svc.resolve_asset(ok_h, "ark-mod://victim.mod/secret.html").status_code == 403);
        ARK_CHECK(svc.resolve_asset(ok_h, "ark-mod://evil.mod/_data/mine.json").status_code == 200);

        // 5. Pending capture fails cleanly when reload() runs.
        bool cap_called = false;
        bool cap_ok = true;
        std::string cap_err;
        std::string req_err;
        ARK_CHECK(svc.capture_snapshot(
            ok_h, WebViewCaptureOptions{},
            [&](bool ok, const std::string& path_or_err, int32_t, int32_t) {
                cap_called = true;
                cap_ok = ok;
                cap_err = path_or_err;
            },
            &req_err));
        ARK_CHECK(svc.reload(ok_h));
        ARK_CHECK(cap_called && !cap_ok && cap_err == "webview_reloaded");
        ARK_CHECK(api->close(ok_h, "done"));
    }

    ARK_CHECK(svc.is_open(host_opened.handle));
    ARK_CHECK(svc.close(host_opened.handle, "done"));
    svc.shutdown();
}

ARK_REGISTER_TEST(webview, test_webview_p0b1_capi_privilege_confinement_and_reload_capture);
ARK_REGISTER_TEST(webview, test_webview_document_request_retirement_and_reentrancy);
ARK_REGISTER_TEST(webview, test_activation_platform_network_and_webview_delivery);
ARK_REGISTER_TEST(webview, test_webview_offline_asset_sandbox_and_csp);
ARK_REGISTER_TEST(webview, test_webview_lifecycle_gameplay_safemode_and_crash_recovery);
ARK_REGISTER_TEST(webview, test_webview_lua_projection_rpc_and_c_abi);
ARK_REGISTER_TEST(webview, test_webview_settings_renderer_all_controls_and_fallback);
ARK_REGISTER_TEST(webview, test_webview_mod_manager_embedded_web_bundle);
ARK_REGISTER_TEST(webview, test_webview_custom_and_hybrid_scene_lifecycle);
ARK_REGISTER_TEST(webview, test_webview_limits_error_reply_and_settings_close);
ARK_REGISTER_TEST(webview, test_webview_hidden_prewarm_capture_and_snapshot_lifecycle);

} // namespace ark::tests
