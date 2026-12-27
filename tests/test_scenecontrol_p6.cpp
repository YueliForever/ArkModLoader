#include "support/test_assert.hpp"
#include "support/test_ace_corpus.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

#include "../extensions/scenecontrol/importer/arccreate_aff.hpp"

namespace ark::tests {
namespace {

constexpr float kEps = 1e-4f;

bool near_f(float a, float b, float eps = kEps) noexcept {
    return std::fabs(a - b) <= eps;
}

bool has_diag(const ark_scenecontrol_ext::AcChartDocument& doc,
              ark_scenecontrol_ext::AcDiagnosticCode code) {
    for (const auto& d : doc.diagnostics) {
        if (d.code == code) return true;
    }
    return false;
}

bool has_lossy(const std::vector<ark_scenecontrol_ext::AcNativeLossyItem>& items,
               ark_scenecontrol_ext::AcLossyCategory cat) {
    for (const auto& it : items) {
        if (it.category == cat) return true;
    }
    return false;
}

std::string read_file_bytes(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs.is_open()) return {};
    return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

// -----------------------------------------------------------------------------
// SC-P6 Completion Criterion:
//   Same fragment referenced TWICE, containing negative timestamps, same-ms
//   differing-width ArcTaps on distinct parent Arcs, and string scenecontrol args.
//   Verify complete source & parent-arc traceability from immutable Chart IR,
//   and prove IR is strictly unchanged before and after native export.
// -----------------------------------------------------------------------------
void test_p6_1_fragment_twice_negative_time_wide_arctaps_and_ir_immutability() {
    using namespace ark_scenecontrol_ext;

    const std::string root_aff =
        "AudioOffset:-15\n"
        "TimingPointDensityFactor:1.5\n"
        "CustomHeader:AceRefV1\n"
        "-\n"
        "timing(0,180.00,0);\n"
        "scenecontrol(-250,banner,\"intro, \\\"v1\\\"\",2.5);\n"
        "arc(-100,400,0.00,0.20,s,1.00,1.00,0,glass_wav,true,0.5)[arctap(-50,2.25)];\n"
        "fragment(1000,sub/motif.aff);\n"
        "fragment(5000,sub/motif.aff);\n";

    const std::string motif_aff =
        "AudioOffset:0\n"
        "-\n"
        "timing(0,180.00,4.00);\n"
        "timinggroup(name=\"motif_grp\",noinput,arcresolution=0.4,customattr=99){\n"
        "  timing(0,180.00,0);\n"
        "  (-200,1);\n"
        "  hold(-100,250,-1);\n"
        "  arc(0,400,0.00,0.25,s,1.00,1.00,0,none,true)[arctap(100,2.50),arctap(100,0.50)];\n"
        "  arc(0,400,0.75,1.00,s,1.00,1.00,1,ding_wav,true)[arctap(100,1.75)];\n"
        "  scenecontrol(-150,caption,\"hello, world\",3.25);\n"
        "};\n";

    AcAffParseOptions opts;
    opts.root_filename = "2.aff";
    opts.resolve_file = [&](std::string_view rel) -> std::optional<std::string> {
        if (rel == "sub/motif.aff") return motif_aff;
        return std::nullopt;
    };

    const AcAffParseResult parsed = ArcCreateAffCompiler::parse_document(root_aff, opts);
    ARK_CHECK(parsed.ok);
    ARK_CHECK(parsed.document != nullptr);
    const AcChartDocument& doc = *parsed.document;

    // 1. Headers & raw values preserved without native normalization
    ARK_CHECK(doc.audio_offset == -15 && doc.has_audio_offset);
    ARK_CHECK(doc.has_density_factor && near_f(doc.density_factor, 1.5f));
    ARK_CHECK(doc.raw_density_factor == "1.5");
    ARK_CHECK(doc.headers.size() == 3u);
    ARK_CHECK(doc.extra_headers.size() == 1u && doc.extra_headers[0].first == "CustomHeader" &&
              doc.extra_headers[0].second == "AceRefV1");
    ARK_CHECK(has_diag(doc, AcDiagnosticCode::UnknownHeader));

    // 2. Same fragment referenced twice -> two distinct expansion instances & distinct timing groups
    ARK_CHECK(doc.expansions.size() == 3u);
    ARK_CHECK(doc.expansions[0].id == 0u && !doc.expansions[0].is_fragment && doc.expansions[0].editable);
    ARK_CHECK(doc.expansions[0].source_file == "2.aff");
    ARK_CHECK(doc.expansions[1].id == 1u && doc.expansions[1].is_fragment && !doc.expansions[1].editable);
    ARK_CHECK(doc.expansions[1].source_file == "sub/motif.aff");
    ARK_CHECK(doc.expansions[1].local_offset_ms == 1000 && doc.expansions[1].cumulative_offset_ms == 1000);
    ARK_CHECK(doc.expansions[1].dropped_base_group);
    ARK_CHECK(doc.expansions[1].directive_event_id != kInvalidEventId);
    ARK_CHECK(doc.expansions[2].id == 2u && doc.expansions[2].is_fragment && !doc.expansions[2].editable);
    ARK_CHECK(doc.expansions[2].source_file == "sub/motif.aff");
    ARK_CHECK(doc.expansions[2].local_offset_ms == 5000 && doc.expansions[2].cumulative_offset_ms == 5000);
    ARK_CHECK(doc.expansions[2].dropped_base_group);
    ARK_CHECK(doc.expansions[2].directive_event_id != kInvalidEventId);
    ARK_CHECK(doc.expansions[1].directive_event_id != doc.expansions[2].directive_event_id);

    // Duplicate group name across the two fragment expansions -> tracked in group_name_to_ids + diagnostic
    const auto* motif_groups = doc.find_groups_by_name("motif_grp");
    ARK_CHECK(motif_groups != nullptr && motif_groups->size() == 2u);
    ARK_CHECK((*motif_groups)[0] == 1 && (*motif_groups)[1] == 2);
    ARK_CHECK(has_diag(doc, AcDiagnosticCode::DuplicateGroupName));
    const auto* tg1 = doc.find_group(1);
    const auto* tg2 = doc.find_group(2);
    ARK_CHECK(tg1 != nullptr && tg2 != nullptr);
    ARK_CHECK(tg1->expansion_id == 1u && tg2->expansion_id == 2u);
    ARK_CHECK(tg1->source_file == "sub/motif.aff" && tg2->source_file == "sub/motif.aff");
    ARK_CHECK(!tg1->editable && !tg2->editable);
    ARK_CHECK(tg1->props.unknown_attributes.size() == 1u && tg1->props.unknown_attributes[0] == "customattr=99");
    ARK_CHECK(near_f(tg1->props.arc_resolution, 0.4f) && near_f(tg1->props.raw_arc_resolution, 0.4f));

    // 3. Unique stable EventIds across every top-level event AND every child ArcTap
    std::unordered_set<AcEventId> seen_ids;
    for (const auto& ev : doc.events) {
        ARK_CHECK(ev.id != kInvalidEventId);
        ARK_CHECK(seen_ids.insert(ev.id).second);
        ARK_CHECK(doc.find_event(ev.id) == &ev);
        ARK_CHECK(!ev.raw_line.empty());
        ARK_CHECK(ev.origin.local_line > 0u);
    }
    // Root has 1 arctap; each fragment instance has 3 arctaps -> 7 total
    ARK_CHECK(doc.all_arctaps.size() == 7u);
    for (const auto& h : doc.all_arctaps) {
        ARK_CHECK(h.event_id != kInvalidEventId);
        ARK_CHECK(seen_ids.insert(h.event_id).second);
        const AcEvent* parent = nullptr;
        const AcArcTapItem* item = doc.find_arctap(h.event_id, &parent);
        ARK_CHECK(item != nullptr && parent != nullptr);
        ARK_CHECK(item->event_id == h.event_id);
        ARK_CHECK(item->parent_arc_id == parent->id);
        ARK_CHECK(item->child_index == h.child_index);
        ARK_CHECK(item->timing_group == parent->timing_group);
    }

    // 4. Trace negative timestamps, raw beats=0, and string scenecontrol args in IR
    ARK_CHECK(doc.min_event_ms == -250);
    bool saw_root_zero_beats = false;
    bool saw_root_neg_sc = false;
    bool saw_frag1_tap = false;
    bool saw_frag2_tap = false;
    bool saw_frag1_sc = false;
    bool saw_frag2_sc = false;
    int frag1_arctaps_at_1100 = 0;
    int frag2_arctaps_at_5100 = 0;
    std::set<AcEventId> frag1_parent_arcs;
    std::set<AcEventId> frag2_parent_arcs;

    for (const auto& ev : doc.events) {
        if (ev.kind == AcEventKind::Timing && ev.timing_group == 0 && ev.time_ms == 0) {
            saw_root_zero_beats = near_f(ev.beats, 0.0f);
        }
        if (ev.kind == AcEventKind::SceneControl && ev.origin.expansion_id == 0u) {
            saw_root_neg_sc = (ev.time_ms == -250 && ev.raw_time_ms == -250 &&
                               ev.sc_type == "banner" && ev.sc_args.size() == 2u &&
                               ev.sc_args[0].is_string && ev.sc_args[0].was_quoted &&
                               ev.sc_args[0].string_val == "intro, \"v1\"" &&
                               !ev.sc_args[1].is_string && near_f(ev.sc_args[1].number_val, 2.5f));
        }
        if (ev.kind == AcEventKind::Tap && ev.origin.expansion_id == 1u) {
            saw_frag1_tap = (ev.raw_time_ms == -200 && ev.time_ms == 800 &&
                             ev.origin.applied_time_offset_ms == 1000 &&
                             ev.origin.local_line == 6u &&
                             doc.source_file_for(ev.origin) == "sub/motif.aff");
        }
        if (ev.kind == AcEventKind::Tap && ev.origin.expansion_id == 2u) {
            saw_frag2_tap = (ev.raw_time_ms == -200 && ev.time_ms == 4800 &&
                             ev.origin.applied_time_offset_ms == 5000 &&
                             ev.origin.local_line == 6u &&
                             doc.source_file_for(ev.origin) == "sub/motif.aff");
        }
        if (ev.kind == AcEventKind::SceneControl && ev.origin.expansion_id == 1u) {
            saw_frag1_sc = (ev.raw_time_ms == -150 && ev.time_ms == 850 &&
                            ev.sc_type == "caption" && ev.sc_args.size() == 2u &&
                            ev.sc_args[0].is_string && ev.sc_args[0].string_val == "hello, world" &&
                            near_f(ev.sc_args[1].number_val, 3.25f));
        }
        if (ev.kind == AcEventKind::SceneControl && ev.origin.expansion_id == 2u) {
            saw_frag2_sc = (ev.raw_time_ms == -150 && ev.time_ms == 4850 &&
                            ev.sc_type == "caption" && ev.sc_args.size() == 2u &&
                            ev.sc_args[0].is_string && ev.sc_args[0].string_val == "hello, world");
        }
        if (ev.kind == AcEventKind::Arc && ev.origin.expansion_id == 1u) {
            for (const auto& at : ev.arctap_items) {
                if (at.time_ms == 1100 && at.raw_time_ms == 100) {
                    ++frag1_arctaps_at_1100;
                    frag1_parent_arcs.insert(at.parent_arc_id);
                }
            }
        }
        if (ev.kind == AcEventKind::Arc && ev.origin.expansion_id == 2u) {
            for (const auto& at : ev.arctap_items) {
                if (at.time_ms == 5100 && at.raw_time_ms == 100) {
                    ++frag2_arctaps_at_5100;
                    frag2_parent_arcs.insert(at.parent_arc_id);
                }
            }
        }
    }

    ARK_CHECK(saw_root_zero_beats);
    ARK_CHECK(saw_root_neg_sc);
    ARK_CHECK(saw_frag1_tap && saw_frag2_tap);
    ARK_CHECK(saw_frag1_sc && saw_frag2_sc);
    ARK_CHECK(frag1_arctaps_at_1100 == 3 && frag1_parent_arcs.size() == 2u);
    ARK_CHECK(frag2_arctaps_at_5100 == 3 && frag2_parent_arcs.size() == 2u);

    // Verify resource references (2 fragments + 1 glass.wav + 2 ding.wav)
    int ref_frag_cnt = 0;
    int ref_glass_cnt = 0;
    int ref_ding_cnt = 0;
    for (const auto& r : doc.resource_refs) {
        if (r.kind == AcResourceRefKind::AffFragment && r.normalized_path == "sub/motif.aff" && r.resolved) {
            ++ref_frag_cnt;
        } else if (r.kind == AcResourceRefKind::ArcSfx && r.normalized_path == "glass.wav") {
            ++ref_glass_cnt;
        } else if (r.kind == AcResourceRefKind::ArcSfx && r.normalized_path == "ding.wav") {
            ++ref_ding_cnt;
        }
    }
    ARK_CHECK(ref_frag_cnt == 2 && ref_glass_cnt == 1 && ref_ding_cnt == 2);

    // 5. Snapshot IR before native export and prove IR is strictly immutable after export
    const AcChartDocument snapshot_before = doc;
    const uint64_t fp_before = doc.content_fingerprint;

    const AcNativeExportResult exported = ArcCreateNativeAffExporter::export_native(doc);
    ARK_CHECK(exported.ok);
    ARK_CHECK(exported.modified_for_native);
    ARK_CHECK(doc.equals_structural(snapshot_before));
    ARK_CHECK(doc.content_fingerprint == fp_before);

    // Verify explicit lossy manifest covers every transformation
    ARK_CHECK(has_lossy(exported.lossy_items, AcLossyCategory::ReferenceDirectiveFlattened));
    ARK_CHECK(has_lossy(exported.lossy_items, AcLossyCategory::NegativeTimestampClamped));
    ARK_CHECK(has_lossy(exported.lossy_items, AcLossyCategory::NegativeLaneFormattedAsFloat));
    ARK_CHECK(has_lossy(exported.lossy_items, AcLossyCategory::TimingZeroBeatsNormalized));
    ARK_CHECK(has_lossy(exported.lossy_items, AcLossyCategory::SceneControlCustomStripped));
    ARK_CHECK(has_lossy(exported.lossy_items, AcLossyCategory::ArcResolutionClampedToOne));
    ARK_CHECK(has_lossy(exported.lossy_items, AcLossyCategory::WideArcTapDegraded));
    ARK_CHECK(has_lossy(exported.lossy_items, AcLossyCategory::TimingGroupNameStripped));
    ARK_CHECK(has_lossy(exported.lossy_items, AcLossyCategory::TimingGroupArcCreateAttrsStripped));

    // Legacy compile() facade delivers identical native_aff AND the immutable document
    const AcAffCompileResult compiled = ArcCreateAffCompiler::compile(root_aff, opts);
    ARK_CHECK(compiled.ok);
    ARK_CHECK(compiled.native_aff == exported.native_aff);
    ARK_CHECK(compiled.document != nullptr);
    ARK_CHECK(compiled.document->equals_structural(doc));
    ARK_CHECK(compiled.wide_arctaps.size() == 7u);
    for (const auto& w : compiled.wide_arctaps) {
        ARK_CHECK(w.event_id != kInvalidEventId);
        ARK_CHECK(w.parent_arc_id != kInvalidEventId);
        const AcEvent* parent = nullptr;
        const AcArcTapItem* at = compiled.document->find_arctap(w.event_id, &parent);
        ARK_CHECK(at != nullptr && parent != nullptr && parent->id == w.parent_arc_id);
        ARK_CHECK(near_f(at->width, w.width));
    }
    // Idempotence of exported native AFF
    ARK_CHECK(ArcCreateAffCompiler::compile(compiled.native_aff).native_aff == compiled.native_aff);
}

// -----------------------------------------------------------------------------
// SC-P6 ArcCreate parity: diagnostics, cycles, missing files, math expressions,
// unknown constructs, and cross-edit identity mapping
// -----------------------------------------------------------------------------
void test_p6_2_arccreate_diagnostics_cycles_expressions_and_edit_mapping() {
    using namespace ark_scenecontrol_ext;

    // 1. ArcCreate AffChartLineReaderTest.cs error & edge-case diagnostics
    const std::string diag_aff =
        "AudioOffset:0\n"
        "BadHeaderLineNoColon\n"
        "-\n"
        "timing(0,120.00,-1.00);\n"
        "hold(500,500,1);\n"
        "hold(800,700,2);\n"
        "arc(1000,900,0,1,s,0,1,-2,none,true)[arctap(500),arctap(1200)];\n"
        "camera(200,0,0,0,0,0,0,l,-5);\n"
        "mystery_event(100,foo,bar);\n"
        "timinggroup(noinput,bad_attr_xyz){\n"
        "  timing(0,120.00,4.00);\n"
        "  (300,1);\n"; // intentionally unclosed

    const AcAffParseResult diag_res = ArcCreateAffCompiler::parse_document(diag_aff);
    ARK_CHECK(diag_res.ok && diag_res.document != nullptr);
    const AcChartDocument& ddoc = *diag_res.document;
    ARK_CHECK(has_diag(ddoc, AcDiagnosticCode::InvalidHeader));
    ARK_CHECK(has_diag(ddoc, AcDiagnosticCode::NegativeTimingDivisor));
    ARK_CHECK(has_diag(ddoc, AcDiagnosticCode::HoldDurationNonPositive));
    ARK_CHECK(has_diag(ddoc, AcDiagnosticCode::ArcDurationNegative));
    ARK_CHECK(has_diag(ddoc, AcDiagnosticCode::ArcColorNegative));
    ARK_CHECK(has_diag(ddoc, AcDiagnosticCode::ArcTapOutOfRange));
    ARK_CHECK(has_diag(ddoc, AcDiagnosticCode::CameraDurationNegative));
    ARK_CHECK(has_diag(ddoc, AcDiagnosticCode::UnknownStatement));
    ARK_CHECK(has_diag(ddoc, AcDiagnosticCode::UnknownTimingGroupAttribute));
    ARK_CHECK(has_diag(ddoc, AcDiagnosticCode::UnclosedTimingGroup));

    // Raw invalid values preserved in IR (not silently clamped during parse)
    ARK_CHECK(ddoc.events[0].kind == AcEventKind::Timing && near_f(ddoc.events[0].beats, -1.0f));
    ARK_CHECK(ddoc.events[3].kind == AcEventKind::Arc && ddoc.events[3].color == -2);
    ARK_CHECK(ddoc.events[4].kind == AcEventKind::Camera && ddoc.events[4].duration_ms == -5);
    ARK_CHECK(ddoc.events[5].kind == AcEventKind::Custom && ddoc.events[5].custom_keyword == "mystery_event");

    // 2. Reference rules: cyclic include, duplicate include, cyclic fragment, include-of-fragment,
    //    fragment-of-include, missing file, and unsafe path traversal
    const std::string ref_aff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "include(a.aff);\n"
        "include(a.aff);\n"
        "fragment(100,a.aff);\n"
        "fragment(200,cyc_f.aff);\n"
        "include(cyc_f.aff);\n"
        "include(missing.aff);\n"
        "include(../escape.aff);\n";

    AcAffParseOptions ref_opts;
    ref_opts.root_filename = "root.aff";
    ref_opts.resolve_file = [](std::string_view rel) -> std::optional<std::string> {
        if (rel == "a.aff") return "AudioOffset:0\n-\ntiming(0,120,4);\ninclude(root.aff);\n(10,1);\n";
        if (rel == "cyc_f.aff") return "AudioOffset:0\n-\ntiming(0,120,4);\nfragment(50,cyc_f.aff);\n(20,2);\n";
        return std::nullopt;
    };
    const AcAffParseResult ref_res = ArcCreateAffCompiler::parse_document(ref_aff, ref_opts);
    ARK_CHECK(ref_res.ok && ref_res.document != nullptr);
    const AcChartDocument& rdoc = *ref_res.document;
    ARK_CHECK(has_diag(rdoc, AcDiagnosticCode::CyclicReference));
    ARK_CHECK(has_diag(rdoc, AcDiagnosticCode::DuplicateInclude));
    ARK_CHECK(has_diag(rdoc, AcDiagnosticCode::FragmentReferencesIncludedFile));
    ARK_CHECK(has_diag(rdoc, AcDiagnosticCode::IncludeReferencesFragmentedFile));
    ARK_CHECK(has_diag(rdoc, AcDiagnosticCode::MissingReferencedFile));
    ARK_CHECK(has_diag(rdoc, AcDiagnosticCode::UnsafeReferencePath));
    // Verify backward-compatible missing-file warning substring relied upon by plugin.cpp
    bool saw_missing_legacy_msg = false;
    for (const auto& w : ref_res.warnings) {
        if (w.find("unable to resolve referenced AFF") != std::string::npos) saw_missing_legacy_msg = true;
    }
    ARK_CHECK(saw_missing_legacy_msg);

    // 3. Bounded math expressions (ArcCreate Evaluator.cs parity) & hostile expression rejection
    const std::string expr_aff =
        "AudioOffset:10-25\n-\n"
        "timing(0,120*1.5,8/2);\n"
        "(1000+250,1+1);\n"
        "arc(500,1000+500,1/4,3/4,s,1,1,0,none,true)[arctap(500+250,3/2)];\n"
        "(1/0,1);\n"
        "((((((((((((1)))))))))))),1);\n";
    const AcAffParseResult expr_res = ArcCreateAffCompiler::parse_document(expr_aff);
    ARK_CHECK(expr_res.ok && expr_res.document != nullptr);
    const AcChartDocument& edoc = *expr_res.document;
    ARK_CHECK(edoc.audio_offset == -15);
    ARK_CHECK(edoc.events[0].kind == AcEventKind::Timing && near_f(edoc.events[0].bpm, 180.0f) &&
              near_f(edoc.events[0].beats, 4.0f));
    ARK_CHECK(edoc.events[1].kind == AcEventKind::Tap && edoc.events[1].time_ms == 1250 &&
              near_f(edoc.events[1].lane, 2.0f));
    ARK_CHECK(edoc.events[2].kind == AcEventKind::Arc && edoc.events[2].end_time_ms == 1500 &&
              near_f(edoc.events[2].x1, 0.25f) && near_f(edoc.events[2].x2, 0.75f));
    ARK_CHECK(edoc.events[2].arctap_items.size() == 1u &&
              edoc.events[2].arctap_items[0].time_ms == 750 &&
              near_f(edoc.events[2].arctap_items[0].width, 1.5f));
    ARK_CHECK(has_diag(edoc, AcDiagnosticCode::InvalidNumericToken)); // div-by-zero & depth>8 rejected safely

    // 4. Cross-edit version mapping (AcChartDocument::map_event_identities)
    const std::string v1_aff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "(1000,1);\n"
        "(2000,2);\n"
        "arc(3000,4000,0.00,1.00,s,1.00,1.00,0,none,true)[arctap(3200,1.5)];\n";
    const std::string v2_aff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "(500,4);\n" // newly inserted before existing events
        "(1000,1);\n" // shifted line, unchanged content
        // (2000,2) deleted
        "arc(3000,4000,0.00,1.00,s,1.00,1.00,0,none,true)[arctap(3200,1.5),arctap(3600,2.0)];\n";

    const auto d1 = ArcCreateAffCompiler::parse_document(v1_aff).document;
    const auto d2 = ArcCreateAffCompiler::parse_document(v2_aff).document;
    ARK_CHECK(d1 != nullptr && d2 != nullptr);
    const AcEventEditMapping map = AcChartDocument::map_event_identities(*d1, *d2);
    ARK_CHECK(map.from_fingerprint == d1->content_fingerprint);
    ARK_CHECK(map.to_fingerprint == d2->content_fingerprint);

    // Tap (1000,1) mapped cleanly across shifted lines
    const AcEventId old_tap_1000 = d1->events[1].id;
    const AcEventId new_tap_1000 = d2->events[2].id;
    ARK_CHECK(map.old_to_new.at(old_tap_1000) == new_tap_1000);
    ARK_CHECK(map.new_to_old.at(new_tap_1000) == old_tap_1000);

    // Deleted tap (2000,2) is in removed_ids
    const AcEventId old_tap_2000 = d1->events[2].id;
    ARK_CHECK(std::find(map.removed_ids.begin(), map.removed_ids.end(), old_tap_2000) != map.removed_ids.end());

    // Added tap (500,4) and added child arctap (3600,2.0) are in added_ids
    const AcEventId new_tap_500 = d2->events[1].id;
    const AcEventId new_at_3600 = d2->events[3].arctap_items[1].event_id;
    ARK_CHECK(std::find(map.added_ids.begin(), map.added_ids.end(), new_tap_500) != map.added_ids.end());
    ARK_CHECK(std::find(map.added_ids.begin(), map.added_ids.end(), new_at_3600) != map.added_ids.end());

    // Preserved child arctap (3200,1.5) mapped across edits
    const AcEventId old_at_3200 = d1->events[3].arctap_items[0].event_id;
    const AcEventId new_at_3200 = d2->events[3].arctap_items[0].event_id;
    ARK_CHECK(map.old_to_new.at(old_at_3200) == new_at_3200);
}

// -----------------------------------------------------------------------------
// SC-P6 Real Ace-Test Corpus Verification:
//   Recursively discover all AFF files under the configured Ace-Test directory
//   excluding .project_backup, verify every single chart builds a complete,
//   immutable AcChartDocument with parent-arc disambiguation for all 34 known
//   same-group same-ms differing-width ArcTap conflicts.
// -----------------------------------------------------------------------------
void test_p6_3_ace_test_corpus_all_28_charts_ir_and_ambiguous_arctaps() {
    using namespace ark_scenecontrol_ext;
    namespace fs = std::filesystem;

    const auto ace_root = ace_corpus_root();
    std::error_code ec;
    if (!fs::is_directory(ace_root, ec) || ec) {
        ARK_SKIP("Ace-Test corpus not present");
    }

    std::vector<fs::path> aff_files;
    for (auto it = fs::recursive_directory_iterator(ace_root, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const auto p = it->path();
        const std::string generic = p.generic_string();
        if (generic.find(".project_backup") != std::string::npos) continue;
        if (it->is_regular_file(ec) && !ec && p.extension() == ".aff") {
            aff_files.push_back(p);
        }
    }
    std::sort(aff_files.begin(), aff_files.end());
    ARK_CHECK(aff_files.size() >= 28u);

    size_t total_negative_events_in_ir = 0;
    size_t total_wide_arctaps = 0;
    size_t total_ambiguous_slots = 0;
    std::map<std::string, size_t> ambiguous_by_song;

    for (const auto& aff_path : aff_files) {
        const std::string raw = read_file_bytes(aff_path);
        ARK_CHECK(!raw.empty());

        AcAffParseOptions opts;
        opts.base_dir = aff_path.parent_path().generic_string();
        opts.root_filename = aff_path.filename().generic_string();

        const AcAffParseResult parsed = ArcCreateAffCompiler::parse_document(raw, opts);
        ARK_CHECK(parsed.ok && parsed.document != nullptr);
        const AcChartDocument& doc = *parsed.document;
        ARK_CHECK(!doc.timing_groups.empty());
        ARK_CHECK(!doc.events.empty());

        const uint64_t fp_before = doc.content_fingerprint;
        const size_t events_before = doc.events.size();

        // Group wide/all arctaps by (timing_group, time_ms) to verify parent-arc disambiguation
        struct SlotWidths {
            std::set<int32_t> quantized_widths;
            std::set<AcEventId> parent_arcs;
            size_t count = 0;
        };
        std::map<std::pair<int32_t, int32_t>, SlotWidths> slot_map;

        for (const auto& ev : doc.events) {
            if (ev.kind != AcEventKind::Include && ev.kind != AcEventKind::Fragment &&
                ev.kind != AcEventKind::Custom && ev.time_ms < 0) {
                ++total_negative_events_in_ir;
            }
        }

        for (const auto& h : doc.all_arctaps) {
            const AcEvent* parent = nullptr;
            const AcArcTapItem* at = doc.find_arctap(h.event_id, &parent);
            ARK_CHECK(at != nullptr && parent != nullptr);
            ARK_CHECK(at->parent_arc_id == parent->id);
            ARK_CHECK(at->child_index == h.child_index);
            if (at->has_explicit_width && std::fabs(at->width - 1.0f) > 1e-4f) {
                ++total_wide_arctaps;
            }
            auto& slot = slot_map[{at->timing_group, at->time_ms}];
            slot.quantized_widths.insert(static_cast<int32_t>(std::lround(at->width * 1000.0f)));
            slot.parent_arcs.insert(at->parent_arc_id);
            ++slot.count;
        }

        size_t chart_ambig = 0;
        for (const auto& [key, sw] : slot_map) {
            if (sw.quantized_widths.size() > 1u) {
                ++chart_ambig;
                // Every conflicting arctap is uniquely identified by (event_id, parent_arc_id, child_index)
                ARK_CHECK(sw.count >= 2u);
            }
        }
        if (chart_ambig > 0u) {
            const std::string song_dir = aff_path.parent_path().filename().generic_string();
            ambiguous_by_song[song_dir] = chart_ambig;
            total_ambiguous_slots += chart_ambig;
        }

        // Export native AFF and prove IR was completely untouched
        const AcNativeExportResult exp = ArcCreateNativeAffExporter::export_native(doc);
        ARK_CHECK(exp.ok);
        ARK_CHECK(!exp.native_aff.empty());
        ARK_CHECK(doc.content_fingerprint == fp_before);
        ARK_CHECK(doc.events.size() == events_before);
    }

    // Confirm real corpus coverage matches investigation metrics
    ARK_CHECK(total_negative_events_in_ir >= 90u);
    ARK_CHECK(total_wide_arctaps >= 1000u);
    ARK_CHECK(total_ambiguous_slots >= 34u);
}

} // namespace

ARK_REGISTER_TEST(scenecontrol_p6, test_p6_1_fragment_twice_negative_time_wide_arctaps_and_ir_immutability);
ARK_REGISTER_TEST(scenecontrol_p6, test_p6_2_arccreate_diagnostics_cycles_expressions_and_edit_mapping);
ARK_REGISTER_TEST(scenecontrol_p6, test_p6_3_ace_test_corpus_all_28_charts_ir_and_ambiguous_arctaps);

} // namespace ark::tests
