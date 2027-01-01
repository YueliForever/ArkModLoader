#include "support/test_assert.hpp"
#include "support/test_dso.hpp"
#include "support/test_files.hpp"
#include "support/test_runtime_config.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "ark/core/activation.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/loader.hpp"
#include "ark/core/loader_facets.hpp"
#include "ark_gameplay_api.h"
#include "ark_gameplay_visuals_api.h"
#include "ark_note_group_render_api.h"
#include "ark_scenecontrol_api.h"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "data/zip_archive.hpp"
#include "extensions/first_party_extensions.hpp"
#include "game/resolved_bindings.hpp"
#include "game/views/cocos_views.hpp"
#include "game/views/gameplay_views.hpp"
#include "gameplay_service/gameplay_visuals_service.hpp"
#include "host/runtime_host.hpp"
#include "note_pipeline/note_group_render_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"

extern "C" {
uint32_t ark_c11_phase2_visuals_abi_smoke_check(const ArkGameplayVisualsAPI* visuals_api,
                                                const ArkNoteGroupRenderAPI* notegroup_api);
int ark_test_cpp_p2_visuals_and_notegroup(const ArkHostAPI* host, const ArkModContext* ctx);
}

#include "../extensions/scenecontrol/compiler/sc_lua_compiler.hpp"
#include "../extensions/scenecontrol/core/sc_graph.hpp"
#include "../extensions/scenecontrol/importer/arccreate_aff.hpp"
#include "../extensions/scenecontrol/runtime/sc_camera_adapter.hpp"
#include "../extensions/scenecontrol/runtime/sc_notegroup_adapter.hpp"

namespace ark::tests {

void sc_test_begin_alloc_counting() noexcept;
uint64_t sc_test_end_alloc_counting() noexcept;

namespace {

constexpr float kEps = 1e-4f;
constexpr double kEpsD = 1e-5;

bool near_f(float a, float b, float eps = kEps) noexcept {
    return std::fabs(a - b) <= eps;
}

bool near_d(double a, double b, double eps = kEpsD) noexcept {
    return std::fabs(a - b) <= eps;
}

// Subclass of production OnlineSyncIsolator whose runtime_status() hook readiness can be toggled
// so tests exercise the exact production OnlineSyncIsolator::protect_write() gate & latch.
class TestOnlineSyncIsolator final : public runtime::OnlineSyncIsolator {
public:
    bool hooks_ready = true;

    runtime::IsolationRuntimeStatus runtime_status() const override {
        auto st = OnlineSyncIsolator::runtime_status();
        if (hooks_ready) {
            st.result_builders_hooked = 5;
            st.online_eligible_hooked = true;
            st.normal_submit_hooked = true;
            st.result_submits_hooked = 7;
            st.http_send_guard_hooked = true;
            st.cloud_scores_hooked = true;
            st.cloud_clears_hooked = true;
            st.score_manager_save_score_hooked = true;
            st.score_manager_save_clear_hooked = true;
        }
        return st;
    }
};

struct DummyModCtx {
    uint64_t magic = 0x53435032ULL;
};

struct SyntheticCameraBuf {
    alignas(16) std::array<uint8_t, 0x500> bytes{};

    void* ptr() noexcept { return bytes.data(); }

    void init_default(const bindings::ResolvedBindings& b,
                      float fov, float aspect, float z_near, float z_far,
                      float px, float py, float pz) noexcept {
        bytes.fill(0);
        const bindings::CocosCameraView cv(ptr(), b);
        cv.set_position_3d_or_field(bindings::RawVec3{px, py, pz});
        cv.set_rotation_3d_or_field(bindings::RawVec3{26.565f, 0.0f, 0.0f});
        cv.set_rotation_quat(bindings::RawQuat{0.22975f, 0.0f, 0.0f, 0.97325f});
        cv.set_field_of_view(fov);
        cv.set_aspect_ratio(aspect);
        cv.set_near_plane(z_near);
        cv.set_far_plane(z_far);
        bindings::RawMat4 proj{};
        runtime::GameplayVisualsService::compute_perspective_mat4(fov, aspect, z_near, z_far, proj);
        cv.set_projection_mat4(proj);
        cv.set_view_projection_dirty(0);
        cv.set_frustum_dirty(0);
    }
};

struct SyntheticCameraControllerBuf {
    alignas(16) std::array<uint8_t, 0x300> bytes{};

    void* ptr() noexcept { return bytes.data(); }

    void init(const bindings::ResolvedBindings& b, void* ground_cam, void* sky_cam, uint8_t auto_aim) noexcept {
        bytes.fill(0);
        const bindings::CameraControllerView ccv(ptr(), b);
        ccv.set_automatic_aim(auto_aim);
        std::memcpy(bytes.data() + b.camera.camera_controller_camera_ptr_offset, &ground_cam, sizeof(ground_cam));
        std::memcpy(bytes.data() + b.camera.camera_controller_sky_camera_ptr_offset, &sky_cam, sizeof(sky_cam));
    }
};

struct SyntheticNodeBuf {
    alignas(16) std::array<uint8_t, 0x600> bytes{};

    void* ptr() noexcept { return bytes.data(); }

    void init_default(const bindings::ResolvedBindings& b,
                      float px = 0.0f, float py = 0.0f, float pz = 0.0f) noexcept {
        bytes.fill(0);
        const bindings::CocosNodeView nv(ptr(), b);
        nv.set_visible_field(true);
        nv.set_real_opacity_field(255);
        nv.set_displayed_opacity_field(255);
        nv.set_real_color_field(bindings::RawColor3B{255, 255, 255});
        nv.set_displayed_color_field(bindings::RawColor3B{255, 255, 255});
        nv.set_position_3d_or_field(bindings::RawVec3{px, py, pz});
    }
};

struct SyntheticLogicNoteBuf {
    alignas(16) std::array<uint8_t, 0x180> bytes{};
    void* ptr() noexcept { return bytes.data(); }
};

struct SyntheticColorStateBuf {
    alignas(16) std::array<uint8_t, 0x80> bytes{};
    void* ptr() noexcept { return bytes.data(); }
};

void identity_mat16(float m[16]) noexcept {
    std::memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

} // namespace

// -----------------------------------------------------------------------------
// P2-3a: Unity <-> Cocos coordinate, Z-X-Y quaternion, 16:9<->4:3 perspective & HSV alignment
// -----------------------------------------------------------------------------
void test_p2_unity_cocos_camera_and_notegroup_math() {
    using namespace ark_scenecontrol_ext;

    // 1. ArcCreate aspect adjustment: 16:9 -> 0.0, 4:3 -> 1.0, 21:9 -> clamped 0.0, 1:1 -> clamped 1.0
    ARK_CHECK(near_f(ace_aspect_adjustment(16.0f / 9.0f), 0.0f));
    ARK_CHECK(near_f(ace_aspect_adjustment(4.0f / 3.0f), 1.0f));
    ARK_CHECK(near_f(ace_aspect_adjustment(21.0f / 9.0f), 0.0f));
    ARK_CHECK(near_f(ace_aspect_adjustment(1.0f), 1.0f));

    // Verify 16:9 reset geometry matches ArcCreate CameraService (0,9,9), pitch=26.565, fov=50
    const auto g169 = compute_ace_reset_geometry(16.0f / 9.0f);
    ARK_CHECK(near_f(g169.reset_z, 9.0f));
    ARK_CHECK(near_f(g169.reset_pitch_deg, 26.565f));
    ARK_CHECK(near_f(g169.reset_fov_deg, 50.0f));
    // atan2(14.5, 29.0) = atan(0.5) = 26.565051177 deg -> level_correction ~ 0
    ARK_CHECK(std::fabs(g169.level_correction_deg) < 1e-3f);

    // Verify 4:3 tablet reset geometry: z=8, pitch=27.378, fov=65
    const auto g43 = compute_ace_reset_geometry(4.0f / 3.0f);
    ARK_CHECK(near_f(g43.reset_z, 8.0f));
    ARK_CHECK(near_f(g43.reset_pitch_deg, 27.378f));
    ARK_CHECK(near_f(g43.reset_fov_deg, 65.0f));
    const float expected_lc43 = 27.378f - static_cast<float>(std::atan2(14.5, 28.0) * (180.0 / 3.14159265358979323846));
    ARK_CHECK(near_f(g43.level_correction_deg, expected_lc43, 1e-3f));

    // 2. Unity Z-X-Y Euler -> Quaternion -> Cocos reflection check
    // At rest pose on 16:9: pitch=26.565, yaw=180, roll=0 in Unity -> looking down along Cocos -Z:
    // Native camera looks along -Z pitched down by -26.565 deg around +X -> qx = -sin(26.565/2), qw = cos(26.565/2)
    ScCameraAdapter cam;
    cam.configure_aspect(16.0f / 9.0f);
    CameraMotionSample rest_motion{};
    ExternalCameraInputs rest_ext{};
    ArkCameraPose rest_pose{};
    ARK_CHECK(cam.compose_pose(rest_motion, rest_ext, /*discontinuity=*/true, rest_pose));
    ARK_CHECK(near_f(rest_pose.pos_x, 0.0f));
    ARK_CHECK(near_f(rest_pose.pos_y, 900.0f));
    ARK_CHECK(near_f(rest_pose.pos_z, 900.0f));
    ARK_CHECK(near_f(rest_pose.fov_deg, 50.0f));
    ARK_CHECK(near_f(rest_pose.far_plane, 1000000.0f));
    const double half_pitch = (26.565 * 0.5) * (3.14159265358979323846 / 180.0);
    ARK_CHECK(near_f(rest_pose.quat_x, static_cast<float>(-std::sin(half_pitch)), 1e-3f));
    ARK_CHECK(near_f(rest_pose.quat_y, 0.0f, 1e-3f));
    ARK_CHECK(near_f(rest_pose.quat_z, 0.0f, 1e-3f));
    ARK_CHECK(near_f(rest_pose.quat_w, static_cast<float>(std::cos(half_pitch)), 1e-3f));

    // Check unit length and non-negative w normalization under arbitrary combined 3D rotations
    CameraMotionSample rot_motion{};
    rot_motion.move[0] = 120.0f;
    rot_motion.move[1] = -40.0f;
    rot_motion.move[2] = 50.0f;
    rot_motion.rotation[0] = 15.0f;
    rot_motion.rotation[1] = -25.0f;
    rot_motion.rotation[2] = 35.0f;
    ExternalCameraInputs rot_ext{};
    rot_ext.position[0] = 1.5f;   // Unity +1.5m -> Cocos -150
    rot_ext.position[1] = 2.0f;   // Unity +2.0m -> Cocos +200
    rot_ext.position[2] = -0.5f;  // Unity -0.5m -> Cocos -50
    rot_ext.rotation[0] = 10.0f;
    rot_ext.rotation[1] = 20.0f;
    rot_ext.rotation[2] = -30.0f;
    rot_ext.fov_offset_deg = 12.5f;
    ArkCameraPose rot_pose{};
    ARK_CHECK(cam.compose_pose(rot_motion, rot_ext, /*discontinuity=*/false, rot_pose));
    ARK_CHECK(near_f(rot_pose.pos_x, 120.0f - 150.0f));
    ARK_CHECK(near_f(rot_pose.pos_y, 900.0f - 40.0f + 200.0f));
    ARK_CHECK(near_f(rot_pose.pos_z, 900.0f + 50.0f - 50.0f));
    ARK_CHECK(near_f(rot_pose.fov_deg, 62.5f));
    const float qlen = std::sqrt(rot_pose.quat_x * rot_pose.quat_x + rot_pose.quat_y * rot_pose.quat_y +
                                 rot_pose.quat_z * rot_pose.quat_z + rot_pose.quat_w * rot_pose.quat_w);
    ARK_CHECK(near_f(qlen, 1.0f, 1e-5f));
    ARK_CHECK(rot_pose.quat_w >= 0.0f);

    // 3. Perspective matrix matches Cocos2d-x Mat4::createPerspective exact OpenGL column-major values
    bindings::RawMat4 proj{};
    runtime::GameplayVisualsService::compute_perspective_mat4(50.0f, 16.0f / 9.0f, 10.0f, 1000000.0f, proj);
    const float f = 1.0f / std::tan(25.0f * (3.14159265358979323846f / 180.0f));
    ARK_CHECK(near_f(proj.values[0], f / (16.0f / 9.0f)));
    ARK_CHECK(near_f(proj.values[5], f));
    ARK_CHECK(near_f(proj.values[10], -(1000010.0f / 999990.0f)));
    ARK_CHECK(near_f(proj.values[11], -1.0f));
    ARK_CHECK(near_f(proj.values[14], -(2.0f * 1000000.0f * 10.0f / 999990.0f)));
    ARK_CHECK(near_f(proj.values[15], 0.0f));

    // 4. NoteGroup Unity TRS -> Cocos 4x4 matrix (X reflection & x100 translation scaling)
    float mat[16]{};
    ARK_CHECK(build_cocos_notegroup_matrix(2.0, 3.0, -4.0, 0.0, 0.0, 90.0, 2.0, 3.0, 1.0, nullptr, mat));
    ARK_CHECK(near_f(mat[12], -200.0f));
    ARK_CHECK(near_f(mat[13],  300.0f));
    ARK_CHECK(near_f(mat[14], -400.0f));
    ARK_CHECK(near_f(mat[15],    1.0f));
    // Under Sx * Rz(90) * Sx, column 0 maps (1,0,0) -> (0,-1,0) scaled by sx=2 => (0,-2,0)
    ARK_CHECK(near_f(mat[0], 0.0f, 1e-4f));
    ARK_CHECK(near_f(mat[1], -2.0f, 1e-4f));
    // Column 1 maps (0,1,0) -> (1,0,0) scaled by sy=3 => (3,0,0)
    ARK_CHECK(near_f(mat[4], 3.0f, 1e-4f));
    ARK_CHECK(near_f(mat[5], 0.0f, 1e-4f));

    // Individual transform strictly preserves zero translation
    float ind[16]{};
    ARK_CHECK(build_cocos_individual_matrix(0.0, 90.0, 0.0, 1.5, 1.0, 1.0, ind));
    ARK_CHECK(near_f(ind[12], 0.0f));
    ARK_CHECK(near_f(ind[13], 0.0f));
    ARK_CHECK(near_f(ind[14], 0.0f));
    ARK_CHECK(near_f(ind[15], 1.0f));

    // 5. RGBA + HSV synthesis (including pure RGB fast path, +120 deg hue rotation, and overdrive arc_gain)
    float rgba[4]{};
    float gain = 0.0f;
    synthesize_arccreate_rgba_hsv(255.0f, 0.0f, 0.0f, 510.0f, 120.0f, 0.0f, 0.0f, rgba, &gain);
    ARK_CHECK(near_f(rgba[0], 0.0f, 1e-3f));
    ARK_CHECK(near_f(rgba[1], 1.0f, 1e-3f));
    ARK_CHECK(near_f(rgba[2], 0.0f, 1e-3f));
    ARK_CHECK(near_f(rgba[3], 1.0f, 1e-3f));
    ARK_CHECK(near_f(gain, 2.0f, 1e-3f)); // Overdrive A=510 -> arc_gain=2.0
}

// -----------------------------------------------------------------------------
// P2-3b: CameraMotionCursor edge cases (Her.Goodbye negative time, ERROR: NULL
// overlapping transitions & reset-with-offset, same-time duration sort, mirror, seek)
// -----------------------------------------------------------------------------
void test_p2_camera_motion_cursor_edge_cases() {
    using namespace ark_scenecontrol_ext;

    // Compile AFF containing:
    //  - Negative-time opening camera (Her.Goodbye pattern: t=-1000..0)
    //  - Overlapping camera transitions (t=500..1500 and t=1000..2000)
    //  - Same-timestamp 0ms reset + longer motion (shorter duration MUST sort first)
    //  - Reset with non-zero offset (ERROR: NULL pattern: reset clears prior sum, keeps own offset)
    //  - Group with ignoremirror attribute
    const std::string aff =
        "AudioOffset:0\n"
        "-\n"
        "timing(0,120.00,4.00);\n"
        "camera(-1000,100.00,50.00,-200.00,10.00,20.00,30.00,l,1000);\n"
        "camera(500,200.00,0.00,0.00,0.00,40.00,0.00,l,1000);\n"
        "camera(1000,0.00,100.00,0.00,20.00,0.00,-10.00,qi,1000);\n"
        "camera(2500,300.00,0.00,0.00,0.00,0.00,0.00,l,500);\n"
        "camera(2500,40.00,-20.00,10.00,5.00,15.00,-5.00,reset,0);\n"
        "timinggroup(ignoremirror){\n"
        "  timing(0,120.00,4.00);\n"
        "  camera(3200,80.00,0.00,0.00,0.00,12.00,6.00,l,400);\n"
        "};\n";

    const auto compiled = ArcCreateAffCompiler::compile(aff);
    ARK_CHECK(compiled.ok);
    ARK_CHECK(compiled.camera_events.size() == 6u);

    CameraMotionCursor cursor;
    cursor.bind(compiled.camera_events);
    ARK_CHECK(cursor.event_count() == 6u);

    // Verify same-timestamp ordering: at t=2500, 0ms reset MUST precede 500ms linear move!
    const auto& ord = cursor.ordered_events();
    ARK_CHECK(ord[3].time_ms == 2500 && ord[3].duration_ms == 0 && ord[3].ease == 3);
    ARK_CHECK(ord[4].time_ms == 2500 && ord[4].duration_ms == 500 && ord[4].ease == 0);
    ARK_CHECK(ord[5].time_ms == 3200 && ord[5].ignore_mirror);

    // 1. Negative-time opening sample at t=-500 (50% progress of [-1000..0])
    //    Per ArcCreate CameraService.cs:200, AFF camera(t,tx,ty,tz,rx,ry,rz):
    //    rotation[0] = pitch (AFF ry), rotation[1] = yaw (AFF rx, mirrored), rotation[2] = roll (AFF rz, mirrored)
    CameraMotionSample s{};
    cursor.sample(-500, /*mirror=*/false, s);
    ARK_CHECK(near_f(s.move[0], 50.0f));
    ARK_CHECK(near_f(s.move[1], 25.0f));
    ARK_CHECK(near_f(s.move[2], -100.0f));
    ARK_CHECK(near_f(s.rotation[0], 10.0f));
    ARK_CHECK(near_f(s.rotation[1], 5.0f));
    ARK_CHECK(near_f(s.rotation[2], 15.0f));
    ARK_CHECK(s.manual);

    // 2. Overlapping transitions at t=1250:
    //    ev0 (-1000..0): completed (100, 50, -200, AFF rx=10, ry=20, rz=30 -> pitch=20, yaw=10, roll=30)
    //    ev1 (500..1500, l): p=0.75 -> (+150, 0, 0, AFF ry=40 -> pitch +30)
    //    ev2 (1000..2000, qi): p=(0.25)^3=0.015625 -> (0, +1.5625, 0, AFF rx=20 -> yaw +0.3125, rz=-10 -> roll -0.15625)
    cursor.sample(1250, /*mirror=*/false, s);
    ARK_CHECK(near_f(s.move[0], 250.0f));
    ARK_CHECK(near_f(s.move[1], 51.5625f));
    ARK_CHECK(near_f(s.move[2], -200.0f));
    ARK_CHECK(near_f(s.rotation[0], 50.0f));
    ARK_CHECK(near_f(s.rotation[1], 10.3125f));
    ARK_CHECK(near_f(s.rotation[2], 29.84375f));

    // 3. At t=2750: 0ms reset cleared ev0..ev2, kept own offset (40,-20,10, AFF rx=5,ry=15,rz=-5 -> pitch=15,yaw=5,roll=-5),
    //    AND 500ms linear move at t=2500..3000 is at 50% (+150, 0, 0) -> total move.x = 190!
    cursor.sample(2750, /*mirror=*/false, s);
    ARK_CHECK(near_f(s.move[0], 190.0f));
    ARK_CHECK(near_f(s.move[1], -20.0f));
    ARK_CHECK(near_f(s.move[2], 10.0f));
    ARK_CHECK(near_f(s.rotation[0], 15.0f));
    ARK_CHECK(near_f(s.rotation[1], 5.0f));
    ARK_CHECK(near_f(s.rotation[2], -5.0f));

    // 4. Mirror + ignoremirror at t=3600 (after ev5 in ignoremirror group completes):
    //    Normal events at 2500 mirrored: move.x = -(40+300) = -340, pitch = 15 (unmirrored!), yaw = -5 (mirrored!), roll = +5 (mirrored!)
    //    ev5 (ignoremirror): move.x += +80 (NOT negated!), pitch += +12, yaw += 0, roll += +6
    cursor.sample(3600, /*mirror=*/true, s);
    ARK_CHECK(near_f(s.move[0], -340.0f + 80.0f));
    ARK_CHECK(near_f(s.move[1], -20.0f));
    ARK_CHECK(near_f(s.move[2], 10.0f));
    ARK_CHECK(near_f(s.rotation[0], 15.0f + 12.0f));
    ARK_CHECK(near_f(s.rotation[1], -5.0f));
    ARK_CHECK(near_f(s.rotation[2], 5.0f + 6.0f));

    // 5. Arbitrary rewind & forward seek bit-for-bit parity against fresh cursor
    const int32_t probe_times[] = {3600, -500, 2750, 1250, -1500, 3400, 2500, 0};
    for (int32_t t : probe_times) {
        for (bool mir : {false, true}) {
            CameraMotionSample seek_sample{};
            cursor.sample(t, mir, seek_sample);

            CameraMotionCursor fresh;
            fresh.bind(compiled.camera_events);
            CameraMotionSample fresh_sample{};
            fresh.sample(t, mir, fresh_sample);

            ARK_CHECK(near_f(seek_sample.move[0], fresh_sample.move[0], 1e-5f));
            ARK_CHECK(near_f(seek_sample.move[1], fresh_sample.move[1], 1e-5f));
            ARK_CHECK(near_f(seek_sample.move[2], fresh_sample.move[2], 1e-5f));
            ARK_CHECK(near_f(seek_sample.rotation[0], fresh_sample.rotation[0], 1e-5f));
            ARK_CHECK(near_f(seek_sample.rotation[1], fresh_sample.rotation[1], 1e-5f));
            ARK_CHECK(near_f(seek_sample.rotation[2], fresh_sample.rotation[2], 1e-5f));
            ARK_CHECK(seek_sample.manual == fresh_sample.manual);
        }
    }
}

// -----------------------------------------------------------------------------
// P2-2a: OnlineSyncIsolator mandatory write gating on ArkGameplayVisualsAPI & ArkNoteGroupRenderAPI
// -----------------------------------------------------------------------------
void test_p2_online_sync_isolator_write_gates() {
    using namespace ark::runtime;

    const auto bindings_ptr = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    const auto& b = *bindings_ptr;

    TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_STANDARD); // NOT offline!
    isolator.hooks_ready = true;
    int fake_scene = 1;
    isolator.begin_gameplay_session("test_p2_iso", &fake_scene);
    isolator.bind_result_run(&fake_scene, 42u, 1u, 2, 1u);

    SyntheticCameraBuf ground_cam, sky_cam;
    ground_cam.init_default(b, 50.0f, 16.0f / 9.0f, 10.0f, 10000.0f, 0.0f, 900.0f, 900.0f);
    sky_cam.init_default(b, 50.0f, 16.0f / 9.0f, 10.0f, 10000.0f, 0.0f, 900.0f, 900.0f);
    SyntheticCameraControllerBuf cam_ctrl;
    cam_ctrl.init(b, ground_cam.ptr(), sky_cam.ptr(), 1u);

    GameplayVisualsServiceConfig vcfg{};
    vcfg.isolator = &isolator;
    GameplayVisualsService visuals(vcfg);
    visuals.set_bindings(bindings_ptr);
    GameplayVisualsService::MockCameraBinding mock{};
    mock.camera_controller = cam_ctrl.ptr();
    mock.ground_camera = ground_cam.ptr();
    mock.sky_camera = sky_cam.ptr();
    mock.scene = &fake_scene;
    mock.run_id = 42u;
    visuals.set_mock_camera_binding_for_test(mock);

    NoteGroupRenderServiceConfig ncfg{};
    ncfg.isolator = &isolator;
    NoteGroupRenderService ngr(ncfg);
    ngr.set_bindings(bindings_ptr);
    ngr.set_active_run_context(&fake_scene, 42u);
    int fake_depth_prog = 99;
    NoteDepthClipBackend mock_clip_backend{};
    mock_clip_backend.ensure_program_state = [&](uint32_t, const float[4]) -> void* {
        return &fake_depth_prog;
    };
    mock_clip_backend.is_ready = []() { return true; };
    ngr.bind_depth_clip_backend(std::move(mock_clip_backend));

    DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);
    const auto& vapi = visuals.api_table();
    const auto& napi = ngr.api_table();

    // 1. In ARK_SANDBOX_STANDARD, EVERY write API MUST return OFFLINE_REQUIRED
    uint64_t lease = 0;
    ARK_CHECK(vapi.set_chart_end_time_ms(ctx, 180000.0) == ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED);
    ARK_CHECK(vapi.acquire_camera_control(ctx, &lease) == ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED);
    ARK_CHECK(lease == 0);

    ArkCameraPose pose{};
    pose.struct_size = sizeof(pose);
    pose.flags = ARK_CAMERA_POSE_FLAG_POSITION;
    ARK_CHECK(vapi.set_camera_pose(ctx, 1u, &pose) == ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED);

    uint64_t sess = 0;
    ARK_CHECK(napi.begin_group_session(ctx, 4u, &sess) == ARK_NOTE_GROUP_OFFLINE_REQUIRED);
    ARK_CHECK(sess == 0);
    ArkNoteGroupRenderState st{};
    st.struct_size = sizeof(st);
    st.flags = ARK_NOTE_GROUP_STATE_VISIBILITY;
    st.visible = 0;
    ARK_CHECK(napi.set_group_render_state(ctx, 1u, 0u, &st) == ARK_NOTE_GROUP_OFFLINE_REQUIRED);
    ArkArcColorEntry pal{2, 0xFF00AAFFu, 0xAA00FFFFu, ARK_ARC_COLOR_FLAG_HAS_HIGH};
    ARK_CHECK(napi.set_arc_palette(ctx, 1u, &pal, 1u) == ARK_NOTE_GROUP_OFFLINE_REQUIRED);
    ArkChartBuildPaletteDesc pdesc{};
    pdesc.struct_size = static_cast<uint32_t>(sizeof(pdesc));
    pdesc.difficulty = 2;
    pdesc.song_id = "test_p2_iso";
    ARK_CHECK(napi.stage_chart_build_palette(ctx, &pdesc, &pal, 1u) == ARK_NOTE_GROUP_OFFLINE_REQUIRED);
    const float plane[4] = {0.0f, 0.0f, 1.0f, 0.0f};
    ARK_CHECK(napi.set_note_depth_clip(ctx, 1u, ARK_NOTE_DEPTH_CLIP_ARC, plane) == ARK_NOTE_GROUP_OFFLINE_REQUIRED);
    ARK_CHECK(napi.reproject_groups(ctx, 1u) == ARK_NOTE_GROUP_OFFLINE_REQUIRED);
    ARK_CHECK(!isolator.is_session_modified());

    // 2. Even in ARK_SANDBOX_OFFLINE, if isolation hooks are NOT ready, protect_write rejects!
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    isolator.hooks_ready = false;
    ARK_CHECK(vapi.acquire_camera_control(ctx, &lease) == ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED);
    ARK_CHECK(napi.begin_group_session(ctx, 4u, &sess) == ARK_NOTE_GROUP_OFFLINE_REQUIRED);
    ARK_CHECK(napi.stage_chart_build_palette(ctx, &pdesc, &pal, 1u) == ARK_NOTE_GROUP_OFFLINE_REQUIRED);

    // 3. When ARK_SANDBOX_OFFLINE + hooks ready, writes succeed and latch NOT SAVED!
    isolator.hooks_ready = true;
    ARK_CHECK(vapi.set_chart_end_time_ms(ctx, 180000.0) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(vapi.acquire_camera_control(ctx, &lease) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(lease != 0);
    ARK_CHECK(vapi.set_camera_pose(ctx, lease, &pose) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(napi.begin_group_session(ctx, 4u, &sess) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(sess != 0);
    ARK_CHECK(napi.set_group_render_state(ctx, sess, 0u, &st) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(napi.set_arc_palette(ctx, sess, &pal, 1u) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(napi.set_note_depth_clip(ctx, sess, ARK_NOTE_DEPTH_CLIP_ARC, plane) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(napi.reproject_groups(ctx, sess) == ARK_NOTE_GROUP_OK);

    ARK_CHECK(isolator.is_session_modified());
    ARK_CHECK(isolator.should_force_result_not_saved("test_p2_iso", &fake_scene));

    // 4. Null ctx must be rejected
    ARK_CHECK(vapi.set_camera_pose(nullptr, lease, &pose) == ARK_GAMEPLAY_VISUALS_INVALID_ARG);
    ARK_CHECK(napi.set_group_render_state(nullptr, sess, 0u, &st) == ARK_NOTE_GROUP_INVALID_ARG);

    ARK_CHECK(vapi.release_camera_control(ctx, lease) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(napi.end_group_session(ctx, sess) == ARK_NOTE_GROUP_OK);
}

// -----------------------------------------------------------------------------
// P2-2b: Dual-camera baseline capture, native-clobber reassertion, camera plane & 100% exit restore
// -----------------------------------------------------------------------------
void test_p2_dual_camera_reassert_and_baseline_restore() {
    using namespace ark::runtime;

    const auto bindings_ptr = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    const auto& b = *bindings_ptr;

    TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 2;
    isolator.begin_gameplay_session("test_p2_cam", &fake_scene);
    isolator.bind_result_run(&fake_scene, 77u, 2u, 2, 1u);

    SyntheticCameraBuf ground_cam, sky_cam;
    ground_cam.init_default(b, 50.0f, 16.0f / 9.0f, 10.0f, 10000.0f, 0.0f, 900.0f, 900.0f);
    sky_cam.init_default(b, 52.0f, 16.0f / 9.0f, 10.0f, 10000.0f, 5.0f, 905.0f, 910.0f);
    SyntheticCameraControllerBuf cam_ctrl;
    cam_ctrl.init(b, ground_cam.ptr(), sky_cam.ptr(), 1u);

    // A real Cocos node has a vtable. The native getter uses an indirect
    // return, so even a populated slot must not be called as a RawQuat getter.
    std::array<void*, 128> slots{};
    ARK_CHECK(b.cocos_node.get_rotation_quat_slot < slots.size());
    slots[b.cocos_node.get_rotation_quat_slot] = reinterpret_cast<void*>(
        +[](void*) -> bindings::RawQuat { return {}; });
    bindings::CocosCameraView(ground_cam.ptr(), b).set_vtable_ptr(reinterpret_cast<uintptr_t>(slots.data()));

    // Record exact pristine camera projections before control
    const auto orig_ground_proj = bindings::CocosCameraView(ground_cam.ptr(), b).projection_mat4();
    const auto orig_sky_proj = bindings::CocosCameraView(sky_cam.ptr(), b).projection_mat4();
    const auto orig_ground_quat = bindings::CocosCameraView(ground_cam.ptr(), b).get_rotation_quat();
    const auto orig_sky_quat = bindings::CocosCameraView(sky_cam.ptr(), b).get_rotation_quat();
    ARK_CHECK(near_f(orig_ground_quat.x, 0.22975f) && near_f(orig_ground_quat.w, 0.97325f));

    GameplayVisualsServiceConfig vcfg{};
    vcfg.isolator = &isolator;
    GameplayVisualsService visuals(vcfg);
    visuals.set_bindings(bindings_ptr);
    GameplayVisualsService::MockCameraBinding mock{};
    mock.camera_controller = cam_ctrl.ptr();
    mock.ground_camera = ground_cam.ptr();
    mock.sky_camera = sky_cam.ptr();
    mock.scene = &fake_scene;
    mock.run_id = 77u;
    mock.source_ms = 1234.0;
    mock.score = 9800000;
    mock.combo = 420;
    mock.mirrored = true;
    visuals.set_mock_camera_binding_for_test(mock);
    visuals.set_mock_timing_groups_for_test({
        {
            GameplayVisualsService::MockTimingPoint{0, 1000, 120.0f, 4.0f},
            GameplayVisualsService::MockTimingPoint{1000, 5000, 240.0f, 3.0f},
        }
    });

    DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);
    const auto& vapi = visuals.api_table();

    // Source time snapshot & timing query check
    ArkSourceTimeSnapshot snap{};
    snap.struct_size = sizeof(snap);
    ARK_CHECK(vapi.get_source_time_snapshot(ctx, &snap) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(near_d(snap.source_ms, 1234.0));
    ARK_CHECK((snap.flags & ARK_SOURCE_TIME_FLAG_ACTIVE) != 0);
    ARK_CHECK((snap.flags & ARK_SOURCE_TIME_FLAG_MIRROR) != 0);
    ARK_CHECK((snap.flags & ARK_SOURCE_TIME_FLAG_DISCONTINUITY) != 0); // first frame
    ARK_CHECK(near_f(snap.current_bpm, 240.0f));
    ARK_CHECK(near_f(snap.current_divisor, 3.0f));

    ArkTimingQueryResult tq{};
    tq.struct_size = sizeof(tq);
    ARK_CHECK(vapi.query_timing(ctx, 0u, 1500.0, &tq) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(near_d(tq.floor_position, 1000.0 * 120.0 + 500.0 * 240.0));
    ARK_CHECK(near_f(tq.bpm, 240.0f));
    ARK_CHECK(near_f(tq.divisor, 3.0f));

    // Acquire dual-camera lease and apply custom pose
    uint64_t lease = 0;
    ARK_CHECK(vapi.acquire_camera_control(ctx, &lease) == ARK_GAMEPLAY_VISUALS_OK);
    uint64_t conflict_lease = 0;
    ARK_CHECK(vapi.acquire_camera_control(ctx, &conflict_lease) == ARK_GAMEPLAY_VISUALS_LEASE_CONFLICT);

    ArkCameraPose pose{};
    pose.struct_size = sizeof(pose);
    pose.flags = ARK_CAMERA_POSE_FLAG_POSITION |
                 ARK_CAMERA_POSE_FLAG_QUATERNION |
                 ARK_CAMERA_POSE_FLAG_FOV |
                 ARK_CAMERA_POSE_FLAG_ABSOLUTE_FOV |
                 ARK_CAMERA_POSE_FLAG_FAR_PLANE |
                 ARK_CAMERA_POSE_FLAG_DISABLE_AUTO_AIM;
    pose.pos_x = -125.0f;
    pose.pos_y = 1050.0f;
    pose.pos_z = 820.0f;
    pose.quat_x = 0.0f;
    pose.quat_y = 0.258819f;
    pose.quat_z = 0.0f;
    pose.quat_w = 0.965926f;
    pose.fov_deg = 72.0f;
    pose.far_plane = 1000000.0f;
    ARK_CHECK(vapi.set_camera_pose(ctx, lease, &pose) == ARK_GAMEPLAY_VISUALS_OK);

    const bindings::CocosCameraView gv(ground_cam.ptr(), b);
    const bindings::CocosCameraView sv(sky_cam.ptr(), b);
    const bindings::CameraControllerView cv(cam_ctrl.ptr(), b);
    ARK_CHECK(cv.automatic_aim() == 0);
    ARK_CHECK(near_f(gv.position_field().x, -125.0f));
    ARK_CHECK(near_f(sv.position_field().x, -125.0f));
    ARK_CHECK(near_f(gv.field_of_view(), 72.0f));
    ARK_CHECK(near_f(sv.field_of_view(), 72.0f));
    ARK_CHECK(near_f(gv.far_plane(), 1000000.0f));
    ARK_CHECK(near_f(sv.far_plane(), 1000000.0f));
    ARK_CHECK(gv.view_projection_dirty() == 1);
    ARK_CHECK(gv.frustum_dirty() == 1);

    // Simulate native CameraController::update clobbering camera state -> hook MUST reassert!
    auto fake_native_cam_update = +[](void* ctrl_ptr, float) {
        const auto& base_b = bindings::ResolvedBindings::baseline();
        const bindings::CameraControllerView ccv(ctrl_ptr, base_b);
        ccv.set_automatic_aim(1);
        ccv.ground_camera().set_position_3d_or_field(bindings::RawVec3{999.0f, 999.0f, 999.0f});
        ccv.sky_camera().set_field_of_view(50.0f);
    };
    visuals.on_camera_controller_update(cam_ctrl.ptr(), 0.2f, fake_native_cam_update);
    ARK_CHECK(cv.automatic_aim() == 0);
    ARK_CHECK(near_f(gv.position_field().x, -125.0f));
    ARK_CHECK(near_f(sv.field_of_view(), 72.0f));

    // Verify get_camera_plane returns finite world matrix + depth matching tan(fov/2)
    ArkCameraPlane plane{};
    plane.struct_size = sizeof(plane);
    ARK_CHECK(vapi.get_camera_plane(ctx, 640.0f, 360.0f, &plane) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(plane.flags == 1u);
    const float expected_depth = 360.0f / std::tan(36.0f * (3.14159265358979323846f / 180.0f));
    ARK_CHECK(near_f(plane.depth, expected_depth, 1e-2f));
    ARK_CHECK(near_f(plane.world_matrix[15], 1.0f));

    // Scene exit MUST restore 100% exact baseline on BOTH cameras & automatic_aim!
    visuals.on_scene_exit(&fake_scene);
    ARK_CHECK(!visuals.has_active_camera_lease());
    ARK_CHECK(cv.automatic_aim() == 1);
    ARK_CHECK(near_f(gv.position_field().x, 0.0f));
    ARK_CHECK(near_f(gv.position_field().y, 900.0f));
    ARK_CHECK(near_f(gv.position_z_field(), 900.0f));
    ARK_CHECK(near_f(gv.field_of_view(), 50.0f));
    ARK_CHECK(near_f(gv.far_plane(), 10000.0f));
    ARK_CHECK(near_f(gv.get_rotation_quat().x, orig_ground_quat.x));
    ARK_CHECK(near_f(gv.get_rotation_quat().w, orig_ground_quat.w));
    ARK_CHECK(std::memcmp(gv.projection_mat4().values.data(), orig_ground_proj.values.data(), 64) == 0);

    ARK_CHECK(near_f(sv.position_field().x, 5.0f));
    ARK_CHECK(near_f(sv.position_field().y, 905.0f));
    ARK_CHECK(near_f(sv.position_z_field(), 910.0f));
    ARK_CHECK(near_f(sv.field_of_view(), 52.0f));
    ARK_CHECK(near_f(sv.far_plane(), 10000.0f));
    ARK_CHECK(near_f(sv.get_rotation_quat().x, orig_sky_quat.x));
    ARK_CHECK(std::memcmp(sv.projection_mat4().values.data(), orig_sky_proj.values.data(), 64) == 0);

    // Retry / mod-unload / sandbox-drop cycles MUST also restore 100% baseline every time
    for (int cycle = 0; cycle < 2; ++cycle) {
        uint64_t retry_lease = 0;
        ARK_CHECK(vapi.acquire_camera_control(ctx, &retry_lease) == ARK_GAMEPLAY_VISUALS_OK);
        ARK_CHECK(vapi.set_camera_pose(ctx, retry_lease, &pose) == ARK_GAMEPLAY_VISUALS_OK);
        ARK_CHECK(near_f(gv.field_of_view(), 72.0f));
        if (cycle == 0) {
            vapi.unregister_mod("test.caller");
        } else {
            visuals.on_sandbox_mode_changed(ARK_SANDBOX_STANDARD);
            isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        }
        ARK_CHECK(!visuals.has_active_camera_lease());
        ARK_CHECK(cv.automatic_aim() == 1);
        ARK_CHECK(near_f(gv.field_of_view(), 50.0f));
        ARK_CHECK(near_f(sv.field_of_view(), 52.0f));
        ARK_CHECK(std::memcmp(gv.projection_mat4().values.data(), orig_ground_proj.values.data(), 64) == 0);
        ARK_CHECK(std::memcmp(sv.projection_mat4().values.data(), orig_sky_proj.values.data(), 64) == 0);
    }
}

// -----------------------------------------------------------------------------
// P2-2c & P2-3c: NoteGroup 120Hz render pipeline, static AFF flags (without .sc.json),
// forced-theme priority, ArcPalette remap/RGB, depth clip, and visit post-restoration
// -----------------------------------------------------------------------------
void test_p2_notegroup_pipeline_static_flags_palette_and_depth_clip() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol_ext;

    const auto bindings_ptr = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    const auto& b = *bindings_ptr;

    TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 3;
    isolator.begin_gameplay_session("test_p2_ng", &fake_scene);
    isolator.bind_result_run(&fake_scene, 99u, 3u, 2, 1u);

    NoteGroupRenderServiceConfig ncfg{};
    ncfg.isolator = &isolator;
    NoteGroupRenderService ngr(ncfg);
    ngr.set_bindings(bindings_ptr);
    ngr.set_active_run_context(&fake_scene, 99u);

    DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    // 1. Static AFF timing groups WITHOUT any .sc.json or Lua scenecontrol!
    const std::string static_aff =
        "AudioOffset:0\n"
        "-\n"
        "timing(0,150.00,4.00);\n"
        "timinggroup(noarccap,noheightindicator,nohead,noshadow,noconnection,conflict,anglex450,angley-300){\n"
        "  timing(0,150.00,4.00);\n"
        "  (1000,1);\n"
        "};\n"
        "timinggroup(light,noinput){\n"
        "  timing(0,150.00,4.00);\n"
        "  (2000,2);\n"
        "};\n";
    const auto compiled_aff = ArcCreateAffCompiler::compile(static_aff);
    ARK_CHECK(compiled_aff.ok);

    // Verify player_forced_theme == false keeps light/conflict, while true suppresses them
    ScNoteGroupAdapter adapter;
    adapter.bind_host_api(ctx, &ngr.api_table());
    adapter.prepare(&compiled_aff, /*graph=*/nullptr, 3u, /*player_forced_theme=*/false);
    ARK_CHECK(adapter.has_work());
    ARK_CHECK(adapter.sample_and_push(/*graph=*/nullptr, /*discontinuity=*/true) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(adapter.last_pushed_count() == 2u);

    const auto* g1 = ngr.inspect_group_state(1);
    const auto* g2 = ngr.inspect_group_state(2);
    ARK_CHECK(g1 != nullptr && g2 != nullptr);
    ARK_CHECK((g1->static_flags & ARK_NOTE_GROUP_STATIC_NO_ARC_CAP) != 0);
    ARK_CHECK((g1->static_flags & ARK_NOTE_GROUP_STATIC_NO_HEIGHT_INDICATOR) != 0);
    ARK_CHECK((g1->static_flags & ARK_NOTE_GROUP_STATIC_NO_HEAD) != 0);
    ARK_CHECK((g1->static_flags & ARK_NOTE_GROUP_STATIC_NO_SHADOW) != 0);
    ARK_CHECK((g1->static_flags & ARK_NOTE_GROUP_STATIC_NO_CONNECTION) != 0);
    ARK_CHECK((g1->static_flags & ARK_NOTE_GROUP_STATIC_CONFLICT) != 0);
    ARK_CHECK(near_f(g1->angle_x, 45.0f));
    ARK_CHECK(near_f(g1->angle_y, -30.0f));
    ARK_CHECK((g2->static_flags & ARK_NOTE_GROUP_STATIC_LIGHT) != 0);
    ARK_CHECK((g2->static_flags & ARK_NOTE_GROUP_STATIC_NO_INPUT) != 0);

    // Approaching noinput Tap and ArcTap notes are visible at negative Z.
    {
        SyntheticLogicNoteBuf note;
        bindings::LogicNoteView nv(note.ptr(), b);
        nv.set_timing_group_idx(2);
        nv.set_progress_z(-2450);
        SyntheticNodeBuf render;
        render.init_default(b);
        void* ptr = note.ptr();
        std::memcpy(render.bytes.data() + b.gameplay.render_note_logic_note_offset, &ptr, sizeof(ptr));
        float parent[16];
        identity_mat16(parent);
        int visits = 0;
        auto visit = +[](void*, void* user, const float*, uint32_t, uint16_t mask) {
            ARK_CHECK(mask == 0x10u);
            ++*static_cast<int*>(user);
        };
        ngr.on_track_layer_visit_begin(&fake_scene, 0x10u);
        for (auto kind : {StockNoteKind::Tap, StockNoteKind::ArcTap}) {
            ngr.handle_render_note_visit(kind, render.ptr(), &visits, parent, 0u, 0x10u, visit);
        }
        ngr.on_track_layer_visit_end(&fake_scene);
        ARK_CHECK(visits == 2);
    }

    // Second frame without discontinuity skips static groups (0 redundant pushes!)
    ARK_CHECK(adapter.sample_and_push(/*graph=*/nullptr, /*discontinuity=*/false) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(adapter.last_pushed_count() == 0u);

    // Re-prepare with player_forced_theme == true -> light/conflict MUST be suppressed!
    adapter.prepare(&compiled_aff, /*graph=*/nullptr, 3u, /*player_forced_theme=*/true);
    ARK_CHECK(adapter.sample_and_push(/*graph=*/nullptr, /*discontinuity=*/true) == ARK_NOTE_GROUP_OK);
    ARK_CHECK((ngr.inspect_group_state(1)->static_flags & ARK_NOTE_GROUP_STATIC_CONFLICT) == 0);
    ARK_CHECK((ngr.inspect_group_state(2)->static_flags & ARK_NOTE_GROUP_STATIC_LIGHT) == 0);
    ARK_CHECK((ngr.inspect_group_state(1)->static_flags & ARK_NOTE_GROUP_STATIC_NO_ARC_CAP) != 0);

    // 2. ArcPalette safe native ID remap + high/low RGB resolution + depth-clip & visit hooks
    const ArkArcColorEntry palette[2] = {
        {3, 0x11223380u, 0x44556680u, ARK_ARC_COLOR_FLAG_HAS_HIGH | ARK_ARC_COLOR_FLAG_HAS_LOW | ARK_ARC_COLOR_FLAG_HAS_ALPHA},
        {4, 0xAABBCCFFu, 0x010203FFu, ARK_ARC_COLOR_FLAG_HAS_HIGH | ARK_ARC_COLOR_FLAG_HAS_LOW},
    };
    const float clip_plane[4] = {0.0f, 0.0f, 1.0f, -1500.0f};
    // Without a depth-clip shader backend bound, CAP_DEPTH_CLIP MUST be absent and non-zero depth-clip MUST fail closed!
    ARK_CHECK((ngr.get_capabilities() & ARK_NOTE_GROUP_CAP_DEPTH_CLIP) == 0u);
    ARK_CHECK(ngr.set_note_depth_clip(ctx, adapter.session_id(), ARK_NOTE_DEPTH_CLIP_ARC, clip_plane) ==
              ARK_NOTE_GROUP_UNAVAILABLE);

    int fake_orig_shader = 10, fake_clip_shader = 20;
    ngr.set_depth_clip_program_state_for_test(&fake_clip_shader);
    ARK_CHECK((ngr.get_capabilities() & ARK_NOTE_GROUP_CAP_DEPTH_CLIP) != 0u);
    adapter.set_arc_palette_entries(palette);
    adapter.set_depth_clip_config(ARK_NOTE_DEPTH_CLIP_HOLD | ARK_NOTE_DEPTH_CLIP_ARC | ARK_NOTE_DEPTH_CLIP_ARC_CAP, clip_plane);
    ARK_CHECK(adapter.sample_and_push(nullptr, false) == ARK_NOTE_GROUP_OK);

    int32_t safe3 = -1, safe4 = -1;
    ARK_CHECK(ngr.map_authored_arc_color(3, safe3) && safe3 == 1);
    ARK_CHECK(ngr.map_authored_arc_color(4, safe4) && safe4 == 0);

    SyntheticColorStateBuf color_state3;
    bindings::LogicColorView(color_state3.ptr(), b).set_color_id(safe3);
    ngr.record_arc_color_state(color_state3.ptr(), 3);

    SyntheticLogicNoteBuf logic_arc;
    bindings::LogicNoteView(logic_arc.ptr(), b).set_timing_group_idx(1);
    void* cs_ptr = color_state3.ptr();
    std::memcpy(logic_arc.bytes.data() + b.gameplay.logic_arc_color_state_offset, &cs_ptr, sizeof(cs_ptr));

    uint32_t hi_rgb = 0, lo_rgb = 0;
    bool has_hi = false, has_lo = false;
    ARK_CHECK(ngr.resolve_arc_palette_rgb(logic_arc.ptr(), hi_rgb, lo_rgb, has_hi, has_lo));
    ARK_CHECK(has_hi && has_lo);
    ARK_CHECK(hi_rgb == (0x11u | (0x22u << 8) | (0x33u << 16)));
    ARK_CHECK(lo_rgb == (0x44u | (0x55u << 8) | (0x66u << 16)));

    // 3. Synthetic ArcSegment visit: hides shadow/height/heads, applies palette alpha & depth-clip shader,
    //    then restores ALL original fields immediately after orig() returns!
    SyntheticNodeBuf arc_seg, left_face, right_face, shadow, height_ind, left_head, right_head;
    arc_seg.init_default(b);
    left_face.init_default(b);
    right_face.init_default(b);
    shadow.init_default(b);
    height_ind.init_default(b);
    left_head.init_default(b);
    right_head.init_default(b);

    bindings::CocosNodeView(left_face.ptr(), b).set_gl_program_state(&fake_orig_shader);
    bindings::CocosNodeView(right_face.ptr(), b).set_gl_program_state(&fake_orig_shader);

    auto write_ptr = [&](SyntheticNodeBuf& obj, size_t off, void* p) {
        std::memcpy(obj.bytes.data() + off, &p, sizeof(p));
    };
    write_ptr(arc_seg, b.gameplay.arc_segment_left_face_offset, left_face.ptr());
    write_ptr(arc_seg, b.gameplay.arc_segment_right_face_offset, right_face.ptr());
    write_ptr(arc_seg, b.gameplay.arc_segment_shadow_offset, shadow.ptr());
    write_ptr(arc_seg, b.gameplay.arc_segment_logic_note_offset, logic_arc.ptr());
    write_ptr(arc_seg, b.gameplay.arc_segment_height_indicator_offset, height_ind.ptr());
    write_ptr(arc_seg, b.gameplay.arc_segment_left_head_offset, left_head.ptr());
    write_ptr(arc_seg, b.gameplay.arc_segment_right_head_offset, right_head.ptr());

    struct VisitObs {
        bool called = false;
        bool shadow_vis = true;
        bool height_vis = true;
        bool lhead_vis = true;
        bool rhead_vis = true;
        uint8_t face_opacity = 255;
        void* face_shader = nullptr;
    };
    static VisitObs s_obs;
    s_obs = {};
    auto orig_seg_visit = +[](void* self, void*, const float*, uint32_t, uint16_t mask) {
        ARK_CHECK(mask == 0x104u);
        const auto& base_b = bindings::ResolvedBindings::baseline();
        const bindings::ArcMeshSegmentView seg(self, base_b);
        s_obs.called = true;
        s_obs.shadow_vis = seg.shadow_sprite().visible_field();
        s_obs.height_vis = seg.height_indicator().visible_field();
        s_obs.lhead_vis = seg.left_head().visible_field();
        s_obs.rhead_vis = seg.right_head().visible_field();
        s_obs.face_opacity = seg.left_face().displayed_opacity_field();
        s_obs.face_shader = seg.left_face().gl_program_state();
    };

    float parent_id[16];
    identity_mat16(parent_id);
    int fake_track = 4;
    ngr.on_track_layer_visit_begin(&fake_track, 0x104u);
    ngr.handle_arc_segment_visit(arc_seg.ptr(), nullptr, parent_id, 0u, 0x104u, orig_seg_visit);
    ngr.on_track_layer_visit_end(&fake_track);

    ARK_CHECK(s_obs.called);
    ARK_CHECK(!s_obs.shadow_vis);
    ARK_CHECK(!s_obs.height_vis);
    ARK_CHECK(!s_obs.lhead_vis);
    ARK_CHECK(!s_obs.rhead_vis);
    ARK_CHECK(s_obs.face_opacity == 0x80u); // ArcPalette alpha 0x80 applied!
    ARK_CHECK(s_obs.face_shader == &fake_clip_shader);

    // Post-visit: every mutated node field MUST be 100% restored to original!
    ARK_CHECK(bindings::CocosNodeView(shadow.ptr(), b).visible_field());
    ARK_CHECK(bindings::CocosNodeView(height_ind.ptr(), b).visible_field());
    ARK_CHECK(bindings::CocosNodeView(left_head.ptr(), b).visible_field());
    ARK_CHECK(bindings::CocosNodeView(right_head.ptr(), b).visible_field());
    ARK_CHECK(bindings::CocosNodeView(left_face.ptr(), b).displayed_opacity_field() == 255u);
    ARK_CHECK(bindings::CocosNodeView(left_face.ptr(), b).gl_program_state() == &fake_orig_shader);

    // End session & verify complete cleanup
    adapter.end_session();
    ARK_CHECK(!adapter.has_active_session());
    ARK_CHECK(!ngr.has_active_session());
}

// This exercises the host's native-shaped callbacks and final visit matrix, not a device frame.
void test_sc_fix_displaced_ground_notes() {
    using namespace ark::runtime;
    auto layout = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    layout->verified_layout = true;
    layout->profile_id = "android-arm64-831159a0";
    // Populate profile-backed offsets (default 0 in synthetic baseline) matching android-arm64-831159a0.
    layout->gameplay.arc_segment_start_position_offset = 756;
    layout->gameplay.arc_segment_end_position_offset = 768;
    layout->gameplay.logic_note_initial_z_offset = 56;
    layout->gameplay.render_arc_cap_sprite_offset = 720;
    layout->gameplay.sprite_quad_offset = 988;
    const auto& b = *layout;
    const auto& gl = b.gameplay;
    alignas(16) std::array<uint8_t, 0x800> scene{}, game{}, chart{}, timeline{};
    int track = 0, timing = 0, position = 0, logic_vt = 0;
    SyntheticLogicNoteBuf note;
    SyntheticNodeBuf render;
    render.init_default(b);
    const bindings::LogicNoteView nv(note.ptr(), b);
    const bindings::RenderNoteView rv(render.ptr(), b);
    std::array<void*, 180> slots{};
    NotePipelineVTables types{};
    types.logic_tap = reinterpret_cast<uintptr_t>(&logic_vt);
    types.render_tap = reinterpret_cast<uintptr_t>(slots.data());
    nv.set_vtable_ptr(types.logic_tap);
    rv.set_vtable_ptr(types.render_tap);
    nv.set_render_note(render.ptr());
    nv.set_timing_event(&timing);
    nv.set_start_time_ms(1000);
    nv.set_end_time_ms(1000);
    nv.set_progress_z(-22000);
    nv.set_end_progress_z(-23000);
    void* all[] = {note.ptr()};
    void* timings[] = {&timing};
    using bindings::detail::write_mem;
    write_mem<void*>(scene.data(), gl.game_scene_track_layer_offset, &track);
    write_mem<void*>(scene.data(), gl.game_scene_game_model_offset, game.data());
    write_mem<void*>(game.data(), gl.game_logic_chart_offset, chart.data());
    write_mem<void*>(game.data(), gl.game_timeline_offset, timeline.data());
    write_mem<void**>(chart.data(), gl.logic_chart_all_notes_begin_offset, all);
    write_mem<void**>(chart.data(), gl.logic_chart_all_notes_end_offset, all + 1);
    write_mem<void**>(chart.data(), gl.logic_chart_timing_vecs_begin_offset, timings);
    write_mem<void**>(chart.data(), gl.logic_chart_timing_vecs_end_offset, timings + 1);
    write_mem<void*>(note.ptr(), gl.logic_note_start_pos_offset, &position);
    write_mem<std::array<int32_t, 2>>(note.ptr(), gl.logic_note_progress_z_offset + 8, {-14000, -14000});
    write_mem<void*>(render.ptr(), gl.render_note_logic_note_offset, note.ptr());
    bindings::GameTimelineView(timeline.data(), b).set_raw_audio_ms(100);
    TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    isolator.begin_gameplay_session("recovery", scene.data());
    isolator.bind_result_run(scene.data(), 1u, 2u, 2, 1u);
    NoteGroupRenderServiceConfig cfg{};
    cfg.isolator = &isolator;
    NoteGroupRenderService svc(cfg);
    svc.set_bindings(layout);
    svc.set_active_run_context(scene.data(), 1u);
    DummyModCtx dummy{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy);
    uint64_t session = 0;
    ARK_CHECK(svc.begin_group_session(ctx, 1, &session) == ARK_NOTE_GROUP_OK);
    ArkNoteGroupRenderState state{};
    state.struct_size = sizeof(state);
    state.flags = ARK_NOTE_GROUP_STATE_DROPRATE;
    state.drop_rate = 0.5f;

    struct Observation {
        int visits = 0;
        std::array<float, 16> matrix{};
        StockNoteKind kind = StockNoteKind::Tap;
    } result;
    slots[gl.render_note_update_slot] = reinterpret_cast<void*>(+[](void* self, int32_t now) {
        auto* service = NoteGroupRenderService::active_instance();
        const bindings::RenderNoteView r(self, service->resolved_bindings());
        ARK_CHECK(now == 100);
        ARK_CHECK(service->point_depth_for_render(r.logic_note()) == -6000);
    });
    slots[gl.track_layer_visit_slot] = reinterpret_cast<void*>(+[](void* self, void* user, const float* m,
                                                                  uint32_t flags, uint16_t mask) {
        NoteGroupRenderService::active_instance()->handle_render_note_visit(
            static_cast<Observation*>(user)->kind, self, user, m, flags, mask,
            +[](void*, void* u, const float* matrix, uint32_t f, uint16_t cm) {
                auto& obs = *static_cast<Observation*>(u);
                ARK_CHECK((f & 1u) && cm == 0x10);
                std::memcpy(obs.matrix.data(), matrix, 16 * sizeof(float));
                ++obs.visits;
            });
    });
    const auto floor = +[](const void*, int32_t now, int32_t gid) -> float {
        return (now == 100 && gid == 0) ? -2000.0f : 0.0f;
    };
    float parent[16];
    identity_mat16(parent);
    auto draw = [&](bool already_visited = false) {
        svc.on_track_layer_visit_begin(&track, 0x10u);
        if (already_visited) {
            svc.handle_render_note_visit(result.kind, render.ptr(), &result, parent, 0, 0x10,
                                         +[](void*, void*, const float*, uint32_t, uint16_t) {});
        }
        svc.visit_displaced_notes(&track, &result, parent, 0u, 0x10u, types, floor);
        svc.on_track_layer_visit_end(&track);
    };
    draw(); // No group transform.
    ARK_CHECK(result.visits == 0);
    ARK_CHECK(svc.set_group_render_state(ctx, session, 0u, &state) == ARK_NOTE_GROUP_OK);
    draw();
    ARK_CHECK(result.visits == 1 && near_f(result.matrix[14], 6000.0f));
    ARK_CHECK(near_f(result.matrix[10], 1.0f)); // moved centre, preserved mesh
    ARK_CHECK(nv.progress_z() == -22000 && nv.end_progress_z() == -23000);
    draw(true);
    nv.set_judged_flag(1);
    draw();
    nv.set_judged_flag(0);
    nv.set_group_hidden(1);
    draw();
    nv.set_group_hidden(0);
    nv.set_render_note(nullptr);
    draw();
    ARK_CHECK(result.visits == 1);

    nv.set_render_note(render.ptr());
    write_mem<void*>(render.ptr(), gl.render_note_logic_note_offset, &timing);
    draw(); // A recycled renderer points at another note.
    ARK_CHECK(result.visits == 1);
    write_mem<void*>(render.ptr(), gl.render_note_logic_note_offset, note.ptr());

    // A long note uses both ends and must retain its length scaling, unlike a point note.
    result.kind = StockNoteKind::Hold;
    types.logic_hold = types.logic_tap;
    types.render_hold = types.render_tap;
    types.logic_tap = types.render_tap = 0;
    nv.set_end_time_ms(2000);
    write_mem<std::array<int32_t, 2>>(note.ptr(), gl.logic_note_progress_z_offset + 8, {-14000, -26000});
    slots[gl.render_note_update_slot] = reinterpret_cast<void*>(+[](void* self, int32_t now) {
        const auto& resolved = NoteGroupRenderService::active_instance()->resolved_bindings();
        const bindings::LogicNoteView n(bindings::RenderNoteView(self, resolved).logic_note(), resolved);
        ARK_CHECK(now == 100 && n.progress_z() == -12000 && n.end_progress_z() == -24000);
    });
    draw();
    ARK_CHECK(result.visits == 2 && near_f(result.matrix[10], 0.5f));
    ARK_CHECK(near_f(result.matrix[14], 0.0f));
    ARK_CHECK(nv.progress_z() == -22000 && nv.end_progress_z() == -23000);
    draw(true);
    ARK_CHECK(result.visits == 2);

    nv.set_progress_z(-12000);
    nv.set_end_progress_z(-24000);
    const auto clipped = svc.hold_depths_for_render(note.ptr());
    ARK_CHECK(clipped && (*clipped)[0] == -12000 && (*clipped)[1] == -20000);
    ARK_CHECK(nv.progress_z() == -12000 && nv.end_progress_z() == -24000);
    state.flags |= ARK_NOTE_GROUP_STATE_STATIC_FLAGS;
    state.static_flags = ARK_NOTE_GROUP_STATIC_NO_CLIP;
    ARK_CHECK(svc.set_group_render_state(ctx, session, 0u, &state) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(!svc.hold_depths_for_render(note.ptr()));
    state.static_flags = 0;
    ARK_CHECK(svc.set_group_render_state(ctx, session, 0u, &state) == ARK_NOTE_GROUP_OK);

    // A detached cap must expire even after the arc's native update stops.
    SyntheticNodeBuf cap;
    cap.init_default(b);
    bindings::CocosNodeView cap_node(cap.ptr(), b);
    cap_node.set_visible_field(true);
    write_mem<void*>(render.ptr(), gl.render_arc_cap_sprite_offset, cap.ptr());
    types.logic_arc = types.logic_hold;
    types.render_arc = types.render_hold;
    nv.set_start_time_ms(0);
    nv.set_end_time_ms(2000);
    svc.expire_arc_caps(&track, types);
    ARK_CHECK(cap_node.visible_field());
    bindings::GameTimelineView(timeline.data(), b).set_raw_audio_ms(2121);
    svc.expire_arc_caps(&track, types);
    ARK_CHECK(!cap_node.visible_field());

    result.kind = StockNoteKind::Tap;
    nv.set_progress_z(-500);
    state.flags = ARK_NOTE_GROUP_STATE_ANGLE | ARK_NOTE_GROUP_STATE_DROPRATE;
    state.angle_y = 90.0f;
    state.drop_rate = 1.0f;
    ARK_CHECK(svc.set_group_render_state(ctx, session, 0u, &state) == ARK_NOTE_GROUP_OK);
    svc.on_track_layer_visit_begin(&track, 0x10u);
    const auto visit = reinterpret_cast<NoteGroupRenderService::VisitFn>(slots[gl.track_layer_visit_slot]);
    visit(render.ptr(), &result, parent, 0, 0x10);
    ARK_CHECK(near_f(result.matrix[12], 500.0f) && near_f(result.matrix[14], 500.0f));
    state.drop_rate = 0.0f;
    ARK_CHECK(svc.set_group_render_state(ctx, session, 0u, &state) == ARK_NOTE_GROUP_OK);
    visit(render.ptr(), &result, parent, 0, 0x10);
    ARK_CHECK(near_f(result.matrix[12], 0) && near_f(result.matrix[14], 500.0f));
    ARK_CHECK(near_f(result.matrix[10], 1.0f));
    svc.on_track_layer_visit_end(&track);
    ARK_CHECK(svc.end_group_session(ctx, session) == ARK_NOTE_GROUP_OK);
}

// -----------------------------------------------------------------------------
// P2-3d: End-to-end 120Hz zero-allocation hot-path verification (ScGraph + Camera + NoteGroup + Visit)
// -----------------------------------------------------------------------------
void test_p2_hot_path_zero_alloc_120hz_and_dirty_skip() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // Compile a real ScGraph via ScenecontrolLuaCompiler with:
    //  - Animated camera (TranslationX, FieldOfView)
    //  - Animated tg.1 (TranslationX keyframed 0..1000ms, ColorA keyframed, RotationIndividualZ)
    //  - Static tg.2 (constant TranslationY = 2.0 -> pushed ONCE, then skipped on all subsequent frames!)
    const std::string lua_src =
        "local cam = Scene.gameplayCamera\n"
        "cam.translationX = Channel.keyframe():addKey(0, 0):addKey(1000, 3, 'l')\n"
        "cam.fieldOfView = Channel.keyframe():addKey(0, 0):addKey(1000, 15, 'l')\n"
        "local g1 = Scene.getNoteGroup(1)\n"
        "g1.translationX = Channel.keyframe():addKey(0, 0):addKey(1000, 4, 'l')\n"
        "g1.colorR = Channel.constant(255)\n"
        "g1.colorG = Channel.constant(128)\n"
        "g1.colorB = Channel.constant(64)\n"
        "g1.colorA = Channel.keyframe():addKey(0, 255):addKey(1000, 128, 'l')\n"
        "g1.rotationIndividualZ = Channel.keyframe():addKey(0, 0):addKey(1000, 90, 'l')\n"
        "local g2 = Scene.getNoteGroup(2)\n"
        "g2.translationY = Channel.constant(2)\n";

    // Write temporary init.lua into scratch temp dir
    const std::string temp_dir = "build/test_tmp_p2_zero_alloc";
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    std::filesystem::create_directories(temp_dir, ec);
    {
        std::ofstream ofs(temp_dir + "/init.lua", std::ios::binary);
        ofs << lua_src;
    }

    ScLuaCompileOptions copts{};
    copts.scenecontrol_dir = temp_dir;
    auto compiled = ScenecontrolLuaCompiler::compile(copts);
    std::filesystem::remove_all(temp_dir, ec);
    ARK_CHECK(compiled.ok);

    const auto bindings_ptr = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    const auto& b = *bindings_ptr;

    TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 5;
    isolator.begin_gameplay_session("test_p2_hot", &fake_scene);
    isolator.bind_result_run(&fake_scene, 555u, 5u, 2, 1u);

    SyntheticCameraBuf ground_cam, sky_cam;
    ground_cam.init_default(b, 50.0f, 16.0f / 9.0f, 10.0f, 10000.0f, 0.0f, 900.0f, 900.0f);
    sky_cam.init_default(b, 50.0f, 16.0f / 9.0f, 10.0f, 10000.0f, 0.0f, 900.0f, 900.0f);
    SyntheticCameraControllerBuf cam_ctrl;
    cam_ctrl.init(b, ground_cam.ptr(), sky_cam.ptr(), 1u);

    GameplayVisualsServiceConfig vcfg{};
    vcfg.isolator = &isolator;
    GameplayVisualsService visuals(vcfg);
    visuals.set_bindings(bindings_ptr);
    GameplayVisualsService::MockCameraBinding mock{};
    mock.camera_controller = cam_ctrl.ptr();
    mock.ground_camera = ground_cam.ptr();
    mock.sky_camera = sky_cam.ptr();
    mock.scene = &fake_scene;
    mock.run_id = 555u;
    visuals.set_mock_camera_binding_for_test(mock);

    NoteGroupRenderServiceConfig ncfg{};
    ncfg.isolator = &isolator;
    NoteGroupRenderService ngr(ncfg);
    ngr.set_bindings(bindings_ptr);
    ngr.set_active_run_context(&fake_scene, 555u);

    DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    ScCameraAdapter cam_adapter;
    cam_adapter.bind_host_api(ctx, &visuals.api_table());
    cam_adapter.configure_aspect(16.0f / 9.0f);
    cam_adapter.bind_graph(&compiled.graph);

    ScNoteGroupAdapter ng_adapter;
    ng_adapter.bind_host_api(ctx, &ngr.api_table());
    ng_adapter.prepare(nullptr, &compiled.graph, 4u, false);

    // Prepare synthetic Tap note in timing group 1 for visit hot path
    SyntheticLogicNoteBuf logic_tap;
    bindings::LogicNoteView(logic_tap.ptr(), b).set_timing_group(0);
    bindings::LogicNoteView(logic_tap.ptr(), b).set_timing_group_idx(1);
    bindings::LogicNoteView(logic_tap.ptr(), b).set_progress_z(-250);
    SyntheticNodeBuf render_tap, tap_body;
    render_tap.init_default(b, 100.0f, 0.0f, -250.0f);
    tap_body.init_default(b);
    void* lt_ptr = logic_tap.ptr();
    void* tb_ptr = tap_body.ptr();
    std::memcpy(render_tap.bytes.data() + b.gameplay.render_note_logic_note_offset, &lt_ptr, sizeof(lt_ptr));
    std::memcpy(render_tap.bytes.data() + b.gameplay.render_tap_body_sprite_offset, &tb_ptr, sizeof(tb_ptr));

    static float s_last_parent_tx = 0.0f;
    auto noop_visit = +[](void*, void*, const float* parent_m, uint32_t, uint16_t mask) {
        ARK_CHECK(mask == 0x104u);
        if (parent_m) s_last_parent_tx = parent_m[12] + 100.0f * parent_m[0]; // transform the pivot
    };
    float parent_id[16];
    identity_mat16(parent_id);
    int fake_track = 6;

    // Warm-up frame (acquires lease + pre-allocates contiguous group session)
    ScContext sc_ctx{};
    sc_ctx.timing = 0.0;
    ARK_CHECK(compiled.graph.sample(sc_ctx));
    ARK_CHECK(cam_adapter.update_and_push(&compiled.graph, 0, false, true, false, 0.0f) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(ng_adapter.sample_and_push(&compiled.graph, true) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(ng_adapter.last_pushed_count() == 2u); // Both g1 & g2 pushed on initial frame

    // Measure 1,000 consecutive 120Hz frames: MUST perform ZERO heap allocations!
    sc_test_begin_alloc_counting();
    for (int frame = 1; frame <= 1000; ++frame) {
        const double t_ms = static_cast<double>(frame);
        sc_ctx.timing = t_ms;
        ARK_CHECK(compiled.graph.sample(sc_ctx));
        ARK_CHECK(cam_adapter.update_and_push(&compiled.graph, frame, false, false, false, 0.0f) ==
                  ARK_GAMEPLAY_VISUALS_OK);
        ARK_CHECK(ng_adapter.sample_and_push(&compiled.graph, false) == ARK_NOTE_GROUP_OK);
        // Only dirty g1 should be pushed; static g2 MUST be skipped!
        ARK_CHECK(ng_adapter.last_pushed_count() == 1u);

        ngr.on_track_layer_visit_begin(&fake_track, 0x104u);
        ngr.handle_render_note_visit(StockNoteKind::Tap, render_tap.ptr(), nullptr, parent_id, 0u, 0x104u, noop_visit);
        ngr.on_track_layer_visit_end(&fake_track);
    }
    const uint64_t hot_allocs = sc_test_end_alloc_counting();
    ARK_CHECK(hot_allocs == 0u);

    // Confirm final state at t=1000ms:
    //  - Camera translationX=3 -> Cocos pos_x = -300, FOV = 50 + 15 = 65
    //  - g1 translationX=4 -> Cocos mat[12] = -400
    //  - g2 static translationY=2 -> Cocos mat[13] = +200
    ARK_CHECK(near_f(bindings::CocosCameraView(ground_cam.ptr(), b).position_field().x, -300.0f));
    ARK_CHECK(near_f(bindings::CocosCameraView(ground_cam.ptr(), b).field_of_view(), 65.0f));
    ARK_CHECK(near_f(ngr.inspect_group_state(1)->matrix[12], -400.0f));
    ARK_CHECK(near_f(ngr.inspect_group_state(2)->matrix[13], 200.0f));

    // Different parents in one pass must not reuse the first composed matrix.
    visuals.on_track_layer_visit(&fake_track, nullptr, parent_id, 7u, 0x104u,
        +[](void*, void*, const float*, uint32_t flags, uint16_t mask) {
            ARK_CHECK(flags == 7u && mask == 0x104u);
        });
    ngr.on_track_layer_visit_begin(&fake_track, 0x104u);
    for (const float dx : {0.0f, 17.0f}) {
        parent_id[12] = dx;
        ngr.handle_render_note_visit(StockNoteKind::Tap, render_tap.ptr(), nullptr, parent_id, 0u, 0x104u, noop_visit);
        ARK_CHECK(near_f(s_last_parent_tx, dx + 100.0f - 400.0f));
    }
    ngr.on_track_layer_visit_end(&fake_track);

    // Confirm teardown restores everything cleanly
    cam_adapter.release();
    ng_adapter.end_session();
    ARK_CHECK(!visuals.has_active_camera_lease());
    ARK_CHECK(!ngr.has_active_session());
    ARK_CHECK(near_f(bindings::CocosCameraView(ground_cam.ptr(), b).position_field().x, 0.0f));
    ARK_CHECK(near_f(bindings::CocosCameraView(ground_cam.ptr(), b).field_of_view(), 50.0f));
}

// -----------------------------------------------------------------------------
// Parent NoteGroup visibility propagation to static child & grandchild groups
// -----------------------------------------------------------------------------
void test_p2_notegroup_parent_visibility_propagation() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // Parent tg.1 has animated active: 1 on [0, 500), 0 on [500, 1000), 1 on [1000, inf)
    // Child tg.2 (static, parent=tg.1), Grandchild tg.3 (static, parent=tg.2),
    // Self-hidden child tg.4 (static active=0, parent=tg.1).
    const std::string json = R"([
      {"Type":"versioning","Properties":[0]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.const","Properties":[0]},
      {"Type":"channel.key","Properties":["0,1,inconst","500,0,inconst","1000,1,inconst"]},
      {"Type":"tg.1","Properties":[null,3,false,2,2,2,2,2,2,1,1,1,false,1,1,1,1,2,2,2,false,2,2,2,2,2,1,1,1]},
      {"Type":"tg.2","Properties":[4,1,false,2,2,2,2,2,2,1,1,1,false,1,1,1,1,2,2,2,false,2,2,2,2,2,1,1,1]},
      {"Type":"tg.3","Properties":[5,1,false,2,2,2,2,2,2,1,1,1,false,1,1,1,1,2,2,2,false,2,2,2,2,2,1,1,1]},
      {"Type":"tg.4","Properties":[4,2,false,2,2,2,2,2,2,1,1,1,false,1,1,1,1,2,2,2,false,2,2,2,2,2,1,1,1]}
    ])";
    ScGraph g;
    std::string err;
    ARK_CHECK(ScGraph::parse_sc_json(json, &g, &err));

    const auto bindings_ptr = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 9;
    isolator.begin_gameplay_session("test_p2_vis_prop", &fake_scene);
    isolator.bind_result_run(&fake_scene, 777u, 9u, 2, 1u);

    NoteGroupRenderServiceConfig ncfg{};
    ncfg.isolator = &isolator;
    NoteGroupRenderService ngr(ncfg);
    ngr.set_bindings(bindings_ptr);
    ngr.set_active_run_context(&fake_scene, 777u);

    DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    ScNoteGroupAdapter adapter;
    adapter.bind_host_api(ctx, &ngr.api_table());
    adapter.prepare(nullptr, &g, 5u, false);

    ScContext sc_ctx{};
    // Frame 0 (t = 100): parent=1, child=1, grandchild=1, self-hidden=0
    sc_ctx.timing = 100.0;
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(adapter.sample_and_push(&g, true) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(ngr.inspect_group_state(1)->visible == 1u);
    ARK_CHECK(ngr.inspect_group_state(2)->visible == 1u);
    ARK_CHECK(ngr.inspect_group_state(3)->visible == 1u);
    ARK_CHECK(ngr.inspect_group_state(4)->visible == 0u);

    // Steady frame (t = 200): 0 pushes, 0 allocations
    sc_test_begin_alloc_counting();
    sc_ctx.timing = 200.0;
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(adapter.sample_and_push(&g, false) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(adapter.last_pushed_count() == 0u);

    // Parent active 1 -> 0 at t = 600: static child & grandchild MUST hide on the SAME frame!
    sc_ctx.timing = 600.0;
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(adapter.sample_and_push(&g, false) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(ngr.inspect_group_state(1)->visible == 0u);
    ARK_CHECK(ngr.inspect_group_state(2)->visible == 0u);
    ARK_CHECK(ngr.inspect_group_state(3)->visible == 0u);
    ARK_CHECK(ngr.inspect_group_state(4)->visible == 0u);

    // Steady hidden frame (t = 700): 0 pushes
    sc_ctx.timing = 700.0;
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(adapter.sample_and_push(&g, false) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(adapter.last_pushed_count() == 0u);

    // Parent active 0 -> 1 at t = 1100: child & grandchild restore, self-hidden tg.4 stays hidden!
    sc_ctx.timing = 1100.0;
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(adapter.sample_and_push(&g, false) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(ngr.inspect_group_state(1)->visible == 1u);
    ARK_CHECK(ngr.inspect_group_state(2)->visible == 1u);
    ARK_CHECK(ngr.inspect_group_state(3)->visible == 1u);
    ARK_CHECK(ngr.inspect_group_state(4)->visible == 0u);

    // Steady restored frame (t = 1200): 0 pushes
    sc_ctx.timing = 1200.0;
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(adapter.sample_and_push(&g, false) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(adapter.last_pushed_count() == 0u);
    ARK_CHECK(sc_test_end_alloc_counting() == 0u);

    adapter.end_session();
}

// -----------------------------------------------------------------------------
// Production End-to-End Integration over Real `ark_scenecontrol_ext.dll`:
//   - FIX-04: Pure AFF activation, include/fragment subchart, forced theme,
//             cross-chart cleanup, same-session supplement, retry/exit/preview/failure
//   - FIX-11: Import -> Select -> Build ArcPalette before begin_group_session ->
//             Frame 1 RGB/alpha (native + custom + shared native slot + Mirror +
//             next no-palette chart + non-offline fallback), ZERO test setter injection
//   - FIX-09: Real plugin.cpp frame & sample_active recovery consistency
// -----------------------------------------------------------------------------
void test_p2_production_aff_session_and_arc_palette_e2e() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const files::ScopedTempDir workspace("ark_test_p2_prod_session_palette");
    const fs::path& root = workspace.path();

    // 1. Build a real .arcpkg with:
    //    - 5-color ArcPalette (0, 1, 2, 3, 4; color 2 has 0x80 alpha)
    //    - Pure AFF (no .sc.json, no Lua!) with `include(sub.aff)` adding camera + timinggroup(nohead,noshadow,conflict)
    const fs::path pkg_stage = root / "pkg_stage";
    const fs::path song_src = pkg_stage / "pure_pal_song";
    ARK_CHECK(fs::create_directories(song_src));
    {
        std::ofstream(pkg_stage / "index.yml", std::ios::binary)
            << "- directory: pure_pal_song\n"
            << "  identifier: prod.pure.palette\n"
            << "  type: level\n"
            << "  settingsFile: project.arcproj\n";
        std::ofstream(song_src / "project.arcproj", std::ios::binary)
            << "charts:\n"
            << "  - chartPath: 2.aff\n"
            << "    audioPath: base.ogg\n"
            << "    jacketPath: base.jpg\n"
            << "    colors:\n"
            << "      arc: [\"#102030\", \"#405060\", \"#11223380\", \"#445566\", \"#778899\"]\n"
            << "      arcLow: [\"#010203\", \"#040506\", \"#14243480\", \"#475767\", \"#7A8A9A\"]\n"
            << "    title: Pure Palette Song\n"
            << "    composer: Tester\n"
            << "    charter: Tester\n"
            << "    difficulty: Future 10\n"
            << "    baseBpm: 150\n";
        std::ofstream(song_src / "sub.aff", std::ios::binary)
            << "AudioOffset:0\n-\n"
            << "camera(0,250,0,0,0,0,0,l,100);\n";
        std::ofstream(song_src / "2.aff", std::ios::binary)
            << "AudioOffset:0\n-\n"
            << "timing(0,150.00,4.00);\n"
            << "include(sub.aff);\n"
            << "timinggroup(nohead,noshadow,conflict){\n"
            << "  timing(0,150.00,4.00);\n"
            << "  (500,1);\n"
            << "};\n";
        std::ofstream(song_src / "base.ogg", std::ios::binary)
            .write("OggS\x00\x02\x00\x00\x00\x00\x00\x00\x00\x00", 14);
        std::ofstream(song_src / "base.jpg", std::ios::binary)
            .write("\xFF\xD8\xFF\xE0\x00\x10JFIF\x00\x01", 12);
    }
    const fs::path arcpkg_path = root / "pure_pal.arcpkg";
    std::vector<ZipWriteEntry> zip_entries;
    ARK_CHECK(SecureZipWriter::collect_directory_entries_checked(pkg_stage, "", zip_entries).ok);
    ARK_CHECK(SecureZipWriter::create_from_entries(core::path_to_utf8(arcpkg_path), zip_entries).ok);

    // 2. Host real services with TestOnlineSyncIsolator + load REAL ark_scenecontrol_ext.dll
    const auto bindings_ptr = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    const auto& b = *bindings_ptr;

    ArkLoader loader(std::make_unique<DummyBinaryImage>(),
                     std::make_unique<NullHookBackend>(),
                     std::make_unique<ConsoleLogger>(),
                     std::make_unique<TempDirectoryStorage>(root));
    loader.set_base_files_dir(core::path_to_utf8(root));
    (void)loader.early_init();
    loader.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    LoaderCoreFacets facets(loader);

    TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 101;
    isolator.begin_gameplay_session("prod.pure.palette", &fake_scene);
    isolator.bind_result_run(&fake_scene, 801u, 1u, 2, 1u);

    PlatformBridgeService platform(core::path_to_utf8(root / "store"), core::path_to_utf8(root / "staging"));
    ARK_CHECK(platform.export_to_mod_bus(loader.mod_bus()));

    ChartCompilationService chart_pipe(&isolator);
    chart_pipe.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(chart_pipe.export_to_mod_bus(loader.mod_bus()));

    SyntheticCameraBuf ground_cam, sky_cam;
    ground_cam.init_default(b, 50.0f, 16.0f / 9.0f, 10.0f, 10000.0f, 0.0f, 900.0f, 900.0f);
    sky_cam.init_default(b, 50.0f, 16.0f / 9.0f, 10.0f, 10000.0f, 0.0f, 900.0f, 900.0f);
    SyntheticCameraControllerBuf cam_ctrl;
    cam_ctrl.init(b, ground_cam.ptr(), sky_cam.ptr(), 1u);

    GameplayVisualsServiceConfig vcfg{};
    vcfg.isolator = &isolator;
    vcfg.mod_bus_facet = &facets;
    GameplayVisualsService visuals(vcfg);
    visuals.set_bindings(bindings_ptr);
    GameplayVisualsService::MockCameraBinding mock{};
    mock.camera_controller = cam_ctrl.ptr();
    mock.ground_camera = ground_cam.ptr();
    mock.sky_camera = sky_cam.ptr();
    mock.scene = &fake_scene;
    mock.run_id = 801u;
    mock.scene_generation = 1u;
    mock.source_ms = 100.0;
    mock.forced_theme = false;
    visuals.set_mock_camera_binding_for_test(mock);
    ARK_CHECK(visuals.export_to_mod_bus(loader.mod_bus()));

    NoteGroupRenderServiceConfig ncfg{};
    ncfg.isolator = &isolator;
    ncfg.mod_bus_facet = &facets;
    NoteGroupRenderService ngr(ncfg);
    ngr.set_bindings(bindings_ptr);
    ngr.set_active_run_context(&fake_scene, 801u);
    ARK_CHECK(ngr.export_to_mod_bus(loader.mod_bus()));

    // Open and initialize REAL ark_scenecontrol_ext.dll via C-ABI v2.2
    ModManifest sc_manifest{};
    sc_manifest.id = "ark.scenecontrol";
    sc_manifest.name = "Ark ArcCreate Scenecontrol & Package Extension";
    sc_manifest.version = {1, 0, 0};
    sc_manifest.entry_script = "ark_scenecontrol_ext";
    sc_manifest.capabilities =
        static_cast<uint32_t>(ARK_CAP_FILE_IMPORT | ARK_CAP_CUSTOM_CHART | ARK_CAP_HUD_OVERLAY);
    LoadedFirstPartyExtension loaded_ext{};
    std::string load_err;
    auto opener = make_test_first_party_dso_opener();
    ARK_CHECK(opener(sc_manifest, loaded_ext, load_err));
    struct ExtShutdownGuard {
        ArkLoader& loader_ref;
        LoadedFirstPartyExtension& ext;
        ~ExtShutdownGuard() {
            loader_ref.shutdown();
            if (ext.close_library) ext.close_library();
        }
    } ext_guard{loader, loaded_ext};
    std::string ext_err;
    ARK_CHECK(loader.initialize_first_party_extension(
        sc_manifest, loaded_ext.init, loaded_ext.shutdown, ext_err));

    ArkModApiExport sc_exp{};
    ARK_CHECK(loader.mod_bus().import_native_api(
        ARK_SCENECONTROL_API_MOD_ID, ARK_SCENECONTROL_API_NAME, ARK_SCENECONTROL_API_VERSION, &sc_exp));
    const auto* sc_api = static_cast<const ArkScenecontrolAPI*>(sc_exp.api_table);
    ARK_CHECK(sc_api != nullptr && sc_api->is_ready());

    // 3. Import .arcpkg via real C-ABI (NO test setter injection!)
    ArkArcpkgImportSummary sum{};
    char err_buf[512]{};
    const fs::path import_out = root / "imported";
    ARK_CHECK(sc_api->import_arcpkg(
        core::path_to_utf8(arcpkg_path).c_str(),
        core::path_to_utf8(import_out).c_str(),
        &sum, err_buf, sizeof(err_buf)));
    ARK_CHECK(sum.level_count == 1u);
    const fs::path chart_path = fs::path(sum.first_output_dir) / "2.aff";
    const std::string chart_path_u8 = core::path_to_utf8(chart_path);
    const std::string chart_text = files::read_text_file(chart_path);

    auto tick_frame = [&](double ms, bool forced_theme, uint64_t gen = 1u) {
        mock.source_ms = ms;
        mock.forced_theme = forced_theme;
        mock.scene_generation = gen;
        visuals.set_mock_camera_binding_for_test(mock);
        ArkGameplayFrameEvent fev{};
        fev.snapshot.active = 1u;
        fev.snapshot.time_ms = static_cast<int32_t>(ms);
        (void)loader.mod_bus().publish_binary("ark", ARK_GAMEPLAY_TOPIC_FRAME, ARK_GAMEPLAY_TAG_FRAME, &fev, sizeof(fev));
    };

    // 4. Preview (`scene_probe`) MUST NOT activate or stage palette
    std::string transformed;
    AffPreprocessContext pass{
        .origin = "scene_probe",
        .song_id = sum.first_song_id,
        .difficulty = 2,
        .scene_generation = 1u,
        .aff_path = chart_path_u8,
    };
    (void)chart_pipe.run_aff_preprocessors(chart_text, transformed, pass);
    int32_t safe_id = -1;
    ARK_CHECK(!ngr.map_authored_arc_color(2, safe_id));
    ARK_CHECK(!visuals.has_active_camera_lease());

    // 5. Real chart build (`native_parse`): prepares pure AFF + subchart + stages ArcPalette BEFORE LogicChart build!
    pass.origin = "native_parse";
    (void)chart_pipe.run_aff_preprocessors(chart_text, transformed, pass);

    // 5a. Simulate LogicChart::create mapping native (0, 1) and custom (2, 3, 4) BEFORE begin_group_session!
    ARK_CHECK(!ngr.has_active_session());
    int32_t s0 = -1, s1 = -1, s2 = -1, s3 = -1, s4 = -1;
    ARK_CHECK(ngr.map_authored_arc_color(0, s0) && s0 == 0);
    ARK_CHECK(ngr.map_authored_arc_color(1, s1) && s1 == 1);
    ARK_CHECK(ngr.map_authored_arc_color(2, s2) && s2 == 0);
    ARK_CHECK(ngr.map_authored_arc_color(3, s3) && s3 == 1);
    ARK_CHECK(ngr.map_authored_arc_color(4, s4) && s4 == 0);

    // Native slot 0 shared by authored IDs 0, 2, 4; native slot 1 shared by authored IDs 1, 3
    SyntheticColorStateBuf cs_slot0, cs_slot1;
    bindings::LogicColorView(cs_slot0.ptr(), b).set_color_id(0);
    bindings::LogicColorView(cs_slot1.ptr(), b).set_color_id(1);
    ngr.record_arc_color_state(cs_slot0.ptr(), 0);
    ngr.record_arc_color_state(cs_slot0.ptr(), 2);
    ngr.record_arc_color_state(cs_slot0.ptr(), 4);
    ngr.record_arc_color_state(cs_slot1.ptr(), 1);
    ngr.record_arc_color_state(cs_slot1.ptr(), 3);

    // Simulate Retry: previous GameScene fires exit BEFORE new GameScene's first frame -> MUST NOT wipe staged data!
    ngr.on_scene_exit(&fake_scene);
    {
        ArkGameplayExitEvent xev{};
        (void)loader.mod_bus().publish_binary("ark", ARK_GAMEPLAY_TOPIC_EXIT, ARK_GAMEPLAY_TAG_EXIT, &xev, sizeof(xev));
    }
    ngr.set_active_run_context(&fake_scene, 801u);

    // 6. Frame 1 via real ARK_GAMEPLAY_TOPIC_FRAME -> adopts staged palette + color states AND activates pure AFF!
    tick_frame(100.0, /*forced_theme=*/false, 1u);
    ARK_CHECK(ngr.has_active_session());
    ARK_CHECK(visuals.has_active_camera_lease());
    // Camera from included sub.aff (`camera(0,250,0,0,0,0,0,l,100)`) applied on frame 1!
    ARK_CHECK(near_f(bindings::CocosCameraView(ground_cam.ptr(), b).position_field().x, 250.0f));
    // Pure AFF `nohead,noshadow,conflict` active on frame 1 (forced_theme == false keeps conflict!)
    const auto* g1 = ngr.inspect_group_state(1);
    ARK_CHECK(g1 != nullptr);
    ARK_CHECK((g1->static_flags & ARK_NOTE_GROUP_STATIC_NO_HEAD) != 0);
    ARK_CHECK((g1->static_flags & ARK_NOTE_GROUP_STATIC_NO_SHADOW) != 0);
    ARK_CHECK((g1->static_flags & ARK_NOTE_GROUP_STATIC_CONFLICT) != 0);

    // Toggle real player forced theme via snapshot flag -> conflict suppressed while nohead/noshadow kept!
    tick_frame(110.0, /*forced_theme=*/true, 1u);
    g1 = ngr.inspect_group_state(1);
    ARK_CHECK((g1->static_flags & ARK_NOTE_GROUP_STATIC_CONFLICT) == 0);
    ARK_CHECK((g1->static_flags & ARK_NOTE_GROUP_STATIC_NO_HEAD) != 0);
    ARK_CHECK((g1->static_flags & ARK_NOTE_GROUP_STATIC_NO_SHADOW) != 0);

    // Verify all 5 authored IDs (including 3 sharing native slot 0!) resolve to their exact high/low RGB on frame 1!
    auto check_arc_rgb = [&](void* color_state_ptr, int32_t authored_color,
                             uint32_t expected_hi_rgb, uint32_t expected_lo_rgb) {
        SyntheticLogicNoteBuf logic_arc;
        bindings::LogicNoteView(logic_arc.ptr(), b).set_timing_group_idx(1);
        bindings::LogicArcNoteView(logic_arc.ptr(), b).set_color(authored_color);
        std::memcpy(logic_arc.bytes.data() + b.gameplay.logic_arc_color_state_offset,
                    &color_state_ptr, sizeof(color_state_ptr));
        uint32_t hi = 0, lo = 0;
        bool has_hi = false, has_lo = false;
        ARK_CHECK(ngr.resolve_arc_palette_rgb(logic_arc.ptr(), hi, lo, has_hi, has_lo));
        ARK_CHECK(has_hi && has_lo && hi == expected_hi_rgb && lo == expected_lo_rgb);
    };
    auto pack_bgr = [](uint32_t r, uint32_t g, uint32_t bl) -> uint32_t {
        return r | (g << 8) | (bl << 16);
    };
    check_arc_rgb(cs_slot0.ptr(), 0, pack_bgr(0x10, 0x20, 0x30), pack_bgr(0x01, 0x02, 0x03));
    check_arc_rgb(cs_slot1.ptr(), 1, pack_bgr(0x40, 0x50, 0x60), pack_bgr(0x04, 0x05, 0x06));
    check_arc_rgb(cs_slot0.ptr(), 2, pack_bgr(0x11, 0x22, 0x33), pack_bgr(0x14, 0x24, 0x34));
    check_arc_rgb(cs_slot1.ptr(), 3, pack_bgr(0x44, 0x55, 0x66), pack_bgr(0x47, 0x57, 0x67));
    check_arc_rgb(cs_slot0.ptr(), 4, pack_bgr(0x77, 0x88, 0x99), pack_bgr(0x7A, 0x8A, 0x9A));

    // Mirror ON: native color 0 mirrored onto state1 (color_id==1) alongside custom color 2!
    // Native 0 MUST resolve to mirrored palette[1] while custom 2 stays pinned to palette[2]!
    ngr.record_arc_color_state(cs_slot1.ptr(), 0);
    ngr.record_arc_color_state(cs_slot1.ptr(), 2);
    check_arc_rgb(cs_slot1.ptr(), 0, pack_bgr(0x40, 0x50, 0x60), pack_bgr(0x04, 0x05, 0x06));
    check_arc_rgb(cs_slot1.ptr(), 2, pack_bgr(0x11, 0x22, 0x33), pack_bgr(0x14, 0x24, 0x34));

    // 7. Same-session supplemental JSON load retains Song A's AFF camera & static groups!
    const std::string empty_graph_json = R"([{"Type":"versioning","Properties":[7]}])";
    ARK_CHECK(sc_api->load_sc_json(
        sum.first_song_id, empty_graph_json.data(), empty_graph_json.size(), 0u, err_buf, sizeof(err_buf)));
    tick_frame(100.0, false, 1u);
    ARK_CHECK(near_f(bindings::CocosCameraView(ground_cam.ptr(), b).position_field().x, 250.0f));
    ARK_CHECK((ngr.inspect_group_state(1)->static_flags & ARK_NOTE_GROUP_STATIC_NO_HEAD) != 0);

    // 8. Cross-session switch to Song B (JSON-only, NO AFF, NO palette) clears ALL Song A camera/group/palette!
    ARK_CHECK(sc_api->load_sc_json(
        "song_b_json_only", empty_graph_json.data(), empty_graph_json.size(), 0u, err_buf, sizeof(err_buf)));
    ARK_CHECK(!visuals.has_active_camera_lease());
    ARK_CHECK(!ngr.has_active_session());
    ARK_CHECK(!ngr.map_authored_arc_color(2, safe_id));
    ARK_CHECK(near_f(bindings::CocosCameraView(ground_cam.ptr(), b).position_field().x, 0.0f));

    // 9. Real plugin.cpp entry-point FIX-09 recovery check: ObserveTrigger driving Scene.gameplayCamera.translationX
    const std::string obs_cam_json = R"([
      {"Type":"versioning","Properties":[7]},
      {"Type":"channel.const","Properties":[10]},
      {"Type":"channel.const","Properties":[100]},
      {"Type":"channel.const","Properties":[5]},
      {"Type":"channel.key","Properties":["0,0,l","1000,10,l","2000,0,l"]},
      {"Type":"trigger.observe","Properties":[4,3,3,1,2,"linear"]},
      {"Type":"channel.trigger.loop","Properties":[5]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.const","Properties":[0]},
      {"Type":"camera","Properties":[null,7,true,6,8,8,8,8,8,7,7,7,false,8,7]}
    ])";
    ARK_CHECK(sc_api->load_sc_json("obs_cam", obs_cam_json.data(), obs_cam_json.size(), 0u, err_buf, sizeof(err_buf)));
    // 9a. Direct jump to 600ms via real ARK_GAMEPLAY_TOPIC_FRAME -> loop==10 -> Cocos camera X == -1000!
    tick_frame(600.0, false, 1u);
    const float cam_x_jump = bindings::CocosCameraView(ground_cam.ptr(), b).position_field().x;
    ARK_CHECK(near_f(cam_x_jump, -1000.0f, 1e-2f));
    // 9b. Smooth play 499 -> 500 -> 501 -> 600 via real frame tick
    sc_api->reset_active(false);
    tick_frame(499.0, false, 1u);
    ARK_CHECK(near_f(bindings::CocosCameraView(ground_cam.ptr(), b).position_field().x, 0.0f, 1e-2f));
    tick_frame(500.0, false, 1u);
    ARK_CHECK(near_f(bindings::CocosCameraView(ground_cam.ptr(), b).position_field().x, 0.0f, 1e-2f));
    tick_frame(501.0, false, 1u);
    ARK_CHECK(near_f(bindings::CocosCameraView(ground_cam.ptr(), b).position_field().x, -10.0f, 1e-1f));
    tick_frame(600.0, false, 1u);
    ARK_CHECK(near_f(bindings::CocosCameraView(ground_cam.ptr(), b).position_field().x, cam_x_jump, 1e-2f));
    // 9c. Play past 1000ms (1600ms) then rewind to 600ms via real frame tick AND sample_active -> exact match!
    tick_frame(1600.0, false, 1u);
    tick_frame(600.0, false, 1u);
    ARK_CHECK(near_f(bindings::CocosCameraView(ground_cam.ptr(), b).position_field().x, cam_x_jump, 1e-2f));
    ARK_CHECK(sc_api->sample_active(1600.0, 0.0, 0.0, 120.0, false));
    ARK_CHECK(sc_api->sample_active(600.0, 0.0, 0.0, 120.0, false));
    ARK_CHECK(near_f(bindings::CocosCameraView(ground_cam.ptr(), b).position_field().x, cam_x_jump, 1e-2f));

    // 10. Normal gameplay exit clears everything cleanly; non-offline mode blocks palette & native fallback applies
    {
        ArkGameplayExitEvent xev{};
        (void)loader.mod_bus().publish_binary("ark", ARK_GAMEPLAY_TOPIC_EXIT, ARK_GAMEPLAY_TAG_EXIT, &xev, sizeof(xev));
    }
    ARK_CHECK(!visuals.has_active_camera_lease());
    ARK_CHECK(!ngr.has_active_session());
    isolator.set_sandbox_mode(ARK_SANDBOX_STANDARD);
    chart_pipe.set_sandbox_mode(ARK_SANDBOX_STANDARD);
    ngr.on_sandbox_mode_changed(ARK_SANDBOX_STANDARD);
    (void)chart_pipe.run_aff_preprocessors(chart_text, transformed, pass);
    ARK_CHECK(!ngr.map_authored_arc_color(2, safe_id));
}

// -----------------------------------------------------------------------------
// P2-2d: Independent C11 + C++20 SDK consumer verification on live RuntimeHost ModBus
// -----------------------------------------------------------------------------
void test_p2_c11_and_cpp20_sdk_consumer_verification() {
    using namespace ark::runtime;

    const auto root = files::make_temp_dir("p2_sdk_consumer");
    RuntimeHost host;
    auto cfg = make_test_runtime_config(root);
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());

    const ArkHostAPI& host_api = host.loader()->host_api();
    ArkModApiExport v_exp{}, n_exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(
        ARK_GAMEPLAY_VISUALS_API_MOD_ID, ARK_GAMEPLAY_VISUALS_API_NAME,
        ARK_GAMEPLAY_VISUALS_API_VERSION, &v_exp));
    ARK_CHECK(host.loader()->mod_bus().import_native_api(
        ARK_NOTE_GROUP_RENDER_API_MOD_ID, ARK_NOTE_GROUP_RENDER_API_NAME,
        ARK_NOTE_GROUP_RENDER_API_VERSION, &n_exp));

    const auto* vapi = static_cast<const ArkGameplayVisualsAPI*>(v_exp.api_table);
    const auto* napi = static_cast<const ArkNoteGroupRenderAPI*>(n_exp.api_table);
    ARK_CHECK(vapi != nullptr && napi != nullptr);

    // Independent C11 translation unit layout & field-presence smoke check
    ARK_CHECK(ark_c11_phase2_visuals_abi_smoke_check(vapi, napi) ==
              (ARK_GAMEPLAY_VISUALS_API_VERSION | ARK_NOTE_GROUP_RENDER_API_VERSION));

    // Independent C++20 SDK consumer (sdk/c_api + sdk/cpp ONLY)
    const auto context = host.loader()->contexts().issue_context("p2.cpp20.consumer");
    ARK_CHECK(context && context->token != nullptr);
    ARK_CHECK(ark_test_cpp_p2_visuals_and_notegroup(&host_api, context->token) == 0);

    host.shutdown();
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

// -----------------------------------------------------------------------------
// Regression: ArcHead un-shearing, nested RenderArcTapNote rigid travel,
//             detached ArcCap sync/restore, displaced LogicArcNote replay,
//             has_active_angle_for_group, and Lua DropRate CtxDropRate default
// -----------------------------------------------------------------------------
void test_p2_arc_head_unshear_nested_arctap_arccap_sync_and_displaced_arc() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    auto layout = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    layout->verified_layout = true;
    layout->profile_id = "android-arm64-831159a0";
    // Populate profile-backed offsets (default 0 in synthetic baseline) matching android-arm64-831159a0.
    layout->gameplay.arc_segment_start_position_offset = 756;
    layout->gameplay.arc_segment_end_position_offset = 768;
    layout->gameplay.logic_note_initial_z_offset = 56;
    layout->gameplay.render_arc_cap_sprite_offset = 720;
    layout->gameplay.sprite_quad_offset = 988;
    const auto& b = *layout;
    const auto& gl = b.gameplay;

    alignas(16) std::array<uint8_t, 0x800> scene{}, game{}, chart{}, timeline{};
    int track = 0, timing = 0, position = 0, logic_arc_vt = 0;

    TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    isolator.begin_gameplay_session("p2_arc_regressions", scene.data());
    isolator.bind_result_run(scene.data(), 701u, 71u, 2, 1u);

    NoteGroupRenderServiceConfig cfg{};
    cfg.isolator = &isolator;
    NoteGroupRenderService svc(cfg);
    svc.set_bindings(layout);
    svc.set_active_run_context(scene.data(), 701u);

    DummyModCtx dummy{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy);
    uint64_t sid = 0;
    ARK_CHECK(svc.begin_group_session(ctx, 2u, &sid) == ARK_NOTE_GROUP_OK);

    // 1. Nested RenderArcTapNote rigid travel + ArcHead un-shearing under angleY=45, angleX=20, drop_rate=-0.5
    {
        ArkNoteGroupRenderState st{};
        st.struct_size = sizeof(st);
        identity_mat16(st.matrix);
        identity_mat16(st.individual);
        st.color[0] = st.color[1] = st.color[2] = st.color[3] = 1.0f;
        st.visible = 1u;
        st.flags = ARK_NOTE_GROUP_STATE_ANGLE | ARK_NOTE_GROUP_STATE_DROPRATE;
        st.angle_x = 20.0f;
        st.angle_y = 45.0f;
        st.drop_rate = -0.5f; // Negative drop rate -> bowtie trigger on uncompensated ArcHead!
        ARK_CHECK(svc.set_group_render_state(ctx, sid, 1u, &st) == ARK_NOTE_GROUP_OK);
        ARK_CHECK(svc.has_active_angle_for_group(1));
        ARK_CHECK(!svc.has_active_angle_for_group(0));

        SyntheticLogicNoteBuf logic_arc, logic_arctap;
        bindings::LogicNoteView(logic_arc.ptr(), b).set_timing_group_idx(1);
        bindings::LogicNoteView(logic_arc.ptr(), b).set_progress_z(-400);
        bindings::LogicArcNoteView(logic_arc.ptr(), b).set_start_y_factor(1.0f);

        bindings::LogicNoteView(logic_arctap.ptr(), b).set_timing_group_idx(1);
        bindings::LogicNoteView(logic_arctap.ptr(), b).set_progress_z(-600);

        struct SyntheticSpriteBuf {
            alignas(16) std::array<uint8_t, 0x500> bytes{};
            void* ptr() noexcept { return bytes.data(); }
            void init_default(const bindings::ResolvedBindings& b) noexcept {
                bytes.fill(0);
                const bindings::CocosNodeView nv(ptr(), b);
                nv.set_visible_field(true);
                nv.set_real_opacity_field(255);
                nv.set_displayed_opacity_field(255);
                nv.set_real_color_field(bindings::RawColor3B{255, 255, 255});
                nv.set_displayed_color_field(bindings::RawColor3B{255, 255, 255});
            }
        };
        SyntheticNodeBuf render_arc, render_arctap, arc_seg;
        SyntheticSpriteBuf left_head, right_head;
        render_arc.init_default(b);
        render_arctap.init_default(b);
        arc_seg.init_default(b);
        left_head.init_default(b);
        right_head.init_default(b);

        bindings::CocosNodeView(render_arc.ptr(), b).set_position_3d_or_field({100.0f, 0.0f, -400.0f});
        bindings::CocosNodeView(render_arctap.ptr(), b).set_position_3d_or_field({0.0f, 550.0f, -200.0f});

        void* la_ptr = logic_arc.ptr();
        void* lat_ptr = logic_arctap.ptr();
        std::memcpy(render_arc.bytes.data() + gl.render_note_logic_note_offset, &la_ptr, sizeof(void*));
        std::memcpy(render_arctap.bytes.data() + gl.render_note_logic_note_offset, &lat_ptr, sizeof(void*));
        std::memcpy(arc_seg.bytes.data() + gl.arc_segment_logic_note_offset, &la_ptr, sizeof(void*));
        void* lh_ptr = left_head.ptr();
        void* rh_ptr = right_head.ptr();
        std::memcpy(arc_seg.bytes.data() + gl.arc_segment_left_head_offset, &lh_ptr, sizeof(void*));
        std::memcpy(arc_seg.bytes.data() + gl.arc_segment_right_head_offset, &rh_ptr, sizeof(void*));

        const bindings::RawVec3 seg_start{0.0f, 550.0f, -200.0f};
        const bindings::RawVec3 seg_end{0.0f, 550.0f, -500.0f};
        std::memcpy(arc_seg.bytes.data() + gl.arc_segment_start_position_offset, &seg_start, sizeof(seg_start));
        std::memcpy(arc_seg.bytes.data() + gl.arc_segment_end_position_offset, &seg_end, sizeof(seg_end));

        struct QuadV { float x, y, z; uint8_t r, g, b, a; float u, v; };
        QuadV orig_q[4] = {
            {-50.0f, 550.0f, -200.0f, 255, 255, 255, 255, 0, 0},
            { 50.0f, 550.0f, -200.0f, 255, 255, 255, 255, 1, 0},
            {  0.0f, 535.0f, -140.0f, 255, 255, 255, 255, 0.5f, 1}, // Tip at z1 + 60!
            {  0.0f, 535.0f, -140.0f, 255, 255, 255, 255, 0.5f, 1},
        };
        std::memcpy(bindings::CocosSpriteView(left_head.ptr(), b).quad_ptr(), orig_q, sizeof(orig_q));
        std::memcpy(bindings::CocosSpriteView(right_head.ptr(), b).quad_ptr(), orig_q, sizeof(orig_q));

        struct Obs {
            NoteGroupRenderService* svc = nullptr;
            const bindings::ResolvedBindings* b = nullptr;
            void* render_arctap = nullptr;
            void* arc_seg = nullptr;
            void* left_head = nullptr;
            float arctap_mat[16]{};
            bool arctap_visited = false;
            bool seg_visited = false;
            float tip_after_skew[3]{};
            float base_after_skew[3]{};
            float skew_col2[3]{};
        };
        Obs obs{};
        obs.svc = &svc;
        obs.b = &b;
        obs.render_arctap = render_arctap.ptr();
        obs.arc_seg = arc_seg.ptr();
        obs.left_head = left_head.ptr();

        auto child_arctap_orig = +[](void*, void* ud, const float* m, uint32_t, uint16_t) {
            auto* o = static_cast<Obs*>(ud);
            std::memcpy(o->arctap_mat, m, sizeof(o->arctap_mat));
            o->arctap_visited = true;
        };
        auto child_seg_orig = +[](void*, void* ud, const float*, uint32_t, uint16_t) {
            auto* o = static_cast<Obs*>(ud);
            QuadV q[4]{};
            std::memcpy(q, bindings::CocosSpriteView(o->left_head, *o->b).quad_ptr(), sizeof(q));
            // Apply parent's skew column (kx, ky, kz) to base v[0] and modified tip v[2]:
            const float kx = o->skew_col2[0], ky = o->skew_col2[1], kz = o->skew_col2[2];
            o->base_after_skew[0] = q[0].x + kx * q[0].z;
            o->base_after_skew[1] = q[0].y + ky * q[0].z;
            o->base_after_skew[2] = kz * q[0].z;
            o->tip_after_skew[0] = q[2].x + kx * q[2].z;
            o->tip_after_skew[1] = q[2].y + ky * q[2].z;
            o->tip_after_skew[2] = kz * q[2].z;
            o->seg_visited = true;
        };
        static auto s_child_arctap_orig = child_arctap_orig;
        static auto s_child_seg_orig = child_seg_orig;
        auto parent_arc_orig = +[](void*, void* ud, const float* m, uint32_t flags, uint16_t mask) {
            auto* o = static_cast<Obs*>(ud);
            o->skew_col2[0] = m[8];
            o->skew_col2[1] = m[9];
            o->skew_col2[2] = m[10];
            o->svc->handle_arc_segment_visit(o->arc_seg, ud, m, flags, mask, s_child_seg_orig);
            o->svc->handle_render_note_visit(StockNoteKind::ArcTap, o->render_arctap, ud, m, flags, mask, s_child_arctap_orig);
        };

        float id[16];
        identity_mat16(id);
        svc.on_track_layer_visit_begin(&track, 0x04u);
        svc.handle_render_note_visit(StockNoteKind::Arc, render_arc.ptr(), &obs, id, 0u, 0x04u, parent_arc_orig);
        svc.on_track_layer_visit_end(&track);

        ARK_CHECK(obs.seg_visited && obs.arctap_visited);
        // Nested RenderArcTapNote Z-column MUST remain rigid (0, 0, 1) (zero Z-shear, zero double-DropRate!)
        ARK_CHECK(near_f(obs.arctap_mat[8], 0.0f, 1e-4f));
        ARK_CHECK(near_f(obs.arctap_mat[9], 0.0f, 1e-4f));
        ARK_CHECK(near_f(obs.arctap_mat[10], 1.0f, 1e-4f));
        // ArcTap center (0, 550, -200) under obs.arctap_mat lands at exact skewed position for z_tap = -600:
        const float expected_x = 100.0f + (-600.0f) * obs.skew_col2[0];
        const float expected_y = 550.0f + (-600.0f) * obs.skew_col2[1];
        const float expected_z = (-600.0f) * obs.skew_col2[2];
        ARK_CHECK(near_f(obs.arctap_mat[12] + 0.0f, expected_x, 1e-2f));
        ARK_CHECK(near_f(obs.arctap_mat[13] + 550.0f, expected_y, 1e-2f));
        ARK_CHECK(near_f(obs.arctap_mat[14] + (-200.0f), expected_z, 1e-2f));

        // A zero-duration carrier omits the native node translation. The
        // model offset must be cancelled in the child's own axes after a
        // negative scale, not through the already-transformed parent.
        SyntheticNodeBuf tap_mesh;
        tap_mesh.init_default(b);
        void* mesh_ptr = tap_mesh.ptr();
        std::memcpy(render_arctap.bytes.data() + gl.render_arctap_model_offset, &mesh_ptr, sizeof(mesh_ptr));
        std::memcpy(logic_arctap.bytes.data() + gl.logic_arctap_parent_arc_offset, &la_ptr, sizeof(la_ptr));
        bindings::LogicArcTapNoteView(lat_ptr, b).set_world_pos({NAN, NAN, NAN});
        bindings::CocosNodeView(render_arctap.ptr(), b).set_position_3d_or_field({0, 0, -200});
        bindings::CocosNodeView(mesh_ptr, b).set_position_3d_or_field({212, 5, -60});
        st.flags |= ARK_NOTE_GROUP_STATE_INDIVIDUAL;
        st.individual[0] = -1.0f;
        st.individual[5] = 0.5f;
        ARK_CHECK(svc.set_group_render_state(ctx, sid, 1u, &st) == ARK_NOTE_GROUP_OK);
        auto mesh_obs = obs;
        mesh_obs.arctap_visited = false;
        svc.on_track_layer_visit_begin(&track, 0x04u);
        svc.handle_render_note_visit(StockNoteKind::Arc, render_arc.ptr(), &mesh_obs, id, 0u, 0x04u, parent_arc_orig);
        svc.on_track_layer_visit_end(&track);
        ARK_CHECK(mesh_obs.arctap_visited);
        ARK_CHECK(near_f(mesh_obs.arctap_mat[12] - 212, expected_x, 1e-2f));
        ARK_CHECK(near_f(mesh_obs.arctap_mat[13] + 2.5f, expected_y, 1e-2f));
        ARK_CHECK(near_f(mesh_obs.arctap_mat[14] - 260, expected_z, 1e-2f));
        st.flags &= ~ARK_NOTE_GROUP_STATE_INDIVIDUAL;
        identity_mat16(st.individual);
        mesh_ptr = nullptr;
        std::memcpy(render_arctap.bytes.data() + gl.render_arctap_model_offset, &mesh_ptr, sizeof(mesh_ptr));
        bindings::CocosNodeView(render_arctap.ptr(), b).set_position_3d_or_field({0, 550, -200});

        // Un-sheared ArcHead tip MUST sit at exact rigid offset (+50, -15, +60) from base (NO bowtie inversion!)
        ARK_CHECK(near_f(obs.tip_after_skew[0] - obs.base_after_skew[0], 50.0f, 1e-2f));
        ARK_CHECK(near_f(obs.tip_after_skew[1] - obs.base_after_skew[1], -15.0f, 1e-2f));
        ARK_CHECK(near_f(obs.tip_after_skew[2] - obs.base_after_skew[2], 60.0f, 1e-2f));

        // Post-visit quad MUST be bit-for-bit restored!
        QuadV post_q[4]{};
        std::memcpy(post_q, bindings::CocosSpriteView(left_head.ptr(), b).quad_ptr(), sizeof(post_q));
        ARK_CHECK(std::memcmp(post_q, orig_q, sizeof(orig_q)) == 0);

        // At singular kz == 0 (drop_rate = 0.0), ArcHead MUST be temporarily hidden (no div-by-zero) and restored!
        st.drop_rate = 0.0f;
        ARK_CHECK(svc.set_group_render_state(ctx, sid, 1u, &st) == ARK_NOTE_GROUP_OK);
        static bool s_head_vis_during_zero = true;
        auto check_zero_seg = +[](void* self, void* ud, const float*, uint32_t, uint16_t) {
            const auto* o = static_cast<const Obs*>(ud);
            s_head_vis_during_zero = bindings::ArcMeshSegmentView(self, *o->b).left_head().visible_field();
        };
        static auto s_check_zero_seg = check_zero_seg;
        auto parent_zero_orig = +[](void*, void* ud, const float* m, uint32_t flags, uint16_t mask) {
            auto* o = static_cast<Obs*>(ud);
            o->svc->handle_arc_segment_visit(o->arc_seg, ud, m, flags, mask, s_check_zero_seg);
        };
        svc.on_track_layer_visit_begin(&track, 0x04u);
        svc.handle_render_note_visit(StockNoteKind::Arc, render_arc.ptr(), &obs, id, 0u, 0x04u, parent_zero_orig);
        svc.on_track_layer_visit_end(&track);
        ARK_CHECK(!s_head_vis_during_zero);
        ARK_CHECK(bindings::CocosNodeView(left_head.ptr(), b).visible_field());
    }

    // 2. Detached ArcCap sync across TrackLayer::visit & 100% restoration on visit_end
    //    AND displaced LogicArcNote replay in visit_displaced_notes!
    {
        SyntheticLogicNoteBuf logic_arc;
        SyntheticNodeBuf render_arc, cap_node;
        render_arc.init_default(b);
        cap_node.init_default(b);
        std::array<void*, 180> arc_slots{};
        NotePipelineVTables types{};
        types.logic_arc = reinterpret_cast<uintptr_t>(&logic_arc_vt);
        types.render_arc = reinterpret_cast<uintptr_t>(arc_slots.data());

        const bindings::LogicNoteView nv(logic_arc.ptr(), b);
        const bindings::RenderNoteView rv(render_arc.ptr(), b);
        const bindings::CocosNodeView cv(cap_node.ptr(), b);
        nv.set_vtable_ptr(types.logic_arc);
        rv.set_vtable_ptr(types.render_arc);
        nv.set_timing_group_idx(1);
        nv.set_render_note(render_arc.ptr());
        nv.set_timing_event(&timing);
        nv.set_start_time_ms(500);
        nv.set_end_time_ms(2000);
        nv.set_progress_z(-14000);
        nv.set_end_progress_z(-16000);
        using bindings::detail::write_mem;
        write_mem<void*>(logic_arc.ptr(), gl.logic_note_start_pos_offset, &position);
        write_mem<std::array<int32_t, 2>>(logic_arc.ptr(), gl.logic_note_initial_z_offset, {-12000, -14000});
        write_mem<void*>(render_arc.ptr(), gl.render_note_logic_note_offset, logic_arc.ptr());
        write_mem<void*>(render_arc.ptr(), gl.render_arc_cap_sprite_offset, cap_node.ptr());
        cv.set_position_3d_or_field({100.0f, 300.0f, 0.0f});
        cv.set_scale_x_or_field(1.0f); cv.set_scale_y_or_field(1.0f); cv.set_scale_z_or_field(1.0f);
        cv.set_rotation_3d_or_field({0.0f, 0.0f, 0.0f});
        int fake_orig_sh = 1, fake_clip_sh = 2;
        cv.set_gl_program_state(&fake_orig_sh);
        svc.set_depth_clip_program_state_for_test(&fake_clip_sh);
        const float clip_plane[4]{0.0f, 0.0f, 1.0f, 10000.0f};
        ARK_CHECK(svc.set_note_depth_clip(ctx, sid, ARK_NOTE_DEPTH_CLIP_ARC_CAP, clip_plane) == ARK_NOTE_GROUP_OK);

        void* all_notes[] = {logic_arc.ptr()};
        void* timings[] = {&timing, &timing};
        write_mem<void*>(scene.data(), gl.game_scene_track_layer_offset, &track);
        write_mem<void*>(scene.data(), gl.game_scene_game_model_offset, game.data());
        write_mem<void*>(game.data(), gl.game_logic_chart_offset, chart.data());
        write_mem<void*>(game.data(), gl.game_timeline_offset, timeline.data());
        write_mem<void**>(chart.data(), gl.logic_chart_all_notes_begin_offset, all_notes);
        write_mem<void**>(chart.data(), gl.logic_chart_all_notes_end_offset, all_notes + 1);
        write_mem<void**>(chart.data(), gl.logic_chart_timing_vecs_begin_offset, timings);
        write_mem<void**>(chart.data(), gl.logic_chart_timing_vecs_end_offset, timings + 2);
        bindings::GameTimelineView(timeline.data(), b).set_raw_audio_ms(1000);

        ArkNoteGroupRenderState st{};
        st.struct_size = sizeof(st);
        ARK_CHECK(build_cocos_notegroup_matrix(2.0, 1.5, 0.5, 0.0, 0.0, 0.0, 2.0, 2.0, 2.0, nullptr, st.matrix));
        identity_mat16(st.individual);
        st.color[0] = 0.5f; st.color[1] = 0.25f; st.color[2] = 1.0f; st.color[3] = 0.5f;
        st.visible = 1u;
        st.drop_rate = 0.5f;
        st.flags = ARK_NOTE_GROUP_STATE_MATRIX | ARK_NOTE_GROUP_STATE_COLOR | ARK_NOTE_GROUP_STATE_DROPRATE;
        ARK_CHECK(svc.set_group_render_state(ctx, sid, 1u, &st) == ARK_NOTE_GROUP_OK);

        static int s_arc_replays = 0;
        s_arc_replays = 0;
        arc_slots[gl.render_note_update_slot] = reinterpret_cast<void*>(+[](void*, int32_t) {});
        arc_slots[gl.track_layer_visit_slot] = reinterpret_cast<void*>(+[](void*, void*, const float*, uint32_t, uint16_t) {
            ++s_arc_replays;
        });

        float id[16];
        identity_mat16(id);
        int fake_renderer = 1;
        svc.on_track_layer_visit_begin(&track, 0x04u);
        svc.sync_arc_caps_begin(&track, types);
        // Active ArcCap MUST be transformed by GroupMatrix (scale 2 + translate (-200, 150, 50)), tinted, & depth-clipped!
        ARK_CHECK(near_f(cv.position_field().x, 100.0f * 2.0f - 200.0f, 1e-2f));
        ARK_CHECK(near_f(cv.position_field().y, 300.0f * 2.0f + 150.0f, 1e-2f));
        ARK_CHECK(near_f(cv.position_z_field(), 50.0f, 1e-2f));
        ARK_CHECK(near_f(cv.scale_x(), 2.0f, 1e-3f) && near_f(cv.scale_y(), 2.0f, 1e-3f));
        ARK_CHECK(cv.displayed_opacity_field() == 128u);
        ARK_CHECK(cv.gl_program_state() == &fake_clip_sh);

        // Displaced LogicArcNote (raw z=-12000, visual -12000*1.0 + 50... wait: depth_mult=2*0.5=1.0 -> adjust dr=0.25)
        svc.visit_displaced_notes(&track, &fake_renderer, id, 0u, 0x04u, types,
                                  +[](const void*, int32_t, int32_t) { return 2000.0f; });
        svc.on_track_layer_visit_end(&track);

        // Post-visit: ArcCap MUST be 100% restored to original state!
        ARK_CHECK(near_f(cv.position_field().x, 100.0f, 1e-2f));
        ARK_CHECK(near_f(cv.position_field().y, 300.0f, 1e-2f));
        ARK_CHECK(near_f(cv.position_z_field(), 0.0f, 1e-2f));
        ARK_CHECK(near_f(cv.scale_x(), 1.0f, 1e-3f));
        ARK_CHECK(cv.displayed_opacity_field() == 255u);
        ARK_CHECK(cv.gl_program_state() == &fake_orig_sh);

        // Slowed LogicArcNote (depth_multiplier = 0.5 -> visual z = -7000) MUST be replayed by visit_displaced_notes!
        identity_mat16(st.matrix);
        st.flags = ARK_NOTE_GROUP_STATE_DROPRATE;
        st.drop_rate = 0.5f;
        ARK_CHECK(svc.set_group_render_state(ctx, sid, 1u, &st) == ARK_NOTE_GROUP_OK);
        s_arc_replays = 0;
        svc.on_track_layer_visit_begin(&track, 0x04u);
        svc.visit_displaced_notes(&track, &fake_renderer, id, 0u, 0x04u, types,
                                  +[](const void*, int32_t, int32_t) { return 2000.0f; });
        svc.on_track_layer_visit_end(&track);
        ARK_CHECK(s_arc_replays == 1);
    }

    // 3. Lua compiler DropRate default MUST be CtxDropRate (150.0), NOT 0.0f!
    {
        const std::string tmp_dir = "build/test_tmp_p2_droprate_default";
        std::error_code ec;
        std::filesystem::remove_all(tmp_dir, ec);
        std::filesystem::create_directories(tmp_dir, ec);
        {
            std::ofstream ofs(tmp_dir + "/init.lua", std::ios::binary);
            ofs << "local ng = Scene.getNoteGroup(1)\n"
                   "ng.dropRate = ng.dropRate * 1.0\n";
        }
        ScLuaCompileOptions opts{};
        opts.scenecontrol_dir = tmp_dir;
        auto res = ScenecontrolLuaCompiler::compile(opts);
        std::filesystem::remove_all(tmp_dir, ec);
        ARK_CHECK(res.ok);

        ScContext sc_ctx{};
        sc_ctx.timing = 0.0;
        sc_ctx.drop_rate = 150.0;
        ARK_CHECK(res.graph.sample(sc_ctx));
        ScNoteGroupAdapter adapter;
        adapter.bind_host_api(ctx, &svc.api_table());
        adapter.prepare(nullptr, &res.graph, 2u, false);
        ARK_CHECK(adapter.sample_and_push(&res.graph, true, false, 150.0f) == ARK_NOTE_GROUP_OK);
        const auto* g1 = svc.inspect_group_state(1u);
        ARK_CHECK(g1 != nullptr);
        ARK_CHECK(near_f(g1->drop_rate, 1.0f, 1e-3f)); // 150 / 150 == 1.0 (NOT 0.0!)
        adapter.end_session();
    }
}

void test_p2_opacity_preservation_no_double_tint_and_arccap_container_hook() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol_ext;

    auto layout = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    layout->verified_layout = true;
    layout->profile_id = "android-arm64-bddf7389";
    layout->gameplay.render_arc_cap_sprite_offset = 720;
    layout->gameplay.track_layer_arc_caps_container_offset = 840;
    layout->gameplay.arc_segment_left_head_offset = 736;
    layout->gameplay.arc_segment_right_head_offset = 744;
    const auto& b = *layout;
    const auto& gl = b.gameplay;

    TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    alignas(16) std::array<uint8_t, 0x800> scene{}, track{}, game{}, chart{}, timeline{};
    isolator.begin_gameplay_session("test_p2_opacity_and_cap_hook", scene.data());
    isolator.bind_result_run(scene.data(), 700u, 7u, 2, 1u);

    NoteGroupRenderServiceConfig cfg{};
    cfg.isolator = &isolator;
    NoteGroupRenderService svc(cfg);
    svc.set_bindings(layout);
    svc.set_active_run_context(scene.data(), 700u);

    DummyModCtx dummy{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy);
    uint64_t sid = 0;
    ARK_CHECK(svc.begin_group_session(ctx, 4u, &sid) == ARK_NOTE_GROUP_OK);

    // Build a realistic Cocos2d-x cascade vtable for test nodes:
    // updateDisplayedOpacity / updateDisplayedColor compute _displayed = _real * parent / 255
    // and propagate to registered child pointers without mutating child _realOpacity/_realColor.
    struct CascadeMeta {
        std::vector<void*> children;
        uint8_t last_quad_opacity = 255;
        bindings::RawColor3B last_quad_color{255, 255, 255};
    };
    static std::unordered_map<void*, CascadeMeta>* s_meta = nullptr;
    static const bindings::ResolvedBindings* s_b = nullptr;
    std::unordered_map<void*, CascadeMeta> meta_map;
    s_meta = &meta_map;
    s_b = &b;

    static void (*s_update_disp_op)(void*, uint8_t) = [](void* self, uint8_t parent_op) {
        const bindings::CocosNodeView nv(self, *s_b);
        const uint8_t disp = static_cast<uint8_t>(
            (static_cast<uint32_t>(nv.real_opacity_field()) * parent_op) / 255u);
        nv.set_displayed_opacity_field(disp);
        auto it = s_meta->find(self);
        if (it != s_meta->end()) {
            it->second.last_quad_opacity = disp;
            if (nv.cascade_opacity_field()) {
                for (void* ch : it->second.children) s_update_disp_op(ch, disp);
            }
        }
    };
    static void (*s_update_disp_col)(void*, const bindings::RawColor3B&) =
        [](void* self, const bindings::RawColor3B& parent_col) {
            const bindings::CocosNodeView nv(self, *s_b);
            const auto real = nv.real_color_field();
            const bindings::RawColor3B disp{
                static_cast<uint8_t>((static_cast<uint32_t>(real.r) * parent_col.r) / 255u),
                static_cast<uint8_t>((static_cast<uint32_t>(real.g) * parent_col.g) / 255u),
                static_cast<uint8_t>((static_cast<uint32_t>(real.b) * parent_col.b) / 255u),
            };
            nv.set_displayed_color_field(disp);
            auto it = s_meta->find(self);
            if (it != s_meta->end()) {
                it->second.last_quad_color = disp;
                if (nv.cascade_color_field()) {
                    for (void* ch : it->second.children) s_update_disp_col(ch, disp);
                }
            }
        };

    std::array<void*, 182> cascade_vt_storage{};
    void** cascade_vt = cascade_vt_storage.data() + 2;
    cascade_vt[b.cocos_node.update_displayed_opacity_slot] = reinterpret_cast<void*>(s_update_disp_op);
    cascade_vt[b.cocos_node.update_displayed_color_slot] = reinterpret_cast<void*>(s_update_disp_col);

    auto init_cascade_node = [&](SyntheticNodeBuf& buf, bool casc_op, bool casc_col, uint8_t real_op, uint8_t disp_op) {
        buf.init_default(b);
        const bindings::CocosNodeView nv(buf.ptr(), b);
        nv.set_vtable_ptr(reinterpret_cast<uintptr_t>(cascade_vt));
        nv.set_real_opacity_field(real_op);
        nv.set_displayed_opacity_field(disp_op);
        nv.set_real_color_field({255, 255, 255});
        nv.set_displayed_color_field({255, 255, 255});
        bindings::detail::write_mem<uint8_t>(buf.ptr(), b.cocos_node.cascade_opacity_offset, casc_op ? 1u : 0u);
        bindings::detail::write_mem<uint8_t>(buf.ptr(), b.cocos_node.cascade_color_offset, casc_col ? 1u : 0u);
        meta_map[buf.ptr()] = CascadeMeta{};
    };

    // 1. WORLDINVADER regression: ArcPalette alpha (0xD9 = 217) on solid arc whose ArcMeshSegment
    //    cascades opacity=75 to left_face/right_face/left_head/right_head. Over 20 frames,
    //    _realOpacity MUST stay 255 and rendered quad alpha MUST stay round(75 * 217/255) = 64 (zero decay!).
    //    Also verify left_head/right_head receive depth-clip shader under ARK_NOTE_DEPTH_CLIP_ARC!
    {
        const ArkArcColorEntry pal{0, 0x0CD4D4D9u, 0x0CD4D4D9u,
                                   ARK_ARC_COLOR_FLAG_HAS_HIGH | ARK_ARC_COLOR_FLAG_HAS_LOW | ARK_ARC_COLOR_FLAG_HAS_ALPHA};
        ARK_CHECK(svc.set_arc_palette(ctx, sid, &pal, 1u) == ARK_NOTE_GROUP_OK);
        int orig_sh = 11, clip_sh = 22;
        svc.set_depth_clip_program_state_for_test(&clip_sh);
        const float plane[4]{0.0f, 0.0f, 1.0f, 10000.0f};
        ARK_CHECK(svc.set_note_depth_clip(ctx, sid, ARK_NOTE_DEPTH_CLIP_ARC, plane) == ARK_NOTE_GROUP_OK);

        SyntheticColorStateBuf cs;
        bindings::LogicColorView(cs.ptr(), b).set_color_id(0);
        svc.record_arc_color_state(cs.ptr(), 0);
        SyntheticLogicNoteBuf logic_arc;
        bindings::LogicNoteView(logic_arc.ptr(), b).set_timing_group_idx(0);
        void* cs_ptr = cs.ptr();
        std::memcpy(logic_arc.bytes.data() + gl.logic_arc_color_state_offset, &cs_ptr, sizeof(cs_ptr));

        SyntheticNodeBuf seg, lface, rface, lhead, rhead;
        init_cascade_node(seg, true, true, 75, 75);
        init_cascade_node(lface, false, false, 255, 75);
        init_cascade_node(rface, false, false, 255, 75);
        init_cascade_node(lhead, false, false, 255, 75);
        init_cascade_node(rhead, false, false, 255, 75);
        bindings::CocosNodeView(lface.ptr(), b).set_gl_program_state(&orig_sh);
        bindings::CocosNodeView(rface.ptr(), b).set_gl_program_state(&orig_sh);
        bindings::CocosNodeView(lhead.ptr(), b).set_gl_program_state(&orig_sh);
        bindings::CocosNodeView(rhead.ptr(), b).set_gl_program_state(&orig_sh);
        using bindings::detail::write_mem;
        write_mem<void*>(seg.ptr(), gl.arc_segment_left_face_offset, lface.ptr());
        write_mem<void*>(seg.ptr(), gl.arc_segment_right_face_offset, rface.ptr());
        write_mem<void*>(seg.ptr(), gl.arc_segment_left_head_offset, lhead.ptr());
        write_mem<void*>(seg.ptr(), gl.arc_segment_right_head_offset, rhead.ptr());
        write_mem<void*>(seg.ptr(), gl.arc_segment_logic_note_offset, logic_arc.ptr());

        struct Obs { uint8_t face_op = 0; void* lh_sh = nullptr; void* rh_sh = nullptr; };
        static Obs s_obs{};
        float id[16];
        identity_mat16(id);
        for (int frame = 0; frame < 20; ++frame) {
            // Simulate RenderArcNote::update cascading segment opacity=75 onto faces before visit
            s_update_disp_op(lface.ptr(), 75);
            s_update_disp_op(rface.ptr(), 75);
            s_update_disp_op(lhead.ptr(), 75);
            s_update_disp_op(rhead.ptr(), 75);
            s_obs = {};
            svc.on_track_layer_visit_begin(track.data(), 0x04u);
            svc.handle_arc_segment_visit(
                seg.ptr(), nullptr, id, 0u, 0x04u,
                +[](void* self, void*, const float*, uint32_t, uint16_t) {
                    const bindings::ArcMeshSegmentView sv(self, *s_b);
                    s_obs.face_op = (*s_meta)[sv.left_face().raw()].last_quad_opacity;
                    s_obs.lh_sh = sv.left_head().gl_program_state();
                    s_obs.rh_sh = sv.right_head().gl_program_state();
                });
            svc.on_track_layer_visit_end(track.data());
            ARK_CHECK(s_obs.face_op == 64u);
            ARK_CHECK(s_obs.lh_sh == &clip_sh && s_obs.rh_sh == &clip_sh);
            ARK_CHECK(bindings::CocosNodeView(lface.ptr(), b).real_opacity_field() == 255u);
            ARK_CHECK(bindings::CocosNodeView(lface.ptr(), b).displayed_opacity_field() == 75u);
            ARK_CHECK(bindings::CocosNodeView(lhead.ptr(), b).gl_program_state() == &orig_sh);
        }
        ARK_CHECK(svc.set_arc_palette(ctx, sid, nullptr, 0u) == ARK_NOTE_GROUP_OK);
        ARK_CHECK(svc.set_note_depth_clip(ctx, sid, ARK_NOTE_DEPTH_CLIP_NONE, nullptr) == ARK_NOTE_GROUP_OK);
    }

    // 2. grode / zundaisuke regression: cascaded RenderArcNote -> arc_body -> ArcMeshSegment -> left_face
    //    under group color (64, 255, 255, 128) MUST apply tint ONCE (not squared/cubed!) and preserve
    //    _realOpacity == 255 & _realColor == (255,255,255) across 10 frames!
    {
        ArkNoteGroupRenderState st{};
        st.struct_size = sizeof(st);
        st.flags = ARK_NOTE_GROUP_STATE_COLOR | ARK_NOTE_GROUP_STATE_VISIBILITY;
        st.visible = 1u;
        st.color[0] = 64.0f / 255.0f;
        st.color[1] = 1.0f;
        st.color[2] = 1.0f;
        st.color[3] = 0.5f;
        ARK_CHECK(svc.set_group_render_state(ctx, sid, 1u, &st) == ARK_NOTE_GROUP_OK);

        SyntheticLogicNoteBuf logic_arc;
        bindings::LogicNoteView(logic_arc.ptr(), b).set_timing_group_idx(1);
        SyntheticNodeBuf render_arc, arc_body, seg, lface;
        init_cascade_node(render_arc, true, true, 255, 255);
        init_cascade_node(arc_body, true, true, 255, 255);
        init_cascade_node(seg, true, true, 122, 122);
        init_cascade_node(lface, false, false, 255, 122);
        meta_map[render_arc.ptr()].children = {arc_body.ptr()};
        meta_map[arc_body.ptr()].children = {seg.ptr()};
        meta_map[seg.ptr()].children = {lface.ptr()};

        using bindings::detail::write_mem;
        write_mem<void*>(render_arc.ptr(), gl.render_note_logic_note_offset, logic_arc.ptr());
        write_mem<void*>(render_arc.ptr(), gl.render_arc_body_node_offset, arc_body.ptr());
        write_mem<void*>(seg.ptr(), gl.arc_segment_left_face_offset, lface.ptr());
        write_mem<void*>(seg.ptr(), gl.arc_segment_logic_note_offset, logic_arc.ptr());

        struct CascObs { uint8_t r = 0, g = 0, bl = 0, a = 0; };
        static CascObs s_cobs{};
        static void* s_seg_ptr = nullptr;
        static NoteGroupRenderService* s_svc_ptr = nullptr;
        s_seg_ptr = seg.ptr();
        s_svc_ptr = &svc;

        float id[16];
        identity_mat16(id);
        for (int frame = 0; frame < 10; ++frame) {
            s_cobs = {};
            svc.on_track_layer_visit_begin(track.data(), 0x04u);
            svc.handle_render_note_visit(
                StockNoteKind::Arc, render_arc.ptr(), nullptr, id, 0u, 0x04u,
                +[](void*, void* r, const float* m, uint32_t f, uint16_t cm) {
                    s_svc_ptr->handle_arc_segment_visit(
                        s_seg_ptr, r, m, f, cm,
                        +[](void* self, void*, const float*, uint32_t, uint16_t) {
                            const bindings::ArcMeshSegmentView sv(self, *s_b);
                            const auto& cm_meta = (*s_meta)[sv.left_face().raw()];
                            s_cobs.r = cm_meta.last_quad_color.r;
                            s_cobs.g = cm_meta.last_quad_color.g;
                            s_cobs.bl = cm_meta.last_quad_color.b;
                            s_cobs.a = cm_meta.last_quad_opacity;
                        });
                });
            svc.on_track_layer_visit_end(track.data());
            // Exact single-applied tint: r=64 (NOT 16 or 4!), a=round(122*128/255)=61 (NOT 30 or 15!)
            ARK_CHECK(s_cobs.r == 64u && s_cobs.g == 255u && s_cobs.bl == 255u);
            ARK_CHECK(s_cobs.a >= 60u && s_cobs.a <= 62u);
            ARK_CHECK(bindings::CocosNodeView(lface.ptr(), b).real_opacity_field() == 255u);
            ARK_CHECK(bindings::CocosNodeView(lface.ptr(), b).displayed_opacity_field() == 122u);
            ARK_CHECK(bindings::CocosNodeView(lface.ptr(), b).real_color_field().r == 255u);
        }
    }

    // Deferred drawing must see the tinted, premultiplied vertices, even after
    // the inline quad and its owning node have been restored.
    {
        using bindings::detail::write_mem;
        SyntheticLogicNoteBuf trace;
        bindings::LogicNoteView(trace.ptr(), b).set_timing_group_idx(1);
        write_mem<uint8_t>(trace.ptr(), gl.logic_arc_void_type_offset, 1);
        SyntheticNodeBuf seg, face;
        seg.init_default(b);
        face.init_default(b);
        write_mem<void*>(seg.ptr(), gl.arc_segment_logic_note_offset, trace.ptr());
        write_mem<void*>(seg.ptr(), gl.arc_segment_left_face_offset, face.ptr());
        const bindings::CocosSpriteView sprite(face.ptr(), b);
        sprite.set_real_color_field({145, 120, 170});
        sprite.set_displayed_color_field({145, 120, 170});
        sprite.set_triangle_vertices(sprite.quad_ptr());
        write_mem<int32_t>(face.ptr(), b.cocos_sprite.triangles_offset + 2 * sizeof(void*), 4);
        write_mem<uint8_t>(face.ptr(), b.cocos_sprite.opacity_modify_rgb_offset, 1);
        bindings::RawSpriteQuad quad{};
        for (auto& v : quad) v = {0, 0, 0, 72, 60, 85, 128, 0, 1};
        std::memcpy(sprite.quad_ptr(), quad.data(), sizeof(quad));
        static const bindings::RawQuadVert* pending;
        pending = nullptr;
        float id[16];
        identity_mat16(id);
        svc.on_track_layer_visit_begin(track.data(), 0x04u);
        svc.handle_arc_segment_visit(seg.ptr(), nullptr, id, 0u, 0x04u,
            +[](void* s, void*, const float*, uint32_t, uint16_t) {
                const auto child = bindings::ArcMeshSegmentView(s, *s_b).left_face();
                pending = bindings::detail::read_mem<const bindings::RawQuadVert*>(
                    child.raw(), s_b->cocos_sprite.triangles_offset);
            });
        svc.on_track_layer_visit_end(track.data());
        ARK_CHECK(sprite.uses_inline_quad() && pending && pending != sprite.quad_ptr());
        ARK_CHECK(std::memcmp(sprite.quad_ptr(), quad.data(), sizeof(quad)) == 0);
        ARK_CHECK(pending[0].r == 32 && pending[0].g == 128 && pending[0].b == 128);
        ARK_CHECK(pending[3].a == 128 && pending[3].v == 1.0f);
    }

    // Side overrides borrow all meshes of the correct model, then restore the
    // original. Two notes drawn in the same pass need distinct commands.
    {
        using bindings::detail::write_mem;
        SyntheticLogicNoteBuf logic;
        bindings::LogicNoteView(logic.ptr(), b).set_timing_group_idx(0);
        SyntheticNodeBuf render, model;
        render.init_default(b);
        model.init_default(b);
        write_mem<void*>(render.ptr(), gl.render_note_logic_note_offset, logic.ptr());
        write_mem<void*>(render.ptr(), gl.render_arctap_model_offset, model.ptr());
        const auto vt = reinterpret_cast<uintptr_t>(cascade_vt);
        const bindings::CocosSprite3DView stock(model.ptr(), b);
        stock.set_vtable_ptr(vt);
        void* original[] = {logic.ptr()};
        stock.set_meshes({original, original + 1, original + 1});
        std::array<std::array<void*, 2>, 4> meshes{};
        std::vector<std::string> files;
        NoteDepthClipBackend backend{};
        backend.retain_note_model = [&](std::string_view path) -> std::shared_ptr<void> {
            auto donor = std::make_shared<SyntheticNodeBuf>();
            auto& set = meshes.at(files.size());
            files.emplace_back(path);
            const bindings::CocosSprite3DView v(donor->ptr(), b);
            v.set_vtable_ptr(vt);
            v.set_meshes({set.data(), set.data()+2, set.data()+2});
            return donor;
        };
        svc.bind_depth_clip_backend(std::move(backend));
        float id[16];
        identity_mat16(id);
        ArkNoteGroupRenderState st{};
        st.struct_size = sizeof(st);
        st.flags = ARK_NOTE_GROUP_STATE_STATIC_FLAGS;
        for (int pass = 0; pass < 2; ++pass) {
            svc.on_track_layer_visit_begin(track.data(), 0x04u);
            for (int k = 0; k < 4; ++k) {
                st.static_flags = k < 2 ? ARK_NOTE_GROUP_STATIC_CONFLICT : ARK_NOTE_GROUP_STATIC_LIGHT;
                ARK_CHECK(svc.set_group_render_state(ctx, sid, 0, &st) == ARK_NOTE_GROUP_OK);
                write_mem<uint8_t>(render.ptr(), gl.render_arctap_sfx_offset, k >= 2);
                void** drawn = nullptr;
                svc.handle_render_note_visit(StockNoteKind::ArcTap, render.ptr(), &drawn, id, 0, 4,
                    +[](void* self, void* result, const float*, uint32_t, uint16_t) {
                        const auto model = bindings::RenderNoteView(self, *s_b).arctap_model();
                        *static_cast<void***>(result) = model.meshes().begin;
                    });
                ARK_CHECK(drawn == meshes[k].data());
                ARK_CHECK(stock.meshes().begin == original);
            }
            svc.on_track_layer_visit_end(track.data());
        }
        ARK_CHECK(files.size() == 4 && files[0] == "models/tap_d.obj" && files[2] == "models/sfx_l.obj");
        svc.bind_depth_clip_backend({});
    }

    // 3. ArcCap visit hook on TrackLayer::arc_caps_container:
    //    Runs AFTER TrackLayer::prepare_render() and BEFORE arc_caps_container draws!
    {
        int logic_arc_vt = 0, render_arc_vt = 0;
        NotePipelineVTables types{};
        types.logic_arc = reinterpret_cast<uintptr_t>(&logic_arc_vt);
        types.render_arc = reinterpret_cast<uintptr_t>(&render_arc_vt);

        SyntheticNodeBuf caps_container;
        caps_container.init_default(b);
        std::array<void*, 182> caps_vt_storage{};
        void** caps_orig_vt = caps_vt_storage.data() + 2;

        struct CapHookObs {
            int calls = 0;
            bool hidden_group_vis = true;
            bool void_trace_vis = true;
            float active_x = 0.0f;
            uint8_t active_op = 255;
        };
        static CapHookObs s_cap_obs{};
        static void* s_cap_hidden = nullptr;
        static void* s_cap_void = nullptr;
        static void* s_cap_active = nullptr;
        caps_orig_vt[b.cocos_node.visit_slot] = reinterpret_cast<void*>(
            +[](void*, void*, const float*, uint32_t, uint16_t) {
                ++s_cap_obs.calls;
                s_cap_obs.hidden_group_vis = bindings::CocosNodeView(s_cap_hidden, *s_b).visible_field();
                s_cap_obs.void_trace_vis = bindings::CocosNodeView(s_cap_void, *s_b).visible_field();
                s_cap_obs.active_x = bindings::CocosNodeView(s_cap_active, *s_b).position_field().x;
                s_cap_obs.active_op = (*s_meta)[s_cap_active].last_quad_opacity;
            });
        bindings::CocosNodeView(caps_container.ptr(), b).set_vtable_ptr(reinterpret_cast<uintptr_t>(caps_orig_vt));

        SyntheticLogicNoteBuf la_hidden, la_void, la_active;
        SyntheticNodeBuf ra_hidden, ra_void, ra_active;
        SyntheticNodeBuf cap_hidden, cap_void, cap_active;
        auto setup_arc = [&](SyntheticLogicNoteBuf& la, SyntheticNodeBuf& ra, SyntheticNodeBuf& cap,
                             int32_t gid, uint8_t void_type) {
            ra.init_default(b);
            init_cascade_node(cap, false, false, 255, 200);
            const bindings::LogicNoteView nv(la.ptr(), b);
            const bindings::RenderNoteView rv(ra.ptr(), b);
            nv.set_vtable_ptr(types.logic_arc);
            rv.set_vtable_ptr(types.render_arc);
            nv.set_timing_group_idx(gid);
            nv.set_render_note(ra.ptr());
            nv.set_start_time_ms(500);
            nv.set_end_time_ms(2000);
            bindings::detail::write_mem<uint8_t>(la.ptr(), gl.logic_arc_void_type_offset, void_type);
            bindings::detail::write_mem<void*>(ra.ptr(), gl.render_note_logic_note_offset, la.ptr());
            bindings::detail::write_mem<void*>(ra.ptr(), gl.render_arc_cap_sprite_offset, cap.ptr());
        };
        setup_arc(la_hidden, ra_hidden, cap_hidden, 2, 0);
        setup_arc(la_void, ra_void, cap_void, 3, 1);
        setup_arc(la_active, ra_active, cap_active, 3, 0);
        s_cap_hidden = cap_hidden.ptr();
        s_cap_void = cap_void.ptr();
        s_cap_active = cap_active.ptr();

        // Group 2: groupalpha=0 (hidden!); Group 3: translate +2 Unity X (-200 Cocos X), alpha=0.5
        ArkNoteGroupRenderState st2{};
        st2.struct_size = sizeof(st2);
        st2.flags = ARK_NOTE_GROUP_STATE_COLOR | ARK_NOTE_GROUP_STATE_VISIBILITY;
        st2.visible = 1u;
        st2.color[0] = st2.color[1] = st2.color[2] = 1.0f;
        st2.color[3] = 0.0f;
        ARK_CHECK(svc.set_group_render_state(ctx, sid, 2u, &st2) == ARK_NOTE_GROUP_OK);

        ArkNoteGroupRenderState st3{};
        st3.struct_size = sizeof(st3);
        st3.flags = ARK_NOTE_GROUP_STATE_MATRIX | ARK_NOTE_GROUP_STATE_COLOR | ARK_NOTE_GROUP_STATE_VISIBILITY;
        st3.visible = 1u;
        ARK_CHECK(build_cocos_notegroup_matrix(2.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, nullptr, st3.matrix));
        identity_mat16(st3.individual);
        st3.color[0] = st3.color[1] = st3.color[2] = 1.0f;
        st3.color[3] = 0.5f;
        ARK_CHECK(svc.set_group_render_state(ctx, sid, 3u, &st3) == ARK_NOTE_GROUP_OK);

        void* all_notes[] = {la_hidden.ptr(), la_void.ptr(), la_active.ptr()};
        using bindings::detail::write_mem;
        write_mem<void*>(track.data(), gl.track_layer_arc_caps_container_offset, caps_container.ptr());
        write_mem<void*>(scene.data(), gl.game_scene_track_layer_offset, track.data());
        write_mem<void*>(scene.data(), gl.game_scene_game_model_offset, game.data());
        write_mem<void*>(game.data(), gl.game_logic_chart_offset, chart.data());
        write_mem<void*>(game.data(), gl.game_timeline_offset, timeline.data());
        write_mem<void**>(chart.data(), gl.logic_chart_all_notes_begin_offset, all_notes);
        write_mem<void**>(chart.data(), gl.logic_chart_all_notes_end_offset, all_notes + 3);
        bindings::GameTimelineView(timeline.data(), b).set_raw_audio_ms(1000);

        float id[16];
        identity_mat16(id);
        s_cap_obs = {};
        // Exact TrackLayer::visit sequence:
        // 1. on_track_layer_visit_begin + sync_arc_caps_begin installs shadow vtable on arc_caps_container
        svc.on_track_layer_visit_begin(track.data(), 0x04u);
        svc.sync_arc_caps_begin(track.data(), types);
        // 2. TrackLayer::prepare_render() sets ALL 3 caps visible and overwrites position!
        bindings::CocosNodeView(cap_hidden.ptr(), b).set_visible_field(true);
        bindings::CocosNodeView(cap_void.ptr(), b).set_visible_field(true);
        bindings::CocosNodeView(cap_active.ptr(), b).set_visible_field(true);
        bindings::CocosNodeView(cap_active.ptr(), b).set_position_3d_or_field({100.0f, 300.0f, 0.0f});
        // 3. TrackLayer::visit invokes arc_caps_container->visit(...) through its vtable!
        auto caps_visit = bindings::detail::vslot_fn<NoteGroupRenderService::VisitFn>(
            caps_container.ptr(), b.cocos_node.visit_slot);
        ARK_CHECK(caps_visit != nullptr);
        caps_visit(caps_container.ptr(), nullptr, id, 0u, 0x04u);
        svc.on_track_layer_visit_end(track.data());

        // Inside arc_caps_container::visit: hidden-group & void-trace caps are HIDDEN, active cap is transformed & tinted!
        ARK_CHECK(s_cap_obs.calls == 1);
        ARK_CHECK(!s_cap_obs.hidden_group_vis);
        ARK_CHECK(!s_cap_obs.void_trace_vis);
        ARK_CHECK(near_f(s_cap_obs.active_x, -100.0f, 1e-2f));
        ARK_CHECK(s_cap_obs.active_op == 100u);
        // After visit: active cap position & _realOpacity == 255 / _displayedOpacity == 200 restored cleanly!
        ARK_CHECK(near_f(bindings::CocosNodeView(cap_active.ptr(), b).position_field().x, 100.0f, 1e-2f));
        ARK_CHECK(bindings::CocosNodeView(cap_active.ptr(), b).real_opacity_field() == 255u);
        ARK_CHECK(bindings::CocosNodeView(cap_active.ptr(), b).displayed_opacity_field() == 200u);

        // Native update can re-enable the same trace without replacing the chart.
        svc.on_track_layer_visit_begin(track.data(), 0x04u);
        svc.sync_arc_caps_begin(track.data(), types);
        bindings::CocosNodeView(cap_void.ptr(), b).set_visible_field(true);
        caps_visit(caps_container.ptr(), nullptr, id, 0u, 0x04u);
        svc.on_track_layer_visit_end(track.data());
        ARK_CHECK(s_cap_obs.calls == 2 && !s_cap_obs.void_trace_vis);
        ARK_CHECK(!bindings::CocosNodeView(cap_void.ptr(), b).visible_field());

        // Scene exit MUST restore arc_caps_container's original vtable pointer!
        svc.on_scene_exit(scene.data());
        ARK_CHECK(*reinterpret_cast<void***>(caps_container.ptr()) == caps_orig_vt);
    }

    s_meta = nullptr;
    s_b = nullptr;
}

void test_p2_void_trace_scalez_score_save_retry_uaf_and_asmrz_perf() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol_ext;

    const auto bindings_ptr = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    const auto& b = *bindings_ptr;
    const auto& gl = b.gameplay;

    // -------------------------------------------------------------------------
    // 1. Plain gray void traces (void_type != 0) MUST NOT inherit red/blue ArcPalette RGB,
    //    while solid arcs (void_type == 0) with the same color_state still resolve exact RGB.
    // -------------------------------------------------------------------------
    {
        TestOnlineSyncIsolator isolator;
        isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        int fake_scene = 61;
        isolator.begin_gameplay_session("test_void_trace", &fake_scene);
        isolator.bind_result_run(&fake_scene, 610u, 61u, 2, 1u);

        NoteGroupRenderServiceConfig ncfg{};
        ncfg.isolator = &isolator;
        NoteGroupRenderService ngr(ncfg);
        ngr.set_bindings(bindings_ptr);
        ngr.set_active_run_context(&fake_scene, 610u);

        DummyModCtx dummy{};
        const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy);
        uint64_t sid = 0;
        ARK_CHECK(ngr.begin_group_session(ctx, 2u, &sid) == ARK_NOTE_GROUP_OK);
        const ArkArcColorEntry pal[2] = {
            {0, 0x1090FFFFu, 0x054080FFu, ARK_ARC_COLOR_FLAG_HAS_HIGH | ARK_ARC_COLOR_FLAG_HAS_LOW},
            {1, 0xFF2080FFu, 0x801040FFu, ARK_ARC_COLOR_FLAG_HAS_HIGH | ARK_ARC_COLOR_FLAG_HAS_LOW},
        };
        ARK_CHECK(ngr.set_arc_palette(ctx, sid, pal, 2u) == ARK_NOTE_GROUP_OK);

        SyntheticColorStateBuf cs;
        bindings::LogicColorView(cs.ptr(), b).set_color_id(1);
        ngr.record_arc_color_state(cs.ptr(), 1);
        void* cs_ptr = cs.ptr();

        SyntheticLogicNoteBuf solid_arc, void_trace_1, void_trace_2;
        std::memcpy(solid_arc.bytes.data() + gl.logic_arc_color_state_offset, &cs_ptr, sizeof(cs_ptr));
        std::memcpy(void_trace_1.bytes.data() + gl.logic_arc_color_state_offset, &cs_ptr, sizeof(cs_ptr));
        std::memcpy(void_trace_2.bytes.data() + gl.logic_arc_color_state_offset, &cs_ptr, sizeof(cs_ptr));
        bindings::detail::write_mem<uint8_t>(solid_arc.ptr(), gl.logic_arc_void_type_offset, 0u);
        bindings::detail::write_mem<uint8_t>(void_trace_1.ptr(), gl.logic_arc_void_type_offset, 1u);
        bindings::detail::write_mem<uint8_t>(void_trace_2.ptr(), gl.logic_arc_void_type_offset, 2u);

        uint32_t hi = 0, lo = 0;
        bool has_hi = false, has_lo = false;
        ARK_CHECK(ngr.resolve_arc_palette_rgb(solid_arc.ptr(), hi, lo, has_hi, has_lo));
        ARK_CHECK(has_hi && has_lo && hi == (0xFFu | (0x20u << 8) | (0x80u << 16)));
        ARK_CHECK(!ngr.resolve_arc_palette_rgb(void_trace_1.ptr(), hi, lo, has_hi, has_lo));
        ARK_CHECK(!ngr.resolve_arc_palette_rgb(void_trace_2.ptr(), hi, lo, has_hi, has_lo));
        ARK_CHECK(ngr.end_group_session(ctx, sid) == ARK_NOTE_GROUP_OK);
    }

    // -------------------------------------------------------------------------
    // 2. zundaisuke scaleZ=0.0001 regression + ASMRZ is_noop fast path:
    //    GroupMatrix scaleZ/translationZ MUST NOT alter depth_multiplier / depth_offset
    //    (only DropRate / FallDirection.z may), and identity/default group sets is_noop=true.
    // -------------------------------------------------------------------------
    {
        TestOnlineSyncIsolator isolator;
        isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        int fake_scene = 62;
        isolator.begin_gameplay_session("test_scalez_noop", &fake_scene);
        isolator.bind_result_run(&fake_scene, 620u, 62u, 2, 1u);

        NoteGroupRenderServiceConfig ncfg{};
        ncfg.isolator = &isolator;
        NoteGroupRenderService ngr(ncfg);
        ngr.set_bindings(bindings_ptr);
        ngr.set_active_run_context(&fake_scene, 620u);

        DummyModCtx dummy{};
        const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy);
        uint64_t sid = 0;
        ARK_CHECK(ngr.begin_group_session(ctx, 3u, &sid) == ARK_NOTE_GROUP_OK);

        // Fresh default group must be marked is_noop == true
        ARK_CHECK(ngr.inspect_group_state(0)->is_noop);

        // Group 1: tiny scaleZ=0.0001 + translationZ=5.0 -> depth_multiplier stays 1.0, depth_offset stays 0.0!
        ArkNoteGroupRenderState st_scalez{};
        st_scalez.struct_size = sizeof(st_scalez);
        st_scalez.flags = ARK_NOTE_GROUP_STATE_MATRIX | ARK_NOTE_GROUP_STATE_VISIBILITY;
        st_scalez.visible = 1u;
        ARK_CHECK(build_cocos_notegroup_matrix(0.0, 0.0, 5.0, 0.0, 0.0, 0.0, 1.0, 1.0, 0.0001, nullptr, st_scalez.matrix));
        identity_mat16(st_scalez.individual);
        ARK_CHECK(ngr.set_group_render_state(ctx, sid, 1u, &st_scalez) == ARK_NOTE_GROUP_OK);
        const auto* g1 = ngr.inspect_group_state(1u);
        ARK_CHECK(g1 != nullptr && !g1->is_noop);
        ARK_CHECK(near_f(g1->depth_multiplier, 1.0f));
        ARK_CHECK(near_f(g1->depth_offset, 0.0f));

        // Resetting group 1 back to identity/white/visible/default restores is_noop == true!
        ArkNoteGroupRenderState st_reset{};
        st_reset.struct_size = sizeof(st_reset);
        st_reset.flags = ARK_NOTE_GROUP_STATE_MATRIX | ARK_NOTE_GROUP_STATE_COLOR | ARK_NOTE_GROUP_STATE_VISIBILITY;
        st_reset.visible = 1u;
        identity_mat16(st_reset.matrix);
        identity_mat16(st_reset.individual);
        st_reset.color[0] = st_reset.color[1] = st_reset.color[2] = st_reset.color[3] = 1.0f;
        ARK_CHECK(ngr.set_group_render_state(ctx, sid, 1u, &st_reset) == ARK_NOTE_GROUP_OK);
        ARK_CHECK(ngr.inspect_group_state(1u)->is_noop);

        // Group 2: DropRate=0.5 DOES set depth_multiplier=0.5 and is_noop=false!
        ArkNoteGroupRenderState st_drop{};
        st_drop.struct_size = sizeof(st_drop);
        st_drop.flags = ARK_NOTE_GROUP_STATE_DROPRATE;
        st_drop.drop_rate = 0.5f;
        ARK_CHECK(ngr.set_group_render_state(ctx, sid, 2u, &st_drop) == ARK_NOTE_GROUP_OK);
        const auto* g2 = ngr.inspect_group_state(2u);
        ARK_CHECK(g2 != nullptr && !g2->is_noop && near_f(g2->depth_multiplier, 0.5f));
        ARK_CHECK(ngr.end_group_session(ctx, sid) == ARK_NOTE_GROUP_OK);
    }

    // -------------------------------------------------------------------------
    // 3. Built-in ACE Scenecontrol (`ark.scenecontrol` + `chart_pipeline_extended_arc_rules`)
    //    saves locally under IsolatedNative on registered custom songs with 100% official/st3
    //    isolation, while official songs, unregistered songs, NotSaved policy, and 3rd-party
    //    mods ALWAYS force NOT SAVED!
    // -------------------------------------------------------------------------
    {
        auto make_owner = [](const char* mod_id) {
            core::ModManifest m{};
            m.id = mod_id;
            m.manifest_version = 3;
            m.extension_group = "presentation";
            m.capabilities = ARK_CAP_CUSTOM_CHART | ARK_CAP_HUD_OVERLAY;
            return core::issue_owner(m, core::Backend::Native, 0, {}, core::Authority::FirstParty);
        };
        auto sc_owner = make_owner("ark.scenecontrol");
        auto cheat_owner = make_owner("mod.cheat");

        TestOnlineSyncIsolator iso;
        iso.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        iso.set_official_song_ids({"sayonarahatsukoi"});
        iso.set_custom_song_score_policy(CustomSongScorePolicy::IsolatedNative);
        iso.set_native_isolated_scores_hooked_for_test(true);
        const files::ScopedTempDir registry("ark_test_p2_chart_local_only");
        const auto registry_path = (registry.path() / "local_score_song_ids.dat").generic_string();
        iso.set_local_score_ids_path(registry_path);
        ARK_CHECK(iso.register_protected_song("custom_ace_chart", /*keep_local_scores=*/true));

        // (a) Registered custom song + IsolatedNative + ark.scenecontrol -> SAVED locally, ZERO st3/online!
        int scene_custom = 1;
        iso.begin_gameplay_session_for_scene(&scene_custom);
        ARK_CHECK(iso.protect_chart_feature("chart_pipeline_extended_arc_rules"));
        {
            core::OwnerScope s(sc_owner);
            ARK_CHECK(iso.protect_write(&scene_custom, 0, "input_judge_ext.stage_ignore_mirror"));
            iso.bind_presented_chart("custom_ace_chart", 2);
            ARK_CHECK(iso.protect_build("ark.scenecontrol.build"));
        }
        // Fail-closed before song identity is bound:
        ARK_CHECK(iso.should_force_result_not_saved("", &scene_custom));
        iso.begin_gameplay_session("custom_ace_chart", &scene_custom);
        iso.bind_result_run(&scene_custom, 701u, 1u, 2, 1u);
        {
            core::OwnerScope s(sc_owner);
            ARK_CHECK(iso.protect_write(&scene_custom, 701u, "note_group_render.state"));
        }
        ARK_CHECK(!iso.should_force_result_not_saved("custom_ace_chart", &scene_custom));
        ARK_CHECK(!iso.is_session_modified());
        ARK_CHECK(iso.block_native_write("custom_ace_chart"));
        ARK_CHECK(iso.should_block_online_submit("custom_ace_chart"));
        ARK_CHECK(iso.should_block_http_score_upload("https://arcapi.lowiro.com/coffee/12/score/song",
                                                     "custom_ace_chart"));
        ARK_CHECK(iso.should_exclude_from_cloud_sync("custom_ace_chart"));

        // A community destination accepting custom scores and cloud saves
        // must still not receive a local chart result.
        iso.set_network_mode(ARK_NET_MODE_COMMUNITY,
            CommunityIsolationPolicy{true, "test", "https://example.org", true, true, true});
        ARK_CHECK(iso.should_block_online_submit("custom_ace_chart"));
        ARK_CHECK(iso.should_block_http_score_upload("https://example.org/score", "custom_ace_chart"));
        ARK_CHECK(iso.should_exclude_from_cloud_sync("custom_ace_chart"));
        iso.set_network_mode(ARK_NET_MODE_OFFICIAL);

        // A later registry update and a cold start must preserve the local
        // exclusion without changing the policy for other custom songs.
        ARK_CHECK(iso.register_protected_song("community_chart", true));
        {
            TestOnlineSyncIsolator reopened;
            reopened.set_local_score_ids_path(registry_path);
            reopened.set_network_mode(ARK_NET_MODE_COMMUNITY,
                CommunityIsolationPolicy{true, "test", "https://example.org", true, true, true});
            ARK_CHECK(reopened.should_exclude_from_cloud_sync("custom_ace_chart"));
            ARK_CHECK(reopened.should_block_online_submit("custom_ace_chart"));
            ARK_CHECK(reopened.should_block_http_score_upload("https://example.org/score", "custom_ace_chart"));
            ARK_CHECK(!reopened.should_exclude_from_cloud_sync("community_chart"));
            ARK_CHECK(!reopened.should_block_http_score_upload("https://example.org/score", "community_chart"));
            reopened.set_official_song_ids({"custom_ace_chart"});
            ARK_CHECK(!reopened.should_exclude_from_cloud_sync("custom_ace_chart"));
        }

        // Adding any 3rd-party gameplay write immediately taints the run to NOT SAVED!
        {
            core::OwnerScope s(cheat_owner);
            ARK_CHECK(iso.protect_write(&scene_custom, 701u, "gameplay_modifier"));
        }
        ARK_CHECK(iso.should_force_result_not_saved("custom_ace_chart", &scene_custom));
        ARK_CHECK(iso.is_session_modified());
        iso.end_gameplay_session(&scene_custom);

        // A user package with the exact same ID and declared permissions
        // cannot opt in, even if it spoofs a chart compiler reason string.
        core::ModManifest spoof{};
        spoof.id = "ark.scenecontrol";
        spoof.manifest_version = 3;
        spoof.extension_group = "presentation";
        spoof.capabilities = ARK_CAP_CUSTOM_CHART | ARK_CAP_HUD_OVERLAY;
        auto bad = core::issue_owner(spoof, core::Backend::Native, 0, {}, core::Authority::User);
        int scene_spoof = 5;
        iso.begin_gameplay_session_for_scene(&scene_spoof);
        {
            core::OwnerScope s(bad);
            ARK_CHECK(!bad->presents_charts());
            iso.bind_presented_chart("custom_ace_chart", 2);
            ARK_CHECK(iso.protect_build("chart_pipeline_extended_arc_rules"));
        }
        iso.begin_gameplay_session("custom_ace_chart", &scene_spoof);
        ARK_CHECK(iso.should_force_result_not_saved("custom_ace_chart", &scene_spoof));
        iso.end_gameplay_session(&scene_spoof);

        // An installed conditional host callback is harmless until it runs.
        int scene_cut = 6;
        iso.begin_gameplay_session_for_scene(&scene_cut);
        {
            core::OwnerScope s(sc_owner);
            iso.bind_presented_chart("custom_ace_chart", 2);
        }
        iso.begin_gameplay_session("custom_ace_chart", &scene_cut);
        iso.bind_result_run(&scene_cut, 706u, 6u, 2, 1u);
        {
            ChartCompilationService chart(&iso);
            chart.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
            alignas(16) std::array<uint8_t, 2048> fake_chart{};
            struct Cutoff { bool enabled = false; int calls = 0; } cutoff;
            auto handle = chart.register_native_logic_post_build(
                "test_timing", -1,
                [](void*, void*, uint32_t, void* ctx) { ++static_cast<Cutoff*>(ctx)->calls; },
                &cutoff, [](void* ctx) { return static_cast<Cutoff*>(ctx)->enabled; });
            ARK_CHECK(handle != 0);
            chart.dispatch_logic_post_build(fake_chart.data(), nullptr, 0);
            ARK_CHECK(cutoff.calls == 0 && !iso.should_force_result_not_saved("custom_ace_chart"));
            cutoff.enabled = true;
            chart.dispatch_logic_post_build(fake_chart.data(), nullptr, 0);
            ARK_CHECK(cutoff.calls == 1 && iso.should_force_result_not_saved("custom_ace_chart"));
            ARK_CHECK(chart.unregister_callback("test_timing", handle));
        }
        iso.end_gameplay_session(&scene_cut);

        // (b) Official song with ark.scenecontrol -> MUST force NOT SAVED!
        int scene_official = 2;
        iso.begin_gameplay_session("sayonarahatsukoi", &scene_official);
        iso.bind_result_run(&scene_official, 702u, 2u, 2, 1u);
        {
            core::OwnerScope s(sc_owner);
            ARK_CHECK(iso.protect_write(&scene_official, 702u, "note_group_render.state"));
        }
        ARK_CHECK(iso.should_force_result_not_saved("sayonarahatsukoi", &scene_official));
        ARK_CHECK(iso.is_session_modified());
        iso.end_gameplay_session(&scene_official);

        // (c) Unregistered song with ark.scenecontrol -> MUST force NOT SAVED!
        int scene_unreg = 3;
        iso.begin_gameplay_session("unregistered_chart", &scene_unreg);
        iso.bind_result_run(&scene_unreg, 703u, 3u, 2, 1u);
        {
            core::OwnerScope s(sc_owner);
            ARK_CHECK(iso.protect_write(&scene_unreg, 703u, "note_group_render.state"));
        }
        ARK_CHECK(iso.should_force_result_not_saved("unregistered_chart", &scene_unreg));
        iso.end_gameplay_session(&scene_unreg);

        // (d) Custom song under CustomSongScorePolicy::NotSaved -> MUST force NOT SAVED!
        iso.set_custom_song_score_policy(CustomSongScorePolicy::NotSaved);
        int scene_ns = 4;
        iso.begin_gameplay_session("custom_ace_chart", &scene_ns);
        iso.bind_result_run(&scene_ns, 704u, 4u, 2, 1u);
        {
            core::OwnerScope s(sc_owner);
            ARK_CHECK(iso.protect_write(&scene_ns, 704u, "note_group_render.state"));
        }
        ARK_CHECK(iso.should_force_result_not_saved("custom_ace_chart", &scene_ns));
        iso.end_gameplay_session(&scene_ns);
    }

    // -------------------------------------------------------------------------
    // 4. Retry crash UAF regression: releasing camera control after outgoing GameScene
    //    was destroyed or replaced by incoming GameScene MUST NOT dereference freed cameras!
    // -------------------------------------------------------------------------
    {
        TestOnlineSyncIsolator iso;
        iso.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        int scene_a = 10, scene_b = 11;
        iso.begin_gameplay_session("retry_uaf_test", &scene_a);
        iso.bind_result_run(&scene_a, 801u, 10u, 2, 1u);

        SyntheticCameraBuf cam_ag, cam_as, cam_bg, cam_bs;
        cam_ag.init_default(b, 50.0f, 16.0f / 9.0f, 10.0f, 10000.0f, 0.0f, 900.0f, 900.0f);
        cam_as.init_default(b, 50.0f, 16.0f / 9.0f, 10.0f, 10000.0f, 0.0f, 900.0f, 900.0f);
        cam_bg.init_default(b, 50.0f, 16.0f / 9.0f, 10.0f, 10000.0f, 0.0f, 900.0f, 900.0f);
        cam_bs.init_default(b, 50.0f, 16.0f / 9.0f, 10.0f, 10000.0f, 0.0f, 900.0f, 900.0f);
        SyntheticCameraControllerBuf ctrl_a, ctrl_b;
        ctrl_a.init(b, cam_ag.ptr(), cam_as.ptr(), 1u);
        ctrl_b.init(b, cam_bg.ptr(), cam_bs.ptr(), 1u);

        GameplayVisualsServiceConfig vcfg{};
        vcfg.isolator = &iso;
        GameplayVisualsService visuals(vcfg);
        visuals.set_bindings(bindings_ptr);
        GameplayVisualsService::MockCameraBinding mock_a{};
        mock_a.camera_controller = ctrl_a.ptr();
        mock_a.ground_camera = cam_ag.ptr();
        mock_a.sky_camera = cam_as.ptr();
        mock_a.scene = &scene_a;
        mock_a.run_id = 801u;
        visuals.set_mock_camera_binding_for_test(mock_a);

        DummyModCtx dummy{};
        const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy);
        uint64_t lease = 0;
        ARK_CHECK(visuals.acquire_camera_control(ctx, &lease) == ARK_GAMEPLAY_VISUALS_OK);
        ArkCameraPose pose{};
        pose.struct_size = sizeof(pose);
        pose.flags = ARK_CAMERA_POSE_FLAG_POSITION | ARK_CAMERA_POSE_FLAG_ABSOLUTE_FOV;
        pose.pos_x = 123.0f;
        pose.fov_deg = 65.0f;
        ARK_CHECK(visuals.set_camera_pose(ctx, lease, &pose) == ARK_GAMEPLAY_VISUALS_OK);

        // Path A: Incoming Retry GameScene B replaces Scene A BEFORE lease is released;
        // Scene A's cameras are poisoned with 0xDD to detect any UAF write!
        cam_ag.bytes.fill(0xDDu);
        cam_as.bytes.fill(0xDDu);
        ctrl_a.bytes.fill(0xDDu);
        GameplayVisualsService::MockCameraBinding mock_b = mock_a;
        mock_b.camera_controller = ctrl_b.ptr();
        mock_b.ground_camera = cam_bg.ptr();
        mock_b.sky_camera = cam_bs.ptr();
        mock_b.scene = &scene_b;
        mock_b.run_id = 802u;
        visuals.set_mock_camera_binding_for_test(mock_b);

        ARK_CHECK(visuals.release_camera_control(ctx, lease) == ARK_GAMEPLAY_VISUALS_OK);
        ARK_CHECK(!visuals.has_active_camera_lease());
        for (uint8_t byte : cam_ag.bytes) ARK_CHECK(byte == 0xDDu);
        for (uint8_t byte : cam_as.bytes) ARK_CHECK(byte == 0xDDu);
        for (uint8_t byte : ctrl_a.bytes) ARK_CHECK(byte == 0xDDu);

        // Path B: on_scene_exit(scene_b, /*destroyed=*/true) must NOT write to freed Scene B cameras!
        iso.end_gameplay_session(&scene_a);
        iso.begin_gameplay_session("retry_uaf_test", &scene_b);
        iso.bind_result_run(&scene_b, 802u, 11u, 2, 1u);
        uint64_t lease2 = 0;
        ARK_CHECK(visuals.acquire_camera_control(ctx, &lease2) == ARK_GAMEPLAY_VISUALS_OK);
        ARK_CHECK(visuals.set_camera_pose(ctx, lease2, &pose) == ARK_GAMEPLAY_VISUALS_OK);
        cam_bg.bytes.fill(0xEEu);
        cam_bs.bytes.fill(0xEEu);
        ctrl_b.bytes.fill(0xEEu);
        visuals.on_scene_exit(&scene_b, /*destroyed=*/true);
        ARK_CHECK(!visuals.has_active_camera_lease());
        for (uint8_t byte : cam_bg.bytes) ARK_CHECK(byte == 0xEEu);
        for (uint8_t byte : cam_bs.bytes) ARK_CHECK(byte == 0xEEu);
        for (uint8_t byte : ctrl_b.bytes) ARK_CHECK(byte == 0xEEu);
    }
}

ARK_REGISTER_TEST(scenecontrol_p2, test_p2_void_trace_scalez_score_save_retry_uaf_and_asmrz_perf);
ARK_REGISTER_TEST(scenecontrol_p2, test_p2_opacity_preservation_no_double_tint_and_arccap_container_hook);
ARK_REGISTER_TEST(scenecontrol_p2, test_p2_arc_head_unshear_nested_arctap_arccap_sync_and_displaced_arc);
ARK_REGISTER_TEST(scenecontrol_p2, test_p2_unity_cocos_camera_and_notegroup_math);
ARK_REGISTER_TEST(scenecontrol_p2, test_p2_camera_motion_cursor_edge_cases);
ARK_REGISTER_TEST(scenecontrol_p2, test_p2_online_sync_isolator_write_gates);
ARK_REGISTER_TEST(scenecontrol_p2, test_p2_dual_camera_reassert_and_baseline_restore);
ARK_REGISTER_TEST(scenecontrol_p2, test_p2_notegroup_pipeline_static_flags_palette_and_depth_clip);
ARK_REGISTER_TEST(scenecontrol_p2, test_sc_fix_displaced_ground_notes);
ARK_REGISTER_TEST(scenecontrol_p2, test_p2_hot_path_zero_alloc_120hz_and_dirty_skip);
ARK_REGISTER_TEST(scenecontrol_p2, test_p2_notegroup_parent_visibility_propagation);
ARK_REGISTER_TEST(scenecontrol_p2, test_p2_production_aff_session_and_arc_palette_e2e);
ARK_REGISTER_TEST(scenecontrol_p2, test_p2_c11_and_cpp20_sdk_consumer_verification);

} // namespace ark::tests
