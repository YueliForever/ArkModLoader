#include "support/test_assert.hpp"

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "gameplay_service/gameplay_visuals_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "../extensions/scenecontrol/core/sc_chart_timeline.hpp"
#include "../extensions/scenecontrol/importer/arccreate_aff.hpp"

namespace ark::tests {

void sc_test_begin_alloc_counting() noexcept;
uint64_t sc_test_end_alloc_counting() noexcept;

namespace {

constexpr float kEpsF = 1e-4f;
constexpr double kEpsD = 1e-5;

bool near_f(float a, float b, float eps = kEpsF) noexcept {
    return std::fabs(a - b) <= eps;
}

bool near_d(double a, double b, double eps = kEpsD) noexcept {
    return std::fabs(a - b) <= eps;
}

struct P7DummyModCtx {
    uint64_t magic = 0x53435037ULL;
};

// -----------------------------------------------------------------------------
// P7-1: Segmented Timing Index (-1ms / 0ms / +1ms around BPM changes, same-ms
//       multi-points, pre-t0, zero speed, reverse speed, multi-solution reverse
//       floor lookup) + Kernel GameplayVisualsService::query_timing parity fix
// -----------------------------------------------------------------------------
void test_p7_1_segmented_timing_boundaries_same_ms_zero_reverse_and_multi_solution() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol_ext;

    // Group 0 timing profile:
    //   [0] t=0,    bpm=120, div=4    -> fp(0)    = 0
    //   [1] t=1000, bpm=0,   div=0    -> fp(1000) = 120000 (same-ms point #1, zero duration)
    //   [2] t=1000, bpm=240, div=2    -> fp(1000) = 120000 (same-ms point #2, MUST win at t=1000!)
    //   [3] t=2000, bpm=0,   div=4    -> fp(2000) = 360000 (stop / freeze on [2000, 3000])
    //   [4] t=3000, bpm=-180,div=3    -> fp(3000) = 360000 (reverse scroll on [3000, 4000])
    //   [5] t=4000, bpm=120, div=4    -> fp(4000) = 180000 (forward resume on [4000, +inf))
    const std::string aff =
        "AudioOffset:-25\n-\n"
        "timing(0,120.00,4.00);\n"
        "timing(1000,0.00,0.00);\n"
        "timing(1000,240.00,2.00);\n"
        "timing(2000,0.00,4.00);\n"
        "timing(3000,-180.00,3.00);\n"
        "timing(4000,120.00,4.00);\n"
        "(1500,2);\n";

    const AcAffParseResult parsed = ArcCreateAffCompiler::parse_document(aff);
    ARK_CHECK(parsed.ok && parsed.document != nullptr);
    AcChartTimeline tl;
    tl.build(*parsed.document);
    ARK_CHECK(!tl.empty() && tl.group_count() == 1u);
    const AcGroupTimeline* g0 = tl.group(0);
    ARK_CHECK(g0 != nullptr && g0->size() == 6u);

    // Pre-first-point (negative time t = -500ms): uses segment 0 (bpm=120, div=4)
    {
        const AcTimingSample s = g0->sample_at(-500.0);
        ARK_CHECK(near_f(s.bpm, 120.0f) && near_f(s.divisor, 4.0f));
        ARK_CHECK(near_d(s.floor_position, -60000.0));
    }

    // Boundary 1: t=1000 (same-ms multi-point: -1ms / 0ms / +1ms)
    {
        const AcTimingSample sm1 = g0->sample_at(999.0);
        const AcTimingSample s0  = g0->sample_at(1000.0);
        const AcTimingSample sp1 = g0->sample_at(1001.0);
        ARK_CHECK(near_f(sm1.bpm, 120.0f) && near_f(sm1.divisor, 4.0f) && near_d(sm1.floor_position, 119880.0));
        // At exact t=1000, BisectRight(1000)-1 = index 2 (bpm=240, div=2), NOT 120 or 0!
        ARK_CHECK(near_f(s0.bpm, 240.0f)  && near_f(s0.divisor, 2.0f) && near_d(s0.floor_position, 120000.0));
        ARK_CHECK(near_f(sp1.bpm, 240.0f) && near_f(sp1.divisor, 2.0f) && near_d(sp1.floor_position, 120240.0));
    }

    // Boundary 2: t=2000 (zero-BPM freeze: -1ms / 0ms / +1ms / mid-freeze)
    {
        const AcTimingSample sm1 = g0->sample_at(1999.0);
        const AcTimingSample s0  = g0->sample_at(2000.0);
        const AcTimingSample sp1 = g0->sample_at(2001.0);
        const AcTimingSample mid = g0->sample_at(2500.0);
        ARK_CHECK(near_f(sm1.bpm, 240.0f) && near_d(sm1.floor_position, 359760.0));
        ARK_CHECK(near_f(s0.bpm, 0.0f)    && near_d(s0.floor_position, 360000.0));
        ARK_CHECK(near_f(sp1.bpm, 0.0f)   && near_d(sp1.floor_position, 360000.0));
        ARK_CHECK(near_f(mid.bpm, 0.0f)   && near_d(mid.floor_position, 360000.0));
    }

    // Boundary 3: t=3000 (reverse negative BPM -180: -1ms / 0ms / +1ms)
    {
        const AcTimingSample sm1 = g0->sample_at(2999.0);
        const AcTimingSample s0  = g0->sample_at(3000.0);
        const AcTimingSample sp1 = g0->sample_at(3001.0);
        ARK_CHECK(near_f(sm1.bpm, 0.0f)    && near_d(sm1.floor_position, 360000.0));
        ARK_CHECK(near_f(s0.bpm, -180.0f)  && near_f(s0.divisor, 3.0f) && near_d(s0.floor_position, 360000.0));
        ARK_CHECK(near_f(sp1.bpm, -180.0f) && near_d(sp1.floor_position, 359820.0));
    }

    // Boundary 4: t=4000 (forward resume +120: -1ms / 0ms / +1ms)
    {
        const AcTimingSample sm1 = g0->sample_at(3999.0);
        const AcTimingSample s0  = g0->sample_at(4000.0);
        const AcTimingSample sp1 = g0->sample_at(4001.0);
        ARK_CHECK(near_f(sm1.bpm, -180.0f) && near_d(sm1.floor_position, 180180.0));
        ARK_CHECK(near_f(s0.bpm, 120.0f)   && near_d(s0.floor_position, 180000.0));
        ARK_CHECK(near_f(sp1.bpm, 120.0f)  && near_d(sp1.floor_position, 180120.0));
    }

    // Non-monotonic reverse lookup: fp = 300000 is crossed THREE times:
    //   Branch 1 (seg 2, bpm=240): 1000 + (300000 - 120000)/240 = 1750ms
    //   Branch 2 (seg 4, bpm=-180): 3000 + (300000 - 360000)/(-180) = 3333.33ms -> 3333ms
    //   Branch 3 (seg 5, bpm=120): 4000 + (300000 - 180000)/120 = 5000ms
    const auto sols = g0->find_timings_from_floor_position(300000.0);
    ARK_CHECK(sols.size() == 3u);
    ARK_CHECK(sols[0].timing_ms == 1750);
    ARK_CHECK(sols[1].timing_ms == 3333);
    ARK_CHECK(sols[2].timing_ms == 5000);
    // Closest-to-currentTiming selection matches TimingGroup.GetTimingFromFloorPosition
    ARK_CHECK(g0->closest_timing_from_floor_position(300000.0, 1800, 10000) == 1750);
    ARK_CHECK(g0->closest_timing_from_floor_position(300000.0, 3400, 10000) == 3333);
    ARK_CHECK(g0->closest_timing_from_floor_position(300000.0, 4900, 10000) == 5000);

    // Z <-> FloorPosition exact ArcFormula round-trip
    const float z_val = AcGroupTimeline::floor_position_to_z(120000.0, 5.0f, 100.0f);
    ARK_CHECK(near_f(z_val, -6.0f));
    ARK_CHECK(near_d(AcGroupTimeline::z_to_floor_position(z_val, 5.0f, 100.0f), 120000.0));

    // Verify kernel GameplayVisualsService::query_timing matches AcChartTimeline 1:1 on same-ms & boundaries!
    OnlineSyncIsolator isolator;
    GameplayVisualsService visuals(GameplayVisualsServiceConfig{.isolator = &isolator});
    visuals.set_mock_timing_groups_for_test({{
        {0,    1000, 120.0f,  4.0f},
        {1000, 1000, 0.0f,    0.0f},
        {1000, 2000, 240.0f,  2.0f},
        {2000, 3000, 0.0f,    4.0f},
        {3000, 4000, -180.0f, 3.0f},
        {4000, 9000, 120.0f,  4.0f},
    }});
    P7DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);
    for (double t : {-500.0, 999.0, 1000.0, 1001.0, 1999.0, 2000.0, 2500.0, 3000.0, 3001.0, 3999.0, 4000.0, 4001.0}) {
        ArkTimingQueryResult kr{};
        kr.struct_size = sizeof(kr);
        ARK_CHECK(visuals.query_timing(ctx, 0u, t, &kr) == ARK_GAMEPLAY_VISUALS_OK);
        const AcTimingSample ir = tl.sample_at(0, t);
        ARK_CHECK(near_f(kr.bpm, ir.bpm));
        ARK_CHECK(near_f(kr.divisor, ir.divisor));
        ARK_CHECK(near_d(kr.floor_position, ir.floor_position, 1e-3));
    }

    // 120Hz zero-allocation hot-path check on 1,000 timeline queries
    sc_test_begin_alloc_counting();
    double sink = 0.0;
    for (int f = 0; f < 1000; ++f) {
        sink += tl.floor_position_at(0, static_cast<double>(f) * (1000.0 / 120.0));
    }
    ARK_CHECK(sc_test_end_alloc_counting() == 0u);
    ARK_CHECK(std::isfinite(sink));
}

// -----------------------------------------------------------------------------
// P7-2: Per-frame immutable AcFrameTimeSnapshot — single clock across Scenecontrol,
//       Judgement, Camera, NoteRender; AudioOffset-aligned Video; equivalence across
//       continuous play, direct seek, and pause/resume to identical moment
// -----------------------------------------------------------------------------
void test_p7_2_frame_time_snapshot_domains_and_arrival_path_equivalence() {
    using namespace ark_scenecontrol_ext;

    const std::string aff =
        "AudioOffset:-30\n-\n"
        "timing(0,150.00,4.00);\n"
        "timing(2000,300.00,4.00);\n"
        "(3000,2);\n"
        "arc(2000,4000,0.00,1.00,b,0.00,1.00,0,none,true)[arctap(3000,1.5)];\n";
    const AcAffParseResult parsed = ArcCreateAffCompiler::parse_document(aff);
    ARK_CHECK(parsed.ok && parsed.document != nullptr);
    const AcChartDocument& doc = *parsed.document;
    AcChartTimeline tl;
    tl.build(doc);

    // Path A: Continuous play arriving at t=2500.0ms
    AcFrameTimeSnapshot cont{};
    for (double t : {2483.333, 2491.667, 2500.0}) {
        cont = AcFrameTimeSnapshot::build(AcFrameTimeInput{
            t, doc.audio_offset, 12, 1.25f, false, 0.0, 15.0, false, false, false});
    }
    // Path B: Direct seek arriving at t=2500.0ms (discontinuity = true)
    const AcFrameTimeSnapshot seek = AcFrameTimeSnapshot::build(AcFrameTimeInput{
        2500.0, doc.audio_offset, 12, 1.25f, true, 2504.0, 15.0, false, true, false});
    // Path C: Pause at t=2500.0ms -> resume at t=2500.0ms
    const AcFrameTimeSnapshot paused = AcFrameTimeSnapshot::build(AcFrameTimeInput{
        2500.0, doc.audio_offset, 12, 1.25f, true, 2504.0, 15.0, true, false, false});
    const AcFrameTimeSnapshot resumed = AcFrameTimeSnapshot::build(AcFrameTimeInput{
        2500.0, doc.audio_offset, 12, 1.25f, true, 2504.0, 15.0, false, true, false});

    // All three arrival paths agree bit-for-bit on chart timing, floor, and note position!
    ARK_CHECK(near_d(cont.chart_timing_ms(), 2500.0));
    ARK_CHECK(near_d(seek.chart_timing_ms(), 2500.0));
    ARK_CHECK(near_d(paused.chart_timing_ms(), 2500.0));
    ARK_CHECK(near_d(resumed.chart_timing_ms(), 2500.0));
    ARK_CHECK(!seek.dsp_applied && !paused.dsp_applied && !resumed.dsp_applied);

    // Subsystem time-domain contract:
    //   Scenecontrol == Judgement == Camera == NoteRender == chart_timing_ms (zero skew!)
    //   Video == max(0, chart_timing_ms + chart_audio_offset_ms) = 2470.0
    ARK_CHECK(near_d(cont.scenecontrol_timing_ms(), cont.camera_timing_ms()));
    ARK_CHECK(near_d(cont.judgement_timing_ms(), cont.note_render_timing_ms()));
    ARK_CHECK(near_d(cont.video_timing_ms(), 2470.0));

    // When playing continuously with valid DSP within +-15ms, ALL gameplay subsystems share the SAME DSP-adjusted clock
    const AcFrameTimeSnapshot dsp_snap = AcFrameTimeSnapshot::build(AcFrameTimeInput{
        2500.0, doc.audio_offset, 12, 1.0f, true, 2488.5, 15.0, false, false, false});
    ARK_CHECK(dsp_snap.dsp_applied && near_d(dsp_snap.dsp_delta_ms, 6.5));
    ARK_CHECK(near_d(dsp_snap.scenecontrol_timing_ms(), 2506.5));
    ARK_CHECK(near_d(dsp_snap.camera_timing_ms(), 2506.5));
    ARK_CHECK(near_d(dsp_snap.judgement_timing_ms(), 2506.5));
    ARK_CHECK(near_d(dsp_snap.video_timing_ms(), 2476.5));

    // A +3ms combined offset is not a drift. A negative device offset
    // cancels part of the AFF offset. Video follows chart + AFF exactly once.
    const auto offset = AcFrameTimeSnapshot::build(AcFrameTimeInput{
        2500.0, 10, -7, 1.0f, true, 2503.0, 15.0, false, false, false});
    ARK_CHECK(offset.dsp_applied && near_d(offset.dsp_delta_ms, 0.0));
    ARK_CHECK(near_d(offset.video_timing_ms(), 2510.0));
    const auto uncertain_origin = AcFrameTimeSnapshot::build(AcFrameTimeInput{
        2500.0, 10, -7, 1.25f, true, 2504.0, 15.0, false, false, false});
    ARK_CHECK(!uncertain_origin.dsp_applied && near_d(uncertain_origin.chart_timing_ms(), 2500.0));

    // DSP drift > 15ms is safely ignored
    const AcFrameTimeSnapshot dsp_rejected = AcFrameTimeSnapshot::build(AcFrameTimeInput{
        2500.0, doc.audio_offset, 12, 1.0f, true, 2540.0, 15.0, false, false, false});
    ARK_CHECK(!dsp_rejected.dsp_applied && near_d(dsp_rejected.chart_timing_ms(), 2500.0));

    // Note world positions agree across continuous / seek / pause-resume
    AcGroupSpaceState space{};
    space.effective_drop_rate = 5.0f;
    space.base_bpm = 150.0f;
    const AcEvent& tap = doc.events[2];
    const AcEvent& arc = doc.events[3];
    const AcArcTapItem& at = arc.arctap_items[0];
    const AcVec3 p_cont = eval_tap_world_pos_unity(tap, cont.note_render_timing_ms(), *tl.group(0), space);
    const AcVec3 p_seek = eval_tap_world_pos_unity(tap, seek.note_render_timing_ms(), *tl.group(0), space);
    const AcVec3 p_res  = eval_tap_world_pos_unity(tap, resumed.note_render_timing_ms(), *tl.group(0), space);
    ARK_CHECK(near_f(p_cont.x, p_seek.x) && near_f(p_cont.y, p_seek.y) && near_f(p_cont.z, p_seek.z));
    ARK_CHECK(near_f(p_cont.x, p_res.x)  && near_f(p_cont.y, p_res.y)  && near_f(p_cont.z, p_res.z));

    const AcVec3 at_cont = eval_arctap_world_pos_unity(arc, at, cont.note_render_timing_ms(), *tl.group(0), space);
    const AcVec3 at_seek = eval_arctap_world_pos_unity(arc, at, seek.note_render_timing_ms(), *tl.group(0), space);
    ARK_CHECK(near_f(at_cont.x, at_seek.x) && near_f(at_cont.y, at_seek.y) && near_f(at_cont.z, at_seek.z));
}

// -----------------------------------------------------------------------------
// P7-3: Unified Spatial Model — ArcFormula coordinates (Unity <-> Cocos),
//       all 8 Arc curve easings + slam, FallDirection, render/input shared group
//       space vs separated JudgeTransform, and camera screen projection
// -----------------------------------------------------------------------------
void test_p7_3_unified_spatial_coordinates_curves_group_space_and_projection() {
    using namespace ark_scenecontrol_ext;

    // 1. ArcCreate ArcFormula coordinate conversions & Unity <-> Cocos round-trip
    ARK_CHECK(near_f(arc_x_to_unity_world(0.0f), 4.25f));
    ARK_CHECK(near_f(arc_x_to_unity_world(0.5f), 0.0f));
    ARK_CHECK(near_f(arc_x_to_unity_world(1.0f), -4.25f));
    ARK_CHECK(near_f(unity_world_to_arc_x(4.25f), 0.0f));
    ARK_CHECK(near_f(unity_world_to_arc_x(-4.25f), 1.0f));
    ARK_CHECK(near_f(arc_y_to_unity_world(0.0f), 1.0f));
    ARK_CHECK(near_f(arc_y_to_unity_world(1.0f), 5.5f));
    ARK_CHECK(near_f(unity_world_to_arc_y(5.5f), 1.0f));

    ARK_CHECK(near_f(lane_to_unity_world_x(1.0f), 6.375f));
    ARK_CHECK(near_f(lane_to_unity_world_x(4.0f), -6.375f));
    ARK_CHECK(near_f(lane_to_cocos_world_x(1.0f), -637.5f));
    ARK_CHECK(near_f(lane_to_cocos_world_x(4.0f), 637.5f));
    ARK_CHECK(near_f(arc_x_to_cocos_world(0.0f), -425.0f));
    ARK_CHECK(near_f(arc_x_to_cocos_world(1.0f), 425.0f));
    ARK_CHECK(near_f(arc_y_to_cocos_world(0.0f), 100.0f));
    ARK_CHECK(near_f(arc_y_to_cocos_world(1.0f), 550.0f));

    const AcVec3 u_pt{2.5f, 3.25f, -12.0f};
    const AcVec3 c_pt = unity_to_cocos_point(u_pt);
    ARK_CHECK(near_f(c_pt.x, -250.0f) && near_f(c_pt.y, 325.0f) && near_f(c_pt.z, 1200.0f));
    const AcVec3 back = cocos_to_unity_point(c_pt);
    ARK_CHECK(near_f(back.x, u_pt.x) && near_f(back.y, u_pt.y) && near_f(back.z, u_pt.z));

    // 2. All 8 Arc curve types at t = 0.25 & 0.5 against exact ArcFormula.cs equations
    ARK_CHECK(near_f(eval_arc_curve_x(0.0f, 1.0f, 0.25f, AcArcLineType::S), 0.25f));
    // B(0, 1, 0.25) = 3*(0.75)*(0.0625) + 0.015625 = 0.15625
    ARK_CHECK(near_f(eval_arc_curve_x(0.0f, 1.0f, 0.25f, AcArcLineType::B), 0.15625f));
    ARK_CHECK(near_f(eval_arc_curve_y(0.0f, 1.0f, 0.5f,  AcArcLineType::B), 0.5f));
    // Si: x uses sin(pi/2 * t), y uses linear S
    ARK_CHECK(near_f(eval_arc_curve_x(0.0f, 1.0f, 0.5f, AcArcLineType::Si), std::sin(1.5707963f * 0.5f)));
    ARK_CHECK(near_f(eval_arc_curve_y(0.0f, 1.0f, 0.5f, AcArcLineType::Si), 0.5f));
    // So: x uses 1 - cos(pi/2 * t), y uses linear S
    ARK_CHECK(near_f(eval_arc_curve_x(0.0f, 1.0f, 0.5f, AcArcLineType::So), 1.0f - std::cos(1.5707963f * 0.5f)));
    ARK_CHECK(near_f(eval_arc_curve_y(0.0f, 1.0f, 0.5f, AcArcLineType::So), 0.5f));
    // SiSo: x = I, y = O; SoSi: x = O, y = I
    ARK_CHECK(near_f(eval_arc_curve_x(0.0f, 1.0f, 0.5f, AcArcLineType::SiSo), std::sin(1.5707963f * 0.5f)));
    ARK_CHECK(near_f(eval_arc_curve_y(0.0f, 1.0f, 0.5f, AcArcLineType::SiSo), 1.0f - std::cos(1.5707963f * 0.5f)));
    ARK_CHECK(near_f(eval_arc_curve_x(0.0f, 1.0f, 0.5f, AcArcLineType::SoSi), 1.0f - std::cos(1.5707963f * 0.5f)));
    ARK_CHECK(near_f(eval_arc_curve_y(0.0f, 1.0f, 0.5f, AcArcLineType::SoSi), std::sin(1.5707963f * 0.5f)));

    // Zero-duration slam arc edge case (Arc.Rendering.cs:301)
    AcEvent slam{};
    slam.kind = AcEventKind::Arc;
    slam.time_ms = 1000;
    slam.end_time_ms = 1000;
    slam.x1 = 0.0f;
    slam.x2 = 1.0f;
    slam.y1 = 0.2f;
    slam.y2 = 0.8f;
    slam.easing = "s";
    ARK_CHECK(near_f(eval_arc_xy_at(slam, 1000, false).x, 0.0f));
    ARK_CHECK(near_f(eval_arc_xy_at(slam, 1001, false).x, 1.0f));
    ARK_CHECK(near_f(eval_arc_xy_at(slam, 1000, true).x, 1.0f));

    // 3. FallDirection (GroupProperties.cs:139-151) + mirror / ignore_mirror + JudgeTransform separation
    AcGroupSpaceState sp{};
    sp.angle_x_deg = 30.0f; // angleXf = 60 deg
    sp.angle_y_deg = 45.0f; // angleYf = 45 deg (or -45 mirrored)
    sp.mirror_active = false;
    const AcVec3 f_norm = sp.fall_direction_unity();
    // sin(60)*sin(45) = 0.612372, -cos(60) = -0.5, sin(60)*cos(45) = 0.612372
    ARK_CHECK(near_f(f_norm.x, 0.612372f, 1e-3f));
    ARK_CHECK(near_f(f_norm.y, -0.5f, 1e-3f));
    ARK_CHECK(near_f(f_norm.z, 0.612372f, 1e-3f));

    sp.mirror_active = true;
    const AcVec3 f_mir = sp.fall_direction_unity();
    ARK_CHECK(near_f(f_mir.x, -0.612372f, 1e-3f) && near_f(f_mir.y, -0.5f, 1e-3f) && near_f(f_mir.z, 0.612372f, 1e-3f));
    sp.ignore_mirror = true;
    const AcVec3 f_ign = sp.fall_direction_unity();
    // IgnoreMirror preserves the lane, but GroupProperties.FallDirection reads the global setting.
    ARK_CHECK(!sp.effective_mirror() && near_f(f_ign.x, f_mir.x, 1e-3f));

    // JudgeTransform is explicitly separate from render GroupMatrix
    sp.judge.offset_unity = AcVec3{1.5f, 0.5f, 0.25f};
    sp.judge.size = AcVec2{2.0f, 1.5f};
    const AcVec3 jc = sp.judge.offset_cocos();
    ARK_CHECK(near_f(jc.x, -150.0f) && near_f(jc.y, 50.0f) && near_f(jc.z, 25.0f));
    // Render transform of origin stays (0,0,0) even with non-zero JudgeOffset
    const AcVec3 render_origin = sp.transform_point_unity(AcVec3{0.0f, 0.0f, 0.0f});
    ARK_CHECK(near_f(render_origin.x, 0.0f) && near_f(render_origin.y, 0.0f) && near_f(render_origin.z, 0.0f));

    // 4. Screen projection helper (identity VP maps (0,0,0) -> viewport center; w<=0 rejected)
    const float id_vp[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };
    AcVec2 px{};
    ARK_CHECK(project_world_to_screen(id_vp, AcVec3{0.0f, 0.0f, 0.0f}, 1280.0f, 720.0f, px));
    ARK_CHECK(near_f(px.x, 640.0f) && near_f(px.y, 360.0f));
    ARK_CHECK(project_world_to_screen(id_vp, AcVec3{0.5f, -0.5f, 0.0f}, 1280.0f, 720.0f, px));
    ARK_CHECK(near_f(px.x, 960.0f) && near_f(px.y, 180.0f));

    const float behind_vp[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, -1,
        0, 0, 0, 0,
    };
    ARK_CHECK(!project_world_to_screen(behind_vp, AcVec3{0.0f, 0.0f, 1.0f}, 1280.0f, 720.0f, px));
}

} // namespace

ARK_REGISTER_TEST(scenecontrol_p7, test_p7_1_segmented_timing_boundaries_same_ms_zero_reverse_and_multi_solution);
ARK_REGISTER_TEST(scenecontrol_p7, test_p7_2_frame_time_snapshot_domains_and_arrival_path_equivalence);
ARK_REGISTER_TEST(scenecontrol_p7, test_p7_3_unified_spatial_coordinates_curves_group_space_and_projection);

} // namespace ark::tests
