#include "support/test_assert.hpp"

#include <cmath>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "input_pipeline/input_judge_ext_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "../extensions/scenecontrol/core/sc_judgement_model.hpp"
#include "../extensions/scenecontrol/importer/arccreate_aff.hpp"

namespace ark::tests {
namespace {

bool near_f(float a, float b, float eps = 1e-4f) noexcept {
    return std::fabs(a - b) <= eps;
}

bool near_d(double a, double b, double eps = 1e-4) noexcept {
    return std::fabs(a - b) <= eps;
}

class P10TestOnlineSyncIsolator final : public runtime::OnlineSyncIsolator {
public:
    runtime::IsolationRuntimeStatus runtime_status() const override {
        auto st = OnlineSyncIsolator::runtime_status();
        st.result_builders_hooked = 5;
        st.online_eligible_hooked = true;
        st.normal_submit_hooked = true;
        st.result_submits_hooked = 7;
        st.http_send_guard_hooked = true;
        st.cloud_scores_hooked = true;
        st.cloud_clears_hooked = true;
        st.score_manager_save_score_hooked = true;
        st.score_manager_save_clear_hooked = true;
        return st;
    }
};

// -----------------------------------------------------------------------------
// P10-1: Group Property Ownership Table, Exact Synthesis Precedence & Duplicate Names
// -----------------------------------------------------------------------------
void test_p10_1_group_property_ownership_matrix_and_arccreate_synthesis() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol_ext;

    // 1) Ownership table completeness & uniqueness
    const auto table = group_property_ownership_table();
    ARK_CHECK(table.size() == 26u);
    std::set<std::string> seen;
    for (const auto& entry : table) {
        ARK_CHECK(entry.name && entry.name[0] != '\0');
        ARK_CHECK(entry.adapter_owner && entry.adapter_owner[0] != '\0');
        ARK_CHECK(entry.consumer_mask != 0u);
        ARK_CHECK(seen.insert(entry.name).second);
    }

    // 2) Exact GroupProperties.cs synthesis precedence
    const std::string aff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "timinggroup(droprate=6.5,anglex=10,angley=-5,judgeoffsetx=1.5,judgeoffsety=-0.5,judgesizex=1.2,judgesizey=0.8,good=miss,perfect=max,autoplay){\n"
        "  timing(0,120.00,4.00);\n"
        "};\n"
        "timinggroup(good=miss,missearly=perfect,noinput){\n"
        "  timing(0,120.00,4.00);\n"
        "};\n";
    const auto parsed = ArcCreateAffCompiler::parse_document(aff);
    ARK_CHECK(parsed.ok && parsed.document != nullptr);
    ARK_CHECK(parsed.document->timing_groups.size() == 3u);

    AcScDynamicGroupOverride dyn1{};
    dyn1.has_sc_drop_rate = true;
    dyn1.sc_drop_rate = 3.0f; // MUST be overridden by AFF droprate=6.5!
    dyn1.sc_angle_x = 15.0f;
    dyn1.sc_angle_y = 20.0f;
    dyn1.sc_judge_offset[0] = 0.5f;
    dyn1.sc_judge_offset[1] = 1.0f;
    dyn1.sc_judge_size[0] = 2.0f;
    dyn1.sc_judge_size[1] = 0.5f;

    const auto eff1 = AcEffectiveGroupProps::synthesize(parsed.document->timing_groups[1], dyn1, 4.0f);
    ARK_CHECK(near_f(eff1.effective_drop_rate, 6.5f));         // AFF overrides SC!
    ARK_CHECK(near_f(eff1.effective_angle_x_deg, 25.0f));      // 10 + 15 additive
    ARK_CHECK(near_f(eff1.effective_angle_y_deg, 15.0f));      // -5 + 20 additive
    ARK_CHECK(near_f(eff1.judge_offset_unity.x, 2.0f));        // 1.5 + 0.5 additive
    ARK_CHECK(near_f(eff1.judge_offset_unity.y, 0.5f));        // -0.5 + 1.0 additive
    ARK_CHECK(near_f(eff1.judge_size.x, 2.4f));                // 1.2 * 2.0 multiplicative
    ARK_CHECK(near_f(eff1.judge_size.y, 0.4f));                // 0.8 * 0.5 multiplicative
    // Autoplay group ALWAYS forces Max even on Good/Miss regardless of judgemap!
    ARK_CHECK(eff1.map_judgement_result(ARK_JUDGEMENT_GOOD_EARLY, false) == ARK_JUDGEMENT_MAX);
    ARK_CHECK(eff1.map_judgement_result(ARK_JUDGEMENT_MISS_LATE, false) == ARK_JUDGEMENT_MAX);

    // Group 2 has no AFF droprate -> SC DropRateSC applies; without SC -> global_drop_rate applies
    const auto eff2_sc = AcEffectiveGroupProps::synthesize(parsed.document->timing_groups[2], dyn1, 4.0f);
    ARK_CHECK(near_f(eff2_sc.effective_drop_rate, 3.0f));
    const auto eff2_glob = AcEffectiveGroupProps::synthesize(parsed.document->timing_groups[2], {}, 4.0f);
    ARK_CHECK(near_f(eff2_glob.effective_drop_rate, 4.0f));
    ARK_CHECK(eff2_glob.map_judgement_result(ARK_JUDGEMENT_GOOD_EARLY, false) == ARK_JUDGEMENT_MISS_MAPPED);
    ARK_CHECK(eff2_glob.map_judgement_result(ARK_JUDGEMENT_MISS_EARLY, false) == ARK_JUDGEMENT_PERFECT_MAPPED);
    ARK_CHECK(eff2_glob.map_judgement_result(ARK_JUDGEMENT_GOOD_EARLY, true) == ARK_JUDGEMENT_MAX);

    // 3) Verify kernel InputJudgeExtService::remap_judgement_kind parity for AUTOPLAY
    InputJudgeExtService::GroupJudgeState ks{};
    ks.flags = ARK_JUDGE_GROUP_FLAG_AUTOPLAY | ARK_JUDGE_GROUP_FLAG_RESULT_MAP;
    ks.result_map[ARK_JUDGEMENT_GOOD_EARLY] = ARK_JUDGEMENT_MISS_MAPPED;
    ARK_CHECK(InputJudgeExtService::remap_judgement_kind(ks, ARK_JUDGEMENT_GOOD_EARLY) == ARK_JUDGEMENT_MAX);
    ARK_CHECK(InputJudgeExtService::remap_judgement_kind(ks, ARK_JUDGEMENT_MISS_LATE) == ARK_JUDGEMENT_MAX);

    // 4) Duplicate named timing groups from two fragments both bind in ScInputJudgeAdapter
    const std::string dup_aff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "timinggroup(name=\"twin\"){\n  timing(0,120.00,4.00);\n};\n"
        "timinggroup(name=\"twin\"){\n  timing(0,120.00,4.00);\n};\n";
    const auto compiled = ArcCreateAffCompiler::compile(dup_aff);
    ARK_CHECK(compiled.ok && compiled.document != nullptr);
    const auto* twin_ids = compiled.document->find_groups_by_name("twin");
    ARK_CHECK(twin_ids != nullptr && twin_ids->size() == 2u);
    ARK_CHECK((*twin_ids)[0] == 1 && (*twin_ids)[1] == 2);

    // ScGraph NoteGroup targeting tg.twin with JudgeOffsetX = 2.0 (versioning bit 1 = JUDGE_MANIPULATION)
    const std::string sc_json = R"([
      {"Type":"versioning","Properties":[1]},
      {"Type":"channel.const","Properties":[1.0]},
      {"Type":"channel.const","Properties":[0.0]},
      {"Type":"channel.const","Properties":[2.0]},
      {"Type":"tg.twin","Properties":[
        null,1,
        false,2,2,2,2,2,2,1,1,1,
        false,2,2,2,2,2,2,2,
        true,2,2,2,2,2,1,1,1, 1,1,3,2,2
      ]}
    ])";
    ark_scenecontrol::ScGraph g;
    std::string err;
    ARK_CHECK(ark_scenecontrol::ScGraph::parse_sc_json(sc_json, &g, &err));

    P10TestOnlineSyncIsolator iso;
    iso.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 10;
    iso.begin_gameplay_session("test_p10_twin", &fake_scene);
    iso.bind_result_run(&fake_scene, 100u, 10u, 2, 1u);
    InputJudgeExtServiceConfig jcfg{};
    jcfg.isolator = &iso;
    InputJudgeExtService jsvc(jcfg);
    jsvc.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    struct DummyCtx { uint64_t m = 0x503130ULL; } dctx;
    const auto* mod_ctx = reinterpret_cast<const ArkModContext*>(&dctx);

    ScInputJudgeAdapter adapter;
    adapter.bind_host_api(mod_ctx, &jsvc.api_table());
    adapter.prepare(&compiled, &g, 3u);
    ARK_CHECK(adapter.begin_session());
    ark_scenecontrol::ScContext sc_ctx{};
    sc_ctx.timing = 0.0;
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(adapter.sample_and_push(&g, true));

    // BOTH group 1 and group 2 named "twin" must receive offset X = -200.0f (ArcCreate +2.0 -> Cocos -200.0)!
    const auto* g1 = jsvc.inspect_group(1u);
    const auto* g2 = jsvc.inspect_group(2u);
    ARK_CHECK(g1 != nullptr && g2 != nullptr);
    ARK_CHECK(near_f(g1->offset[0], -200.0f));
    ARK_CHECK(near_f(g2->offset[0], -200.0f));
    ARK_CHECK(near_f(g1->size[0], 1.0f) && near_f(g1->size[1], 1.0f));
    ARK_CHECK(near_f(g2->size[0], 1.0f) && near_f(g2->size[1], 1.0f));
}

// -----------------------------------------------------------------------------
// P10-2: Exact Hold & Arc Judge-Point Generation Parity (Hold.cs + Arc.Judgement.cs)
// -----------------------------------------------------------------------------
void test_p10_2_hold_and_arc_judge_point_generation_1_to_1_parity() {
    using namespace ark_scenecontrol_ext;

    // 1) Hold at BPM=120 (<255 -> inc = 30000/120 = 250ms), dur=1000ms -> count=4 -> totalCombo=3, first=1250
    {
        AcEvent hold{};
        hold.kind = AcEventKind::Hold;
        hold.time_ms = 1000;
        hold.end_time_ms = 2000;
        const auto plan = compute_hold_judge_plan(hold, 120.0, 1.0);
        ARK_CHECK(plan.total_combo == 3);
        ARK_CHECK(near_d(plan.time_increment, 250.0));
        ARK_CHECK(near_d(plan.first_judge_time, 1250.0));
        ARK_CHECK(plan.windows.size() == 3u);
        ARK_CHECK(plan.windows[0].start_at_ms == 1250 && plan.windows[0].expire_at_ms == 1750);
        ARK_CHECK(plan.windows[1].start_at_ms == 1500 && plan.windows[1].expire_at_ms == 2000);
        ARK_CHECK(plan.windows[2].start_at_ms == 1750 && plan.windows[2].expire_at_ms == 2250);
    }

    // 2) Short 1-combo Hold (dur=200ms < 2*250ms -> count=0 <= 1 -> TotalCombo=1, First=Timing, special Start/Expire!)
    {
        AcEvent hold{};
        hold.kind = AcEventKind::Hold;
        hold.time_ms = 1000;
        hold.end_time_ms = 1200;
        const auto plan = compute_hold_judge_plan(hold, 120.0, 1.0);
        ARK_CHECK(plan.total_combo == 1 && plan.windows.size() == 1u);
        ARK_CHECK(plan.windows[0].start_at_ms == 750);   // 1000 - 250
        ARK_CHECK(plan.windows[0].expire_at_ms == 1100); // 1000 + 200/2
        ARK_CHECK(plan.windows[0].auto_at_ms == 1000);
    }

    // 3) High BPM >= 255 Hold (BPM=300 -> 60000/300 = 200ms) + density=2.0 (-> 100ms)
    {
        AcEvent hold{};
        hold.kind = AcEventKind::Hold;
        hold.time_ms = 0;
        hold.end_time_ms = 500;
        const auto plan = compute_hold_judge_plan(hold, 300.0, 2.0);
        ARK_CHECK(near_d(plan.time_increment, 100.0));
        ARK_CHECK(plan.total_combo == 4); // count=5 -> 5-1=4
    }

    // 4) Zero-BPM or zero-duration Hold -> 0 combo
    {
        AcEvent hold{};
        hold.kind = AcEventKind::Hold;
        hold.time_ms = 1000;
        hold.end_time_ms = 2000;
        ARK_CHECK(compute_hold_judge_plan(hold, 0.0, 1.0).total_combo == 0);
        hold.end_time_ms = 1000;
        ARK_CHECK(compute_hold_judge_plan(hold, 120.0, 1.0).total_combo == 0);
    }

    // 5) Connected 2-Arc chain: FirstArc (comboModifier=1) vs ContinuationArc (comboModifier=0) + earlyjudge + curved 0.25x
    const std::string arc_aff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "arc(1000,2000,0.00,0.50,s,1.00,1.00,0,none,false);\n"
        "arc(2000,3000,0.50,0.50,s,1.00,1.00,0,none,false);\n"
        "arc(3000,4000,0.00,1.00,s,1.00,1.00,0,none,true);\n";
    const auto parsed = ArcCreateAffCompiler::parse_document(arc_aff);
    ARK_CHECK(parsed.ok && parsed.document != nullptr);
    const auto firsts = identify_first_arcs_of_groups(*parsed.document);

    const AcEvent* arc1 = nullptr;
    const AcEvent* arc2 = nullptr;
    const AcEvent* trace = nullptr;
    for (const auto& ev : parsed.document->events) {
        if (ev.kind != AcEventKind::Arc) continue;
        if (ev.time_ms == 1000) arc1 = &ev;
        else if (ev.time_ms == 2000) arc2 = &ev;
        else if (ev.time_ms == 3000) trace = &ev;
    }
    ARK_CHECK(arc1 && arc2 && trace);
    ARK_CHECK(firsts.contains(arc1->id));
    ARK_CHECK(!firsts.contains(arc2->id));
    ARK_CHECK(!firsts.contains(trace->id));

    // Arc1: first arc of group -> comboModifier=1, dur=1000, inc=250 -> totalCombo = 4-1 = 3, first=1250
    // Curved (x1=0 != x2=0.5) & earlyjudge=true -> t=0 start=950 (-50ms), late = round(1250 + 2*(250*0.25)) = 1375!
    const auto p1 = compute_arc_judge_plan(*arc1, 120.0, true, true, 1.0);
    ARK_CHECK(p1.total_combo == 3 && p1.windows.size() == 3u);
    ARK_CHECK(near_d(p1.first_judge_time, 1250.0));
    ARK_CHECK(p1.windows[0].start_at_ms == 950);   // earlyjudge -50ms!
    ARK_CHECK(p1.windows[0].expire_at_ms == 1375); // curved first-combo 0.25x window!
    ARK_CHECK(p1.windows[1].start_at_ms == 1250);
    ARK_CHECK(p1.windows[1].expire_at_ms == 2000); // 1250 + 3*250 = 2000

    // Arc2: continuation arc -> comboModifier=0, dur=1000, inc=250 -> totalCombo = 4-0 = 4, first=2000
    const auto p2 = compute_arc_judge_plan(*arc2, 120.0, false, false, 1.0);
    ARK_CHECK(p2.total_combo == 4 && p2.windows.size() == 4u);
    ARK_CHECK(near_d(p2.first_judge_time, 2000.0));
    ARK_CHECK(p2.windows[0].start_at_ms == 2000 && p2.windows[0].expire_at_ms == 2500);

    // Trace/skyline arc -> 0 combo!
    ARK_CHECK(compute_arc_judge_plan(*trace, 120.0, false, false, 1.0).total_combo == 0);
}

// -----------------------------------------------------------------------------
// P10-3: Single-Pass Fixed-Input Replay across Continuous / Pause-Resume /
//        Seek-Rewind / Retry with Live ScGraph JudgementTrigger (Zero Double Trigger)
// -----------------------------------------------------------------------------
void test_p10_3_single_pass_fixed_input_replay_pause_seek_retry_zero_double_trigger() {
    using namespace ark_scenecontrol_ext;

    // Chart:
    //   Group 0: Tap(500, lane 1), Hold(1000..2000, lane 2) [3 pts], Wide ArcTap(1500, w=2.0) on skyline x=0.5,y=1.0
    //   Group 1 (noinput): Tap(600, lane 3) -> MUST contribute 0 combo / 0 score / 0 triggers!
    //   Group 2 (autoplay): Tap(800, lane 4) -> MUST auto-settle MAX!
    //   Group 3 (judgemap good=miss, miss=perfect): Tap(2200, lane 1)
    const std::string aff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "(500,1);\n"
        "hold(1000,2000,2);\n"
        "arc(1200,1800,0.50,0.50,s,1.00,1.00,0,none,true)[arctap(1500,2.0)];\n"
        "timinggroup(noinput){\n"
        "  timing(0,120.00,4.00);\n"
        "  (600,3);\n"
        "};\n"
        "timinggroup(autoplay){\n"
        "  timing(0,120.00,4.00);\n"
        "  (800,4);\n"
        "};\n"
        "timinggroup(good=miss,misslate=perfect){\n"
        "  timing(0,120.00,4.00);\n"
        "  (2200,1);\n"
        "};\n";

    const auto parsed = ArcCreateAffCompiler::parse_document(aff);
    ARK_CHECK(parsed.ok && parsed.document != nullptr);
    AcChartTimeline timeline;
    timeline.build(*parsed.document);

    // ScGraph counting all settled judgements via JudgementTrigger + stack!
    const std::string trig_json = R"([
      {"Type":"versioning","Properties":[4]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.const","Properties":[0]},
      {"Type":"trigger.judgement","Properties":[true,true,true,true,true,true,true, 1,2,"linear",-1]},
      {"Type":"channel.trigger.stack","Properties":[4]},
      {"Type":"bg","Properties":[null,1,true,5,3,3,3,3,3,1,1,1,false,1,1,1,1,1,1,1,false,1,1,1,1,1,1,1,1]}
    ])";
    ark_scenecontrol::ScGraph g;
    std::string err;
    ARK_CHECK(ark_scenecontrol::ScGraph::parse_sc_json(trig_json, &g, &err));

    // Fixed input script:
    //   t=500  TapLane 1 -> MAX on Group 0 Tap(500)
    //   t=1250, 1500, 1750 HoldLaneState 2 -> 3 MAX on Group 0 Hold(1000..2000)
    //   t=1500 ArcTapPoint x=4.8, y=5.5 -> inside w=2.0 hitbox (5.145) -> MAX on Group 0 ArcTap(1500)
    //   (no input for Group 1 noinput Tap(600) -> 0 combo)
    //   (no input for Group 2 autoplay Tap(800) -> auto MAX at t=800)
    //   (no input for Group 3 Tap(2200) -> expires at t=2320 as MissLate -> remapped to PERFECT_MAPPED!)
    struct PlaybackResult {
        AcScoreSnapshot score{};
        size_t fb_count = 0;
        size_t hist_count = 0;
        float trig_total = 0.0f;
    };
    auto run_playback = [&](bool with_pause, bool with_mid_rewind, PlaybackResult& out) {
        AcJudgementEngine eng;
        eng.load_chart(*parsed.document, timeline, false, false);
        ARK_CHECK(eng.total_judge_points() == 7); // 1 tap + 3 hold + 1 arctap + 0 noinput + 1 auto + 1 mapped

        JudgementHistoryBuffer hist;
        g.reset_triggers();

        auto frame_inputs = [](int32_t t, std::vector<AcSimInputEvent>& out_inps) {
            out_inps.clear();
            if (t == 500) out_inps.push_back({t, AcSimInputKind::TapLane, 1.0f, 0.0f, true});
            if (t >= 1000 && t <= 1800) out_inps.push_back({t, AcSimInputKind::HoldLaneState, 2.0f, 0.0f, true});
            if (t == 1500) out_inps.push_back({t, AcSimInputKind::ArcTapPoint, 4.8f, 5.5f, true});
        };

        std::vector<AcSimInputEvent> inps;
        for (int32_t t = 0; t <= 2500; t += 10) {
            if (with_pause && t == 1400) {
                eng.set_paused(true);
                // 10 paused ticks MUST settle 0 events!
                for (int k = 0; k < 10; ++k) {
                    ARK_CHECK(eng.step_frame(t, 10, inps, &hist) == 0u);
                }
                eng.set_paused(false);
            }
            frame_inputs(t, inps);
            eng.step_frame(t, 10, inps, &hist);

            if (with_mid_rewind && t == 1800) {
                // Rewind back to t=1000ms and replay from 1000..1800 cleanly!
                eng.reset_to(1000, &hist, &g);
                for (int32_t rt = 1000; rt <= 1800; rt += 10) {
                    frame_inputs(rt, inps);
                    eng.step_frame(rt, 10, inps, &hist);
                }
            }
        }

        ark_scenecontrol::ScContext sc_ctx{};
        sc_ctx.timing = 2500.0;
        sc_ctx.judgements = hist.data();
        sc_ctx.judgement_count = hist.size();
        sc_ctx.judgement_history_available = true;
        sc_ctx.discontinuity = true;
        ARK_CHECK(g.sample(sc_ctx));
        out.score = eng.score();
        out.fb_count = eng.feedbacks().size();
        out.hist_count = hist.size();
        out.trig_total = g.number_value_or(5, -1.0f);
    };

    // 1) Continuous baseline
    PlaybackResult r_cont{};
    run_playback(false, false, r_cont);
    const auto& s_cont = r_cont.score;
    const size_t fb_cont = r_cont.fb_count;
    const size_t h_cont = r_cont.hist_count;
    const float trig_cont = r_cont.trig_total;
    ARK_CHECK(s_cont.settled_events == 7u);
    ARK_CHECK(s_cont.duplicate_settlement_attempts == 0u);
    ARK_CHECK(s_cont.current_combo == 7 && s_cont.max_combo == 7);
    ARK_CHECK(s_cont.judge_counts[ARK_JUDGEMENT_MAX] == 6);
    ARK_CHECK(s_cont.judge_counts[ARK_JUDGEMENT_PERFECT_MAPPED] == 1);
    ARK_CHECK(fb_cont == 7u && h_cont == 7u);
    ARK_CHECK(near_f(trig_cont, 7.0f)); // Exactly 7 triggers — ZERO double-triggering!

    // 2) Pause/Resume produces bit-for-bit identical score, combo, feedbacks, and trigger count
    PlaybackResult r_pause{};
    run_playback(true, false, r_pause);
    ARK_CHECK(r_pause.score.current_score == s_cont.current_score);
    ARK_CHECK(r_pause.score.current_combo == s_cont.current_combo);
    ARK_CHECK(r_pause.score.settled_events == s_cont.settled_events);
    ARK_CHECK(r_pause.score.duplicate_settlement_attempts == 0u);
    ARK_CHECK(r_pause.fb_count == fb_cont && r_pause.hist_count == h_cont && near_f(r_pause.trig_total, trig_cont));

    // 3) Mid-song Seek/Rewind produces identical final combo/score with ZERO duplicate settlements
    PlaybackResult r_seek{};
    run_playback(false, true, r_seek);
    ARK_CHECK(r_seek.score.current_score == s_cont.current_score);
    ARK_CHECK(r_seek.score.current_combo == s_cont.current_combo);
    ARK_CHECK(r_seek.score.duplicate_settlement_attempts == 0u);
    ARK_CHECK(r_seek.hist_count == h_cont && near_f(r_seek.trig_total, trig_cont));

    // 4) Full Retry (reset_to(0)) produces bit-for-bit identical result
    AcJudgementEngine retry_eng;
    retry_eng.load_chart(*parsed.document, timeline, false, false);
    JudgementHistoryBuffer retry_hist;
    for (int32_t t = 0; t <= 1200; t += 10) {
        std::vector<AcSimInputEvent> inps;
        if (t == 500) inps.push_back({t, AcSimInputKind::TapLane, 1.0f, 0.0f, true});
        retry_eng.step_frame(t, 10, inps, &retry_hist);
    }
    retry_eng.reset_to(0, &retry_hist, &g);
    ARK_CHECK(retry_eng.score().current_combo == 0 && retry_eng.score().current_score == 0 && retry_hist.empty());
    for (int32_t t = 0; t <= 2500; t += 10) {
        std::vector<AcSimInputEvent> inps;
        if (t == 500) inps.push_back({t, AcSimInputKind::TapLane, 1.0f, 0.0f, true});
        if (t >= 1000 && t <= 1800) inps.push_back({t, AcSimInputKind::HoldLaneState, 2.0f, 0.0f, true});
        if (t == 1500) inps.push_back({t, AcSimInputKind::ArcTapPoint, 4.8f, 5.5f, true});
        retry_eng.step_frame(t, 10, inps, &retry_hist);
    }
    ARK_CHECK(retry_eng.score().current_score == s_cont.current_score);
    ARK_CHECK(retry_eng.score().current_combo == s_cont.current_combo);
    ARK_CHECK(retry_eng.score().settled_events == 7u && retry_hist.size() == 7u);
}

} // namespace

ARK_REGISTER_TEST(scenecontrol_p10, test_p10_1_group_property_ownership_matrix_and_arccreate_synthesis);
ARK_REGISTER_TEST(scenecontrol_p10, test_p10_2_hold_and_arc_judge_point_generation_1_to_1_parity);
ARK_REGISTER_TEST(scenecontrol_p10, test_p10_3_single_pass_fixed_input_replay_pause_seek_retry_zero_double_trigger);

} // namespace ark::tests
