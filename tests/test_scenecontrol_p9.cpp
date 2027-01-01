#include "support/test_assert.hpp"
#include "support/test_ace_corpus.hpp"
#include "support/test_files.hpp"
#include "support/test_runtime_config.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "ark_scenecontrol_api.h"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "game/views/gameplay_views.hpp"
#include "host/runtime_host.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "../extensions/scenecontrol/core/sc_note_identity.hpp"
#include "../extensions/scenecontrol/importer/arccreate_aff.hpp"

namespace ark::tests {
namespace {

struct P9FakeTypeInfo {
    uintptr_t vtable_ptr = 0;
    const char* name = nullptr;
};

struct P9FakeVTable {
    P9FakeTypeInfo ti{};
    uintptr_t slots[2]{};

    explicit P9FakeVTable(const char* mangled_name) {
        ti.name = mangled_name;
        slots[0] = reinterpret_cast<uintptr_t>(&ti);
        slots[1] = 0;
    }

    [[nodiscard]] void* vptr() noexcept { return &slots[1]; }
};

template <typename T>
void p9_put(std::vector<uint8_t>& buf, size_t off, const T& v) {
    ARK_CHECK(off + sizeof(T) <= buf.size());
    std::memcpy(buf.data() + off, &v, sizeof(T));
}

bool near_f(float a, float b, float eps = 1e-3f) noexcept {
    return std::fabs(a - b) <= eps;
}

std::string read_all_text(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}

// -----------------------------------------------------------------------------
// P9-1: Exact ArcCreate ArcTap visual scale & hitbox formula (TouchInputHandler.cs:366)
//       + per-note kernel AdvancedInputService probe scaling (widening & narrowing)
// -----------------------------------------------------------------------------
void test_p9_1_arctap_metrics_hitbox_formula_and_kernel_per_note_probe() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol_ext;

    // 1) Formula parity across narrow, unit, wide, extreme, zero, and negative widths
    {
        const auto m1 = AcArcTapMetrics::compute(1.0f);
        ARK_CHECK(!m1.untappable && !m1.visual_flipped);
        ARK_CHECK(near_f(m1.visual_scale_x_px, 446.25f));
        ARK_CHECK(near_f(m1.hitbox_half_width_px, 302.0f));

        // width = 2.0 -> hitbox = 302 + 212.5 * 1.0 = 514.5 (NOT 604.0!)
        const auto m2 = AcArcTapMetrics::compute(2.0f);
        ARK_CHECK(near_f(m2.visual_scale_x_px, 892.5f));
        ARK_CHECK(near_f(m2.hitbox_half_width_px, 514.5f));

        // width = 0.5 -> hitbox = 302 - 106.25 = 195.75 (NOT 151.0!)
        const auto m05 = AcArcTapMetrics::compute(0.5f);
        ARK_CHECK(near_f(m05.visual_scale_x_px, 223.125f));
        ARK_CHECK(near_f(m05.hitbox_half_width_px, 195.75f));

        // width = 10.0 -> NOT artificially clamped to 8.0!
        const auto m10 = AcArcTapMetrics::compute(10.0f);
        ARK_CHECK(near_f(m10.visual_scale_x_px, 4462.5f));
        ARK_CHECK(near_f(m10.hitbox_half_width_px, 302.0f + 212.5f * 9.0f));

        // width = 0.0 and negative widths -> untappable, negative flips visual flag cleanly
        const auto m0 = AcArcTapMetrics::compute(0.0f);
        ARK_CHECK(m0.untappable && near_f(m0.visual_scale_x_px, 0.0f) && near_f(m0.hitbox_half_width_px, 0.0f));
        const auto mneg = AcArcTapMetrics::compute(-1.5f);
        ARK_CHECK(mneg.untappable && mneg.visual_flipped && near_f(mneg.visual_scale_x_px, 446.25f * 1.5f));
    }

    // 2) ArcCreate TouchInputHandler.cs:358-378 collision check (world + screen + judgementSize + SkyInputY)
    {
        AcArcTapHitInput in{};
        in.arctap_world_unity = AcVec3{0.0f, 3.0f, 0.0f};
        in.arctap_screen_px = AcVec2{640.0f, 360.0f};
        in.touch_screen_px = AcVec2{9999.0f, 9999.0f}; // isolate world check first
        in.width = 2.0f;                               // hitboxX = 5.145 Unity units
        in.judgement_size = AcVec2{1.0f, 1.0f};
        in.sky_input_y_unity = 5.5f;

        // Inside 5.145 -> hit; outside 5.145 (even inside old wrong 6.04!) -> miss!
        in.touch_vertical_unity = AcVec3{5.10f, 3.0f, 0.0f};
        ARK_CHECK(eval_arctap_collide_arccreate(in));
        in.touch_vertical_unity = AcVec3{5.50f, 3.0f, 0.0f};
        ARK_CHECK(!eval_arctap_collide_arccreate(in));

        // Asymmetric Y bounds: YUp = +2.5 (3.0 -> 5.5), YDown = -3.1 (3.0 -> -0.1)
        // Plus SkyInputY clamp: when arctap.y <= 5.5, touch.y above 5.5 clamps down to 5.5 (still hits!)
        in.touch_vertical_unity = AcVec3{0.0f, 8.0f, 0.0f};
        ARK_CHECK(eval_arctap_collide_arccreate(in));
        in.touch_vertical_unity = AcVec3{0.0f, -0.05f, 0.0f};
        ARK_CHECK(eval_arctap_collide_arccreate(in));
        in.touch_vertical_unity = AcVec3{0.0f, -0.20f, 0.0f};
        ARK_CHECK(!eval_arctap_collide_arccreate(in));

        // judgementSize.x = 1.5 expands hitboxX to 5.145 * 1.5 = 7.7175
        in.judgement_size = AcVec2{1.5f, 1.0f};
        in.touch_vertical_unity = AcVec3{7.60f, 3.0f, 0.0f};
        ARK_CHECK(eval_arctap_collide_arccreate(in));
        in.touch_vertical_unity = AcVec3{7.80f, 3.0f, 0.0f};
        ARK_CHECK(!eval_arctap_collide_arccreate(in));

        // Screen-space fallback (4:3 vs 16:9 aspect ratio via LaneScreenHitboxHorizontal)
        in.judgement_size = AcVec2{1.0f, 1.0f};
        in.touch_vertical_unity = AcVec3{999.0f, 999.0f, 0.0f}; // isolate screen check
        in.lane_screen_hitbox_horiz = 120.0f;
        in.lane_screen_hitbox_vert = 120.0f;
        // Max screen dSx = 120 * 2 * 5.145 / 4.25 = 290.54px
        in.touch_screen_px = AcVec2{640.0f + 285.0f, 360.0f};
        ARK_CHECK(eval_arctap_collide_arccreate(in));
        in.touch_screen_px = AcVec2{640.0f + 295.0f, 360.0f};
        ARK_CHECK(!eval_arctap_collide_arccreate(in));
    }

    // 3) Kernel AdvancedInputService per-note span probe: two ArcTaps at SAME center_x=0
    //    with DIFFERENT widths (narrow=0.5 -> 195.75px, wide=2.0 -> 514.5px) NEVER interfere!
    {
        OnlineSyncIsolator iso;
        iso.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        AdvancedInputService input(nullptr, &iso);
        input.set_sandbox_mode(ARK_SANDBOX_OFFLINE);

        int fake_narrow = 1;
        int fake_wide = 2;
        ARK_CHECK(input.set_arctap_horizontal_span("ark.scenecontrol", &fake_narrow, 0.0f, 195.75f));
        ARK_CHECK(input.set_arctap_horizontal_span("ark.scenecontrol", &fake_wide, 0.0f, 514.5f));

        float probe = 0.0f;
        // Narrow tap: +190px -> |probe| < 302 (HIT); +210px -> |probe| > 302 (MISS!)
        ARK_CHECK(input.match_arctap_span_probe_for_note(&fake_narrow, 190.0f, 0.0f, probe));
        ARK_CHECK(std::fabs(probe) < 302.0f);
        ARK_CHECK(input.match_arctap_span_probe_for_note(&fake_narrow, 210.0f, 0.0f, probe));
        ARK_CHECK(std::fabs(probe) > 302.0f);

        // Wide tap at the EXACT SAME X: +500px -> |probe| < 302 (HIT); +525px -> |probe| > 302 (MISS!)
        ARK_CHECK(input.match_arctap_span_probe_for_note(&fake_wide, 500.0f, 0.0f, probe));
        ARK_CHECK(std::fabs(probe) < 302.0f);
        ARK_CHECK(input.match_arctap_span_probe_for_note(&fake_wide, 525.0f, 0.0f, probe));
        ARK_CHECK(std::fabs(probe) > 302.0f);
    }
}

// -----------------------------------------------------------------------------
// P9-2: Minimal dual-arc same-ms differing-width chart (swapped build order),
//       mirror / ignoremirror, ZERO cross-group fallback & conflicting ambiguity rejection
// -----------------------------------------------------------------------------
void test_p9_2_dual_arc_same_ms_swapped_order_mirror_and_zero_cross_group_fallback() {
    using namespace ark_scenecontrol_ext;

    // Group 0: two distinct skyline arcs BOTH having an ArcTap at exact t=1000ms:
    //   Arc A: [500,1500] x: 0.00 -> 0.25, y: 1.00 -> 1.00, arctap(1000, 2.5)
    //   Arc B: [500,1500] x: 0.75 -> 1.00, y: 0.50 -> 0.50, arctap(1000, 0.5)
    // Group 1 (ignoremirror): Arc C [500,1500] x: 0.10 -> 0.90, y: 0.00 -> 1.00, arctap(1000, 1.75)
    const std::string aff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "arc(500,1500,0.00,0.25,s,1.00,1.00,0,none,true)[arctap(1000,2.5)];\n"
        "arc(500,1500,0.75,1.00,s,0.50,0.50,1,none,true)[arctap(1000,0.5)];\n"
        "timinggroup(ignoremirror){\n"
        "  timing(0,120.00,4.00);\n"
        "  arc(500,1500,0.10,0.90,si,0.00,1.00,0,none,true)[arctap(1000,1.75)];\n"
        "};\n";

    const auto parsed = ArcCreateAffCompiler::parse_document(aff);
    ARK_CHECK(parsed.ok && parsed.document != nullptr);
    const AcChartDocument& doc = *parsed.document;
    ARK_CHECK(doc.all_arctaps.size() == 3u);

    int chart_tok = 1, arcA = 10, arcB = 11, arcC = 12;
    int tapA = 100, tapB = 101, tapC = 102;

    // Feed native details in REVERSED / SWAPPED order (B before A, C first) AND with global mirror ON!
    // Group 0 is mirrored (x -> 1-x, color 0<->1); Group 1 has ignoremirror (un-mirrored!).
    std::vector<ArkLogicArcTapDetail> details;
    {
        ArkLogicArcTapDetail dC{};
        dC.struct_size = sizeof(dC);
        dC.child_index = 0;
        dC.logic_arctap = &tapC;
        dC.parent_logic_arc = &arcC;
        dC.time_ms = 1000;
        dC.timing_group = 1;
        dC.parent_start_ms = 500;
        dC.parent_end_ms = 1500;
        dC.parent_color = 0; // ignoremirror preserved color 0!
        dC.parent_is_skyline = 1;
        dC.chart_is_mirror = 1;
        dC.parent_start_x = 0.10f;
        dC.parent_end_x = 0.90f;
        dC.parent_start_y = 0.00f;
        dC.parent_end_y = 1.00f;
        details.push_back(dC);

        ArkLogicArcTapDetail dB{};
        dB.struct_size = sizeof(dB);
        dB.child_index = 0;
        dB.logic_arctap = &tapB;
        dB.parent_logic_arc = &arcB;
        dB.time_ms = 1000;
        dB.timing_group = 0;
        dB.parent_start_ms = 500;
        dB.parent_end_ms = 1500;
        dB.parent_color = 0; // mirrored from 1 -> 0
        dB.parent_is_skyline = 1;
        dB.chart_is_mirror = 1;
        dB.parent_start_x = 0.25f; // mirrored 1 - 0.75
        dB.parent_end_x = 0.00f;   // mirrored 1 - 1.00
        dB.parent_start_y = 0.50f;
        dB.parent_end_y = 0.50f;
        details.push_back(dB);

        ArkLogicArcTapDetail dA{};
        dA.struct_size = sizeof(dA);
        dA.child_index = 0;
        dA.logic_arctap = &tapA;
        dA.parent_logic_arc = &arcA;
        dA.time_ms = 1000;
        dA.timing_group = 0;
        dA.parent_start_ms = 500;
        dA.parent_end_ms = 1500;
        dA.parent_color = 1; // mirrored from 0 -> 1
        dA.parent_is_skyline = 1;
        dA.chart_is_mirror = 1;
        dA.parent_start_x = 1.00f; // mirrored 1 - 0.00
        dA.parent_end_x = 0.75f;   // mirrored 1 - 0.25
        dA.parent_start_y = 1.00f;
        dA.parent_end_y = 1.00f;
        details.push_back(dA);
    }

    const uint32_t ignore_mirror_groups[] = {1u};
    AcNoteIdentityTable table;
    const auto sum = table.bind_logic_arctaps(doc, 7u, &chart_tok, details, ignore_mirror_groups, "dual_arc_test");
    ARK_CHECK(sum.bound_count == 3u && sum.bound_non_unit_width_count == 3u);
    ARK_CHECK(sum.unmatched_count == 0u && sum.ambiguous_rejected_count == 0u);

    const auto* bA = table.find_by_logic_ptr(&tapA, 7u);
    const auto* bB = table.find_by_logic_ptr(&tapB, 7u);
    const auto* bC = table.find_by_logic_ptr(&tapC, 7u);
    ARK_CHECK(bA != nullptr && near_f(bA->authored_width, 2.5f) && bA->parent_logic_arc == &arcA);
    ARK_CHECK(bB != nullptr && near_f(bB->authored_width, 0.5f) && bB->parent_logic_arc == &arcB);
    ARK_CHECK(bC != nullptr && near_f(bC->authored_width, 1.75f) && bC->parent_logic_arc == &arcC);

    // Session-generation guard: wrong generation returns nullptr!
    ARK_CHECK(table.find_by_logic_ptr(&tapA, 8u) == nullptr);
    ARK_CHECK(table.find_by_event_id(bA->event_id, 7u) == bA);

    // Destroy cleanup: wrong chart pointer doesn't clear; right chart pointer clears cleanly!
    int other_chart = 2;
    ARK_CHECK(!table.clear_for_chart(&other_chart));
    ARK_CHECK(table.size() == 3u);
    ARK_CHECK(table.clear_for_chart(&chart_tok));
    ARK_CHECK(table.empty());

    // ZERO cross-group fallback test: IR has wide arctap in group 1, native only has group 0 at t=1000!
    {
        const std::string g1_aff =
            "AudioOffset:0\n-\n"
            "timing(0,120.00,4.00);\n"
            "timinggroup(){\n"
            "  timing(0,120.00,4.00);\n"
            "  arc(500,1500,0.00,0.25,s,1.00,1.00,0,none,true)[arctap(1000,3.0)];\n"
            "};\n";
        const auto p_g1 = ArcCreateAffCompiler::parse_document(g1_aff);
        ARK_CHECK(p_g1.ok && p_g1.document != nullptr);

        ArkLogicArcTapDetail wrong_grp{};
        wrong_grp.struct_size = sizeof(wrong_grp);
        wrong_grp.logic_arctap = &tapA;
        wrong_grp.parent_logic_arc = &arcA;
        wrong_grp.time_ms = 1000;
        wrong_grp.timing_group = 0; // WRONG group!
        wrong_grp.parent_start_ms = 500;
        wrong_grp.parent_end_ms = 1500;
        wrong_grp.parent_is_skyline = 1;
        wrong_grp.parent_start_x = 0.00f;
        wrong_grp.parent_end_x = 0.25f;
        wrong_grp.parent_start_y = 1.00f;
        wrong_grp.parent_end_y = 1.00f;

        AcNoteIdentityTable tbl_cross;
        const auto s = tbl_cross.bind_logic_arctaps(*p_g1.document, 1u, &chart_tok, {&wrong_grp, 1u}, {}, "no_cross");
        ARK_CHECK(s.bound_count == 0u && s.unmatched_count == 1u);
        ARK_CHECK(!s.diagnostics.empty());
        ARK_CHECK(s.diagnostics[0].timing_group == 1 && s.diagnostics[0].event_id != kInvalidEventId);
    }

    // Conflicting identical-geometry ambiguity test: two identical parent arcs with DIFFERENT widths -> REFUSE!
    {
        const std::string dup_aff =
            "AudioOffset:0\n-\n"
            "timing(0,120.00,4.00);\n"
            "arc(500,1500,0.50,0.50,s,0.50,0.50,0,none,true)[arctap(1000,0.5)];\n"
            "arc(500,1500,0.50,0.50,s,0.50,0.50,0,none,true)[arctap(1000,2.5)];\n";
        const auto p_dup = ArcCreateAffCompiler::parse_document(dup_aff);
        ARK_CHECK(p_dup.ok && p_dup.document != nullptr);

        ArkLogicArcTapDetail d0{}, d1{};
        d0.struct_size = d1.struct_size = sizeof(d0);
        d0.logic_arctap = &tapA;
        d0.parent_logic_arc = &arcA;
        d1.logic_arctap = &tapB;
        d1.parent_logic_arc = &arcB;
        for (auto* d : {&d0, &d1}) {
            d->time_ms = 1000;
            d->timing_group = 0;
            d->parent_start_ms = 500;
            d->parent_end_ms = 1500;
            d->parent_is_skyline = 1;
            d->parent_start_x = 0.50f;
            d->parent_end_x = 0.50f;
            d->parent_start_y = 0.50f;
            d->parent_end_y = 0.50f;
        }
        ArkLogicArcTapDetail arr[2] = {d0, d1};
        AcNoteIdentityTable tbl_dup;
        const auto s = tbl_dup.bind_logic_arctaps(*p_dup.document, 1u, &chart_tok, arr, {}, "conflict_dup");
        ARK_CHECK(s.ambiguous_rejected_count == 2u && s.bound_count == 0u);
        ARK_CHECK(s.diagnostics.size() == 2u);
    }
}

// -----------------------------------------------------------------------------
// P9-3: Real Ace-Test 34+ Ambiguous Slots Verification (Reversed Native Order)
//       + End-to-End RuntimeHost Standalone Plugin Post-Build Binding Test
// -----------------------------------------------------------------------------
void test_p9_3_ace_corpus_ambiguous_slots() {
    using namespace ark::runtime;
    using namespace ark::bindings;
    using namespace ark_scenecontrol_ext;

    // Part A: Real Ace-Test corpus (grode, Doppelganger, hiasobi, InYourMind -> 34+ real slots)
    const auto ace_root = ace_corpus_root();
    if (std::filesystem::exists(ace_root)) {
        size_t charts_checked = 0;
        size_t total_ambiguous_slots_verified = 0;
        size_t total_ambiguous_arctaps_exact_bound = 0;
        size_t total_true_identical_geom_conflicts = 0;

        for (const auto& entry : std::filesystem::recursive_directory_iterator(ace_root)) {
            if (!entry.is_regular_file() || entry.path().extension() != ".aff") continue;
            const std::string pstr = entry.path().generic_string();
            if (pstr.find(".project_backup") != std::string::npos ||
                pstr.find(".cringe_backup") != std::string::npos) continue;

            const std::string raw = read_all_text(entry.path());
            AcAffParseOptions opts;
            opts.base_dir = entry.path().parent_path().generic_string();
            opts.root_filename = entry.path().filename().generic_string();
            const auto parsed = ArcCreateAffCompiler::parse_document(raw, opts);
            ARK_CHECK(parsed.ok && parsed.document != nullptr);
            const AcChartDocument& doc = *parsed.document;
            ++charts_checked;
            if (doc.all_arctaps.empty()) continue;

            // Identify same-(group,time) differing-width slots in this real chart
            struct SlotInfo {
                std::set<int32_t> widths_milli;
                std::vector<AcEventId> ids;
            };
            std::map<std::pair<int32_t, int32_t>, SlotInfo> slots;
            for (const auto& h : doc.all_arctaps) {
                const AcEvent* parent = nullptr;
                const AcArcTapItem* at = doc.find_arctap(h.event_id, &parent);
                if (!at || !parent) continue;
                auto& s = slots[{at->timing_group, at->time_ms}];
                s.widths_milli.insert(static_cast<int32_t>(std::lround(at->width * 1000.0f)));
                s.ids.push_back(at->event_id);
            }

            std::set<AcEventId> amb_ids;
            for (const auto& [key, s] : slots) {
                if (s.widths_milli.size() >= 2u) {
                    ++total_ambiguous_slots_verified;
                    for (AcEventId id : s.ids) amb_ids.insert(id);
                }
            }
            if (amb_ids.empty()) continue;

            // Synthesize native ArkLogicArcTapDetail for every arctap in REVERSED order!
            std::vector<ArkLogicArcTapDetail> native_details;
            native_details.reserve(doc.all_arctaps.size());
            std::unordered_map<const void*, AcEventId> ptr_to_expected_id;
            std::unordered_map<const void*, float> ptr_to_expected_width;

            for (size_t i = 0; i < doc.all_arctaps.size(); ++i) {
                const auto& h = doc.all_arctaps[i];
                const AcEvent* parent = nullptr;
                const AcArcTapItem* at = doc.find_arctap(h.event_id, &parent);
                ARK_CHECK(at != nullptr && parent != nullptr);

                const AcVec2 c_pos = eval_arc_world_xy_cocos(*parent, at->time_ms, false);

                void* fake_tap_ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(0x100000u + i * 16u));
                void* fake_arc_ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(0x800000u + parent->id * 16u));
                ptr_to_expected_id[fake_tap_ptr] = at->event_id;
                ptr_to_expected_width[fake_tap_ptr] = at->width;

                ArkLogicArcTapDetail d{};
                d.struct_size = sizeof(d);
                d.child_index = at->child_index;
                d.logic_arctap = fake_tap_ptr;
                d.parent_logic_arc = fake_arc_ptr;
                d.time_ms = std::max<int32_t>(0, at->time_ms);
                d.timing_group = at->timing_group;
                d.parent_start_ms = std::max<int32_t>(0, parent->time_ms);
                d.parent_end_ms = std::max<int32_t>(d.parent_start_ms, parent->end_time_ms);
                d.parent_color = std::max<int32_t>(0, parent->color);
                d.parent_is_skyline = parent->is_skyline ? 1u : 0u;
                d.chart_is_mirror = 0u;
                d.world_x = c_pos.x;
                d.world_y = c_pos.y;
                d.parent_start_x = parent->x1;
                d.parent_end_x = parent->x2;
                d.parent_start_y = parent->y1;
                d.parent_end_y = parent->y2;
                native_details.push_back(d);
            }
            std::reverse(native_details.begin(), native_details.end());

            int chart_tok = 99;
            AcNoteIdentityTable tbl;
            const auto summary = tbl.bind_logic_arctaps(doc, 1u, &chart_tok, native_details, {}, pstr);
            total_true_identical_geom_conflicts += summary.ambiguous_rejected_count;

            for (const auto& bound : tbl.bound_arctaps()) {
                if (!amb_ids.contains(bound.event_id)) continue;
                // Every bound ambiguous-slot ArcTap MUST match the EXACT expected width (ZERO swaps!)
                ARK_CHECK(near_f(bound.authored_width, ptr_to_expected_width[bound.logic_arctap], 1e-4f));
                ++total_ambiguous_arctaps_exact_bound;
            }
        }
        ARK_CHECK(charts_checked == 28u);
        ARK_CHECK(total_ambiguous_slots_verified >= 34u);
        ARK_CHECK(total_ambiguous_arctaps_exact_bound >= 60u);
    } else {
        ARK_SKIP("Ace-Test corpus not present");
    }
}

void test_p9_3_ace_test_ambiguous_slots_and_e2e_plugin_wide_binding() {
    using namespace ark::runtime;
    using namespace ark::bindings;
    using namespace ark_scenecontrol_ext;

    // Part B: End-to-end RuntimeHost + real ark.scenecontrol DSO + swapped LogicChart post-build
    files::ScopedTempDir tmp("p9_e2e_wide");
    const auto song_dir = tmp.path() / "songs" / "p9_dual";
    const std::string dual_aff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "arc(500,1500,0.00,0.25,s,1.00,1.00,0,none,true)[arctap(1000,2.5)];\n"
        "arc(500,1500,0.75,1.00,s,0.50,0.50,1,none,true)[arctap(1000,0.5)];\n";
    files::write_text_file(song_dir / "2.aff", dual_aff);

    auto cfg = make_test_runtime_config(tmp.path() / "host", {
        .with_extensions = true,
        .open_extension_dsos = true,
    });
    std::erase_if(cfg.first_party_extensions, [](const auto& m) {
        return m.id != "ark.scenecontrol";
    });
    RuntimeHost host;
    const auto start_res = host.start(std::move(cfg));
    ARK_CHECK(start_res.error.empty() && host.is_started());
    host.module_registry().notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
    host.lua_host()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    host.loader()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    auto* pipe = host.service<ChartCompilationService>();
    auto* input = host.service<AdvancedInputService>();
    ARK_CHECK(pipe != nullptr && input != nullptr);

    std::string lowered;
    AffPreprocessContext pctx{};
    pctx.origin = "native_parse";
    pctx.song_id = "p9_dual";
    pctx.aff_path = (song_dir / "2.aff").generic_string();
    pctx.difficulty = 2;
    pctx.scene_generation = 1u;
    ARK_CHECK(pipe->run_aff_preprocessors(dual_aff, lowered, pctx));

    // Build synthetic LogicChart with Arc B BEFORE Arc A (reversed native order!)
    const auto& b = pipe->resolved_bindings();
    P9FakeVTable vt_arc("12LogicArcNote");
    P9FakeVTable vt_at("15LogicArcTapNote");

    std::vector<uint8_t> spA(0x80, 0), epA(0x80, 0), spB(0x80, 0), epB(0x80, 0);
    NotePositionView(spA.data(), b).set_sky_touch(0.00f);
    NotePositionView(epA.data(), b).set_sky_touch(0.25f);
    NotePositionView(spB.data(), b).set_sky_touch(0.75f);
    NotePositionView(epB.data(), b).set_sky_touch(1.00f);

    std::vector<uint8_t> arcA_buf(0x240, 0), arcB_buf(0x240, 0);
    std::vector<uint8_t> tapA_buf(0x200, 0), tapB_buf(0x200, 0);

    p9_put<void*>(tapA_buf, 0, vt_at.vptr());
    LogicArcTapNoteView(tapA_buf.data(), b).set_timing_group_idx(0);
    LogicArcTapNoteView(tapA_buf.data(), b).set_start_time_ms(1000);
    LogicArcTapNoteView(tapA_buf.data(), b).set_world_pos(RawVec3{-318.75f, 550.0f, 0.0f});

    p9_put<void*>(tapB_buf, 0, vt_at.vptr());
    LogicArcTapNoteView(tapB_buf.data(), b).set_timing_group_idx(0);
    LogicArcTapNoteView(tapB_buf.data(), b).set_start_time_ms(1000);
    LogicArcTapNoteView(tapB_buf.data(), b).set_world_pos(RawVec3{318.75f, 325.0f, 0.0f});

    std::vector<void*> tapsA = {tapA_buf.data()};
    std::vector<void*> tapsB = {tapB_buf.data()};

    auto init_arc = [&](std::vector<uint8_t>& buf, void* sp, void* ep, float sy, float ey,
                        int32_t col, std::vector<void*>& taps) {
        p9_put<void*>(buf, 0, vt_arc.vptr());
        LogicArcNoteView av(buf.data(), b);
        av.set_timing_group_idx(0);
        av.set_start_time_ms(500);
        av.set_end_time_ms(1500);
        av.set_void_type(1);
        av.set_color(col);
        av.set_start_y_factor(sy);
        av.set_end_y_factor(ey);
        p9_put<void*>(buf, b.gameplay.logic_note_start_pos_offset, sp);
        p9_put<void*>(buf, b.gameplay.logic_note_end_pos_offset, ep);
        p9_put<void**>(buf, b.gameplay.logic_arc_arctaps_begin_offset, taps.data());
        p9_put<void**>(buf, b.gameplay.logic_arc_arctaps_end_offset, taps.data() + taps.size());
        p9_put<void**>(buf, b.gameplay.logic_arc_arctaps_end_offset + sizeof(void*), taps.data() + taps.size());
    };
    init_arc(arcA_buf, spA.data(), epA.data(), 1.00f, 1.00f, 0, tapsA);
    init_arc(arcB_buf, spB.data(), epB.data(), 0.50f, 0.50f, 1, tapsB);

    // Put Arc B FIRST in all_notes to prove swapped native order still binds accurately!
    std::vector<void*> all_notes = {arcB_buf.data(), arcA_buf.data()};
    std::vector<uint8_t> chart_buf(0x240, 0);
    LogicChartView(chart_buf.data(), b).set_is_mirror(false);
    p9_put<void**>(chart_buf, b.gameplay.logic_chart_all_notes_begin_offset, all_notes.data());
    p9_put<void**>(chart_buf, b.gameplay.logic_chart_all_notes_begin_offset + sizeof(void*),
                   all_notes.data() + all_notes.size());
    p9_put<void**>(chart_buf, b.gameplay.logic_chart_all_notes_begin_offset + 2u * sizeof(void*),
                   all_notes.data() + all_notes.size());

    pipe->dispatch_logic_post_build(chart_buf.data(), nullptr, 0);

    // Verify exact ArcCreate visual width (446.25 * w) AND exact hitbox half-width (302 + 212.5*(w-1))!
    const auto sxA = pipe->note_arctap_scale_x(tapA_buf.data());
    const auto sxB = pipe->note_arctap_scale_x(tapB_buf.data());
    ARK_CHECK(sxA.has_value() && near_f(*sxA, 446.25f * 2.5f));
    ARK_CHECK(sxB.has_value() && near_f(*sxB, 446.25f * 0.5f));

    const auto spnA = input->arctap_span_for(tapA_buf.data());
    const auto spnB = input->arctap_span_for(tapB_buf.data());
    ARK_CHECK(spnA.has_value() && near_f(spnA->second, 302.0f + 212.5f * 1.5f));
    ARK_CHECK(spnB.has_value() && near_f(spnB->second, 302.0f - 212.5f * 0.5f));

    // Verify chart destroy cleans up both chart_pipeline scale_x and input_pipeline spans!
    pipe->on_chart_destroyed(chart_buf.data());
    ARK_CHECK(!pipe->note_arctap_scale_x(tapA_buf.data()).has_value());
    ARK_CHECK(!input->arctap_span_for(tapA_buf.data()).has_value());

    host.shutdown();
}

} // namespace

ARK_REGISTER_TEST(scenecontrol_p9, test_p9_1_arctap_metrics_hitbox_formula_and_kernel_per_note_probe);
ARK_REGISTER_TEST(scenecontrol_p9, test_p9_2_dual_arc_same_ms_swapped_order_mirror_and_zero_cross_group_fallback);
ARK_REGISTER_TEST(scenecontrol_p9, test_p9_3_ace_corpus_ambiguous_slots);
ARK_REGISTER_TEST(scenecontrol_p9, test_p9_3_ace_test_ambiguous_slots_and_e2e_plugin_wide_binding);

} // namespace ark::tests
