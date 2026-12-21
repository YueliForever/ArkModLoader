#include <filesystem>
#include <string>

#include "ark/core/vfs.hpp"
#include "host/runtime_host.hpp"
#include "game/targets.hpp"
#include "cocos312/node_abi.hpp"
#include "i18n_theme_service/i18n_theme_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_runtime_config.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/scene_lifecycle_service.hpp"
#include "ui_service/touch_router_service.hpp"
#include "webview_service/webview_service.hpp"

namespace ark::tests {
namespace {

// Exercise the shipped Lua files in a real user VM. These synthetic scene
// inputs test the collector, never constitute evidence of device ordering.
void run_f01_menu(bool enter_first, bool offline_required) {
    namespace fs = std::filesystem;
    using namespace runtime;
    files::ScopedTempDir dir("ark-f01");
    auto mod = dir / "mods/ark.f01_device";
    fs::create_directories(mod.parent_path());
    fs::copy(fs::path(__FILE__).parent_path() / "fixtures/f01_device_mod", mod, fs::copy_options::recursive);
    if (offline_required) {
        files::write_text_file(mod / "config.lua",
            R"(return {scenario="roundtrip", package_id="test", timeout=120, song="test", difficulty=0})");
    }
    files::write_text_file(dir / "mods_state.dat", "ark.f01_device=1\n");
    using Slots = bindings::CocosNodeSlots;
    using Lifecycle = void (*)(void*);
    void* table[bindings::GameplaySeams::kGameSceneExpectedSlots]{};
    struct Scene {
        void** slots;
        bool nested;
        unsigned char padding[4096]{};
    } node{table, enter_first};
    table[Slots::kOnEnter] = table[Slots::kOnExit] = table[Slots::kCleanup] = reinterpret_cast<void*>(+[](void*) {});
    table[Slots::kInit] = reinterpret_cast<void*>(+[](void* self) {
        const auto* scene = static_cast<Scene*>(self);
        if (scene->nested) reinterpret_cast<Lifecycle>(scene->slots[Slots::kOnEnter])(self);
        return true;
    });
    RuntimeHost host;
    const auto summary = host.start(make_test_runtime_config(dir.path()));
    ARK_CHECK(summary.error.empty() && host.is_started() && host.lua_host());
    host.notify_gl_ready();
    auto* scenes = host.service<SceneLifecycleService>();
    ARK_CHECK(scenes);
    int exit_events = 0;
    const auto exit_sub = scenes->add_exit_listener([&](std::string_view, ArkNodeHandle) { ++exit_events; });
    const auto report = dir / "mod_data/ark.f01_device/files/last.json";
    ARK_CHECK(fs::is_regular_file(report));
    ARK_CHECK(scenes->install_scene_vtable("MainMenuScene", table, std::size(table)));
    ARK_CHECK(reinterpret_cast<bool (*)(void*)>(table[Slots::kInit])(&node));
    if (!enter_first) reinterpret_cast<Lifecycle>(table[Slots::kOnEnter])(&node);
    const auto root = scenes->scene_snapshot().main;
    scenes->set_focus({1, false, false});
    ARK_CHECK(scenes->observe_running(root, true, true));
    scenes->flush_observers();
    for (int i = 0; i < 12; ++i) host.handle_director_frame(0.016f);
    const auto data = files::read_text_file(report);
    ARK_CHECK(data.find("\"event\":\"gl\"") != std::string::npos);
    ARK_CHECK(data.find("\"event\":\"ready\"") != std::string::npos);
    const auto init = data.find("\"event\":\"init\"");
    const auto enter = data.find("\"event\":\"enter\"");
    ARK_CHECK(enter != std::string::npos && init != std::string::npos && (enter < init) == enter_first);
    ARK_CHECK(data.find(offline_required ? "\"reason\":\"offline_required\"" : "\"reason\":\"complete\"")
              != std::string::npos);
    ARK_CHECK(data.find("\"event\":\"request\"") == std::string::npos);
    // Repeated native onExit() before cleanup() (observed on PauseLayer during Retry) must emit exit once.
    reinterpret_cast<Lifecycle>(table[Slots::kOnExit])(&node);
    reinterpret_cast<Lifecycle>(table[Slots::kOnExit])(&node);
    reinterpret_cast<Lifecycle>(table[Slots::kCleanup])(&node);
    ARK_CHECK(exit_events == 1);
    scenes->remove_listener(exit_sub);
    host.shutdown();
}

void test_f01_device_collector_menu() {
    run_f01_menu(false, false);
    run_f01_menu(true, false);
}

void test_f01_device_auto_launch_requires_offline() {
    run_f01_menu(false, true);
}

void test_f01_child_layers_preserve_main_scene_state() {
    namespace fs = std::filesystem;
    using namespace runtime;
    files::ScopedTempDir dir("ark-f01-child-layers");
    const fs::path web_mod_dir = dir / "mods/demo.web";
    fs::create_directories(web_mod_dir / "ui");
    files::write_text_file(web_mod_dir / "ui/index.html", "<html><body>OK</body></html>");

    using Slots = bindings::CocosNodeSlots;
    using InitFn = bool (*)(void*);
    using Lifecycle = void (*)(void*);

    struct FakeScene {
        void** slots;
        FakeScene* nested_child = nullptr;
        unsigned char padding[4096]{};
    };

    void* main_menu_vt[bindings::GameplaySeams::kGameSceneExpectedSlots]{};
    void* song_select_vt[bindings::GameplaySeams::kGameSceneExpectedSlots]{};
    void* game_scene_vt[bindings::GameplaySeams::kGameSceneExpectedSlots]{};
    void* topbar_vt[bindings::GameplaySeams::kGameSceneExpectedSlots]{};
    void* settings_vt[bindings::GameplaySeams::kGameSceneExpectedSlots]{};
    void* pause_vt[bindings::GameplaySeams::kGameSceneExpectedSlots]{};

    auto setup_vt = [](void** vt) {
        vt[Slots::kOnEnter] = vt[Slots::kOnExit] = vt[Slots::kCleanup] =
            reinterpret_cast<void*>(+[](void*) {});
        vt[Slots::kInit] = reinterpret_cast<void*>(+[](void* self) -> bool {
            auto* sc = static_cast<FakeScene*>(self);
            if (sc && sc->nested_child) {
                reinterpret_cast<Lifecycle>(sc->nested_child->slots[Slots::kOnEnter])(sc->nested_child);
            }
            return true;
        });
    };
    setup_vt(main_menu_vt);
    setup_vt(song_select_vt);
    setup_vt(game_scene_vt);
    setup_vt(topbar_vt);
    setup_vt(settings_vt);
    setup_vt(pause_vt);

    FakeScene topbar_mm{topbar_vt};
    FakeScene main_menu{main_menu_vt, &topbar_mm};
    FakeScene settings_layer{settings_vt};
    FakeScene topbar_ss{topbar_vt};
    FakeScene song_select{song_select_vt, &topbar_ss};
    FakeScene game_scene{game_scene_vt};
    FakeScene pause_layer{pause_vt};

    RuntimeHost host;
    const auto summary = host.start(make_test_runtime_config(dir.path()));
    ARK_CHECK(summary.error.empty() && host.is_started());
    host.notify_gl_ready();

    auto* scenes = host.service<SceneLifecycleService>();
    auto* touch = host.service<TouchRouterService>();
    auto* cocos = host.service<CocosBridge>();
    auto* vfs = host.service<core::VirtualFileSystem>();
    auto* webview = host.service<WebViewService>();
    auto* platform = host.service<PlatformBridgeService>();
    ARK_CHECK(scenes && touch && cocos && vfs && webview && platform);
    platform->report_window_focus(true);
    host.handle_director_frame(0.016f);

    WebViewBackend mock_wv{};
    mock_wv.open = [](const WebViewBackendOpenRequest&, std::string&) { return true; };
    mock_wv.close = [](uint64_t) { return true; };
    mock_wv.eval_js = [](uint64_t, const std::string&) { return true; };
    mock_wv.set_visible = [](uint64_t, bool) { return true; };
    mock_wv.set_paused = [](uint64_t, bool) { return true; };
    mock_wv.reload = [](uint64_t) { return true; };
    webview->bind_backend(std::move(mock_wv));

    ARK_CHECK(scenes->install_scene_vtable("MainMenuScene", main_menu_vt, std::size(main_menu_vt)));
    ARK_CHECK(scenes->install_scene_vtable("SongSelectScene", song_select_vt, std::size(song_select_vt)));
    ARK_CHECK(scenes->install_scene_vtable("GameScene", game_scene_vt, std::size(game_scene_vt)));
    ARK_CHECK(scenes->install_scene_vtable("TopBar", topbar_vt, std::size(topbar_vt)));
    ARK_CHECK(scenes->install_scene_vtable("SettingsLayerV2", settings_vt, std::size(settings_vt)));
    ARK_CHECK(scenes->install_scene_vtable("PauseLayer", pause_vt, std::size(pause_vt)));

    // 1. Real Arcaea MainMenuScene sequence: onEnter() runs first, then init() triggers nested TopBar::onEnter().
    touch->set_external_focus(true);
    touch->set_running_scene_for_test(&main_menu);
    reinterpret_cast<Lifecycle>(main_menu_vt[Slots::kOnEnter])(&main_menu);
    ARK_CHECK(reinterpret_cast<InitFn>(main_menu_vt[Slots::kInit])(&main_menu));

    const ArkNodeHandle mm_root = scenes->scene_snapshot().main;
    ARK_CHECK(mm_root != kInvalidNodeHandle);
    ARK_CHECK(cocos->active_scene_root_handle() == mm_root);
    ARK_CHECK(vfs->active_scene() == "MainMenuScene");

    // Mod Manager modal + modal_only button on MainMenuScene must work after nested TopBar::onEnter().
    int modal_clicks = 0;
    int bg_clicks = 0;
    ARK_CHECK(touch->register_button(
                  "mod.bg", &main_menu, kInvalidNodeHandle, DesignRect{200.0f, 200.0f, 160.0f, 80.0f}, false,
                  [&]() { ++bg_clicks; }) != 0);
    ARK_CHECK(touch->register_button(
                  "ark.mod_manager", &main_menu, kInvalidNodeHandle, DesignRect{640.0f, 360.0f, 240.0f, 90.0f}, true,
                  [&]() { ++modal_clicks; }) != 0);
    touch->push_modal("ark.mod_manager.panel", &main_menu, "ark.mod_manager");
    ARK_CHECK(touch->has_active_modal());
    // Tapping background button must be swallowed by the modal without clicking it or pruning the modal.
    ARK_CHECK(touch->dispatch_design_touch(0, 200.0f, 200.0f));
    ARK_CHECK(touch->dispatch_design_touch(2, 200.0f, 200.0f));
    ARK_CHECK(bg_clicks == 0);
    ARK_CHECK(touch->has_active_modal());
    // Tapping modal_only button inside Mod Manager must succeed.
    ARK_CHECK(touch->dispatch_design_touch(0, 640.0f, 360.0f));
    ARK_CHECK(touch->dispatch_design_touch(2, 640.0f, 360.0f));
    ARK_CHECK(modal_clicks == 1);
    ARK_CHECK(touch->has_active_modal());

    // Key listener filtered to MainMenuScene must still match after TopBar::onEnter().
    int key_hits = 0;
    ARK_CHECK(touch->register_key_listener(
                  "mod.keys",
                  [&](const PlatformKeyEvent&) {
                      ++key_hits;
                      return true;
                  },
                  0, {"MainMenuScene"}) != 0);
    PlatformKeyEvent kev{};
    kev.key_code = 66;
    kev.action = 0;
    ARK_CHECK(touch->dispatch_key_event(kev));
    ARK_CHECK(key_hits == 1);

    // Open a scene-bound WebView on MainMenuScene; entering SettingsLayerV2 must NOT close it.
    core::ModManifest wv_manifest{};
    wv_manifest.id = "demo.web";
    wv_manifest.manifest_version = 3;
    wv_manifest.capabilities = ARK_CAP_PLATFORM_UI;
    auto wv_owner = core::issue_owner(wv_manifest, core::Backend::Lua);
    uint64_t wv_handle = 0;
    {
        core::OwnerScope scope(wv_owner);
        WebViewOpenSpec spec{};
        spec.owner_mod_id = "demo.web";
        spec.mod_root_dir = web_mod_dir.string();
        spec.entry_path = "ui/index.html";
        wv_handle = webview->open(spec, {}).handle;
    }
    ARK_CHECK(wv_handle != 0 && webview->is_open(wv_handle));

    // Closing or hiding a WebView must update SceneLifecycle interactivity immediately
    // (same frame, before the next FrameTickEvent) so launch_song / start_course never
    // rejects with stale scene_not_interactive.
    touch->pop_modal("ark.mod_manager.panel");
    scenes->observe_running(mm_root, true, true);
    ARK_CHECK(!scenes->scene_snapshot().interactive &&
              scenes->scene_snapshot().blocked == FocusBlock::WebView);
    ARK_CHECK(webview->set_visible(wv_handle, false));
    ARK_CHECK(scenes->scene_snapshot().interactive &&
              scenes->scene_snapshot().blocked == FocusBlock::None);
    ARK_CHECK(webview->set_visible(wv_handle, true));
    ARK_CHECK(!scenes->scene_snapshot().interactive &&
              scenes->scene_snapshot().blocked == FocusBlock::WebView);
    ARK_CHECK(webview->close(wv_handle, "launch_test"));
    ARK_CHECK(scenes->scene_snapshot().interactive &&
              scenes->scene_snapshot().blocked == FocusBlock::None);
    {
        core::OwnerScope scope(wv_owner);
        WebViewOpenSpec spec{};
        spec.owner_mod_id = "demo.web";
        spec.mod_root_dir = web_mod_dir.string();
        spec.entry_path = "ui/index.html";
        wv_handle = webview->open(spec, {}).handle;
    }
    ARK_CHECK(wv_handle != 0 && webview->is_open(wv_handle));
    ARK_CHECK(!scenes->scene_snapshot().interactive &&
              scenes->scene_snapshot().blocked == FocusBlock::WebView);

    // 2. SettingsLayerV2 (OverlayLayer while running_scene is still MainMenuScene):
    //    Mod Manager / SettingsUiInjector modals owned by SettingsLayerV2 must work too!
    //    Hide the background WebView while testing Cocos modal touches (a visible WebView owns touch focus).
    ARK_CHECK(webview->set_visible(wv_handle, false));
    reinterpret_cast<Lifecycle>(settings_vt[Slots::kOnEnter])(&settings_layer);
    ARK_CHECK(cocos->active_scene_root_handle() == mm_root);
    ARK_CHECK(vfs->active_scene() == "MainMenuScene");
    ARK_CHECK(webview->is_open(wv_handle));

    int settings_modal_clicks = 0;
    ARK_CHECK(touch->register_button(
                  "ark.mod_manager", &settings_layer, kInvalidNodeHandle, DesignRect{500.0f, 300.0f, 200.0f, 80.0f}, true,
                  [&]() { ++settings_modal_clicks; }) != 0);
    touch->push_modal("ark.mod_manager.settings_panel", &settings_layer, "ark.mod_manager");
    ARK_CHECK(touch->has_active_modal());
    ARK_CHECK(touch->dispatch_design_touch(0, 500.0f, 300.0f));
    ARK_CHECK(touch->dispatch_design_touch(2, 500.0f, 300.0f));
    ARK_CHECK(settings_modal_clicks == 1);

    reinterpret_cast<Lifecycle>(settings_vt[Slots::kOnExit])(&settings_layer);
    reinterpret_cast<Lifecycle>(settings_vt[Slots::kCleanup])(&settings_layer);
    ARK_CHECK(!touch->has_active_modal());
    ARK_CHECK(cocos->active_scene_root_handle() == mm_root);
    ARK_CHECK(webview->is_open(wv_handle));

    // 3. Real out-of-order transition: SongSelectScene::onEnter() runs BEFORE MainMenuScene/TopBar onExit(),
    //    then SongSelectScene::init() triggers TopBar_ss::onEnter().
    touch->push_modal("ark.mod_manager.stale", &main_menu, "ark.mod_manager");
    touch->set_running_scene_for_test(&song_select);
    reinterpret_cast<Lifecycle>(song_select_vt[Slots::kOnEnter])(&song_select);
    ARK_CHECK(!touch->has_active_modal());          // MainMenu modal pruned on real main-scene switch
    ARK_CHECK(!webview->is_open(wv_handle));        // MainMenu scene-bound WebView closed on real main-scene switch

    reinterpret_cast<Lifecycle>(main_menu_vt[Slots::kOnExit])(&main_menu);
    reinterpret_cast<Lifecycle>(topbar_vt[Slots::kOnExit])(&topbar_mm);
    ARK_CHECK(reinterpret_cast<InitFn>(song_select_vt[Slots::kInit])(&song_select));
    const ArkNodeHandle ss_root = scenes->scene_snapshot().main;
    ARK_CHECK(ss_root != kInvalidNodeHandle && ss_root != mm_root);
    ARK_CHECK(cocos->active_scene_root_handle() == ss_root);
    ARK_CHECK(vfs->active_scene() == "SongSelectScene");

    // 4. GameScene + PauseLayer: PauseLayer must keep GameScene root/VFS/scoped theme & allow Pause timeline modal.
    touch->set_running_scene_for_test(&game_scene);
    reinterpret_cast<Lifecycle>(game_scene_vt[Slots::kOnEnter])(&game_scene);
    ARK_CHECK(reinterpret_cast<InitFn>(game_scene_vt[Slots::kInit])(&game_scene));
    const ArkNodeHandle gs_root = scenes->scene_snapshot().main;
    ARK_CHECK(cocos->active_scene_root_handle() == gs_root);
    ARK_CHECK(vfs->active_scene() == "GameScene");

    if (auto* theme = host.service<I18nThemeService>()) {
        ThemeSpec sp{};
        sp.id = "song_theme";
        sp.owner_mod_id = "mod.theme";
        sp.name = "Song Theme";
        ARK_CHECK(theme->register_theme(sp));
        ARK_CHECK(theme->bind_scoped_theme("mod.theme", "test_song", "song_theme"));
        theme->on_scene_enter("GameScene", "test_song");
        ARK_CHECK(theme->status().active_scoped_theme_id == "song_theme");
    }

    reinterpret_cast<Lifecycle>(pause_vt[Slots::kOnEnter])(&pause_layer);
    ARK_CHECK(cocos->active_scene_root_handle() == gs_root);
    ARK_CHECK(vfs->active_scene() == "GameScene");
    if (auto* theme = host.service<I18nThemeService>()) {
        ARK_CHECK(theme->status().active_scoped_theme_id == "song_theme");
    }
    int timeline_clicks = 0;
    ARK_CHECK(touch->register_button(
                  "mod.pause", &pause_layer, kInvalidNodeHandle, DesignRect{640.0f, 300.0f, 220.0f, 70.0f}, true,
                  [&]() { ++timeline_clicks; }) != 0);
    touch->push_modal("__ark.pause_timeline", &pause_layer, "mod.pause");
    ARK_CHECK(touch->has_active_modal());
    ARK_CHECK(touch->dispatch_design_touch(0, 640.0f, 300.0f));
    ARK_CHECK(touch->dispatch_design_touch(2, 640.0f, 300.0f));
    ARK_CHECK(timeline_clicks == 1);

    reinterpret_cast<Lifecycle>(pause_vt[Slots::kOnExit])(&pause_layer);
    reinterpret_cast<Lifecycle>(pause_vt[Slots::kOnExit])(&pause_layer);
    reinterpret_cast<Lifecycle>(pause_vt[Slots::kCleanup])(&pause_layer);
    ARK_CHECK(!touch->has_active_modal());
    ARK_CHECK(cocos->active_scene_root_handle() == gs_root);
    ARK_CHECK(vfs->active_scene() == "GameScene");

    touch->clear_running_scene_for_test();
    host.shutdown();
}

ARK_REGISTER_TEST(ui_ipc, test_f01_device_collector_menu);
ARK_REGISTER_TEST(ui_ipc, test_f01_device_auto_launch_requires_offline);
ARK_REGISTER_TEST(ui_ipc, test_f01_child_layers_preserve_main_scene_state);

} // namespace
} // namespace ark::tests
