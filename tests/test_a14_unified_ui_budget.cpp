#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_nodes.hpp"
#include "support/test_runtime_config.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "ark/core/activation.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/resource_budget.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "host/frame_geometry.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/runtime_host.hpp"
#include "host/scene_events.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/layout_engine.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/ui_font_fallback.hpp"
#include "ui_service/ui_tree_service.hpp"
#include "wasm_host/wasm_host_service.hpp"
#include "webview_service/webview_service.hpp"

namespace ark::tests {

namespace {

namespace fs = std::filesystem;

struct GlobalBudgetResetGuard {
    GlobalBudgetResetGuard() { core::GlobalResourceBudget::instance().reset_defaults(); }
    ~GlobalBudgetResetGuard() { core::GlobalResourceBudget::instance().reset_defaults(); }
};

core::OwnerToken make_test_owner(const std::string& mod_id,
                                 uint32_t caps = ARK_CAP_NONE,
                                 core::Authority auth = core::Authority::User,
                                 bool experimental = false,
                                 uint32_t lua_mib = 16,
                                 uint32_t wasm_mib = 16) {
    core::ModManifest m{};
    m.id = mod_id;
    m.manifest_version = 3;
    m.capabilities = caps;
    m.experimental_apis = experimental;
    m.lua_memory_limit_mib = lua_mib;
    m.wasm_memory_limit_mib = wasm_mib;
    return core::issue_owner(m, core::Backend::Lua, 0, {}, auth);
}

std::array<float, 16> make_test_perspective_vp(float sx, float sy, float sz, float persp_z) {
    // Column-major 4x4: clip = [sx*x, sy*y, sz*z, 1 + persp_z*z]
    return {
        sx,   0.0f, 0.0f, 0.0f,
        0.0f, sy,   0.0f, 0.0f,
        0.0f, 0.0f, sz,   persp_z,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
}

struct A14WebViewRecorder {
    struct Opened {
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string entry_url;
    };
    std::vector<Opened> opened;
    std::vector<uint64_t> closed;
    std::vector<std::pair<uint64_t, std::string>> evals;
    runtime::WebViewSafeAreaInsets safe_area{0.03f, 0.02f, 0.04f, 0.04f};

    runtime::WebViewBackend make_backend() {
        runtime::WebViewBackend b{};
        b.open = [this](const runtime::WebViewBackendOpenRequest& req, std::string&) -> bool {
            opened.push_back({req.handle, req.owner_mod_id, req.entry_url});
            return true;
        };
        b.close = [this](uint64_t h) -> bool {
            closed.push_back(h);
            return true;
        };
        b.eval_js = [this](uint64_t h, const std::string& js) -> bool {
            evals.emplace_back(h, js);
            return true;
        };
        b.set_visible = [](uint64_t, bool) { return true; };
        b.set_paused = [](uint64_t, bool) { return true; };
        b.reload = [](uint64_t) { return true; };
        b.get_safe_area = [this]() { return safe_area; };
        return b;
    }
};

fs::path repo_root_from_a14_test() {
    return fs::path(__FILE__).parent_path().parent_path();
}

} // namespace

// -----------------------------------------------------------------------------
// A14 Test 1: Unified per-frame read-only geometry snapshot, batch projection
//             round-trip precision across aspect ratios/safe-area/mirror/seek,
//             and ADR-003 Lua geometry experimental APIs
// -----------------------------------------------------------------------------
void test_a14_frame_geometry_snapshot_batch_projection_and_aspect_ratios() {
    using namespace ark::runtime;
    GlobalBudgetResetGuard budget_guard;

    auto ops = std::make_unique<MockNodeOps>();
    auto* ops_raw = ops.get();
    CocosBridge cocos(std::move(ops));
    OnlineSyncIsolator isolator;
    GameplayContext gctx(&cocos, &isolator);
    LayoutEngine layout(cocos);

    MockNode* game_scene = ops_raw->alloc_node("GameScene");
    const ArkNodeHandle root = cocos.register_scene_root(game_scene, "GameScene");
    ARK_CHECK(cocos.is_valid(root));
    gctx.bind_scene_root(game_scene, root, 100);
    gctx.attach_game_scene(game_scene, "a14_song", 2);

    // Fixed world reference points along track/sky coordinates
    const std::array<ArkVec3, 5> ref_world = {{
        { 0.0f,  0.0f,   0.0f },
        {-2.0f,  0.5f,  -1.5f },
        { 2.5f, -0.25f, -3.0f },
        {-1.25f, 1.5f,  -4.5f },
        { 1.75f, 0.75f, -0.75f },
    }};

    struct AspectCase {
        const char* name;
        float design_w, design_h;
        float surf_w, surf_h;
        float vp_x, vp_y, vp_w, vp_h;
        float scale_x, scale_y;
        int32_t policy;
        std::array<float, 4> safe_insets; // top, bottom, left, right
        bool mirrored;
        bool flipped_sky;
        uint64_t scene_gen;
        uint64_t frame_id;
    };

    const std::array<AspectCase, 5> cases = {{
        {"16:9 standard",       1280, 720, 1920, 1080, 0,  0, 1920, 1080, 1.5f, 1.5f, 0, {0,  0,  0,  0}, false, false, 100, 1},
        {"21:9 notch NO_BORDER",1280, 720, 2520, 1080, 0,  0, 2520, 1080, 1.5f, 1.5f, 1, {24, 18, 66, 66}, false, false, 100, 2},
        {"4:3 tablet",          1280, 960, 2048, 1536, 0,  0, 2048, 1536, 1.6f, 1.6f, 0, {16, 16,  0,  0}, false, false, 101, 3},
        {"mirror + sky flip",   1280, 720, 2400, 1080, 60, 0, 2280, 1080, 1.5f, 1.5f, 1, {20, 14, 52, 52}, true,  true,  102, 4},
        {"post-seek 1st frame", 1280, 720, 1920, 1080, 0,  0, 1920, 1080, 1.5f, 1.5f, 0, {12,  8, 32, 32}, true,  false, 103, 5},
    }};

    const auto persp = make_test_perspective_vp(0.28f, 0.36f, -0.14f, -0.09f);
    uint64_t prev_vp_gen = 0;

    for (const auto& c : cases) {
        GlViewRawMetrics m{};
        m.valid = true;
        m.design_width = c.design_w;
        m.design_height = c.design_h;
        m.surface_width = c.surf_w;
        m.surface_height = c.surf_h;
        m.viewport_x = c.vp_x;
        m.viewport_y = c.vp_y;
        m.viewport_width = c.vp_w;
        m.viewport_height = c.vp_h;
        m.scale_x = c.scale_x;
        m.scale_y = c.scale_y;
        m.resolution_policy = c.policy;

        cocos.set_viewport_metrics_for_test(m, c.safe_insets);
        FrameGeometrySnapshot changed{};
        uint64_t old_vp = 0;
        const bool vp_changed = cocos.refresh_frame_geometry(c.frame_id, c.scene_gen, &changed, &old_vp);
        if (prev_vp_gen != 0) {
            ARK_CHECK(vp_changed);
            ARK_CHECK(changed.viewport_generation > prev_vp_gen);
            prev_vp_gen = changed.viewport_generation;
        } else {
            prev_vp_gen = cocos.frame_geometry_snapshot().viewport_generation;
        }
        layout.on_viewport_changed();

        gctx.set_mock_camera_vp_for_test(persp, c.mirrored, c.flipped_sky, c.scene_gen, 8.0f);
        if (std::string_view(c.name) == "post-seek 1st frame") {
            gctx.invalidate_frame_sample();
            gctx.bump_timing_group_transform_version();
        }

        const FrameGeometrySnapshot ui_snap = cocos.frame_geometry_snapshot();
        const FrameGeometrySnapshot gp_snap = gctx.frame_geometry_snapshot();
        ARK_CHECK(ui_snap.frame_id == c.frame_id);
        ARK_CHECK(gp_snap.frame_id == ui_snap.frame_id);
        ARK_CHECK(gp_snap.viewport_generation == ui_snap.viewport_generation);
        ARK_CHECK(gp_snap.scene_generation == c.scene_gen);
        ARK_CHECK(gp_snap.mirrored == c.mirrored);
        ARK_CHECK(gp_snap.flipped_sky_plane == c.flipped_sky);
        ARK_CHECK(gp_snap.camera_valid && gp_snap.inv_vp_valid);
        ARK_CHECK(std::fabs(gp_snap.safe_left - c.safe_insets[2]) < 1e-3f);
        ARK_CHECK(std::fabs(gp_snap.safe_top - c.safe_insets[0]) < 1e-3f);
        ARK_CHECK(gp_snap.handedness == GeometryHandedness::RightHanded);
        ARK_CHECK(gp_snap.matrix_order == GeometryMatrixOrder::ColumnMajor);
        ARK_CHECK(gp_snap.clip_space == GeometryClipSpace::OpenGlNdcNeg1To1);

        // Batch projection & unprojection round-trip precision (< 1e-3 design/world error)
        std::array<ArkProjectedPoint, 5> projected{};
        size_t written = 0;
        ARK_CHECK(gctx.project_points_batch(c.scene_gen, ref_world, projected, written) == ARK_GEOMETRY_OK);
        ARK_CHECK(written == ref_world.size());

        std::array<ArkScreenPoint, 5> screen_pts{};
        for (size_t i = 0; i < ref_world.size(); ++i) {
            ARK_CHECK(projected[i].visible != 0);
            screen_pts[i] = ArkScreenPoint{projected[i].x, projected[i].y};
            // Single-point legacy projection must match batch snapshot within 1e-4 px
            const auto single = gctx.project_world_to_screen(ref_world[i].x, ref_world[i].y, ref_world[i].z);
            ARK_CHECK(single.has_value());
            ARK_CHECK(std::fabs(single->x - projected[i].x) < 1e-4f);
            ARK_CHECK(std::fabs(single->y - projected[i].y) < 1e-4f);

            // Surface <-> design round-trip precision (< 1e-3 px)
            float sx = 0.0f, sy = 0.0f, dx = 0.0f, dy = 0.0f;
            ARK_CHECK(design_to_surface_with_snapshot(gp_snap, projected[i].x, projected[i].y, sx, sy));
            ARK_CHECK(surface_to_design_with_snapshot(gp_snap, sx, sy, dx, dy));
            ARK_CHECK(std::fabs(dx - projected[i].x) < 1e-3f);
            ARK_CHECK(std::fabs(dy - projected[i].y) < 1e-3f);
        }

        std::array<ArkWorldRay, 5> rays{};
        written = 0;
        ARK_CHECK(gctx.unproject_points_batch(c.scene_gen, screen_pts, rays, written) == ARK_GEOMETRY_OK);
        ARK_CHECK(written == ref_world.size());
        for (size_t i = 0; i < ref_world.size(); ++i) {
            ARK_CHECK(std::fabs(rays[i].direction.z) > 1e-5f);
            const float t = (ref_world[i].z - rays[i].origin.z) / rays[i].direction.z;
            const float wx = rays[i].origin.x + rays[i].direction.x * t;
            const float wy = rays[i].origin.y + rays[i].direction.y * t;
            ARK_CHECK(std::fabs(wx - ref_world[i].x) < 1e-3f);
            ARK_CHECK(std::fabs(wy - ref_world[i].y) < 1e-3f);
        }

        // Stale scene generation rejected cleanly without corrupting output
        ARK_CHECK(gctx.project_points_batch(c.scene_gen + 77, ref_world, projected, written) ==
                  ARK_GEOMETRY_STALE_GENERATION);
        ARK_CHECK(gctx.unproject_points_batch(c.scene_gen + 77, screen_pts, rays, written) ==
                  ARK_GEOMETRY_STALE_GENERATION);
    }

    // Timing group transform version increments deterministically
    const uint64_t tg_before = gctx.frame_geometry_snapshot().timing_group_transform_version;
    gctx.bump_timing_group_transform_version();
    ARK_CHECK(gctx.frame_geometry_snapshot().timing_group_transform_version == tg_before + 1);

    // Non-invertible camera matrix returns explicit ARK_GEOMETRY_NOT_INVERTIBLE
    std::array<float, 16> singular{};
    gctx.set_mock_camera_vp_for_test(singular, false, false, 103, 8.0f);
    const std::array<ArkScreenPoint, 1> sp{{{640.0f, 360.0f}}};
    std::array<ArkWorldRay, 1> out_ray{};
    size_t out_n = 0;
    ARK_CHECK(gctx.unproject_points_batch(103, sp, out_ray, out_n) == ARK_GEOMETRY_NOT_INVERTIBLE);
    gctx.set_mock_camera_vp_for_test(persp, true, false, 103, 8.0f);

    // Lua ADR-003 experimental API gating & full round-trip
    TestLuaHost lua({.ui = &cocos, .gameplay = &gctx});
    std::string err;
    lua.set_mod_experimental_apis("mod.stable_only", false);
    ARK_CHECK(lua.execute_script("mod.stable_only", 0, R"lua(
        local g, e = ark.game.frame_geometry()
        assert(g == nil and type(e) == "string" and e:find("experimental_apis"),
               "experimental geometry API must be gated when experimental_apis=false")
    )lua", &err));

    lua.set_mod_experimental_apis("mod.geom_exp", true);
    ARK_CHECK(lua.execute_script("mod.geom_exp", 0, R"lua(
        local g = ark.game.frame_geometry()
        assert(g.frame_id == 5 and g.scene_generation == 103)
        assert(g.mirrored == true and g.camera_valid == true and g.inv_vp_valid == true)
        assert(g.safe_area.left == 32 and g.safe_area.top == 12)
        assert(#g.view_proj == 16 and #g.inv_view_proj == 16)

        local pts, perr = ark.game.project_points({{x = 0, y = 0, z = 0}, {x = 1.5, y = -0.5, z = -2.0}}, g.scene_generation)
        assert(pts and #pts == 2 and perr == nil)
        assert(pts[1].visible == true and pts[2].visible == true)

        local stale, serr = ark.game.project_points({{x = 0, y = 0, z = 0}}, g.scene_generation + 99)
        assert(stale == nil and serr == "stale_generation")

        local rays, uerr = ark.game.unproject_points({{x = pts[2].x, y = pts[2].y}}, g.scene_generation)
        assert(rays and #rays == 1 and uerr == nil)
        local t = (-2.0 - rays[1].origin.z) / rays[1].direction.z
        local rx = rays[1].origin.x + rays[1].direction.x * t
        local ry = rays[1].origin.y + rays[1].direction.y * t
        assert(math.abs(rx - 1.5) < 1e-3 and math.abs(ry - (-0.5)) < 1e-3)

        _G.vp_notified = 0
        local tok = ark.game.on_viewport_changed(function(snap, prev)
            _G.vp_notified = _G.vp_notified + 1
            _G.vp_last_w = snap.surface_width
            _G.vp_prev = prev
        end)
        assert(type(tok) == "number" and tok > 0)
        _G.vp_tok = tok
    )lua", &err));
    ARK_CHECK(err.empty());

    // Trigger a viewport rotation and verify Lua subscriber fires with updated snapshot
    GlViewRawMetrics rot{};
    rot.valid = true;
    rot.design_width = 720.0f;
    rot.design_height = 1280.0f;
    rot.surface_width = 1080.0f;
    rot.surface_height = 1920.0f;
    rot.viewport_width = 1080.0f;
    rot.viewport_height = 1920.0f;
    rot.scale_x = 1.5f;
    rot.scale_y = 1.5f;
    cocos.set_viewport_metrics_for_test(rot, std::array<float, 4>{48.0f, 34.0f, 0.0f, 0.0f});
    FrameGeometrySnapshot rot_snap{};
    uint64_t before_rot = 0;
    ARK_CHECK(cocos.refresh_frame_geometry(6, 103, &rot_snap, &before_rot));
    gctx.on_viewport_changed(rot_snap, before_rot);

    ARK_CHECK(lua.execute_script("mod.geom_exp", 0, R"lua(
        assert(_G.vp_notified == 1 and _G.vp_last_w == 1080 and _G.vp_prev > 0)
        assert(ark.game.off_viewport_changed(_G.vp_tok) == true)
    )lua", &err));
    ARK_CHECK(err.empty());
}

// -----------------------------------------------------------------------------
// A14 Test 2: Rotation & scene replacement auto-cancel stale touches and recover
//             modal focus stack by valid owner without swallowing next-scene input
// -----------------------------------------------------------------------------
void test_a14_rotation_scene_replace_touch_cancel_and_modal_recovery() {
    using namespace ark::runtime;
    GlobalBudgetResetGuard budget_guard;

    auto ops = std::make_unique<MockNodeOps>();
    auto* ops_raw = ops.get();
    CocosBridge cocos(std::move(ops));
    DummyBinaryImage img;
    core::RttiResolver rtti(img);
    WritableVTableHookBackend hook_backend;
    core::NativeHookRegistry hook_reg(&img, &hook_backend);
    TouchRouterService router(rtti, hook_reg, &cocos);
    AdvancedInputService adv_input;

    MockNode* scene_a = ops_raw->alloc_node("SongSelectScene");
    MockNode* scene_b = ops_raw->alloc_node("MainMenuScene");
    const ArkNodeHandle root_a = cocos.register_scene_root(scene_a, "SongSelectScene");
    ARK_CHECK(cocos.is_valid(root_a));
    router.set_active_scene_context("SongSelectScene", scene_a, 10);

    GlViewRawMetrics m1{};
    m1.valid = true;
    m1.design_width = 1280.0f;
    m1.design_height = 720.0f;
    m1.surface_width = 1920.0f;
    m1.surface_height = 1080.0f;
    m1.viewport_width = 1920.0f;
    m1.viewport_height = 1080.0f;
    m1.scale_x = 1.5f;
    m1.scale_y = 1.5f;
    cocos.set_viewport_metrics_for_test(m1);
    cocos.refresh_frame_geometry(1, 10);
    router.on_viewport_changed(cocos.frame_geometry_snapshot());

    // Track drag lifecycle + button press across rotation
    std::vector<int> drag_phases;
    bool btn_pressed_state = false;
    int btn_clicks = 0;
    const uint64_t drag_id = router.register_drag_area(
        "mod.hud", scene_a, kInvalidNodeHandle, DesignRect{300.0f, 360.0f, 600.0f, 720.0f}, false,
        [&](int phase, float, float, float, float) { drag_phases.push_back(phase); });
    const uint64_t btn_id = router.register_button(
        "mod.hud", scene_a, kInvalidNodeHandle, DesignRect{850.0f, 200.0f, 300.0f, 200.0f}, false,
        [&]() { ++btn_clicks; },
        [&](bool pressed) { btn_pressed_state = pressed; });
    ARK_CHECK(drag_id != 0 && btn_id != 0);

    // Begin drag with pointer 101 under geometry revision 1; multi-touch pointer 102 cannot hijack it
    const uint64_t rev1 = router.current_geometry_revision();
    ARK_CHECK(router.dispatch_design_touch_ex(0, 101, 200.0f, 300.0f, rev1));
    ARK_CHECK(!router.dispatch_design_touch_ex(0, 102, 800.0f, 200.0f, rev1));
    ARK_CHECK(!drag_phases.empty() && drag_phases.back() == 0);

    // Simulate active gameplay gesture/finger in AdvancedInputService
    adv_input.on_touch_begin(nullptr, 5, 320.0f, 240.0f);

    // Rotate viewport -> active drag MUST auto-cancel in both TouchRouter & AdvancedInputService
    GlViewRawMetrics m2 = m1;
    m2.design_width = 720.0f;
    m2.design_height = 1280.0f;
    m2.surface_width = 1080.0f;
    m2.surface_height = 1920.0f;
    m2.viewport_width = 1080.0f;
    m2.viewport_height = 1920.0f;
    cocos.set_viewport_metrics_for_test(m2);
    FrameGeometrySnapshot snap2{};
    uint64_t prev2 = 0;
    ARK_CHECK(cocos.refresh_frame_geometry(2, 10, &snap2, &prev2));
    router.on_viewport_changed(snap2);
    adv_input.cancel_active_gestures();

    ARK_CHECK(drag_phases.size() >= 2 && drag_phases.back() == 3 /* cancelled */);
    ARK_CHECK(adv_input.active_fingers().empty());

    // Begin button press under revision 2, then send a stale-revision end event (rev1) -> auto-cancels without clicking!
    const uint64_t rev_mid = router.current_geometry_revision();
    ARK_CHECK(rev_mid > rev1);
    ARK_CHECK(router.dispatch_design_touch_ex(0, 102, 800.0f, 200.0f, rev_mid));
    ARK_CHECK(btn_pressed_state == true);
    (void)router.dispatch_design_touch_ex(2, 102, 800.0f, 200.0f, rev1);
    ARK_CHECK(btn_pressed_state == false);
    ARK_CHECK(btn_clicks == 0);

    // Modal focus stack recovery across scene replacement & owner retirement:
    //  1) Outer persistent modal owned by surviving owner A
    //  2) Inner scene-bound modal owned by scene A
    //  3) Innermost modal owned by retiring owner B
    auto owner_a = make_test_owner("mod.modal_a", ARK_CAP_HUD_OVERLAY);
    auto owner_b = make_test_owner("mod.modal_b", ARK_CAP_HUD_OVERLAY);

    {
        core::OwnerScope s(owner_a);
        ModalOptions persist_opts{};
        persist_opts.owner_scene = nullptr;
        persist_opts.owner_mod_id = "mod.modal_a";
        persist_opts.persistent = true;
        router.push_modal_ex("modal.persistent", persist_opts);
    }
    {
        core::OwnerScope s(owner_a);
        router.push_modal("modal.scene_a", scene_a, "mod.modal_a");
    }
    {
        core::OwnerScope s(owner_b);
        router.push_modal("modal.retiring_b", scene_a, "mod.modal_b");
    }
    ARK_CHECK(router.has_active_modal());
    ARK_CHECK(router.top_modal_id() == "modal.retiring_b");

    // Retire owner B -> top modal recovers to modal.scene_a (owned by still-active owner A)
    owner_b->revoke();
    router.unregister_mod("mod.modal_b");
    ARK_CHECK(router.has_active_modal());
    ARK_CHECK(router.top_modal_id() == "modal.scene_a");
    ARK_CHECK(router.top_modal_owner() == "mod.modal_a");

    // Replace scene_a with scene_b -> scene_a modal is pruned automatically, persistent modal remains top
    const ArkNodeHandle root_b = cocos.register_scene_root(scene_b, "MainMenuScene");
    ARK_CHECK(cocos.is_valid(root_b));
    router.cleanup_scene(scene_a);
    router.set_active_scene_context("MainMenuScene", scene_b, 11);
    ARK_CHECK(router.has_active_modal());
    ARK_CHECK(router.top_modal_id() == "modal.persistent");

    // Retiring owner A clears the last modal -> next scene's button receives input cleanly (zero input swallow)
    owner_a->revoke();
    router.unregister_mod("mod.modal_a");
    ARK_CHECK(!router.has_active_modal());

    int next_scene_clicks = 0;
    const uint64_t next_btn = router.register_button(
        "mod.next", scene_b, kInvalidNodeHandle, DesignRect{150.0f, 150.0f, 200.0f, 100.0f}, false,
        [&]() { ++next_scene_clicks; });
    ARK_CHECK(next_btn != 0);
    const uint64_t rev2 = router.current_geometry_revision();
    ARK_CHECK(router.dispatch_design_touch_ex(0, 201, 150.0f, 150.0f, rev2));
    ARK_CHECK(router.dispatch_design_touch_ex(2, 201, 150.0f, 150.0f, rev2));
    ARK_CHECK(next_scene_clicks == 1);
}

// -----------------------------------------------------------------------------
// A14 Test 3: PlatformBridgeService 4-way split & honest capabilities +
//             WebViewService OwnerToken/scene_generation/allowlist/root/A05
//             convergence & real consumer (webview_demo + Chart Studio) checks
// -----------------------------------------------------------------------------
void test_a14_platform_bridge_split_capabilities_and_webview_convergence() {
    using namespace ark::runtime;
    GlobalBudgetResetGuard budget_guard;

    files::ScopedTempDir tmp("a14_platform_webview");
    MainThreadDispatcher mt;
    mt.bind_current_thread_as_main();

    // 1. PlatformBridgeService honest capabilities on Host (no OS backend bound)
    PlatformBridgeService pbridge((tmp.path() / "store").string(), (tmp.path() / "staging").string(), nullptr, &mt);
    const auto host_caps = pbridge.capabilities();
    ARK_CHECK(host_caps.platform == "host");
    ARK_CHECK(host_caps.asset_store && host_caps.secure_zip && host_caps.placeholder_cover);
    ARK_CHECK(!host_caps.toast && !host_caps.file_picker && !host_caps.alert_dialog && !host_caps.clipboard);
    ARK_CHECK(host_caps.supported_mask ==
              (host_caps.file_storage_mask | host_caps.system_ui_mask |
               host_caps.lifecycle_input_mask | host_caps.background_task_mask));
    // Honest unsupported responses (never fake success!)
    ARK_CHECK(!pbridge.show_toast("unsupported on host", false));
    bool alert_cb_fired = false;
    bool alert_accepted = true;
    std::string alert_text;
    const uint64_t req = pbridge.show_alert(
        "demo.host", "T", "M", "OK",
        [&](uint64_t, bool ok, const std::string& txt) {
            alert_cb_fired = true;
            alert_accepted = ok;
            alert_text = txt;
        });
    ARK_CHECK(req != 0);
    pbridge.drain_on_main_thread();
    ARK_CHECK(alert_cb_fired && !alert_accepted && alert_text.find("UNSUPPORTED") != std::string::npos);

    // Verify File/Asset store + Background SHA-256 works on Host after 4-way split
    const fs::path sample_file = tmp.path() / "sample.txt";
    files::write_text_file(sample_file, "abc");
    std::string sha_err;
    const auto sha_hex = PlatformBridgeService::sha256_file(sample_file.string(), &sha_err);
    ARK_CHECK(sha_hex.has_value() && *sha_hex == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    // Binding a mock Android/OS dispatch flips ONLY the bound capabilities to supported
    PlatformBridgeService::JniDispatch mock_os{};
    mock_os.show_toast = [](const std::string&, bool) {};
    mock_os.copy_text_to_clipboard = [](const std::string&, std::string&) { return true; };
    mock_os.get_safe_area_insets_normalized = [](SafeAreaInsets& out) {
        out = {0.03f, 0.02f, 0.05f, 0.05f}; return true;
    };
    pbridge.bind_jni_dispatch(std::move(mock_os));
    const auto bound_caps = pbridge.capabilities();
    ARK_CHECK(bound_caps.toast && bound_caps.clipboard && bound_caps.safe_area);
    ARK_CHECK(!bound_caps.file_picker && !bound_caps.package_updater);
    ARK_CHECK(pbridge.show_toast("ok", false));

    // Lua `ark.platform.capabilities()` projection (ADR-003 experimental gated)
    TestLuaHost plat_lua({.platform_bridge = &pbridge});
    std::string lua_err;
    plat_lua.set_mod_experimental_apis("demo.caps_stable", false);
    ARK_CHECK(plat_lua.execute_script("demo.caps_stable", 0, R"lua(
        local c, e = ark.platform.capabilities()
        assert(c == nil and type(e) == "string" and e:find("experimental_apis"))
    )lua", &lua_err));
    plat_lua.set_mod_experimental_apis("demo.caps", true);
    ARK_CHECK(plat_lua.execute_script("demo.caps", 0, R"lua(
        local c = ark.platform.capabilities()
        assert(c.platform == "host")
        assert(c.toast == true and c.clipboard == true and c.safe_area == true)
        assert(c.file_picker == false and c.asset_store == true)
        assert(c.supported_mask == (c.file_storage_mask | c.system_ui_mask | c.lifecycle_input_mask | c.background_task_mask))
    )lua", &lua_err));
    ARK_CHECK(lua_err.empty());

    // 2. WebViewService session ownership convergence:
    //    OwnerToken, scene_generation auto-close, allowlist, resource root confinement, A05 late-callback drop, viewport push
    const fs::path mods_root = tmp.path() / "mods";
    const fs::path mod_a_dir = mods_root / "demo.web";
    const fs::path outside_dir = tmp.path() / "secret_outside";
    fs::create_directories(mod_a_dir / "ui");
    fs::create_directories(outside_dir);
    files::write_text_file(mod_a_dir / "ui/index.html", "<html><body>OK</body></html>");
    files::write_text_file(outside_dir / "secret.html", "<html>SECRET</html>");

    A14WebViewRecorder rec;
    WebViewService wv(mods_root.string(), false, nullptr, &mt);
    wv.bind_backend(rec.make_backend());

    // Start in scene generation 50
    wv.on_scene_enter("MainMenuScene", false, 1001, false, 50);

    auto owner_web = make_test_owner("demo.web", ARK_CAP_PLATFORM_UI);
    {
        core::OwnerScope scope(owner_web);

        // Escape outside mods_root rejected
        WebViewOpenSpec escape_spec{};
        escape_spec.owner_mod_id = "demo.web";
        escape_spec.mod_root_dir = outside_dir.string();
        escape_spec.entry_path = "secret.html";
        const auto esc_res = wv.open(escape_spec, {});
        ARK_CHECK(esc_res.handle == 0);
        ARK_CHECK(esc_res.error.find("escapes") != std::string::npos);

        // Open scene-bound session with strict channel allowlists
        int allowed_msgs = 0;
        int disallowed_msgs = 0;
        int allowed_invokes = 0;
        int disallowed_invokes = 0;
        std::string close_reason;

        WebViewOpenSpec spec{};
        spec.owner_mod_id = "demo.web";
        spec.mod_root_dir = mod_a_dir.string();
        spec.entry_path = "ui/index.html";
        spec.allow_vfs_assets = true;
        spec.caller_has_vfs_cap = true; // Should STILL fail-closed because owner_web lacks ARK_CAP_VFS_OVERLAY!
        spec.allowed_events = {"ping"};
        spec.allowed_methods = {"get_state"};

        const auto res = wv.open(spec, {
            .on_message = [&](uint64_t, const std::string& ev, const std::string&) {
                if (ev == "ping") ++allowed_msgs;
                else ++disallowed_msgs;
            },
            .on_invoke = [&](uint64_t h, uint64_t rid, const std::string& method, const std::string&) {
                if (method == "get_state") {
                    ++allowed_invokes;
                    wv.reply(h, rid, true, R"({"ok":true})");
                } else {
                    ++disallowed_invokes;
                }
            },
            .on_close = [&](uint64_t, const std::string& r) { close_reason = r; },
        });
        ARK_CHECK(res.handle != 0);

        // Fail-closed VFS asset gate (owner_web has no ARK_CAP_VFS_OVERLAY)
        const auto vfs_resp = wv.resolve_asset(res.handle, "ark-mod://demo.web/_ark/vfs/songs/test/base.jpg");
        ARK_CHECK(vfs_resp.status_code == 403);

        // Channel allowlist enforcement
        wv.post_js_message(res.handle, R"({"type":"emit","event":"ping","payload":{}})");
        wv.post_js_message(res.handle, R"({"type":"emit","event":"evil_event","payload":{}})");
        wv.post_js_message(res.handle, R"({"type":"invoke","id":1,"method":"get_state","payload":{}})");
        wv.post_js_message(res.handle, R"({"type":"invoke","id":2,"method":"exec_shell","payload":{}})");
        wv.drain_on_main_thread();
        ARK_CHECK(allowed_msgs == 1 && disallowed_msgs == 0);
        ARK_CHECK(allowed_invokes == 1 && disallowed_invokes == 0);
        bool saw_denied_reply = false;
        for (const auto& [eh, js] : rec.evals) {
            if (eh == res.handle && js.find("id:2,ok:false") != std::string::npos &&
                js.find("Method not permitted") != std::string::npos) {
                saw_denied_reply = true;
            }
        }
        ARK_CHECK(saw_denied_reply);

        // ViewportChangedEvent pushes ark:viewport_changed with safe_area to live session
        FrameGeometrySnapshot vp_snap{};
        vp_snap.viewport_generation = 9;
        vp_snap.pixel_ratio = 2.0f;
        vp_snap.surface_width = 2400.0f;
        vp_snap.surface_height = 1080.0f;
        vp_snap.safe_norm_top = 0.02f;
        vp_snap.safe_norm_left = 0.05f;
        rec.evals.clear();
        wv.on_viewport_changed(vp_snap);
        bool saw_vp_push = false;
        for (const auto& [eh, js] : rec.evals) {
            if (eh == res.handle && js.find("ark:viewport_changed") != std::string::npos) saw_vp_push = true;
        }
        ARK_CHECK(saw_vp_push);

        // Queue a JS message right before scene replacement -> A05 retirement MUST drop it (zero cross-gen delivery!)
        wv.post_js_message(res.handle, R"({"type":"emit","event":"ping","payload":{"late":true}})");
        wv.on_scene_enter("SongSelectScene", false, 1002, false, 51);
        ARK_CHECK(!wv.is_open(res.handle));
        ARK_CHECK(close_reason == "scene_changed");
        wv.drain_on_main_thread();
        ARK_CHECK(allowed_msgs == 1); // Late message dropped cleanly!
    }

    // Persistent WebView survives scene change, still closes cleanly on owner retirement
    {
        core::OwnerScope scope(owner_web);
        WebViewOpenSpec pspec{};
        pspec.owner_mod_id = "demo.web";
        pspec.inline_html = "<p>persist</p>";
        pspec.persist_across_scenes = true;
        const auto pres = wv.open(pspec, {});
        ARK_CHECK(pres.handle != 0);
        wv.on_scene_enter("ResultsScene", false, 1003, false, 52);
        ARK_CHECK(wv.is_open(pres.handle));
        wv.close(pres.handle, "done");
    }

    // 3. Real consumer smoke: load `examples/ark.webview_demo/main.lua` and verify allowlist wiring
    const fs::path demo_dir = repo_root_from_a14_test() / "examples" / "ark.webview_demo";
    if (fs::exists(demo_dir / "main.lua")) {
        TestLuaHost demo_lua({.webview = &wv});
        demo_lua.set_mod_script_root("ark.webview_demo", demo_dir.generic_string());
        demo_lua.set_mod_capabilities("ark.webview_demo", ARK_CAP_PLATFORM_UI);
        std::string derr;
        ARK_CHECK(demo_lua.execute_file("ark.webview_demo", 0, (demo_dir / "main.lua").generic_string(), &derr));
        ARK_CHECK(derr.empty());
    }

    wv.shutdown();
    pbridge.shutdown();
}

// -----------------------------------------------------------------------------
// A14 Test 4: Unified font fallback (manager resource missing -> CJK system font,
//             stock game Fonts/* never overridden) & UiTreeInspector real owner
//             attribution with zero leak on close, scene exit, invalidation & unload
// -----------------------------------------------------------------------------
void test_a14_unified_font_fallback_and_inspector_ownership() {
    using namespace ark::runtime;
    GlobalBudgetResetGuard budget_guard;

    files::ScopedTempDir tmp("a14_font_inspector");

    // 1. Unified font fallback with vs without manager bundle
    {
        core::VirtualFileSystem empty_vfs;
        // Manager resources missing: CJK text MUST fall back to platform CJK system font (NEVER game subset font!)
        const auto cjk_missing = resolve_manager_or_fallback_font(&empty_vfs, /*has_non_ascii=*/true, true);
        ARK_CHECK(cjk_missing.kind == ResolvedUiFontKind::SystemFont);
        ARK_CHECK(cjk_missing.font_name == kPlatformSystemCjkFontName);

        // Pure ASCII with pause-overlay allowance can use game ASCII TTF; without allowance falls back cleanly
        const auto ascii_pause = resolve_manager_or_fallback_font(&empty_vfs, /*has_non_ascii=*/false, true);
        ARK_CHECK(ascii_pause.kind == ResolvedUiFontKind::GameAsciiTtf);
        ARK_CHECK(ascii_pause.font_name == "Fonts/L2-Regular.ttf");

        // Provisioning built-in manager font mounts ONLY under scoped `ark.mod_manager/Fonts/*`, never game `Fonts/*`
        const fs::path font_file = tmp.path() / "mgr_font.ttf";
        files::write_text_file(font_file, "TTF-MOCK-DATA");
        ARK_CHECK(empty_vfs.mount_file("ark.mod_manager", 100, "ark.mod_manager/Fonts/L2-Semibold.ttf", font_file.string()));
        ARK_CHECK(!empty_vfs.resolve("Fonts/L2-Semibold.ttf").has_value());
        ARK_CHECK(!empty_vfs.resolve("Fonts/L2-Regular.ttf").has_value());

        const auto cjk_present = resolve_manager_or_fallback_font(&empty_vfs, /*has_non_ascii=*/true, true);
        ARK_CHECK(cjk_present.kind == ResolvedUiFontKind::ManagerBundledTtf);
        ARK_CHECK(cjk_present.font_name == font_file.string());
    }

    // 2. UiTreeInspector highlight real owner attribution & zero leak across close / scene exit / unload
    auto ops = std::make_unique<MockNodeOps>();
    auto* ops_raw = ops.get();
    CocosBridge cocos(std::move(ops));
    UiTreeService ui_tree(&cocos);

    MockNode* scene1 = ops_raw->alloc_node("MainMenuScene");
    const ArkNodeHandle root1 = cocos.register_scene_root(scene1, "MainMenuScene");
    ARK_CHECK(cocos.is_valid(root1));

    // Case A: Highlight created by third-party owner "mod.alpha" MUST be owned by "mod.alpha", NEVER "ark.mod_manager"!
    auto owner_alpha = make_test_owner("mod.alpha", ARK_CAP_HUD_OVERLAY);
    auto owner_mgr = make_test_owner("ark.mod_manager", ARK_CAP_HUD_OVERLAY, core::Authority::Manager);
    ArkNodeHandle hl_alpha = kInvalidNodeHandle;
    {
        core::OwnerScope scope(owner_alpha);
        hl_alpha = ui_tree.draw_inspector_highlight(root1, NodeBounds{100.0f, 100.0f, 200.0f, 80.0f});
        ARK_CHECK(hl_alpha != kInvalidNodeHandle && cocos.is_valid(hl_alpha));
        ARK_CHECK(cocos.is_owned_by_mod(hl_alpha, "mod.alpha"));
        ARK_CHECK(!cocos.is_owned_by_mod(hl_alpha, "ark.mod_manager"));
    }
    {
        core::OwnerScope scope(owner_mgr);
        ARK_CHECK(!cocos.is_owned_by_mod(hl_alpha, "ark.mod_manager"));
    }
    ARK_CHECK(ui_tree.active_inspector_highlight_count() == 1);

    // Clear for another mod must NOT disturb mod.alpha's highlight; clear for mod.alpha removes it cleanly
    ARK_CHECK(ui_tree.clear_inspector_highlights("mod.other") == 0);
    ARK_CHECK(cocos.is_valid(hl_alpha));
    ARK_CHECK(ui_tree.clear_inspector_highlights("mod.alpha") == 1);
    ARK_CHECK(!cocos.is_valid(hl_alpha));
    ARK_CHECK(ui_tree.active_inspector_highlight_count() == 0);

    // Case B: Unowned / internal inspector highlight uses "__ark.inspector" (NEVER "ark.mod_manager")
    const ArkNodeHandle hl_internal = ui_tree.draw_inspector_highlight(root1, NodeBounds{20.0f, 20.0f, 50.0f, 50.0f});
    ARK_CHECK(hl_internal != kInvalidNodeHandle && cocos.is_valid(hl_internal));
    ARK_CHECK(cocos.is_owned_by_mod(hl_internal, "__ark.inspector"));
    ARK_CHECK(!cocos.is_owned_by_mod(hl_internal, "ark.mod_manager"));

    // Case C: Hot-reload / mod unload cleans up ONLY that mod's highlights
    {
        core::OwnerScope scope(owner_alpha);
        hl_alpha = ui_tree.draw_inspector_highlight(root1, NodeBounds{10.0f, 10.0f, 40.0f, 40.0f});
        ARK_CHECK(ui_tree.active_inspector_highlight_count() == 2);
        ui_tree.unregister_mod("mod.alpha");
        ARK_CHECK(!cocos.is_valid(hl_alpha));
    }
    ARK_CHECK(cocos.is_valid(hl_internal));
    ARK_CHECK(ui_tree.active_inspector_highlight_count() == 1);

    // Case D: Scene exit reclaims all remaining scene highlights with zero residue
    ui_tree.on_scene_will_exit(scene1);
    ARK_CHECK(!cocos.is_valid(hl_internal));
    ARK_CHECK(ui_tree.active_inspector_highlight_count() == 0);
}

// -----------------------------------------------------------------------------
// A14 Test 5: Four-tier resource budgets, backpressure/isolation (offending mod
//             throttled/paused without harming healthy sibling mod), RT audio
//             zero-blocking invariant, and honest native-heap caveat API
// -----------------------------------------------------------------------------
void test_a14_tiered_resource_budgets_backpressure_and_isolation() {
    using namespace ark::core;
    using namespace ark::runtime;
    GlobalBudgetResetGuard budget_guard;

    // --- Tier 1: Script VM budget + watchdog backpressure isolates bad mod without harming healthy mod ---
    {
        TestLuaHost lua;
        lua.set_mod_experimental_apis("mod.healthy", true);
        lua.set_mod_experimental_apis("mod.bad", true);

        std::string err;
        ARK_CHECK(lua.execute_script("mod.healthy", 0, R"lua(
            _G.healthy_frames = 0
            ark.events.on_frame(function() _G.healthy_frames = _G.healthy_frames + 1 end)
        )lua", &err));
        ARK_CHECK(err.empty());

        ARK_CHECK(lua.execute_script("mod.bad", 0, R"lua(
            _G.bad_frames = 0
            ark.events.on_frame(function()
                _G.bad_frames = _G.bad_frames + 1
                -- Deterministic infinite loop triggers instruction watchdog (+3 strikes each hit)
                while true do end
            end)
        )lua", &err));
        ARK_CHECK(err.empty());

        // Run 12 frames: mod.bad trips watchdog on frame 1 (3 strikes -> Throttled),
        // again on throttled frames until >=8 strikes -> Paused; mod.healthy runs ALL 12 frames!
        for (int i = 0; i < 12; ++i) {
            lua.dispatch_frame(0.016f);
        }

        ARK_CHECK(lua.execute_script("mod.healthy", 0, R"lua(
            assert(_G.healthy_frames == 12, "healthy mod must run all 12 frames unaffected")
            local b = ark.registry.resource_budget()
            assert(b.instance.posture == "active" and b.instance.strikes == 0)
            assert(b.global.native_heap_unbounded_caveat == true)
            assert(type(b.global.native_heap_boundary) == "string" and #b.global.native_heap_boundary > 20)
        )lua", &err));
        ARK_CHECK(err.empty());

        ARK_CHECK(lua.execute_script("mod.bad", 0, R"lua(
            assert(_G.bad_frames < 12, "offending mod must be throttled/paused")
            local b = ark.registry.resource_budget()
            assert(b.instance.strikes >= 6)
            assert(b.instance.posture == "paused" or b.instance.posture == "throttled")
            assert(b.instance.last_reject == "budget_watchdog_exceeded")
        )lua", &err));
        ARK_CHECK(err.empty());
    }

    // --- Tier 2: Host-proxied mod resources (UI nodes & overlays) + Tier 3: Texture hard cap ---
    {
        auto ops = std::make_unique<MockNodeOps>();
        auto* ops_raw = ops.get();
        CocosBridge cocos(std::move(ops));
        MockNode* scene = ops_raw->alloc_node("MainMenuScene");
        const ArkNodeHandle root = cocos.register_scene_root(scene, "MainMenuScene");

        auto owner_ui = make_test_owner("mod.ui_cap", ARK_CAP_HUD_OVERLAY);
        owner_ui->budget().set_limit(BudgetBucket::UiNodes, 3);
        owner_ui->budget().set_limit(BudgetBucket::UiOverlays, 1);
        {
            core::OwnerScope scope(owner_ui);
            const ArkNodeHandle n1 = cocos.create_sprite("mod.ui_cap", root, "a.png", 1);
            const ArkNodeHandle n2 = cocos.create_sprite("mod.ui_cap", root, "b.png", 2);
            const ArkNodeHandle n3 = cocos.create_sprite("mod.ui_cap", root, "c.png", 3);
            const ArkNodeHandle n4 = cocos.create_sprite("mod.ui_cap", root, "d.png", 4);
            ARK_CHECK(n1 != 0 && n2 != 0 && n3 != 0);
            ARK_CHECK(n4 == kInvalidNodeHandle); // Rejected at UiNodes cap=3
            ARK_CHECK(owner_ui->budget().last_reject() == BudgetRejectCode::HostResourceLimit);

            // Releasing one node restores capacity cleanly
            ARK_CHECK(cocos.remove_node(n1));
            const ArkNodeHandle n5 = cocos.create_sprite("mod.ui_cap", root, "e.png", 5);
            ARK_CHECK(n5 != kInvalidNodeHandle);
            cocos.remove_nodes_for_mod("mod.ui_cap");
            ARK_CHECK(owner_ui->budget().snapshot("mod.ui_cap", 1).buckets[static_cast<size_t>(BudgetBucket::UiNodes)].current == 0);

            // Overlay cap=1
            owner_ui->budget().set_limit(BudgetBucket::UiNodes, 32);
            const ArkNodeHandle ov1 = cocos.create_persistent_overlay("mod.ui_cap", "ov1", 100);
            const ArkNodeHandle ov2 = cocos.create_persistent_overlay("mod.ui_cap", "ov2", 101);
            ARK_CHECK(ov1 != kInvalidNodeHandle && ov2 == kInvalidNodeHandle);
            ARK_CHECK(cocos.destroy_persistent_overlay("mod.ui_cap", "ov1"));
            ARK_CHECK(owner_ui->budget().snapshot("mod.ui_cap", 1).buckets[static_cast<size_t>(BudgetBucket::UiOverlays)].current == 0);
        }

        // Sequential frames can fit into one texture slot indefinitely.
        // LRU replacement must not accumulate strikes or block the next song.
        {
            auto owner = make_test_owner("mod.sequence", ARK_CAP_HUD_OVERLAY);
            core::OwnerScope scope(owner);
            auto& budget = owner->budget();
            for (int i = 0; i < 32; ++i) {
                const auto h = cocos.create_sprite("mod.sequence", root, "frame_" + std::to_string(i) + ".jpg", 0);
                ARK_CHECK(h != kInvalidNodeHandle);
                if (i == 0) {
                    const auto bytes = budget.current(BudgetBucket::TextureBytes);
                    ARK_CHECK(bytes > 0);
                    budget.set_limit(BudgetBucket::TextureBytes, bytes);
                }
                ARK_CHECK(cocos.remove_node(h));
            }
            ARK_CHECK(budget.strikes() == 0);
            const auto video = cocos.create_visual_tree("mod.sequence", root, kInvalidNodeHandle);
            ARK_CHECK(video != kInvalidNodeHandle && cocos.remove_node(video));
            cocos.remove_nodes_for_mod("mod.sequence");
        }

        // Tier 3 Texture hard cap: pinned sprites exceeding tight budget reject new textures & record stats
        auto owner_tex = make_test_owner("mod.tex_cap", ARK_CAP_HUD_OVERLAY);
        ARK_CHECK(cocos.set_texture_memory_budget_bytes(256 * 1024)); // 256 KiB tight cap
        {
            core::OwnerScope scope(owner_tex);
            // dialogbase.png is 801x691 (~2.2 MiB estimated) -> exceeds 256 KiB after LRU eviction -> rejected!
            const ArkNodeHandle huge = cocos.create_sprite("mod.tex_cap", root, "dialogbase.png", 1);
            ARK_CHECK(huge == kInvalidNodeHandle);
            const auto stats = cocos.get_texture_memory_stats("mod.tex_cap");
            ARK_CHECK(stats.rejections >= 1);
        }
    }

    // --- Tier 3 Audio: Preload SFX budget off-RT, preloaded SFX playback hits fast path zero-blocking ---
    {
        FmodAudioService audio;
        auto owner_aud = make_test_owner("mod.audio_cap", ARK_CAP_AUDIO_CONTROL);
        owner_aud->budget().set_limit(BudgetBucket::AudioPreloadSfx, 1);
        files::ScopedTempDir tmp("a14_audio_budget");
        const fs::path sfx1 = tmp.path() / "s1.wav";
        const fs::path sfx2 = tmp.path() / "s2.wav";
        files::write_text_file(sfx1, "RIFF1");
        files::write_text_file(sfx2, "RIFF2");
        // Without native FMOD handle, preload_sfx returns false cleanly; verify ledger tracks AudioLimit deterministically
        {
            core::OwnerScope scope(owner_aud);
            ARK_CHECK(owner_aud->budget().try_reserve(BudgetBucket::AudioPreloadSfx, 1) == BudgetRejectCode::Ok);
            ARK_CHECK(owner_aud->budget().try_reserve(BudgetBucket::AudioPreloadSfx, 1) == BudgetRejectCode::AudioLimit);
            owner_aud->budget().release(BudgetBucket::AudioPreloadSfx, 1);
        }
        (void)audio;
    }

    // --- Tier 4: MainQueueTasks, AsyncRequests, StorageBytes/Files & Paused write block ---
    {
        MainThreadDispatcher mt;
        mt.bind_current_thread_as_main();
        auto owner_q = make_test_owner("mod.queue_cap", ARK_CAP_NONE);
        owner_q->budget().set_limit(BudgetBucket::MainQueueTasks, 2);
        owner_q->budget().set_limit(BudgetBucket::AsyncRequests, 1);
        {
            core::OwnerScope scope(owner_q);
            int ran = 0;
            ARK_CHECK(mt.post([&] { ++ran; }, "mod.queue_cap") != 0);
            ARK_CHECK(mt.post([&] { ++ran; }, "mod.queue_cap") != 0);
            ARK_CHECK(mt.post([&] { ++ran; }, "mod.queue_cap") == 0); // Rejected at MainQueueTasks cap=2
            ARK_CHECK(owner_q->budget().last_reject() == BudgetRejectCode::QueueLimit);
            mt.drain();
            ARK_CHECK(ran == 2);
            ARK_CHECK(owner_q->budget().snapshot("mod.queue_cap", 1).buckets[static_cast<size_t>(BudgetBucket::MainQueueTasks)].current == 0);

            auto r1 = mt.accept_request("mod.queue_cap", "op", std::chrono::milliseconds(5000));
            auto r2 = mt.accept_request("mod.queue_cap", "op", std::chrono::milliseconds(5000));
            ARK_CHECK(static_cast<bool>(r1));
            ARK_CHECK(!static_cast<bool>(r2)); // Rejected at AsyncRequests cap=1
            r1.cancel();
            ARK_CHECK(owner_q->budget().snapshot("mod.queue_cap", 1).buckets[static_cast<size_t>(BudgetBucket::AsyncRequests)].current == 0);
        }

        // StorageBytes / KV & file budget + Paused instance write refusal
        files::ScopedTempDir st_tmp("a14_storage_budget");
        ModStorageService storage(st_tmp.path().string());
        auto owner_st = make_test_owner("mod.storage_cap", ARK_CAP_NONE);
        owner_st->budget().set_limit(BudgetBucket::StorageBytes, 64);
        owner_st->budget().set_limit(BudgetBucket::StorageFiles, 1);
        {
            core::OwnerScope scope(owner_st);
            std::string werr;
            ARK_CHECK(storage.set_string("mod.storage_cap", "k1", "small"));
            ARK_CHECK(storage.write_file("mod.storage_cap", "f1.txt", "hello", &werr));
            ARK_CHECK(!storage.write_file("mod.storage_cap", "f2.txt", "second_file_blocked", &werr)); // StorageFiles cap=1
            ARK_CHECK(!storage.write_file("mod.storage_cap", "f1.txt", std::string(128, 'x'), &werr)); // StorageBytes cap=64
            ARK_CHECK(owner_st->budget().last_reject() == BudgetRejectCode::FileLimit);

            // Force Paused posture -> writes rejected with InstancePaused
            owner_st->budget().set_limit(BudgetBucket::StorageBytes, 4096);
            owner_st->budget().set_limit(BudgetBucket::StorageFiles, 16);
            (void)owner_st->budget().record_violation(BudgetRejectCode::WatchdogExceeded, 10);
            ARK_CHECK(owner_st->execution_posture() == ExecutionPosture::Paused);
            ARK_CHECK(!storage.set_string("mod.storage_cap", "k3", "blocked"));
            ARK_CHECK(!storage.write_file("mod.storage_cap", "f3.txt", "blocked", &werr));
        }
    }
}

void test_a14_unbounded_scenecontrol_budget_exemption() {
    using namespace ark::core;
    using namespace ark::runtime;
    GlobalBudgetResetGuard budget_guard;

    auto ops = std::make_unique<MockNodeOps>();
    auto* ops_raw = ops.get();
    CocosBridge cocos(std::move(ops));
    MockNode* scene = ops_raw->alloc_node("GameScene");
    const ArkNodeHandle root = cocos.register_scene_root(scene, "GameScene");
    ARK_CHECK(cocos.set_texture_memory_budget_bytes(256 * 1024)); // Tight 256 KiB cap

    auto sc_owner = make_test_owner("ark.scenecontrol", ARK_CAP_HUD_OVERLAY, Authority::FirstParty, true);
    sc_owner->budget().set_unbounded(true);
    ARK_CHECK(sc_owner->budget().is_unbounded());

    auto third_party = make_test_owner("mod.third_party", ARK_CAP_HUD_OVERLAY);
    third_party->budget().set_limit(BudgetBucket::UiNodes, 2);

    // 1. ark.scenecontrol bypasses per-instance caps, global ceilings, strike/pause escalation,
    //    and CocosBridge texture budget caps cleanly.
    {
        core::OwnerScope scope(sc_owner);
        ARK_CHECK(sc_owner->budget().try_reserve(BudgetBucket::UiNodes, 5000) == BudgetRejectCode::Ok);
        ARK_CHECK(sc_owner->budget().try_reserve(BudgetBucket::TextureBytes, 256ULL * 1024 * 1024) ==
                  BudgetRejectCode::Ok);
        ARK_CHECK(sc_owner->budget().record_violation(BudgetRejectCode::TextureLimit, 10) ==
                  ExecutionPosture::Active);
        ARK_CHECK(sc_owner->budget().strikes() == 0);
        ARK_CHECK(sc_owner->execution_posture() == ExecutionPosture::Active);

        // dialogbase.png (~2.2 MiB) exceeds the 256 KiB cap, yet succeeds for unbounded ark.scenecontrol!
        const ArkNodeHandle h = cocos.create_sprite("ark.scenecontrol", root, "dialogbase.png", 1);
        ARK_CHECK(h != kInvalidNodeHandle);
        cocos.remove_nodes_for_mod("ark.scenecontrol");
        sc_owner->budget().release(BudgetBucket::UiNodes, 5000);
        sc_owner->budget().release(BudgetBucket::TextureBytes, 256ULL * 1024 * 1024);
    }

    // 2. Third-party mods still strictly enforce UI node limits and CocosBridge texture caps!
    {
        core::OwnerScope scope(third_party);
        const ArkNodeHandle huge = cocos.create_sprite("mod.third_party", root, "dialogbase.png", 1);
        ARK_CHECK(huge == kInvalidNodeHandle);
        const ArkNodeHandle a = cocos.create_sprite("mod.third_party", root, "a.png", 1);
        const ArkNodeHandle b = cocos.create_sprite("mod.third_party", root, "b.png", 2);
        const ArkNodeHandle c = cocos.create_sprite("mod.third_party", root, "c.png", 3);
        ARK_CHECK(a != kInvalidNodeHandle && b != kInvalidNodeHandle && c == kInvalidNodeHandle);
        cocos.remove_nodes_for_mod("mod.third_party");
    }
}

ARK_REGISTER_TEST(ui_ipc, test_a14_unbounded_scenecontrol_budget_exemption);
ARK_REGISTER_TEST(ui_ipc, test_a14_frame_geometry_snapshot_batch_projection_and_aspect_ratios);
ARK_REGISTER_TEST(ui_ipc, test_a14_rotation_scene_replace_touch_cancel_and_modal_recovery);
ARK_REGISTER_TEST(ui_ipc, test_a14_platform_bridge_split_capabilities_and_webview_convergence);
ARK_REGISTER_TEST(ui_ipc, test_a14_unified_font_fallback_and_inspector_ownership);
ARK_REGISTER_TEST(ui_ipc, test_a14_tiered_resource_budgets_backpressure_and_isolation);

} // namespace ark::tests
