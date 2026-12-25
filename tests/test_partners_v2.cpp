#include "support/test_assert.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"
#include "support/test_runtime_config.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/binding_profile.hpp"
#include "ark/core/json.hpp"
#include "ark_gameplay_api.h"
#include "ark_live_art_api.h"
#include "ark_partner_api.h"
#include "ark_platform_bridge_api.h"
#include "ark_runtime_services_api.h"
#include "ark_ui_tree_api.h"
#include "ark_webview_api.h"
#include "audio_service/fmod_audio_service.hpp"
#include "data/zip_archive.hpp"
#include "host/runtime_host.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/ui_tree_service.hpp"
#include "webview_service/webview_service.hpp"

namespace ark::tests {
namespace {

using namespace ark::core;
using namespace ark::runtime;

void write_bytes(const std::filesystem::path& p, std::string_view data) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
}

RuntimeHostConfig make_partner_v2_cfg(const std::filesystem::path& tmp_root,
                                      MockNodeOps** out_ops = nullptr) {
    return make_test_runtime_config(tmp_root, {
        .with_extensions = true,
        .open_extension_dsos = true,
        .out_ops = out_ops,
    });
}

// -----------------------------------------------------------------------------
// Test 1: OnlineSyncIsolator Custom Partner HTTP Guard & Official Score Block
// -----------------------------------------------------------------------------
void test_online_sync_isolator_custom_partner_http_guard() {
    OnlineSyncIsolator iso;

    // 1. Official character endpoints must be detected; non-character paths ignored.
    ARK_CHECK(OnlineSyncIsolator::is_character_sync_http_request(1, "https://arcapi-v4.lowiro.com/concentrateavailable/43/user/me/character"));
    ARK_CHECK(OnlineSyncIsolator::is_character_sync_http_request(1, "https://arcapi-v4.lowiro.com/user/me/character/toggle_uncap"));
    ARK_CHECK(OnlineSyncIsolator::is_character_sync_http_request(1, "https://arcapi-v4.lowiro.com/user/me/character?character=10001"));
    ARK_CHECK(!OnlineSyncIsolator::is_character_sync_http_request(1, "https://arcapi-v4.lowiro.com/user/me"));
    ARK_CHECK(OnlineSyncIsolator::is_character_sync_http_request(1, "https://community.example.org/user/me/character"));
    constexpr auto favorite = "https://arcapi-v4.lowiro.com/api/43/user/me/setting/favorite_character/?x=1#test";
    for (int type : {1, 2, 3}) {
        ARK_CHECK(OnlineSyncIsolator::is_character_sync_http_request(type, favorite));
    }
    ARK_CHECK(!OnlineSyncIsolator::is_character_sync_http_request(0, favorite));
    ARK_CHECK(!OnlineSyncIsolator::is_character_sync_http_request(1, "user/me/setting/favorite_character_extra"));
    ARK_CHECK(!OnlineSyncIsolator::is_character_sync_http_request(1, "/user/me/profile?next=/user/me/setting/favorite_character"));
    // The selector can favorite or switch to a custom slot before selection callback arms custom_partner_active_.
    ARK_CHECK(!iso.should_block_http_character_sync(favorite));
    iso.set_partner_catalog_active(true);
    ARK_CHECK(iso.should_block_http_character_sync(favorite));
    ARK_CHECK(iso.should_block_http_character_sync("https://arcapi-v4.lowiro.com/user/me/character"));
    iso.set_partner_catalog_active(false);
    ARK_CHECK(!iso.should_block_http_character_sync(favorite));
    ARK_CHECK(!iso.should_block_http_character_sync("https://arcapi-v4.lowiro.com/user/me/character"));

    // 2. Disarmed by default -> neither character sync nor score upload blocked.
    ARK_CHECK(!iso.is_custom_partner_active());
    ARK_CHECK(iso.active_custom_partner_native_id() == -1);
    ARK_CHECK(!iso.should_block_http_character_sync("https://arcapi-v4.lowiro.com/user/me/character"));
    ARK_CHECK(!iso.should_block_http_score_upload("https://arcapi-v4.lowiro.com/score/song"));

    // 3. Invalid official ID (< 10000) must NOT arm the custom partner guard.
    iso.set_custom_partner_active(true, 102);
    ARK_CHECK(!iso.is_custom_partner_active());

    // 4. Arm with isolated custom native ID (10001) -> blocks official character sync & score upload (fail-closed)!
    iso.set_custom_partner_active(true, 10001);
    ARK_CHECK(iso.is_custom_partner_active());
    ARK_CHECK(iso.active_custom_partner_native_id() == 10001);
    ARK_CHECK(iso.should_block_http_character_sync("https://arcapi-v4.lowiro.com/concentrateavailable/43/user/me/character"));
    ARK_CHECK(iso.should_block_http_character_sync("https://arcapi-v4.lowiro.com/user/me/character/toggle_uncap"));
    // Fail-closed in Official mode: non-whitelisted hosts are blocked until Community origin is configured.
    ARK_CHECK(iso.should_block_http_character_sync("https://community.example.org/user/me/character"));
    ARK_CHECK(iso.should_block_http_score_upload("https://arcapi-v4.lowiro.com/score/song"));
    // In Community mode with matching api_origin, community host is allowed while *.lowiro.com remains blocked!
    iso.set_network_mode(ARK_NET_MODE_COMMUNITY, CommunityIsolationPolicy{
        .active = true,
        .api_origin = "https://community.example.org",
    });
    ARK_CHECK(!iso.should_block_http_character_sync("https://community.example.org/user/me/character"));
    ARK_CHECK(iso.should_block_http_character_sync("https://community.example.org/user/me/setting/favorite_character"));
    ARK_CHECK(iso.should_block_http_character_sync("https://arcapi-v4.lowiro.com/user/me/character"));
    iso.set_network_mode(ARK_NET_MODE_OFFICIAL);

    // 5. Disarm cleanly restores normal behavior.
    iso.set_custom_partner_active(false, -1);
    ARK_CHECK(!iso.is_custom_partner_active());
    ARK_CHECK(!iso.should_block_http_character_sync("https://arcapi-v4.lowiro.com/user/me/character"));
    ARK_CHECK(!iso.should_block_http_score_upload("https://arcapi-v4.lowiro.com/score/song"));
}

// -----------------------------------------------------------------------------
// Test 2: Kernel C-ABI v1.x Additions (create_zip_secure, UiTree Touch/Drag, WebView v2, 7.3.1 Spine Profiles)
// -----------------------------------------------------------------------------
void test_kernel_c_abi_v2_and_731_spine_profiles() {
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / "ark_partner_v2_kernel";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods", ec);

    // 1. Verify all 3 embedded 7.3.1 BindingProfiles carry verified Spine 4.2.43 symbols & unloadSFX!
    const std::array<std::tuple<const char*, const char*, const char*>, 3> k731Profiles{{
        {"android-arm64", "arm64-v8a", "831159a0f34cdb35295c9c190968ac75686ed23c"},
        {"android-arm64", "arm64-v8a", "bddf738970cd6fb180628876195edd550cf1f763"},
        {"ios-arm64", "arm64", "e0598f23b9ad36739b2f86feeeea682a"},
    }};
    for (const auto& [plat, arch, bid] : k731Profiles) {
        const auto res = BindingProfileLoader::load_for_target(plat, arch, bid);
        ARK_CHECK(res.exact_build_match && res.profile != nullptr);
        ARK_CHECK(!res.profile->platform_symbol("audio_provider_unload_sfx", "").empty());
        ARK_CHECK(res.profile->find_symbol("spine::SkeletonAnimation::createWithJsonFile") != nullptr);
        ARK_CHECK(res.profile->find_symbol("spine::SkeletonAnimation::setAnimation") != nullptr);
        ARK_CHECK(res.profile->find_symbol("spine::SkeletonAnimation::addAnimation") != nullptr);
        ARK_CHECK(res.profile->find_symbol("spine::SkeletonRenderer::setSkin") != nullptr);
        ARK_CHECK(res.profile->find_symbol("spine::SkeletonRenderer::setTwoColorTint") != nullptr);
    }

    // 2. Boot RuntimeHost and verify create_zip_secure + UiTree v1.6 + WebView v1.1 + LiveArt v1.2!
    MockNodeOps* ops_raw = nullptr;
    RuntimeHost host;
    const auto summary = host.start(make_partner_v2_cfg(tmp, &ops_raw));
    ARK_CHECK(summary.error.empty() && ops_raw != nullptr && host.loader() != nullptr);

    // 2a. PlatformBridgeAPI v1.7 create_zip_secure round-trip & executable rejection
    ArkModApiExport plat_exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(ARK_PLATFORM_BRIDGE_API_MOD_ID,
                                                         ARK_PLATFORM_BRIDGE_API_NAME,
                                                         ARK_PLATFORM_BRIDGE_API_VERSION, &plat_exp));
    ARK_CHECK(plat_exp.struct_size == sizeof(ArkPlatformBridgeAPI));
    const auto* plat_api = static_cast<const ArkPlatformBridgeAPI*>(plat_exp.api_table);
    ARK_CHECK(plat_api != nullptr && plat_api->create_zip_secure != nullptr && plat_api->extract_zip_secure != nullptr);

    const auto src_ok = tmp / "zip_src_ok";
    write_bytes(src_ok / "partner.json", R"({"id":"test.zip"})");
    write_bytes(src_ok / "assets/standing.png", "PNGDATA");
    const auto dst_zip = tmp / "out.arkpartner.zip";
    uint32_t fcnt = 0;
    uint64_t tbytes = 0;
    char err_buf[256]{};
    ARK_CHECK(plat_api->create_zip_secure(src_ok.string().c_str(), dst_zip.string().c_str(),
                                          &fcnt, &tbytes, err_buf, sizeof(err_buf)) != 0);
    ARK_CHECK(fcnt == 2 && tbytes > 0);

    const auto src_evil = tmp / "zip_src_evil";
    write_bytes(src_evil / "evil.so", std::string_view("\x7f""ELF_NATIVE_PAYLOAD", 19));
    const auto evil_zip = tmp / "evil.zip";
    ARK_CHECK(plat_api->create_zip_secure(src_evil.string().c_str(), evil_zip.string().c_str(),
                                          &fcnt, &tbytes, err_buf, sizeof(err_buf)) == 0);

    // 2b. ArkUiTreeAPI v1.7 Touch/Drag/Modal C-ABI dispatch
    ArkModApiExport ui_exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(ARK_UI_TREE_API_MOD_ID,
                                                         ARK_UI_TREE_API_NAME,
                                                         ARK_UI_TREE_API_VERSION, &ui_exp));
    ARK_CHECK(ui_exp.struct_size == sizeof(ArkUiTreeAPI));
    const auto* ui_api = static_cast<const ArkUiTreeAPI*>(ui_exp.api_table);
    ARK_CHECK(ui_api && ui_api->register_touch_button && ui_api->register_drag_rect &&
              ui_api->push_modal && ui_api->pop_modal && ui_api->set_game_input_blocked);

    auto* ui = host.service<CocosBridge>();
    auto* touch = host.service<TouchRouterService>();
    ARK_CHECK(ui != nullptr && touch != nullptr);
    MockNode* scene = ops_raw->alloc_node("MainMenuScene");
    scene->ignore_anchor = true;
    const auto root = ui->register_scene_root(scene, "MainMenuScene");
    touch->set_running_scene_for_test(scene);
    touch->set_active_scene_context("MainMenuScene", scene, 1);
    touch->set_external_focus(true);

    const auto anchor = ui->create_sprite("test.ui", root, "art.png", 0);
    auto* portrait = static_cast<MockNode*>(ui->raw_node_of(anchor));
    ARK_CHECK(portrait != nullptr);
    portrait->pos = {650, 320};
    portrait->size = {200, 100};
    portrait->rotation = 45;
    portrait->scale = {2, 1};
    ARK_CHECK(ui->contains_design_point(anchor, 650, 320));
    ARK_CHECK(!ui->contains_design_point(anchor, 750, 420)); // Inside AABB but outside rotated sprite.
    int native_clicks = 0;
    ArkUiDesignRect part{0.25f, 0.75f, 0.5f, 0.25f};
    ARK_CHECK(ui_api->create_touch_region != nullptr);
    const auto region = ui_api->create_touch_region("test.ui", anchor, &part,
        +[](void* ud) { ++*static_cast<int*>(ud); }, &native_clicks);
    auto* child = static_cast<MockNode*>(ui->raw_node_of(region));
    ARK_CHECK(child && ops_raw->get_parent(child) == portrait);
    ARK_CHECK(child->pos.x == 50 && child->pos.y == 75 && child->opacity == 0);
    portrait->size = {400, 200};
    ui->refresh_touch_regions();
    ARK_CHECK(child->pos.x == 100 && child->pos.y == 150);
    ARK_CHECK(std::abs(child->size.x * child->scale.x - 200) < 0.001f);
    ARK_CHECK(std::abs(child->size.y * child->scale.y - 50) < 0.001f);
    int topbar{}, dialog{};
    touch->register_child_layer_context(&topbar, 2, false);
    ops_raw->simulate_native_click(child);
    ARK_CHECK(native_clicks == 1);
    touch->set_external_focus(false);
    ops_raw->simulate_native_click(child);
    touch->set_external_focus(true);
    ARK_CHECK(ui_api->push_modal("test_overlay", scene, "test.ui"));
    ops_raw->simulate_native_click(child);
    touch->register_child_layer_context(&dialog, 3);
    ARK_CHECK(!touch->has_active_modal() && touch->allows_native_click(&dialog));
    touch->cleanup_scene(&dialog);
    ARK_CHECK(touch->has_active_modal() && !touch->allows_native_click(scene));
    ARK_CHECK(ui_api->pop_modal("test_overlay"));
    portrait->visible = false;
    ops_raw->simulate_native_click(child);
    portrait->visible = true;
    ARK_CHECK(native_clicks == 1);

    int clicks = 0;
    ArkUiDesignRect btn_rect{640.0f, 360.0f, 200.0f, 200.0f};
    const uint64_t bid = ui_api->register_touch_button(
        "test.ui", scene, 0, &btn_rect, false,
        +[](void* ud) { ++(*static_cast<int*>(ud)); }, nullptr, &clicks);
    ARK_CHECK(bid != 0);
    ARK_CHECK(touch->dispatch_design_touch_ex(0, 1, 640.0f, 360.0f));
    ARK_CHECK(touch->dispatch_design_touch_ex(2, 1, 640.0f, 360.0f));
    ARK_CHECK(clicks == 1);
    ARK_CHECK(touch->dispatch_design_touch_ex(0, 3, 640, 360));
    touch->register_child_layer_context(&dialog, 3);
    (void)touch->dispatch_design_touch_ex(2, 3, 640, 360);
    ARK_CHECK(!touch->dispatch_design_touch_ex(0, 4, 640, 360));
    ops_raw->simulate_native_click(child);
    ARK_CHECK(native_clicks == 1 && clicks == 1 && touch->allows_native_click(&dialog));
    touch->cleanup_scene(&dialog);
    ops_raw->simulate_native_click(child);
    ARK_CHECK(native_clicks == 2);
    ARK_CHECK(ui_api->remove_handle_node(region));
    ui->refresh_touch_regions();
    ops_raw->simulate_native_click(child);
    ARK_CHECK(native_clicks == 2);
    const auto transient = ui_api->create_touch_region("test.ui", anchor, nullptr,
        +[](void* ud) { ++*static_cast<int*>(ud); }, &native_clicks);
    ARK_CHECK(transient);
    ops_raw->remove_from_parent(ui->raw_node_of(transient));
    ui->refresh_touch_regions();
    ARK_CHECK(!ui->is_valid(transient));
    ARK_CHECK(ui_api->unregister_touch_button(bid));

    float total_dx = 0.0f;
    ArkUiDesignRect drag_rect{640.0f, 360.0f, 1280.0f, 720.0f};
    const uint64_t did = ui_api->register_drag_rect(
        "test.ui", scene, 0, &drag_rect, false,
        +[](int32_t phase, float, float, float dx, float, void* ud) -> bool {
            if (phase == 1) *static_cast<float*>(ud) += dx;
            return true;
        }, &total_dx);
    ARK_CHECK(did != 0);
    ARK_CHECK(touch->dispatch_design_touch_ex(0, 2, 500.0f, 300.0f));
    ARK_CHECK(touch->dispatch_design_touch_ex(1, 2, 545.0f, 310.0f));
    ARK_CHECK(touch->dispatch_design_touch_ex(2, 2, 545.0f, 310.0f));
    ARK_CHECK(std::fabs(total_dx - 45.0f) < 1e-3f);
    // Regression: cross-owner unregister_drag_rect (e.g. Lua ark.partner_studio calling
    // ark.partners.end_drag_calibration -> ui_tree->unregister_drag_rect) MUST succeed
    // and release the drag rect so subsequent touches are never locked!
    {
        OwnerScope other_mod(native_resource_owner("ark.partner_studio"));
        ARK_CHECK(ui_api->unregister_drag_rect(did));
    }
    ARK_CHECK(!touch->dispatch_design_touch_ex(0, 99, 500.0f, 300.0f));
    touch->clear_running_scene_for_test();
    ARK_CHECK(ui_api->push_modal("test_modal", scene, "test.ui"));
    {
        OwnerScope other_mod(native_resource_owner("ark.partner_studio"));
        ARK_CHECK(ui_api->pop_modal("test_modal"));
    }

    // 2c. ArkWebViewAPI v1.1 open_v2 + MIME/VFS audio/Spine support
    ArkModApiExport wv_exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(ARK_WEBVIEW_API_MOD_ID,
                                                         ARK_WEBVIEW_API_NAME,
                                                         ARK_WEBVIEW_API_VERSION, &wv_exp));
    ARK_CHECK(wv_exp.struct_size == sizeof(ArkWebViewAPI));
    const auto* wv_api = static_cast<const ArkWebViewAPI*>(wv_exp.api_table);
    ARK_CHECK(wv_api && wv_api->open_v2 != nullptr);

    // 2d. ArkLiveArtAPI v1.2 Spine readiness & graceful host degradation
    ArkModApiExport la_exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(ARK_LIVE_ART_API_MOD_ID,
                                                         ARK_LIVE_ART_API_NAME,
                                                         ARK_LIVE_ART_API_VERSION, &la_exp));
    ARK_CHECK(la_exp.struct_size == sizeof(ArkLiveArtAPI));
    const auto* la_api = static_cast<const ArkLiveArtAPI*>(la_exp.api_table);
    ARK_CHECK(la_api && la_api->is_spine_ready && la_api->spawn_spine && la_api->bind_partner_spine);
    ARK_CHECK(!la_api->is_spine_ready()); // headless host without 7.3.1 binary

    ArkLiveArtSpineSpec sp{};
    sp.struct_size = static_cast<uint32_t>(sizeof(ArkLiveArtSpineSpec));
    sp.skeleton_json_path = "models/char/10000/bad.skel";
    sp.atlas_path = "models/char/10000/bad.atlas";
    ARK_CHECK(la_api->spawn_spine("test.la", 0, &sp) == 0);

    host.shutdown();
    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// Test 3: PartnerStore CRUD, Asset Validation, Persistence Reload & Scheme A Native Catalog Gating
// -----------------------------------------------------------------------------
void test_partners_v2_store_crud_and_scheme_a_native_catalog() {
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / "ark_partner_v2_store";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods", ec);

    const auto sample_png = tmp / "inputs/art.png";
    const auto sample_spine_json = tmp / "inputs/aria.json";
    const auto sample_spine_skel = tmp / "inputs/aria.skel";
    const auto sample_atlas = tmp / "inputs/aria.atlas";
    const auto sample_voice = tmp / "inputs/tap1.ogg";
    const auto sample_lua = tmp / "inputs/evil.lua";
    write_bytes(sample_png, "\x89PNG\r\n\x1a\nFAKEPNG");
    write_bytes(sample_spine_json, R"({"skeleton":{"spine":"4.2.43"}})");
    write_bytes(sample_spine_skel, "BINARYSKEL");
    write_bytes(sample_atlas, "aria.png\nsize:256,256\n");
    write_bytes(sample_voice, "OggSFAKEVOICE");
    write_bytes(sample_lua, "print('nope')");

    std::string created_id;
    int32_t created_nid = 0;

    // Session 1: Create, attach assets, test Scheme A gating (Official Standard vs Offline), persist selection
    {
        RuntimeHost host;
        const auto summary = host.start(make_partner_v2_cfg(tmp));
        ARK_CHECK(summary.error.empty() && host.loader() != nullptr);

        ArkModApiExport exp{};
        ARK_CHECK(host.loader()->mod_bus().import_native_api(ARK_PARTNER_API_MOD_ID,
                                                             ARK_PARTNER_API_NAME,
                                                             ARK_PARTNER_API_VERSION, &exp));
        ARK_CHECK(exp.struct_size == sizeof(ArkPartnerSkillAPI));
        const auto* papi = static_cast<const ArkPartnerSkillAPI*>(exp.api_table);
        ARK_CHECK(papi && papi->create_partner_json && papi->set_partner_asset &&
                  papi->reload_native_catalog && papi->set_partner_transform);

        char id_buf[128]{};
        char err_buf[256]{};
        const char* create_json = R"({
            "id": "custom.aria_starlight",
            "name": "Aria",
            "title": "Starlight Weaver",
            "description": "Custom Spine partner",
            "stats": { "frag": 65, "step": 88, "over": 74 },
            "dynamic_art": {
                "enabled": true,
                "backend": "spine",
                "spine": {
                    "animations": { "idle": "idle", "greeting": "greet", "tap": ["tap_head"], "result_clear": "clear", "result_fail": "fail" }
                },
                "interaction": {
                    "touch_enabled": true,
                    "voice_enabled": true,
                    "cooldown_ms": 200,
                    "hit_zones": [
                        { "id": "head", "x": 0.34, "y": 0.06, "w": 0.32, "h": 0.20, "motion": "tap_head", "voice_group": "tap" }
                    ]
                }
            }
        })";
        ARK_CHECK(papi->create_partner_json(create_json, id_buf, sizeof(id_buf), &created_nid, err_buf, sizeof(err_buf)));
        created_id = id_buf;
        ARK_CHECK(created_id == "custom.aria_starlight");
        ARK_CHECK(created_nid >= 150 && created_nid <= 199);

        // Verify normalized hit_zones [0..1] round-trip intact (never inflated to pixel clamps!).
        {
            char hz_buf[8192]{};
            size_t hz_len = 0;
            ARK_CHECK(papi->get_partner_json(created_id.c_str(), hz_buf, sizeof(hz_buf), &hz_len));
            auto hj = json::parse(std::string_view(hz_buf, hz_len));
            ARK_CHECK(hj.has_value() && hj->find("dynamic_art"));
            const auto* inter = hj->find("dynamic_art")->find("interaction");
            ARK_CHECK(inter && inter->find("hit_zones") && inter->find("hit_zones")->is_arr() &&
                      inter->find("hit_zones")->as_arr()->size() == 1);
            const auto& hz0 = (*inter->find("hit_zones")->as_arr())[0];
            ARK_CHECK(hz0.find("w") && std::fabs(hz0.find("w")->as_num() - 0.32) < 1e-3);
            ARK_CHECK(hz0.find("h") && std::fabs(hz0.find("h")->as_num() - 0.20) < 1e-3);
        }

        // Attach valid assets; reject .skel and .lua!
        char rel_buf[256]{};
        ARK_CHECK(papi->set_partner_asset(created_id.c_str(), "standing", sample_png.string().c_str(), rel_buf, sizeof(rel_buf), err_buf, sizeof(err_buf)));
        ARK_CHECK(papi->set_partner_asset(created_id.c_str(), "spine_model", sample_spine_json.string().c_str(), rel_buf, sizeof(rel_buf), err_buf, sizeof(err_buf)));
        ARK_CHECK(papi->set_partner_asset(created_id.c_str(), "spine_atlas", sample_atlas.string().c_str(), rel_buf, sizeof(rel_buf), err_buf, sizeof(err_buf)));
        ARK_CHECK(papi->set_partner_asset(created_id.c_str(), "voice:tap", sample_voice.string().c_str(), rel_buf, sizeof(rel_buf), err_buf, sizeof(err_buf)));
        ARK_CHECK(!papi->set_partner_asset(created_id.c_str(), "spine_model", sample_spine_skel.string().c_str(), rel_buf, sizeof(rel_buf), err_buf, sizeof(err_buf)));
        ARK_CHECK(std::string_view(err_buf).find(".skel") != std::string_view::npos);
        ARK_CHECK(!papi->set_partner_asset(created_id.c_str(), "standing", sample_lua.string().c_str(), rel_buf, sizeof(rel_buf), err_buf, sizeof(err_buf)));

        // P0-C3 regression: reject JSON asset path traversal, absolute paths, and executable extensions!
        {
            char bad_id[128]{};
            int32_t bad_nid = 0;
            ARK_CHECK(!papi->create_partner_json(R"({
                "id": "custom.evil_rel", "name": "EvilRel",
                "assets": { "standing": "../../outside.png" }
            })", bad_id, sizeof(bad_id), &bad_nid, err_buf, sizeof(err_buf)));
            ARK_CHECK(!papi->create_partner_json(R"({
                "id": "custom.evil_abs", "name": "EvilAbs",
                "assets": { "standing": "/etc/passwd" }
            })", bad_id, sizeof(bad_id), &bad_nid, err_buf, sizeof(err_buf)));
            ARK_CHECK(!papi->create_partner_json(R"({
                "id": "custom.evil_exec", "name": "EvilExec",
                "voices": { "tap": ["voices/payload.lua"] }
            })", bad_id, sizeof(bad_id), &bad_nid, err_buf, sizeof(err_buf)));
            ARK_CHECK(!papi->update_partner_json(created_id.c_str(), R"({
                "dynamic_art": { "spine": { "model": "../escape.json" } }
            })", err_buf, sizeof(err_buf)));
        }

        // Duplicate gets fresh unique ID and distinct native_id
        char dup_id[128]{};
        int32_t dup_nid = 0;
        ARK_CHECK(papi->duplicate_partner(created_id.c_str(), "Aria Alt", dup_id, sizeof(dup_id), &dup_nid, err_buf, sizeof(err_buf)));
        ARK_CHECK(std::string_view(dup_id) != created_id && dup_nid != created_nid && dup_nid >= 150 && dup_nid <= 199);
        ARK_CHECK(papi->delete_partner(dup_id, err_buf, sizeof(err_buf)));

        // Set per-scene transform
        ArkPartnerTransformSpec tf{sizeof(ArkPartnerTransformSpec), 24.5f, -12.0f, 1.15f, 3.5f};
        ARK_CHECK(papi->set_partner_transform(created_id.c_str(), "MainMenuScene", &tf));

        // Scheme A Gating: Standard Official mode MUST NOT mount char/characters.json or arm isolator!
        auto& vfs = host.loader()->vfs();
        auto* iso = host.service<OnlineSyncIsolator>();
        ARK_CHECK(iso != nullptr);
        ARK_CHECK(papi->select_custom_partner(created_id.c_str()) != 0);
        ARK_CHECK(!papi->reload_native_catalog());
        ARK_CHECK(!vfs.resolve("char/characters.json").has_value());
        ARK_CHECK(!iso->is_custom_partner_active());

        // Switching to Offline sandbox mounts synthesized char/characters.json + VFS assets + arms isolator!
        host.module_registry().events().publish(SandboxChangedEvent{ARK_SANDBOX_OFFLINE});
        const auto merged_res = vfs.resolve("char/characters.json");
        ARK_CHECK(merged_res.has_value());
        ARK_CHECK(vfs.resolve("char/1080/" + std::to_string(created_nid) + ".png").has_value());
        ARK_CHECK(vfs.resolve("models/char/" + std::to_string(created_nid) + "/aria.json").has_value());
        ARK_CHECK(iso->is_custom_partner_active() && iso->active_custom_partner_native_id() == created_nid);
        constexpr auto favorite = "https://arcapi-v4.lowiro.com/user/me/setting/favorite_character";
        ARK_CHECK(iso->should_block_http_character_sync(favorite));
        ARK_CHECK(papi->select_custom_partner("") != 0);
        ARK_CHECK(!iso->is_custom_partner_active() && iso->should_block_http_character_sync(favorite));
        ARK_CHECK(papi->select_custom_partner(created_id.c_str()) != 0);

        // Parse synthesized char/characters.json and verify Spine 4.2 fields!
        std::ifstream ifs(merged_res->host_path);
        std::string merged_str((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        auto parsed = json::parse(merged_str);
        ARK_CHECK(parsed.has_value() && parsed->is_arr() && parsed->as_arr()->size() == 1);
        const auto& ch = (*parsed->as_arr())[0];
        ARK_CHECK(ch.find("character_id") && ch.find("character_id")->as_int() == created_nid);
        ARK_CHECK(ch.find("use_spine_model") && ch.find("use_spine_model")->as_int() == 1);
        ARK_CHECK(ch.find("spine_model_path") &&
                  ch.find("spine_model_path")->as_str() == "models/char/" + std::to_string(created_nid) + "/aria.json");

        // Returning to Official Standard unmounts char/characters.json and disarms isolator!
        host.module_registry().events().publish(SandboxChangedEvent{ARK_SANDBOX_STANDARD});
        ARK_CHECK(!vfs.resolve("char/characters.json").has_value());
        ARK_CHECK(!iso->is_custom_partner_active());
        ARK_CHECK(!iso->should_block_http_character_sync(favorite));

        host.shutdown();
    }

    // Session 2: Reboot RuntimeHost on same directory -> persisted partner, native_id, transform & selection survive!
    {
        RuntimeHost host;
        const auto summary = host.start(make_partner_v2_cfg(tmp));
        ARK_CHECK(summary.error.empty() && host.loader() != nullptr);

        ArkModApiExport exp{};
        ARK_CHECK(host.loader()->mod_bus().import_native_api(ARK_PARTNER_API_MOD_ID,
                                                             ARK_PARTNER_API_NAME,
                                                             ARK_PARTNER_API_VERSION, &exp));
        const auto* papi = static_cast<const ArkPartnerSkillAPI*>(exp.api_table);
        ARK_CHECK(papi != nullptr);

        char json_buf[8192]{};
        size_t len = 0;
        ARK_CHECK(papi->get_partner_json(created_id.c_str(), json_buf, sizeof(json_buf), &len));
        auto parsed = json::parse(std::string_view(json_buf, len));
        ARK_CHECK(parsed.has_value() && parsed->find("native_id") &&
                  parsed->find("native_id")->as_int() == created_nid);

        ArkPartnerTransformSpec tf{};
        ARK_CHECK(papi->get_partner_transform(created_id.c_str(), "main_menu", &tf));
        ARK_CHECK(std::fabs(tf.offset_x - 24.5f) < 1e-3f && std::fabs(tf.scale - 1.15f) < 1e-3f);

        ArkPartnerServiceStatus st{};
        papi->get_status(&st);
        ARK_CHECK(std::string_view(st.selected_custom_partner) == created_id);

        host.shutdown();
    }

    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// Test 4: Interaction Cooldown, Drag Calibration Commit/Revert, Multi-Event Skills & Consent Bridge
// -----------------------------------------------------------------------------
void test_partners_v2_interaction_skills_v2_and_consent() {
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / "ark_partner_v2_skills";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods", ec);

    MockNodeOps* ops_raw = nullptr;
    RuntimeHost host;
    const auto summary = host.start(make_partner_v2_cfg(tmp, &ops_raw));
    ARK_CHECK(summary.error.empty() && ops_raw != nullptr && host.loader() != nullptr);

    ArkModApiExport exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(ARK_PARTNER_API_MOD_ID,
                                                         ARK_PARTNER_API_NAME,
                                                         ARK_PARTNER_API_VERSION, &exp));
    const auto* papi = static_cast<const ArkPartnerSkillAPI*>(exp.api_table);
    ARK_CHECK(papi != nullptr);

    char id_buf[128]{};
    char err_buf[256]{};
    int32_t nid = 0;
    ARK_CHECK(papi->create_partner_json(R"({
        "id": "custom.nova",
        "name": "Nova",
        "dynamic_art": {
            "enabled": false,
            "interaction": {
                "touch_enabled": true,
                "voice_enabled": true,
                "cooldown_ms": 5000,
                "hit_zones": [{ "id": "head", "x": -50, "y": 50, "w": 100, "h": 100, "cooldown_ms": 5000 }]
            }
        }
    })", id_buf, sizeof(id_buf), &nid, err_buf, sizeof(err_buf)));

    // 1. Drag calibration: cancel reverts, commit persists!
    ArkPartnerTransformSpec preview{sizeof(ArkPartnerTransformSpec), 88.0f, -33.0f, 1.3f, 5.0f};
    ARK_CHECK(papi->begin_drag_calibration("custom.nova", "main_menu"));
    ARK_CHECK(papi->preview_partner_transform("custom.nova", "main_menu", &preview));
    ARK_CHECK(papi->end_drag_calibration(false)); // cancel
    ArkPartnerTransformSpec after_cancel{};
    ARK_CHECK(papi->get_partner_transform("custom.nova", "main_menu", &after_cancel));
    ARK_CHECK(std::fabs(after_cancel.offset_x) < 1e-3f);

    ARK_CHECK(papi->begin_drag_calibration("custom.nova", "main_menu"));
    ARK_CHECK(papi->preview_partner_transform("custom.nova", "main_menu", &preview));
    ARK_CHECK(papi->end_drag_calibration(true)); // commit
    ArkPartnerTransformSpec after_commit{};
    ARK_CHECK(papi->get_partner_transform("custom.nova", "main_menu", &after_commit));
    ARK_CHECK(std::fabs(after_commit.offset_x - 88.0f) < 1e-3f && std::fabs(after_commit.scale - 1.3f) < 1e-3f);

    // 2. Multi-event skill v2 with config_schema + per-partner binding enable/disable
    struct SkillEventLog {
        int selected = 0;
        int interact = 0;
        int gp_enter = 0;
        int combo_milestone = 0;
        int settle = 0;
        std::string last_cfg;
        std::string last_zone;
    } log;

    ArkCustomSkillSpec base_sk{};
    base_sk.id = "nova.overdrive";
    base_sk.name = "Overdrive";
    base_sk.description = "Multi-event test skill";
    base_sk.max_hp = 100.0f;

    ArkPartnerSkillV2Spec v2{};
    v2.struct_size = static_cast<uint32_t>(sizeof(ArkPartnerSkillV2Spec));
    v2.event_mask = 0xFFFFFFFFu;
    v2.requires_offline = 1;
    v2.combo_milestone_step = 0; // driven from config_schema / partner config!
    v2.base = &base_sk;
    v2.config_schema_json = R"([{"key":"combo_step","type":"int","default":25},{"key":"bonus","type":"float","default":3.5}])";
    v2.on_event = +[](const ArkPartnerSkillEventContext* ctx, ArkSkillDecision* dec, void* ud) {
        auto* l = static_cast<SkillEventLog*>(ud);
        if (!ctx || !l) return;
        if (ctx->config_json) l->last_cfg = ctx->config_json;
        if (ctx->zone_id) l->last_zone = ctx->zone_id;
        switch (ctx->event_kind) {
            case ARK_PARTNER_EVENT_SELECTED:        ++l->selected; break;
            case ARK_PARTNER_EVENT_INTERACT:        ++l->interact; break;
            case ARK_PARTNER_EVENT_GAMEPLAY_ENTER:  ++l->gp_enter; break;
            case ARK_PARTNER_EVENT_COMBO_MILESTONE: ++l->combo_milestone; if (dec) dec->hp_delta = 5.0f; break;
            case ARK_PARTNER_EVENT_SETTLE:          ++l->settle; break;
            default: break;
        }
    };
    v2.user_data = &log;

    ARK_CHECK(papi->register_skill_v2("community.nova_skill", &v2));
    ARK_CHECK(papi->set_partner_skill_binding("custom.nova", "community.nova_skill", "nova.overdrive",
                                              true, R"({"combo_step":10})", err_buf, sizeof(err_buf)));

    // Selecting partner fires on_partner_selected with merged config (combo_step=10, bonus=3.5)
    ARK_CHECK(papi->select_custom_partner("custom.nova") != 0);
    ARK_CHECK(log.selected == 1);
    ARK_CHECK(log.last_cfg.find("\"combo_step\":10") != std::string::npos);
    ARK_CHECK(log.last_cfg.find("\"bonus\":3.5") != std::string::npos);

    // Interaction fires on_interact and respects 5000ms cooldown on immediate second tap!
    ARK_CHECK(papi->trigger_interaction("custom.nova", "head", "MainMenuScene"));
    ARK_CHECK(log.interact == 1 && log.last_zone == "head");
    ARK_CHECK(!papi->trigger_interaction("custom.nova", "head", "MainMenuScene")); // debounced!
    ARK_CHECK(log.interact == 1);

    // Gameplay events strictly blocked in Standard mode!
    ArkGameplayActiveSceneEvent enter_ev{1, 1, {}};
    host.loader()->mod_bus().publish_binary("test", ARK_GAMEPLAY_TOPIC_ACTIVE_ENTER,
                                            ARK_GAMEPLAY_TAG_ACTIVE_ENTER, &enter_ev, sizeof(enter_ev));
    ARK_CHECK(log.gp_enter == 0);

    // Switch to Offline mode -> gameplay enter, combo milestone (combo=10), and settle all fire!
    host.module_registry().events().publish(SandboxChangedEvent{ARK_SANDBOX_OFFLINE});
    host.loader()->mod_bus().publish_binary("test", ARK_GAMEPLAY_TOPIC_ACTIVE_ENTER,
                                            ARK_GAMEPLAY_TAG_ACTIVE_ENTER, &enter_ev, sizeof(enter_ev));
    ARK_CHECK(log.gp_enter == 1);

    ArkGameplayNoteJudgedEvent nj{};
    nj.note.judge_type = 0;
    nj.snapshot.combo = 10;
    host.loader()->mod_bus().publish_binary("test", ARK_GAMEPLAY_TOPIC_NOTE_JUDGED,
                                            ARK_GAMEPLAY_TAG_NOTE_JUDGED, &nj, sizeof(nj));
    ARK_CHECK(log.combo_milestone == 1);

    ArkGameplaySettleEvent settle_ev{};
    settle_ev.cleared = 1;
    settle_ev.score = 10000000;
    host.loader()->mod_bus().publish_binary("test", ARK_GAMEPLAY_TOPIC_SETTLE,
                                            ARK_GAMEPLAY_TAG_SETTLE, &settle_ev, sizeof(settle_ev));
    ARK_CHECK(log.settle == 1);

    // Disabling the binding silences all further skill events!
    ARK_CHECK(papi->set_partner_skill_binding("custom.nova", "community.nova_skill", "nova.overdrive",
                                              false, nullptr, err_buf, sizeof(err_buf)));
    ARK_CHECK(papi->select_custom_partner("custom.nova") != 0);
    ARK_CHECK(log.selected == 1); // unchanged!

    // 3. Read-only Manager consent query & ModBus open_mod_detail request (never mutates permissions)
    char status_json[1024]{};
    size_t st_len = 0;
    ARK_CHECK(papi->get_skill_mod_status_json("community.nova_skill", status_json, sizeof(status_json), &st_len));
    auto st_parsed = json::parse(std::string_view(status_json, st_len));
    ARK_CHECK(st_parsed.has_value() && st_parsed->find("installed") &&
              st_parsed->find("installed")->as_bool() == false);

    std::string observed_topic;
    std::string observed_payload;
    const uint64_t sub = host.loader()->mod_bus().subscribe(
        "test.mgr_spy", "ark.mod_manager.open_mod_detail",
        [&](std::string_view topic, std::string_view, std::string_view payload) {
            observed_topic = std::string(topic);
            observed_payload = std::string(payload);
        });
    ARK_CHECK(papi->request_manager_consent("community.nova_skill"));
    ARK_CHECK(observed_topic == "ark.mod_manager.open_mod_detail");
    ARK_CHECK(observed_payload.find("community.nova_skill") != std::string::npos);
    host.loader()->mod_bus().unsubscribe(sub, "test.mgr_spy");

    host.shutdown();
    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// Test 5: Portable `.arkpartner.zip` Export / Import Round-Trip, Conflict Policies & Security Rejection
// -----------------------------------------------------------------------------
void test_partners_v2_portable_archive_export_import_and_security() {
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / "ark_partner_v2_archive";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods", ec);

    const auto art_file = tmp / "in/standing.png";
    const auto voice_file = tmp / "in/greet.ogg";
    write_bytes(art_file, "\x89PNG\r\n\x1a\nPORTABLE_ART_BYTES");
    write_bytes(voice_file, "OggS_PORTABLE_VOICE");

    RuntimeHost host;
    const auto summary = host.start(make_partner_v2_cfg(tmp));
    ARK_CHECK(summary.error.empty() && host.loader() != nullptr);

    ArkModApiExport exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(ARK_PARTNER_API_MOD_ID,
                                                         ARK_PARTNER_API_NAME,
                                                         ARK_PARTNER_API_VERSION, &exp));
    const auto* papi = static_cast<const ArkPartnerSkillAPI*>(exp.api_table);
    ARK_CHECK(papi && papi->export_partner_archive && papi->import_partner_archive);

    char id_buf[128]{};
    char rel_buf[256]{};
    char report_buf[4096]{};
    char err_buf[256]{};
    int32_t orig_nid = 0;

    ARK_CHECK(papi->create_partner_json(R"({
        "id": "custom.export_me",
        "name": "Exportable",
        "title": "Portable Partner",
        "skill_bindings": [{ "mod_id": "community.missing_skill", "skill_id": "ms.burst", "enabled": true }]
    })", id_buf, sizeof(id_buf), &orig_nid, err_buf, sizeof(err_buf)));
    ARK_CHECK(papi->set_partner_asset("custom.export_me", "standing", art_file.string().c_str(), rel_buf, sizeof(rel_buf), err_buf, sizeof(err_buf)));
    ARK_CHECK(papi->set_partner_asset("custom.export_me", "voice:greeting", voice_file.string().c_str(), rel_buf, sizeof(rel_buf), err_buf, sizeof(err_buf)));

    const auto archive_path = tmp / "exports/export_me.arkpartner.zip";
    ARK_CHECK(papi->export_partner_archive("custom.export_me", archive_path.string().c_str(),
                                           report_buf, sizeof(report_buf), err_buf, sizeof(err_buf)));
    ARK_CHECK(fs::is_regular_file(archive_path));

    // 1. Conflict policy "reject" fails when ID already exists.
    ARK_CHECK(!papi->import_partner_archive(archive_path.string().c_str(), "reject",
                                            report_buf, sizeof(report_buf), err_buf, sizeof(err_buf)));

    // 2. Conflict policy "rename" imports a distinct copy with fresh native_id and skill_mod_statuses!
    ARK_CHECK(papi->import_partner_archive(archive_path.string().c_str(), "rename",
                                           report_buf, sizeof(report_buf), err_buf, sizeof(err_buf)));
    auto rep_rename = json::parse(report_buf);
    ARK_CHECK(rep_rename.has_value());
    ARK_CHECK(rep_rename->find("conflict_resolved") && rep_rename->find("conflict_resolved")->as_str() == "renamed");
    ARK_CHECK(rep_rename->find("partner_id") && rep_rename->find("partner_id")->as_str() != "custom.export_me");
    ARK_CHECK(rep_rename->find("native_id") && rep_rename->find("native_id")->as_int() != orig_nid);
    const auto* sk_arr = rep_rename->find("skill_mod_statuses") ? rep_rename->find("skill_mod_statuses")->as_arr() : nullptr;
    ARK_CHECK(sk_arr != nullptr && sk_arr->size() == 1);
    ARK_CHECK((*sk_arr)[0].find("installed") && (*sk_arr)[0].find("installed")->as_bool() == false);

    // 3. Conflict policy "overwrite" preserves original native_id!
    ARK_CHECK(papi->import_partner_archive(archive_path.string().c_str(), "overwrite",
                                           report_buf, sizeof(report_buf), err_buf, sizeof(err_buf)));
    auto rep_over = json::parse(report_buf);
    ARK_CHECK(rep_over.has_value());
    ARK_CHECK(rep_over->find("conflict_resolved") && rep_over->find("conflict_resolved")->as_str() == "overwritten");
    ARK_CHECK(rep_over->find("native_id") && rep_over->find("native_id")->as_int() == orig_nid);

    // 4. Malicious archive with .lua script MUST be rejected!
    {
        const auto bad_dir = tmp / "bad_lua";
        write_bytes(bad_dir / "partner.json", R"({"id":"custom.bad_lua","name":"Bad"})");
        write_bytes(bad_dir / "evil.lua", "os.execute('bad')");
        const auto bad_zip = tmp / "bad_lua.arkpartner.zip";
        std::vector<ZipWriteEntry> entries;
        SecureZipWriter::collect_directory_entries(bad_dir, "", entries);
        ARK_CHECK(SecureZipWriter::create_from_entries(bad_zip.string(), entries).ok);
        ARK_CHECK(!papi->import_partner_archive(bad_zip.string().c_str(), "overwrite",
                                                report_buf, sizeof(report_buf), err_buf, sizeof(err_buf)));
    }

    // 5. Malicious archive with ELF binary disguised as .png MUST be rejected!
    {
        const auto bad_dir = tmp / "bad_elf";
        write_bytes(bad_dir / "partner.json", R"({"id":"custom.bad_elf","name":"BadElf","assets":{"standing":"assets/standing.png"}})");
        write_bytes(bad_dir / "assets/standing.png", std::string_view("\x7f""ELF\x02\x01\x01\x00FAKEELF", 15));
        const auto bad_zip = tmp / "bad_elf.arkpartner.zip";
        std::vector<ZipWriteEntry> entries;
        SecureZipWriter::collect_directory_entries(bad_dir, "", entries);
        ARK_CHECK(SecureZipWriter::create_from_entries(bad_zip.string(), entries).ok);
        ARK_CHECK(!papi->import_partner_archive(bad_zip.string().c_str(), "overwrite",
                                                report_buf, sizeof(report_buf), err_buf, sizeof(err_buf)));
    }

    host.shutdown();
    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// Test 6: Partner Studio Frontend Mod + Demo Skill Mod End-to-End Integration
// -----------------------------------------------------------------------------
void test_partner_studio_frontend_mod_and_skill_demo_e2e() {
    namespace fs = std::filesystem;
    const auto repo_root = fs::path(__FILE__).parent_path().parent_path();
    const auto studio_src = repo_root / "examples" / "ark.partner_studio";
    const auto skill_src = repo_root / "examples" / "ark.partner_skill_demo";
    ARK_CHECK(fs::is_directory(studio_src));
    ARK_CHECK(fs::is_directory(skill_src));

    const auto tmp = fs::temp_directory_path() / "ark_partner_studio_e2e";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods", ec);
    fs::copy(studio_src, tmp / "mods" / "ark.partner_studio", fs::copy_options::recursive, ec);
    ARK_CHECK(!ec);
    fs::copy(skill_src, tmp / "mods" / "ark.partner_skill_demo", fs::copy_options::recursive, ec);
    ARK_CHECK(!ec);

    // Pre-write a tiny test probe mod (disabled on initial boot so studio + demo skill are granted & loaded first!)
    const auto probe_dir = tmp / "mods" / "test.studio_probe";
    fs::create_directories(probe_dir, ec);
    write_bytes(probe_dir / "mod.json", R"({
        "manifest_version": 2,
        "id": "test.studio_probe",
        "name": "Partner Studio Probe",
        "version": "1.0.0",
        "loader_api": "^1.2.0",
        "type": "VIS",
        "sandbox": false,
        "enabled": false,
        "depends": ["ark.partner_studio", "ark.partner_skill_demo"],
        "experimental_apis": true,
        "entry_script": "main.lua"
    })");
    // Valid 1x1 PNG encoded as base64
    write_bytes(probe_dir / "main.lua", R"lua(
        local function rpc(method, payload)
            local r, derr = ark.dispatch.call("ark.partner_studio:rpc", { method = method, payload = payload or {} })
            assert(type(r) == "table", "dispatch failed for " .. method .. ": " .. tostring(derr))
            return r
        end

        local st0 = rpc("get_state")
        assert(st0.ok and type(st0.result) == "table", "get_state failed")
        local found_demo_skill = false
        for _, sk in ipairs(st0.result.skills or {}) do
            if sk.id == "ark.skill.starlight_resonance" and sk.owner_mod_id == "ark.partner_skill_demo" then
                found_demo_skill = (type(sk.config_schema) == "table" and type(sk.config_schema.properties) == "table")
            end
        end
        assert(found_demo_skill, "demo skill with config_schema not discovered in Partner Studio")

        -- 1. Create partner
        local cr = rpc("create_partner", {
            partner = { id = "studio.starlit", name = "Starlit", title = "Prism", flavor_quote = "Refract!" }
        })
        assert(cr.ok and cr.result.id == "studio.starlit" and cr.result.native_id >= 150, "create_partner failed")

        -- 2. Save cropped diamond icon PNG via base64 codec (and verify non-PNG is rejected!)
        local valid_png_b64 = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg=="
        local ic = rpc("save_cropped_icon", {
            partner_id = "studio.starlit",
            png_base64 = valid_png_b64,
            crop = { source = "standing", cx = 0.48, cy = 0.32, scale = 1.4 }
        })
        assert(ic.ok and ic.result.rel_path ~= "", "save_cropped_icon failed")

        local bad_ic = rpc("save_cropped_icon", {
            partner_id = "studio.starlit",
            png_base64 = "SGVsbG8gTm90IFBORw=="
        })
        assert(not bad_ic.ok, "non-PNG base64 icon should be rejected")

        -- 3. Update transform + enter/exit native drag calibration
        local tf = rpc("set_transform", {
            partner_id = "studio.starlit", scene_key = "main_menu",
            offset_x = 32, offset_y = -18, scale = 1.25, rotation = 4
        })
        assert(tf.ok, "set_transform failed")
        local dm_in = rpc("enter_native_drag_mode", { partner_id = "studio.starlit", scene_key = "main_menu" })
        assert(dm_in.ok and dm_in.result.drag_mode == true, "enter_native_drag_mode failed")
        local dm_out = rpc("exit_native_drag_mode", { commit = true })
        assert(dm_out.ok, "exit_native_drag_mode failed")

        -- 4. Bind demo skill with custom config & request Manager consent
        local sb = rpc("set_skill_binding", {
            partner_id = "studio.starlit",
            mod_id = "ark.partner_skill_demo",
            skill_id = "ark.skill.starlight_resonance",
            enabled = true,
            config = { combo_step = 25, hp_bonus = 6.0, cutin_enabled = true }
        })
        assert(sb.ok, "set_skill_binding failed")
        local sel = rpc("select_partner", { partner_id = "studio.starlit" })
        assert(sel.ok and sel.result.selected_partner_id == "studio.starlit", "select_partner failed")
        local mc = rpc("request_manager_consent", { mod_id = "ark.partner_skill_demo" })
        assert(mc.ok and mc.result.dispatched == true, "request_manager_consent + Manager dispatch failed")

        -- 5. Export .arkpartner.zip and re-import with rename conflict policy!
        local ex = rpc("export_partner", { partner_id = "studio.starlit", prompt_os_export = false })
        assert(ex.ok and type(ex.result.local_path) == "string" and ex.result.local_path ~= "", "export_partner failed")
        local im = rpc("import_partner_path", { src_path = ex.result.local_path, conflict_policy = "rename" })
        assert(im.ok and im.result.report.conflict_resolved == "renamed", "import_partner_path failed")
        assert(im.result.report.partner_id ~= "studio.starlit", "renamed import should get distinct id")

        -- Verify final state has 2 partners with enriched skill_bindings & preview_urls
        local st1 = rpc("get_state")
        assert(st1.ok and #(st1.result.partners or {}) == 2, "expected 2 partners after rename import")
        PROBE_E2E_PASSED = true
    )lua");

    RuntimeHost host;
    auto cfg = make_test_runtime_config(tmp, {
        .with_extensions = true,
        .open_extension_dsos = true,
        .auto_provision_builtin_manager = true,
    });
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.loader() != nullptr);
    if (auto* mt = host.main_thread()) {
        mt->bind_current_thread_as_main();
    }

    // Grant permissions via Manager authority (HotReloadManager) and reload mods
    auto* hrm = host.service<HotReloadManager>();
    ARK_CHECK(hrm != nullptr);
    ARK_CHECK(hrm->grant_mod_permissions("ark.partner_studio", 0xFFFFFFFFu, false));
    ARK_CHECK(hrm->set_mod_enabled("ark.partner_studio", true));
    ARK_CHECK(hrm->grant_mod_permissions("ark.partner_skill_demo", 0xFFFFFFFFu, false));
    ARK_CHECK(hrm->set_mod_enabled("ark.partner_skill_demo", true));
    ARK_CHECK(hrm->set_mod_enabled("test.studio_probe", true));

    // Confirm probe script passed every single assertion without errors!
    auto* lua_host = host.service<LuaScriptHost>();
    ARK_CHECK(lua_host != nullptr);
    const auto loaded_mods = hrm->list_mods();
    bool studio_loaded = false;
    bool skill_loaded = false;
    bool probe_loaded = false;
    for (const auto& m : loaded_mods) {
        if (m.id == "ark.partner_studio") {
            studio_loaded = m.loaded && !m.quarantined && m.last_error.empty();
        } else if (m.id == "ark.partner_skill_demo") {
            skill_loaded = m.loaded && !m.quarantined && m.last_error.empty();
        } else if (m.id == "test.studio_probe") {
            probe_loaded = m.loaded && !m.quarantined && m.last_error.empty();
        }
    }
    ARK_CHECK(studio_loaded);
    ARK_CHECK(skill_loaded);
    ARK_CHECK(probe_loaded);

    // Verify WebView offline asset sandbox serves Partner Studio's web assets & blocks Lua scripts!
    auto* wv = host.service<WebViewService>();
    ARK_CHECK(wv != nullptr);
    WebViewOpenSpec wspec{};
    wspec.owner_mod_id = "ark.partner_studio";
    wspec.mod_root_dir = (tmp / "mods" / "ark.partner_studio").string();
    wspec.entry_path = "web/index.html";
    wspec.title = "Partner Studio Test";
    wspec.allow_vfs_assets = true;
    wspec.caller_has_vfs_cap = true;
    WebViewBackend mock_backend{};
    uint64_t opened_handle = 0;
    std::string replies;
    mock_backend.open = [&](const WebViewBackendOpenRequest& r, std::string&) { opened_handle = r.handle; return true; };
    mock_backend.close = [](uint64_t) {};
    mock_backend.eval_js = [&](uint64_t, const std::string& js) { replies += js; };
    wv->bind_backend(mock_backend);
    const auto wres = wv->open(std::move(wspec), {});
    const uint64_t wh = wres.handle;
    ARK_CHECK(wh != 0 && wres.error.empty());
    const auto idx_resp = wv->resolve_asset(wh, "ark-mod://ark.partner_studio/web/index.html");
    ARK_CHECK(idx_resp.status_code == 200 && idx_resp.body.find("Partner Studio") != std::string::npos);
    ARK_CHECK(idx_resp.csp_header.find("connect-src 'none'") != std::string::npos);
    const auto css_resp = wv->resolve_asset(wh, "ark-mod://ark.partner_studio/web/styles.css");
    ARK_CHECK(css_resp.status_code == 200);
    const auto js_resp = wv->resolve_asset(wh, "ark-mod://ark.partner_studio/web/app.js");
    ARK_CHECK(js_resp.status_code == 200);
    const auto lua_resp = wv->resolve_asset(wh, "ark-mod://ark.partner_studio/main.lua");
    ARK_CHECK(lua_resp.status_code == 403);
    wv->close(wh, "test_done");
    wv->drain_on_main_thread();
    std::string err;
    ARK_CHECK(lua_host->execute_script("test.studio_probe", 0, R"lua(
        local res = ark.dispatch.call("ark.partner_studio:open", {scene = "MainMenuScene"})
        assert(res and res.ok)
    )lua", &err));
    ARK_CHECK(opened_handle != 0 && opened_handle != wh);
    // Valid 256x256 RGBA transparent PNG with uncompressed DEFLATE blocks.
    // Long zero runs exercise the real WebView/Lua budget and binary NUL handling.
    const auto png64 = "iVBORw0KGgoAAAANSUhEUgAAAQAAAAEACAYAAABccqhmAAQBH0lEQVR4AQD7/wQ" +
        std::string(87377, 'A') + "BYD6fw" + std::string(43698, 'A') + "//8" +
        std::string(87383, 'A') + "D//w" + std::string(87383, 'A') + "QKB/X4" +
        std::string(44035, 'A') + "E8AAGrLmYpAAAAAElFTkSuQmCC";
    wv->post_js_message(opened_handle,
        R"({"type":"invoke","id":88,"method":"save_cropped_icon","payload":{"partner_id":"studio.starlit","png_base64":"data:image/png;base64,)" +
        png64 + R"(","crop":{"source":"standing","cx":0.5,"cy":0.4,"scale":1.2}}})");
    wv->drain_on_main_thread();
    ARK_CHECK(replies.find("id:88,ok:true") != std::string::npos);
    bool saved = false;
    for (const auto& file : fs::recursive_directory_iterator(tmp)) {
        if (!file.is_regular_file() || file.path().filename() != "icon.png" || file.file_size() != 262488) continue;
        const auto path = file.path().generic_string();
        if (path.find("studio.starlit") != std::string::npos && path.find("/previews/") == std::string::npos) saved = true;
    }
    ARK_CHECK(saved);
    wv->close(opened_handle, "test_done");
    wv->drain_on_main_thread();

    host.shutdown();
    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// Test 7: Song-Select Probabilistic Voice & Game-Start (Skill Banner) Voice Policy
// -----------------------------------------------------------------------------
void test_partners_v2_song_select_and_game_start_voices() {
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / "ark_partner_v2_voices_extra";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "mods", ec);

    const auto ss_wav = tmp / "in/song_sel.wav";
    const auto gs_wav = tmp / "in/game_start.wav";
    write_bytes(ss_wav, "RIFF\x24\x00\x00\x00WAVEfmt ");
    write_bytes(gs_wav, "RIFF\x24\x00\x00\x00WAVEfmt ");

    RuntimeHost host;
    const auto summary = host.start(make_partner_v2_cfg(tmp));
    ARK_CHECK(summary.error.empty() && host.loader() != nullptr);

    ArkModApiExport exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(ARK_PARTNER_API_MOD_ID,
                                                         ARK_PARTNER_API_NAME,
                                                         ARK_PARTNER_API_VERSION, &exp));
    const auto* papi = static_cast<const ArkPartnerSkillAPI*>(exp.api_table);
    ARK_CHECK(papi != nullptr);

    char id_buf[128]{};
    char rel_buf[256]{};
    char json_buf[8192]{};
    char err_buf[256]{};
    size_t jlen = 0;
    int32_t nid = 0;

    ARK_CHECK(papi->create_partner_json(R"({
        "id": "custom.voice_tester",
        "name": "Voice Tester",
        "dynamic_art": {
            "enabled": false,
            "interaction": {
                "voice_enabled": true,
                "song_select_voice_chance": 0.65,
                "song_select_voice_cooldown_ms": 1500,
                "game_start_voice_enabled": true
            }
        }
    })", id_buf, sizeof(id_buf), &nid, err_buf, sizeof(err_buf)));

    ARK_CHECK(papi->set_partner_asset("custom.voice_tester", "voice:song_select",
                                      ss_wav.string().c_str(), rel_buf, sizeof(rel_buf), err_buf, sizeof(err_buf)));
    ARK_CHECK(papi->set_partner_asset("custom.voice_tester", "voice:game_start",
                                      gs_wav.string().c_str(), rel_buf, sizeof(rel_buf), err_buf, sizeof(err_buf)));

    ARK_CHECK(papi->get_partner_json("custom.voice_tester", json_buf, sizeof(json_buf), &jlen));
    auto parsed = json::parse(std::string_view(json_buf, jlen));
    ARK_CHECK(parsed.has_value());
    const auto* da = parsed->find("dynamic_art");
    const auto* inter = da ? da->find("interaction") : nullptr;
    ARK_CHECK(inter && inter->find("song_select_voice_chance") &&
              std::fabs(inter->find("song_select_voice_chance")->as_num() - 0.65) < 1e-3);
    ARK_CHECK(inter->find("song_select_voice_cooldown_ms") &&
              inter->find("song_select_voice_cooldown_ms")->as_int() == 1500);
    ARK_CHECK(inter->find("game_start_voice_enabled") &&
              inter->find("game_start_voice_enabled")->as_bool() == true);
    const auto* voices = parsed->find("voices");
    ARK_CHECK(voices && voices->find("song_select") && voices->find("song_select")->is_arr() &&
              std::get<json::JsonArray>(voices->find("song_select")->v).size() == 1);
    ARK_CHECK(voices && voices->find("game_start") && voices->find("game_start")->is_arr() &&
              std::get<json::JsonArray>(voices->find("game_start")->v).size() == 1);

    // Direct voice playback + skill_banner alias -> game_start (headless host has no native FMOD,
    // so assert graceful non-crashing invocation plus toggle/archive round-trip persistence).
    ARK_CHECK(papi->select_custom_partner("custom.voice_tester") != 0);
    (void)papi->play_partner_voice("custom.voice_tester", "song_select");
    (void)papi->play_partner_voice("custom.voice_tester", "game_start");
    (void)papi->play_partner_voice("custom.voice_tester", "skill_banner");
    ARK_CHECK(!papi->play_partner_voice("custom.voice_tester", "nonexistent_group"));

    // Portable `.arkpartner.zip` export + rename import preserves song_select & game_start pools + policy
    char report_buf[4096]{};
    const auto zip_path = tmp / "voice_tester.arkpartner.zip";
    ARK_CHECK(papi->export_partner_archive("custom.voice_tester", zip_path.string().c_str(),
                                           report_buf, sizeof(report_buf), err_buf, sizeof(err_buf)));
    ARK_CHECK(papi->import_partner_archive(zip_path.string().c_str(), "rename",
                                           report_buf, sizeof(report_buf), err_buf, sizeof(err_buf)));
    auto imp_rpt = json::parse(std::string_view(report_buf));
    ARK_CHECK(imp_rpt.has_value() && imp_rpt->find("partner_id"));
    const std::string cloned_id = imp_rpt->find("partner_id")->as_str();
    ARK_CHECK(!cloned_id.empty() && cloned_id != "custom.voice_tester");
    ARK_CHECK(papi->get_partner_json(cloned_id.c_str(), json_buf, sizeof(json_buf), &jlen));
    auto cloned = json::parse(std::string_view(json_buf, jlen));
    ARK_CHECK(cloned.has_value() && cloned->find("voices") &&
              cloned->find("voices")->find("song_select") &&
              cloned->find("voices")->find("game_start"));
    ARK_CHECK(cloned->find("dynamic_art") && cloned->find("dynamic_art")->find("interaction") &&
              std::fabs(cloned->find("dynamic_art")->find("interaction")->find("song_select_voice_chance")->as_num() - 0.65) < 1e-3);

    // Gameplay enter & exit dispatch cleanly with game_start voice enabled and no bound skills
    ArkGameplayActiveSceneEvent enter_ev{1, 1, {}};
    host.loader()->mod_bus().publish_binary("test", ARK_GAMEPLAY_TOPIC_ACTIVE_ENTER,
                                            ARK_GAMEPLAY_TAG_ACTIVE_ENTER, &enter_ev, sizeof(enter_ev));
    host.loader()->mod_bus().publish_binary("test", ARK_GAMEPLAY_TOPIC_ACTIVE_EXIT,
                                            ARK_GAMEPLAY_TAG_ACTIVE_EXIT, &enter_ev, sizeof(enter_ev));

    // Patch policy (chance=0, game_start=false) and confirm persistence
    ARK_CHECK(papi->update_partner_json("custom.voice_tester", R"({
        "dynamic_art": {
            "interaction": {
                "song_select_voice_chance": 0.0,
                "game_start_voice_enabled": false
            }
        }
    })", err_buf, sizeof(err_buf)));
    ARK_CHECK(papi->get_partner_json("custom.voice_tester", json_buf, sizeof(json_buf), &jlen));
    auto parsed2 = json::parse(std::string_view(json_buf, jlen));
    ARK_CHECK(parsed2.has_value());
    const auto* inter2 = parsed2->find("dynamic_art")->find("interaction");
    ARK_CHECK(std::fabs(inter2->find("song_select_voice_chance")->as_num()) < 1e-6);
    ARK_CHECK(inter2->find("game_start_voice_enabled")->as_bool() == false);

    host.shutdown();
    fs::remove_all(tmp, ec);
}

} // namespace

ARK_REGISTER_TEST(partners_v2, test_online_sync_isolator_custom_partner_http_guard);
ARK_REGISTER_TEST(partners_v2, test_kernel_c_abi_v2_and_731_spine_profiles);
ARK_REGISTER_TEST(partners_v2, test_partners_v2_store_crud_and_scheme_a_native_catalog);
ARK_REGISTER_TEST(partners_v2, test_partners_v2_interaction_skills_v2_and_consent);
ARK_REGISTER_TEST(partners_v2, test_partners_v2_portable_archive_export_import_and_security);
ARK_REGISTER_TEST(partners_v2, test_partner_studio_frontend_mod_and_skill_demo_e2e);
ARK_REGISTER_TEST(partners_v2, test_partners_v2_song_select_and_game_start_voices);

} // namespace ark::tests
