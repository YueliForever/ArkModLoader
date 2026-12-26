#include "sc_chart_build_plan.hpp"

#include "../compiler/sc_lua_compiler.hpp"

#include <utility>

namespace ark_scenecontrol_ext {

AcBuildTrigger ScChartBuildPlanner::classify_trigger(std::string_view origin,
                                                     bool had_active_chart,
                                                     std::string_view prev_song_id,
                                                     std::string_view new_song_id,
                                                     uint64_t prev_gen,
                                                     uint64_t new_gen) noexcept {
    if (origin == "rebuild") return AcBuildTrigger::HotRebuild;
    if (origin != "native_parse") return AcBuildTrigger::Unknown;
    if (had_active_chart && !prev_song_id.empty() && prev_song_id == new_song_id &&
        (prev_gen == 0 || new_gen == 0 || new_gen != prev_gen)) {
        return AcBuildTrigger::Retry;
    }
    return AcBuildTrigger::ColdStart;
}

std::vector<AcBuildCategoryEntry> ScChartBuildPlanner::build_category_matrix(
    uint32_t host_caps, const AcChartDocument* doc, bool used_text_bridge) {
    std::vector<AcBuildCategoryEntry> entries;
    entries.reserve(7);

    const bool direct_ctor = (host_caps & ARK_CHART_BUILD_CAP_DIRECT_NOTE_CTOR) != 0u;
    const bool logic_inspect = (host_caps & ARK_CHART_BUILD_CAP_LOGIC_INSPECT) != 0u;

    entries.push_back({
        "base_note_shells",
        direct_ctor ? AcBuildOwnerKind::IrDirectExtension : AcBuildOwnerKind::CompatTextBridge,
        direct_ctor
            ? "Direct native AST/LogicNote construction enabled"
            : "Compatibility text bridge (binding profiles lack native Ast/LogicNote ctors, sizeof, and vtable RVAs)",
    });

    entries.push_back({
        "timing_timeline",
        AcBuildOwnerKind::IrDirectExtension,
        doc ? ("IR-backed AcChartTimeline (" + std::to_string(doc->timing_groups.size()) +
               " groups); compat text still carries native timing for stock scroll")
            : "IR-backed AcChartTimeline",
    });

    entries.push_back({
        "timinggroup_attributes",
        AcBuildOwnerKind::IrDirectExtension,
        "Extended ArcCreate group properties (noinput/fadingholds/anglex/angley/ignoremirror/etc.) owned by IR + extension adapters",
    });

    entries.push_back({
        "wide_arctap_identity",
        logic_inspect ? AcBuildOwnerKind::HostStructuredInspect : AcBuildOwnerKind::CompatTextBridge,
        logic_inspect
            ? "IR parent-arc + child_index bound via ArkChartPipelineAPI::get_logic_arctap_details"
            : "Fallback legacy get_logic_arctaps (host lacks v1.4 get_logic_arctap_details)",
    });

    entries.push_back({
        "camera_and_scenecontrol",
        AcBuildOwnerKind::IrDirectExtension,
        "IR camera events + typed scenecontrol events + ScGraph evaluated directly in extension",
    });

    entries.push_back({
        "includes_and_fragments",
        used_text_bridge ? AcBuildOwnerKind::CompatTextBridge : AcBuildOwnerKind::IrDirectExtension,
        "Expanded once into immutable AcChartDocument with AcExpansionInstance provenance; exported flat for native AffParse",
    });

    entries.push_back({
        "audio_offset_and_metadata",
        AcBuildOwnerKind::IrDirectExtension,
        "Unclamped AudioOffset and raw header attributes preserved in AcChartDocument",
    });

    return entries;
}

bool ScChartBuildPlanner::stage_chart_build(const AcChartBuildRequest& req, AcStagedChartBuild& out_staged) {
    out_staged = AcStagedChartBuild{};
    auto& rep = out_staged.report;
    rep.origin = std::string(req.origin);
    rep.song_id = req.song_id;
    rep.difficulty = req.difficulty;
    rep.scene_generation = req.scene_generation;
    rep.trigger = classify_trigger(req.origin, req.had_active_chart, req.prev_song_id,
                                   req.song_id, req.prev_generation, req.scene_generation);

    if (req.has_host_caps) {
        rep.host_capability_flags = req.host_caps.capability_flags;
        rep.host_stage_flags = req.host_caps.stage_flags;
        rep.direct_note_ctor_supported =
            (req.host_caps.capability_flags & ARK_CHART_BUILD_CAP_DIRECT_NOTE_CTOR) != 0u;
    } else {
        rep.direct_note_ctor_supported = false;
    }
    if (!rep.direct_note_ctor_supported) {
        rep.direct_ctor_blocker =
            "Host binding profiles do not expose native Ast*/Logic{Tap,Hold,Arc,ArcTap}Note constructors, sizeof, or vtable RVAs; retaining compatibility text bridge for base note shells";
    }

    auto fail = [&](std::string_view stage, std::string err) -> bool {
        rep.ok = false;
        rep.rolled_back = true;
        rep.failed_stage = std::string(stage);
        rep.error = std::move(err);
        rep.categories = build_category_matrix(rep.host_capability_flags, nullptr, rep.used_text_bridge);
        return false;
    };

    if (req.origin != "native_parse" && req.origin != "rebuild") {
        return fail("validate_request", "Unsupported chart build origin: " + rep.origin);
    }
    if (req.song_id.empty() || req.difficulty < 0 || req.song_root.empty() || req.chart_stem.empty()) {
        return fail("validate_request", "Missing song_id, difficulty, song_root, or chart_stem");
    }
    if (!req.read_song_file) {
        return fail("validate_request", "Song file reader callback is null");
    }

    // Stage 1: Verify incoming text matches selected slot on native_parse & read songlist palette
    if (req.inject_failure_at_stage && req.inject_failure_at_stage("resolve_source")) {
        return fail("resolve_source", "Injected failure at resolve_source");
    }
    if (req.origin == "native_parse") {
        const auto selected = req.read_song_file(req.chart_stem + ".aff");
        if (!selected || *selected != req.incoming_aff_text) {
            return fail("resolve_source", "Incoming native_parse text does not match selected slot AFF");
        }
    }
    if (req.parse_palette) {
        const auto songlist = req.read_song_file("songlist");
        if (songlist && !req.parse_palette(*songlist, req.difficulty, out_staged.palette)) {
            return fail("resolve_source", "Invalid arc palette in songlist");
        }
    }

    // Stage 2: Parse complete immutable AcChartDocument + export native compatibility AFF
    // Use structured provenance manifest (.source/<stem>.provenance.json) to classify
    // CompatExport vs EditorSaved vs UserReplaced vs LegacyMigrated vs DirectAff without
    // ever guessing wide-arctap widths or scripts from lossy exported native AFF.
    if (req.inject_failure_at_stage && req.inject_failure_at_stage("parse_ir")) {
        return fail("parse_ir", "Injected failure at parse_ir");
    }
    const auto source = req.read_song_file(".source/" + req.chart_stem + ".aff");
    const auto prov_json = req.read_song_file(".source/" + req.chart_stem + ".provenance.json");
    const AcSlotSourceDecision slot_dec = classify_slot_source(
        req.incoming_aff_text, source, prov_json, req.read_song_file);

    rep.provenance_loaded = slot_dec.provenance_loaded;
    rep.source_origin = slot_dec.resolved_origin;
    rep.dependency_stale = slot_dec.dependency_stale;
    rep.stale_dependencies = slot_dec.stale_dependencies;
    rep.dependency_fingerprint = slot_dec.combined_dependency_fingerprint;
    rep.used_source_aff = slot_dec.use_source_aff;
    rep.replaced_by_edited_aff = (slot_dec.resolved_origin == AcProvenanceOrigin::UserReplaced);

    AcAffParseOptions parse_opts;
    parse_opts.base_dir = req.song_root;
    parse_opts.root_filename = req.chart_stem + ".aff";
    parse_opts.resolve_file = [&](std::string_view rel) {
        return req.read_song_file((slot_dec.use_source_aff ? ".source/" + req.chart_stem + "/" : "") + std::string(rel));
    };
    AcAffCompileResult aff = ArcCreateAffCompiler::compile(
        slot_dec.use_source_aff ? std::string_view(*source) : req.incoming_aff_text, parse_opts);
    if (!aff.ok) {
        if (aff.document) rep.diagnostics = aff.document->diagnostics;
        return fail("parse_ir", aff.error.empty() ? "Failed to parse chart AFF into IR" : aff.error);
    }

    // Legacy pre-P13 fallback (no provenance manifest present): detect user-edited <stem>.aff
    if (!slot_dec.provenance_loaded && slot_dec.use_source_aff &&
        !req.incoming_aff_text.empty() &&
        req.incoming_aff_text != aff.native_aff && req.incoming_aff_text != *source) {
        AcAffParseOptions replaced_parse;
        replaced_parse.base_dir = req.song_root;
        replaced_parse.root_filename = req.chart_stem + ".aff";
        replaced_parse.resolve_file = [&](std::string_view rel) {
            return req.read_song_file(std::string(rel));
        };
        AcAffCompileResult replaced_aff = ArcCreateAffCompiler::compile(req.incoming_aff_text, replaced_parse);
        if (replaced_aff.ok && replaced_aff.native_aff != aff.native_aff) {
            aff = std::move(replaced_aff);
            rep.replaced_by_edited_aff = true;
            rep.used_source_aff = false;
            rep.source_origin = AcProvenanceOrigin::UserReplaced;
        }
    }

    if (aff.document) {
        uint32_t tg_cnt = 0;
        compute_ir_summary_stats(*aff.document, rep.ir_note_count, rep.ir_duration_ms,
                                 rep.ir_wide_arctap_count, tg_cnt);
    }

    // Stage 3: Validate IR diagnostics & unresolved include/fragment references
    if (req.inject_failure_at_stage && req.inject_failure_at_stage("validate_ir")) {
        return fail("validate_ir", "Injected failure at validate_ir");
    }
    if (aff.document) rep.diagnostics = aff.document->diagnostics;
    for (const auto& warning : aff.warnings) {
        if (warning.find("unable to resolve referenced AFF") != std::string::npos) {
            return fail("validate_ir", warning);
        }
    }

    // Stage 4: Load .sc.json or compile Scenecontrol Lua directory
    // Precedence matches ArcCreate GameplayLoader.cs:68 (.sc.json takes precedence in play mode)
    // unless caller explicitly requests live Lua compilation (`prefer_lua_over_sc_json`).
    if (req.inject_failure_at_stage && req.inject_failure_at_stage("load_scenecontrol")) {
        return fail("load_scenecontrol", "Injected failure at load_scenecontrol");
    }
    std::optional<ark_scenecontrol::ScGraph> graph;
    const bool has_lua_entry =
        req.read_song_file("Scenecontrol/init.lua").has_value() ||
        req.read_song_file("Scenecontrol/" + req.chart_stem + ".lua").has_value();
    const auto sc_json_opt = req.read_song_file(req.chart_stem + ".sc.json");

    if (sc_json_opt && !(req.prefer_lua_over_sc_json && has_lua_entry)) {
        std::string sc_err;
        if (!ark_scenecontrol::ScGraph::parse_sc_json(*sc_json_opt, &graph.emplace(), &sc_err)) {
            return fail("load_scenecontrol", sc_err.empty() ? "Failed to parse .sc.json" : sc_err);
        }
        rep.scenecontrol_source = AcScSourceKind::ScJson;
    } else if (has_lua_entry) {
        ark_scenecontrol::ScLuaCompileOptions opts;
        opts.scenecontrol_dir = req.song_root + "/Scenecontrol";
        opts.chart_stem = req.chart_stem;
        opts.aff_events = aff.scenecontrol_events;
        opts.document = aff.document;
        opts.cache_dir = req.cache_dir;
        opts.enable_cache = !req.cache_dir.empty();
        auto result = ark_scenecontrol::ScenecontrolLuaCompiler::compile(opts);
        if (!result.ok) {
            return fail("load_scenecontrol", result.error.empty() ? "Lua scenecontrol compilation failed" : result.error);
        }
        graph.emplace(std::move(result.graph));
        rep.scenecontrol_source = AcScSourceKind::LuaCompiled;
    } else {
        rep.scenecontrol_source = AcScSourceKind::None;
    }

    // Stage 5: Decide compatibility text bridge emission
    if (req.inject_failure_at_stage && req.inject_failure_at_stage("export_compat_aff")) {
        return fail("export_compat_aff", "Injected failure at export_compat_aff");
    }
    const bool lower =
        (rep.used_source_aff || aff.modified_for_native ||
         req.incoming_aff_text.find("include(") != std::string_view::npos ||
         req.incoming_aff_text.find("fragment(") != std::string_view::npos) &&
        aff.native_aff != req.incoming_aff_text;

    // Base note shells still enter native AffParse through the compatibility text bridge
    // whenever direct note construction is unavailable.
    rep.used_text_bridge = !rep.direct_note_ctor_supported || lower;
    rep.emitted_lowered_text = lower;
    rep.ok = true;
    rep.rolled_back = false;
    rep.categories = build_category_matrix(rep.host_capability_flags, aff.document.get(), rep.used_text_bridge);

    out_staged.song_id = req.song_id;
    out_staged.difficulty = req.difficulty;
    out_staged.scene_generation = req.scene_generation;
    out_staged.song_root = req.song_root;
    out_staged.chart_stem = req.chart_stem;
    out_staged.aff = std::move(aff);
    out_staged.graph = std::move(graph);
    out_staged.lower_needed = lower;
    return true;
}

} // namespace ark_scenecontrol_ext
