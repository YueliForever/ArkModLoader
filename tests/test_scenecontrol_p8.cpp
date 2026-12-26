#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_runtime_config.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "ark/core/mod_bus.hpp"
#include "ark_scenecontrol_api.h"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "game/views/gameplay_views.hpp"
#include "host/runtime_host.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "../extensions/scenecontrol/core/sc_chart_build_plan.hpp"

namespace ark::tests {
namespace {

struct P8FakeTypeInfo {
    uintptr_t vtable_ptr = 0;
    const char* name = nullptr;
};

struct P8FakeVTable {
    P8FakeTypeInfo ti{};
    uintptr_t slots[2]{};

    explicit P8FakeVTable(const char* mangled_name) {
        ti.vtable_ptr = 0;
        ti.name = mangled_name;
        slots[0] = reinterpret_cast<uintptr_t>(&ti);
        slots[1] = 0;
    }

    [[nodiscard]] void* vptr() noexcept { return &slots[1]; }
};

template <typename T>
void p8_put(std::vector<uint8_t>& buf, size_t off, const T& v) {
    ARK_CHECK(off + sizeof(T) <= buf.size());
    std::memcpy(buf.data() + off, &v, sizeof(T));
}

bool near_f(float a, float b, float eps = 1e-4f) noexcept {
    return std::fabs(a - b) <= eps;
}

// -----------------------------------------------------------------------------
// P8-1: Kernel ArkChartPipelineAPI v1.4 get_build_caps, get_logic_notes,
//       get_logic_arctap_details & cleanup on on_chart_destroyed
// -----------------------------------------------------------------------------
void test_p8_1_kernel_build_caps_and_structured_logic_inspection() {
    using namespace ark::runtime;
    using namespace ark::bindings;

    OnlineSyncIsolator isolator;
    core::ModBus bus;
    ChartCompilationService svc(&isolator);
    ARK_CHECK(svc.export_to_mod_bus(bus));

    // Verify ModBus exports ArkChartPipelineAPI v1.4 with all 3 new tail slots.
    ArkModApiExport exp{};
    ARK_CHECK(bus.import_native_api(
        ARK_CHART_PIPELINE_API_MOD_ID, ARK_CHART_PIPELINE_API_NAME, ARK_CHART_PIPELINE_API_VERSION, &exp));
    const auto* api = static_cast<const ArkChartPipelineAPI*>(exp.api_table);
    ARK_CHECK(api != nullptr);
    ARK_CHECK(api->api_version == ARK_CHART_PIPELINE_API_VERSION);
    ARK_CHECK(api->struct_size == sizeof(ArkChartPipelineAPI));
    ARK_CHECK(api->get_build_caps != nullptr);
    ARK_CHECK(api->get_logic_notes != nullptr);
    ARK_CHECK(api->get_logic_arctap_details != nullptr);

    // Undersized struct_size must be rejected cleanly.
    ArkChartBuildCaps bad_caps{};
    bad_caps.struct_size = 4u;
    ARK_CHECK(!svc.get_build_caps(&bad_caps));

    // Valid capability query: MUST report AFF_PREPROCESS + LOGIC_INSPECT and MUST NOT
    // falsely claim DIRECT_NOTE_CTOR (profiles lack native Ast*/Logic*Note ctors).
    ArkChartBuildCaps caps{};
    caps.struct_size = sizeof(caps);
    ARK_CHECK(svc.get_build_caps(&caps));
    ARK_CHECK((caps.capability_flags & ARK_CHART_BUILD_CAP_AFF_PREPROCESS) != 0u);
    ARK_CHECK((caps.capability_flags & ARK_CHART_BUILD_CAP_LOGIC_INSPECT) != 0u);
    ARK_CHECK((caps.capability_flags & ARK_CHART_BUILD_CAP_DIRECT_NOTE_CTOR) == 0u);

    // Construct minimal synthetic LogicChart: 1 group, 1 tap, 1 hold, 1 skyline arc, 2 child arctaps.
    const auto& b = svc.resolved_bindings();
    P8FakeVTable vt_tap("12LogicTapNote");
    P8FakeVTable vt_hold("13LogicHoldNote");
    P8FakeVTable vt_arc("12LogicArcNote");
    P8FakeVTable vt_at("15LogicArcTapNote");

    std::vector<uint8_t> tap_pos(0x80, 0), hold_pos(0x80, 0), arc_spos(0x80, 0), arc_epos(0x80, 0);
    NotePositionView(tap_pos.data(), b).set_lane(2.0f);
    NotePositionView(tap_pos.data(), b).set_y(0.0f);
    NotePositionView(hold_pos.data(), b).set_lane(3.0f);
    NotePositionView(arc_spos.data(), b).set_sky_touch(0.25f);
    NotePositionView(arc_epos.data(), b).set_sky_touch(0.75f);

    std::vector<uint8_t> tap_buf(0x200, 0), hold_buf(0x200, 0), arc_buf(0x240, 0);
    std::vector<uint8_t> at0_buf(0x200, 0), at1_buf(0x200, 0);

    p8_put<void*>(tap_buf, 0, vt_tap.vptr());
    LogicNoteView tap_v(tap_buf.data(), b);
    tap_v.set_timing_group(7);
    tap_v.set_timing_group_idx(0);
    tap_v.set_start_time_ms(500);
    tap_v.set_end_time_ms(500);
    p8_put<void*>(tap_buf, b.gameplay.logic_note_start_pos_offset, tap_pos.data());

    p8_put<void*>(hold_buf, 0, vt_hold.vptr());
    LogicNoteView hold_v(hold_buf.data(), b);
    hold_v.set_timing_group(9); // A nonzero legacy field must not override the native group index.
    hold_v.set_timing_group_idx(1);
    hold_v.set_start_time_ms(800);
    hold_v.set_end_time_ms(1400);
    p8_put<void*>(hold_buf, b.gameplay.logic_note_start_pos_offset, hold_pos.data());

    p8_put<void*>(at0_buf, 0, vt_at.vptr());
    LogicArcTapNoteView at0_v(at0_buf.data(), b);
    at0_v.set_timing_group_idx(1);
    at0_v.set_start_time_ms(1250);
    at0_v.set_world_pos(RawVec3{-120.0f, 340.0f, 0.0f});

    p8_put<void*>(at1_buf, 0, vt_at.vptr());
    LogicArcTapNoteView at1_v(at1_buf.data(), b);
    at1_v.set_timing_group_idx(1);
    at1_v.set_start_time_ms(1750);
    at1_v.set_world_pos(RawVec3{210.0f, 220.0f, 0.0f});

    std::vector<void*> child_taps = {at0_buf.data(), at1_buf.data()};

    p8_put<void*>(arc_buf, 0, vt_arc.vptr());
    LogicArcNoteView arc_v(arc_buf.data(), b);
    arc_v.set_timing_group_idx(1);
    arc_v.set_start_time_ms(1000);
    arc_v.set_end_time_ms(2000);
    arc_v.set_void_type(1); // skyline / trace
    arc_v.set_color(2);
    arc_v.set_start_y_factor(0.80f);
    arc_v.set_end_y_factor(0.20f);
    p8_put<void*>(arc_buf, b.gameplay.logic_note_start_pos_offset, arc_spos.data());
    p8_put<void*>(arc_buf, b.gameplay.logic_note_end_pos_offset, arc_epos.data());
    p8_put<void**>(arc_buf, b.gameplay.logic_arc_arctaps_begin_offset, child_taps.data());
    p8_put<void**>(arc_buf, b.gameplay.logic_arc_arctaps_end_offset, child_taps.data() + child_taps.size());
    p8_put<void**>(arc_buf, b.gameplay.logic_arc_arctaps_end_offset + sizeof(void*),
                   child_taps.data() + child_taps.size());

    std::vector<void*> all_notes = {tap_buf.data(), hold_buf.data(), arc_buf.data()};
    std::vector<uint8_t> chart_buf(0x240, 0);
    LogicChartView chart_v(chart_buf.data(), b);
    chart_v.set_is_mirror(false);
    p8_put<void**>(chart_buf, b.gameplay.logic_chart_all_notes_begin_offset, all_notes.data());
    p8_put<void**>(chart_buf, b.gameplay.logic_chart_all_notes_begin_offset + sizeof(void*),
                   all_notes.data() + all_notes.size());
    p8_put<void**>(chart_buf, b.gameplay.logic_chart_all_notes_begin_offset + 2u * sizeof(void*),
                   all_notes.data() + all_notes.size());

    // Query get_logic_notes: expect 5 (Tap, Hold, Arc, ArcTap#0, ArcTap#1).
    const size_t n_notes = svc.get_logic_notes(chart_buf.data(), nullptr, 0);
    ARK_CHECK(n_notes == 5u);
    std::vector<ArkLogicNoteInfo> notes(n_notes);
    ARK_CHECK(svc.get_logic_notes(chart_buf.data(), notes.data(), notes.size()) == 5u);

    ARK_CHECK(notes[0].note_kind == ARK_LOGIC_NOTE_KIND_TAP);
    ARK_CHECK(notes[0].logic_note == tap_buf.data());
    ARK_CHECK(notes[0].start_time_ms == 500 && near_f(notes[0].start_x, 2.0f));

    ARK_CHECK(notes[1].note_kind == ARK_LOGIC_NOTE_KIND_HOLD);
    ARK_CHECK(notes[1].timing_group == 1 && notes[1].start_time_ms == 800 && notes[1].end_time_ms == 1400);

    ARK_CHECK(notes[2].note_kind == ARK_LOGIC_NOTE_KIND_ARC);
    ARK_CHECK(notes[2].is_skyline == 1u && notes[2].arc_color == 2);
    ARK_CHECK(near_f(notes[2].start_x, 0.25f) && near_f(notes[2].end_x, 0.75f));
    ARK_CHECK(near_f(notes[2].start_y, 0.80f) && near_f(notes[2].end_y, 0.20f));

    ARK_CHECK(notes[3].note_kind == ARK_LOGIC_NOTE_KIND_ARCTAP);
    ARK_CHECK(notes[3].parent_logic_arc == arc_buf.data() && notes[3].child_index == 0u);
    ARK_CHECK(notes[3].start_time_ms == 1250 && near_f(notes[3].start_x, -120.0f));

    ARK_CHECK(notes[4].note_kind == ARK_LOGIC_NOTE_KIND_ARCTAP);
    ARK_CHECK(notes[4].parent_logic_arc == arc_buf.data() && notes[4].child_index == 1u);
    ARK_CHECK(notes[4].start_time_ms == 1750 && near_f(notes[4].start_x, 210.0f));

    // Query get_logic_arctap_details: expect 2 child arctaps with full parent arc geometry.
    const size_t n_at = svc.get_logic_arctap_details(chart_buf.data(), nullptr, 0);
    ARK_CHECK(n_at == 2u);
    std::vector<ArkLogicArcTapDetail> details(n_at);
    ARK_CHECK(svc.get_logic_arctap_details(chart_buf.data(), details.data(), details.size()) == 2u);

    ARK_CHECK(details[0].logic_arctap == at0_buf.data());
    ARK_CHECK(details[0].parent_logic_arc == arc_buf.data());
    ARK_CHECK(details[0].child_index == 0u && details[0].time_ms == 1250 && details[0].timing_group == 1);
    ARK_CHECK(details[0].parent_start_ms == 1000 && details[0].parent_end_ms == 2000);
    ARK_CHECK(details[0].parent_color == 2 && details[0].parent_is_skyline == 1u && details[0].chart_is_mirror == 0u);
    ARK_CHECK(near_f(details[0].parent_start_x, 0.25f) && near_f(details[0].parent_end_x, 0.75f));
    ARK_CHECK(near_f(details[0].parent_start_y, 0.80f) && near_f(details[0].parent_end_y, 0.20f));
    ARK_CHECK(near_f(details[0].world_x, -120.0f) && near_f(details[0].world_y, 340.0f));

    ARK_CHECK(details[1].logic_arctap == at1_buf.data());
    ARK_CHECK(details[1].parent_logic_arc == arc_buf.data());
    ARK_CHECK(details[1].child_index == 1u && details[1].time_ms == 1750);

    // Mirror flag propagation check
    chart_v.set_is_mirror(true);
    ARK_CHECK(svc.get_logic_arctap_details(chart_buf.data(), details.data(), details.size()) == 2u);
    ARK_CHECK(details[0].chart_is_mirror == 1u && details[1].chart_is_mirror == 1u);

    // Verify chart-scoped metadata is cleanly released on on_chart_destroyed (zero leak).
    ARK_CHECK(svc.set_note_arctap_scale_x(chart_buf.data(), at0_buf.data(), 2.0f));
    ARK_CHECK(svc.note_arctap_scale_x(at0_buf.data()).has_value());
    svc.on_chart_destroyed(chart_buf.data());
    ARK_CHECK(!svc.note_arctap_scale_x(at0_buf.data()).has_value());
}

// -----------------------------------------------------------------------------
// P8-2: Unified ScChartBuildPlanner across ColdStart / Retry / HotRebuild
//       and honest compatibility text bridge reporting
// -----------------------------------------------------------------------------
void test_p8_2_unified_build_plan_triggers_and_honest_bridge_reporting() {
    using namespace ark_scenecontrol_ext;

    const std::string kChartAff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "arc(1000,2000,0.25,0.75,s,0.80,0.20,0,none,true)[arctap(1250,2.0),arctap(1750,0.5)];\n";

    auto make_req = [&](std::string_view origin, bool had_active, uint64_t prev_gen, uint64_t new_gen) {
        AcChartBuildRequest req{};
        req.origin = origin;
        req.song_id = "p8_minimal";
        req.difficulty = 2;
        req.scene_generation = new_gen;
        req.song_root = "/virtual/p8_minimal";
        req.chart_stem = "2";
        req.incoming_aff_text = kChartAff;
        req.had_active_chart = had_active;
        req.prev_song_id = had_active ? "p8_minimal" : "";
        req.prev_generation = prev_gen;
        req.has_host_caps = true;
        req.host_caps.struct_size = sizeof(req.host_caps);
        req.host_caps.capability_flags =
            ARK_CHART_BUILD_CAP_AFF_PREPROCESS | ARK_CHART_BUILD_CAP_LOGIC_INSPECT;
        req.read_song_file = [&](const std::string& rel) -> std::optional<std::string> {
            if (rel == "2.aff") return kChartAff;
            return std::nullopt;
        };
        return req;
    };

    // 1) Cold start
    AcStagedChartBuild cold{};
    ARK_CHECK(ScChartBuildPlanner::stage_chart_build(make_req("native_parse", false, 0u, 1u), cold));
    ARK_CHECK(cold.report.ok && !cold.report.rolled_back);
    ARK_CHECK(cold.report.trigger == AcBuildTrigger::ColdStart);
    ARK_CHECK(!cold.report.direct_note_ctor_supported);
    ARK_CHECK(cold.report.used_text_bridge);
    ARK_CHECK(cold.report.emitted_lowered_text);
    ARK_CHECK(!cold.report.direct_ctor_blocker.empty());
    ARK_CHECK(cold.aff.document != nullptr);
    ARK_CHECK(!cold.aff.document->timing_groups.empty());
    ARK_CHECK(cold.aff.document->all_arctaps.size() == 2u);

    bool saw_base_bridge = false;
    bool saw_wide_inspect = false;
    for (const auto& cat : cold.report.categories) {
        if (cat.category == "base_note_shells") {
            saw_base_bridge = (cat.owner == AcBuildOwnerKind::CompatTextBridge);
        } else if (cat.category == "wide_arctap_identity") {
            saw_wide_inspect = (cat.owner == AcBuildOwnerKind::HostStructuredInspect);
        }
    }
    ARK_CHECK(saw_base_bridge && saw_wide_inspect);

    // 2) Retry (same song, incremented scene_generation)
    AcStagedChartBuild retry{};
    ARK_CHECK(ScChartBuildPlanner::stage_chart_build(make_req("native_parse", true, 1u, 2u), retry));
    ARK_CHECK(retry.report.ok && retry.report.trigger == AcBuildTrigger::Retry);
    ARK_CHECK(retry.aff.document->equals_structural(*cold.aff.document));

    // 3) Hot rebuild (origin == "rebuild")
    AcStagedChartBuild rebuild{};
    ARK_CHECK(ScChartBuildPlanner::stage_chart_build(make_req("rebuild", true, 2u, 2u), rebuild));
    ARK_CHECK(rebuild.report.ok && rebuild.report.trigger == AcBuildTrigger::HotRebuild);
    ARK_CHECK(rebuild.aff.document->equals_structural(*cold.aff.document));
    ARK_CHECK(rebuild.aff.native_aff == cold.aff.native_aff);
}

// -----------------------------------------------------------------------------
// P8-3: Failure Injection Rollback + End-to-End Zero-Residue Recovery
// -----------------------------------------------------------------------------
void test_p8_3_atomic_rollback_on_injected_failure_and_zero_residue() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol_ext;

    const std::string kValidAff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "arc(1000,2000,0.00,1.00,s,1.00,1.00,0,none,true)[arctap(1500,1.5)];\n";

    // Test failure injection at every build stage.
    const char* kStages[] = {
        "resolve_source", "parse_ir", "validate_ir", "load_scenecontrol", "export_compat_aff"
    };
    for (const char* stage : kStages) {
        AcChartBuildRequest req{};
        req.origin = "native_parse";
        req.song_id = "p8_fail";
        req.difficulty = 2;
        req.scene_generation = 5u;
        req.song_root = "/virtual/p8_fail";
        req.chart_stem = "2";
        req.incoming_aff_text = kValidAff;
        req.read_song_file = [&](const std::string& rel) -> std::optional<std::string> {
            if (rel == "2.aff") return kValidAff;
            return std::nullopt;
        };
        req.inject_failure_at_stage = [stage](std::string_view cur) { return cur == stage; };

        AcStagedChartBuild staged{};
        ARK_CHECK(!ScChartBuildPlanner::stage_chart_build(req, staged));
        ARK_CHECK(!staged.report.ok);
        ARK_CHECK(staged.report.rolled_back);
        ARK_CHECK(staged.report.failed_stage == stage);
    }

    // End-to-end host RuntimeHost test with loaded standalone ark.scenecontrol plugin:
    // Load chart A (with .sc.json), then fail chart B (corrupt .sc.json), then load ordinary chart C
    // and confirm zero ArcCreate residue remains active.
    files::ScopedTempDir tmp("p8_rollback_e2e");
    const auto song_a = tmp.path() / "songs" / "song_a";
    const auto song_b = tmp.path() / "songs" / "song_b";
    const auto song_c = tmp.path() / "songs" / "song_c";

    const std::string kScValid = R"([{"Type":"channel.const","Properties":[1]}])";
    const std::string kScBroken = "{ not valid json !!!";
    const std::string kOrdinaryAff = "AudioOffset:0\n-\ntiming(0,150.00,4.00);\n(1000,1);\n";

    files::write_text_file(song_a / "2.aff", kValidAff);
    files::write_text_file(song_a / "2.sc.json", kScValid);
    files::write_text_file(song_b / "2.aff", kValidAff);
    files::write_text_file(song_b / "2.sc.json", kScBroken);
    files::write_text_file(song_c / "2.aff", kOrdinaryAff);

    auto cfg = make_test_runtime_config(tmp.path() / "host", {
        .with_extensions = true,
        .open_extension_dsos = true,
    });
    std::erase_if(cfg.first_party_extensions, [](const auto& m) {
        return m.id != "ark.scenecontrol";
    });
    ARK_CHECK(cfg.first_party_extensions.size() == 1u);

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());
    host.module_registry().notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
    host.lua_host()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    host.loader()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    auto* pipe = host.service<ChartCompilationService>();
    ARK_CHECK(pipe != nullptr);
    ArkModApiExport exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(
        ARK_SCENECONTROL_API_MOD_ID, ARK_SCENECONTROL_API_NAME, ARK_SCENECONTROL_API_VERSION, &exp));
    const auto* sc_api = static_cast<const ArkScenecontrolAPI*>(exp.api_table);
    ARK_CHECK(sc_api != nullptr && sc_api->is_ready && sc_api->is_ready());

    // Step 1: Load valid ArcCreate chart A -> becomes active with lowered AFF.
    {
        std::string out_aff;
        AffPreprocessContext ctx{};
        ctx.origin = "native_parse";
        ctx.song_id = "song_a";
        ctx.aff_path = (song_a / "2.aff").generic_string();
        ctx.difficulty = 2;
        ctx.scene_generation = 1u;
        const bool modified = pipe->run_aff_preprocessors(kValidAff, out_aff, ctx);
        ARK_CHECK(modified);
        ARK_CHECK(out_aff.find("arctap(1500)") != std::string::npos);

        ArkScenecontrolStatus st{};
        st.struct_size = sizeof(st);
        ARK_CHECK(sc_api->get_status(&st));
        ARK_CHECK(st.has_active_graph == 1u);
        ARK_CHECK(std::string_view(st.active_source_id) == "song_a");
    }

    // Step 2: Attempt to load broken chart B -> MUST fail and roll back active state cleanly!
    {
        std::string out_aff;
        AffPreprocessContext ctx{};
        ctx.origin = "native_parse";
        ctx.song_id = "song_b";
        ctx.aff_path = (song_b / "2.aff").generic_string();
        ctx.difficulty = 2;
        ctx.scene_generation = 2u;
        const bool modified = pipe->run_aff_preprocessors(kValidAff, out_aff, ctx);
        ARK_CHECK(!modified);

        ArkScenecontrolStatus st{};
        st.struct_size = sizeof(st);
        ARK_CHECK(sc_api->get_status(&st));
        ARK_CHECK(st.has_active_graph == 0u);
        ARK_CHECK(std::string_view(st.active_source_id).empty());
    }

    // Step 3: Load ordinary non-ArcCreate chart C -> unaffected, not modified, no stale graph!
    {
        std::string out_aff;
        AffPreprocessContext ctx{};
        ctx.origin = "native_parse";
        ctx.song_id = "song_c";
        ctx.aff_path = (song_c / "2.aff").generic_string();
        ctx.difficulty = 2;
        ctx.scene_generation = 3u;
        const bool modified = pipe->run_aff_preprocessors(kOrdinaryAff, out_aff, ctx);
        ARK_CHECK(!modified);

        ArkScenecontrolStatus st{};
        st.struct_size = sizeof(st);
        ARK_CHECK(sc_api->get_status(&st));
        ARK_CHECK(st.has_active_graph == 0u);
    }

    host.shutdown();
}

} // namespace

ARK_REGISTER_TEST(scenecontrol_p8, test_p8_1_kernel_build_caps_and_structured_logic_inspection);
ARK_REGISTER_TEST(scenecontrol_p8, test_p8_2_unified_build_plan_triggers_and_honest_bridge_reporting);
ARK_REGISTER_TEST(scenecontrol_p8, test_p8_3_atomic_rollback_on_injected_failure_and_zero_residue);

} // namespace ark::tests
