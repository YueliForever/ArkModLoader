#include "support/test_assert.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "../extensions/scenecontrol/compiler/sc_lua_compiler.hpp"
#include "../extensions/scenecontrol/core/sc_graph.hpp"
#include "../extensions/scenecontrol/importer/arccreate_aff.hpp"
#include "../extensions/scenecontrol/runtime/sc_blend_modes.hpp"
#include "../extensions/scenecontrol/runtime/sc_camera_adapter.hpp"
#include "../extensions/scenecontrol/runtime/sc_fft_adapter.hpp"
#include "../extensions/scenecontrol/runtime/sc_layer_runtime.hpp"
#include "../extensions/scenecontrol/runtime/sc_notegroup_adapter.hpp"
#include "../extensions/scenecontrol/runtime/sc_post_adapter.hpp"
#include "../extensions/scenecontrol/runtime/sc_rect_transform.hpp"
#include "../extensions/scenecontrol/runtime/sc_rich_text.hpp"

namespace ark::tests {
namespace {

bool near_f(float a, float b, float eps = 1e-3f) noexcept {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= eps;
}

// Explicit Unity left-handed CameraService.cs:175-215 reference projector:
// Projects a Unity world point (ux, uy, uz) in meters through ArcCreate's exact camera
// position, rotation, and perspective matrix to OpenGL NDC [-1, 1].
void reference_arccreate_unity_project(float aspect,
                                       float aff_mx, float aff_my, float aff_mz,
                                       float aff_rx, float aff_ry, float aff_rz,
                                       float sc_tx, float sc_ty, float sc_tz,
                                       float sc_rx, float sc_ry, float sc_rz,
                                       float sc_fov_off,
                                       float ux, float uy, float uz,
                                       float out_ndc[3]) {
    using namespace ark_scenecontrol_ext;
    const auto g = compute_ace_reset_geometry(aspect);

    // CameraService.cs:199-200
    const double cx = static_cast<double>(sc_tx) - static_cast<double>(aff_mx) / 100.0;
    const double cy = 9.0 + static_cast<double>(sc_ty) + static_cast<double>(aff_my) / 100.0;
    const double cz = static_cast<double>(g.reset_z) + static_cast<double>(sc_tz) + static_cast<double>(aff_mz) / 100.0;

    const double rot_x = static_cast<double>(g.reset_pitch_deg) - static_cast<double>(aff_ry);
    const double rot_y = 180.0 - static_cast<double>(aff_rx);
    const double rot_z = static_cast<double>(aff_rz);

    const ScQuat look_corr = quat_axis_deg(static_cast<double>(g.level_correction_deg), 0);
    const ScQuat ext_q = unity_euler_zxy_to_quat(sc_rx, sc_ry, sc_rz);
    const ScQuat cam_q = quat_multiply(
        quat_multiply(look_corr, ext_q),
        quat_multiply(quat_axis_deg(rot_z, 2), unity_euler_zxy_to_quat(rot_x, rot_y, 0.0)));

    // Rotate vector (p - cam_pos) by inverse(cam_q) in Unity left-handed space (+X right, +Y up, +Z forward)
    const double dx = static_cast<double>(ux) - cx;
    const double dy = static_cast<double>(uy) - cy;
    const double dz = static_cast<double>(uz) - cz;
    const ScQuat inv_q{-cam_q.x, -cam_q.y, -cam_q.z, cam_q.w};
    const ScQuat vq{dx, dy, dz, 0.0};
    const ScQuat loc = quat_multiply(quat_multiply(inv_q, vq), cam_q);

    // Unity Camera projection: +Z is forward, +X is right, +Y is up -> NDC x = (loc.x * f / aspect) / loc.z
    const double fov_rad = std::clamp<double>(g.reset_fov_deg + sc_fov_off, 1.0, 179.0) *
                           (3.14159265358979323846 / 180.0);
    const double f = 1.0 / std::tan(fov_rad * 0.5);
    out_ndc[0] = static_cast<float>((loc.x * (f / static_cast<double>(aspect))) / loc.z);
    out_ndc[1] = static_cast<float>((loc.y * f) / loc.z);
    // OpenGL NDC Z for z_near=10cm (0.1m), z_far=10000m:
    const double zn = 0.1, zf = 10000.0;
    out_ndc[2] = static_cast<float>((((zf + zn) * loc.z - 2.0 * zf * zn) / (zf - zn)) / loc.z);
}

// -----------------------------------------------------------------------------
// P12a: Camera AFF + SC Composition, Axis/Mirror Order, Aspect 16:9 & 4:3,
//       View/Proj Matrices & 2D Projected Screen Coordinate Parity vs ArcCreate
// -----------------------------------------------------------------------------
void test_p12a_camera_composition_matrices_and_projected_points_parity() {
    using namespace ark_scenecontrol_ext;

    // 1) AFF camera(t, mx, my, mz, rx, ry, rz, ease, dur):
    //    rx = yaw (mirrored), ry = pitch (NOT mirrored), rz = roll (mirrored)
    const std::string aff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "camera(0,150.00,-80.00,200.00,12.00,-18.00,7.50,l,1000);\n";
    const auto compiled = ArcCreateAffCompiler::compile(aff);
    ARK_CHECK(compiled.ok && compiled.camera_events.size() == 1u);

    CameraMotionCursor cursor;
    cursor.bind(compiled.camera_events);
    CameraMotionSample motion{};
    cursor.sample(1000, /*mirror=*/false, motion);
    ARK_CHECK(near_f(motion.move[0], 150.0f));
    ARK_CHECK(near_f(motion.move[1], -80.0f));
    ARK_CHECK(near_f(motion.move[2], 200.0f));
    // rotation = (ry/pitch, rx/yaw, rz/roll)
    ARK_CHECK(near_f(motion.rotation[0], -18.0f));
    ARK_CHECK(near_f(motion.rotation[1], 12.0f));
    ARK_CHECK(near_f(motion.rotation[2], 7.5f));

    // Verify projected NDC of multiple 3D gameplay points matches explicit ArcCreate Unity CameraService
    // across BOTH 16:9 and 4:3, with combined AFF motion + Scenecontrol external transform + FOV offset!
    const float test_points_unity[][3] = {
        { 0.0f,  0.0f,  -20.0f},   // track center mid-field
        { 4.25f, 0.0f,  -50.0f},   // lane edge far
        {-4.25f, 5.5f,  -30.0f},   // sky arc high corner
        { 0.0f, -5.5f,  -20.0f},   // ArcCreate LookAt focus point
    };

    for (float aspect : {16.0f / 9.0f, 4.0f / 3.0f}) {
        ScCameraAdapter cam;
        cam.configure_aspect(aspect);

        ExternalCameraInputs ext{};
        ext.position[0] = 1.25f;
        ext.position[1] = -0.75f;
        ext.position[2] = 2.0f;
        ext.rotation[0] = 4.0f;
        ext.rotation[1] = -6.0f;
        ext.rotation[2] = 3.0f;
        ext.fov_offset_deg = 8.0f;
        ext.tilt_factor = 1.0f;
        ext.active = true;

        ArkCameraPose pose{};
        ARK_CHECK(cam.compose_pose(motion, ext, /*discontinuity=*/true, pose));
        ScCameraViewProj vp{};
        ARK_CHECK(build_camera_view_proj(pose, aspect, vp));

        for (const auto& pt : test_points_unity) {
            // Convert Unity world (ux, uy, uz) meters -> Cocos world (-100*ux, 100*uy, 100*uz)
            float cocos_ndc[3]{};
            ARK_CHECK(project_cocos_world_to_ndc(vp, -100.0f * pt[0], 100.0f * pt[1], 100.0f * pt[2], cocos_ndc));

            float unity_ndc[3]{};
            reference_arccreate_unity_project(
                aspect,
                150.0f, -80.0f, 200.0f,
                12.0f, -18.0f, 7.5f,
                ext.position[0], ext.position[1], ext.position[2],
                ext.rotation[0], ext.rotation[1], ext.rotation[2],
                ext.fov_offset_deg,
                pt[0], pt[1], pt[2],
                unity_ndc);

            // Screen-space horizontal X, vertical Y, and depth Z must match 1:1!
            ARK_CHECK(near_f(cocos_ndc[0], unity_ndc[0], 1e-3f));
            ARK_CHECK(near_f(cocos_ndc[1], unity_ndc[1], 1e-3f));
            ARK_CHECK(near_f(cocos_ndc[2], unity_ndc[2], 1e-3f));
        }
    }

    // Verify mirror flips AFF yaw (rx) and roll (rz) while leaving AFF pitch (ry) unchanged!
    CameraMotionSample mir{};
    cursor.sample(1000, /*mirror=*/true, mir);
    ARK_CHECK(near_f(mir.move[0], -150.0f));
    ARK_CHECK(near_f(mir.rotation[0], -18.0f)); // pitch unmirrored
    ARK_CHECK(near_f(mir.rotation[1], -12.0f)); // yaw mirrored
    ARK_CHECK(near_f(mir.rotation[2], -7.5f));  // roll mirrored
}

// -----------------------------------------------------------------------------
// P12b: NoteGroup AFF>SC DropRate Priority, Layer+Color Alpha Non-Clobbering,
//       RectTransform, Blend Tiering & TMP Rich-Text Parity
// -----------------------------------------------------------------------------
void test_p12b_notegroup_droprate_priority_layer_color_alpha_and_blend_text() {
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // GroupProperties.cs:102-116 uses NaN as the unset sentinel. Zero and negative rates are explicit.
    const std::string aff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "timinggroup(droprate=150,anglex=10,angley=-5){\n"
        "  timing(0,120.00,4.00);\n"
        "  (500,1);\n"
        "};\n"
        "timinggroup(){\n"
        "  timing(0,120.00,4.00);\n"
        "  (500,2);\n"
        "};\n";
    const auto compiled_aff = ArcCreateAffCompiler::compile(aff);
    ARK_CHECK(compiled_aff.ok);

    ScLuaCompileOptions lopts{};
    lopts.document = compiled_aff.document;
    lopts.init_lua_source = R"lua(
        Scene.getNoteGroup(1).dropRate = Channel.constant(3.0)
        Scene.getNoteGroup(1).angleX = Channel.constant(15)
        Scene.getNoteGroup(1).angleY = Channel.constant(20)
        Scene.getNoteGroup(2).dropRate = Channel.keyframe().addKey(0, 75, "cnsti").addKey(1000, 0, "cnsti").addKey(2000, -75, "cnsti")
    )lua";
    const auto lres = ScenecontrolLuaCompiler::compile(lopts);
    ARK_CHECK(lres.ok);

    struct MockNgSink {
        bool reject_once = true;
        ArkNoteGroupRenderState last_state[4]{};
        bool seen[4]{false, false, false, false};
    } sink{};

    ArkNoteGroupRenderAPI ng_api{};
    ng_api.struct_size = static_cast<uint32_t>(sizeof(ng_api));
    ng_api.api_version = ARK_NOTE_GROUP_RENDER_API_VERSION;
    ng_api.begin_group_session = +[](const ArkModContext*, uint32_t, uint64_t* out_id) -> ArkNoteGroupRenderStatus {
        *out_id = 1u;
        return ARK_NOTE_GROUP_OK;
    };
    ng_api.end_group_session = +[](const ArkModContext*, uint64_t) -> ArkNoteGroupRenderStatus {
        return ARK_NOTE_GROUP_OK;
    };
    ng_api.set_group_render_state = +[](const ArkModContext* c, uint64_t, uint32_t gid,
                                        const ArkNoteGroupRenderState* st) -> ArkNoteGroupRenderStatus {
        auto* s = const_cast<MockNgSink*>(reinterpret_cast<const MockNgSink*>(c));
        if (s->reject_once) {
            s->reject_once = false;
            return ARK_NOTE_GROUP_UNAVAILABLE;
        }
        if (gid < 4u && st) {
            s->last_state[gid] = *st;
            s->seen[gid] = true;
        }
        return ARK_NOTE_GROUP_OK;
    };
    ng_api.reproject_groups = +[](const ArkModContext*, uint64_t) -> ArkNoteGroupRenderStatus {
        return ARK_NOTE_GROUP_OK;
    };

    ScNoteGroupAdapter ng_adapter;
    ng_adapter.bind_host_api(reinterpret_cast<const ArkModContext*>(&sink), &ng_api);
    ng_adapter.prepare(&compiled_aff, &lres.graph, 3u, false);

    ScGraph g = lres.graph;
    ScContext ctx{};
    ctx.timing = 0.0;
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(ng_adapter.sample_and_push(&g, true) == ARK_NOTE_GROUP_UNAVAILABLE);
    ARK_CHECK(ng_adapter.sample_and_push(&g, false) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(sink.seen[1] && (sink.last_state[1].flags & ARK_NOTE_GROUP_STATE_DROPRATE));
    ARK_CHECK(near_f(sink.last_state[1].drop_rate, 1.0f)); // AFF 150 at speed 5.
    ARK_CHECK(near_f(sink.last_state[1].angle_x, 25.0f));
    ARK_CHECK(near_f(sink.last_state[1].angle_y, 15.0f));
    ARK_CHECK(sink.seen[2] && (sink.last_state[2].flags & ARK_NOTE_GROUP_STATE_DROPRATE));
    ARK_CHECK(near_f(sink.last_state[2].drop_rate, 0.5f)); // SC 75 at speed 5.
    ARK_CHECK(ng_adapter.sample_and_push(&g, false, true, 90.0f) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(near_f(sink.last_state[1].drop_rate, 150.0f / 90.0f));
    ARK_CHECK(near_f(sink.last_state[1].angle_x, 25.0f));
    ARK_CHECK(near_f(sink.last_state[1].angle_y, -15.0f));
    ARK_CHECK(near_f(sink.last_state[2].drop_rate, 75.0f / 90.0f));

    ctx.timing = 1000.0;
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(ng_adapter.sample_and_push(&g, false) == ARK_NOTE_GROUP_OK);
    ARK_CHECK((sink.last_state[2].flags & ARK_NOTE_GROUP_STATE_DROPRATE) != 0u);
    ARK_CHECK(near_f(sink.last_state[2].drop_rate, 0.0f));
    ctx.timing = 2000.0;
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(ng_adapter.sample_and_push(&g, false) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(near_f(sink.last_state[2].drop_rate, -0.5f));
    ARK_CHECK(near_f(sink.last_state[1].angle_y, 15.0f));
    ng_adapter.reset_all();

    // 1b) NaN DropRate channel (e.g., 0/0 or uninitialized math) MUST fall back to player global_drop_rate
    //     (ratio 1.0x), matching ArcCreate ArcFormula.cs:64,75, instead of collapsing notes to 0.0x.
    {
        ScLuaCompileOptions nopts{};
        nopts.document = compiled_aff.document;
        nopts.init_lua_source = R"lua(
            Scene.getNoteGroup(2).dropRate = Channel.constant(0) % Channel.constant(0)
        )lua";
        const auto nres = ScenecontrolLuaCompiler::compile(nopts);
        ARK_CHECK(nres.ok);
        ScGraph ng = nres.graph;
        ScContext nctx{};
        ARK_CHECK(ng.sample(nctx));

        MockNgSink nan_sink{};
        nan_sink.reject_once = false;
        ScNoteGroupAdapter nan_adapter;
        nan_adapter.bind_host_api(reinterpret_cast<const ArkModContext*>(&nan_sink), &ng_api);
        nan_adapter.prepare(&compiled_aff, &ng, 3u, false);
        ARK_CHECK(nan_adapter.sample_and_push(&ng, true, false, 150.0f) == ARK_NOTE_GROUP_OK);
        ARK_CHECK(nan_sink.seen[2] && (nan_sink.last_state[2].flags & ARK_NOTE_GROUP_STATE_DROPRATE));
        ARK_CHECK(near_f(nan_sink.last_state[2].drop_rate, 1.0f));
        ARK_CHECK(nan_adapter.sample_and_push(&ng, true, false, 90.0f) == ARK_NOTE_GROUP_OK);
        ARK_CHECK(near_f(nan_sink.last_state[2].drop_rate, 1.0f));
        nan_adapter.reset_all();
    }

    // 2) Native SpriteController target (Scene.track) with BOTH Color (colorA=128) AND Layer (sort=5, alpha=255):
    //    Layer module MUST NOT overwrite colorA with 255! (Fixed in SC-P12b)
    {
        ScLuaCompileOptions topts{};
        topts.init_lua_source = R"lua(
            Scene.track.colorA = Channel.constant(128)
            Scene.track.sort = Channel.constant(5)
        )lua";
        const auto tres = ScenecontrolLuaCompiler::compile(topts);
        ARK_CHECK(tres.ok);

        struct MockVisSink {
            ArkNativeTargetState last_track{};
            bool applied = false;
        } vsink{};

        ArkGameplayVisualsAPI vapi{};
        vapi.struct_size = static_cast<uint32_t>(sizeof(vapi));
        vapi.api_version = ARK_GAMEPLAY_VISUALS_API_VERSION;
        vapi.attach_native_visual_target = +[](const ArkModContext*, ArkNativeVisualTargetId id, const char*, uint32_t,
                                               ArkNativeVisualTargetHandle* out) -> ArkGameplayVisualsStatus {
            out->target_id = id;
            out->node_handle = 100u;
            return ARK_GAMEPLAY_VISUALS_OK;
        };
        vapi.release_native_visual_targets = +[](const ArkModContext*) -> ArkGameplayVisualsStatus {
            return ARK_GAMEPLAY_VISUALS_OK;
        };
        vapi.apply_native_target_state = +[](const ArkModContext* c, const ArkNativeVisualTargetHandle* h,
                                             const ArkNativeTargetState* st) -> ArkGameplayVisualsStatus {
            auto* s = const_cast<MockVisSink*>(reinterpret_cast<const MockVisSink*>(c));
            if (h && h->target_id == ARK_VISUAL_TARGET_TRACK && st) {
                s->last_track = *st;
                s->applied = true;
            }
            return ARK_GAMEPLAY_VISUALS_OK;
        };

        ScLayerRuntime rt;
        rt.bind_host_apis(reinterpret_cast<const ArkModContext*>(&vsink), &vapi, nullptr, nullptr);
        ScGraph tg = tres.graph;
        ARK_CHECK(rt.bind_graph(&tg));
        ARK_CHECK(rt.attach_to_scene());
        ScContext tc{};
        tc.timing = 0.0;
        ARK_CHECK(tg.sample(tc));
        ARK_CHECK(rt.update_frame(&tg, true));
        ARK_CHECK(vsink.applied);
        ARK_CHECK(vsink.last_track.local_z == 5);
        const uint8_t alpha_byte = static_cast<uint8_t>(vsink.last_track.color_rgba & 0xFFu);
        ARK_CHECK(alpha_byte == 128u); // Preserved colorA=128 (NOT clobbered to 255)!
        rt.reset_all();
    }

    // 3) Blend mode classification & TMP rich-text tag decoding sanity check
    {
        bool known = false;
        ARK_CHECK(parse_sc_blend_mode("fastadd", &known) == ScBlendMode::Add && known);
        ARK_CHECK(parse_sc_blend_mode("difference", &known) == ScBlendMode::Difference && known);
        ARK_CHECK(sc_blend_mode_tier(ScBlendMode::Add) == ScBlendTier::Tier1Hardware);
        ARK_CHECK(sc_blend_mode_tier(ScBlendMode::Difference) == ScBlendTier::Tier2DestinationRead);

        ScRichTextDocument rdoc{};
        ScRichTextParseOptions ropts{};
        ARK_CHECK(parse_tmp_rich_text("<b><color=#FF0000>Hi</color></b>", ropts, rdoc));
        ARK_CHECK(rdoc.plain_utf8 == "Hi" && rdoc.spans.size() == 1u);
        ARK_CHECK(rdoc.spans[0].style.bold && rdoc.spans[0].style.rgba == 0xFF0000FFu);
    }
}

// -----------------------------------------------------------------------------
// P12c: PostProcess 7+2 Explicit Capability Disclosure, FFT EMA Smoothing &
//       VideoBackground Non-Negative Sync / Pause / Rate Parity
// -----------------------------------------------------------------------------
void test_p12c_postprocess_capabilities_fft_and_videobg_non_negative_sync() {
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // 1) PostProcess: 7 core effects evaluated cleanly, 2 optional effects (DepthOfField & MotionBlur)
    //    explicitly disclose unavailability when host graphics backend reports only core 7 bits.
    {
        const std::string pp_json = R"([
          {"Type":"versioning","Properties":[7]},
          {"Type":"channel.const","Properties":[10]},
          {"Type":"channel.const","Properties":[1]},
          {"Type":"channel.const","Properties":[0.5]},
          {"Type":"channel.const","Properties":[255]},
          {"Type":"channel.const","Properties":[0]},
          {"Type":"bloom","Properties":[true,true,true,true,false,false,false,false,1,2,3,1,2,5,4,4,4,4,5,5,5,false]},
          {"Type":"depthOfField","Properties":[true,true,true,true,1,2,1]},
          {"Type":"motionBlur","Properties":[true,true,true,1,2]}
        ])";
        ScGraph g;
        std::string err;
        ARK_CHECK(ScGraph::parse_sc_json(pp_json, &g, &err));
        ScContext ctx{};
        ctx.timing = 0.0;
        ARK_CHECK(g.sample(ctx));

        ScPostProcessAdapter post;
        ARK_CHECK(post.bind_graph(&g));
        ARK_CHECK((post.requested_mask() & ARK_POST_EFFECT_BLOOM) != 0u);
        ARK_CHECK((post.requested_mask() & ARK_POST_EFFECT_DEPTH_OF_FIELD) != 0u);
        ARK_CHECK((post.requested_mask() & ARK_POST_EFFECT_MOTION_BLUR) != 0u);

        // Evaluate with core-7 capability mask (no DoF/MotionBlur depth/velocity attachments)
        constexpr uint32_t kCore7Mask =
            ARK_POST_EFFECT_AUTO_EXPOSURE | ARK_POST_EFFECT_BLOOM |
            ARK_POST_EFFECT_CHROMATIC_ABERRATION | ARK_POST_EFFECT_COLOR_GRADING |
            ARK_POST_EFFECT_GRAIN | ARK_POST_EFFECT_LENS_DISTORTION |
            ARK_POST_EFFECT_VIGNETTE;
        ARK_CHECK(post.evaluate_only(&g, true, kCore7Mask));
        ARK_CHECK((post.cached_state().active_mask & ARK_POST_EFFECT_BLOOM) != 0u);
        ARK_CHECK((post.cached_state().active_mask & ARK_POST_EFFECT_DEPTH_OF_FIELD) == 0u);
        ARK_CHECK((post.cached_state().active_mask & ARK_POST_EFFECT_MOTION_BLUR) == 0u);
        // Bloom intensity = 2^(10/10) - 1 = 1.0
        ARK_CHECK(near_f(post.cached_state().bloom_color[3], 1.0f));
    }

    // 2) FFT adapter EMA smoothing formula matches FFTChannel.cs:
    //    smoothed[t] = raw * (1 - smooth) + smoothed[t-1] * smooth, cached on identical timing
    {
        struct MockAudioSink {
            float raw = 0.5f;
        } asink{};
        ArkAudioAPI aapi{};
        aapi.struct_size = static_cast<uint32_t>(sizeof(aapi));
        aapi.api_version = ARK_AUDIO_API_VERSION;
        aapi.acquire_bgm_fft = +[](const ArkModContext*, uint64_t* out_id) -> int32_t {
            *out_id = 1u;
            return ARK_AUDIO_OK;
        };
        aapi.release_bgm_fft = +[](const ArkModContext*, uint64_t) -> int32_t {
            return ARK_AUDIO_OK;
        };
        aapi.sample_bgm_fft_band = +[](const ArkModContext* c, int32_t, int32_t, float* out_amp) -> int32_t {
            const auto* s = reinterpret_cast<const MockAudioSink*>(c);
            *out_amp = s->raw;
            return ARK_AUDIO_OK;
        };

        ScFftAdapter fft;
        fft.bind_host_api(reinterpret_cast<const ArkModContext*>(&asink), &aapi);
        // Frame 1 at t=100ms: smooth=0.5, raw=0.4 -> smoothed = 0.2 -> mapped in [0, 10] with scalar=1 = 2.0
        asink.raw = 0.4f;
        const double v1 = fft.eval_fft_channel(0, 7, 0.0, 10.0, 0.5, 1.0, 100.0);
        ARK_CHECK(near_f(static_cast<float>(v1), 2.0f));
        // Same timestamp t=100ms does NOT re-smooth even if raw changes!
        asink.raw = 1.0f;
        const double v1_cached = fft.eval_fft_channel(0, 7, 0.0, 10.0, 0.5, 1.0, 100.0);
        ARK_CHECK(near_f(static_cast<float>(v1_cached), 2.0f));
        // Next frame at t=116ms: smoothed = 1.0*0.5 + 0.2*0.5 = 0.6 -> mapped = 6.0
        const double v2 = fft.eval_fft_channel(0, 7, 0.0, 10.0, 0.5, 1.0, 116.0);
        ARK_CHECK(near_f(static_cast<float>(v2), 6.0f));
        // Reset smoothing on discontinuity/seek -> restarts from 0
        fft.reset_smoothing();
        const double v3 = fft.eval_fft_channel(0, 7, 0.0, 10.0, 0.5, 1.0, 116.0);
        ARK_CHECK(near_f(static_cast<float>(v3), 5.0f));
        fft.teardown();
    }

    // 3) VideoBackground non-negative lead-in clamping, pause/resume flags, playback rate, and seek detection
    {
        struct MockVbgSink {
            ArkVideoBgState last{};
            int syncs = 0;
        } vsink{};
        ArkGameplayVisualsAPI vapi{};
        vapi.struct_size = static_cast<uint32_t>(sizeof(vapi));
        vapi.api_version = ARK_GAMEPLAY_VISUALS_API_VERSION;
        vapi.attach_video_background = +[](const ArkModContext*, const char*, int32_t,
                                           ArkNativeVisualTargetHandle* out) -> ArkGameplayVisualsStatus {
            out->target_id = ARK_VISUAL_TARGET_VIDEO_BG;
            out->node_handle = 77u;
            return ARK_GAMEPLAY_VISUALS_OK;
        };
        vapi.sync_video_background = +[](const ArkModContext* c, const ArkNativeVisualTargetHandle*,
                                         const ArkVideoBgState* st) -> ArkGameplayVisualsStatus {
            auto* s = const_cast<MockVbgSink*>(reinterpret_cast<const MockVbgSink*>(c));
            s->last = *st;
            ++s->syncs;
            return ARK_GAMEPLAY_VISUALS_OK;
        };
        vapi.release_video_background = +[](const ArkModContext*, const ArkNativeVisualTargetHandle*) -> ArkGameplayVisualsStatus {
            return ARK_GAMEPLAY_VISUALS_OK;
        };

        ScVideoBackgroundController vbg;
        vbg.bind_host_apis(reinterpret_cast<const ArkModContext*>(&vsink), &vapi, nullptr, nullptr);
        ARK_CHECK(vbg.attach("songs/demo/bg.mp4", 50));

        // Negative pre-song lead-in time (-1500ms) MUST clamp to 0.0ms (ArcCreate AudioService.cs:111)!
        ARK_CHECK(vbg.sync_frame(-1500.0, 1.0f, /*paused=*/false, /*discontinuity=*/true, true, 0xFFFFFFFFu));
        ARK_CHECK(near_f(static_cast<float>(vsink.last.source_ms), 0.0f));
        ARK_CHECK((vsink.last.flags & ARK_VIDEO_BG_FLAG_PLAYING) != 0u);
        ARK_CHECK((vsink.last.flags & ARK_VIDEO_BG_FLAG_SEEK) != 0u);

        // Pause at t=5000ms with 1.25x rate -> sets PAUSED flag & preserves rate + seek jump
        ARK_CHECK(vbg.sync_frame(5000.0, 1.25f, /*paused=*/true, /*discontinuity=*/false, true, 0xFFFFFF80u));
        ARK_CHECK(near_f(static_cast<float>(vsink.last.source_ms), 5000.0f));
        ARK_CHECK(near_f(vsink.last.rate, 1.25f));
        ARK_CHECK((vsink.last.flags & ARK_VIDEO_BG_FLAG_PAUSED) != 0u);
        ARK_CHECK((vsink.last.flags & ARK_VIDEO_BG_FLAG_SEEK) != 0u); // >120ms jump triggers SEEK!
        ARK_CHECK(vsink.last.color_rgba == 0xFFFFFF80u);
        vbg.release();
    }
}

} // namespace

ARK_REGISTER_TEST(scenecontrol_p12, test_p12a_camera_composition_matrices_and_projected_points_parity);
ARK_REGISTER_TEST(scenecontrol_p12, test_p12b_notegroup_droprate_priority_layer_color_alpha_and_blend_text);
ARK_REGISTER_TEST(scenecontrol_p12, test_p12c_postprocess_capabilities_fft_and_videobg_non_negative_sync);

} // namespace ark::tests
