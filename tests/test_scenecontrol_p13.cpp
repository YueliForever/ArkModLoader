#include "support/test_assert.hpp"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "data/zip_archive.hpp"
#include "../extensions/scenecontrol/compiler/sc_lua_compiler.hpp"
#include "../extensions/scenecontrol/core/sc_chart_build_plan.hpp"
#include "../extensions/scenecontrol/importer/arccreate_aff.hpp"
#include "../extensions/scenecontrol/importer/arccreate_package.hpp"
#include "../extensions/scenecontrol/importer/arccreate_provenance.hpp"

namespace ark::tests {
namespace {

bool near_f(float a, float b, float eps = 1e-3f) noexcept {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= eps;
}

std::string read_text(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}

void write_text(const std::filesystem::path& p, const std::string& content) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ofs << content;
}

// -----------------------------------------------------------------------------
// P13-1: Structured Provenance Manifest Roundtrip, Real .arcpkg Import Writing
//        .source/<stem>.provenance.json, Fragment Dependency Hashes & IR Stats
// -----------------------------------------------------------------------------
void test_p13_1_provenance_roundtrip_arcpkg_import_and_ir_stats_manifest() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol_ext;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "ark_test_p13_provenance";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // 1) Pure serialize / parse roundtrip
    {
        AcChartProvenance p{};
        p.chart_stem = "2";
        p.origin = AcProvenanceOrigin::CompatExport;
        p.source_aff_hash = fnv1a64_hex("src");
        p.exported_native_aff_hash = fnv1a64_hex("nat");
        p.ir_content_fingerprint = fnv1a64_hex("ir");
        p.ir_note_count = 42u;
        p.ir_duration_ms = 123456;
        p.ir_audio_offset = -15;
        p.ir_wide_arctap_count = 3u;
        p.ir_timing_group_count = 4u;
        p.dependencies.push_back({".source/2/frag.aff", fnv1a64_hex("frag")});
        p.dependencies.push_back({"2.sc.json", fnv1a64_hex("sc")});

        const std::string json = serialize_provenance_json(p);
        AcChartProvenance parsed{};
        ARK_CHECK(parse_provenance_json(json, parsed));
        ARK_CHECK(parsed.format_version == kAcProvenanceFormatVersion);
        ARK_CHECK(parsed.compiler_version == kAcProvenanceCompilerVersion);
        ARK_CHECK(parsed.arccreate_baseline == kAcProvenanceArcCreateBaseline);
        ARK_CHECK(parsed.chart_stem == "2");
        ARK_CHECK(parsed.origin == AcProvenanceOrigin::CompatExport);
        ARK_CHECK(parsed.source_aff_hash == p.source_aff_hash);
        ARK_CHECK(parsed.exported_native_aff_hash == p.exported_native_aff_hash);
        ARK_CHECK(parsed.ir_note_count == 42u && parsed.ir_duration_ms == 123456);
        ARK_CHECK(parsed.ir_audio_offset == -15 && parsed.ir_wide_arctap_count == 3u);
        ARK_CHECK(parsed.dependencies.size() == 2u);
    }

    // 2) Real .arcpkg import containing fragment + wide arctap + .sc.json
    const fs::path pkg_path = tmp / "sample.arcpkg";
    const fs::path out_dir = tmp / "imported";

    const std::string ogg_bytes("OggS\x00\x02\x00\x00\x00\x00\x00\x00\x00\x00", 14);
    const std::string png_bytes("\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR", 16);
    const std::string index_yml =
        "- identifier: p13_song\n"
        "  type: level\n"
        "  directory: p13_song\n"
        "  settingsFile: project.arcproj\n";
    const std::string proj_yml =
        "charts:\n"
        "  - chartPath: 2.aff\n"
        "    audioPath: base.ogg\n"
        "    jacketPath: base.png\n"
        "    difficulty: Future 10\n"
        "    chartConstant: 10.2\n"
        "    baseBpm: 150\n";
    const std::string frag_aff =
        "AudioOffset:0\n-\n"
        "timing(0,150.00,4.00);\n"
        "arc(200,400,0.20,0.80,s,0.50,0.50,0,none,true)[arctap(300,2.50)];\n";
    const std::string root_aff =
        "AudioOffset:-10\n-\n"
        "timing(0,150.00,4.00);\n"
        "(100,1);\n"
        "fragment(1000,frag.aff);\n"
        "fragment(3000,frag.aff);\n";
    const std::string sc_json = R"([{"Type":"channel.const","Properties":[1]}])";

    const std::vector<ZipWriteEntry> entries = {
        {"index.yml", {}, index_yml, true},
        {"p13_song/project.arcproj", {}, proj_yml, true},
        {"p13_song/2.aff", {}, root_aff, true},
        {"p13_song/frag.aff", {}, frag_aff, true},
        {"p13_song/2.sc.json", {}, sc_json, true},
        {"p13_song/base.ogg", {}, ogg_bytes, true},
        {"p13_song/base.png", {}, png_bytes, true},
    };
    const auto zres = SecureZipWriter::create_from_entries(pkg_path.generic_string(), entries);
    ARK_CHECK(zres.ok);

    ArcCreateZipOps zops{};
    zops.extract_zip_secure = [](const std::string& zp, const std::string& dst,
                                 uint32_t& files, uint64_t& bytes, std::string& err) -> bool {
        const auto r = SecureZipExtractor::extract(zp, dst);
        files = r.file_count;
        bytes = r.total_bytes;
        err = r.error;
        return r.ok;
    };

    ArcCreateImportOptions iopts{};
    iopts.write_source_archive = false;
    const auto ires = ArcCreatePackageImporter::import_package(
        pkg_path.generic_string(), out_dir.generic_string(), zops, iopts);
    ARK_CHECK(ires.ok && ires.levels.size() == 1u && ires.levels[0].difficulties.size() == 1u);

    const auto& lv = ires.levels[0];
    const auto& d = lv.difficulties[0];
    ARK_CHECK(d.provenance_file == ".source/2.provenance.json");
    ARK_CHECK(d.ir_note_count == 3u); // 1 tap + 2 expanded wide arctaps (trace arc is non-scoring)
    ARK_CHECK(d.ir_wide_arctap_count == 2u);
    ARK_CHECK(d.ir_duration_ms == 3400);

    const fs::path song_dir(lv.output_dir);
    ARK_CHECK(fs::exists(song_dir / ".source/2.provenance.json"));
    AcChartProvenance prov{};
    ARK_CHECK(parse_provenance_json(read_text(song_dir / ".source/2.provenance.json"), prov));
    ARK_CHECK(prov.origin == AcProvenanceOrigin::CompatExport);
    ARK_CHECK(prov.source_aff_hash == fnv1a64_hex(root_aff));
    ARK_CHECK(prov.exported_native_aff_hash == fnv1a64_hex(read_text(song_dir / "2.aff")));
    ARK_CHECK(prov.dependencies.size() == 2u); // .source/2/frag.aff + 2.sc.json

    // Manifest JSON carries provenance_file & unified IR stats for Chart Studio!
    const std::string manifest_json = build_arcpkg_manifest_json(ires);
    ARK_CHECK(manifest_json.find("\"provenance_file\":\".source/2.provenance.json\"") != std::string::npos);
    ARK_CHECK(manifest_json.find("\"ir_wide_arctap_count\":2") != std::string::npos);
    ARK_CHECK(manifest_json.find("\"ir_duration_ms\":3400") != std::string::npos);

    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// P13-2: Full Lifecycle: Import -> Restart -> Edit/Replace -> HotRebuild ->
//        Fail Rollback (Zero Width Guessing from Lossy Exported Native AFF)
// -----------------------------------------------------------------------------
void test_p13_2_lifecycle_import_restart_edit_replace_rebuild_and_fail_rollback() {
    using namespace ark_scenecontrol_ext;

    // Simulate imported song folder in virtual song VFS
    const std::string src_aff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "arc(500,1000,0.00,1.00,s,0.50,0.50,0,none,true)[arctap(750,3.00)];\n";
    const auto initial_compile = ArcCreateAffCompiler::compile(src_aff);
    ARK_CHECK(initial_compile.ok && initial_compile.modified_for_native);
    ARK_CHECK(initial_compile.wide_arctaps.size() == 1u && near_f(initial_compile.wide_arctaps[0].width, 3.0f));

    AcChartProvenance prov{};
    prov.chart_stem = "2";
    prov.origin = AcProvenanceOrigin::CompatExport;
    prov.source_aff_hash = fnv1a64_hex(src_aff);
    prov.exported_native_aff_hash = fnv1a64_hex(initial_compile.native_aff);

    std::unordered_map<std::string, std::string> vfs;
    vfs["2.aff"] = initial_compile.native_aff;
    vfs[".source/2.aff"] = src_aff;
    vfs[".source/2.provenance.json"] = serialize_provenance_json(prov);

    auto make_req = [&](std::string_view origin, std::string_view incoming, uint64_t gen) {
        AcChartBuildRequest req{};
        req.origin = origin;
        req.song_id = "p13_life";
        req.difficulty = 2;
        req.scene_generation = gen;
        req.song_root = "/virtual/p13_life";
        req.chart_stem = "2";
        req.incoming_aff_text = incoming;
        req.read_song_file = [&](const std::string& rel) -> std::optional<std::string> {
            auto it = vfs.find(rel);
            return (it != vfs.end()) ? std::optional<std::string>(it->second) : std::nullopt;
        };
        return req;
    };

    // Step 1: Import -> Restart (ColdStart): provenance proves 2.aff == CompatExport -> uses .source/2.aff (width=3.0!)
    AcStagedChartBuild s_restart{};
    ARK_CHECK(ScChartBuildPlanner::stage_chart_build(make_req("native_parse", vfs["2.aff"], 1u), s_restart));
    ARK_CHECK(s_restart.report.provenance_loaded);
    ARK_CHECK(s_restart.report.source_origin == AcProvenanceOrigin::CompatExport);
    ARK_CHECK(s_restart.report.used_source_aff && !s_restart.report.replaced_by_edited_aff);
    ARK_CHECK(!s_restart.report.dependency_stale);
    ARK_CHECK(s_restart.aff.wide_arctaps.size() == 1u && near_f(s_restart.aff.wide_arctaps[0].width, 3.0f));

    // Step 2: User edits/replaces 2.aff directly with standard non-wide arctap (lossy replacement!)
    //         Provenance hash mismatch IMMEDIATELY classifies UserReplaced and NEVER guesses width=3.0!
    const std::string user_replaced_aff =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "(200,2);\n"
        "arc(500,1000,0.00,1.00,s,0.50,0.50,0,none,true)[arctap(750)];\n";
    vfs["2.aff"] = user_replaced_aff;

    AcStagedChartBuild s_replaced{};
    ARK_CHECK(ScChartBuildPlanner::stage_chart_build(make_req("native_parse", vfs["2.aff"], 2u), s_replaced));
    ARK_CHECK(s_replaced.report.provenance_loaded);
    ARK_CHECK(s_replaced.report.source_origin == AcProvenanceOrigin::UserReplaced);
    ARK_CHECK(!s_replaced.report.used_source_aff && s_replaced.report.replaced_by_edited_aff);
    ARK_CHECK(s_replaced.aff.wide_arctaps.empty()); // ZERO width guessing from stale .source/!
    ARK_CHECK(s_replaced.report.ir_note_count == 2u);

    // Step 3: HotRebuild succeeds on valid edit
    AcStagedChartBuild s_hot{};
    auto hot_req = make_req("rebuild", user_replaced_aff, 2u);
    hot_req.had_active_chart = true;
    hot_req.prev_song_id = "p13_life";
    hot_req.prev_generation = 2u;
    ARK_CHECK(ScChartBuildPlanner::stage_chart_build(hot_req, s_hot));
    ARK_CHECK(s_hot.report.trigger == AcBuildTrigger::HotRebuild);
    ARK_CHECK(s_hot.report.ok && !s_hot.report.rolled_back);

    // Step 4: HotRebuild with injected failure rolls back cleanly without corrupting prior build!
    AcStagedChartBuild s_fail{};
    auto fail_req = hot_req;
    fail_req.inject_failure_at_stage = [](std::string_view st) { return st == "validate_ir"; };
    ARK_CHECK(!ScChartBuildPlanner::stage_chart_build(fail_req, s_fail));
    ARK_CHECK(s_fail.report.rolled_back && s_fail.report.failed_stage == "validate_ir");
    // Prior committed build `s_hot` remains completely untouched!
    ARK_CHECK(s_hot.report.ok && s_hot.report.ir_note_count == 2u);
}

// -----------------------------------------------------------------------------
// P13-3: Fragment & Required Lua Script Changes Automatically Mark Provenance
//        Stale and Invalidate Compiled Scenecontrol Cache
// -----------------------------------------------------------------------------
void test_p13_3_fragment_and_lua_dependency_change_invalidates_cache() {
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "ark_test_p13_cache_inval";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    const fs::path song_dir = tmp / "song";
    const fs::path cache_dir = tmp / "cache";

    const std::string frag_v1 = "AudioOffset:0\n-\ntiming(0,120.00,4.00);\n(500,1);\n";
    const std::string frag_v2 = "AudioOffset:0\n-\ntiming(0,180.00,4.00);\n(500,1);\n(1000,2);\n";
    const std::string src_aff = "AudioOffset:0\n-\ninclude(frag.aff);\n";
    const std::string helper_v1 = "return 10.0\n";
    const std::string helper_v2 = "return 42.0\n";
    const std::string init_lua =
        "local h = require('helper')\n"
        "Scene.background.translationX = Channel.constant(h + Context.bpm(1).valueAt(0))\n";

    write_text(song_dir / ".source/2.aff", src_aff);
    write_text(song_dir / ".source/2/frag.aff", frag_v1);
    write_text(song_dir / "Scenecontrol/init.lua", init_lua);
    write_text(song_dir / "Scenecontrol/helper.lua", helper_v1);

    AcAffParseOptions popts{};
    popts.base_dir = (song_dir / ".source/2").generic_string();
    const auto comp_v1 = ArcCreateAffCompiler::compile(src_aff, popts);
    ARK_CHECK(comp_v1.ok && comp_v1.document != nullptr);
    write_text(song_dir / "2.aff", comp_v1.native_aff);

    AcChartProvenance prov{};
    prov.chart_stem = "2";
    prov.origin = AcProvenanceOrigin::CompatExport;
    prov.source_aff_hash = fnv1a64_hex(src_aff);
    prov.exported_native_aff_hash = fnv1a64_hex(comp_v1.native_aff);
    prov.dependencies.push_back({".source/2/frag.aff", fnv1a64_hex(frag_v1)});
    prov.dependencies.push_back({"Scenecontrol/helper.lua", fnv1a64_hex(helper_v1)});
    write_text(song_dir / ".source/2.provenance.json", serialize_provenance_json(prov));

    auto disk_reader = [&](const std::string& rel) -> std::optional<std::string> {
        const fs::path full = song_dir / fs::path(rel);
        if (!fs::is_regular_file(full, ec)) return std::nullopt;
        return read_text(full);
    };

    // 1) Initial compile populates cache
    ScLuaCompileOptions lopts{};
    lopts.scenecontrol_dir = (song_dir / "Scenecontrol").generic_string();
    lopts.chart_stem = "2";
    lopts.document = comp_v1.document;
    lopts.cache_dir = cache_dir.generic_string();
    lopts.enable_cache = true;
    const auto r1 = ScenecontrolLuaCompiler::compile(lopts);
    ARK_CHECK(r1.ok && !r1.cache_hit);

    // Second compile with identical files hits cache!
    const auto r1_hit = ScenecontrolLuaCompiler::compile(lopts);
    ARK_CHECK(r1_hit.ok && r1_hit.cache_hit);

    // 2) Mutate required Lua helper -> provenance detects stale dependency AND cache misses & recompiles!
    write_text(song_dir / "Scenecontrol/helper.lua", helper_v2);
    const auto dec_lua = classify_slot_source(
        comp_v1.native_aff, src_aff, read_text(song_dir / ".source/2.provenance.json"), disk_reader);
    ARK_CHECK(dec_lua.provenance_loaded && dec_lua.dependency_stale);
    ARK_CHECK(dec_lua.stale_dependencies.size() == 1u &&
              dec_lua.stale_dependencies[0] == "Scenecontrol/helper.lua");

    const auto r2 = ScenecontrolLuaCompiler::compile(lopts);
    ARK_CHECK(r2.ok && !r2.cache_hit); // Stale helper digest invalidated .sc-cache!

    // 3) Mutate included fragment -> provenance detects stale fragment AND IR fingerprint invalidates cache!
    write_text(song_dir / ".source/2/frag.aff", frag_v2);
    const auto dec_frag = classify_slot_source(
        comp_v1.native_aff, src_aff, read_text(song_dir / ".source/2.provenance.json"), disk_reader);
    ARK_CHECK(dec_frag.dependency_stale && dec_frag.stale_dependencies.size() == 2u);

    const auto comp_v2 = ArcCreateAffCompiler::compile(src_aff, popts);
    ARK_CHECK(comp_v2.ok && comp_v2.document != nullptr);
    ARK_CHECK(comp_v2.document->content_fingerprint != comp_v1.document->content_fingerprint);
    lopts.document = comp_v2.document;
    const auto r3 = ScenecontrolLuaCompiler::compile(lopts);
    ARK_CHECK(r3.ok && !r3.cache_hit);

    // Verify new compiled graph actually reflects BOTH helper_v2 (42) and frag_v2 BPM (180) = 222!
    ScGraph g3 = r3.graph;
    ScContext ctx{};
    ctx.timing = 0.0;
    ARK_CHECK(g3.sample(ctx));
    bool found_bg = false;
    for (uint32_t uid : g3.controller_nodes()) {
        if (g3.node_type(uid) == "bg") {
            ScModuleSpan pos{};
            ARK_CHECK(g3.module_span(uid, ScModuleId::Position, &pos) && pos.present);
            int32_t tx_ref = -1;
            ARK_CHECK(g3.property_ref(uid, pos.first_prop + 0u, &tx_ref));
            ARK_CHECK(near_f(g3.number_value_or(tx_ref), 222.0f));
            found_bg = true;
        }
    }
    ARK_CHECK(found_bg);

    fs::remove_all(tmp, ec);
}

} // namespace

ARK_REGISTER_TEST(scenecontrol_p13, test_p13_1_provenance_roundtrip_arcpkg_import_and_ir_stats_manifest);
ARK_REGISTER_TEST(scenecontrol_p13, test_p13_2_lifecycle_import_restart_edit_replace_rebuild_and_fail_rollback);
ARK_REGISTER_TEST(scenecontrol_p13, test_p13_3_fragment_and_lua_dependency_change_invalidates_cache);

} // namespace ark::tests
