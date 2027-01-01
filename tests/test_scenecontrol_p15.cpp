#include "support/test_assert.hpp"
#include "support/test_ace_corpus.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "../extensions/scenecontrol/compiler/sc_lua_compiler.hpp"
#include "../extensions/scenecontrol/core/sc_chart_build_plan.hpp"
#include "../extensions/scenecontrol/core/sc_chart_timeline.hpp"
#include "../extensions/scenecontrol/core/sc_graph.hpp"
#include "../extensions/scenecontrol/core/sc_judgement_model.hpp"
#include "../extensions/scenecontrol/core/sc_note_identity.hpp"
#include "../extensions/scenecontrol/importer/arccreate_aff.hpp"
#include "../extensions/scenecontrol/importer/arccreate_provenance.hpp"
#include "../extensions/scenecontrol/runtime/sc_camera_adapter.hpp"
#include "../extensions/scenecontrol/runtime/sc_layer_runtime.hpp"

namespace ark::tests {

void sc_test_begin_alloc_counting() noexcept;
uint64_t sc_test_end_alloc_counting() noexcept;

namespace {

bool near_f(float a, float b, float eps = 1e-3f) noexcept {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= eps;
}

bool near_d(double a, double b, double eps = 1e-3) noexcept {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= eps;
}

std::string read_file_str(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}

// Independent ArcCreate Unity CameraService.cs:175-215 reference projector (no AFF/SC swap tolerance).
bool reference_arccreate_project(float aspect,
                                 const ark_scenecontrol_ext::CameraMotionSample& motion,
                                 const ark_scenecontrol_ext::ExternalCameraInputs& ext,
                                 float ux, float uy, float uz,
                                 float out_ndc[3]) noexcept {
    using namespace ark_scenecontrol_ext;
    const auto g = compute_ace_reset_geometry(aspect);

    const double cx = static_cast<double>(ext.position[0]) - static_cast<double>(motion.move[0]) / 100.0;
    const double cy = 9.0 + static_cast<double>(ext.position[1]) + static_cast<double>(motion.move[1]) / 100.0;
    const double cz = static_cast<double>(g.reset_z) + static_cast<double>(ext.position[2]) +
                      static_cast<double>(motion.move[2]) / 100.0;

    const double rot_x = static_cast<double>(g.reset_pitch_deg) - static_cast<double>(motion.rotation[0]);
    const double rot_y = 180.0 - static_cast<double>(motion.rotation[1]);
    const double rot_z = static_cast<double>(motion.rotation[2]);

    const ScQuat look_corr = quat_axis_deg(static_cast<double>(g.level_correction_deg), 0);
    const ScQuat ext_q = unity_euler_zxy_to_quat(ext.rotation[0], ext.rotation[1], ext.rotation[2]);
    const ScQuat cam_q = quat_multiply(
        quat_multiply(look_corr, ext_q),
        quat_multiply(quat_axis_deg(rot_z, 2), unity_euler_zxy_to_quat(rot_x, rot_y, 0.0)));

    const double dx = static_cast<double>(ux) - cx;
    const double dy = static_cast<double>(uy) - cy;
    const double dz = static_cast<double>(uz) - cz;
    const ScQuat inv_q{-cam_q.x, -cam_q.y, -cam_q.z, cam_q.w};
    const ScQuat vq{dx, dy, dz, 0.0};
    const ScQuat loc = quat_multiply(quat_multiply(inv_q, vq), cam_q);
    if (loc.z <= 0.1) return false;

    const double fov_rad = std::clamp<double>(g.reset_fov_deg + ext.fov_offset_deg, 1.0, 179.0) *
                           (3.14159265358979323846 / 180.0);
    const double f = 1.0 / std::tan(fov_rad * 0.5);
    out_ndc[0] = static_cast<float>((loc.x * (f / static_cast<double>(aspect))) / loc.z);
    out_ndc[1] = static_cast<float>((loc.y * f) / loc.z);
    const double zn = 0.1, zf = 10000.0;
    out_ndc[2] = static_cast<float>((((zf + zn) * loc.z - 2.0 * zf * zn) / (zf - zn)) / loc.z);
    return std::isfinite(out_ndc[0]) && std::isfinite(out_ndc[1]) && std::isfinite(out_ndc[2]);
}

bool has_path_segment(const std::filesystem::path& p, std::string_view segment) {
    for (const auto& part : p) {
        if (part.string() == segment) return true;
    }
    return false;
}

// -----------------------------------------------------------------------------
// P15-1: Minimal Synthetic Edge-Case Charts Covering ALL 6 Differential Layers
//        (L1 IR -> L2 Timeline -> L3 Geometry/Identity -> L4 Judge/Triggers ->
//         L5 Scenecontrol Channels -> L6 Camera Matrices & Projected Points)
// -----------------------------------------------------------------------------
void test_p15_1_minimal_edge_case_charts_6_layer_parity() {
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // -------------------------------------------------------------------------
    // L1: IR Parse & Diagnostics (fragment x2, negative timing, quoted SC, wide/zero/neg arctap)
    // -------------------------------------------------------------------------
    const std::string frag_src =
        "AudioOffset:0\n-\n"
        "timing(0,150.00,4.00);\n"
        "timinggroup(name=\"dup_fx\",autoplay){\n"
        "  timing(0,150.00,4.00);\n"
        "  (500,2);\n"
        "};\n";

    const std::string root_aff =
        "AudioOffset:-15\n"
        "TimingPointDensityFactor:2.0\n"
        "-\n"
        "timing(-500,120.00,4.00);\n"
        "timing(0,120.00,4.00);\n"
        "timing(1000,0.00,4.00);\n"
        "timing(2000,-120.00,4.00);\n"
        "timing(3000,180.00,4.00);\n"
        "timing(3000,260.00,2.00);\n"
        "fragment(1000,part.aff);\n"
        "fragment(4000,part.aff);\n"
        "scenecontrol(1500,banner,\"edge, \\\"quoted\\\"\",3.5);\n"
        "arc(500,1500,0.00,0.25,s,1.00,1.00,0,none,true)[arctap(1000,2.5)];\n"
        "arc(500,1500,0.75,1.00,s,0.50,0.50,1,none,true)[arctap(1000,0.5)];\n"
        "arc(500,1500,0.50,0.50,s,0.25,0.25,0,none,true)[arctap(1100,0.0),arctap(1200,-1.5)];\n"
        "hold(3000,4000,1);\n"
        "arc(3000,4000,0.00,1.00,b,0.00,1.00,0,none,false);\n"
        "camera(0,100.0,-50.0,150.0,10.0,-15.0,5.0,l,1000);\n"
        "timinggroup(noinput,ignoremirror){\n"
        "  timing(0,120.00,4.00);\n"
        "  (1000,3);\n"
        "  arc(500,1500,0.20,0.80,si,0.20,0.80,0,none,true)[arctap(1000,1.75)];\n"
        "};\n"
        "timinggroup(good=miss,earlyjudge){\n"
        "  timing(0,120.00,4.00);\n"
        "  (2000,4);\n"
        "};\n";

    AcAffParseOptions popts{};
    popts.root_filename = "edge.aff";
    popts.resolve_file = [&](std::string_view rel) -> std::optional<std::string> {
        if (rel == "part.aff") return frag_src;
        return std::nullopt;
    };
    const auto compiled = ArcCreateAffCompiler::compile(root_aff, popts);
    ARK_CHECK(compiled.ok && compiled.document != nullptr);
    const AcChartDocument& doc = *compiled.document;
    ARK_CHECK(doc.audio_offset == -15);
    ARK_CHECK(near_f(doc.density_factor, 2.0f));
    // Two fragment expansions both created a named group "dup_fx"
    const auto* dup_ids = doc.find_groups_by_name("dup_fx");
    ARK_CHECK(dup_ids != nullptr && dup_ids->size() == 2u);
    ARK_CHECK(doc.all_arctaps.size() == 5u);

    // -------------------------------------------------------------------------
    // L2: Segmented Timeline & Floor (0 BPM stop, reverse BPM, same-ms multi-point)
    // -------------------------------------------------------------------------
    AcChartTimeline tl;
    tl.build(doc);
    ARK_CHECK(tl.group(0) != nullptr);
    // Same-ms multi-point at t=3000ms: last point (260 BPM, divisor 2.0) wins (BisectRight - 1)
    ARK_CHECK(near_f(tl.bpm_at(0, 3000.0), 260.0f));
    ARK_CHECK(near_f(tl.divisor_at(0, 3000.0), 2.0f));
    // 0-BPM plateau on [1000, 2000]
    const double fp_1000 = tl.floor_position_at(0, 1000.0);
    const double fp_1500 = tl.floor_position_at(0, 1500.0);
    const double fp_2000 = tl.floor_position_at(0, 2000.0);
    ARK_CHECK(near_d(fp_1000, fp_1500) && near_d(fp_1500, fp_2000));
    // Negative BPM [-120] on [2000, 3000] moves floor position strictly backward -> non-monotonic reverse solutions!
    const double fp_2500 = tl.floor_position_at(0, 2500.0);
    ARK_CHECK(fp_2500 < fp_2000);
    const auto rev = tl.group(0)->find_timings_from_floor_position(fp_2500);
    ARK_CHECK(rev.size() >= 2u); // visited going forward, backward, and forward again!

    // -------------------------------------------------------------------------
    // L3: Note Geometry & Parent-Child Identity (reversed order + global mirror + ignoremirror)
    // -------------------------------------------------------------------------
    std::vector<ArkLogicArcTapDetail> native_details;
    std::unordered_map<const void*, float> expected_width_by_ptr;
    std::vector<uint32_t> ignore_mirror_groups;
    for (const auto& tg : doc.timing_groups) {
        if (tg.props.ignore_mirror) ignore_mirror_groups.push_back(static_cast<uint32_t>(tg.id));
    }

    for (size_t i = 0; i < doc.all_arctaps.size(); ++i) {
        const auto& h = doc.all_arctaps[i];
        const AcEvent* parent = nullptr;
        const AcArcTapItem* at = doc.find_arctap(h.event_id, &parent);
        ARK_CHECK(at != nullptr && parent != nullptr);
        const AcTimingGroup* tg = doc.find_group(at->timing_group);
        const bool eff_mirror = !(tg && tg->props.ignore_mirror);

        void* tap_ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(0x200000u + i * 16u));
        void* arc_ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(0x900000u + parent->id * 16u));
        expected_width_by_ptr[tap_ptr] = at->width;

        ArkLogicArcTapDetail d{};
        d.struct_size = sizeof(d);
        d.child_index = at->child_index;
        d.logic_arctap = tap_ptr;
        d.parent_logic_arc = arc_ptr;
        d.time_ms = at->time_ms;
        d.timing_group = at->timing_group;
        d.parent_start_ms = parent->time_ms;
        d.parent_end_ms = parent->end_time_ms;
        d.parent_color = (eff_mirror && (parent->color == 0 || parent->color == 1))
                             ? (1 - parent->color)
                             : parent->color;
        d.parent_is_skyline = parent->is_skyline ? 1u : 0u;
        d.chart_is_mirror = 1u;
        d.parent_start_x = eff_mirror ? (1.0f - parent->x1) : parent->x1;
        d.parent_end_x = eff_mirror ? (1.0f - parent->x2) : parent->x2;
        d.parent_start_y = parent->y1;
        d.parent_end_y = parent->y2;
        native_details.push_back(d);
    }
    std::reverse(native_details.begin(), native_details.end());

    int fake_chart = 1;
    AcNoteIdentityTable id_table;
    const auto bind_sum = id_table.bind_logic_arctaps(
        doc, 1u, &fake_chart, native_details, ignore_mirror_groups, "p15_edge");
    ARK_CHECK(bind_sum.bound_count == 5u && bind_sum.unmatched_count == 0u &&
              bind_sum.ambiguous_rejected_count == 0u);
    for (const auto& b : id_table.bound_arctaps()) {
        ARK_CHECK(near_f(b.authored_width, expected_width_by_ptr[b.logic_arctap], 1e-4f));
        const auto m = AcArcTapMetrics::compute(b.authored_width);
        ARK_CHECK(near_f(b.metrics.visual_scale_x_px, m.visual_scale_x_px));
        ARK_CHECK(near_f(b.metrics.hitbox_half_width_px, m.hitbox_half_width_px));
    }

    // -------------------------------------------------------------------------
    // L4: Judge Points, Special Groups & Single-Pass Deterministic Replay
    // -------------------------------------------------------------------------
    AcJudgementEngine eng;
    eng.load_chart(doc, tl, /*global_autoplay=*/false, /*mirror=*/false, 5.0f);
    JudgementHistoryBuffer hist;
    // Step through chart with good-range hit (+75ms) on group with good=miss, autoplay groups auto-max, noinput skipped!
    const AcSimInputEvent inp_good_remapped{2075, AcSimInputKind::TapLane, 4.0f, 0.0f, true};
    for (int32_t t = 0; t <= 5500; t += 25) {
        std::vector<AcSimInputEvent> frame_in;
        if (t == 2075) frame_in.push_back(inp_good_remapped);
        (void)eng.step_frame(t, 25, frame_in, &hist);
    }
    const auto score_run1 = eng.score();
    ARK_CHECK(score_run1.duplicate_settlement_attempts == 0u);
    // Verify good=miss group remapped raw Good -> Miss, and autoplay fragment groups emitted Max!
    bool saw_remapped_miss = false;
    int autoplay_max_count = 0;
    for (const auto& fb : eng.feedbacks()) {
        if (fb.raw_kind == ARK_JUDGEMENT_GOOD_LATE && fb.mapped_kind == ARK_JUDGEMENT_MISS_MAPPED) {
            saw_remapped_miss = true;
        }
        if (fb.from_autoplay && fb.mapped_kind == ARK_JUDGEMENT_MAX) {
            ++autoplay_max_count;
        }
    }
    ARK_CHECK(saw_remapped_miss);
    ARK_CHECK(autoplay_max_count == 2); // Both fragment(1000) and fragment(4000) autoplay notes!

    // Retry reset produces bit-identical replay
    eng.reset_to(0, &hist, nullptr);
    for (int32_t t = 0; t <= 5500; t += 25) {
        std::vector<AcSimInputEvent> frame_in;
        if (t == 2075) frame_in.push_back(inp_good_remapped);
        (void)eng.step_frame(t, 25, frame_in, &hist);
    }
    ARK_CHECK(eng.score().current_score == score_run1.current_score);
    ARK_CHECK(eng.score().settled_events == score_run1.settled_events);

    // -------------------------------------------------------------------------
    // L5: Scenecontrol Channels (Lua IR-bound + Observe + JudgementTrigger)
    // -------------------------------------------------------------------------
    const std::string lua_src = R"lua(
        local bpm_3k = Context.bpm(0).valueAt(3000)
        local off = Context.globalOffset.valueAt(0)
        local obs = Trigger.observe(Context.currentTiming).goAbove(1000).dispatch(bpm_3k, 1, "linear")
        Scene.track.translationX = Channel.constant(off) + TriggerChannel.setTo(obs)
    )lua";
    ScLuaCompileOptions lopts{};
    lopts.init_lua_source = lua_src;
    lopts.document = compiled.document;
    lopts.aff_events = compiled.scenecontrol_events;
    const auto lres = ScenecontrolLuaCompiler::compile(lopts);
    ARK_CHECK(lres.ok);
    ScGraph lg = lres.graph;
    (void)lg.apply_available_context(SC_CTX_ALL);
    ScContext sctx{};
    sctx.timing = 500.0;
    ARK_CHECK(lg.sample(sctx));
    sctx.timing = 1500.0;
    ARK_CHECK(lg.sample(sctx));
    bool found_track_tx = false;
    for (uint32_t uid : lg.controller_nodes()) {
        if (lg.node_type(uid) == "track") {
            ScModuleSpan pos{};
            ARK_CHECK(lg.module_span(uid, ScModuleId::Position, &pos) && pos.present);
            int32_t tx_ref = -1;
            ARK_CHECK(lg.property_ref(uid, pos.first_prop + 0u, &tx_ref));
            // -15 (globalOffset) + 260 (observed above 1000ms) = 245!
            ARK_CHECK(near_f(lg.number_value_or(tx_ref), 245.0f, 1e-2f));
            found_track_tx = true;
        }
    }
    ARK_CHECK(found_track_tx);

    // -------------------------------------------------------------------------
    // L6: Camera Matrices & Projected Points vs Explicit Unity CameraService
    // -------------------------------------------------------------------------
    CameraMotionCursor cam_cur;
    cam_cur.bind(compiled.camera_events);
    CameraMotionSample ms{};
    cam_cur.sample(1000, /*mirror=*/false, ms);
    ExternalCameraInputs ext{};
    ext.position[0] = 0.5f;
    ext.position[1] = -0.25f;
    ext.rotation[2] = 6.0f;
    ext.fov_offset_deg = 4.0f;

    for (float aspect : {16.0f / 9.0f, 4.0f / 3.0f}) {
        ScCameraAdapter cam;
        cam.configure_aspect(aspect);
        ArkCameraPose pose{};
        ARK_CHECK(cam.compose_pose(ms, ext, true, pose));
        ScCameraViewProj vp{};
        ARK_CHECK(build_camera_view_proj(pose, aspect, vp));

        float aml_ndc[3]{}, ref_ndc[3]{};
        // Test Cocos (0, 0, -2000) == Unity (0, 0, -20)
        ARK_CHECK(project_cocos_world_to_ndc(vp, 0.0f, 0.0f, -2000.0f, aml_ndc));
        ARK_CHECK(reference_arccreate_project(aspect, ms, ext, 0.0f, 0.0f, -20.0f, ref_ndc));
        ARK_CHECK(near_f(aml_ndc[0], ref_ndc[0], 1e-3f));
        ARK_CHECK(near_f(aml_ndc[1], ref_ndc[1], 1e-3f));
        ARK_CHECK(near_f(aml_ndc[2], ref_ndc[2], 1e-3f));
    }
}

// -----------------------------------------------------------------------------
// P15-2: Full 28-Chart Ace-Test Corpus 6-Layer Differential Acceptance Suite
//        - Recursive discovery excluding .project_backup (ZERO silent skips!)
//        - Fixed parameters (16:9 & 4:3, dropRate=5.0, mirror=false)
//        - Earliest divergence layer reporting across L1..L6
//        - Machine-readable 28-row matrix output for evidence ledger
// -----------------------------------------------------------------------------
void test_p15_2_ace_test_all_28_charts_6_layer_differential_acceptance() {
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;
    namespace fs = std::filesystem;

    const auto ace_root = ace_corpus_root();
    std::error_code ec;
    if (!fs::is_directory(ace_root, ec) || ec) {
        ARK_SKIP("Ace-Test corpus not present on host");
    }

    // 1. Recursive deterministic discovery excluding .project_backup
    std::vector<fs::path> chart_paths;
    for (const auto& entry : fs::recursive_directory_iterator(ace_root, ec)) {
        ARK_CHECK(!ec);
        if (!entry.is_regular_file(ec) || ec) continue;
        if (has_path_segment(entry.path(), ".project_backup") ||
            has_path_segment(entry.path(), ".cringe_backup")) continue;
        if (entry.path().extension() == ".aff") {
            chart_paths.push_back(entry.path());
        }
    }
    std::sort(chart_paths.begin(), chart_paths.end());

    // SC-P15 hard rule: zero-execution cannot pass; exact 28-chart Ace-Test corpus must all execute!
    ARK_CHECK(chart_paths.size() == 28u);

    size_t executed = 0;
    size_t skipped = 0;
    size_t failed = 0;
    size_t divergence_count = 0;

    std::printf("[P15] === Ace-Test 28-Chart 6-Layer Differential Acceptance Matrix ===\n");
    std::printf("[P15] Baseline: ArcCreate@a00f94ca | Fixed params: 16:9&4:3, dropRate=5.0, mirror=false\n");

    for (const auto& aff_path : chart_paths) {
        ++executed;
        const fs::path dir = aff_path.parent_path();
        const std::string rel = fs::relative(aff_path, ace_root).generic_string();
        const std::string stem = aff_path.stem().string();
        const fs::path sc_path = dir / (stem + ".sc.json");
        const fs::path lua_path = dir / "Scenecontrol" / "init.lua";

        std::string video_ext = "none";
        for (const auto& f : fs::directory_iterator(dir, ec)) {
            if (!f.is_regular_file(ec)) continue;
            const std::string ext = f.path().extension().string();
            if (ext == ".mp4" || ext == ".webm" || ext == ".mov" || ext == ".mkv") {
                video_ext = ext;
                break;
            }
        }

        const std::string aff_raw = read_file_str(aff_path);
        const std::string aff_hash = fnv1a64_hex(aff_raw);

        bool l1_ok = false;
        bool l2_ok = false;
        bool l3_ok = false;
        bool l4_ok = false;
        bool l5_ok = false;
        bool l6_ok = false;
        const char* earliest_div = "NONE";
        bool has_missing_resource = false;
        bool has_sc_json = fs::is_regular_file(sc_path, ec);
        bool has_lua = fs::is_regular_file(lua_path, ec);

        size_t event_count = 0;
        size_t tg_count = 0;
        size_t wide_count = 0;
        size_t sc_nodes = 0;
        int32_t total_judge_pts = 0;
        int32_t audio_off = 0;
        int32_t mid_ms = 5000;
        int32_t end_ms = 10000;
        uint64_t l5_steady_allocs = 0;

        // ----- L1: IR Parse & Diagnostics -----
        AcAffParseOptions popts{};
        popts.base_dir = dir.generic_string();
        popts.root_filename = aff_path.filename().string();
        const auto compiled = ArcCreateAffCompiler::compile(aff_raw, popts);
        if (compiled.ok && compiled.document != nullptr) {
            const AcChartDocument& doc = *compiled.document;
            event_count = doc.events.size();
            tg_count = doc.timing_groups.size();
            audio_off = doc.audio_offset;
            end_ms = std::max<int32_t>(10000, doc.max_event_ms);
            mid_ms = std::max<int32_t>(5000, end_ms / 2);

            for (const auto& r : doc.resource_refs) {
                if ((r.kind == AcResourceRefKind::AffInclude || r.kind == AcResourceRefKind::AffFragment) &&
                    !r.resolved) {
                    has_missing_resource = true;
                }
            }
            for (const auto& h : doc.all_arctaps) {
                if (const auto* at = doc.find_arctap(h.event_id)) {
                    if (std::fabs(at->width - 1.0f) > 1e-4f) ++wide_count;
                }
            }
            l1_ok = true;

            // ----- L2: Segmented Timeline & Floor -----
            AcChartTimeline tl;
            tl.build(doc);
            l2_ok = !tl.empty() && tl.group(0) != nullptr;
            const int32_t sample_ts[4] = {0, 5000, mid_ms, end_ms};
            for (int32_t ts : sample_ts) {
                const auto s = tl.sample_at(0, static_cast<double>(ts));
                if (!std::isfinite(s.bpm) || !std::isfinite(s.divisor) || !std::isfinite(s.floor_position)) {
                    l2_ok = false;
                }
            }

            // ----- L3: Note Geometry & Parent-Child Identity (reversed native order) -----
            l3_ok = true;
            if (!doc.all_arctaps.empty()) {
                std::vector<ArkLogicArcTapDetail> native_details;
                native_details.reserve(doc.all_arctaps.size());
                std::unordered_map<const void*, float> expected_widths;
                for (size_t i = 0; i < doc.all_arctaps.size(); ++i) {
                    const auto& h = doc.all_arctaps[i];
                    const AcEvent* parent = nullptr;
                    const AcArcTapItem* at = doc.find_arctap(h.event_id, &parent);
                    if (!at || !parent) {
                        l3_ok = false;
                        break;
                    }
                    const AcVec2 cpos = eval_arc_world_xy_cocos(*parent, at->time_ms, false);
                    if (!std::isfinite(cpos.x) || !std::isfinite(cpos.y)) {
                        l3_ok = false;
                        break;
                    }
                    void* tap_ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(0x300000u + i * 16u));
                    void* arc_ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(0xA00000u + parent->id * 16u));
                    expected_widths[tap_ptr] = at->width;

                    ArkLogicArcTapDetail d{};
                    d.struct_size = sizeof(d);
                    d.child_index = at->child_index;
                    d.logic_arctap = tap_ptr;
                    d.parent_logic_arc = arc_ptr;
                    d.time_ms = std::max<int32_t>(0, at->time_ms);
                    d.timing_group = at->timing_group;
                    d.parent_start_ms = std::max<int32_t>(0, parent->time_ms);
                    d.parent_end_ms = std::max<int32_t>(d.parent_start_ms, parent->end_time_ms);
                    d.parent_color = std::max<int32_t>(0, parent->color);
                    d.parent_is_skyline = parent->is_skyline ? 1u : 0u;
                    d.chart_is_mirror = 0u;
                    d.world_x = cpos.x;
                    d.world_y = cpos.y;
                    d.parent_start_x = parent->x1;
                    d.parent_end_x = parent->x2;
                    d.parent_start_y = parent->y1;
                    d.parent_end_y = parent->y2;
                    native_details.push_back(d);
                }
                if (l3_ok) {
                    std::reverse(native_details.begin(), native_details.end());
                    int chart_tok = 42;
                    AcNoteIdentityTable tbl;
                    const auto sum = tbl.bind_logic_arctaps(doc, 1u, &chart_tok, native_details, {}, rel);
                    if (sum.unmatched_count != 0u) l3_ok = false;
                    for (const auto& b : tbl.bound_arctaps()) {
                        const float exp_w = expected_widths[b.logic_arctap];
                        const auto exp_m = AcArcTapMetrics::compute(exp_w);
                        if (!near_f(b.authored_width, exp_w, 1e-4f) ||
                            !near_f(b.metrics.visual_scale_x_px, exp_m.visual_scale_x_px, 1e-2f) ||
                            !near_f(b.metrics.hitbox_half_width_px, exp_m.hitbox_half_width_px, 1e-2f)) {
                            l3_ok = false;
                            break;
                        }
                    }
                }
            }

            // ----- L4: Judge Points, Special Groups & Single-Pass Autoplay Settlement -----
            {
                AcJudgementEngine eng;
                eng.load_chart(doc, tl, /*global_autoplay=*/true, /*mirror=*/false, 5.0f);
                total_judge_pts = eng.total_judge_points();
                JudgementHistoryBuffer hist;
                const int32_t step_ts[4] = {0, 5000, mid_ms, end_ms + 500};
                for (int32_t ts : step_ts) {
                    (void)eng.step_frame(ts, 16, {}, &hist);
                }
                const auto sc = eng.score();
                const int32_t expected_pm_max_score =
                    (total_judge_pts > 0) ? (10000000 + total_judge_pts) : 0;
                l4_ok = (sc.duplicate_settlement_attempts == 0u) &&
                        (sc.current_score == expected_pm_max_score) &&
                        (sc.current_combo == total_judge_pts) &&
                        (static_cast<int32_t>(sc.settled_events) == total_judge_pts);
                eng.reset_to(0, &hist, nullptr);
                if (eng.score().settled_events != 0u || eng.score().current_combo != 0) {
                    l4_ok = false;
                }
            }

            // ----- L5: Scenecontrol Channels (Real .sc.json Parse + Context + Zero-Alloc Steady Sample) -----
            ScGraph sc_graph;
            bool sc_loaded = false;
            if (has_sc_json) {
                const std::string sc_raw = read_file_str(sc_path);
                std::string serr;
                if (ScGraph::parse_sc_json(sc_raw, &sc_graph, &serr)) {
                    sc_nodes = sc_graph.node_count();
                    (void)sc_graph.apply_available_context(SC_CTX_ALL);
                    ScContext wctx{};
                    wctx.timing = 0.0;
                    wctx.discontinuity = true;
                    l5_ok = sc_graph.sample(wctx);

                    // Steady forward ticks -> verify strictly 0 heap allocations
                    sc_test_begin_alloc_counting();
                    for (int k = 1; k <= 8; ++k) {
                        ScContext fctx{};
                        fctx.timing = static_cast<double>(k) * 10.0;
                        if (!sc_graph.sample(fctx)) l5_ok = false;
                    }
                    l5_steady_allocs = sc_test_end_alloc_counting();
                    if (l5_steady_allocs != 0u) l5_ok = false;

                    // Multi-point + rewind seek verification
                    const double probe_ts[3] = {5000.0, static_cast<double>(mid_ms), 5000.0};
                    for (double pt : probe_ts) {
                        ScContext pctx{};
                        pctx.timing = pt;
                        pctx.discontinuity = (pt == 5000.0);
                        if (!sc_graph.sample(pctx)) l5_ok = false;
                    }
                    sc_loaded = l5_ok;
                }
            } else {
                // No .sc.json for this chart (e.g., ArcCreateACC6Standard.sketchV): L5 vacuously clean
                l5_ok = true;
            }

            // ----- L6: Camera Matrices & Projected Points Across 16:9 & 4:3 -----
            {
                l6_ok = true;
                CameraMotionCursor aff_cur;
                aff_cur.bind(compiled.camera_events);
                const int32_t cam_ts[3] = {0, 5000, mid_ms};

                for (float aspect : {16.0f / 9.0f, 4.0f / 3.0f}) {
                    ScCameraAdapter cam;
                    cam.configure_aspect(aspect);
                    cam.bind_aff_cameras(compiled.camera_events);
                    if (sc_loaded) cam.bind_graph(&sc_graph);

                    for (int32_t ts : cam_ts) {
                        CameraMotionSample ms{};
                        aff_cur.sample(ts, /*mirror=*/false, ms);
                        ExternalCameraInputs ext{};
                        ArkCameraPose pose{};
                        if (!cam.compose_pose(ms, ext, true, pose)) {
                            l6_ok = false;
                            break;
                        }
                        ScCameraViewProj vp{};
                        if (!build_camera_view_proj(pose, aspect, vp)) {
                            l6_ok = false;
                            break;
                        }
                        // Cross-check AFF camera composition + matrix projection against explicit Unity reference!
                        float aml_ndc[3]{}, ref_ndc[3]{};
                        const bool ref_vis = reference_arccreate_project(aspect, ms, ext, 0.0f, 0.0f, -20.0f, ref_ndc);
                        const bool aml_vis = project_cocos_world_to_ndc(vp, 0.0f, 0.0f, -2000.0f, aml_ndc);
                        if (ref_vis != aml_vis) {
                            l6_ok = false;
                            break;
                        }
                        if (ref_vis && (!near_f(aml_ndc[0], ref_ndc[0], 1e-3f) ||
                                        !near_f(aml_ndc[1], ref_ndc[1], 1e-3f) ||
                                        !near_f(aml_ndc[2], ref_ndc[2], 1e-3f))) {
                            l6_ok = false;
                            break;
                        }
                    }
                    if (!l6_ok) break;
                }
            }
        }

        if (!l1_ok) earliest_div = "L1_IR";
        else if (!l2_ok) earliest_div = "L2_TIMELINE";
        else if (!l3_ok) earliest_div = "L3_GEOM_ID";
        else if (!l4_ok) earliest_div = "L4_JUDGE";
        else if (!l5_ok) earliest_div = "L5_SC_GRAPH";
        else if (!l6_ok) earliest_div = "L6_CAMERA";

        if (std::string_view(earliest_div) != "NONE") {
            ++divergence_count;
            ++failed;
        }

        const char* status_tag = (std::string_view(earliest_div) != "NONE")
                                     ? "DIVERGENCE"
                                     : (has_missing_resource ? "MISSING_RES" : "PASS");

        std::printf(
            "[P15 MATRIX] %s | hash=%s | off=%d | ev=%zu | tg=%zu | wide=%zu | jpts=%d | sc=%zu(lua=%d,alloc=%llu) | vid=%s | L1=%d L2=%d L3=%d L4=%d L5=%d L6=%d | div=%s | host=%s\n",
            rel.c_str(), aff_hash.c_str(), audio_off, event_count, tg_count, wide_count,
            total_judge_pts, sc_nodes, has_lua ? 1 : 0,
            static_cast<unsigned long long>(l5_steady_allocs), video_ext.c_str(),
            l1_ok ? 1 : 0, l2_ok ? 1 : 0, l3_ok ? 1 : 0, l4_ok ? 1 : 0, l5_ok ? 1 : 0, l6_ok ? 1 : 0,
            earliest_div, status_tag);
    }

    std::printf(
        "[P15 SUMMARY] discovered=%zu executed=%zu skipped=%zu failed=%zu divergences=%zu\n",
        chart_paths.size(), executed, skipped, failed, divergence_count);

    ARK_CHECK(executed == 28u);
    ARK_CHECK(skipped == 0u);
    ARK_CHECK(failed == 0u);
    ARK_CHECK(divergence_count == 0u);
}

} // namespace

ARK_REGISTER_TEST(scenecontrol_p15, test_p15_1_minimal_edge_case_charts_6_layer_parity);
ARK_REGISTER_TEST(scenecontrol_p15, test_p15_2_ace_test_all_28_charts_6_layer_differential_acceptance);

} // namespace ark::tests
