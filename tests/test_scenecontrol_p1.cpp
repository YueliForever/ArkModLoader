#include "support/test_assert.hpp"
#include "support/test_dso.hpp"
#include "support/test_files.hpp"
#include "support/test_runtime_config.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <string>
#include <vector>

#include "ark/core/fs_utf8.hpp"
#include "ark/core/loader.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark_scenecontrol_api.h"
#include "chart_service/aff_document.hpp"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "note_pipeline/note_group_render_service.hpp"
#include "data/zip_archive.hpp"
#include "extensions/first_party_extensions.hpp"
#include "host/runtime_host.hpp"
#include "script_host/lua_script_host.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "../extensions/scenecontrol/core/sc_graph.hpp"
#include "../extensions/scenecontrol/core/sc_json_reader.hpp"
#include "../extensions/scenecontrol/compiler/sc_lua_compiler.hpp"
#include "../extensions/scenecontrol/importer/arccreate_aff.hpp"
#include "../extensions/scenecontrol/importer/arccreate_package.hpp"
#include "../extensions/scenecontrol/importer/safe_yaml.hpp"

namespace {

thread_local bool t_sc_count_allocs = false;
thread_local uint64_t t_sc_alloc_count = 0;

struct ScAllocCounterScope {
    bool prev_enabled;
    uint64_t prev_count;
    ScAllocCounterScope() noexcept
        : prev_enabled(t_sc_count_allocs), prev_count(t_sc_alloc_count) {
        t_sc_alloc_count = 0;
        t_sc_count_allocs = true;
    }
    [[nodiscard]] uint64_t count() const noexcept { return t_sc_alloc_count; }
    ~ScAllocCounterScope() noexcept {
        t_sc_count_allocs = prev_enabled;
        t_sc_alloc_count = prev_count;
    }
};

} // namespace

void* operator new(std::size_t size) {
    if (t_sc_count_allocs) ++t_sc_alloc_count;
    if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) {
    if (t_sc_count_allocs) ++t_sc_alloc_count;
    if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
    throw std::bad_alloc();
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    if (t_sc_count_allocs) ++t_sc_alloc_count;
    return std::malloc(size == 0 ? 1 : size);
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    if (t_sc_count_allocs) ++t_sc_alloc_count;
    return std::malloc(size == 0 ? 1 : size);
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }

namespace ark::tests {

void sc_test_begin_alloc_counting() noexcept {
    t_sc_alloc_count = 0;
    t_sc_count_allocs = true;
}

uint64_t sc_test_end_alloc_counting() noexcept {
    t_sc_count_allocs = false;
    return t_sc_alloc_count;
}

// -----------------------------------------------------------------------------
// P1-1a: Kernel AffDocument bug fixes & pure AFF round-trip fidelity
// -----------------------------------------------------------------------------
void test_p1_1_kernel_aff_fixes() {
    using namespace ark::runtime;

    const std::string aff =
        "AudioOffset:-25\n"
        "TimingPointDensityFactor:1.25\n"
        "-\n"
        "timing(0,172.125,4.00); // fractional BPM must not drift\n"
        "arc(1000,2000,0.00,1.00,s,1.00,1.00,0,none,designant,2.50)[arctap(1500)]; // designant skyline\n"
        "scenecontrol(2200,custom_txt,\"hello, (world)\",3.125); // quoted comma & parens\n"
        "timinggroup(noinput){ // start comment\n"
        "  timing(0,172.125,4.00);\n"
        "  (2500,2);\n"
        "}; // comment after group end must still close timinggroup\n"
        "(3000,3);\n";

    std::vector<std::string> warnings;
    AffDocument doc = AffDocument::parse(aff, &warnings);
    ARK_CHECK(warnings.empty());
    ARK_CHECK(doc.audio_offset == -25);
    ARK_CHECK(doc.timing_groups.size() == 2u);
    ARK_CHECK(doc.events.size() == 6u);

    // Designant arc must be recognized as skyline AND preserve 11th arc_resolution
    ARK_CHECK(doc.events[1].type == AffEventType::Arc);
    ARK_CHECK(doc.events[1].arctype == "designant");
    ARK_CHECK(doc.events[1].is_skyline);
    ARK_CHECK(doc.events[1].has_arc_resolution);
    ARK_CHECK(std::fabs(doc.events[1].arc_resolution - 2.5f) < 1e-4f);

    // Balanced parens + quoted comma preserved in scenecontrol
    ARK_CHECK(doc.events[2].type == AffEventType::SceneControl);
    ARK_CHECK(doc.events[2].sc_type == "custom_txt");
    ARK_CHECK(doc.events[2].sc_params.size() == 2u);
    ARK_CHECK(doc.events[2].sc_params[0] == "\"hello, (world)\"");
    ARK_CHECK(doc.events[2].sc_params[1] == "3.125");

    // `}; // comment` must have closed timing group 1 so (3000,3) is back in group 0
    ARK_CHECK(doc.events[4].timing_group == 1);
    ARK_CHECK(doc.events[5].timing_group == 0);
    ARK_CHECK(doc.events[5].time_ms == 3000);

    // Inject an event with an undeclared timing_group id -> serialize must NOT silently drop it
    AffEvent orphan;
    orphan.type = AffEventType::Tap;
    orphan.timing_group = 99;
    orphan.time_ms = 4000;
    orphan.end_time_ms = 4000;
    orphan.lane = 4.0f;
    doc.events.push_back(orphan);

    const std::string out = doc.serialize();
    ARK_CHECK(out.find("172.125") != std::string::npos);
    ARK_CHECK(out.find("4000,4") != std::string::npos);

    const AffDocument reparsed = AffDocument::parse(out);
    ARK_CHECK(reparsed.events.size() == doc.events.size());
    ARK_CHECK(std::fabs(reparsed.events[0].bpm - 172.125f) < 1e-5f);
    ARK_CHECK(reparsed.events[1].is_skyline && reparsed.events[1].arctype == "designant");
    ARK_CHECK(reparsed.events[1].has_arc_resolution && std::fabs(reparsed.events[1].arc_resolution - 2.5f) < 1e-4f);

    // Chart tail effective end duration (audio length - audio_offset > max_event_ms)
    ARK_CHECK(doc.compute_effective_end_ms(10000, true) == 10025);
    ARK_CHECK(doc.compute_effective_end_ms(2000, false) == 4000);
}

// -----------------------------------------------------------------------------
// P1-1b: Extension Safe YAML parser & YAML-bomb defense
// -----------------------------------------------------------------------------
void test_p1_1_safe_yaml_and_bomb_rejection() {
    using namespace ark_scenecontrol_ext;

    const std::string valid_yaml =
        "- identifier: \"com.test.song\"\n"
        "  type: level\n"
        "  directory: song_a\n"
        "  settingsFile: project.arcproj\n"
        "  alias: >-\n"
        "    Line One\n"
        "    Line Two\n"
        "  unicode: \"\\u3042\\U0001F600\"\n"
        "  flow_arr: [\"#ff00aa\", '#00ffaa80', true, null]\n"
        "  flow_obj: {side: conflict, singleLine: neo}\n";

    std::string err;
    auto parsed = parse_safe_yaml(valid_yaml, &err);
    ARK_CHECK(parsed.has_value());
    ARK_CHECK(parsed->is_arr() && parsed->as_arr()->size() == 1u);
    const YamlValue& item = (*parsed->as_arr())[0];
    ARK_CHECK(item.find("identifier")->as_str() == "com.test.song");
    ARK_CHECK(item.find("alias")->as_str() == "Line One Line Two");
    ARK_CHECK(!item.find("unicode")->as_str().empty());
    ARK_CHECK(item.find("flow_arr")->is_arr() && item.find("flow_arr")->as_arr()->size() == 4u);
    ARK_CHECK((*item.find("flow_arr")->as_arr())[2].is_bool() && (*item.find("flow_arr")->as_arr())[2].as_bool());
    ARK_CHECK((*item.find("flow_arr")->as_arr())[3].is_null());
    ARK_CHECK(item.find("flow_obj")->find("side")->as_str() == "conflict");

    // Billion Laughs anchor/alias bomb must be rejected
    const std::string bomb =
        "a: &a [\"lol\", \"lol\", \"lol\"]\n"
        "b: &b [*a, *a, *a]\n";
    err.clear();
    ARK_CHECK(!parse_safe_yaml(bomb, &err).has_value());
    ARK_CHECK(!err.empty());

    // Tags, tab indentation, duplicate keys, and merge keys must be rejected
    ARK_CHECK(!parse_safe_yaml("k: !!python/object:os.system {}\n").has_value());
    ARK_CHECK(!parse_safe_yaml("a:\n\tb: 1\n").has_value());
    ARK_CHECK(!parse_safe_yaml("a: 1\na: 2\n").has_value());
    ARK_CHECK(!parse_safe_yaml("<<: *base\n").has_value());
}

// -----------------------------------------------------------------------------
// P1-1c: Extension ArcCreate AFF compiler (timinggroup attrs, include/fragment,
//        arcresolution, wide arctap, zero beats, scenecontrol preservation)
// -----------------------------------------------------------------------------
void test_arccreate_native_numeric_tokens() {
    using namespace ark_scenecontrol_ext;
    const auto chart = ArcCreateAffCompiler::compile(
        "AudioOffset:-20\n-\n"
        "camera(-999999,0,-300,-1000,0,26.53,-45,l,1);\n"
        "timing(0,-167.00,4.00);\n"
        "scenecontrol(-2147483648,hidegroup,0,1);\n"
        "scenecontrol(12,trackdisplay,250,0);\n"
        "scenecontrol(30,enwidenlanes,0.50,1);\n"
        "scenecontrol(42,hidegroup,\"custom\",1,2);\n"
        "(-1,-1);\n"
        "hold(12,123,-2);\n"
        "arc(-10000,1457,-0.50,0.50,s,1.00,1.00,0,none,true)[arctap(500,1.75)];\n");
    ARK_CHECK(chart.ok && chart.modified_for_native);
    const auto& native = chart.native_aff;
    ARK_CHECK(native.starts_with("AudioOffset:-20\n-\n"));
    ARK_CHECK(native.find("camera(0,0.00,-300.00,-1000.00,0.00,26.53,-45.00,l,1);") != std::string::npos);
    ARK_CHECK(native.find("timing(0,-167.00,4.00);") != std::string::npos);
    ARK_CHECK(native.find("scenecontrol(0,hidegroup,0.00,1);") != std::string::npos);
    ARK_CHECK(native.find("scenecontrol(12,trackdisplay,250.00,0);") != std::string::npos);
    ARK_CHECK(native.find("scenecontrol(30,enwidenlanes,0.50,1);") != std::string::npos);
    ARK_CHECK(native.find("custom") == std::string::npos);
    ARK_CHECK(native.find("(0,-1.00);") != std::string::npos);
    ARK_CHECK(native.find("hold(12,123,-2.00);") != std::string::npos);
    ARK_CHECK(native.find("arc(0,1457,-0.50,0.50,") != std::string::npos);
    ARK_CHECK(chart.camera_events.size() == 1 && chart.camera_events[0].time_ms == -999999);
    ARK_CHECK(chart.scenecontrol_events.size() == 4 && chart.scenecontrol_events[0].time_ms == INT32_MIN);
    ARK_CHECK(chart.scenecontrol_events[3].args[0].string_val == "custom");
    ARK_CHECK(chart.wide_arctaps.size() == 1 && chart.wide_arctaps[0].width == 1.75f);
    ARK_CHECK(ArcCreateAffCompiler::compile(native).native_aff == native);

    const auto large = ArcCreateAffCompiler::compile(
        "AudioOffset:0\n-\ntiming(0,120,4);\nscenecontrol(3,hidegroup,0,2147483648);\n"
        "timinggroup(anglex=1e30){\ntiming(0,120,4);\n(250,1);\n};\n");
    ARK_CHECK(large.ok && large.modified_for_native);
    ARK_CHECK(large.scenecontrol_events.size() == 1u);
    ARK_CHECK(large.native_aff.find("hidegroup") == std::string::npos);
    ARK_CHECK(large.native_aff.find("(250,1);") != std::string::npos);
    ARK_CHECK(large.timing_groups.size() == 2u);
    const auto& props = large.timing_groups[1].props;
    ARK_CHECK(props.has_angle_x && props.anglex_tenths >= 0 && props.anglex_tenths < 3600);
}

void test_p1_1_arccreate_aff_compiler() {
    using namespace ark_scenecontrol_ext;

    const std::string main_aff =
        "AudioOffset:10\n"
        "-\n"
        "timing(0,180.00,0);\n"
        "scenecontrol(500,my_fx,\"alpha,beta\",1.5);\n"
        "scenecontrol(600,trackhide);\n"
        "timinggroup($boss,noinput,noarccap,noheightindicator,nohead,noshadow,noconnection,"
        "conflict,fadingholds,ignoremirror,autoplay,anglex=30.5,angley=-15,arcresolution=2.5,"
        "judgeoffsetx=0.2,judgesizex=1.5,droprate=3.0,perfectearly=max){\n"
        "  timing(0,180.00,4.00);\n"
        "  arc(1000,2000,0.00,1.00,s,1.00,1.00,0,none,true,2.0)[arctap(1200,1.75),arctap(1600)];\n"
        "}; // close boss group\n"
        "include(sub/inc.aff);\n"
        "fragment(5000,sub/frag.aff);\n"
        "include(../escape.aff);\n";

    const std::string inc_aff =
        "AudioOffset:0\n"
        "-\n"
        "timing(0,180.00,4.00);\n"
        "timinggroup(name=\"inc_grp\",light){\n"
        "  timing(0,180.00,4.00);\n"
        "  (1500,1);\n"
        "};\n";

    const std::string frag_aff =
        "AudioOffset:0\n"
        "-\n"
        "timing(0,180.00,4.00);\n"
        "timinggroup(name=\"frag_grp\"){\n"
        "  timing(0,180.00,4.00);\n"
        "  (200,2);\n"
        "};\n";

    AcAffParseOptions opts;
    opts.resolve_file = [&](std::string_view rel) -> std::optional<std::string> {
        if (rel == "sub/inc.aff") return inc_aff;
        if (rel == "sub/frag.aff") return frag_aff;
        return std::nullopt;
    };

    const AcAffCompileResult res = ArcCreateAffCompiler::compile(main_aff, opts);
    ARK_CHECK(res.ok);
    ARK_CHECK(res.modified_for_native);

    // Group name mapping includes $boss, name="inc_grp", and name="frag_grp"
    ARK_CHECK(res.group_name_to_id.count("boss") == 1u);
    ARK_CHECK(res.group_name_to_id.count("inc_grp") == 1u);
    ARK_CHECK(res.group_name_to_id.count("frag_grp") == 1u);

    const int32_t boss_id = res.group_name_to_id.at("boss");
    const auto& boss_props = res.timing_groups[static_cast<size_t>(boss_id)].props;
    ARK_CHECK(boss_props.no_input && boss_props.no_arc_cap && boss_props.no_height_indicator);
    ARK_CHECK(boss_props.no_head && boss_props.no_shadow && boss_props.no_connection);
    ARK_CHECK(boss_props.fading_holds && boss_props.ignore_mirror && boss_props.autoplay);
    ARK_CHECK(boss_props.side_override == AcSideOverride::Conflict);
    ARK_CHECK(boss_props.anglex_tenths == 305);
    ARK_CHECK(boss_props.angley_tenths == 3450);
    ARK_CHECK(std::fabs(boss_props.arc_resolution - 2.5f) < 1e-4f);
    ARK_CHECK(boss_props.has_judge_offset && std::fabs(boss_props.judge_offset_x - 0.2f) < 1e-4f);
    ARK_CHECK(boss_props.has_judge_size && std::fabs(boss_props.judge_size_x - 1.5f) < 1e-4f);
    ARK_CHECK(boss_props.has_drop_rate && std::fabs(boss_props.drop_rate - 3.0f) < 1e-4f);
    ARK_CHECK(boss_props.judge_map.size() == 1u && boss_props.judge_map[0].first == "perfectearly" &&
              boss_props.judge_map[0].second == "max");

    // All scenecontrol events preserved in metadata; only unknown stripped from native AFF
    ARK_CHECK(res.scenecontrol_events.size() == 2u);
    ARK_CHECK(res.scenecontrol_events[0].type_name == "my_fx");
    ARK_CHECK(res.scenecontrol_events[0].args.size() == 2u);
    ARK_CHECK(res.scenecontrol_events[0].args[0].is_string && res.scenecontrol_events[0].args[0].string_val == "alpha,beta");
    ARK_CHECK(!res.scenecontrol_events[0].args[1].is_string && std::fabs(res.scenecontrol_events[0].args[1].number_val - 1.5f) < 1e-4f);
    ARK_CHECK(res.native_aff.find("my_fx") == std::string::npos);
    ARK_CHECK(res.native_aff.find("scenecontrol(600,trackhide);") != std::string::npos);

    // timing(0,180,0) normalized -> 4.00
    ARK_CHECK(res.native_aff.find("timing(0,180.00,4.00);") != std::string::npos);

    // arcresolution 2.5 * 2.0 = 5.0 written as 11th arc param; wide arctap degraded to arctap(1200)
    ARK_CHECK(res.native_aff.find(",true,5.00)[arctap(1200),arctap(1600)];") != std::string::npos);
    ARK_CHECK(res.wide_arctaps.size() == 1u && res.wide_arctaps[0].time_ms == 1200 &&
              std::fabs(res.wide_arctaps[0].width - 1.75f) < 1e-4f);

    // fragment(5000, sub/frag.aff) shifted (200,2) -> (5200,2)
    ARK_CHECK(res.native_aff.find("(5200,2);") != std::string::npos);

    // Path traversal rejected
    ARK_CHECK(!ArcCreateAffCompiler::sanitize_include_path("../escape.aff").has_value());
    ARK_CHECK(!ArcCreateAffCompiler::sanitize_include_path("/abs.aff").has_value());
    ARK_CHECK(!ArcCreateAffCompiler::sanitize_include_path("a\\b.aff").has_value());

    // Include depth > 4 rejected cleanly without infinite recursion
    AcAffParseOptions depth_opts;
    depth_opts.resolve_file = [](std::string_view rel) -> std::optional<std::string> {
        if (rel == "d1.aff") return "AudioOffset:0\n-\ntiming(0,120,4);\ninclude(d2.aff);\n";
        if (rel == "d2.aff") return "AudioOffset:0\n-\ntiming(0,120,4);\ninclude(d3.aff);\n";
        if (rel == "d3.aff") return "AudioOffset:0\n-\ntiming(0,120,4);\ninclude(d4.aff);\n";
        if (rel == "d4.aff") return "AudioOffset:0\n-\ntiming(0,120,4);\ninclude(d5.aff);\n";
        if (rel == "d5.aff") return "AudioOffset:0\n-\ntiming(0,120,4);\n(9999,1);\n";
        return std::nullopt;
    };
    const auto depth_res = ArcCreateAffCompiler::compile("AudioOffset:0\n-\ntiming(0,120,4);\ninclude(d1.aff);\n", depth_opts);
    ARK_CHECK(depth_res.ok);
    ARK_CHECK(depth_res.native_aff.find("9999") == std::string::npos);
}

// -----------------------------------------------------------------------------
// P1-1d: Extension .arcpkg package importer & security hardening
// -----------------------------------------------------------------------------
void test_p1_1_arcpkg_import_and_security() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol_ext;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "ark_test_p1_1_arcpkg";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // Bind host's SecureZipExtractor / SecureZipWriter via extension adapter interface
    ArcCreateZipOps zip_ops;
    zip_ops.extract_zip_secure = [](const std::string& zp, const std::string& dst,
                                    uint32_t& files, uint64_t& bytes, std::string& err) -> bool {
        const auto r = SecureZipExtractor::extract(zp, dst);
        files = r.file_count;
        bytes = r.total_bytes;
        err = r.error;
        return r.ok;
    };
    zip_ops.create_zip_secure = [](const std::string& src_dir, const std::string& zp,
                                   uint32_t& files, uint64_t& bytes, std::string& err) -> bool {
        std::vector<ZipWriteEntry> entries;
        const auto cr = SecureZipWriter::collect_directory_entries_checked(
            core::path_from_utf8(src_dir), "", entries);
        if (!cr.ok) { err = "collect failed"; return false; }
        const auto wr = SecureZipWriter::create_from_entries(zp, entries);
        files = wr.file_count;
        bytes = wr.total_bytes;
        err = wr.error;
        return wr.ok;
    };

    // Valid synthetic headers
    const std::string ogg_bytes("OggS\x00\x02\x00\x00\x00\x00\x00\x00\x00\x00", 14);
    const std::string png_bytes("\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR", 16);
    const std::string mp4_bytes("\x00\x00\x00\x14" "ftypisom\x00\x00\x02\x00", 16);
    const std::string webm_bytes("\x1a\x45\xdf\xa3\x9f\x42\x86\x81\x01", 9);

    const std::string index_yml =
        "- identifier: \"test.arccreate.alpha\"\n"
        "  type: level\n"
        "  directory: song1\n"
        "  settingsFile: project.arcproj\n"
        "- identifier: \"test.pack.one\"\n"
        "  type: pack\n"
        "  directory: pack1\n"
        "  settingsFile: pack.yml\n";

    const std::string proj_yml =
        "charts:\n"
        "  - chartPath: 2.aff\n"
        "    audioPath: base.ogg\n"
        "    jacketPath: base.png\n"
        "    backgroundPath: bg.png\n"
        "    videoPath: bg.mp4\n"
        "    title: \"Alpha Song\"\n"
        "    composer: \"Composer A\"\n"
        "    charter: \"Charter A\"\n"
        "    difficulty: \"Future 10+\"\n"
        "    chartConstant: 10.8\n"
        "    baseBpm: 180\n"
        "    colors:\n"
        "      arc: [\"#ff0000\", \"#00ff0080\"]\n"
        "      arcLow: [\"#880000\", \"#00880080\"]\n"
        "    skin:\n"
        "      side: conflict\n";

    const std::string pack_yml =
        "packName: \"Test Pack\"\n"
        "imagePath: cover.png\n"
        "levelIdentifiers:\n"
        "  - \"test.arccreate.alpha\"\n";

    const std::string aff_src =
        "AudioOffset:0\n"
        "-\n"
        "timing(0,180.00,0);\n"
        "timinggroup($g1,noarccap,noinput){\n"
        "  timing(0,180.00,4.00);\n"
        "  (1000,1);\n"
        "};\n";

    // Place index.yml NOT as the first ZIP entry to verify Central Directory scan!
    const fs::path pkg_path = tmp / "valid.arcpkg";
    std::vector<ZipWriteEntry> entries = {
        {"song1/project.arcproj", {}, proj_yml, true},
        {"song1/2.aff", {}, aff_src, true},
        {"song1/2.sc.json", {}, R"({"version":1,"nodes":[]})", true},
        {"song1/base.ogg", {}, ogg_bytes, true},
        {"song1/base.png", {}, png_bytes, true},
        {"song1/bg.png", {}, png_bytes, true},
        {"song1/bg.mp4", {}, mp4_bytes, true},
        {"song1/Scenecontrol/init.lua", {}, "Scene.background.active = 1\n", true},
        {"song1/Scenecontrol/overlay.png", {}, png_bytes, true},
        {"pack1/pack.yml", {}, pack_yml, true},
        {"pack1/cover.png", {}, png_bytes, true},
        {"index.yml", {}, index_yml, true},
    };
    const auto wr = SecureZipWriter::create_from_entries(core::path_to_utf8(pkg_path), entries);
    ARK_CHECK(wr.ok);
    ARK_CHECK(ArcCreatePackageImporter::is_arcpkg(core::path_to_utf8(pkg_path)));

    const fs::path out_dir = tmp / "out";
    const auto imp = ArcCreatePackageImporter::import_package(
        core::path_to_utf8(pkg_path), core::path_to_utf8(out_dir), zip_ops);
    ARK_CHECK(imp.ok);
    ARK_CHECK(imp.levels.size() == 1u);
    ARK_CHECK(imp.packs.size() == 1u);
    ARK_CHECK(imp.packs[0].pack_name == "Test Pack");
    ARK_CHECK(imp.packs[0].member_level_ids.size() == 1u);

    const auto& lvl = imp.levels[0];
    ARK_CHECK(lvl.has_lua_scenecontrol);
    ARK_CHECK(lvl.has_compiled_scenecontrol);
    ARK_CHECK(lvl.difficulties.size() == 1u);
    ARK_CHECK(lvl.difficulties[0].rating_class == 2);
    ARK_CHECK(lvl.difficulties[0].rating == 10 && lvl.difficulties[0].rating_plus);
    ARK_CHECK(lvl.difficulties[0].arc_palette_rgb.size() == 4u);
    ARK_CHECK(lvl.difficulties[0].arc_palette_alpha.size() == 4u);
    ARK_CHECK(lvl.difficulties[0].video_file == "2.mp4");
    ARK_CHECK(lvl.difficulties[0].scenecontrol_json == "2.sc.json");

    const fs::path song_out = core::path_from_utf8(lvl.output_dir);
    ARK_CHECK(fs::is_regular_file(song_out / ".source" / "2.aff"));
    ARK_CHECK(fs::is_regular_file(song_out / "2.aff"));
    ARK_CHECK(fs::is_regular_file(song_out / "2.sc.json"));
    ARK_CHECK(fs::is_regular_file(song_out / "Scenecontrol" / "init.lua"));
    ARK_CHECK(fs::is_regular_file(song_out / "Scenecontrol" / "overlay.png"));
    ARK_CHECK(fs::is_regular_file(song_out / "2.mp4"));
    ARK_CHECK(fs::is_regular_file(song_out / "arccreate-source.zip"));
    ARK_CHECK(fs::is_regular_file(song_out / "songlist"));

    // WebM header check helper
    ARK_CHECK(ArcCreatePackageImporter::has_valid_webm_header(
        reinterpret_cast<const uint8_t*>(webm_bytes.data()), webm_bytes.size()));
    ARK_CHECK(!ArcCreatePackageImporter::has_valid_mp4_header(
        reinterpret_cast<const uint8_t*>(webm_bytes.data()), webm_bytes.size()));

    // Malicious .arcpkg containing ELF magic disguised as .png must be rejected
    const fs::path evil_pkg = tmp / "evil_elf.arcpkg";
    std::vector<ZipWriteEntry> evil_entries = entries;
    evil_entries[8].inline_bytes = std::string("\x7f""ELF\x02\x01\x01\x00", 8);
    ARK_CHECK(SecureZipWriter::create_from_entries(core::path_to_utf8(evil_pkg), evil_entries).ok);
    const auto evil_imp = ArcCreatePackageImporter::import_package(
        core::path_to_utf8(evil_pkg), core::path_to_utf8(tmp / "out_evil"), zip_ops);
    ARK_CHECK(!evil_imp.ok);

    // Malicious .arcpkg with YAML alias bomb must be rejected
    const fs::path bomb_pkg = tmp / "bomb.arcpkg";
    std::vector<ZipWriteEntry> bomb_entries = {
        {"index.yml", {}, "a: &a [1, 2]\nb: [*a, *a]\n", true},
    };
    ARK_CHECK(SecureZipWriter::create_from_entries(core::path_to_utf8(bomb_pkg), bomb_entries).ok);
    const auto bomb_imp = ArcCreatePackageImporter::import_package(
        core::path_to_utf8(bomb_pkg), core::path_to_utf8(tmp / "out_bomb"), zip_ops);
    ARK_CHECK(!bomb_imp.ok);

    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// P1-2a: ScGraph easings (all 30+ aliases & ArcCreate quirks), math, folding,
//        waveforms, Perlin/fBm noise, Mono System.Random, & all 12 context channels
// -----------------------------------------------------------------------------
void test_p1_2_sc_graph_easings_math_and_folding() {
    using namespace ark_scenecontrol;

    // Verify key ArcCreate Easing.cs aliases & exact quirks
    ARK_CHECK(parse_sc_easing("l") == ScEasing::Linear);
    ARK_CHECK(parse_sc_easing("s") == ScEasing::Linear);
    ARK_CHECK(parse_sc_easing("cnsti") == ScEasing::InConst);
    ARK_CHECK(parse_sc_easing("cnsto") == ScEasing::OutConst);
    ARK_CHECK(parse_sc_easing("cnstb") == ScEasing::InOutConst);
    ARK_CHECK(parse_sc_easing("si") == ScEasing::InSine);
    ARK_CHECK(parse_sc_easing("so") == ScEasing::OutSine);
    ARK_CHECK(parse_sc_easing("b") == ScEasing::InOutSine);
    ARK_CHECK(parse_sc_easing("2i") == ScEasing::InQuad);
    ARK_CHECK(parse_sc_easing("2o") == ScEasing::OutQuad);
    ARK_CHECK(parse_sc_easing("2b") == ScEasing::InOutQuad);
    ARK_CHECK(parse_sc_easing("3i") == ScEasing::InCubic);
    ARK_CHECK(parse_sc_easing("3o") == ScEasing::OutCubic);
    ARK_CHECK(parse_sc_easing("3b") == ScEasing::InOutCubic);
    ARK_CHECK(parse_sc_easing("4i") == ScEasing::InQuart);
    ARK_CHECK(parse_sc_easing("4o") == ScEasing::OutQuart);
    ARK_CHECK(parse_sc_easing("4b") == ScEasing::InOutQuart);
    ARK_CHECK(parse_sc_easing("5i") == ScEasing::InQuint);
    ARK_CHECK(parse_sc_easing("5o") == ScEasing::OutQuint);
    ARK_CHECK(parse_sc_easing("5b") == ScEasing::InOutQuint);
    ARK_CHECK(parse_sc_easing("exi") == ScEasing::InExpo);
    ARK_CHECK(parse_sc_easing("exo") == ScEasing::OutExpo);
    ARK_CHECK(parse_sc_easing("exb") == ScEasing::InOutExpo);
    ARK_CHECK(parse_sc_easing("ci") == ScEasing::InCirc);
    ARK_CHECK(parse_sc_easing("co") == ScEasing::OutCirc);
    ARK_CHECK(parse_sc_easing("cb") == ScEasing::InOutCirc);
    ARK_CHECK(parse_sc_easing("bki") == ScEasing::InBack);
    ARK_CHECK(parse_sc_easing("bko") == ScEasing::OutBack);
    ARK_CHECK(parse_sc_easing("bkb") == ScEasing::InOutBack);
    ARK_CHECK(parse_sc_easing("eli") == ScEasing::InElastic);
    ARK_CHECK(parse_sc_easing("elo") == ScEasing::OutElastic);
    ARK_CHECK(parse_sc_easing("elb") == ScEasing::InOutElastic);
    ARK_CHECK(parse_sc_easing("bni") == ScEasing::InBounce);
    ARK_CHECK(parse_sc_easing("bno") == ScEasing::OutBounce);
    ARK_CHECK(parse_sc_easing("bnb") == ScEasing::OutBounce);        // Easing.cs quirk!
    ARK_CHECK(parse_sc_easing("inoutbounce") == ScEasing::InOutBounce);

    // Every easing must evaluate finitely over [0, 1]
    for (int e = 0; e <= static_cast<int>(ScEasing::InOutBounce); ++e) {
        const auto easing = static_cast<ScEasing>(e);
        for (float x : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
            ARK_CHECK(std::isfinite(eval_sc_easing(easing, 10.0f, 20.0f, x)));
        }
    }
    // Verify exact InBounce quirk: end - OutBounce(start, end, 1 - x)
    const float ib = eval_sc_easing(ScEasing::InBounce, 10.0f, 20.0f, 0.2f);
    const float expected_ib = 20.0f - eval_sc_easing(ScEasing::OutBounce, 10.0f, 20.0f, 0.8f);
    ARK_CHECK(std::fabs(ib - expected_ib) < 1e-5f);

    // Build a graph covering constant folding, duplicate-timestamp keys, negative start,
    // all math ops, sine/cos/saw/noise/random, and all 12 context channels including ismirroron.
    const std::string json = R"([
      {"Type":"versioning","Properties":[7]},
      {"Type":"channel.const","Properties":[2]},
      {"Type":"channel.const","Properties":[3]},
      {"Type":"channel.sum","Properties":[1,2]},
      {"Type":"channel.product","Properties":[3,2]},
      {"Type":"channel.negate","Properties":[4]},
      {"Type":"channel.inverse","Properties":[1]},
      {"Type":"channel.min","Properties":[1,2]},
      {"Type":"channel.max","Properties":[1,2]},
      {"Type":"channel.clamp","Properties":[4,1,2]},
      {"Type":"channel.exp","Properties":[1,2]},
      {"Type":"channel.modulo","Properties":[3,1]},
      {"Type":"channel.key","Properties":["-500,1,l","1000,2,l","1000,5,l","2000,10,l"]},
      {"Type":"channel.condition","Properties":[12,3,2,1,5]},
      {"Type":"channel.const","Properties":[1000]},
      {"Type":"channel.const","Properties":[0]},
      {"Type":"channel.sine","Properties":[14,15,15,1]},
      {"Type":"channel.cos","Properties":[14,15,15,1]},
      {"Type":"channel.saw","Properties":[14,15,15,1,"linear"]},
      {"Type":"channel.noise","Properties":[2,1,15,1,15]},
      {"Type":"channel.random","Properties":[42,15,14]},
      {"Type":"channel.context.currenttiming","Properties":[]},
      {"Type":"channel.context.currentscore","Properties":[]},
      {"Type":"channel.context.currentcombo","Properties":[]},
      {"Type":"channel.context.droprate","Properties":[]},
      {"Type":"channel.context.bpm","Properties":[0]},
      {"Type":"channel.context.divisor","Properties":[0]},
      {"Type":"channel.context.floorposition","Properties":[0]},
      {"Type":"channel.context.globaloffset","Properties":[]},
      {"Type":"channel.context.screenwidth","Properties":[]},
      {"Type":"channel.context.screenheight","Properties":[]},
      {"Type":"channel.context.is16by9","Properties":null},
      {"Type":"channel.context.ismirroron","Properties":[]}
    ])";

    ScGraph g;
    std::string err;
    ARK_CHECK(ScGraph::parse_sc_json(json, &g, &err));
    ARK_CHECK(g.feature_flags() == SC_FEATURE_ALL);
    ARK_CHECK(g.uses_chart_timing());

    // Pure arithmetic subtrees (nodes 3..11) MUST be constant-folded at load time!
    ARK_CHECK(g.channel_is_folded_constant(3));
    ARK_CHECK(g.channel_is_folded_constant(4));
    ARK_CHECK(g.channel_is_folded_constant(11));
    ARK_CHECK(!g.channel_varies(4));
    ARK_CHECK(g.folded_constant_count() >= 9u);

    // Folded constants are readable even before the first sample()
    ARK_CHECK(std::fabs(g.number_value_or(3) - 5.0f) < 1e-5f);     // 2 + 3
    ARK_CHECK(std::fabs(g.number_value_or(4) - 15.0f) < 1e-5f);    // 5 * 3
    ARK_CHECK(std::fabs(g.number_value_or(5) - (-15.0f)) < 1e-5f); // -15
    ARK_CHECK(std::fabs(g.number_value_or(6) - 0.5f) < 1e-5f);     // 1 / 2
    ARK_CHECK(std::fabs(g.number_value_or(7) - 2.0f) < 1e-5f);     // min(2, 3)
    ARK_CHECK(std::fabs(g.number_value_or(8) - 3.0f) < 1e-5f);     // max(2, 3)
    ARK_CHECK(std::fabs(g.number_value_or(9) - 3.0f) < 1e-5f);     // clamp(15, 2, 3)
    ARK_CHECK(std::fabs(g.number_value_or(10) - 8.0f) < 1e-5f);    // 2^3
    ARK_CHECK(std::fabs(g.number_value_or(11) - 1.0f) < 1e-5f);    // 5 % 2

    ScContext ctx{};
    ctx.timing = -1000.0;
    ctx.score = 9950000.0;
    ctx.combo = 512.0;
    ctx.drop_rate = 5.5;
    ctx.bpm = 185.0;
    ctx.divisor = 4.0;
    ctx.floor = 123.5;
    ctx.global_offset = -12.0;
    ctx.screen_width = 2400.0;
    ctx.screen_height = 1080.0;
    ctx.is_16_by_9 = 0.0;
    ctx.is_mirror_on = 1.0;

    ARK_CHECK(g.sample(ctx));
    // Negative timing clamps to first key (-500 -> 1.0)
    ARK_CHECK(std::fabs(g.number_value_or(12) - 1.0f) < 1e-5f);
    // Condition: 1.0 < 5.0 -> ifBelow (-15)
    ARK_CHECK(std::fabs(g.number_value_or(13) - (-15.0f)) < 1e-5f);
    // Context channels including ismirroron
    ARK_CHECK(std::fabs(g.number_value_or(21) - (-1000.0f)) < 1e-4f);
    ARK_CHECK(std::fabs(g.number_value_or(22) - 9950000.0f) < 1.0f);
    ARK_CHECK(std::fabs(g.number_value_or(23) - 512.0f) < 1e-4f);
    ARK_CHECK(std::fabs(g.number_value_or(24) - 5.5f) < 1e-4f);
    ARK_CHECK(std::fabs(g.number_value_or(25) - 185.0f) < 1e-4f);
    ARK_CHECK(std::fabs(g.number_value_or(26) - 4.0f) < 1e-4f);
    ARK_CHECK(std::fabs(g.number_value_or(27) - 123.5f) < 1e-4f);
    ARK_CHECK(std::fabs(g.number_value_or(28) - (-12.0f)) < 1e-4f);
    ARK_CHECK(std::fabs(g.number_value_or(29) - 2400.0f) < 1e-4f);
    ARK_CHECK(std::fabs(g.number_value_or(30) - 1080.0f) < 1e-4f);
    ARK_CHECK(std::fabs(g.number_value_or(31) - 0.0f) < 1e-4f);
    ARK_CHECK(std::fabs(g.number_value_or(32) - 1.0f) < 1e-4f);

    // Duplicate timestamp at t = 1000: later ordinal (5.0) takes over at t = 1000 and interpolates to 10.0 at t = 2000
    ctx.timing = 250.0; // midpoint between -500 (1) and 1000 (2) -> 1.5
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(std::fabs(g.number_value_or(12) - 1.5f) < 1e-4f);

    ctx.timing = 1000.0;
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(std::fabs(g.number_value_or(12) - 5.0f) < 1e-4f);
    ARK_CHECK(std::fabs(g.number_value_or(13) - 2.0f) < 1e-4f); // 5 == 5 -> ifEqual (2)

    ctx.timing = 1500.0; // midpoint between (1000, 5) and (2000, 10) -> 7.5
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(std::fabs(g.number_value_or(12) - 7.5f) < 1e-4f);
    ARK_CHECK(std::fabs(g.number_value_or(13) - 3.0f) < 1e-4f); // 7.5 > 5 -> ifAbove (3)

    // Sine/Cos/Saw at t = 250 (quarter period of 1000ms)
    ctx.timing = 250.0;
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(std::fabs(g.number_value_or(16) - 2.0f) < 1e-4f); // 0 + 2 * sin(pi/2) = 2
    ARK_CHECK(std::fabs(g.number_value_or(17) - 0.0f) < 1e-4f); // 0 + 2 * cos(pi/2) = 0
    ARK_CHECK(std::fabs(g.number_value_or(18) - 0.5f) < 1e-4f); // saw 0..2 at 0.25 = 0.5
    ARK_CHECK(std::isfinite(g.number_value_or(19)));

    // Deterministic Mono System.Random: reset_random reproduces identical sequence
    g.reset_random();
    ARK_CHECK(g.sample(ctx));
    const float r0 = g.number_value_or(20);
    ARK_CHECK(g.sample(ctx));
    const float r1 = g.number_value_or(20);
    ARK_CHECK(r0 != r1);
    g.reset_random();
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(std::fabs(g.number_value_or(20) - r0) < 1e-6f);
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(std::fabs(g.number_value_or(20) - r1) < 1e-6f);
}

// -----------------------------------------------------------------------------
// P1-2b: ObserveTrigger, JudgementTrigger, all 4 TriggerChannels, rewind replay,
//        String/Text channels (UTF-8, revision tracking), and .sc.json roundtrip
// -----------------------------------------------------------------------------
void test_observe_shared_and_seek() {
    using namespace ark_scenecontrol;
    for (bool reverse : {false, true}) {
        std::string graph = R"([
          {"Type":"versioning","Properties":[7]},
          {"Type":"channel.const","Properties":[10]},
          {"Type":"channel.const","Properties":[100]},
          {"Type":"channel.const","Properties":[5]},
          {"Type":"channel.key","Properties":["0,0,l","1000,10,l","2000,0,l"]},
          {"Type":"trigger.observe","Properties":[4,3,3,1,2,"linear"]},
          {"Type":"channel.trigger.set","Properties":[5]},
          {"Type":"channel.trigger.loop","Properties":[5]},
          {"Type":"channel.trigger.set","Properties":[5]},
          {"Type":"channel.trigger.accumulate","Properties":[5]},
          {"Type":"channel.context.currentscore","Properties":[]},
          {"Type":"channel.context.currentcombo","Properties":[]}
        ])";
        if (reverse) {
            graph.replace(graph.find("trigger.set"), 11, "trigger.accumulate");
            graph.replace(graph.rfind("trigger.accumulate"), 18, "trigger.set");
        }
        const unsigned set_id = reverse ? 9u : 6u, sum_id = reverse ? 6u : 9u;
        ScGraph g;
        std::string error;
        ARK_CHECK(ScGraph::parse_sc_json(graph, &g, &error));
        ScContext ctx{};
        ctx.score = 1234;
        ctx.combo = 8;
        auto check = [&](int ms, float set, float loop, float sum) {
            ctx.timing = ms;
            ARK_CHECK(g.sample(ctx));
            ARK_CHECK(g.number_value_or(set_id) == set && g.number_value_or(8) == set);
            ARK_CHECK(std::fabs(g.number_value_or(7) - loop) < 1e-4f);
            ARK_CHECK(std::fabs(g.number_value_or(sum_id) - sum) < 1e-4f);
            ARK_CHECK(g.number_value_or(10) == 1234 && g.number_value_or(11) == 8);
        };
        // Steady-state & rewind replay MUST perform ZERO heap allocations!
        sc_test_begin_alloc_counting();
        check(600, 10, 10, 10);
        check(499, 0, 0, 0);
        check(500, 10, 0, 0);
        check(501, 10, 0.1f, 0.1f);
        check(600, 10, 10, 10);
        check(600, 10, 10, 10);
        check(1600, 10, 10, 20);
        check(600, 10, 10, 10);
        ctx.discontinuity = true;
        check(600, 10, 10, 10);
        ctx.discontinuity = false;
        ctx.judgement_history_available = true;
        check(1550, 10, 5, 15);
        ARK_CHECK(sc_test_end_alloc_counting() == 0u);
    }

    // Same-millisecond multiple events: two independent ObserveTriggers both crossing at t=500ms
    {
        const std::string multi_same_ms = R"([
          {"Type":"versioning","Properties":[7]},
          {"Type":"channel.const","Properties":[10]},
          {"Type":"channel.const","Properties":[100]},
          {"Type":"channel.const","Properties":[5]},
          {"Type":"channel.key","Properties":["0,0,l","1000,10,l","2000,0,l"]},
          {"Type":"channel.key","Properties":["0,10,l","1000,0,l","2000,10,l"]},
          {"Type":"trigger.observe","Properties":[4,3,3,1,2,"linear"]},
          {"Type":"trigger.observe","Properties":[5,3,3,1,2,"linear"]},
          {"Type":"channel.trigger.stack","Properties":[6,7]},
          {"Type":"channel.trigger.set","Properties":[6]},
          {"Type":"channel.trigger.set","Properties":[7]},
          {"Type":"channel.trigger.accumulate","Properties":[6,7]}
        ])";
        ScGraph g;
        std::string error;
        ARK_CHECK(ScGraph::parse_sc_json(multi_same_ms, &g, &error));
        ScContext ctx{};
        // 1. Direct jump to 600ms
        ctx.timing = 600.0;
        ARK_CHECK(g.sample(ctx));
        const float jump_stack = g.number_value_or(8);
        const float jump_acc = g.number_value_or(11);
        ARK_CHECK(std::fabs(jump_stack - 20.0f) < 1e-4f);
        ARK_CHECK(std::fabs(jump_acc - 10.0f) < 1e-4f);
        ARK_CHECK(g.number_value_or(9) == 10.0f && g.number_value_or(10) == 10.0f);
        // 2. Smooth play across 499 -> 500 -> 501 -> 600
        g.reset_triggers();
        sc_test_begin_alloc_counting();
        ctx.timing = 499.0; ARK_CHECK(g.sample(ctx));
        ARK_CHECK(std::fabs(g.number_value_or(8)) < 1e-4f);
        ctx.timing = 500.0; ARK_CHECK(g.sample(ctx));
        ARK_CHECK(std::fabs(g.number_value_or(8)) < 1e-4f);
        ctx.timing = 501.0; ARK_CHECK(g.sample(ctx));
        ARK_CHECK(std::fabs(g.number_value_or(8) - 0.2f) < 1e-3f);
        ARK_CHECK(std::fabs(g.number_value_or(11) - 0.1f) < 1e-3f);
        ctx.timing = 600.0; ARK_CHECK(g.sample(ctx));
        ARK_CHECK(std::fabs(g.number_value_or(8) - jump_stack) < 1e-4f);
        ARK_CHECK(std::fabs(g.number_value_or(11) - jump_acc) < 1e-4f);
        // 3. Past 1000ms (1600ms -> 4 total crossings = 40 stack / 20 acc), then rewind to 600ms
        ctx.timing = 1600.0; ARK_CHECK(g.sample(ctx));
        ARK_CHECK(std::fabs(g.number_value_or(8) - 40.0f) < 1e-4f);
        ARK_CHECK(std::fabs(g.number_value_or(11) - 20.0f) < 1e-4f);
        ctx.timing = 600.0; ARK_CHECK(g.sample(ctx));
        ARK_CHECK(std::fabs(g.number_value_or(8) - jump_stack) < 1e-4f);
        ARK_CHECK(std::fabs(g.number_value_or(11) - jump_acc) < 1e-4f);
        ARK_CHECK(sc_test_end_alloc_counting() == 0u);
    }

    // Non-linear eased keyframe on a long song (>200,000ms): bounded fixed-stepping succeeds & matches seek/rewind
    {
        const std::string nonlinear = R"([
          {"Type":"versioning","Properties":[7]},
          {"Type":"channel.const","Properties":[10]},
          {"Type":"channel.const","Properties":[100]},
          {"Type":"channel.const","Properties":[5]},
          {"Type":"channel.key","Properties":["0,0,inoutsine","1000,10,l"]},
          {"Type":"trigger.observe","Properties":[4,3,3,1,2,"linear"]},
          {"Type":"channel.trigger.accumulate","Properties":[5]}
        ])";
        ScGraph g;
        std::string error;
        ARK_CHECK(ScGraph::parse_sc_json(nonlinear, &g, &error));
        ScContext ctx{};
        ctx.timing = 250000.0;
        ARK_CHECK(g.sample(ctx));
        ARK_CHECK(std::fabs(g.number_value_or(6) - 10.0f) < 1e-4f);
        ctx.timing = 600.0;
        ARK_CHECK(g.sample(ctx));
        ARK_CHECK(std::fabs(g.number_value_or(6) - 10.0f) < 1e-4f);
    }
}

void test_lua_protected_oom_and_dependencies() {
    using namespace ark_scenecontrol;
    namespace fs = std::filesystem;
    using Stage = ScLuaAllocationStage;
    const auto root = fs::temp_directory_path() / "ark_sc_deps_test";
    std::error_code ec;
    fs::remove_all(root, ec);

    // 1. OOM fault injection across all 4 stages with cache enabled: fails cleanly, writes NO cache, recovers!
    const auto oom_cache = root / "oom_cache";
    ScLuaCompileOptions opts;
    opts.init_lua_source = "addScenecontrol('paint', 1, function(e) Scene.background.translationX=7 end)";
    opts.aff_events = {{0, 0, "paint", {}, {{true, std::string(2048, 'a'), 0}}}};
    opts.cache_dir = core::path_to_utf8(oom_cache);
    opts.enable_cache = true;
    static Stage denied;
    for (auto stage : {Stage::Setup, Stage::EventTable, Stage::EventString, Stage::Script}) {
        denied = stage;
        opts.allow_growth = +[](Stage at) noexcept { return at != denied; };
        auto result = ScenecontrolLuaCompiler::compile(opts);
        ARK_CHECK(!result.ok && !result.error.empty() && result.graph.node_count() == 0);
        ARK_CHECK(!fs::exists(oom_cache) || fs::is_empty(oom_cache));
    }
    opts.allow_growth = nullptr;
    {
        auto ok_res = ScenecontrolLuaCompiler::compile(opts);
        ARK_CHECK(ok_res.ok && !ok_res.cache_hit);
        auto hit_res = ScenecontrolLuaCompiler::compile(opts);
        ARK_CHECK(hit_res.ok && hit_res.cache_hit);
    }
    opts.enable_cache = false;
    opts.init_lua_source = "addScenecontrol('paint', 9999999, function() end)";
    ARK_CHECK(!ScenecontrolLuaCompiler::compile(opts).ok);
    // Event byte budget guard before VM creation
    opts.init_lua_source = "addScenecontrol('paint', 1, function() end)";
    opts.memory_limit_bytes = 1024;
    opts.aff_events = {{0, 0, "paint", {}, {{true, std::string(2048, 'x'), 0}}}};
    ARK_CHECK(!ScenecontrolLuaCompiler::compile(opts).ok);

    // 2. Disk require() nested dependency invalidation (`init -> a -> b`)
    opts = {};
    opts.cache_dir = core::path_to_utf8(root / "cache");
    opts.enable_cache = opts.export_json = true;
    auto prepare = [&](const char* id, int value) {
        const auto dir = root / id;
        fs::create_directories(dir);
        opts.scenecontrol_dir = core::path_to_utf8(dir);
        std::ofstream(dir / "init.lua") << "Scene.background.translationX=require('a')";
        std::ofstream(dir / "a.lua") << "return require('b')";
        std::ofstream(dir / "b.lua") << "return " << value;
    };
    auto compile = [&](bool hit, int value, std::string* out_hash = nullptr) {
        auto r = ScenecontrolLuaCompiler::compile(opts);
        ARK_CHECK(r.ok && r.cache_hit == hit);
        const auto& controllers = r.graph.controller_nodes();
        ARK_CHECK(!controllers.empty());
        ScModuleSpan span{};
        int32_t id = -1;
        ARK_CHECK(r.graph.module_span(controllers[0], ScModuleId::Position, &span));
        ARK_CHECK(r.graph.property_ref(controllers[0], span.first_prop, &id) && id >= 0);
        ARK_CHECK(r.graph.number_value_or(static_cast<uint32_t>(id)) == value);
        if (out_hash) *out_hash = r.content_hash;
    };
    prepare("one", 12);
    std::string hash1;
    compile(false, 12, &hash1);
    compile(true, 12);
    std::ofstream(root / "one/b.lua") << "return 23";
    compile(false, 23);
    compile(true, 23);
    // Corrupt / legacy cache entry without SC2 dependency manifest MUST miss & recompile
    std::ofstream(root / "cache" / (hash1 + ".sc-cache"), std::ios::binary | std::ios::trunc)
        << "[{\"Type\":\"versioning\",\"Properties\":[7]}]";
    compile(false, 23);
    compile(true, 23);
    fs::remove(root / "one/b.lua");
    ARK_CHECK(!ScenecontrolLuaCompiler::compile(opts).ok);
    // Two packages with identical entry (`init.lua` & `a.lua`) and different `b.lua` never cross-contaminate
    prepare("two", 37);
    compile(false, 37);
    compile(true, 37);
    prepare("one", 23);
    compile(false, 23);
    compile(true, 23);
    fs::remove_all(root, ec);
}

void test_p1_2_sc_graph_triggers_text_and_rewind() {
    using namespace ark_scenecontrol;

    const std::string json = R"([
      {"Type":"versioning","Properties":[7]},
      {"Type":"channel.const","Properties":[10]},
      {"Type":"channel.const","Properties":[100]},
      {"Type":"channel.const","Properties":[5]},
      {"Type":"channel.const","Properties":[-5]},
      {"Type":"channel.key","Properties":["0,0,l","500,10,l","1000,-10,l"]},
      {"Type":"trigger.observe","Properties":[5,3,4,1,2,"linear"]},
      {"Type":"trigger.judgement","Properties":[true,true,false,false,false,false,false,1,2,"linear",1]},
      {"Type":"channel.trigger.accumulate","Properties":[6,7]},
      {"Type":"channel.trigger.loop","Properties":[7]},
      {"Type":"channel.trigger.stack","Properties":[7]},
      {"Type":"channel.trigger.set","Properties":[7]},
      {"Type":"channel.string.key","Properties":["0,Default","1000,Overlay"]},
      {"Type":"channel.text.constant","Properties":["Val="]},
      {"Type":"channel.text.value","Properties":[11,12,2]},
      {"Type":"channel.text.concat","Properties":[13,14]},
      {"Type":"channel.text.key","Properties":["0,Hello,0,l","1000,Help!,3,l"]}
    ])";

    ScGraph g;
    std::string err;
    ARK_CHECK(ScGraph::parse_sc_json(json, &g, &err));

    // Append-only judgement history: group 0 ignored by trigger 7 (targetTimingGroup=1), group 1 matched!
    const ScJudgementEvent hist[] = {
        {100, ScJudgementKind::Max, 0, 1000, 1},          // wrong group (0 != 1)
        {200, ScJudgementKind::Max, 1, 2000, 2},          // matches! (+10 over 100ms -> 200..300)
        {250, ScJudgementKind::PerfectEarly, 1, 3000, 3}, // matches! (+10 over 100ms -> 250..350)
    };

    ScContext ctx{};
    ctx.judgements = hist;
    ctx.judgement_count = 3;
    ctx.judgement_history_available = true;

    // Sample at t = 250: first judgement at 200 is halfway (5.0), second at 250 just starts (0.0)
    ctx.timing = 250.0;
    ARK_CHECK(g.sample(ctx));
    // Stack channel (10): 5.0 + 0.0 = 5.0
    ARK_CHECK(std::fabs(g.number_value_or(10) - 5.0f) < 1e-3f);
    // Set channel (11): immediately 10.0
    ARK_CHECK(std::fabs(g.number_value_or(11) - 10.0f) < 1e-3f);
    // Text concat (15): "Val=10"
    ARK_CHECK(g.text_value(15) == "Val=10");
    const uint64_t rev_a = g.text_revision(15);
    ARK_CHECK(rev_a >= 1u);

    // Advance to t = 400 (both judgement dispatches complete, observe trigger crosses >=5 between 0 and 500)
    ctx.timing = 400.0;
    ARK_CHECK(g.sample(ctx));
    // Stack channel (10): 10 + 10 = 20
    ARK_CHECK(std::fabs(g.number_value_or(10) - 20.0f) < 1e-3f);
    // Loop channel (9): reset on 250 -> completed at 350 -> 10
    ARK_CHECK(std::fabs(g.number_value_or(9) - 10.0f) < 1e-3f);
    // Re-sampling same text must NOT spuriously bump revision
    ARK_CHECK(g.text_revision(15) == rev_a);

    // Rewind back to t = 250: history replay must deterministically match forward run!
    ctx.timing = 250.0;
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(std::fabs(g.number_value_or(10) - 5.0f) < 1e-3f);

    // StringKey & TextKey checks
    ctx.timing = 500.0;
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(g.text_value(12) == "Default");
    // TextKey "Hello" -> "Help!" with transitionFrom=3 at p=0.5: blend = round(lerp(2, -2, 0.5)) = 0 -> "Hel"
    ARK_CHECK(g.text_value(16) == "Hel");

    ctx.timing = 1200.0;
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(g.text_value(12) == "Overlay");
    ARK_CHECK(g.text_value(16) == "Help!");

    // Roundtrip to_json() -> parse_sc_json() produces bit-identical sampled values
    const std::string wire = g.to_json();
    ScGraph g2;
    ARK_CHECK(ScGraph::parse_sc_json(wire, &g2, &err));
    ctx.timing = 400.0;
    g.reset_triggers();
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(g2.sample(ctx));
    ARK_CHECK(std::fabs(g.number_value_or(10) - g2.number_value_or(10)) < 1e-5f);
    ARK_CHECK(g.text_value(15) == g2.text_value(15));
}

// -----------------------------------------------------------------------------
// P1-2c: Cycle rejection, legacy postprocessing, clones, honest per-controller
//        graceful degradation, and GrabPass draws_disjoint proof
// -----------------------------------------------------------------------------
void test_p1_2_sc_graph_validation_degradation_and_grabpass() {
    using namespace ark_scenecontrol;

    // 1. Cyclic channel dependency MUST be rejected
    const std::string cyclic_chan = R"([
      {"Type":"channel.sum","Properties":[1,0]},
      {"Type":"channel.const","Properties":[1]}
    ])";
    ScGraph bad;
    std::string err;
    ARK_CHECK(!ScGraph::parse_sc_json(cyclic_chan, &bad, &err));
    ARK_CHECK(err.find("Cyclic") != std::string::npos);

    // 2. Mutual 2-node channel cycle MUST be rejected
    const std::string mutual_cycle = R"([
      {"Type":"channel.negate","Properties":[1]},
      {"Type":"channel.negate","Properties":[0]}
    ])";
    err.clear();
    ARK_CHECK(!ScGraph::parse_sc_json(mutual_cycle, &bad, &err));
    ARK_CHECK(err.find("Cyclic") != std::string::npos);

    // 3. Cyclic controller customParent MUST be rejected
    const std::string parent_cycle = R"([
      {"Type":"channel.const","Properties":[1]},
      {"Type":"beatlines","Properties":[2,0,false,0,0,0,0,0,0,0,0,0]},
      {"Type":"beatlines","Properties":[1,0,false,0,0,0,0,0,0,0,0,0]}
    ])";
    err.clear();
    ARK_CHECK(!ScGraph::parse_sc_json(parent_cycle, &bad, &err));
    ARK_CHECK(err.find("Cyclic") != std::string::npos);

    // 4. Honest per-controller partial degradation + clone + legacy postprocessing + GrabPass disjointness
    const std::string mixed = R"([
      {"Type":"versioning","Properties":[7]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.const","Properties":[0]},
      {"Type":"channel.key","Properties":["0,1,inconst","1000,0,inconst"]},
      {"Type":"channel.key","Properties":["0,0,inconst","1000,1,inconst"]},
      {"Type":"channel.fft","Properties":[0,8,0,10,0.5,1]},
      {"Type":"channel.key","Properties":["0,0,l","1000,100,l"]},
      {"Type":"beatlines","Properties":[null,3,true,5,2,2,2,2,2,1,1,1]},
      {"Type":"$beatlines","Properties":[null,4,true,6,2,2,2,2,2,1,1,1]},
      {"Type":"bloom","Properties":[true,true,false,false,false,false,false,false,1,1,1,1,1,1,1,1,1,1,1,1,1,false]}
    ])";

    ScGraph g;
    err.clear();
    ARK_CHECK(ScGraph::parse_sc_json(mixed, &g, &err));
    ARK_CHECK(g.controller_nodes().size() == 3u);
    ARK_CHECK(g.node_is_clone(8));
    ARK_CHECK(g.node_post_effect(9) == ScPostEffectKind::Bloom);

    // Disable FFT capability -> controller 7 (uses FFT) degrades, while clone controller 8 (uses Key) stays runnable!
    const ScCapabilityReport rep = g.apply_available_context(SC_CTX_ALL_BUILTIN);
    ARK_CHECK(!rep.all_supported);
    ARK_CHECK(rep.total_controllers == 3u);
    ARK_CHECK(rep.degraded_controllers == 1u);
    ARK_CHECK(rep.runnable_controllers == 2u);
    ARK_CHECK(!g.node_is_runnable(7));
    ARK_CHECK(g.node_is_runnable(8));
    ARK_CHECK(g.node_is_runnable(9));

    // Sampling without fft_at still succeeds for the runnable controller 8!
    ScContext ctx{};
    ctx.timing = 500.0;
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(std::fabs(g.number_value_or(6) - 50.0f) < 1e-4f);

    // GrabPass disjointness proof:
    // Draws using keys 3 ([0,1000)) and 4 ([1000,inf)) are mutually disjoint -> true!
    const ScDrawChannels disjoint_draws[2] = {
        {3, -1, 1},
        {4, -1, 1},
    };
    ARK_CHECK(g.draws_disjoint(disjoint_draws, 2));

    // Draws both active at t=0 -> overlapping -> false!
    const ScDrawChannels overlap_draws[2] = {
        {3, -1, 1},
        {1, -1, 1},
    };
    ARK_CHECK(!g.draws_disjoint(overlap_draws, 2));

    // Draw using FFT (non-static non-key) -> conservatively rejected -> false!
    const ScDrawChannels dyn_draws[2] = {
        {5, -1, 1},
        {4, -1, 1},
    };
    ARK_CHECK(!g.draws_disjoint(dyn_draws, 2));

    // Analytic draws_disjoint edge cases:
    //  a) Linear sub-interval overlap between 0.25 and 0.50 (missed by coarse 5-point sampling!)
    //     A: 0.70 -> 0.20 on [0, 1000] (active on [0, 400])
    //     B: 0.35 -> 0.85 on [0, 1000] (active on [300, 1000]) -> both 0.525 at t=350ms!
    //  b) Closed endpoint touch: C (1 -> 0) and D (0 -> 1) both == 0.5 at t=500ms -> false!
    //  c) Strictly disjoint linear ramps: E (1 -> 0 on [0, 400]) vs F (0 -> 1 on [600, 1000]) -> true!
    //  d) Non-linear easing (insine) -> conservatively false!
    //  e) Scale zero-out makes otherwise overlapping active intervals disjoint -> true!
    const std::string analytic_json = R"([
      {"Type":"versioning","Properties":[7]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.const","Properties":[0]},
      {"Type":"channel.key","Properties":["0,0.7,l","1000,0.2,l"]},
      {"Type":"channel.key","Properties":["0,0.35,l","1000,0.85,l"]},
      {"Type":"channel.key","Properties":["0,1,l","1000,0,l"]},
      {"Type":"channel.key","Properties":["0,0,l","1000,1,l"]},
      {"Type":"channel.key","Properties":["0,1,l","400,0,l"]},
      {"Type":"channel.key","Properties":["600,0,l","1000,1,l"]},
      {"Type":"channel.key","Properties":["0,1,si","400,0,si"]},
      {"Type":"channel.key","Properties":["0,0,inconst","1000,1,inconst"]},
      {"Type":"channel.key","Properties":["0,1,inconst","1000,0,inconst"]}
    ])";
    ScGraph ga;
    err.clear();
    ARK_CHECK(ScGraph::parse_sc_json(analytic_json, &ga, &err));

    const ScDrawChannels sub_overlap[2] = {{3, -1, 1}, {4, -1, 1}};
    ARK_CHECK(!ga.draws_disjoint(sub_overlap, 2));

    const ScDrawChannels closed_touch[2] = {{5, -1, 1}, {6, -1, 1}};
    ARK_CHECK(!ga.draws_disjoint(closed_touch, 2));

    const ScDrawChannels linear_disjoint[2] = {{7, -1, 1}, {8, -1, 1}};
    ARK_CHECK(ga.draws_disjoint(linear_disjoint, 2));

    const ScDrawChannels nonlinear_conservative[2] = {{9, -1, 1}, {8, -1, 1}};
    ARK_CHECK(!ga.draws_disjoint(nonlinear_conservative, 2));

    const ScDrawChannels scale_separated[2] = {{1, -1, 10}, {1, -1, 11}};
    ARK_CHECK(ga.draws_disjoint(scale_separated, 2));

    const ScDrawChannels parent_separated[2] = {{1, 10, 1}, {1, 11, 1}};
    ARK_CHECK(ga.draws_disjoint(parent_separated, 2));
}

// -----------------------------------------------------------------------------
// P1-2d: 120Hz zero-allocation & < 0.15ms benchmark (100 controllers + 1000 dynamic channels)
// -----------------------------------------------------------------------------
void test_p1_2_sc_graph_zero_alloc_120hz_benchmark() {
    using namespace ark_scenecontrol;

    std::vector<ScUnitSpec> units;
    units.reserve(1200);

    // 0: versioning
    units.push_back({"versioning", {ScUnitProp::integer(SC_FEATURE_ALL)}});
    // 1..5: base constants
    units.push_back({"channel.const", {ScUnitProp::number(1.0)}});    // 1
    units.push_back({"channel.const", {ScUnitProp::number(0.0)}});    // 2
    units.push_back({"channel.const", {ScUnitProp::number(1000.0)}}); // 3
    units.push_back({"channel.const", {ScUnitProp::number(2.0)}});    // 4
    units.push_back({"channel.const", {ScUnitProp::number(0.5)}});    // 5

    // Create 1,000 dynamic channels: 400 keys, 200 sums, 150 sine/cos/saw, 150 noise, 50 random, 50 text values
    std::vector<int32_t> dyn_ids;
    dyn_ids.reserve(1000);

    for (int i = 0; i < 400; ++i) {
        const int32_t id = static_cast<int32_t>(units.size());
        units.push_back({"channel.key", {
            ScUnitProp::string("0,0,inoutsine"),
            ScUnitProp::string("50000," + std::to_string(10 + (i % 50)) + ",outquad"),
            ScUnitProp::string("100000,0,linear"),
        }});
        dyn_ids.push_back(id);
    }
    for (int i = 0; i < 200; ++i) {
        const int32_t id = static_cast<int32_t>(units.size());
        units.push_back({"channel.sum", {
            ScUnitProp::ref(dyn_ids[static_cast<size_t>(i)]),
            ScUnitProp::ref(dyn_ids[static_cast<size_t>(i + 200)]),
        }});
        dyn_ids.push_back(id);
    }
    for (int i = 0; i < 150; ++i) {
        const int32_t id = static_cast<int32_t>(units.size());
        if (i % 3 == 0) {
            units.push_back({"channel.sine", {ScUnitProp::ref(3), ScUnitProp::ref(2), ScUnitProp::ref(2), ScUnitProp::ref(4)}});
        } else if (i % 3 == 1) {
            units.push_back({"channel.cos", {ScUnitProp::ref(3), ScUnitProp::ref(2), ScUnitProp::ref(2), ScUnitProp::ref(4)}});
        } else {
            units.push_back({"channel.saw", {ScUnitProp::ref(3), ScUnitProp::ref(2), ScUnitProp::ref(2), ScUnitProp::ref(4), ScUnitProp::string("inquad")}});
        }
        dyn_ids.push_back(id);
    }
    for (int i = 0; i < 150; ++i) {
        const int32_t id = static_cast<int32_t>(units.size());
        units.push_back({"channel.noise", {ScUnitProp::ref(1), ScUnitProp::ref(4), ScUnitProp::ref(2), ScUnitProp::ref(1), ScUnitProp::ref(2)}});
        dyn_ids.push_back(id);
    }
    for (int i = 0; i < 50; ++i) {
        const int32_t id = static_cast<int32_t>(units.size());
        units.push_back({"channel.random", {ScUnitProp::integer(1000 + i), ScUnitProp::ref(2), ScUnitProp::ref(1)}});
        dyn_ids.push_back(id);
    }
    // 50 text value channels fed by dynamic numeric channels
    std::vector<int32_t> text_ids;
    text_ids.reserve(50);
    for (int i = 0; i < 50; ++i) {
        const int32_t id = static_cast<int32_t>(units.size());
        units.push_back({"channel.text.value", {ScUnitProp::ref(dyn_ids[static_cast<size_t>(i)]), ScUnitProp::integer(12), ScUnitProp::integer(2)}});
        text_ids.push_back(id);
    }

    // 100 controllers referencing ALL 1,000 dynamic channels (950 numeric + 50 text)
    for (int c = 0; c < 100; ++c) {
        if (c < 50) {
            // Text controller (position + color + text + rect): uses 9 pos + 1 text channel = 10 dynamic channels each
            const size_t base = static_cast<size_t>(c) * 10u;
            std::vector<ScUnitProp> props = {
                ScUnitProp::null_prop(), ScUnitProp::ref(1),
                // Position enabled
                ScUnitProp::boolean(true),
                ScUnitProp::ref(dyn_ids[(base + 0) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 1) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 2) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 3) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 4) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 5) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 6) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 7) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 8) % dyn_ids.size()]),
                // Color enabled (uses 1 dynamic + 6 const)
                ScUnitProp::boolean(true),
                ScUnitProp::ref(dyn_ids[(base + 9) % dyn_ids.size()]),
                ScUnitProp::ref(1), ScUnitProp::ref(1), ScUnitProp::ref(1),
                ScUnitProp::ref(2), ScUnitProp::ref(2), ScUnitProp::ref(2),
                // Text enabled
                ScUnitProp::boolean(true),
                ScUnitProp::ref(3), ScUnitProp::ref(1),
                ScUnitProp::ref(text_ids[static_cast<size_t>(c)]),
                ScUnitProp::null_prop(),
                // Rect disabled
                ScUnitProp::boolean(false),
                ScUnitProp::ref(2), ScUnitProp::ref(2), ScUnitProp::ref(2), ScUnitProp::ref(2),
                ScUnitProp::ref(2), ScUnitProp::ref(2), ScUnitProp::ref(5), ScUnitProp::ref(5),
            };
            units.push_back({"text.default,40,1,middlecenter,overlay", std::move(props)});
        } else {
            // Beatlines/Sprite-like position controller: uses 9 dynamic channels each (50 * 9 = 450 -> covers up to 950!)
            const size_t base = 500u + static_cast<size_t>(c - 50) * 9u;
            std::vector<ScUnitProp> props = {
                ScUnitProp::null_prop(), ScUnitProp::ref(1),
                ScUnitProp::boolean(true),
                ScUnitProp::ref(dyn_ids[(base + 0) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 1) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 2) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 3) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 4) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 5) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 6) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 7) % dyn_ids.size()]),
                ScUnitProp::ref(dyn_ids[(base + 8) % dyn_ids.size()]),
            };
            units.push_back({"$beatlines", std::move(props)});
        }
    }

    ScGraph g;
    std::string err;
    ARK_CHECK(ScGraph::compile_units(units, &g, &err));
    ARK_CHECK(g.controller_nodes().size() == 100u);
    ARK_CHECK(g.dynamic_eval_count() == 1000u);

    ScContext ctx{};
    // Warmup
    for (int i = 0; i < 32; ++i) {
        ctx.timing = static_cast<double>(i * 16);
        ARK_CHECK(g.sample(ctx));
    }

    constexpr int kIters = 1000;
    uint64_t heap_allocs = 0;
    const auto t0 = std::chrono::steady_clock::now();
    {
        ScAllocCounterScope counter;
        for (int i = 0; i < kIters; ++i) {
            ctx.timing = static_cast<double>(i * 100);
            ARK_CHECK(g.sample(ctx));
        }
        heap_allocs = counter.count();
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double mean_ms =
        std::chrono::duration<double, std::milli>(t1 - t0).count() / static_cast<double>(kIters);

    std::fprintf(stderr,
                 "[P1-2 BENCH] 100 controllers + 1000 dynamic channels: mean=%.4f ms/sample, allocs=%llu\n",
                 mean_ms, static_cast<unsigned long long>(heap_allocs));

    // Hard redline: strictly 0 heap allocations and < 0.15 ms per sample in Release!
    ARK_CHECK(heap_allocs == 0u);
#ifdef NDEBUG
    ARK_CHECK(mean_ms < 0.15);
#endif
}

// -----------------------------------------------------------------------------
// P1-3a: ScenecontrolLuaCompiler full ArcCreate API, 5 built-in commands,
//        addScenecontrol, confined require(), and hash cache
// -----------------------------------------------------------------------------
void test_p1_3_lua_compiler_api_and_builtins() {
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "ark_test_p1_3_lua";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "cache", ec);

    ScLuaCompileOptions opts;
    opts.chart_stem = "2";
    opts.song_title = "Lua Test Song";
    opts.song_composer = "Lua Composer";
    opts.difficulty_name = "FTR 10";
    opts.cache_dir = core::path_to_utf8(tmp / "cache");
    opts.enable_cache = true;
    opts.export_json = true;

    opts.virtual_modules["helpers.lua"] = R"lua(
local M = {}
function M.pulse(start_t, dur, amp)
    local k = Channel.keyframe():setDefaultEasing("inoutsine")
    k:addKey(start_t, 0)
    k:addKey(start_t + dur * 0.5, amp)
    k:addKey(start_t + dur, 0)
    return k
end
return M
)lua";

    opts.init_lua_source = R"lua(
local helpers = require("helpers")

-- Verify XY / XYZ / RGBA / HSVA / Convert / toNumber / toBool / log / notify*
local p = xy(0.25, 0.75):mirrorX(0.5)
assert(math.abs(p.x - 0.75) < 1e-4 and math.abs(p.y - 0.75) < 1e-4)
local v3 = xyz(1, 2, 3) + xyz(4, 5, 6)
assert(v3.x == 5 and v3.y == 7 and v3.z == 9)
local hsv = Convert.RGBAToHSVA(rgba(255, 0, 0, 255))
local rgb = Convert.HSVAToRGBA(hsv)
assert(math.abs(rgb.r - 255) < 1e-2 and math.abs(rgb.g) < 1e-2)
assert(toNumber("42.5") == 42.5 and toNumber("bad") == 0)
assert(toBool("true") == true and toBool("false") == false)
log("init started")
notify("info msg")
notifyWarn("warn msg")

-- Custom sprite + canvas + parent + copy + text concat + operators
local canvas = Scene.createCanvas(false)
local img = Scene.createImage("overlay.png", "overlay", "overlay", xy(0.5, 0.5), "clamp")
img:setParent(canvas)
img.active = 1
img.translationX = helpers.pulse(0, 1000, 100) * 2 + 10
img.colorA = 255 - helpers.pulse(0, 1000, 55)

local img_clone = img:copy()
img_clone.translationY = -img.translationX / 2

local txt = Scene.createText("default", 36, 1.2, "middlecenter", "overlay")
txt.text = TextChannel.constant("Score:") .. TextChannel.fromValue(Context.currentScore, 10, 0)

-- Observe + Judgement trigger channels
local ramp = Channel.keyframe():addKey(0, 0, "l"):addKey(1000, 10, "l")
local obs = Trigger.observe(ramp):goAbove(5):dispatch(15, 200, "linear")
local jdg = Trigger.judgement():onMax():onPerfectEarly():ofTimingGroup(1):dispatch(20, 100, "outquad")
Scene.beatlines.translationX = TriggerChannel.accumulate(obs, jdg)

-- Context mirror & beat length
Scene.gameplayCamera.fieldOfView = Context.isMirrorOn * 10 + (60000 / Context.bpm(0)) * 0.01

-- Register custom AFF scenecontrol command
local custom_ch = Channel.keyframe():setDefaultEasing("l"):addKey(-999999, 0)
Scene.background.rotationZ = custom_ch
addScenecontrol("spin", {"dur", "deg"}, function(e)
    local dur = toNumber(e.args[1])
    local deg = toNumber(e.args[2])
    custom_ch:addKey(e.timing, custom_ch:valueAt(e.timing))
    custom_ch:addKey(e.timing + dur, deg)
end)
)lua";

    opts.chart_lua_source = R"lua(
-- Per-chart script runs after init.lua
local tg1 = Scene.getNoteGroup(1)
tg1.dropRate = 1.5
)lua";

    // Exercise all 5 built-in AFF commands + custom "spin" command
    auto make_num_arg = [](float v) {
        AcScenecontrolArg a; a.is_string = false; a.number_val = v; return a;
    };
    opts.aff_events = {
        {1000, 0, "trackdisplay", {}, {make_num_arg(500.0f), make_num_arg(0.0f)}},
        {1200, 1, "hidegroup", {}, {make_num_arg(0.0f), make_num_arg(1.0f)}},
        {1300, 1, "groupalpha", {}, {make_num_arg(400.0f), make_num_arg(128.0f)}},
        {1500, 0, "enwidenlanes", {}, {make_num_arg(500.0f), make_num_arg(1.0f)}},
        {1500, 0, "enwidencamera", {}, {make_num_arg(500.0f), make_num_arg(1.0f)}},
        {2000, 0, "spin", {}, {make_num_arg(1000.0f), make_num_arg(180.0f)}},
    };

    const ScLuaCompileResult res = ScenecontrolLuaCompiler::compile(opts);
    ARK_CHECK(res.ok);
    ARK_CHECK(!res.cache_hit);
    ARK_CHECK(!res.exported_json.empty());
    ARK_CHECK(res.instructions_executed > 0u);
    ARK_CHECK(res.peak_memory_bytes > 0u && res.peak_memory_bytes <= kDefaultScLuaMemoryLimitBytes);
    ARK_CHECK(res.logs.size() >= 3u);
    ARK_CHECK(res.graph.context_node_id() != kInvalidNode); // enwidenlanes modified Context.LaneFrom/LaneTo

    // Verify enwidenlanes animated Context.LaneFrom (1 -> 0) and LaneTo (4 -> 5) over [1500, 2000]
    int32_t lane_from_id = -1, lane_to_id = -1;
    ARK_CHECK(res.graph.property_ref(res.graph.context_node_id(), 0, &lane_from_id));
    ARK_CHECK(res.graph.property_ref(res.graph.context_node_id(), 1, &lane_to_id));

    ScGraph g = res.graph;
    ScContext ctx{};
    ctx.timing = 1500.0;
    ctx.score = 1000000.0;
    ctx.bpm = 120.0;
    ctx.is_16_by_9 = 1.0;
    ctx.is_mirror_on = 1.0;
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(std::fabs(g.number_value_or(static_cast<uint32_t>(lane_from_id)) - 1.0f) < 1e-4f);
    ARK_CHECK(std::fabs(g.number_value_or(static_cast<uint32_t>(lane_to_id)) - 4.0f) < 1e-4f);

    ctx.timing = 2000.0;
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(std::fabs(g.number_value_or(static_cast<uint32_t>(lane_from_id)) - 0.0f) < 1e-4f);
    ARK_CHECK(std::fabs(g.number_value_or(static_cast<uint32_t>(lane_to_id)) - 5.0f) < 1e-4f);

    // Verify custom AFF "spin" command animated Scene.background.rotationZ to 90 deg at t=2500
    uint32_t bg_node = kInvalidNode;
    for (uint32_t cid : g.controller_nodes()) {
        if (g.node_type(cid) == "bg") { bg_node = cid; break; }
    }
    ARK_CHECK(bg_node != kInvalidNode);
    ScModuleSpan pos_span{};
    ARK_CHECK(g.module_span(bg_node, ScModuleId::Position, &pos_span));
    ARK_CHECK(pos_span.enabled);
    int32_t rz_id = -1;
    ARK_CHECK(g.property_ref(bg_node, pos_span.first_prop + 5, &rz_id));
    ctx.timing = 2500.0;
    ARK_CHECK(g.sample(ctx));
    ARK_CHECK(std::fabs(g.number_value_or(static_cast<uint32_t>(rz_id)) - 90.0f) < 1e-3f);

    // Second compile with identical inputs MUST hit the .sc.json cache!
    const ScLuaCompileResult cached = ScenecontrolLuaCompiler::compile(opts);
    ARK_CHECK(cached.ok);
    ARK_CHECK(cached.cache_hit);
    ARK_CHECK(cached.content_hash == res.content_hash);

    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// P1-3b: Strict Lua -> ScGraph vs .sc.json Isomorphism Test (4 scenarios,
//        sampled every 10ms over [0, 5000], error < 1e-4 on every channel)
// -----------------------------------------------------------------------------
void test_p1_3_lua_vs_sc_json_isomorphism() {
    using namespace ark_scenecontrol;

    const std::string scripts[4] = {
        // Scenario 1: Complex camera + easing + arithmetic expression tree
        R"lua(
local k1 = Channel.keyframe():addKey(0, 0, "inoutsine"):addKey(2500, 12.5, "outbounce"):addKey(5000, -4, "inquad")
local k2 = Channel.sine(1000, -2, 2, 250)
Scene.gameplayCamera.translationX = (k1 * 1.5 - k2) / 2
Scene.gameplayCamera.rotationZ = Channel.clamp(k1 + k2, -5, 10)
Scene.gameplayCamera.fieldOfView = Channel.saw("3b", 2000, -10, 10, 0)
)lua",
        // Scenario 2: Perlin fBm noise + seeded random + conditional + context
        R"lua(
local n = Channel.noise(2.5, -1, 1, 100, 3)
local r = Channel.random(1337, 0, 100)
local cond = Channel.condition(Context.currentTiming, 2500, n * 10, 0, -n * 10)
Scene.track.translationY = cond
Scene.track.colorA = Channel.clamp(200 + r * 0.5, 0, 255)
Scene.track.layer = StringChannel.create():addKey(0, "Default"):addKey(2500, "Overlay")
)lua",
        // Scenario 3: Text channels (KeyText + ValueToText + Concat) + NoteGroup + DropRate
        R"lua(
local tg = Scene.getNoteGroup(2)
tg.angleX = Channel.keyframe():addKey(0, 0, "l"):addKey(5000, 45, "l")
tg.judgeSizeX = 1.25
tg.dropRate = Channel.keyframe():addKey(0, 1, "2i"):addKey(5000, 2, "l")
local txt = Scene.createText("default", 48, 1.0, "middlecenter", "overlay")
local kt = TextChannel.create():addKey(0, "Alpha", "l"):addKey(2500, "AlphaBeta", "l"):addKey(5000, "Gamma", "l")
txt.text = kt .. " #" .. TextChannel.fromValue(tg.angleX, 10, 1)
)lua",
        // Scenario 4: Observe + Judgement triggers feeding Accumulate/Loop/Stack/Set
        R"lua(
local wave = Channel.keyframe():addKey(0, 0, "l"):addKey(2000, 10, "l"):addKey(4000, -10, "l")
local t_obs = Trigger.observe(wave):goAbove(5):goBelow(-5):dispatch(10, 300, "outquad")
local t_jdg = Trigger.judgement():onPerfect():ofTimingGroup(0):dispatch(5, 200, "linear")
Scene.beatlines.translationX = TriggerChannel.accumulate(t_obs, t_jdg)
Scene.beatlines.translationY = TriggerChannel.stack(t_jdg)
Scene.beatlines.translationZ = TriggerChannel.loop(t_obs)
Scene.beatlines.rotationZ = TriggerChannel.setTo(t_jdg)
)lua"
    };

    const ScJudgementEvent hist[] = {
        {500, ScJudgementKind::Max, 0, 10000, 1},
        {1500, ScJudgementKind::PerfectEarly, 0, 20000, 2},
        {3000, ScJudgementKind::PerfectLate, 0, 30000, 3},
    };

    for (int s = 0; s < 4; ++s) {
        ScLuaCompileOptions opts;
        opts.init_lua_source = scripts[s];
        opts.export_json = true;
        ScLuaCompileResult res = ScenecontrolLuaCompiler::compile(opts);
        ARK_CHECK(res.ok);

        ScGraph from_json;
        std::string err;
        ARK_CHECK(ScGraph::parse_sc_json(res.exported_json, &from_json, &err));
        ARK_CHECK(res.graph.node_count() == from_json.node_count());

        ScContext ctx{};
        ctx.bpm = 180.0;
        ctx.divisor = 4.0;
        ctx.score = 9900000.0;
        ctx.combo = 256.0;
        ctx.is_16_by_9 = 1.0;
        ctx.is_mirror_on = 0.0;
        ctx.judgements = hist;
        ctx.judgement_count = 3;
        ctx.judgement_history_available = true;

        // Sample every 10ms over [0, 5000] (501 timestamps) and verify < 1e-4 max error on EVERY node!
        for (int t = 0; t <= 5000; t += 10) {
            ctx.timing = static_cast<double>(t);
            ARK_CHECK(res.graph.sample(ctx));
            ARK_CHECK(from_json.sample(ctx));
            for (uint32_t nid = 0; nid < static_cast<uint32_t>(res.graph.node_count()); ++nid) {
                double v1 = 0.0, v2 = 0.0;
                const bool ok1 = res.graph.number_value(nid, &v1);
                const bool ok2 = from_json.number_value(nid, &v2);
                ARK_CHECK(ok1 == ok2);
                if (ok1) {
                    ARK_CHECK(std::fabs(v1 - v2) < 1e-4);
                }
                const auto sv1 = res.graph.text_value(nid);
                const auto sv2 = from_json.text_value(nid);
                ARK_CHECK(sv1 == sv2);
            }
        }
    }
}

// -----------------------------------------------------------------------------
// P1-3c: Malicious Lua Sandbox Security Tests (infinite loop, os/io/debug/ark,
//        require path traversal, >8 MiB OOM, __gc finalizer, binary bytecode)
// -----------------------------------------------------------------------------
void test_p1_3_lua_sandbox_security_redlines() {
    using namespace ark_scenecontrol;

    // 1. Infinite loop aborted cleanly by instruction cap
    {
        ScLuaCompileOptions opts;
        opts.instruction_limit = 50000u;
        opts.init_lua_source = "while true do end";
        const auto res = ScenecontrolLuaCompiler::compile(opts);
        ARK_CHECK(!res.ok);
        ARK_CHECK(res.error.find("instruction limit") != std::string::npos);
    }

    // 2. Zero host / os / io / debug / dofile / loadfile / ark.* exposure
    {
        ScLuaCompileOptions opts;
        opts.init_lua_source = R"lua(
assert(os == nil, "os must be nil")
assert(io == nil, "io must be nil")
assert(debug == nil, "debug must be nil")
assert(package == nil, "package must be nil")
assert(dofile == nil, "dofile must be nil")
assert(loadfile == nil, "loadfile must be nil")
assert(load == nil, "load must be nil")
assert(ark == nil, "ark host API must be nil")
Scene.background.active = 1
)lua";
        const auto res = ScenecontrolLuaCompiler::compile(opts);
        ARK_CHECK(res.ok);
    }

    // 3. Attempting os.execute fails cleanly
    {
        ScLuaCompileOptions opts;
        opts.init_lua_source = "os.execute('echo pwn')";
        const auto res = ScenecontrolLuaCompiler::compile(opts);
        ARK_CHECK(!res.ok);
    }

    // 4. Path traversal in require() blocked cleanly
    for (const char* bad_req : {"require('../../st3')", "require('/etc/passwd')", "require('a\\\\b')", "require('..')"}) {
        ScLuaCompileOptions opts;
        opts.init_lua_source = bad_req;
        const auto res = ScenecontrolLuaCompiler::compile(opts);
        ARK_CHECK(!res.ok);
    }

    // 5. > 8 MiB memory bomb aborted cleanly by bounded_alloc without crashing
    {
        ScLuaCompileOptions opts;
        opts.memory_limit_bytes = 2u * 1024u * 1024u; // tight 2 MiB for fast OOM test
        opts.init_lua_source = R"lua(
local t = {}
local chunk = string.rep("A", 16384)
for i = 1, 10000 do
    t[i] = chunk .. tostring(i)
end
)lua";
        const auto res = ScenecontrolLuaCompiler::compile(opts);
        ARK_CHECK(!res.ok);
        ARK_CHECK(res.peak_memory_bytes <= opts.memory_limit_bytes);
    }

    // 6. __gc finalizer injection blocked cleanly
    {
        ScLuaCompileOptions opts;
        opts.init_lua_source = "setmetatable({}, { __gc = function() end })";
        const auto res = ScenecontrolLuaCompiler::compile(opts);
        ARK_CHECK(!res.ok);
        ARK_CHECK(res.error.find("__gc") != std::string::npos);
    }

    // 7. Binary Lua bytecode blocked cleanly (text mode "t")
    {
        ScLuaCompileOptions opts;
        opts.init_lua_source = std::string("\x1b""Lua\x54\x00", 6);
        const auto res = ScenecontrolLuaCompiler::compile(opts);
        ARK_CHECK(!res.ok);
    }
}

// -----------------------------------------------------------------------------
// P1-4: Standalone C-ABI Extension `ark.scenecontrol` End-to-End DSO Lifecycle,
//       Exported `ArkScenecontrolAPI` v1.0, and `ark.scenecontrol.*` Lua Bridge
// -----------------------------------------------------------------------------
void test_p1_4_standalone_extension_cabi_and_lua() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const files::ScopedTempDir workspace("ark_test_p1_4_scenecontrol_ext");
    const fs::path& root = workspace.path();

    // 1. Prepare a real .arcpkg fixture on disk + a standalone Lua Scenecontrol directory
    const fs::path pkg_stage = root / "pkg_stage";
    const fs::path song_src = pkg_stage / "ext_song";
    const fs::path sc_src = song_src / "Scenecontrol";
    ARK_CHECK(fs::create_directories(sc_src));
    {
        std::ofstream(pkg_stage / "index.yml", std::ios::binary)
            << "- directory: ext_song\n"
            << "  identifier: ext.demo.song\n"
            << "  type: level\n"
            << "  settingsFile: project.arcproj\n";
        std::ofstream(song_src / "project.arcproj", std::ios::binary)
            << "charts:\n"
            << "  - chartPath: 2.aff\n"
            << "    audioPath: base.ogg\n"
            << "    jacketPath: base.jpg\n"
            << "    colors:\n"
            << "      arc: [\"#ff0000\", \"#00ff0080\", \"#336699\"]\n"
            << "      arcLow: [\"#880000\", \"#00880080\", \"#113355\"]\n"
            << "    title: Ext Demo Song\n"
            << "    composer: Ext Composer\n"
            << "    charter: Ext Charter\n"
            << "    difficulty: Future 10\n"
            << "    difficultyColor: '#7700AA'\n"
            << "    baseBpm: 150\n";
        std::ofstream(song_src / "2.aff", std::ios::binary)
            << "AudioOffset:0\n-\n"
            << "timing(0,150.00,4.00);\n"
            << "timinggroup(noinput,anglex150){\n"
            << "  scenecontrol(500,trackdisplay,250.00,0);\n"
            << "  (1000,1);\n"
            << "};\n";
        std::ofstream(song_src / "base.ogg", std::ios::binary)
            .write("OggS\x00\x02\x00\x00\x00\x00\x00\x00\x00\x00", 14);
        std::ofstream(song_src / "base.jpg", std::ios::binary)
            .write("\xFF\xD8\xFF\xE0\x00\x10JFIF\x00\x01", 12);
        std::ofstream(sc_src / "init.lua", std::ios::binary)
            << "Scene.gameplayCamera.translationX = Channel.keyframe():addKey(0, 0, 'l'):addKey(1000, 10, 'l')\n";
    }
    const fs::path arcpkg_path = root / "ext_demo.arcpkg";
    std::vector<ZipWriteEntry> zip_entries;
    const auto collect_res = SecureZipWriter::collect_directory_entries_checked(pkg_stage, "", zip_entries);
    ARK_CHECK(collect_res.ok);
    const auto write_res = SecureZipWriter::create_from_entries(core::path_to_utf8(arcpkg_path), zip_entries);
    ARK_CHECK(write_res.ok);

    // 2. Boot RuntimeHost with ONLY `ark.scenecontrol` loaded from its real standalone DSO
    auto cfg = make_test_runtime_config(root, {.with_extensions = true, .open_extension_dsos = true});
    std::erase_if(cfg.first_party_extensions, [](const ModManifest& m) {
        return m.id != "ark.scenecontrol";
    });
    ARK_CHECK(cfg.first_party_extensions.size() == 1u);

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());
    ARK_CHECK(summary.capability_graph.is_module_active("ark.scenecontrol"));
    ARK_CHECK(summary.capability_graph.has_capability("arcpkg_importer"));
    ARK_CHECK(summary.capability_graph.has_capability("arccreate_aff_compiler"));
    ARK_CHECK(summary.capability_graph.has_capability("scenecontrol_ir"));
    ARK_CHECK(summary.capability_graph.has_capability("scenecontrol_lua_compiler"));
    ARK_CHECK(host.loader()->is_native_mod_active("ark.scenecontrol"));

    // 3. Import independent C-ABI `ArkScenecontrolAPI` v1.0 via ModBus
    ArkModApiExport exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(
        ARK_SCENECONTROL_API_MOD_ID, ARK_SCENECONTROL_API_NAME, ARK_SCENECONTROL_API_VERSION, &exp));
    ARK_CHECK(exp.api_table != nullptr && exp.struct_size >= sizeof(ArkScenecontrolAPI));
    const auto* api = static_cast<const ArkScenecontrolAPI*>(exp.api_table);
    ARK_CHECK(api->api_version == ARK_SCENECONTROL_API_VERSION);
    ARK_CHECK(api->struct_size == sizeof(ArkScenecontrolAPI));
    ARK_CHECK(api->is_ready && api->is_ready());

    ArkScenecontrolStatus st{};
    ARK_CHECK(api->get_status(&st));
    ARK_CHECK(st.struct_size == sizeof(st));
    ARK_CHECK(st.ready == 1u && st.has_active_graph == 0u && st.lua_compiler_available == 1u);

    // 3a. Exercise .arcpkg probe & full extraction across C-ABI (via ArkPlatformBridgeAPI)
    const std::string arcpkg_u8 = core::path_to_utf8(arcpkg_path);
    const fs::path import_out = root / "imported_capi";
    const std::string import_out_u8 = core::path_to_utf8(import_out);
    ARK_CHECK(api->is_arcpkg_file(arcpkg_u8.c_str()));
    ARK_CHECK(!api->is_arcpkg_file(core::path_to_utf8(song_src / "2.aff").c_str()));

    ArkArcpkgImportSummary sum{};
    char err_buf[512]{};
    ARK_CHECK(api->import_arcpkg(arcpkg_u8.c_str(), import_out_u8.c_str(), &sum, err_buf, sizeof(err_buf)));
    ARK_CHECK(sum.struct_size == sizeof(sum));
    ARK_CHECK(sum.level_count == 1u && sum.difficulty_count == 1u);
    ARK_CHECK(sum.has_lua_scenecontrol == 1u);
    ARK_CHECK(std::string_view(sum.first_song_id) == "arccreate_ext_demo_song");
    ARK_CHECK(fs::is_regular_file(fs::path(sum.first_output_dir) / "2.aff"));
    ARK_CHECK(fs::is_regular_file(fs::path(sum.first_output_dir) / ".source" / "2.aff"));
    ARK_CHECK(fs::is_regular_file(fs::path(sum.first_output_dir) / "arccreate-source.zip"));

    // Drive the actual extension through the host preprocessing chain before the first frame.
    auto* pipe = host.service<ChartCompilationService>();
    auto* groups = host.service<NoteGroupRenderService>();
    ARK_CHECK(pipe && groups && pipe->has_aff_source_preprocessors() && !pipe->has_aff_preprocessors());
    host.module_registry().notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
    host.lua_host()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    host.loader()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    const auto selected = fs::path(sum.first_output_dir) / "2.aff";
    const auto path = core::path_to_utf8(selected);
    const auto text = files::read_text_file(selected);
    std::string transformed;
    AffPreprocessContext pass{.origin = "scene_probe", .song_id = sum.first_song_id,
        .difficulty = 2, .scene_generation = 1, .aff_path = path};
    (void)pipe->run_aff_preprocessors(text, transformed, pass);
    ARK_CHECK(api->get_status(&st) && !st.has_active_graph && !groups->has_active_session());
    pass.origin = "native_parse";
    (void)pipe->run_aff_preprocessors(text, transformed, pass);
    ARK_CHECK(api->get_status(&st) && st.has_active_graph);
    int32_t safe_id = -1;
    ARK_CHECK(groups->map_authored_arc_color(0, safe_id) && safe_id == 0);
    ARK_CHECK(groups->map_authored_arc_color(1, safe_id) && safe_id == 1);
    ARK_CHECK(groups->map_authored_arc_color(2, safe_id) && safe_id == 0);
    // Leaving offline mode clears build-staged ArcPalette and blocks activation.
    host.module_registry().notify_sandbox_changed(ARK_SANDBOX_STANDARD);
    ARK_CHECK(!groups->map_authored_arc_color(2, safe_id));
    ARK_CHECK(!pipe->run_aff_preprocessors(text, transformed, pass));
    host.module_registry().notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
    // Pure AFF with include() subchart and nohead/noshadow + camera activates without .sc.json/Lua
    // and clears prior song's ArcPalette!
    const auto pure_dir = root / "pure_song";
    ARK_CHECK(fs::create_directories(pure_dir));
    std::ofstream(pure_dir / "sub.aff") << "AudioOffset:0\n-\ncamera(100,200,0,0,0,0,0,l,100);\n";
    const auto other = pure_dir / "pure.aff";
    std::ofstream(other) << "AudioOffset:0\n-\ntiming(0,120,4);\ninclude(sub.aff);\ntiminggroup(nohead,noshadow){\n(20,1);\n};\n";
    const auto other_path = core::path_to_utf8(other);
    pass.aff_path = other_path;
    pass.song_id = "pure";
    pass.scene_generation = 2;
    transformed.clear();
    ARK_CHECK(pipe->run_aff_preprocessors(files::read_text_file(other), transformed, pass));
    ARK_CHECK(transformed.find("camera(100,200.00,0.00,0.00,0.00,0.00,0.00,l,100)") != std::string::npos);
    ARK_CHECK(api->get_status(&st) && !st.has_active_graph && std::string_view(st.active_source_id) == "pure");
    ARK_CHECK(!groups->map_authored_arc_color(2, safe_id));
    // This DSO host has no native result hooks. The pure AFF contains a
    // nohead group, so a render-state write must be refused in this host.
    auto* isolation = host.service<OnlineSyncIsolator>();
    ARK_CHECK(isolation && !isolation->result_isolation_ready(isolation->runtime_status()));
    ARK_CHECK(!api->sample_active(150.0, 0.0, 0.0, 120.0, false));
    ARK_CHECK(!groups->has_active_session());
    // Same-session supplemental JSON retains source identity; broken JSON retains previous good graph!
    const std::string minimal_json = R"([{"Type":"versioning","Properties":[7]}])";
    ARK_CHECK(api->load_sc_json("pure", minimal_json.data(), minimal_json.size(), 0u, err_buf, sizeof(err_buf)));
    ARK_CHECK(api->get_status(&st) && st.has_active_graph && std::string_view(st.active_source_id) == "pure");
    const std::string broken_json = "{broken";
    ARK_CHECK(!api->load_sc_json("broken", broken_json.data(), broken_json.size(), 0u, err_buf, sizeof(err_buf)));
    ARK_CHECK(api->get_status(&st) && st.has_active_graph && std::string_view(st.active_source_id) == "pure");
    // Switching to an untracked vanilla chart clears previous session state completely.
    AffPreprocessContext vanilla_pass{.origin = "native_parse", .song_id = "", .difficulty = -1, .scene_generation = 3};
    (void)pipe->run_aff_preprocessors("AudioOffset:0\n-\ntiming(0,120,4);\n", transformed, vanilla_pass);
    ARK_CHECK(api->get_status(&st) && !st.has_active_graph && std::string_view(st.active_source_id).empty());
    api->clear_active();

    // 3b. Exercise ArcCreate AFF lowering over C-ABI
    const std::string dialect_aff =
        "AudioOffset:0\n-\ntiming(0,150.00,4.00);\ntiminggroup(noinput,name=\"g1\",anglex=15.0,noheightindicator){\n  (500,1);\n};\n";
    char native_aff_buf[2048]{};
    size_t native_aff_len = 0;
    ARK_CHECK(api->lower_arccreate_aff(
        dialect_aff.data(), dialect_aff.size(), "",
        native_aff_buf, sizeof(native_aff_buf), &native_aff_len, err_buf, sizeof(err_buf)));
    ARK_CHECK(native_aff_len > 0u);
    ARK_CHECK(std::string_view(native_aff_buf, native_aff_len).find("timinggroup(noinput_anglex150)") != std::string_view::npos);
    ARK_CHECK(std::string_view(native_aff_buf, native_aff_len).find("noheightindicator") == std::string_view::npos);

    // 3c. Exercise load-time Lua compiler + .sc.json export + sampling over C-ABI
    char exported_json[8192]{};
    size_t exported_len = 0;
    const std::string sc_dir_u8 = core::path_to_utf8(fs::path(sum.first_output_dir) / "Scenecontrol");
    ARK_CHECK(api->compile_lua_dir(
        "capi_test_song", sc_dir_u8.c_str(), "2",
        dialect_aff.data(), dialect_aff.size(), 0u, true,
        exported_json, sizeof(exported_json), &exported_len, err_buf, sizeof(err_buf)));
    ARK_CHECK(exported_len > 2u && exported_json[0] == '[');
    ARK_CHECK(api->get_status(&st));
    ARK_CHECK(st.has_active_graph == 1u && st.controller_count >= 1u && st.runnable_controllers >= 1u);
    ARK_CHECK(std::string_view(st.active_source_id) == "capi_test_song");
    // The imported AFF carries anglex. The real host refuses native group
    // writes until an isolated run exists, while the exported camera graph
    // below can still be sampled without an AFF.
    ARK_CHECK(!api->sample_active(500.0, 5000000.0, 50.0, 150.0, false));
    ARK_CHECK(!groups->has_active_session());
    api->reset_active(true);
    api->clear_active();
    ARK_CHECK(api->get_status(&st));
    ARK_CHECK(st.has_active_graph == 0u);

    // 3d. Re-load the exported .sc.json directly via C-ABI
    ARK_CHECK(api->load_sc_json("capi_json_song", exported_json, exported_len, 0u, err_buf, sizeof(err_buf)));
    ARK_CHECK(api->sample_active(250.0, 1000000.0, 10.0, 150.0, false));
    api->clear_active();

    // 4. Exercise `ark.scenecontrol.*` Lua namespace + capability gating
    auto* lua = host.lua_host();
    ARK_CHECK(lua != nullptr);
    lua->set_mod_capabilities("unprivileged.mod", ARK_CAP_NONE);
    lua->set_mod_capabilities("sc.tester", ARK_CAP_FILE_IMPORT | ARK_CAP_CUSTOM_CHART | ARK_CAP_HUD_OVERLAY);
    std::string lua_err;
    // Unprivileged mod cannot call capability-gated import_arcpkg
    ARK_CHECK(!lua->execute_script(
        "unprivileged.mod", 0,
        "assert(ark.scenecontrol.import_arcpkg('a.arcpkg', 'out'))", &lua_err));

    const std::string lua_out_u8 = core::path_to_utf8(root / "imported_lua");
    const std::string lua_script =
        "assert(ark.scenecontrol.is_ready() == true)\n"
        "local st0 = ark.scenecontrol.get_status()\n"
        "assert(st0.ready == true and st0.lua_compiler_available == true and st0.has_active_graph == false)\n"
        "assert(ark.scenecontrol.is_arcpkg([[" + arcpkg_u8 + "]]) == true)\n"
        "local imp = assert(ark.scenecontrol.import_arcpkg([[" + arcpkg_u8 + "]], [[" + lua_out_u8 + "]]))\n"
        "assert(imp.level_count == 1 and imp.difficulty_count == 1 and imp.first_song_id == 'arccreate_ext_demo_song')\n"
        "assert(type(ark.scenecontrol.import_arcpkg_manifest) == 'function')\n"
        "local mjson = assert(ark.scenecontrol.import_arcpkg_manifest([[" + arcpkg_u8 + "]], [[" + lua_out_u8 + "_manifest]], '{}'))\n"
        "assert(mjson:find('\"ok\":true') and mjson:find('arccreate_ext_demo_song'))\n"
        "local lowered = assert(ark.scenecontrol.lower_arccreate_aff('AudioOffset:0\\n-\\ntiming(0,120.00,4.00);\\ntiminggroup(noinput,fadingholds,noheightindicator){\\n  (0,1);\\n};\\n'))\n"
        "assert(lowered:find('timinggroup%(noinput_fadingholds%)') ~= nil and lowered:find('noheightindicator') == nil)\n"
        "local ok, err = ark.scenecontrol.compile_lua_dir('lua_test_song', [[" + sc_dir_u8 + "]], '2')\n"
        "assert(ok, tostring(err))\n"
        "local st1 = ark.scenecontrol.get_status()\n"
        "assert(st1.has_active_graph == true and st1.active_source_id == 'lua_test_song' and st1.runnable_controllers >= 1)\n"
        "assert(ark.scenecontrol.sample(500, 1000000, 10, 150, false) == true)\n"
        "ark.scenecontrol.reset(false)\n"
        "ark.scenecontrol.clear()\n"
        "assert(ark.scenecontrol.get_status().has_active_graph == false)\n";
    lua_err.clear();
    const bool lua_ok = lua->execute_script("sc.tester", 0, lua_script, &lua_err);
    if (!lua_ok) std::fprintf(stderr, "[P1-4 LUA ERR] %s\n", lua_err.c_str());
    ARK_CHECK(lua_ok);

    // 5. Shutdown cleanly and confirm ModBus export withdrawn
    host.shutdown();
    ARK_CHECK(!host.loader()->is_native_mod_active("ark.scenecontrol"));
    ArkModApiExport after_exp{};
    ARK_CHECK(!host.loader()->mod_bus().import_native_api(
        ARK_SCENECONTROL_API_MOD_ID, ARK_SCENECONTROL_API_NAME, ARK_SCENECONTROL_API_VERSION, &after_exp));
}

void test_sc_graph_sentinel_times_and_repository_samples() {
    using namespace ark_scenecontrol;
    ScGraph graph;
    std::string error;
    ARK_CHECK(ScGraph::parse_sc_json(
        R"([{"Type":"versioning","Properties":[7]},
            {"Type":"channel.key","Properties":["-2000000000,0,l","2000000000,20,l"]}])",
        &graph, &error));
    ScContext ctx{};
    ctx.timing = 0;
    ARK_CHECK(graph.sample(ctx));
    ARK_CHECK(std::fabs(graph.number_value_or(1) - 10.0f) < 1e-5f);
    ctx.timing = 1e30;
    ARK_CHECK(!graph.sample(ctx));
    const auto read = [](const char* path) {
        std::ifstream stream(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    };
    const auto aff = ark_scenecontrol_ext::ArcCreateAffCompiler::compile(read("tests/fuzz/corpus/aff/basic.aff"));
    ARK_CHECK(aff.ok && aff.camera_events.size() == 1 && aff.scenecontrol_events.size() == 1);
    for (const auto* path : {"tests/fuzz/corpus/sc_graph/basic_camera.sc.json",
                             "tests/fuzz/corpus/sc_graph/triggers_and_text.sc.json"}) {
        ScGraph sample;
        ARK_CHECK(ScGraph::parse_sc_json(read(path), &sample, &error));
        for (const int t : {-100, 0, 500, 1000, 2000, 250}) {
            ctx.discontinuity = t == 250;
            ctx.timing = t;
            ARK_CHECK(sample.sample(ctx));
            if (t == 1000) {
                if (std::strstr(path, "camera")) {
                    ARK_CHECK(std::fabs(sample.number_value_or(3) - 10.0f) < 1e-5f);
                } else {
                    // The corpus has a bloom controller but no consumer of its
                    // trigger/text branch. Check pruning on the unmodified graph.
                    ARK_CHECK(sample.number_value_or(5, -999.0f) == -999.0f);
                    ARK_CHECK(sample.text_value(12).empty());
                }
            }
        }
    }
}

ARK_REGISTER_TEST(scenecontrol_p1, test_sc_graph_sentinel_times_and_repository_samples);
ARK_REGISTER_TEST(scenecontrol_p1, test_lua_protected_oom_and_dependencies);
ARK_REGISTER_TEST(scenecontrol_p1, test_observe_shared_and_seek);
ARK_REGISTER_TEST(scenecontrol_p1, test_p1_1_kernel_aff_fixes);
ARK_REGISTER_TEST(scenecontrol_p1, test_p1_1_safe_yaml_and_bomb_rejection);
ARK_REGISTER_TEST(scenecontrol_p1, test_p1_1_arccreate_aff_compiler);
ARK_REGISTER_TEST(scenecontrol_p1, test_arccreate_native_numeric_tokens);
ARK_REGISTER_TEST(scenecontrol_p1, test_p1_1_arcpkg_import_and_security);
ARK_REGISTER_TEST(scenecontrol_p1, test_p1_2_sc_graph_easings_math_and_folding);
ARK_REGISTER_TEST(scenecontrol_p1, test_p1_2_sc_graph_triggers_text_and_rewind);
ARK_REGISTER_TEST(scenecontrol_p1, test_p1_2_sc_graph_validation_degradation_and_grabpass);
ARK_REGISTER_TEST(scenecontrol_p1, test_p1_2_sc_graph_zero_alloc_120hz_benchmark);
ARK_REGISTER_TEST(scenecontrol_p1, test_p1_3_lua_compiler_api_and_builtins);
ARK_REGISTER_TEST(scenecontrol_p1, test_p1_3_lua_vs_sc_json_isomorphism);
ARK_REGISTER_TEST(scenecontrol_p1, test_p1_3_lua_sandbox_security_redlines);
void test_p1_5_arcpkg_manifest_filter_and_magic_jackets() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol_ext;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "ark_test_p1_5_arcpkg_manifest";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    ArcCreateZipOps zip_ops;
    zip_ops.extract_zip_secure = [](const std::string& zp, const std::string& dst,
                                    uint32_t& files, uint64_t& bytes, std::string& err) -> bool {
        const auto r = SecureZipExtractor::extract(zp, dst);
        files = r.file_count;
        bytes = r.total_bytes;
        err = r.error;
        return r.ok;
    };

    const std::string ogg_bytes("OggS\x00\x02\x00\x00\x00\x00\x00\x00\x00\x00", 14);
    const std::string png_bytes("\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR", 16);
    const std::string jpeg_bytes("\xFF\xD8\xFF\xE0\x00\x10JFIF\x00\x01", 11);
    const std::string wav_bytes("RIFF\x24\x00\x00\x00WAVEfmt ", 16);
    const std::string aff_bytes =
        "AudioOffset:0\n-\ntiming(0,120,4);\ntiminggroup(0){ (100,1); };\n";

    const std::string index_yml =
        "- identifier: songA\n  type: level\n  directory: songA\n  settingsFile: project.arcproj\n"
        "- identifier: songB\n  type: level\n  directory: songB\n  settingsFile: project.arcproj\n"
        "- identifier: packA\n  type: pack\n  directory: packmeta\n  settingsFile: pack.yml\n";

    const std::string proj_a =
        "charts:\n"
        "  - chartPath: spherical.aff\n"
        "    audioPath: track.wav\n"
        "    jacketPath: art.png\n"
        "    difficulty: Spherical 10\n"
        "    chartConstant: 10.1\n"
        "    baseBpm: 150\n"
        "    difficultyColor: \"\xF0\x9F\x9F\xA8 #d6ca30ff\"\n"
        "    skin:\n"
        "      side: conflict\n";
    const std::string proj_b =
        "charts:\n"
        "  - chartPath: special.aff\n"
        "    audioPath: audio.ogg\n"
        "    jacketPath: base.jpg\n"
        "    difficulty: SPECIAL\n"
        "    chartConstant: 9.7\n";
    const std::string pack_yml =
        "packName: Test Pack\n"
        "imagePath: cover.png\n"
        "levelIdentifiers:\n"
        "  - songA\n"
        "  - songB\n";

    std::vector<ZipWriteEntry> entries = {
        {"songA/project.arcproj", {}, proj_a, true},
        {"songA/spherical.aff", {}, aff_bytes, true},
        {"songA/track.wav", {}, wav_bytes, true},
        {"songA/art.png", {}, jpeg_bytes, true},
        {"songB/project.arcproj", {}, proj_b, true},
        {"songB/special.aff", {}, aff_bytes, true},
        {"songB/audio.ogg", {}, ogg_bytes, true},
        {"songB/base.jpg", {}, png_bytes, true},
        {"packmeta/pack.yml", {}, pack_yml, true},
        {"packmeta/cover.png", {}, png_bytes, true},
        {"index.yml", {}, index_yml, true},
    };
    const fs::path pkg = tmp / "custom_diff.arcpkg";
    ARK_CHECK(SecureZipWriter::create_from_entries(core::path_to_utf8(pkg), entries).ok);

    ArcCreateImportOptions opts;
    opts.write_source_archive = false;
    const std::string dest1 = core::path_to_utf8(tmp / "out1");
    const ArcCreateImportResult r1 = ArcCreatePackageImporter::import_package(
        core::path_to_utf8(pkg), dest1, zip_ops, opts);
    ARK_CHECK(r1.ok);
    ARK_CHECK(r1.levels.size() == 2u);
    ARK_CHECK(r1.failures.empty());
    ARK_CHECK(r1.packs.size() == 1u);
    ARK_CHECK(r1.packs[0].member_level_ids.size() == 2u);

    const auto& la = r1.levels[0];
    ARK_CHECK(la.identifier == "songA" && la.difficulties.size() == 1u);
    const auto& da = la.difficulties[0];
    ARK_CHECK(da.rating_class == 2);
    ARK_CHECK(da.audio_file == "base.wav");
    ARK_CHECK(da.jacket_file == "base.jpg");
    ARK_CHECK(da.difficulty_label == "Spherical");
    ARK_CHECK(da.difficulty_color == "#D6CA30FF");
    ARK_CHECK(da.side == 1);

    const auto& lb = r1.levels[1];
    const auto& db = lb.difficulties[0];
    ARK_CHECK(db.rating_class == 2);
    ARK_CHECK(db.audio_file == "base.ogg");
    ARK_CHECK(db.jacket_file == "base.png");
    ARK_CHECK(db.difficulty_label == "SPECIAL");
    ARK_CHECK(db.rating == 9 && db.rating_plus);

    ARK_CHECK(fs::is_regular_file(fs::path(la.output_dir) / "base.wav"));
    ARK_CHECK(fs::is_regular_file(fs::path(la.output_dir) / "base.jpg"));
    ARK_CHECK(fs::is_regular_file(fs::path(lb.output_dir) / "base.png"));

    const std::string mjson = build_arcpkg_manifest_json(r1);
    MiniVal root;
    ARK_CHECK(MiniParser(mjson).parse(root, nullptr));
    ARK_CHECK(root.is_obj());
    ARK_CHECK(root.find("ok") && std::get<bool>(root.find("ok")->v));
    const MiniVal* levels = root.find("levels");
    ARK_CHECK(levels && levels->is_arr() && std::get<MiniArr>(levels->v).size() == 2u);
    const MiniVal* packs = root.find("packs");
    ARK_CHECK(packs && packs->is_arr() && std::get<MiniArr>(packs->v).size() == 1u);
    const MiniVal* member_songs = std::get<MiniArr>(packs->v).at(0).find("member_song_ids");
    ARK_CHECK(member_songs && member_songs->is_arr() && std::get<MiniArr>(member_songs->v).size() == 2u);

    // Filtered import: only songB is exported and written to disk; pack member list follows filter.
    ArcCreateImportOptions opts_filter = opts;
    opts_filter.level_identifiers = {"songB"};
    const ArcCreateImportResult r2 = ArcCreatePackageImporter::import_package(
        core::path_to_utf8(pkg), core::path_to_utf8(tmp / "out2"), zip_ops, opts_filter);
    ARK_CHECK(r2.ok && r2.levels.size() == 1u && r2.levels[0].identifier == "songB");
    ARK_CHECK(r2.packs.size() == 1u && r2.packs[0].member_level_ids.size() == 1u
              && r2.packs[0].member_level_ids[0] == "songB");
}

ARK_REGISTER_TEST(scenecontrol_p1, test_p1_5_arcpkg_manifest_filter_and_magic_jackets);
ARK_REGISTER_TEST(scenecontrol_p1, test_p1_4_standalone_extension_cabi_and_lua);

} // namespace ark::tests
