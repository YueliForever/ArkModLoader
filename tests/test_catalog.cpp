#include "support/test_assert.hpp"
#include "support/test_elf.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"
#include "support/test_game_scene_fixtures.hpp"

#if defined(_WIN32)
#include <winsqlite/winsqlite3.h>
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "chart_service/aff_document.hpp"
#include "chart_service/catalog_service.hpp"
#include "chart_service/custom_chart_service.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "chart_service/live_catalog_internal.hpp"
#include "cocos312/game_string.hpp"
#include "game/catalog_tree_adapter.hpp"
#include "game/embedded_profile_source.hpp"
#include "game/targets.hpp"
#include "game/views/game_system_views.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "history_service/history_service.hpp"
#include "data/atomic_document_store.hpp"
#include "hook_service/hook_arbitration_service.hpp"
#include "registry_service/registry_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_lua_host.hpp"
#include "song_select_service/song_select_service.hpp"
#include "song_select_service/run_snapshot.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/scene_lifecycle_service.hpp"
#include "ui_service/tween_engine.hpp"
#include "support/result_isolation.hpp"

namespace ark::tests {

// -----------------------------------------------------------------------------
// Test 8: CustomChartService multi-mod JSON merge, VFS mounting & Sandbox Guard
// -----------------------------------------------------------------------------
void test_custom_chart_service_merge_and_sandbox() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp_cache = fs::temp_directory_path() / "ark_test_chart_cache";
    std::error_code ec;
    fs::remove_all(tmp_cache, ec);

    VirtualFileSystem vfs(nullptr);
    CustomChartService charts(vfs, tmp_cache.generic_string());

    // Invalid song_id / malformed JSON must be rejected
    std::string err;
    ARK_CHECK(!charts.register_chart(
        {"mod_a", "../evil", "pack_a", R"({"id":"x"})", "", "/charts/x", 10}, &err));
    ARK_CHECK(!charts.register_chart(
        {"mod_a", "custom_song_1", "pack_a", R"({"id":"x")", "", "/charts/x", 10}, &err));

    // Register two custom charts from two different mods sharing/adding packs
    ModManifest mod;
    mod.id = "mod_a";
    const auto first = issue_owner(mod, Backend::Lua);
    {
        OwnerScope scope(first);
        ARK_CHECK(charts.register_chart({
            "mod_a",
            "custom_alpha",
            "ark_pack_1",
            R"({"id":"custom_alpha","title_localized":{"en":"Alpha Custom"}})",
            R"({"id":"ark_pack_1","name_localized":{"en":"Ark Custom Pack"}})",
            "/sdcard/mods/mod_a/charts/custom_alpha",
            10,
        }));
    }
    ARK_CHECK(charts.register_chart({
        "mod_b",
        "custom_beta",
        "ark_pack_1",
        R"({"id":"custom_beta","title_localized":{"en":"Beta Custom"}})",
        R"({"id":"ark_pack_1","name_localized":{"en":"Ark Custom Pack"}})",
        "/sdcard/mods/mod_b/charts/custom_beta",
        20,
    }));
    ARK_CHECK(charts.chart_count() == 2);

    const std::string base_songs = R"({"songs":[{"id":"sayonarahatsukoi","idx":0}]})";
    const std::string base_packs = R"({"packs":[{"id":"base","section":"free"}]})";

    // MUST be blocked in STANDARD sandbox mode
    auto blocked = charts.materialize_and_mount(ARK_SANDBOX_STANDARD, base_songs, base_packs);
    ARK_CHECK(!blocked.ok);

    // Succeeds in OFFLINE sandbox mode, deduplicates packs, preserves base entries verbatim
    auto merged = charts.materialize_and_mount(ARK_SANDBOX_OFFLINE, base_songs, base_packs);
    ARK_CHECK(merged.ok);
    ARK_CHECK(merged.merged_songs == 2);
    ARK_CHECK(merged.merged_packs == 1);

    // Verify materialized songlist contents
    std::ifstream ifs(merged.merged_songlist_path);
    std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    ARK_CHECK(content.find("\"sayonarahatsukoi\"") != std::string::npos);
    ARK_CHECK(content.find("\"custom_alpha\"") != std::string::npos);
    ARK_CHECK(content.find("\"custom_beta\"") != std::string::npos);

    // Verify VFS routes songs/songlist, songs/packlist, and custom song .aff / .ogg!
    auto r_sl = vfs.resolve("songs/songlist");
    auto r_pl = vfs.resolve("songs/packlist");
    auto r_aff = vfs.resolve("songs/custom_alpha/2.aff");
    auto r_ogg = vfs.resolve("songs/custom_beta/base.ogg");
    ARK_CHECK(r_sl && r_sl->host_path == merged.merged_songlist_path);
    ARK_CHECK(r_pl && r_pl->host_path == merged.merged_packlist_path);
    ARK_CHECK(r_aff && r_aff->host_path == "/sdcard/mods/mod_a/charts/custom_alpha/2.aff");
    ARK_CHECK(r_ogg && r_ogg->host_path == "/sdcard/mods/mod_b/charts/custom_beta/base.ogg");

    const auto revision = charts.revision();
    charts.unregister_mod("mod_a");
    ARK_CHECK(charts.revision() == revision && charts.chart_count() == 2);
    first->revoke();
    ARK_CHECK(charts.revision() != revision && charts.chart_count() == 1);
    ARK_CHECK(!vfs.resolve("songs/custom_alpha/2.aff") && !vfs.resolve("songs/songlist"));
    ARK_CHECK(vfs.resolve("songs/custom_beta/base.ogg"));
    auto remaining = charts.materialize_and_mount(ARK_SANDBOX_OFFLINE, base_songs, base_packs);
    ARK_CHECK(remaining.ok && remaining.merged_songs == 1 && remaining.merged_packs == 1);
    ARK_CHECK(!vfs.resolve("songs/custom_alpha/2.aff") && vfs.resolve("songs/custom_beta/base.ogg"));

    fs::remove_all(tmp_cache, ec);
}

// -----------------------------------------------------------------------------
// Test 36 (M1.3): Structured AffDocument parser & round-trip serializer
// -----------------------------------------------------------------------------
void test_aff_document_parse_and_roundtrip_serialize() {
    using namespace ark::runtime;

    const std::string sample_aff =
        "AudioOffset:-32\n"
        "TimingPointDensityFactor:1.50\n"
        "CustomModMeta:tilted_lanes_v1\n"
        "-\n"
        "timing(0,180.00,4.00);\n"
        "(1000,1);\n"
        "(1500,5);\n"
        "hold(2000,3000,4);\n"
        "arc(3200,4000,0.00,1.00,si,1.00,0.50,0,none,false);\n"
        "arc(4200,5000,0.25,0.75,s,1.00,1.00,0,none,true)[arctap(4400),arctap(4800)];\n"
        "camera(5000,10.00,-5.00,0.00,0.00,15.00,0.00,qi,500);\n"
        "scenecontrol(5200,trackhide);\n"
        "flick(5500,0.50,1.00,up);\n"
        "timinggroup(noinput,anglex300){\n"
        "  timing(0,180.00,4.00);\n"
        "  (6000,2);\n"
        "};\n";

    std::vector<std::string> warnings;
    const AffDocument doc = AffDocument::parse(sample_aff, &warnings);
    ARK_CHECK(warnings.empty());
    ARK_CHECK(doc.audio_offset == -32);
    ARK_CHECK(doc.has_density_factor && doc.timing_point_density_factor > 1.49f);
    ARK_CHECK(doc.extra_headers.size() == 1 && doc.extra_headers[0].first == "CustomModMeta");
    ARK_CHECK(doc.timing_groups.size() == 2 && doc.timing_groups[1].attributes == "noinput,anglex300");

    const AffStats st = doc.compute_stats();
    ARK_CHECK(st.timing_count == 2);
    ARK_CHECK(st.tap_count == 3);
    ARK_CHECK(st.hold_count == 1);
    ARK_CHECK(st.arc_count == 1);
    ARK_CHECK(st.skyline_count == 1);
    ARK_CHECK(st.arctap_count == 2);
    ARK_CHECK(st.camera_count == 1);
    ARK_CHECK(st.scenecontrol_count == 1);
    ARK_CHECK(st.custom_count == 1);
    ARK_CHECK(st.max_time_ms == 6000);

    // Round-trip serialize -> re-parse and verify structural equivalence!
    const std::string serialized = doc.serialize();
    const AffDocument doc2 = AffDocument::parse(serialized);
    const AffStats st2 = doc2.compute_stats();
    ARK_CHECK(doc2.audio_offset == doc.audio_offset);
    ARK_CHECK(doc2.timing_groups.size() == doc.timing_groups.size());
    ARK_CHECK(doc2.events.size() == doc.events.size());
    ARK_CHECK(st2.tap_count == st.tap_count && st2.arctap_count == st.arctap_count && st2.custom_count == st.custom_count);
}

// -----------------------------------------------------------------------------
// Test 37 (M1.3): CatalogService, custom unlocks guardrails & Lua SDK
// -----------------------------------------------------------------------------
void test_catalog_service_unlocks_and_lua_sdk() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_m1_3_catalog";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);

    VirtualFileSystem vfs(nullptr);
    CustomChartService custom_charts(vfs, (tmp_dir / "cache").generic_string());
    ModStorageService storage((tmp_dir / "mod_data").generic_string());
    CatalogService catalog(&custom_charts, &storage);

    const std::string packlist_json = R"({
        "packs": [
            { "id": "base", "name_localized": { "en": "Arcaea" }, "section": "free" },
            { "id": "vs", "name_localized": { "en": "Vicious Labyrinth" }, "section": "mainstory" }
        ]
    })";
    const std::string songlist_json = R"({
        "songs": [
            {
                "id": "sayonarahatsukoi",
                "title_localized": { "en": "Sayonara Hatsukoi", "ja": "\u3055\u3088\u306a\u3089\u521d\u604b" },
                "artist": "REDSHiFT",
                "bpm": "178",
                "bpm_base": 178,
                "set": "base",
                "side": 0,
                "bg": "base_light",
                "audioPreview": 12000,
                "audioPreviewEnd": 32000,
                "difficulties": [
                    { "ratingClass": 0, "rating": 1 },
                    { "ratingClass": 2, "rating": 7, "chartDesigner": "Nitro" }
                ]
            },
            {
                "id": "grievouslady",
                "title_localized": { "en": "Grievous Lady" },
                "artist": "Team Grimoire vs Laur",
                "bpm": "210",
                "bpm_base": 210,
                "set": "vs",
                "side": 1,
                "bg": "vs_conflict",
                "difficulties": [
                    { "ratingClass": 2, "rating": 11, "jacketOverride": true, "audioOverride": true }
                ]
            }
        ]
    })";
    const std::string sample_aff = "AudioOffset:0\n-\ntiming(0,178.00,4.00);\n(1000,2);\n";

    catalog.set_asset_reader([&](std::string_view vpath) -> std::optional<std::string> {
        if (vpath == "songs/packlist") return packlist_json;
        if (vpath == "songs/songlist") return songlist_json;
        if (vpath == "songs/sayonarahatsukoi/2.aff") return sample_aff;
        return std::nullopt;
    });

    // Register a custom sandbox song + pack
    CustomChartEntry custom;
    custom.owner_mod_id = "demo.pack";
    custom.song_id = "custom_aurora";
    custom.pack_id = "custom_pack_1";
    custom.pack_json_object = R"({"id":"custom_pack_1","name_localized":{"en":"Mod Showcase"}})";
    custom.song_json_object = R"({"id":"custom_aurora","title_localized":{"en":"Aurora"},"artist":"Modder","bpm":"160","bpm_base":160,"set":"custom_pack_1","side":0,"difficulties":[{"ratingClass":2,"rating":10,"ratingPlus":true}]})";
    custom.chart_host_dir = (tmp_dir / "charts/custom_aurora").generic_string();
    ARK_CHECK(custom_charts.register_chart(custom));

    ConsoleLogger logger;
    ark::tests::TestLuaBindings sb;
    sb.charts = &custom_charts;
    sb.catalog = &catalog;
    sb.storage = &storage;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    ark::tests::TestLuaHost lua(std::move(sb));

    std::string err;
    ARK_CHECK(lua.execute_script("demo.catalog_mod", 50, R"(
        assert(ark.catalog.reload())
        local packs = ark.catalog.list_packs()
        assert(#packs == 3)
        local p_vs = ark.catalog.get_pack("vs")
        assert(p_vs ~= nil and #p_vs.song_ids == 1 and p_vs.song_ids[1] == "grievouslady")

        local all_songs = ark.catalog.list_songs()
        assert(#all_songs == 3)
        local hard = ark.catalog.list_songs({ min_rating = 10 })
        assert(#hard == 2)
        local searched = ark.catalog.list_songs({ query = "grimoire" })
        assert(#searched == 1 and searched[1].id == "grievouslady")
        local custom_record = ark.json.decode(ark.catalog.read_record_json("song", "custom_aurora"))
        assert(custom_record.id == "custom_aurora" and custom_record.difficulties[1].ratingPlus)
        local custom_only = ark.catalog.list_songs({ custom_only = true })
        assert(#custom_only == 1 and custom_only[1].id == "custom_aurora")

        -- Asset paths honor jacketOverride / audioOverride!
        assert(ark.catalog.get_chart_path("grievouslady", 2) == "songs/grievouslady/2.aff")
        assert(ark.catalog.get_jacket_path("grievouslady", 2) == "songs/grievouslady/2.jpg")
        assert(ark.catalog.get_jacket_path("sayonarahatsukoi", 2) == "songs/sayonarahatsukoi/base.jpg")
        assert(ark.catalog.get_audio_path("grievouslady", 2) == "songs/grievouslady/2.ogg")

        -- Read & parse AFF + modify & serialize round-trip!
        local raw = ark.catalog.read_aff("sayonarahatsukoi", 2)
        assert(raw ~= nil)
        local doc = ark.aff.parse(raw)
        assert(doc.stats.taps == 1 and doc.stats.timings == 1)
        doc.events[#doc.events + 1] = { type = "tap", timing_group = 0, time_ms = 2000, lane = 4 }
        local rebuilt = ark.aff.serialize(doc)
        local doc2 = ark.aff.parse(rebuilt)
        assert(doc2.stats.taps == 2 and doc2.stats.max_time_ms == 2000)

        local ext = ark.aff.parse([[AudioOffset:-10
Tag:first
DeleteMe:x
Tag:last
-
timing(0,100,4);
arc(1,2,0,1,s,0,1,2,none,designant);
arc(3,4,0,1,s,0,1,0,none,true);
custom(5,x);
]])
        assert(#ext.warnings == 0 and ext.events[2].source_line == 7)
        assert(ext.events[1].source_line == 6 and ext.events[4].source_line == 9)
        assert(ext.events[2].arctype == "designant" and ext.events[2].color == 2)
        assert(ext.headers.Tag == "last")
        ext.headers.Tag, ext.headers.DeleteMe, ext.headers.Added = "changed", nil, "yes"
        ext.events[3].is_skyline = false
        local text = ark.aff.serialize(ext)
        assert(text:find("Tag:first\nTag:changed\nAdded:yes\n", 1, true))
        assert(not text:find("DeleteMe", 1, true))
        local copy = ark.aff.parse(text)
        assert(copy.events[2].arctype == "designant" and copy.events[3].arctype == "false")
        copy.events[2].arctype = "hold_15"
        copy.events[3].arctype = "true"
        local changed = ark.aff.parse(ark.aff.serialize(copy))
        assert(changed.events[2].arctype == "hold_15" and changed.events[3].is_skyline)
        local broken = ark.aff.parse("-\ntiminggroup(noinput){\narc(1,2);\nx(")
        assert(#broken.warnings == 3 and broken.warnings[1]:find("Line 3", 1, true))
        assert(#ark.aff.parse("AudioOffset:0").warnings == 1)
        assert(#ark.aff.parse("-\n" .. ("bad\n"):rep(200)).warnings == 129)

        -- Custom unlocks guardrail: official song MUST be refused!
        local ok_off, err_off = ark.unlocks.register_rule({
            id = "bad_official",
            song_id = "grievouslady",
            condition_type = "manual"
        })
        assert(ok_off == false and err_off ~= nil)

        -- Custom sandbox song rule works & unlocks automatically on min_score!
        assert(ark.unlocks.register_rule({
            id = "unlock_aurora",
            song_id = "custom_aurora",
            title = "Aurora Trial",
            hint = "Score 9500000 on Sayonara Hatsukoi",
            condition_type = "min_score",
            target_song_id = "sayonarahatsukoi",
            min_score = 9500000
        }))
        local unlocked1, hint1 = ark.unlocks.evaluate("custom_aurora")
        assert(unlocked1 == false and hint1 == "Score 9500000 on Sayonara Hatsukoi")
        assert(ark.unlocks.record_progress("sayonarahatsukoi", 9200000, true) == false)
        assert(ark.unlocks.record_progress("sayonarahatsukoi", 9650000, true) == true)
        local unlocked2 = ark.unlocks.evaluate("custom_aurora")
        assert(unlocked2 == true)
        local rules = ark.unlocks.list_rules()
        assert(#rules == 1 and rules[1].unlocked == true)
        assert(rules[1].min_score == 9500000 and rules[1].owner_mod_id == "demo.catalog_mod")
        assert(ark.unlocks.register_rule({
            id = "by_diff", song_id = "custom_aurora", rating_class = 3,
            target_song_id = "grievouslady", target_rating_class = 2, condition_type = "play_count"
        }))
        assert(not ark.unlocks.register_rule({id="invalid", song_id="custom_aurora", rating_class=5}))
        assert(ark.unlocks.evaluate("custom_aurora"))
        assert(ark.unlocks.evaluate("custom_aurora", 2))
        assert(not ark.unlocks.evaluate("custom_aurora", 3))
        assert(not ark.unlocks.record_progress("grievouslady", 0, true, 1))
    )", &err));
    ARK_CHECK(lua.execute_script("demo.other", 50, R"(
        assert(not ark.unlocks.set_unlocked("by_diff", true))
        assert(not ark.unlocks.remove_rule("by_diff"))
        assert(not ark.unlocks.record_progress("grievouslady", 0, true, 2))
        assert(not ark.unlocks.evaluate("custom_aurora", 3))
    )", &err));
    ARK_CHECK(lua.execute_script("demo.catalog_mod", 50, R"(
        assert(ark.unlocks.record_progress("grievouslady", 0, true, 2))
        assert(ark.unlocks.evaluate("custom_aurora", 3))
        assert(ark.unlocks.remove_rule("by_diff"))
        assert(not ark.unlocks.remove_rule("by_diff"))
    )", &err));
    ARK_CHECK(lua.execute_script("demo.other", 50, R"(
        assert(ark.unlocks.register_rule({id="by_diff", song_id="custom_aurora"}))
        assert(not ark.unlocks.evaluate("custom_aurora"))
        assert(ark.unlocks.remove_rule("by_diff"))
        assert(ark.unlocks.evaluate("custom_aurora"))
    )", &err));
    ARK_CHECK(lua.execute_script("demo.catalog_mod", 50, R"(
        assert(ark.unlocks.register_rule({id="by_diff", song_id="custom_aurora", rating_class=3}))
        assert(ark.unlocks.evaluate("custom_aurora", 3))
        assert(ark.unlocks.remove_rule("by_diff"))
    )", &err));

    fs::remove_all(tmp_dir, ec);
}

// -----------------------------------------------------------------------------
// Test 38 (M1.4): SongSelectService Takeover, Programmatic Launch & Lua SDK
// -----------------------------------------------------------------------------
struct MockNativeSong {
    ark::bindings::GameStdString id{};
};

int g_m14_diff_calls = 0;
int g_m14_last_diff = -1;
int g_m14_select_calls = 0;
void* g_m14_last_selected_song = nullptr;
int g_m14_launch_calls = 0;
void* g_m14_last_launched_song = nullptr;
int g_m14_last_launched_mode = -1;

void mock_ss_on_diff_changed(void*, int32_t d) {
    ++g_m14_diff_calls;
    g_m14_last_diff = d;
}

void mock_ss_select_song(void*, void* song_ptr, int32_t diff, bool) {
    ++g_m14_select_calls;
    g_m14_last_selected_song = song_ptr;
    g_m14_last_diff = diff;
}

bool g_m14_last_confirm_play = false;
void mock_ss_song_selected(void*, void* song_ptr, int32_t diff, int32_t game_mode, void*, bool confirm_play, bool) {
    ++g_m14_launch_calls;
    g_m14_last_launched_song = song_ptr;
    g_m14_last_diff = diff;
    g_m14_last_launched_mode = game_mode;
    g_m14_last_confirm_play = confirm_play;
}

void test_song_select_service_takeover_and_play_launch_lua() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_m14_song_select";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* ss_scene = ops_raw->alloc_node("SongSelectScene");
    MockNode* pack_layer = ops_raw->alloc_node("PackListLayer");
    MockNode* song_layer = ops_raw->alloc_node("SongListLayer");
    MockNode* sel_layer  = ops_raw->alloc_node("SelectedSongLayer");
    ops_raw->add_child(ss_scene, pack_layer, 1);
    ops_raw->add_child(ss_scene, song_layer, 2);
    ops_raw->add_child(ss_scene, sel_layer, 3);

    CocosBridge bridge(std::move(ops));
    ArkNodeHandle ss_root = bridge.register_scene_root(ss_scene, "SongSelectScene");

    VirtualFileSystem vfs(nullptr);
    ModStorageService storage((tmp_dir / "storage").generic_string());
    CustomChartService custom_charts(vfs, (tmp_dir / "cache").generic_string());
    CatalogService catalog(&custom_charts, &storage);
    catalog.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}}]})";
        if (p == "songs/songlist") return R"({"songs":[{"id":"sayonarahatsukoi","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"set":"base","side":0,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        return std::nullopt;
    });
    CustomChartEntry custom;
    custom.owner_mod_id = "demo.wall";
    custom.song_id = "custom_boss";
    custom.pack_id = "base";
    custom.song_json_object = R"({"id":"custom_boss","title_localized":{"en":"Boss"},"artist":"Mod","bpm":"200","bpm_base":200,"set":"base","side":1,"difficulties":[{"ratingClass":2,"rating":11}]})";
    custom.chart_host_dir = (tmp_dir / "custom_boss").generic_string();
    ARK_CHECK(custom_charts.register_chart(custom));
    ARK_CHECK(catalog.reload());

    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    SongSelectService ss_svc(img, resolver, hook_reg, &bridge, &catalog, nullptr);
    {
        SongSelectService other(img, resolver, hook_reg, &bridge, &catalog, nullptr);
        SongSelectFilter filter;
        filter.query = "isolated";
        other.set_filter(filter);
        ARK_CHECK(other.get_filter().query == "isolated");
        ARK_CHECK(ss_svc.get_filter().query.empty());
    }

    void* ss_vt[SongSelectSeams::kSongSelectExpectedSlots]{};
    ss_vt[SongSelectSeams::kSongSelectOnDiffChangedSlot] = reinterpret_cast<void*>(&mock_ss_on_diff_changed);
    ss_vt[SongSelectSeams::kSongSelectSongSelectedSlot]  = reinterpret_cast<void*>(&mock_ss_song_selected);
    ss_vt[SongSelectSeams::kSongSelectSelectSongSlot]    = reinterpret_cast<void*>(&mock_ss_select_song);
    ARK_CHECK(ss_svc.install_on_vtable(ss_vt, SongSelectSeams::kSongSelectExpectedSlots));

    MockNativeSong native_sayonara{make_test_game_string("sayonarahatsukoi")};
    MockNativeSong native_boss{make_test_game_string("custom_boss")};
    ss_svc.set_song_lookup_override([&](std::string_view sid) -> void* {
        if (sid == "sayonarahatsukoi") return &native_sayonara;
        if (sid == "custom_boss") return &native_boss;
        return nullptr;
    });

    ss_svc.attach_scene(ss_scene, ss_root);
    ARK_CHECK(ss_svc.is_scene_active());

    g_m14_diff_calls = 0;
    g_m14_select_calls = 0;
    g_m14_launch_calls = 0;
    g_m14_last_selected_song = nullptr;
    g_m14_last_launched_song = nullptr;

    ConsoleLogger logger;
    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.catalog = &catalog;
    sb.song_select = &ss_svc;
    sb.storage = &storage;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    ark::tests::TestLuaHost lua(std::move(sb));

    std::string err;
    lua.set_mod_capabilities("demo.movie_wall", ARK_CAP_SONG_SELECT);
    ARK_CHECK(lua.execute_script("demo.movie_wall", 40, R"(
        assert(ark.song_select.is_active() == true)
        assert(ark.song_select.get_layer("pack_list") ~= 0)
        assert(ark.song_select.get_layer("song_list") ~= 0)
        assert(ark.song_select.get_layer("selected_song") ~= 0)

        -- 1. Takeover: hide native PackList / SongList / SelectedSong layers cleanly
        assert(ark.song_select.set_native_ui_visible(false) == true)
        assert(ark.song_select.is_native_ui_visible() == false)

        -- 2. Observe selection changes + programmatic select & difficulty switch
        SEL_EVENTS = 0
        LAST_SEL_ID = ""
        LAST_SEL_DIFF = -1
        ark.song_select.on_selection_changed(function(sel)
            SEL_EVENTS = SEL_EVENTS + 1
            LAST_SEL_ID = sel.song_id
            LAST_SEL_DIFF = sel.difficulty
        end)
        assert(ark.song_select.select_song("sayonarahatsukoi", 2, true) == true)
        assert(SEL_EVENTS == 1 and LAST_SEL_ID == "sayonarahatsukoi" and LAST_SEL_DIFF == 2)
        assert(ark.song_select.set_difficulty(3) == true)
        assert(SEL_EVENTS == 2 and LAST_SEL_DIFF == 3)
        local cur = ark.song_select.get_selection()
        assert(cur.song_id == "sayonarahatsukoi" and cur.pack_id == "base" and cur.difficulty == 3 and cur.native_ui_hidden == true)
        local song = ark.catalog.get_song(cur.song_id)
        assert(song ~= nil and song.id == cur.song_id and song.artist ~= nil)
        assert(ark.catalog.get_jacket_path(cur.song_id, cur.difficulty) == "songs/sayonarahatsukoi/base.jpg")

        -- 3. Custom unlock gate blocks locked custom song launch!
        assert(ark.unlocks.register_rule({
            id = "lock_boss", rating_class = 2, target_rating_class = 2,
            song_id = "custom_boss",
            title = "Boss Gate",
            hint = "Clear Sayonara Hatsukoi first",
            condition_type = "clear_song",
            target_song_id = "sayonarahatsukoi"
        }))
        assert(ark.unlocks.evaluate("custom_boss", 1))
        assert(not ark.unlocks.evaluate("custom_boss", 2))
        local ok_locked, err_locked = ark.play.launch("custom_boss", 2, 0)
        assert(ok_locked == false and err_locked == "Clear Sayonara Hatsukoi first")

        -- 4. on_before_launch can block a specific launch, then allow it
        BLOCK_ONCE = true
        ark.play.on_before_launch(function(req)
            if BLOCK_ONCE and req.song_id == "sayonarahatsukoi" then
                BLOCK_ONCE = false
                return false
            end
            return true
        end)
        local ok_blk = ark.play.launch("sayonarahatsukoi", 2, 0)
        assert(ok_blk == false)

        -- 5. Allowed programmatic launch succeeds & records last session!
        local ok_go = ark.play.launch("sayonarahatsukoi", 2, { game_mode = 4294967297 })
        assert(ok_go == true)
        local sess = ark.play.get_last_session()
        assert(sess.song_id == "sayonarahatsukoi" and sess.difficulty == 2 and sess.programmatic == true)

        -- 6. Subscribe to play result
        RESULT_SCORE = 0
        ark.play.on_result(function(r)
            RESULT_SCORE = r.score
        end)
    )", &err));

    ARK_CHECK(!pack_layer->visible && !song_layer->visible && !sel_layer->visible);
    ARK_CHECK(g_m14_select_calls == 1 && g_m14_last_selected_song == &native_sayonara);
    ARK_CHECK(g_m14_diff_calls == 1);
    ARK_CHECK(g_m14_launch_calls == 1 && g_m14_last_launched_song == &native_sayonara &&
              g_m14_last_launched_mode == 0 && g_m14_last_confirm_play);

    // 7. Report play result -> fires Lua on_result AND auto-unlocks custom_boss!
    PlayResultInfo res{};
    res.song_id = "sayonarahatsukoi";
    res.difficulty = 2;
    res.score = 9920000;
    res.hp = 100.0f;
    res.cleared = true;
    ss_svc.notify_play_result(res);

    ARK_CHECK(lua.execute_script("demo.movie_wall", 40, R"(
        assert(RESULT_SCORE == 9920000)
    )", &err));

    lua.set_mod_capabilities("demo.movie_wall_verify", ARK_CAP_SONG_SELECT);
    ARK_CHECK(lua.execute_script("demo.movie_wall_verify", 40, R"(
        assert(RESULT_SCORE == nil) -- isolated per-mod _ENV
        assert(ark.unlocks.evaluate("custom_boss", 2) == true)
        local ok_boss = ark.play.launch("custom_boss", 2, 0)
        assert(ok_boss == true)
        assert(ark.song_select.set_native_ui_visible(true) == true)
    )", &err));
    ARK_CHECK(g_m14_launch_calls == 2 && g_m14_last_launched_song == &native_boss);
    ARK_CHECK(pack_layer->visible && song_layer->visible && sel_layer->visible);

    ss_svc.detach_scene(ss_scene);
    ARK_CHECK(!ss_svc.is_scene_active());
    ss_svc.uninstall();
    fs::remove_all(tmp_dir, ec);
}

namespace {

void seed_sample_history(const std::string& hist_file) {
    using namespace ark::runtime;
    HistoryService hist(hist_file);
    hist.set_display_name("ArcTester");
    hist.set_selected_partner(42);
    CompletedRunRecord r1;
    r1.song_id = "sayonarahatsukoi";
    r1.pack_id = "base";
    r1.difficulty = 2;
    r1.score = 9920500;
    r1.max_pure = 400;
    r1.pure = 100;
    r1.max_combo = 500;
    r1.hp = 100.0f;
    const auto saved1 = hist.record_run(r1, 0);
    ARK_CHECK(saved1.grade == "EX+" && saved1.clear_lamp == ClearLamp::PureMemory &&
              saved1.is_new_best && saved1.is_new_lamp);

    CompletedRunRecord r2;
    r2.song_id = "fairytale";
    r2.pack_id = "base";
    r2.difficulty = 2;
    r2.score = 9350000;
    r2.max_pure = 300;
    r2.pure = 120;
    r2.far = 15;
    r2.max_combo = 435;
    r2.hp = 88.0f;
    const auto saved2 = hist.record_run(r2, 0);
    ARK_CHECK(saved2.grade == "A" && saved2.clear_lamp == ClearLamp::FullRecall);
}

struct SongSelectResultsFixture {
    files::ScopedTempDir tmp;
    runtime::MainThreadDispatcher dispatcher;
    runtime::HistoryService hist;
    core::VirtualFileSystem vfs;
    runtime::CustomChartService custom_charts;
    runtime::ModStorageService storage;
    runtime::CatalogService catalog;
    MockNodeOps* ops_raw = nullptr;
    runtime::CocosBridge bridge;
    runtime::OnlineSyncIsolator isolator;
    runtime::GameplayContext gctx;
    DummyBinaryImage fake_img;
    core::RttiResolver resolver;
    WritableVTableHookBackend hook_backend;
    core::NativeHookRegistry hook_reg;
    runtime::RegistryService registry;
    runtime::HookArbitrationService hook_arb;
    std::vector<void*> ss_vtable;
    runtime::SongSelectService ss_svc;
    std::unordered_map<std::string, bindings::GameStdString> song_objs;
    MockNode* ss_node = nullptr;
    MockNode* pack_layer = nullptr;
    MockNode* title_lbl = nullptr;
    MockNode* artist_lbl = nullptr;
    MockNode* jacket_spr = nullptr;
    runtime::ArkNodeHandle ss_root = runtime::kInvalidNodeHandle;
    int retry_fallback_calls = 0;
    std::unique_ptr<TestLuaHost> lua;
    static inline int g_launched = 0;

    static std::string make_seeded_history_path(const std::filesystem::path& p) {
        seed_sample_history(p.string());
        return p.string();
    }

    explicit SongSelectResultsFixture(const char* prefix)
        : tmp(prefix),
          hist(make_seeded_history_path(tmp / "offline_history.dat")),
          custom_charts(vfs, (tmp / "cache").string()),
          storage((tmp / "mod_data").string()),
          catalog(&custom_charts, &storage),
          bridge([&] {
              auto m = std::make_unique<MockNodeOps>();
              ops_raw = m.get();
              return m;
          }()),
          gctx(&bridge, &isolator, nullptr, nullptr, &dispatcher),
          resolver(fake_img),
          hook_reg(&fake_img, &hook_backend),
          hook_arb(&registry),
          ss_vtable(bindings::SongSelectSeams::kSongSelectExpectedSlots, nullptr),
          ss_svc(fake_img, resolver, hook_reg, &bridge, &catalog, nullptr, &dispatcher) {
        using namespace ark::bindings;
        using namespace ark::runtime;
        dispatcher.bind_current_thread_as_main();
        catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
            if (p == "songs/packlist") {
                return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}},{"id":"custom_pack","name_localized":{"en":"Community Pack"}}]})";
            }
            if (p == "songs/songlist") {
                return R"({"songs":[
                    {"id":"sayonarahatsukoi","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"set":"base","side":0,"date":1489017600,"difficulties":[{"ratingClass":0,"rating":1},{"ratingClass":2,"rating":7}]},
                    {"id":"fairytale","title_localized":{"en":"Fairytale"},"artist":"chitose","bpm":"134","bpm_base":134,"set":"base","side":0,"date":1489017601,"difficulties":[{"ratingClass":2,"rating":7}]},
                    {"id":"grievouslady","title_localized":{"en":"Grievous Lady"},"artist":"Team Grimoire vs Laur","bpm":"210","bpm_base":210,"set":"custom_pack","side":1,"date":1522195200,"difficulties":[{"ratingClass":2,"rating":11}]}
                ]})";
            }
            return std::nullopt;
        });
        ARK_CHECK(catalog.reload());
        gctx.set_sandbox_mode(ARK_SANDBOX_STANDARD);

        ss_node = ops_raw->alloc_node("SongSelectScene");
        pack_layer = ops_raw->alloc_node("PackListLayer");
        MockNode* song_layer = ops_raw->alloc_node("SongListLayer");
        MockNode* sel_layer = ops_raw->alloc_node("SelectedSongLayer");
        title_lbl = ops_raw->alloc_node("titleLabel-fullnolocalize");
        artist_lbl = ops_raw->alloc_node("artistLabel-fullnolocalize");
        jacket_spr = ops_raw->alloc_node("jacketImage");
        ops_raw->add_child(sel_layer, title_lbl, 0);
        ops_raw->add_child(sel_layer, artist_lbl, 0);
        ops_raw->add_child(sel_layer, jacket_spr, 0);
        sel_layer->named_children["titleLabel-fullnolocalize"] = title_lbl;
        sel_layer->named_children["artistLabel-fullnolocalize"] = artist_lbl;
        sel_layer->named_children["jacketImage"] = jacket_spr;
        ops_raw->add_child(ss_node, pack_layer, 0);
        ops_raw->add_child(ss_node, song_layer, 0);
        ops_raw->add_child(ss_node, sel_layer, 0);
        ss_node->named_children["PackListLayer"] = pack_layer;
        ss_node->named_children["SongListLayer"] = song_layer;
        ss_node->named_children["SelectedSongLayer"] = sel_layer;
        ss_root = bridge.register_scene_root(ss_node, "SongSelectScene");

        ss_svc.bind_hook_arbitration(&hook_arb);
        ss_svc.bind_history(&hist);
        ss_svc.bind_gameplay(&gctx);
        g_launched = 0;
        ss_vtable[SongSelectSeams::kSongSelectOnDiffChangedSlot] = reinterpret_cast<void*>(
            static_cast<void(*)(void*, int32_t)>([](void*, int32_t) {}));
        ss_vtable[SongSelectSeams::kSongSelectSelectSongSlot] = reinterpret_cast<void*>(
            static_cast<void(*)(void*, void*, int32_t, bool)>([](void*, void*, int32_t, bool) {}));
        ss_vtable[SongSelectSeams::kSongSelectSongSelectedSlot] = reinterpret_cast<void*>(
            static_cast<void(*)(void*, void*, int32_t, int32_t, void*, bool, bool)>(
                [](void*, void*, int32_t, int32_t, void* step, bool, bool) {
                    ++g_launched;
                    if (step) (*static_cast<std::function<void()>*>(step))();
                }));
        ARK_CHECK(ss_svc.install_on_vtable(ss_vtable.data(), ss_vtable.size()));
        ss_svc.attach_scene(ss_node, ss_root);

        for (const char* sid : {"sayonarahatsukoi", "fairytale", "grievouslady"}) {
            GameStdString gs{};
            const size_t n = std::strlen(sid);
            gs.s.size_shifted = static_cast<uint8_t>(n << 1);
            std::memcpy(gs.s.chars, sid, n + 1);
            song_objs[sid] = gs;
        }
        ss_svc.set_song_lookup_override([this](std::string_view id) -> void* {
            auto it = song_objs.find(std::string(id));
            return (it != song_objs.end()) ? static_cast<void*>(&it->second) : nullptr;
        });
        ss_svc.set_retry_launcher([this](std::string_view, int32_t, int32_t, std::string*) -> bool {
            ++retry_fallback_calls;
            return true;
        });

        TestLuaBindings sb;
        sb.ui = &bridge;
        sb.catalog = &catalog;
        sb.song_select = &ss_svc;
        sb.gameplay = &gctx;
        sb.history = &hist;
        sb.isolator = &isolator;
        sb.registry = &registry;
        sb.hooks = &hook_arb;
        sb.sandbox_mode = ARK_SANDBOX_STANDARD;
        lua = std::make_unique<TestLuaHost>(std::move(sb));
        lua->dispatch_scene_enter("SongSelectScene", ss_root);
    }

    ~SongSelectResultsFixture() {
        bridge.cleanup_scene(ss_node, false);
    }
};

} // namespace

void test_result_destinations_and_retry() {
    using namespace ark::runtime;
    {
        OnlineSyncIsolator window;
        int scene = 0;
        for (uint64_t run = 1; run <= 102; ++run) {
            window.begin_gameplay_session("window", &scene);
            window.bind_result_run(&scene, run, run, 2, 1);
            if (run < 102) window.end_gameplay_session(&scene);
        }
        ARK_CHECK(!window.result_receipt(1) && window.result_receipt(2)->ended);
        ARK_CHECK(window.result_receipt(0)->run_id == 102 && !window.result_receipt(102)->ended);
        ARK_CHECK(!OnlineSyncIsolator{}.result_receipt(102));
    }
    SongSelectResultsFixture fx("ark_run_destinations");
    fx.ss_svc.bind_isolation(&fx.isolator);
    CustomUnlockRule rule;
    rule.id = "progress";
    rule.target_song_id = "fairytale";
    rule.song_id = "custom_locked";
    rule.condition_type = "play_count";
    rule.required_plays = 1;
    ARK_CHECK(fx.catalog.register_unlock_rule(rule));
    alignas(16) std::array<uint8_t, bindings::GameplaySeams::kGameSceneSizeBytes> scene{};
    PlayResultInfo result{};
    result.song_id = "fairytale";
    result.difficulty = 2;
    result.score = 9980000;
    fx.gctx.attach_game_scene(scene.data(), result.song_id, result.difficulty);
    fx.gctx.mark_gameplay_entered(scene.data());
    const auto id = fx.gctx.run_snapshot().run_id;
    fx.isolator.bind_result_profile(id, fx.hist.profile_scope());
    ARK_CHECK(!fx.catalog.evaluate_chart_unlocked("custom_locked", 2));
    int calls = 0;
    ARK_CHECK(fx.ss_svc.add_result_listener("consumer", [&](const PlayResultInfo&) { ++calls; }));
    fx.isolator.mark_session_modified("timeline_rate");
    fx.isolator.set_force_not_saved(false);
    ARK_CHECK(fx.gctx.mark_settled(id));
    fx.ss_svc.notify_play_result(result);
    ARK_CHECK(fx.hist.get_best(result.song_id, 2)->play_count == 1);
    ARK_CHECK(!fx.catalog.evaluate_chart_unlocked("custom_locked", 2));
    fx.isolator.set_network_mode(ARK_NET_MODE_COMMUNITY, {true, "dev", "https://dev.example.org", true, true, true});
    ARK_CHECK(fx.isolator.should_force_result_not_saved(result.song_id));
    fx.ss_svc.notify_play_result(result);
    const auto first = fx.isolator.result_receipt(id);
    ARK_CHECK(calls == 1 && first && first->generated && first->modified && first->first_protection_us);
    ARK_CHECK(first->native == Destination::Blocked && first->history == Destination::Memory &&
              first->best == Destination::Blocked && first->progress == Destination::Blocked &&
              first->official_sync == Destination::Blocked && first->submitted == Destination::Unknown);
    ARK_CHECK(fx.hist.recent_runs().size() == 1);
    fx.gctx.detach_game_scene(scene.data());
    fx.isolator.set_network_mode(ARK_NET_MODE_OFFICIAL);

    // Same scene address and same chart, fresh run. Old confirmation cannot grant a retry.
    fx.gctx.attach_game_scene(scene.data(), result.song_id, result.difficulty);
    fx.gctx.mark_gameplay_entered(scene.data());
    const auto retry = fx.gctx.run_snapshot().run_id;
    ARK_CHECK(retry != id && fx.gctx.mark_settled(retry));
    fx.isolator.bind_result_profile(retry, fx.hist.profile_scope());
    auto wrong = result;
    wrong.difficulty = 1;
    fx.ss_svc.notify_play_result(wrong);
    ARK_CHECK(calls == 1 && !fx.isolator.result_receipt(retry)->generated);
    fx.ss_svc.notify_play_result(result);
    fx.ss_svc.notify_play_result(result);
    const auto clean = fx.isolator.result_receipt(retry);
    ARK_CHECK(calls == 2 && clean && !clean->modified && clean->generated);
    ARK_CHECK(clean->best == Destination::Written && clean->aggregate == Destination::Written &&
              clean->native == Destination::Unknown && clean->submitted == Destination::Unknown);
    ARK_CHECK(clean->progress == Destination::Written && clean->progress_saved == 1);
    ARK_CHECK(fx.catalog.evaluate_chart_unlocked("custom_locked", 2));
    ARK_CHECK(fx.hist.get_best(result.song_id, 2)->play_count == 2);
    const auto file = fx.tmp / "offline_history.dat";
    HistoryService reopen(file.string());
    ARK_CHECK(reopen.get_best(result.song_id, 2)->best_score == result.score && reopen.recent_runs().empty());
    fx.lua->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    fx.lua->set_mod_capabilities("receipt.reader", ARK_CAP_TIMELINE_CONTROL);
    std::string err;
    const auto query = "local prior = assert(ark.game.get_not_saved_state(" + std::to_string(id) +
        R"LUA().receipt)
        assert(prior.modified and prior.ended and prior.history == "memory_only" and prior.best == "blocked")
        local current = assert(ark.game.get_not_saved_state().receipt)
        assert(current.run_id ~= prior.run_id and current.best == "written" and current.submitted == "unknown")
        local state = ark.game.get_not_saved_state
        assert(select("#", state()) == 1 and state(0).receipt.run_id == current.run_id)
        assert(state("old").receipt.run_id == current.run_id and state(1.5).receipt.run_id == current.run_id)
        assert(not state(-1).receipt and not state(math.maxinteger).receipt)
        assert(current.generated and current.aggregate == "written" and current.native == "unknown")
        assert(current.progress == "written" and current.progress_saved == 1 and current.progress_failed == 0)
        assert(math.type(prior.first_protection_us) == "integer" and prior.first_protection_us > 0)
        assert(state(prior.run_id).active_song_id == state().active_song_id)
        prior.best = "written"
        assert(state(prior.run_id).receipt.best == "blocked")
    )LUA";
    const auto snapshot = files::read_text_file(file);
    ARK_CHECK(fx.lua->execute_script("receipt.reader", 0, query, &err));
    ARK_CHECK(calls == 2 && snapshot == files::read_text_file(file) && fx.hist.recent_runs().size() == 2);
    fx.isolator.latch_chart_not_saved("stale_callback");
    ARK_CHECK(!fx.isolator.result_receipt(retry)->modified);
    auto late = *first;
    late.best = Destination::Written;
    fx.isolator.complete_result(late);
    ARK_CHECK(fx.isolator.result_receipt(id)->best == Destination::Blocked &&
              fx.isolator.result_receipt(id)->ended && !fx.isolator.result_receipt(retry)->ended);
    fx.gctx.detach_game_scene(scene.data());
    fx.gctx.attach_game_scene(scene.data(), result.song_id, result.difficulty);
    fx.gctx.mark_gameplay_entered(scene.data());
    const auto switched = fx.gctx.run_snapshot().run_id;
    const auto scope = fx.hist.profile_scope();
    fx.isolator.bind_result_profile(switched, scope);
    const auto bytes = files::read_text_file(file);
    ARK_CHECK(fx.hist.load() && fx.hist.profile_scope() != scope && fx.gctx.mark_settled(switched));
    fx.ss_svc.notify_play_result(result);
    const auto blocked = fx.isolator.result_receipt(switched);
    ARK_CHECK(blocked && blocked->profile_scope == scope && blocked->reason == "profile_changed" &&
              blocked->history == Destination::Blocked && blocked->progress == Destination::Blocked);
    ARK_CHECK(fx.hist.recent_runs().empty() && files::read_text_file(file) == bytes);
    fx.gctx.detach_game_scene(scene.data());

    // Do not infer profile ownership from the file loaded at settlement.
    fx.gctx.attach_game_scene(scene.data(), result.song_id, result.difficulty);
    fx.gctx.mark_gameplay_entered(scene.data());
    const auto unbound = fx.gctx.run_snapshot().run_id;
    ARK_CHECK(fx.gctx.mark_settled(unbound));
    fx.ss_svc.notify_play_result(result);
    const auto unknown = fx.isolator.result_receipt(unbound);
    ARK_CHECK(unknown && unknown->generated && !unknown->profile_scope &&
              unknown->reason == "profile_unknown" && unknown->progress == Destination::Blocked &&
              unknown->history == Destination::Blocked && unknown->best == Destination::Blocked);
    ARK_CHECK(fx.hist.recent_runs().empty() && files::read_text_file(file) == bytes);
    fx.gctx.detach_game_scene(scene.data());

    // Valid progress and a failed aggregate must have independent receipts.
    rule.id = "another";
    rule.song_id = "custom_another_locked";
    ARK_CHECK(fx.catalog.register_unlock_rule(rule));
    ARK_CHECK(data::save_versioned_document(file, "offline_history", 77, core::json::JsonVal{core::json::JsonObject{}}));
    const auto foreign = files::read_text_file(file);
    fx.gctx.attach_game_scene(scene.data(), result.song_id, result.difficulty);
    fx.gctx.mark_gameplay_entered(scene.data());
    const auto partial = fx.gctx.run_snapshot().run_id;
    fx.isolator.bind_result_profile(partial, fx.hist.profile_scope());
    ARK_CHECK(fx.gctx.mark_settled(partial));
    fx.ss_svc.notify_play_result(result);
    fx.ss_svc.notify_play_result(result);
    const auto split = fx.isolator.result_receipt(partial);
    ARK_CHECK(split && split->progress == Destination::Written && split->progress_saved == 1 &&
              split->aggregate == Destination::Failed && split->best == Destination::Failed &&
              split->history == Destination::Memory && fx.hist.recent_runs().size() == 1);
    ARK_CHECK(foreign == files::read_text_file(file) && !HistoryService(file.string()).get_best(result.song_id, 2));
    fx.gctx.detach_game_scene(scene.data());
}

#if defined(_WIN32)
// Only the decision comes from Ark. The native database and writer are synthetic.
static void check_score_store_wal() {
    using namespace ark::runtime;
    files::ScopedTempDir tmp("ark_score_wal");
    const auto path = tmp / "synthetic.db";
    const auto open = [&] {
        sqlite3* db = nullptr;
        if (sqlite3_open16(path.c_str(), &db) != SQLITE_OK) {
            sqlite3_close(db);
            db = nullptr;
        }
        return std::unique_ptr<sqlite3, decltype(&sqlite3_close)>(db, &sqlite3_close);
    };
    auto db = open();
    ARK_CHECK(db);
    const auto sql = [&](const char* stmt) {
        ARK_CHECK(sqlite3_exec(db.get(), stmt, nullptr, nullptr, nullptr) == SQLITE_OK);
    };
    const auto score = [&] {
        sqlite3_stmt* q = nullptr;
        if (sqlite3_prepare_v2(db.get(), "SELECT score + lamp FROM official", -1, &q, nullptr) != SQLITE_OK) return -1;
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query(q, &sqlite3_finalize);
        if (sqlite3_step(q) != SQLITE_ROW) return -1;
        const auto value = sqlite3_column_int(q, 0);
        if (sqlite3_step(q) != SQLITE_DONE) return -1;
        return value;
    };
    sql("PRAGMA journal_mode=WAL; PRAGMA wal_autocheckpoint=0;"
        "CREATE TABLE official(score INTEGER, lamp INTEGER); INSERT INTO official VALUES(10,1);");
    const auto main = files::read_text_file(path);
    const auto log = files::read_text_file(tmp / "synthetic.db-wal");
    ARK_CHECK(!main.empty() && !log.empty() && score() == 11);
    OnlineSyncIsolator iso;
    iso.set_official_song_ids({"official"});
    ARK_CHECK(iso.register_protected_song("custom", true));
    iso.set_native_isolated_scores_hooked_for_test(true);
    const auto attempt = [&](const char* id) {
        ARK_CHECK(iso.block_native_write(id) == iso.intercept_native_save_score(id, 2, 20, 0, 1, 0, 0, 0, 100, 1));
        if (!iso.block_native_write(id))
            sql("UPDATE official SET score=20");
        ARK_CHECK(iso.block_native_write(id) == iso.intercept_native_save_clear_type(id, 2, 2));
        if (!iso.block_native_write(id))
            sql("UPDATE official SET lamp=2");
    };
    for (auto policy : {CustomSongScorePolicy::NotSaved, CustomSongScorePolicy::LocalOnly,
                        CustomSongScorePolicy::IsolatedNative}) {
        iso.set_custom_song_score_policy(policy);
        iso.begin_gameplay_session("custom");
        attempt("custom");
    }
    iso.begin_gameplay_session("official");
    iso.mark_session_modified("replay");
    iso.set_force_not_saved(false);
    attempt("official");
    ARK_CHECK(score() == 11 && sqlite3_total_changes(db.get()) == 1);
    ARK_CHECK(files::read_text_file(path) == main && files::read_text_file(tmp / "synthetic.db-wal") == log);
    db.reset();
    db = open();
    ARK_CHECK(db);
    ARK_CHECK(score() == 11);
    // Positive control proves both statements reach the temporary writer.
    iso.begin_gameplay_session("official");
    attempt("official");
    ARK_CHECK(score() == 22 && sqlite3_total_changes(db.get()) == 2);
}
#endif

void test_history_commit_failures() {
#if defined(_WIN32)
    check_score_store_wal();
#endif
    using namespace ark::runtime;
    files::ScopedTempDir tmp("ark_failed_results");
    const auto target = tmp / "profile.dat";
    ARK_CHECK(data::save_versioned_document(target, "offline_history", 77, core::json::JsonVal{core::json::JsonObject{}}));
    const auto before = files::read_text_file(target);
    HistoryService hist(target.string());
    CompletedRunRecord rec;
    rec.song_id = "score";
    rec.difficulty = 2;
    rec.score = 9800000;
    int changes = 0;
    hist.set_change_callback([&](const HistoryBestRecord* value, std::string_view, int32_t) {
        if (value && hist.get_best(value->song_id, value->difficulty)) ++changes;
    });
    const auto failed = hist.record_run(rec);
    ARK_CHECK(changes == 1 && failed.best_commit == BestCommit::Failed && failed.is_new_best);
    ARK_CHECK(hist.get_best(rec.song_id, 2)->best_score == rec.score && hist.recent_runs().size() == 1);
    ARK_CHECK(before == files::read_text_file(target));
    ARK_CHECK(!HistoryService(target.string()).get_best(rec.song_id, 2));
    HistoryService memory;
    ARK_CHECK(memory.record_run(rec).best_commit == BestCommit::MemoryOnly);
    const auto dir = tmp / "blocked";
    std::filesystem::create_directories(dir / "profile.dat");
    HistoryService disk((dir / "profile.dat").string());
    ARK_CHECK(disk.record_run(rec).best_commit == BestCommit::Failed);
    ARK_CHECK(std::filesystem::is_directory(dir / "profile.dat"));
    ARK_CHECK(std::filesystem::remove(dir / "profile.dat"));
    ARK_CHECK(disk.save() && HistoryService((dir / "profile.dat").string()).get_best(rec.song_id, 2)->play_count == 1);
}

void test_offline_history_grades_and_persistence() {
    using namespace ark::runtime;
    files::ScopedTempDir tmp("ark_hist_test");
    const std::string hist_file = (tmp / "offline_history.dat").string();
    seed_sample_history(hist_file);

    HistoryService hist(hist_file);
    const auto prof = hist.profile();
    ARK_CHECK(prof.display_name == "ArcTester" && prof.selected_partner_id == 42);
    ARK_CHECK(prof.total_plays == 2 && prof.total_clears == 2 &&
              prof.total_full_recalls == 2 && prof.total_pure_memories == 1 &&
              prof.unique_charts_played == 2);
    auto b1 = hist.get_best("sayonarahatsukoi", 2);
    ARK_CHECK(b1.has_value() && b1->best_score == 9920500 && b1->best_lamp == ClearLamp::PureMemory);
}

void test_pack_song_select_view_model_and_overrides() {
    SongSelectResultsFixture fx("ark_ss_vm");
    ARK_CHECK(fx.registry.has("service", "ark:history"));
    ARK_CHECK(fx.registry.has("service", "ark:profile"));
    ARK_CHECK(fx.registry.has("service", "ark:results"));
    ARK_CHECK(fx.hook_arb.describe_point("ark:pack_select.presentation").has_value());
    ARK_CHECK(fx.hook_arb.describe_point("ark:play.intro_cutscene").has_value());
    ARK_CHECK(fx.hook_arb.describe_point("ark:results.before_show").has_value());

    std::string err;
    ARK_CHECK(fx.lua->execute_script("mod_denied", 0, R"LUA(
        local s = ark.song_select
        local before = s.get_selection()
        assert(not s.select_pack("base") and not s.set_partner(100))
        assert(not s.set_filter({query = "forbidden"}) and not s.set_sort("artist"))
        assert(not s.set_display_override("fairytale", {title = "forbidden"}))
        assert(s.get_selection().pack_id == before.pack_id and s.get_partner() == before.partner_id)
    )LUA", &err));
    fx.lua->set_mod_capabilities("mod_m25_ui", ARK_CAP_SONG_SELECT | ARK_CAP_TIMELINE_CONTROL);
    const bool ui_ok = fx.lua->execute_script("mod_m25_ui", 20, R"LUA(
        assert(ark.song_select.is_pack_list_visible() == true)
        local function check_pack_counts()
            local packs = ark.song_select.get_visible_packs()
            assert(#packs == 2)
            for _, pack in ipairs(packs) do
                local rows = ark.song_select.get_visible_songs(pack.id, 2)
                assert(pack.visible_song_count == #rows)
                assert(pack.cleared_song_count == (pack.id == "base" and #rows or 0))
            end
        end
        check_pack_counts()
        assert(ark.song_select.select_pack("base") == true)
        assert(ark.song_select.get_selection().pack_id == "base")
        assert(ark.song_select.get_partner() == 42)
        local s = ark.song_select
        assert(not s.set_partner(4294967296 + 1) and s.get_partner() == 42)
        assert(not s.select_song("fairytale", 4294967296 + 2))
        assert(not s.set_difficulty(-4294967296))
        assert(#s.get_visible_songs("base", 4294967296 + 2) == 0)
        local ok, why = ark.play.launch("fairytale", 4294967296 + 2)
        assert(ok == false and type(why) == "string")
        assert(ark.profile.get().display_name == "ArcTester")

        ark.song_select.set_sort("score", false)
        local songs = ark.song_select.get_visible_songs("base", 2)
        assert(#songs == 2)
        assert(songs[1].id == "sayonarahatsukoi" and songs[1].best_score == 9920500 and songs[1].best_lamp == "pure_memory")
        assert(songs[2].id == "fairytale" and songs[2].best_score == 9350000 and songs[2].best_lamp == "full_recall")

        ark.song_select.set_filter({ side = 4294967297, difficulty = "2", max_rating = 9.5 })
        local filter = ark.song_select.get_filter()
        assert(filter.side == -1 and filter.difficulty == -1 and filter.max_rating == 99)
        ark.song_select.set_filter({ uncleared_only = true })
        local un = ark.song_select.get_visible_songs("*", 2)
        assert(#un == 1 and un[1].id == "grievouslady")
        check_pack_counts()
        ark.song_select.clear_filter()

        ark.song_select.set_display_override("fairytale", { title = "Fairytale (Remastered)", jacket = "custom/ft.jpg" })
        local all_s = ark.song_select.get_visible_songs("base", 2)
        local found_ov = false
        for _, s in ipairs(all_s) do
            if s.id == "fairytale" and s.display_title == "Fairytale (Remastered)" and s.display_jacket == "custom/ft.jpg" then
                found_ov = true
            end
        end
        assert(found_ov)

        ark.song_select.select_song("sayonarahatsukoi", 2, false)
        local cl = ark.hooks.claim_replace("ark:pack_select.presentation", function() return true end, { reason = "movie_wall" })
        assert(cl.ok == true)
        ark.song_select.set_pack_list_visible(false)
        assert(ark.song_select.is_pack_list_visible() == false)
        assert(ark.hooks.release(cl.handle) == true)
        assert(ark.song_select.is_pack_list_visible() == true)

        local lok, lerr = ark.play.launch("sayonarahatsukoi", 2, { aff_override = "AudioOffset:0\\n-\\ntiming(0,180.00,4.00);\\n" })
        assert(not lok and tostring(lerr):find("ARK_SANDBOX_OFFLINE") ~= nil)
    )LUA", &err);
    ARK_CHECK(ui_ok);
    ARK_CHECK(fx.ss_svc.set_presentation_text("title", "Custom Card Title"));
    ARK_CHECK(fx.ss_svc.set_presentation_text("artist", "Custom Card Artist"));
    ARK_CHECK(fx.ss_svc.set_presentation_jacket("custom/jacket.jpg"));
    ARK_CHECK(fx.title_lbl->text == "Custom Card Title" &&
              fx.artist_lbl->text == "Custom Card Artist" &&
              fx.jacket_spr->texture == "custom/jacket.jpg" &&
              fx.pack_layer->visible == true);

    fx.lua->remove_callbacks_for_mod("mod_m25_ui");
    ARK_CHECK(!fx.ss_svc.get_display_override("fairytale").has_value());
}

void test_rejected_launch_preserves_selection_and_history() {
    using namespace ark::runtime;
    SongSelectResultsFixture fx("ark_reject_launch");
    auto& songs = fx.ss_svc;
    ARK_CHECK(songs.select_song("sayonarahatsukoi", 0, false));
    const auto version = fx.hist.partner_selection().version;
    int changes = 0;
    songs.add_selection_listener("observer", [&](const SongSelectionState&) { ++changes; });
    PlayLaunchOptions opts;
    opts.partner_id = 7;
    std::string err;
    const auto expect_rejected = [&](std::string_view id) {
        err.clear();
        ARK_EXPECT(!songs.launch_song_with_options(id, 2, opts, &err));
        const auto current = songs.current_selection();
        ARK_EXPECT(current.song_id == "sayonarahatsukoi" && current.difficulty == 0);
        ARK_EXPECT(current.partner_id == 42 && fx.hist.selected_partner() == 42 && changes == 0);
        ARK_EXPECT(fx.hist.partner_selection().version == version);
        ARK_EXPECT(songs.last_launched_session().song_id.empty());
        ARK_EXPECT(!fx.gctx.has_pending_sandbox() && SongSelectResultsFixture::g_launched == 0);
    };

    CustomUnlockRule rule;
    rule.id = "locked";
    rule.song_id = "custom_locked";
    rule.hint = "Complete a challenge";
    ARK_CHECK(fx.catalog.register_unlock_rule(rule));
    expect_rejected(rule.song_id);
    ARK_CHECK(err == rule.hint);

    bool vetoed = false;
    songs.add_before_launch_listener("veto", [&](const PlayLaunchRequest& candidate) {
        vetoed = true;
        ARK_EXPECT(candidate.partner_id == 7 && candidate.difficulty == 2);
        ARK_EXPECT(songs.get_partner() == 42 && fx.hist.selected_partner() == 42 && changes == 0);
        return false;
    });
    expect_rejected("fairytale");
    ARK_CHECK(vetoed);
    songs.unregister_mod("veto");

    opts.scroll_speed = 5.0f;
    expect_rejected("fairytale");
    ARK_CHECK(err.find("ARK_SANDBOX_OFFLINE") != std::string::npos);
    fx.gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    expect_rejected("missing_song");

    songs.detach_scene(fx.ss_node);
    songs.set_retry_launcher([&](std::string_view, int32_t, int32_t, std::string* error) {
        ++fx.retry_fallback_calls;
        ARK_EXPECT(fx.hist.selected_partner() == 42 && changes == 0);
        ARK_EXPECT(songs.last_launched_session().song_id.empty());
        if (error) *error = "Launcher refused";
        return false;
    });
    expect_rejected("fairytale");
    ARK_CHECK(fx.retry_fallback_calls == 1 && err == "Launcher refused");
    ARK_CHECK(!songs.retry_last_song() && fx.retry_fallback_calls == 1);
    HistoryService reloaded((fx.tmp / "offline_history.dat").string());
    ARK_CHECK(reloaded.selected_partner() == 42);
}

void test_launch_revalidates_after_callbacks() {
    using namespace ark::runtime;
    SongSelectResultsFixture fx("ark_launch_revalidate");
    auto& songs = fx.ss_svc;
    PlayLaunchOptions opts;
    opts.partner_id = 7;
    const auto expect_stale = [&](auto change) {
        bool called = false;
        songs.add_before_launch_listener("editor", [&](const PlayLaunchRequest&) {
            called = true;
            change();
            return true;
        });
        ARK_EXPECT(!songs.launch_song_with_options("fairytale", 2, opts));
        songs.unregister_mod("editor");
        ARK_EXPECT(called && SongSelectResultsFixture::g_launched == 0 && fx.retry_fallback_calls == 0);
        ARK_EXPECT(songs.last_launched_session().song_id.empty() && fx.hist.selected_partner() != 7);
    };
    expect_stale([&] { ARK_EXPECT(songs.select_song("sayonarahatsukoi", 0, false)); });
    ARK_CHECK(songs.current_selection().song_id == "sayonarahatsukoi");
    expect_stale([&] { ARK_EXPECT(songs.set_difficulty(3)); });
    ARK_CHECK(songs.current_selection().difficulty == 3);
    expect_stale([&] { ARK_EXPECT(songs.set_partner(18)); });
    ARK_CHECK(fx.hist.selected_partner() == 18);
    expect_stale([&] {
        songs.detach_scene(fx.ss_node);
        songs.attach_scene(fx.ss_node, fx.ss_root);
    });
    expect_stale([&] { songs.cancel_pending_launch(SongSelectService::LaunchInterruption::Navigation); });
    expect_stale([&] { songs.invalidate_song_cache({"fairytale"}); });

    // Direct profile writes bypass the song selection command, including an ABA change.
    expect_stale([&] {
        std::string err;
        ARK_EXPECT(fx.lua->execute_script("profile", 0,
            "assert(ark.profile.set_partner(19)) assert(ark.profile.set_partner(18))", &err));
    });
    ARK_CHECK(songs.get_partner() == 18);

    // Lookup can call back into the service after the initial gate checks.
    songs.set_song_lookup_override([&](std::string_view) -> void* {
        ARK_EXPECT(songs.set_difficulty(4));
        return &fx.song_objs.at("fairytale");
    });
    ARK_CHECK(!songs.launch_song_with_options("fairytale", 2, opts));
    ARK_CHECK(songs.current_selection().difficulty == 4 && SongSelectResultsFixture::g_launched == 0);
}

void test_launch_preserves_newer_user_writes() {
    using namespace ark::runtime;
    SongSelectResultsFixture fx("ark_launch_reentrant");
    auto& songs = fx.ss_svc;
    PlayLaunchOptions opts;
    opts.partner_id = 7;
    for (bool accept : {false, true}) {
        songs.detach_scene(fx.ss_node);
        songs.set_retry_launcher([&, accept](std::string_view, int32_t, int32_t, std::string*) {
            ++fx.retry_fallback_calls;
            songs.attach_scene(fx.ss_node, fx.ss_root);
            ARK_EXPECT(songs.select_song("sayonarahatsukoi", 0, false));
            ARK_EXPECT(songs.set_partner(accept ? 12 : 11));
            return accept;
        });
        ARK_CHECK(songs.launch_song_with_options("fairytale", 2, opts) == accept);
        const auto current = songs.current_selection();
        ARK_CHECK(current.song_id == "sayonarahatsukoi" && current.difficulty == 0);
        ARK_CHECK(current.partner_id == (accept ? 12 : 11));
    }
    ARK_CHECK(fx.retry_fallback_calls == 2);

    // Re-selecting the same partner is also a user decision.
    songs.detach_scene(fx.ss_node);
    songs.set_retry_launcher([&](std::string_view, int32_t, int32_t, std::string*) {
        std::string err;
        ARK_EXPECT(fx.lua->execute_script("profile", 0, "assert(ark.profile.set_partner(12))", &err));
        return true;
    });
    ARK_CHECK(songs.launch_song_with_options("grievouslady", 2, opts));
    ARK_CHECK(fx.hist.selected_partner() == 12);
}

void test_launch_cancellation_and_synchronous_entry() {
    using namespace ark::runtime;
    using Interruption = SongSelectService::LaunchInterruption;
    alignas(16) std::array<uint8_t, bindings::GameplaySeams::kGameSceneSizeBytes> scene{};
    SongSelectResultsFixture fx("ark_launch_interruption");
    auto& songs = fx.ss_svc;
    auto& game = fx.gctx;
    game.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    PlayLaunchOptions opts;
    opts.title = "Offline";
    opts.partner_id = 7;
    opts.game_mode = 1;
    const auto request = [&] { return songs.launch_song_with_options("fairytale", 2, opts); };
    ARK_CHECK(request() && !request() && game.has_pending_sandbox());
    ARK_CHECK(SongSelectResultsFixture::g_launched == 1 && !songs.retry_last_song());
    ARK_CHECK(songs.set_difficulty(0) && !game.has_pending_sandbox());
    ARK_CHECK(fx.hist.selected_partner() == 42 && !songs.retry_last_song());
    ARK_CHECK(request());
    songs.invalidate_song_cache({"fairytale"});
    ARK_CHECK(!game.has_pending_sandbox());
    ARK_CHECK(request());
    songs.cancel_pending_launch(Interruption::OfflineRevoked);
    ARK_CHECK(!game.has_pending_sandbox());

    // Do not reinstate an interrupted request when the synchronous launcher returns.
    songs.detach_scene(fx.ss_node);
    ARK_CHECK(songs.set_partner(13));
    songs.set_retry_launcher([&](std::string_view, int32_t, int32_t, std::string*) {
        ARK_EXPECT(game.has_pending_sandbox() && !songs.launch_song("grievouslady", 2));
        songs.cancel_pending_launch(Interruption::Navigation);
        return true;
    });
    ARK_CHECK(request() && !game.has_pending_sandbox() && songs.get_partner() == 13);
    ARK_CHECK(songs.last_launched_session().song_id == "fairytale" && !songs.retry_last_song());

    // A revoked reservation also invalidates a synchronous acceptance.
    songs.set_retry_launcher([&](std::string_view, int32_t, int32_t, std::string*) {
        game.set_sandbox_mode(ARK_SANDBOX_STANDARD);
        songs.cancel_pending_launch(Interruption::OfflineRevoked);
        game.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        return true;
    });
    ARK_CHECK(request() && !game.has_pending_sandbox() && songs.get_partner() == 13);

    // A delayed failure must not remove an independently owned replacement.
    uint64_t replacement = 0;
    songs.set_retry_launcher([&](std::string_view, int32_t, int32_t, std::string*) {
        game.set_sandbox_mode(ARK_SANDBOX_STANDARD);
        game.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        replacement = game.stage_launch_options(SandboxLaunchOptions{});
        return false;
    });
    ARK_CHECK(!request() && replacement && game.has_pending_sandbox() && songs.get_partner() == 13);
    game.cancel_launch_options(replacement);

    // The previous scene leaves during submission. The new entry can be observed
    // synchronously, but cannot be confirmed until the launcher accepts it.
    game.attach_game_scene(scene.data(), "outgoing", 0);
    songs.set_retry_launcher([&](std::string_view id, int32_t diff, int32_t, std::string*) {
        game.detach_game_scene(scene.data());
        songs.cancel_pending_launch(Interruption::GameExit);
        ARK_EXPECT(game.has_pending_sandbox());
        game.attach_game_scene(scene.data(), id, diff);
        game.mark_gameplay_entered(scene.data());
        songs.observe_gameplay_entry(scene.data());
        ARK_EXPECT(songs.confirmed_song_for_current_scene().first.empty());
        return true;
    });
    ARK_CHECK(request() && songs.get_partner() == 7);
    ARK_CHECK(songs.confirmed_song_for_current_scene().first == "fairytale");
    ARK_CHECK(songs.set_partner(19));
    PlayResultInfo result{};
    result.song_id = "fairytale";
    result.difficulty = 2;
    songs.notify_play_result(result);
    const auto run = songs.last_completed_run();
    ARK_CHECK(run && run->partner_id == 7 && run->game_mode == 1 && songs.get_partner() == 19);
    game.detach_game_scene(scene.data());
}

void test_launch_request_attribution_and_reentry() {
    using namespace ark::runtime;
    using Phase = RequestPhase;
    bool detached = false;
    alignas(16) std::array<uint8_t, bindings::GameplaySeams::kGameSceneSizeBytes> scene{};
    SongSelectResultsFixture fx("ark_launch_source");
    auto& songs = fx.ss_svc;
    auto& queue = fx.dispatcher;
    const auto request = [&] { return queue.find_request(songs.last_launch_request_id()); };
    bool worker_accepted = true;
    const auto partner = songs.get_partner();
    int observed_partner = -1;
    std::thread worker([&] {
        worker_accepted = songs.launch_song("fairytale", 2) ||
                          songs.select_song("fairytale", 2, false) || songs.set_difficulty(3) ||
                          songs.set_partner(7) || songs.select_pack("base") ||
                          songs.set_native_ui_visible(false) || songs.set_filter({}) ||
                          songs.set_sort(SongSortKey::Title, true);
        songs.poll_live_selection();
        observed_partner = songs.current_selection().partner_id;
    });
    worker.join();
    ARK_CHECK(!worker_accepted && !request() && SongSelectResultsFixture::g_launched == 0);
    ARK_CHECK(observed_partner == partner && songs.get_partner() == partner && !queue.pending_count());

    // Callback-driven changes are real commands. Each fact waits until the
    // outer audience has received its original snapshot.
    std::vector<int> seen;
    // The final capture may call back into the service during unregistration.
    auto capture = std::shared_ptr<void>(nullptr, [&](void*) { detached = songs.is_scene_active(); });
    ARK_CHECK(songs.add_selection_listener("observer", [capture = std::move(capture)](const auto&) {
        (void)capture;
    }));
    songs.add_selection_listener("observer", [&](const SongSelectionState& selection) {
        seen.push_back(selection.partner_id);
        if (selection.partner_id == 8) {
            ARK_EXPECT(songs.set_partner(9) && songs.set_partner(10));
        }
    });
    ARK_CHECK(songs.set_partner(8) && seen == std::vector<int>{8});
    queue.drain();
    ARK_CHECK((seen == std::vector<int>{8, 9, 10}));
    songs.unregister_mod("observer");
    ARK_CHECK(detached);

    songs.add_before_launch_listener("cancel", [&](const PlayLaunchRequest&) {
        auto current = request();
        ARK_EXPECT(current.phase() == Phase::Preparing && current.cancel() == RequestCancel::Cancelled);
        return true;
    });
    ARK_CHECK(!songs.launch_song("fairytale", 2) && request().phase() == Phase::Cancelled);
    ARK_CHECK(SongSelectResultsFixture::g_launched == 0);
    songs.unregister_mod("cancel");

    core::ModManifest manifest;
    manifest.id = "test.launch";
    manifest.capabilities = ARK_CAP_SONG_SELECT;
    auto old = core::issue_owner(manifest, core::Backend::Lua);
    auto fresh = core::issue_owner(manifest, core::Backend::Lua);
    AsyncRequest first;
    int deliveries = 0;
    {
        core::OwnerScope scope(old);
        ARK_CHECK(songs.launch_song("fairytale", 2));
        first = request();
        ARK_CHECK(first && first.phase() == Phase::AwaitingConfirmation);
        ARK_CHECK(first.cancel() == RequestCancel::TooLate);
        ARK_CHECK(first.subscribe([&](const RequestReceipt&) { ++deliveries; }));
    }
    old->revoke();
    {
        core::OwnerScope scope(fresh);
        ARK_CHECK(!queue.find_request(first.id()) && !request());
        ARK_CHECK(!songs.launch_song("fairytale", 2) && request().phase() == Phase::Failed);
        ARK_CHECK(SongSelectResultsFixture::g_launched == 1);
        ARK_CHECK(songs.set_difficulty(0) && first.phase() == Phase::Unconfirmed);
        // A second explicit submission is allowed. Late entry of the first
        // same-chart request must never become proof for the replacement.
        ARK_CHECK(songs.launch_song("fairytale", 2));
        auto second = request();
        ARK_CHECK(second && second.id() != first.id());
        ARK_CHECK(second.subscribe([&](const RequestReceipt& result) {
            ARK_EXPECT(core::current_owner() == fresh && result.phase == Phase::Unconfirmed);
            ++deliveries;
        }));
        fx.gctx.attach_game_scene(scene.data(), "fairytale", 2);
        fx.gctx.mark_gameplay_entered(scene.data());
        songs.observe_gameplay_entry(scene.data());
        songs.observe_gameplay_entry(scene.data());
        ARK_CHECK(second.phase() == Phase::Unconfirmed && second.receipt() &&
                  second.receipt()->error == "ambiguous_source");
        ARK_CHECK(!songs.retry_last_song() && deliveries == 0);
        fx.gctx.detach_game_scene(scene.data());
    }
    queue.drain();
    ARK_CHECK(deliveries == 1 && SongSelectResultsFixture::g_launched == 2);
    ARK_CHECK(songs.launch_song("fairytale", 2));
    auto accepted = request();
    const auto waiting = songs.session_snapshot();
    ARK_CHECK(waiting.pending && waiting.pending->request_id == accepted.id() && !waiting.attributed());
    fx.gctx.attach_game_scene(scene.data(), "fairytale", 2);
    fx.gctx.mark_gameplay_entered(scene.data());
    songs.observe_gameplay_entry(scene.data());
    ARK_CHECK(accepted.phase() == Phase::Succeeded && accepted.receipt());
    const auto* entry = std::any_cast<LaunchEntry>(&accepted.receipt()->result);
    ARK_CHECK(entry && entry->scene_generation == fx.gctx.scene_generation() &&
              entry->song_id == "fairytale" && entry->difficulty == 2);
    const auto confirmed = songs.session_snapshot();
    ARK_CHECK(confirmed.attributed() && !confirmed.pending && confirmed.game.run_id == entry->run_id);
    ARK_CHECK(accepted.release() && !request());
    fx.gctx.detach_game_scene(scene.data());
    const auto exited = songs.session_snapshot();
    ARK_CHECK(!exited.attributed() && exited.confirmed && exited.game.phase == RunPhase::Exited);
    ARK_CHECK(songs.retry_last_song() && request().id() != accepted.id());
    songs.cancel_pending_launch(SongSelectService::LaunchInterruption::Navigation);
    const auto prior = songs.current_selection();
    songs.invalidate_song_cache({"fairytale"});
    const auto fresh_selection = songs.current_selection();
    ARK_CHECK(fresh_selection.asset_revision > prior.asset_revision &&
              fresh_selection.selection_seq > prior.selection_seq);
    std::atomic<bool> stop{false}, consistent{true};
    std::atomic<unsigned> samples{0};
    std::thread reader([&] {
        uint64_t generation = 0;
        while (!stop.load()) {
            const auto view = songs.session_snapshot();
            if (view.game.game_generation < generation || view.attributed() ||
                (view.game.entered() && view.game.chart.song_id != "fairytale")) consistent = false;
            generation = view.game.game_generation;
            ++samples;
        }
    });
    for (int i = 0; i < 256; ++i) {
        fx.gctx.attach_game_scene(scene.data(), "fairytale", 2);
        fx.gctx.mark_gameplay_entered(scene.data());
        if (!i) while (!samples.load()) std::this_thread::yield();
        fx.gctx.detach_game_scene(scene.data());
    }
    stop = true;
    reader.join();
    ARK_CHECK(consistent && samples > 0);
}

void test_launch_and_blank_carrier_do_not_share_entry() {
    using namespace ark::runtime;
    SongSelectResultsFixture fx("ark_launch_carrier");
    auto& songs = fx.ss_svc;
    auto& game = fx.gctx;
    game.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    game.set_sandbox_launcher([&](const SandboxLaunchOptions& opts, std::string* error) {
        return songs.launch_sandbox(opts, error);
    });
    SandboxLaunchOptions opts;
    opts.song_id = "fairytale";
    opts.difficulty = 2;
    ARK_CHECK(songs.launch_song(opts.song_id, 2));
    std::string error;
    ARK_CHECK(!game.spawn_sandbox(opts, &error) && !game.has_pending_sandbox());
    ARK_CHECK(error.find("already in progress") != std::string::npos);
    ARK_CHECK(songs.set_difficulty(0));
    const auto carrier = game.stage_launch_options(opts);
    ARK_CHECK(carrier && !songs.launch_song(opts.song_id, 2));
    ARK_CHECK(game.has_pending_sandbox() && !songs.retry_last_song());
    game.cancel_launch_options(carrier);

    opts.blank = false;
    opts.scroll_speed = 6.5f;
    songs.add_before_launch_listener("veto", [&](const PlayLaunchRequest& request) {
        ARK_EXPECT(!game.has_pending_sandbox() && request.scroll_speed == 6.5f);
        return false;
    });
    ARK_CHECK(!game.spawn_sandbox(opts) && !game.has_pending_sandbox());
    songs.unregister_mod("veto");
    ARK_CHECK(game.spawn_sandbox(opts) && game.has_pending_sandbox());
    ARK_CHECK(songs.last_launched_session().scroll_speed == 6.5f);
    songs.cancel_pending_launch(SongSelectService::LaunchInterruption::Navigation);
    ARK_CHECK(!game.has_pending_sandbox());
}

void test_native_launch_preview_and_confirmed_retry() {
    using namespace ark::runtime;
    SongSelectResultsFixture fx("ark_launch_retry");
    auto& songs = fx.ss_svc;
    using Selected = void (*)(void*, void*, int32_t, int32_t, void*, bool, bool);
    const auto selected = reinterpret_cast<Selected>(
        fx.ss_vtable[bindings::SongSelectSeams::kSongSelectSongSelectedSlot]);
    const auto select = reinterpret_cast<void (*)(void*, void*, int32_t, bool)>(
        fx.ss_vtable[bindings::SongSelectSeams::kSongSelectSelectSongSlot]);
    auto* song = &fx.song_objs.at("sayonarahatsukoi");
    std::function<void()> repeat_selection = [&] { select(fx.ss_node, song, 0, false); };
    selected(fx.ss_node, song, 0, 1, &repeat_selection, true, false);
    const auto accepted = songs.last_launched_session();
    ARK_CHECK(!accepted.programmatic && accepted.song_id == "sayonarahatsukoi");
    ARK_CHECK(!songs.retry_last_song());
    selected(fx.ss_node, &fx.song_objs.at("fairytale"), 2, 0, nullptr, false, false);
    ARK_CHECK(SongSelectResultsFixture::g_launched == 2);
    ARK_CHECK(songs.last_launched_session().song_id == accepted.song_id);

    PlayResultInfo result{};
    result.song_id = accepted.song_id;
    result.difficulty = 0;
    result.partner_id = 0;  // The native partner can differ from the selected profile.
    alignas(16) std::array<uint8_t, bindings::GameplaySeams::kGameSceneSizeBytes> scene{};
    fx.gctx.attach_game_scene(scene.data(), result.song_id, result.difficulty);
    fx.gctx.mark_gameplay_entered(scene.data());
    songs.observe_gameplay_entry(scene.data());
    songs.notify_play_result(result);
    const auto run = songs.last_completed_run();
    ARK_CHECK(run && run->partner_id == 0 && accepted.partner_id == 42 && songs.get_partner() == 42);
    fx.gctx.detach_game_scene(scene.data());
    ARK_CHECK(songs.launch_song("grievouslady", 2));
    songs.detach_scene(fx.ss_node);
    songs.set_retry_launcher([&](std::string_view id, int32_t diff, int32_t mode, std::string*) {
        ++fx.retry_fallback_calls;
        return id == "sayonarahatsukoi" && diff == 0 && mode == 1;
    });
    ARK_CHECK(!songs.launch_song("fairytale", 2));
    ARK_CHECK(songs.last_launched_session().song_id == "grievouslady");
    ARK_CHECK(songs.retry_last_song() && fx.retry_fallback_calls == 2);
    ARK_CHECK(songs.last_launched_session().song_id == "sayonarahatsukoi");
}

void test_result_scene_layout_dispatch() {
    using namespace ark::bindings;
    using namespace ark::runtime;
    // Exercise the real iOS profile. A dummy unverified layout skips the read
    // entirely and would hide the crash at the first Course result.
    DummyBinaryImage image("e0598f23b9ad36739b2f86feeeea682a", "Arc-mobile");
    const auto loaded = core::BindingProfileLoader::load_for_target(
        "ios-arm64", "arm64", image.build_id(), {}, nullptr, &arcaea_embedded_profile_source());
    ARK_CHECK(loaded.exact_build_match && loaded.profile);
    image.set_binding_profile(loaded.profile);
    const auto b = ResolvedBindings::from_image(image);
    ARK_CHECK(b && b->verified_layout);
    const auto& layout = b->online_isolation;
    core::RttiResolver resolver(image);
    WritableVTableHookBackend hooks;
    core::NativeHookRegistry registry(&image, &hooks);
    std::vector<void*> table(b->song_select.expected_slots, reinterpret_cast<void*>(+[]() {}));
    SongSelectService service(image, resolver, registry);
    ARK_CHECK(service.install_on_vtable(table.data(), table.size()));

    PlayResultInfo settled{};
    settled.song_id = "settled";
    settled.score = 9123456;
    service.notify_play_result(settled);
    alignas(16) std::array<uint8_t, 1024> scene{};
    alignas(16) std::array<uint8_t, 128> holder{};
    alignas(16) std::array<uint8_t, 256> data{};
    using bindings::detail::write_mem;
    write_mem<void*>(scene.data(), layout.result_scene_holder_offset, holder.data());
    write_mem<void*>(holder.data(), layout.result_holder_data_offset, data.data());
    write_mem(data.data(), layout.result_data_song_id_offset, GameStdString::make_borrowed("normal"));
    write_mem<int32_t>(data.data(), ResultDataView::kScoreOffset, 9987654);
    write_mem<int32_t>(data.data(), ResultDataView::kDifficultyOffset, 3);
    write_mem<int32_t>(data.data(), ResultDataView::kHpOffset, 100);
    write_mem<int32_t>(data.data(), ResultDataView::kMaxPureOffset, 400);

    RuntimeSceneEvent ev{"NormalGameResultScene", scene.data(), 101};
    ev.generation = 1;
    service.attach_results_scene(ev);
    const auto normal = service.last_completed_run();
    ARK_CHECK(normal && normal->song_id == "normal" && normal->score == 9987654);
    ARK_CHECK(normal->difficulty == 3 && normal->clear_lamp == ClearLamp::PureMemory);

    // The same bytes are a convincing but unrelated record in all other
    // layouts. Even a perfectly readable pointer chain must be ignored.
    for (auto name : {"CourseGameResultScene", "WorldGameResultScene", "ParallelGameResultScene",
                      "BeyondGameResultScene", "BreachedGameResultScene", "LinkPlayGameResultScene",
                      "ParallelLinkPlayGameResultScene"}) {
        ev.name = name;
        ev.root++;
        ev.generation++;
        service.attach_results_scene(ev);
        service.detach_results_scene(scene.data(), ev.generation - 1);
        ARK_CHECK(service.is_results_active() && service.results_root_handle() == ev.root);
        const auto run = service.last_completed_run();
        ARK_CHECK(run && run->song_id == settled.song_id && run->score == settled.score);
    }

    // Invalid pointer values from a mismatched layout must never reach libc++.
    write_mem<void*>(holder.data(), layout.result_holder_data_offset, reinterpret_cast<void*>(0x2de));
    for (auto name : {"CourseGameResultScene", "NormalGameResultScene"}) {
        ev.name = name;
        ev.generation++;
        service.attach_results_scene(ev);
        const auto run = service.last_completed_run();
        ARK_CHECK(run && run->song_id == settled.song_id);
    }
    write_mem<void*>(scene.data(), layout.result_scene_holder_offset, nullptr);
    service.attach_results_scene(ev);
    const auto missing = service.last_completed_run();
    ARK_CHECK(missing && missing->song_id == settled.song_id);
    service.detach_results_scene(scene.data(), ev.generation);
    ARK_CHECK(!service.is_results_active());
}

void test_offline_play_launch_cutscene_and_independent_results() {
    using namespace ark::core;
    using namespace ark::bindings;
    using namespace ark::runtime;
    using G = GameplaySeams;

    SongSelectResultsFixture fx("ark_ss_results");
    fx.gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    fx.lua->set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    std::string err;
    fx.lua->set_mod_capabilities("mod_m25_play", ARK_CAP_SONG_SELECT | ARK_CAP_TIMELINE_CONTROL);
    ARK_CHECK(fx.lua->execute_script("mod_m25_play", 25, R"LUA(
        _G.cutscene_seen = nil
        _G.results_hook_seen = nil
        ark.play.on_intro_cutscene(function(ctx)
            _G.cutscene_seen = ctx.layer .. ":" .. ctx.song_id
            return false
        end)
        ark.hooks.modify("ark:results.before_show", function(ctx)
            _G.results_hook_seen = ctx.run.song_id .. ":" .. ctx.run.grade .. ":" .. ctx.run.clear_lamp
            ctx.return_route = "CustomWall"
            return ctx
        end, 10)

        local ok, lerr = ark.play.launch("grievouslady", 2, {
            game_mode = 0, partner_id = 7, scroll_speed = 5.5,
            aff_override = "AudioOffset:0\\n-\\ntiming(0,210.00,4.00);\\n(1000,1);\\n",
            side = 1, title = "Grievous Offline"
        })
        assert(ok, tostring(lerr))
        local sess = ark.play.get_last_session()
        assert(sess.song_id == "grievouslady" and sess.partner_id == 7 and sess.has_aff_override == true)
        assert(math.abs(sess.scroll_speed - 5.5) < 0.01)
    )LUA", &err));
    ARK_CHECK(SongSelectResultsFixture::g_launched == 1);
    ARK_CHECK(fx.gctx.has_pending_sandbox() && fx.hist.selected_partner() == 42);

    MockNode* intro_node = fx.ops_raw->alloc_node("HiddenSongIntroLayer");
    const ArkNodeHandle intro_root = fx.bridge.register_scene_root(intro_node, "HiddenSongIntroLayer");
    ARK_CHECK(fx.ss_svc.notify_intro_cutscene("HiddenSongIntroLayer", intro_root) == true);
    ARK_CHECK(intro_node->visible == false);

    fx.ss_svc.detach_scene(fx.ss_node);
    fx.lua->dispatch_scene_exit("SongSelectScene", fx.ss_root);

    alignas(16) std::array<uint8_t, G::kGameSceneSizeBytes> gs_buf{};
    const ArkNodeHandle gs_root = fx.bridge.register_scene_root(gs_buf.data(), "GameScene");
    fx.gctx.attach_game_scene(gs_buf.data(), "grievouslady", 2);
    fx.gctx.mark_gameplay_entered(gs_buf.data());
    fx.ss_svc.observe_gameplay_entry(gs_buf.data());
    ARK_CHECK(fx.hist.selected_partner() == 7);
    fx.lua->dispatch_scene_enter("GameScene", gs_root);

    PlayResultInfo res{};
    res.song_id = "grievouslady";
    res.difficulty = 2;
    res.score = 9845000;
    res.hp = 92.5f;
    res.combo = 1234;
    res.max_pure = 1100;
    res.pure = 120;
    res.far = 14;
    res.cleared = true;
    fx.ss_svc.notify_play_result(res, 0);

    fx.lua->dispatch_scene_exit("GameScene", gs_root);
    fx.gctx.detach_game_scene(gs_buf.data());
    fx.bridge.cleanup_scene(gs_buf.data(), false);

    MockNode* res_node = fx.ops_raw->alloc_node("NormalGameResultScene");
    const ArkNodeHandle res_root = fx.bridge.register_scene_root(res_node, "NormalGameResultScene");
    fx.ss_svc.attach_results_scene({"NormalGameResultScene", res_node, res_root});
    fx.lua->dispatch_scene_enter("NormalGameResultScene", res_root);

    ARK_CHECK(fx.lua->execute_script("mod_m25_play", 25, R"LUA(
        assert(_G.cutscene_seen == "HiddenSongIntroLayer:grievouslady")
        assert(_G.results_hook_seen == "grievouslady:EX:full_recall")
    )LUA", &err));

    fx.lua->set_mod_capabilities("mod_m25_results", ARK_CAP_SONG_SELECT | ARK_CAP_TIMELINE_CONTROL);
    fx.lua->set_mod_experimental_apis("mod_m25_results", true);
    ARK_CHECK(fx.lua->execute_script("mod_m25_results", 30, R"LUA(
        assert(_G.cutscene_seen == nil)
        assert(ark.game.get_scene() == nil and ark.results.is_active() == true)
        local lr = assert(ark.results.get_last_run())
        assert(lr.song_id == "grievouslady" and lr.score == 9845000 and lr.grade == "EX")
        assert(lr.clear_lamp == "full_recall" and lr.is_new_best == true and lr.not_saved == true)
        assert(ark.results.get_return_route() == "CustomWall")
        local cur = ark.scenes.current()
        assert(cur ~= nil and cur.valid == true and cur.name == "Results")
        local h = ark.scenes.of(cur.root)
        assert(h ~= nil and h.valid == true and h.name == "Results")
        local rok, rerr = ark.results.retry()
        assert(rok == true, tostring(rerr))
        local best = ark.history.get_best("grievouslady", 2)
        assert(best ~= nil and best.best_score == 9845000 and best.best_lamp == "full_recall")
    )LUA", &err));
    ARK_CHECK(fx.retry_fallback_calls == 1);

    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image elf;
        ARK_CHECK(elf.load(so_path));
        RttiResolver real_rtti(elf);
        ARK_CHECK(real_rtti.build_index() > 0);
        for (const auto name : {
                 CoreTargetNames::kSelectedSongLayer, CoreTargetNames::kSongSelectionCell,
                 CoreTargetNames::kPackSelectionCell, CoreTargetNames::kNormalGameResultScene,
                 CoreTargetNames::kCourseGameResultScene, CoreTargetNames::kWorldGameResultScene,
                 CoreTargetNames::kHiddenSongIntroLayer, CoreTargetNames::kFinaleSongIntroLayer,
                 CoreTargetNames::kPartnerSelectDialog}) {
            ARK_CHECK(real_rtti.find_class(name) != nullptr);
        }
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_catalog:m2_5_rtti");
    }

    fx.lua->dispatch_scene_exit("NormalGameResultScene", res_root);
    fx.ss_svc.detach_results_scene(res_node);
    fx.bridge.cleanup_scene(res_node, false);
    fx.bridge.cleanup_scene(intro_node, false);
}

void test_catalog_pack_order_and_ownership() {
    using namespace ark::runtime;
    CatalogService catalog;
    LiveCatalogService live(nullptr, &catalog);
    TestLuaBindings sb;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    TestLuaHost lua(std::move(sb));
    std::string err;
    const bool ok = lua.execute_script("demo.library", 0, R"LUA(
        local c = ark.catalog
        assert(c.define_custom_category("alpha", {order = 10}))
        assert(c.define_custom_category("beta", {order = 20}))
        assert(c.define_custom_category("beta", {order = -2}))
        assert(c.define_custom_category("gamma", {order = 4294967297}))
        local cats = c.list_custom_categories()
        assert(#cats == 3 and cats[1].id == "beta" and cats[1].order == -2)
        assert(cats[2].id == "gamma" and cats[2].order == 0)
        assert(c.hot_register_pack({id = "pack_a", json = '{"id":"pack_a"}'}))
        assert(c.hot_register_pack({id = "pack_b", json = '{"id":"pack_b"}', after_pack_id = "pack_a"}))
        assert(c.hot_update_pack("pack_b", {before_pack_id = "pack_a"}))
        assert(#c.live_status().custom_packs == 2)
    )LUA", &err);
    if (!ok) std::cerr << err << '\n';
    ARK_CHECK(ok);
    ARK_CHECK(lua.execute_script("demo.other", 0, R"LUA(
        local ok, err = ark.catalog.hot_register_pack({id = "pack_a", json = '{"id":"pack_a"}'})
        assert(not ok and err)
    )LUA", &err));
    lua.remove_callbacks_for_mod("demo.library");
    ARK_CHECK(live.status().active_custom_packs == 0);
}

void test_native_pack_position() {
    using namespace ark::bindings;
    const auto& b = ResolvedBindings::baseline();
    alignas(GameStdString) std::array<std::byte, 64> a{}, bpack{}, c{};
    std::array<void*, 3> order{a.data(), bpack.data(), c.data()};
    for (size_t i = 0; i < order.size(); ++i) {
        auto* id = PackView(order[i], b).id_ptr();
        ARK_CHECK(GameStdStringBridge::init_from_view(id, std::string_view("abc").substr(i, 1)));
    }
    ARK_CHECK(CatalogTreeAdapter::position_pack(order, 2, "c", {}, b) == 2);
    ARK_CHECK(CatalogTreeAdapter::position_pack(order, 2, {}, "a", b) == 0);
    ARK_CHECK(order[0] == c.data() && order[1] == a.data() && order[2] == bpack.data());
    ARK_CHECK(CatalogTreeAdapter::position_pack(order, 0, "b", "a", b) == 0);
    ARK_CHECK(CatalogTreeAdapter::position_pack(order, 0, "b", {}, b) == 2);
    ARK_CHECK(order[0] == a.data() && order[1] == bpack.data() && order[2] == c.data());
    for (size_t i = 0; i < order.size(); ++i) {
        const PackView pack(order[i], b);
        ARK_CHECK(pack.ordinal() == i + 1);
        GameStdStringBridge::destroy(pack.id_ptr());
    }
}

void test_live_catalog_pack_vfs_cleanup_and_concurrent_reads() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp = files::make_temp_dir("ark_live_catalog_cleanup");
    const fs::path cover_a = tmp / "cover_a.png";
    const fs::path cover_b = tmp / "cover_b.png";
    const fs::path song_dir = tmp / "custom_song";
    files::write_text_file(cover_a, "pngA");
    files::write_text_file(cover_b, "pngB");
    files::write_text_file(song_dir / "2.aff", "AudioOffset:0\n-\ntiming(0,180.00,4.00);\n(1000,1);\n");
    files::write_text_file(song_dir / "base.ogg", "ogg");
    files::write_text_file(song_dir / "base.jpg", "jpg");

    VirtualFileSystem vfs;
    CustomChartService custom_charts(vfs, (tmp / "cache").generic_string());
    CustomChartEntry cc{};
    cc.owner_mod_id = "mod.custom";
    cc.song_id = "my_custom_song";
    cc.pack_id = "my_pack";
    cc.pack_json_object = R"({"id":"my_pack","name_localized":{"en":"My Pack"}})";
    cc.song_json_object = R"({"id":"my_custom_song","title_localized":{"en":"Custom"},"artist":"A","bpm":"180","bpm_base":180,"set":"my_pack","difficulties":[{"ratingClass":2,"rating":9}]})";
    cc.chart_host_dir = song_dir.generic_string();
    std::string err;
    ARK_CHECK(custom_charts.register_chart(cc, &err));
    CatalogService catalog(&custom_charts);
    ARK_CHECK(catalog.reload());
    OnlineSyncIsolator isolator;
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, &custom_charts, &isolator, nullptr, &dispatcher);

    // One import spans the 128-song native restore budget. A withdrawal in
    // the second frame must not be reported as a successful first-frame batch.
    {
        ModManifest owner;
        owner.id = "mod.custom";
        OwnerScope scope(issue_owner(owner, Backend::Lua));
        live_catalog_detail::Materialization batch(dispatcher, owner.id, "catalog");
        ARK_CHECK(batch.request && batch.request.commit() && batch.request.await_confirmation());
        batch.remaining = 129;
        int callbacks = 0;
        ARK_CHECK(batch.request.subscribe([&](const RequestReceipt&) { ++callbacks; }));
        for (int i = 0; i < 128; ++i) batch.resolve("song_" + std::to_string(i));
        dispatcher.drain();
        ARK_CHECK(callbacks == 0 && !batch.request.receipt());
        ARK_CHECK(batch.request.cancel() == RequestCancel::TooLate);
        batch.resolve("withdrawn", "pack removed");
        const auto receipt = batch.request.receipt();
        ARK_CHECK(receipt && receipt->phase == RequestPhase::Failed && callbacks == 0);
        const auto* summary = std::any_cast<BatchCatalogResult>(&receipt->result);
        ARK_CHECK(summary && summary->succeeded_ids.size() == 128 && summary->failed.size() == 1);
        ARK_CHECK(summary->failed.front().first == "withdrawn" && receipt->error == "pack removed");
        batch.resolve("withdrawn");
        dispatcher.drain();
        ARK_CHECK(callbacks == 1 && batch.request.receipt() == receipt);
        ARK_CHECK(batch.request.release());
    }

    std::atomic<int> cover_invalidations{0};
    live.set_pack_cover_invalidator([&]() {
        // Must execute outside data_mutex_ and listeners_mutex_: querying status/packs must not deadlock.
        ARK_CHECK(live.status().active_custom_packs >= 1u);
        cover_invalidations.fetch_add(1, std::memory_order_relaxed);
    });

    LivePackSpec pack;
    pack.owner_mod_id = "mod.custom";
    pack.pack_id = "my_pack";
    pack.pack_json = R"({"id":"my_pack","name_localized":{"en":"My Pack"}})";
    pack.cover_path = cover_a.generic_string();
    pack.custom_category = "community";
    ARK_CHECK(live.hot_register_pack(pack, &err));
    ARK_CHECK(vfs.resolve("img/pack/select_my_pack.png").has_value());
    {
        const auto pk = catalog.get_pack("my_pack");
        ARK_CHECK(pk.has_value() && pk->custom_category == "community");
    }

    LivePackUpdateSpec invalid;
    invalid.owner_mod_id = pack.owner_mod_id;
    invalid.pack_id = pack.pack_id;
    invalid.after_pack_id = pack.pack_id;
    invalid.cover_path = cover_b.generic_string();
    invalid.custom_category = "discarded";
    ARK_CHECK(!live.hot_update_pack(invalid, &err));
    invalid.after_pack_id.clear();
    invalid.pack_json = R"({"id":"another_pack"})";
    ARK_CHECK(!live.hot_update_pack(invalid, &err));
    auto bad_registration = pack;
    bad_registration.pack_json = invalid.pack_json;
    bad_registration.cover_path = invalid.cover_path;
    bad_registration.custom_category.clear();
    ARK_CHECK(!live.hot_register_pack(bad_registration, &err));
    const auto unchanged_cover = vfs.resolve("img/pack/select_my_pack.png");
    ARK_CHECK(unchanged_cover && unchanged_cover->host_path == cover_a.generic_string());
    const auto unchanged_pack = catalog.get_pack(pack.pack_id);
    ARK_CHECK(unchanged_pack && unchanged_pack->custom_category == "community");
    ARK_CHECK(cover_invalidations.load() == 0);

    LiveSongSpec song;
    song.owner_mod_id = "mod.custom";
    song.song_id = "my_custom_song";
    song.pack_id = "my_pack";
    song.directory = song_dir.generic_string();
    song.song_json = R"({"id":"my_custom_song","title_localized":{"en":"Custom"},"artist":"A","bpm":"180","bpm_base":180,"set":"my_pack","difficulties":[{"ratingClass":2,"rating":9}]})";
    ARK_CHECK(live.hot_register_song(song, &err));
    ARK_CHECK(vfs.resolve("songs/my_custom_song/2.aff").has_value());

    // Cover update invokes invalidator cleanly outside data_mutex_ and updates VFS mount.
    ARK_CHECK(live.set_pack_cover("mod.custom", "my_pack", cover_b.generic_string(), &err));
    ARK_CHECK(cover_invalidations.load() == 1);
    const auto resolved_cover = vfs.resolve("img/pack/select_my_pack.png");
    ARK_CHECK(resolved_cover.has_value() && resolved_cover->host_path == cover_b.generic_string());

    // Re-registering is a full replacement, unlike a partial pack update.
    auto without_assets = pack;
    without_assets.pack_json = R"({"id":"my_pack","name_localized":{"en":"Replacement"}})";
    without_assets.cover_path.clear();
    without_assets.custom_category.clear();
    ARK_CHECK(live.hot_register_pack(without_assets, &err));
    ARK_CHECK(!vfs.resolve("img/pack/select_my_pack.png"));
    const auto cleared = catalog.get_pack("my_pack");
    ARK_CHECK(cleared && cleared->custom_category.empty());
    ARK_CHECK(cover_invalidations.load() == 2);
    ARK_CHECK(live.hot_register_pack(pack, &err));
    const auto restored = vfs.resolve("img/pack/select_my_pack.png");
    ARK_CHECK(restored && restored->host_path == cover_a.generic_string());
    ARK_CHECK(cover_invalidations.load() == 3);
    const auto restored_pack = catalog.get_pack("my_pack");
    ARK_CHECK(restored_pack && restored_pack->custom_category == "community");

    // Concurrent reads while mutating cover/songs must remain race-free.
    std::atomic<bool> done{false};
    std::thread reader([&]() {
        while (!done.load(std::memory_order_acquire)) {
            (void)live.status();
            (void)live.list_live_custom_pack_ids();
            (void)live.list_live_custom_song_ids();
            (void)vfs.resolve("img/pack/select_my_pack.png");
        }
    });
    bool updates_ok = true;
    for (int i = 0; i < 10; ++i) {
        const auto& cover = i % 2 == 0 ? cover_a : cover_b;
        if (!live.set_pack_cover("mod.custom", "my_pack", cover.generic_string(), &err)) {
            updates_ok = false;
            break;
        }
    }
    done.store(true, std::memory_order_release);
    reader.join();
    ARK_CHECK(updates_ok);

    // Unloading the owner mod must unmount song + pack cover VFS and clear catalog pack category.
    std::atomic<bool> finished{false};
    std::thread worker([&] {
        live.unregister_mod("mod.custom");
        finished.store(true);
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!finished.load() && !dispatcher.pending_count() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    const bool queued = dispatcher.pending_count() == 1 && live.status().active_custom_packs == 1;
    dispatcher.drain();
    worker.join();
    ARK_CHECK(queued);
    ARK_CHECK(live.status().active_custom_packs == 0u && live.status().active_custom_songs == 0u);
    ARK_CHECK(!vfs.resolve("songs/my_custom_song/2.aff").has_value());
    ARK_CHECK(!vfs.resolve("img/pack/select_my_pack.png").has_value());
    {
        const auto pk = catalog.get_pack("my_pack");
        ARK_CHECK(pk.has_value() && pk->custom_category.empty());
    }

    // An owner unload must not cascade to another mod's songs.
    song.owner_mod_id = "mod.guest";
    ARK_CHECK(live.hot_register_pack(pack, &err));
    ARK_CHECK(live.hot_register_song(song, &err));
    ARK_CHECK(!live.hot_unregister_pack(pack.owner_mod_id, pack.pack_id, false, &err));
    live.unregister_mod(pack.owner_mod_id);
    ARK_CHECK(live.status().active_custom_songs == 1);
    ARK_CHECK(vfs.resolve("songs/my_custom_song/2.aff"));
    live.unregister_mod(song.owner_mod_id);
    ARK_CHECK(!vfs.resolve("songs/my_custom_song/2.aff"));

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

void test_live_song_hot_update_song_select_launch_and_failure_rollback() {
    using namespace ark::core;
    using namespace ark::runtime;
    using namespace ark::bindings;
    namespace fs = std::filesystem;

    const fs::path tmp = files::make_temp_dir("ark_live_song_update");
    const fs::path song_dir_v1 = tmp / "song_v1";
    const fs::path song_dir_v2 = tmp / "song_v2";
    files::write_text_file(song_dir_v1 / "2.aff", "AudioOffset:0\n-\ntiming(0,150.00,4.00);\n(1000,1);\n");
    files::write_text_file(song_dir_v1 / "3.aff", "AudioOffset:0\n-\ntiming(0,150.00,4.00);\n(500,2);\n");
    files::write_text_file(song_dir_v1 / "base.ogg", "ogg_v1");
    files::write_text_file(song_dir_v1 / "base.jpg", "jpg_v1");
    files::write_text_file(song_dir_v2 / "2.aff", "AudioOffset:10\n-\ntiming(0,190.00,4.00);\n(1000,3);\n");
    files::write_text_file(song_dir_v2 / "base.ogg", "ogg_v2");
    files::write_text_file(song_dir_v2 / "base.jpg", "jpg_v2");

    VirtualFileSystem vfs;
    CatalogService catalog;
    catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}}]})";
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"official_base_song","set":"base","title_localized":{"en":"Base"},"artist":"Orig","bpm":"120","bpm_base":120,"difficulties":[{"ratingClass":2,"rating":8}]}]})";
        }
        return std::nullopt;
    });
    catalog.set_original_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}}]})";
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"official_base_song","set":"base","title_localized":{"en":"Base"},"artist":"Orig","bpm":"120","bpm_base":120,"difficulties":[{"ratingClass":2,"rating":8}]}]})";
        }
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    OnlineSyncIsolator isolator;
    isolator.set_official_song_ids({"official_base_song"});
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);

    // Wire SongSelectService + native launch mock + catalog invalidation
    auto ops = std::make_unique<MockNodeOps>();
    void* ss_scene = ops->alloc_node("SongSelectScene");
    CocosBridge bridge(std::move(ops));
    const ArkNodeHandle ss_root = bridge.register_scene_root(ss_scene, "SongSelectScene");
    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    NativeHookRegistry hook_reg(&img, &hooks);
    SongSelectService ss_svc(img, resolver, hook_reg, &bridge, &catalog, nullptr);
    void* ss_vt[SongSelectSeams::kSongSelectExpectedSlots]{};
    ss_vt[SongSelectSeams::kSongSelectOnDiffChangedSlot] = reinterpret_cast<void*>(&mock_ss_on_diff_changed);
    ss_vt[SongSelectSeams::kSongSelectSongSelectedSlot]  = reinterpret_cast<void*>(&mock_ss_song_selected);
    ss_vt[SongSelectSeams::kSongSelectSelectSongSlot]    = reinterpret_cast<void*>(&mock_ss_select_song);
    ARK_CHECK(ss_svc.install_on_vtable(ss_vt, SongSelectSeams::kSongSelectExpectedSlots));
    ss_svc.attach_scene(ss_scene, ss_root);

    int invalidation_events = 0;
    int cover_invalidations = 0;
    live.set_pack_cover_invalidator([&]() { ++cover_invalidations; });
    live.set_catalog_invalidator([&](const CatalogInvalidation& inv) {
        ++invalidation_events;
        if (inv.song_select) ss_svc.invalidate_song_cache(inv.song_ids);
    });

    MockNativeSong native_v1{make_test_game_string("custom_editable")};
    MockNativeSong native_v2{make_test_game_string("custom_editable")};
    void* current_native_ptr = &native_v1;
    ss_svc.set_song_lookup_override([&](std::string_view sid) -> void* {
        if (sid == "custom_editable") return current_native_ptr;
        return nullptr;
    });
    // Pre-cache v1 pointer to prove update invalidates SongSelect cache!
    ss_svc.cache_native_song_ptr("custom_editable", &native_v1);

    TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    sb.song_select = &ss_svc;
    sb.isolator = &isolator;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    TestLuaHost lua(std::move(sb));

    g_m14_launch_calls = 0;
    g_m14_last_launched_song = nullptr;
    std::string err;
    lua.set_mod_capabilities("mod.editor", ARK_CAP_SONG_SELECT | ARK_CAP_CUSTOM_CHART);
    ARK_CHECK(lua.execute_script("mod.editor", 10,
        "local dir1 = " + std::string("'") + song_dir_v1.generic_string() + "'\n" + R"LUA(
        local c = ark.catalog
        assert(c.get_revision() == 0)
        assert(c.hot_register_pack({id = "pack_edit_a", json = '{"id":"pack_edit_a","name_localized":{"en":"Edit A"}}'}))
        assert(c.hot_register_pack({id = "pack_edit_b", json = '{"id":"pack_edit_b","name_localized":{"en":"Edit B"}}'}))
        assert(c.hot_register_song({
            id = "custom_editable",
            pack_id = "pack_edit_a",
            directory = dir1,
            aff_files = { [2] = "2.aff", [3] = "3.aff" },
            json = '{"id":"custom_editable","set":"pack_edit_a","title_localized":{"en":"Title V1"},"artist":"Artist V1","bpm":"150","bpm_base":150,"custom_meta":{"ver":1},"difficulties":[{"ratingClass":2,"rating":8},{"ratingClass":3,"rating":10}]}'
        }))
        local r1 = c.get_revision()
        assert(r1 >= 3 and c.live_status().revision == r1)

        -- SongSelect & Catalog immediately reflect the live-registered song
        local s1 = c.get_song("custom_editable")
        assert(s1 and s1.title_localized.en == "Title V1" and s1.artist == "Artist V1" and s1.pack_id == "pack_edit_a")
        local vis1 = ark.song_select.get_visible_songs("pack_edit_a", 2)
        assert(#vis1 == 1 and vis1[1].display_title == "Title V1" and vis1[1].id == "custom_editable")
        assert(ark.play.launch("custom_editable", 2, 0))
    )LUA", &err));
    if (!err.empty()) std::cerr << err << '\n';
    ARK_CHECK(g_m14_launch_calls == 1 && g_m14_last_launched_song == &native_v1);
    ARK_CHECK(vfs.resolve("songs/custom_editable/3.aff").has_value());

    // Simulate updated native Song* object now present in SongDatabase
    current_native_ptr = &native_v2;

    // Hot-update in place: new title, artist, pack, unknown field, and single difficulty assets (removing 3.aff)
    const uint64_t rev_before_update = live.catalog_revision();
    ARK_CHECK(lua.execute_script("mod.editor", 10,
        "local dir2 = '" + song_dir_v2.generic_string() + "'\n" + R"LUA(
        local c = ark.catalog
        local ok, uerr = c.hot_update_song("custom_editable", {
            pack_id = "pack_edit_b",
            directory = dir2,
            aff_files = { [2] = "2.aff" },
            jacket_filename = "base.jpg",
            revision = "rev2",
            json = '{"id":"custom_editable","set":"pack_edit_b","title_localized":{"en":"Title V2"},"artist":"Artist V2","bpm":"190","bpm_base":190,"custom_meta":{"ver":2,"tag":"updated"},"difficulties":[{"ratingClass":2,"rating":10,"ratingPlus":true}]}'
        })
        assert(ok, tostring(uerr))
        local s2 = c.get_song("custom_editable")
        assert(s2 and s2.title_localized.en == "Title V2" and s2.artist == "Artist V2" and s2.pack_id == "pack_edit_b")
        assert(#s2.difficulties == 1 and s2.difficulties[1].rating == 10 and s2.difficulties[1].rating_plus == true)
        local raw = ark.json.decode(c.read_record_json("song", "custom_editable"))
        assert(raw.custom_meta.ver == 2 and raw.custom_meta.tag == "updated")

        -- SongSelect visible lists reflect moved pack & updated metadata immediately
        assert(#ark.song_select.get_visible_songs("pack_edit_a", 2) == 0)
        local vis2 = ark.song_select.get_visible_songs("pack_edit_b", 2)
        assert(#vis2 == 1 and vis2[1].display_title == "Title V2" and vis2[1].display_artist == "Artist V2")
        assert(ark.play.launch("custom_editable", 2, 0))
    )LUA", &err));
    if (!err.empty()) std::cerr << err << '\n';
    ARK_CHECK(live.catalog_revision() == rev_before_update + 1);
    ARK_CHECK(g_m14_launch_calls == 2 && g_m14_last_launched_song == &native_v2);
    // VFS remounted v2 and removed stale v1 3.aff mount!
    const auto aff2 = vfs.resolve("songs/custom_editable/2.aff");
    ARK_CHECK(aff2.has_value() && aff2->host_path == (song_dir_v2 / "2.aff").generic_string());
    const auto aff3 = vfs.resolve("songs/custom_editable/3.aff");
    ARK_CHECK(!aff3.has_value() || !fs::exists(fs::path(aff3->host_path)));
    const auto custom_aff3 = live.resolve_custom_aff_path("custom_editable", 3);
    ARK_CHECK(custom_aff3.has_value() && *custom_aff3 == (song_dir_v2 / "2.aff").generic_string());
    ARK_CHECK(invalidation_events > 0);

    // Failure cases must NOT corrupt existing object, revision, catalog, VFS, or launch!
    const uint64_t rev_before_fail = live.catalog_revision();
    ARK_CHECK(lua.execute_script("mod.editor", 10, R"LUA(
        local c = ark.catalog
        -- Duplicate difficulty ratingClass
        local ok1, e1 = c.hot_update_song("custom_editable", {
            json = '{"id":"custom_editable","set":"pack_edit_b","difficulties":[{"ratingClass":2,"rating":9},{"ratingClass":2,"rating":10}]}'
        })
        assert(not ok1 and e1)
        -- Official song refused
        local ok2, e2 = c.hot_update_song("official_base_song", {
            json = '{"id":"official_base_song","set":"base","difficulties":[{"ratingClass":2,"rating":9}]}'
        })
        assert(not ok2 and e2)
        -- Missing target pack refused
        local ok3, e3 = c.hot_update_song("custom_editable", { pack_id = "nonexistent_pack" })
        assert(not ok3 and e3)
        -- Official target pack refused
        local ok4, e4 = c.hot_update_song("custom_editable", { pack_id = "base" })
        assert(not ok4 and e4)
    )LUA", &err));
    // Another mod cannot update mod.editor's song
    ARK_CHECK(lua.execute_script("mod.intruder", 10, R"LUA(
        local ok, e = ark.catalog.hot_update_song("custom_editable", {
            json = '{"id":"custom_editable","set":"pack_edit_b","title_localized":{"en":"Hijacked"},"difficulties":[{"ratingClass":2,"rating":1}]}'
        })
        assert(not ok and e)
    )LUA", &err));

    ARK_CHECK(live.catalog_revision() == rev_before_fail);
    const auto intact = catalog.get_song("custom_editable");
    ARK_CHECK(intact.has_value() && intact->display_title() == "Title V2" && intact->pack_id == "pack_edit_b");
    const auto intact_aff = vfs.resolve("songs/custom_editable/2.aff");
    ARK_CHECK(intact_aff.has_value() && intact_aff->host_path == (song_dir_v2 / "2.aff").generic_string());
    // Explicit targeted invalidation API works cleanly
    ARK_CHECK(lua.execute_script("mod.editor", 10, R"LUA(
        local res = ark.catalog.invalidate({ metadata = true, covers = true, song_select = true, song_ids = { "custom_editable" } })
        assert(res.ok == true and res.revision >= 4)
    )LUA", &err));
    ARK_CHECK(cover_invalidations >= 1);

    ss_svc.detach_scene(ss_scene);
    ss_svc.uninstall();
    std::error_code ec;
    fs::remove_all(tmp, ec);
}

void test_live_catalog_atomic_transactions_patch_validation_and_undo() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp = files::make_temp_dir("ark_live_tx_undo");
    const fs::path song_dir = tmp / "tx_song";
    const fs::path cover_png = tmp / "pack_cover.png";
    files::write_text_file(song_dir / "2.aff", "AudioOffset:0\n-\ntiming(0,160.00,4.00);\n(1000,1);\n");
    files::write_text_file(song_dir / "base.ogg", "ogg");
    files::write_text_file(song_dir / "base.jpg", "jpg");
    files::write_text_file(cover_png, "png");

    VirtualFileSystem vfs;
    CatalogService catalog;
    catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}}]})";
        if (p == "songs/songlist") return R"({"songs":[{"id":"official_tx_base","set":"base","title_localized":{"en":"Base"},"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        return std::nullopt;
    });
    catalog.set_original_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}}]})";
        if (p == "songs/songlist") return R"({"songs":[{"id":"official_tx_base","set":"base","title_localized":{"en":"Base"},"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    OnlineSyncIsolator isolator;
    isolator.set_official_song_ids({"official_tx_base"});
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);

    ModStorageService storage((tmp / "storage").generic_string());
    TestLuaBindings sb;
    sb.storage = &storage;
    sb.vfs = &vfs;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    sb.isolator = &isolator;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    TestLuaHost lua(std::move(sb));

    std::string err;
    const std::string preamble =
        "local song_dir = '" + song_dir.generic_string() + "'\n"
        "local cover_png = '" + cover_png.generic_string() + "'\n";

    const bool ok = lua.execute_script("mod.tx", 10, preamble + R"LUA(
        local c = ark.catalog
        assert(c.get_revision() == 0)

        -- 1. Atomic multi-record insert (2 packs + 1 song) with verify_media = true
        local r1 = c.apply_changes({
            expected_revision = 0,
            verify_media = true,
            ops = {
                { kind = "pack", op = "insert", id = "tx_pack_a", spec = {
                    cover_path = cover_png,
                    json = '{"id":"tx_pack_a","name_localized":{"en":"TX Pack A"},"extra_pack":{"keep":true}}'
                }},
                { kind = "pack", op = "insert", id = "tx_pack_b", spec = {
                    json = '{"id":"tx_pack_b","pack_parent":"tx_pack_a","name_localized":{"en":"TX Pack B"}}'
                }},
                { kind = "song", op = "insert", id = "tx_song_1", spec = {
                    pack_id = "tx_pack_a",
                    directory = song_dir,
                    aff_filename = "2.aff",
                    audio_filename = "base.ogg",
                    jacket_filename = "base.jpg",
                    json = '{"id":"tx_song_1","set":"tx_pack_a","title_localized":{"en":"Init","ja":"初期"},"artist":"A","bpm":"160","bpm_base":160,"unknown_keep":{"a":1,"b":2,"del_me":3,"to_null":"x"},"difficulties":[{"ratingClass":2,"rating":9}]}'
                }},
            }
        })
        assert(r1.ok and r1.previous_revision == 0 and r1.revision == 1, tostring(r1.error))
        assert(c.get_revision() == 1)
        assert(c.get_song("tx_song_1").title_localized.en == "Init")

        -- 2. Optimistic revision conflict must reject cleanly with zero mutations
        local conflict = c.apply_changes({
            expected_revision = 0,
            ops = { { kind = "song", op = "remove", id = "tx_song_1" } }
        })
        assert(not conflict.ok and conflict.conflict and c.get_revision() == 1)
        assert(c.get_song("tx_song_1") ~= nil)

        -- 3. Nested JSON patch: omitted untouched, delete removes key, ark.json.null sets explicit JSON null, unknown fields preserved!
        local r2 = c.apply_changes({
            expected_revision = 1,
            ops = {
                {
                    kind = "song", op = "patch", id = "tx_song_1",
                    json_ops = {
                        { op = "set", path = {"title_localized", "en"}, value = "Patched Title" },
                        { op = "delete", path = {"unknown_keep", "del_me"} },
                        { op = "set", path = {"unknown_keep", "to_null"}, value = ark.json.null },
                        { op = "merge", path = {"unknown_keep"}, value = { added = "ok" } },
                    }
                }
            }
        })
        assert(r2.ok and r2.revision == 2, tostring(r2.error))
        local raw_str = c.read_record_json("song", "tx_song_1")
        assert(raw_str:find('"to_null":null', 1, true) ~= nil)
        assert(raw_str:find('"del_me"', 1, true) == nil)
        local dec = ark.json.decode(raw_str)
        assert(dec.title_localized.en == "Patched Title" and dec.title_localized.ja == "初期")
        assert(dec.unknown_keep.a == 1 and dec.unknown_keep.b == 2 and dec.unknown_keep.added == "ok")
        assert(dec.unknown_keep.del_me == nil and dec.unknown_keep.to_null == ark.json.null)

        -- 4. Validation catches pack_parent cycle (tx_pack_a -> tx_pack_b -> tx_pack_a) & reports /pack_parent
        local cyc = c.validate_changes({
            ops = {
                { kind = "pack", op = "patch", id = "tx_pack_a",
                  json_ops = { { op = "set", path = "/pack_parent", value = "tx_pack_b" } } }
            }
        })
        assert(not cyc.ok and #cyc.issues >= 1)
        local saw_cycle = false
        for _, iss in ipairs(cyc.issues) do
            if iss.code == "pack_parent_cycle" and iss.field_path == "/pack_parent" then saw_cycle = true end
        end
        assert(saw_cycle)

        -- 5. Validation catches missing media with exact field_path & atomicity rejects whole multi-op tx
        local bad_media = c.apply_changes({
            verify_media = true,
            ops = {
                { kind = "pack", op = "insert", id = "tx_pack_should_not_commit",
                  spec = { json = '{"id":"tx_pack_should_not_commit"}' } },
                { kind = "song", op = "insert", id = "tx_song_bad_media", spec = {
                    pack_id = "tx_pack_should_not_commit",
                    directory = song_dir,
                    aff_files = { [2] = "missing_chart.aff" },
                    json = '{"id":"tx_song_bad_media","set":"tx_pack_should_not_commit","difficulties":[{"ratingClass":2,"rating":8}]}'
                }},
            }
        })
        assert(not bad_media.ok and c.get_revision() == 2)
        assert(c.get_pack("tx_pack_should_not_commit") == nil)
        local saw_media = false
        for _, iss in ipairs(bad_media.issues) do
            if iss.code == "missing_media" and iss.field_path == "/aff_files/2" then saw_media = true end
        end
        assert(saw_media)

        -- 6. Pack remove policies: reject -> fails; reassign -> atomically moves song to tx_pack_b and removes tx_pack_a
        local rej = c.apply_changes({
            ops = { { kind = "pack", op = "remove", id = "tx_pack_a", policy = "reject" } }
        })
        assert(not rej.ok and rej.issues[1].code == "pack_not_empty")

        local reas = c.apply_changes({
            expected_revision = 2,
            ops = {
                { kind = "pack", op = "patch", id = "tx_pack_b", json_ops = { { op = "delete", path = "/pack_parent" } } },
                { kind = "pack", op = "remove", id = "tx_pack_a", policy = "reassign", reassign_pack_id = "tx_pack_b" },
            }
        })
        assert(reas.ok and reas.revision == 3, tostring(reas.error))
        assert(c.get_pack("tx_pack_a") == nil)
        assert(c.get_song("tx_song_1").pack_id == "tx_pack_b")

        -- 7. Undo revision 3: restores tx_pack_a (including cover & unknown field), restores tx_pack_b parent, moves tx_song_1 back!
        local u3 = c.undo_changes(3)
        assert(u3.ok and u3.revision == 4, tostring(u3.error))
        assert(c.get_pack("tx_pack_a") ~= nil)
        assert(ark.json.decode(c.read_record_json("pack", "tx_pack_a")).extra_pack.keep == true)
        assert(c.get_pack("tx_pack_b").pack_parent == "tx_pack_a")
        assert(c.get_song("tx_song_1").pack_id == "tx_pack_a")

        -- 8. Cascade remove pack_a removes tx_song_1 too; undo restores BOTH and keeps disk assets usable!
        local casc = c.apply_changes({
            expected_revision = 4,
            ops = {
                { kind = "pack", op = "patch", id = "tx_pack_b", json_ops = { { op = "delete", path = "/pack_parent" } } },
                { kind = "pack", op = "remove", id = "tx_pack_a", policy = "cascade", retain_assets = true },
            }
        })
        assert(casc.ok and casc.revision == 5, tostring(casc.error))
        assert(c.get_pack("tx_pack_a") == nil and c.get_song("tx_song_1") == nil)

        local u5 = c.undo_changes()
        assert(u5.ok and u5.revision == 6, tostring(u5.error))
        assert(c.get_pack("tx_pack_a") ~= nil and c.get_song("tx_song_1") ~= nil)
        assert(c.get_song("tx_song_1").title_localized.en == "Patched Title")
    )LUA", &err);
    if (!ok) std::cerr << err << '\n';
    ARK_CHECK(ok);
    // Verify VFS & disk assets were restored and preserved after cascade + undo!
    ARK_CHECK(vfs.resolve("songs/tx_song_1/2.aff").has_value());
    ARK_CHECK(vfs.resolve("img/pack/select_tx_pack_a.png").has_value());
    ARK_CHECK(fs::is_regular_file(song_dir / "2.aff"));

    // Full replacement data may be assembled before entering the caller scope.
    // The following operation in the same transaction still belongs to the original writer.
    CatalogChangeOp replace;
    replace.kind = CatalogRecordKind::Pack;
    replace.op = CatalogChangeOpKind::Update;
    replace.id = "tx_pack_b";
    replace.pack_spec.emplace();
    replace.pack_spec->pack_json = R"({"id":"tx_pack_b","pack_parent":"tx_pack_a"})";
    CatalogTransactionRequest planned;
    planned.owner_mod_id = "mod.tx";
    planned.ops = {replace, replace};
    {
        std::lock_guard lock(lua.vm_mutex());
        LuaScriptHost::ScopedVm writer(lua, "mod.tx");
        ARK_CHECK(writer.state() && current_owner() && current_owner()->mod_id == planned.owner_mod_id);
        ARK_CHECK(live.validate_changes(planned).ok);
    }
    ARK_CHECK(live.catalog_revision() == 6);

    // 9. Verify ark_stdlib.data high-level wrapper: open/ro/rw/close, schema, query, patch sentinels,
    //    uncommitted rollback, undo, reload, invalidate, and interrupted-journal recovery!
    TestLuaBindings sb2;
    sb2.vfs = &vfs;
    sb2.catalog = &catalog;
    sb2.live_catalog = &live;
    sb2.storage = &storage;
    sb2.isolator = &isolator;
    sb2.sandbox_mode = ARK_SANDBOX_OFFLINE;
    TestLuaHost lua2(std::move(sb2));
    // A second host with the same stable ID has no authority over the first one's rows.
    ARK_CHECK(lua2.execute_script("mod.tx", 10, R"LUA(
        local c = ark.catalog
        local before = c.get_revision()
        local result = c.apply_changes({ ops = {{ kind = "song", op = "remove", id = "tx_song_1" }} })
        assert(not result.ok and c.get_revision() == before and c.get_song("tx_song_1"))
    )LUA", &err));
    // The writer which inserted the rows retains the right to patch and undo them.
    const bool ok_data = lua.execute_script("mod.tx", 10, R"LUA(
        local data = require("ark_stdlib.data")

        -- Read-only source blocks writes & close enforces lifecycle
        local ro = assert(data.open({ source = "catalog", mode = "ro", owner = "mod.tx" }))
        assert(ro:is_open() and ro:status().mode == "ro")
        local ro_tx, ro_err = ro:begin_transaction()
        assert(ro_tx == nil and ro_err)
        local found = assert(ro:query({ kind = "song", source = "live", difficulty = 2, include_json = true }))
        assert(#found == 1 and found[1].id == "tx_song_1" and found[1].source == "live")
        assert(found[1].raw.unknown_keep.added == "ok")
        assert(ro:close())
        assert(not ro:is_open())
        local q_closed, q_err = ro:query({ kind = "song" })
        assert(q_closed == nil and q_err)

        -- Read-write source with declarative DELETE / NULL patch, rollback, commit, undo, reload, invalidate
        local ds = assert(data.open({ source = "catalog", mode = "rw", owner = "mod.tx", journal_key = "tx_journal" }))
        assert(ds:schema("pack").fields.pack_parent.acyclic == true)

        -- Uncommitted rollback discards staged edits without changing revision
        local rev0 = ds:revision()
        local tx_aborted = assert(ds:begin_transaction())
        assert(tx_aborted:patch("song", "tx_song_1", { artist = "Aborted" }))
        assert(tx_aborted:pending_count() == 1)
        assert(tx_aborted:rollback().rolled_back == true)
        assert(ds:revision() == rev0 and ark.catalog.get_song("tx_song_1").artist == "A")

        -- Declarative patch with data.DELETE and data.NULL preserves untouched unknown fields
        local tx = assert(ds:begin_transaction())
        assert(tx:patch("song", "tx_song_1", {
            artist = "Stdlib Artist",
            unknown_keep = { b = data.DELETE, added = data.NULL, fresh = 42 }
        }))
        assert(tx:validate().ok == true)
        local cres = tx:commit()
        assert(cres.ok and cres.revision == rev0 + 1, tostring(cres.error))
        assert(not ds:has_pending_recovery())
        local after = ark.json.decode(ark.catalog.read_record_json("song", "tx_song_1"))
        assert(after.artist == "Stdlib Artist" and after.unknown_keep.a == 1 and after.unknown_keep.b == nil)
        assert(after.unknown_keep.added == ark.json.null and after.unknown_keep.fresh == 42)

        -- Simulate interrupted commit journal left in storage and verify ds:recover() rolls back & clears journal
        ark.storage.set("tx_journal", ark.json.encode({ status = "pending", base_revision = rev0, op_count = 1 }))
        ark.storage.save()
        assert(ds:has_pending_recovery())
        local rec = ds:recover({ undo = true })
        assert(rec.ok and rec.recovered and rec.undone)
        assert(not ds:has_pending_recovery())
        assert(ark.catalog.get_song("tx_song_1").artist == "A")

        -- Reload and invalidate helpers
        local rel = ds:reload()
        assert(rel.ok)
        local inv = ds:invalidate({ metadata = true, song_select = true, song_ids = { "tx_song_1" } })
        assert(inv.ok)
    )LUA", &err);
    if (!ok_data) std::cerr << err << '\n';
    ARK_CHECK(ok_data);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

void test_a13_scene_edges_mount_and_native_generation() {
    using namespace ark::runtime;
    SongSelectResultsFixture fx("a13_scene");
    TweenEngine tweens(fx.bridge);
    SceneLifecycleService scenes(fx.resolver, fx.hook_reg, fx.bridge, tweens);
    std::vector<TransitionState> ends;
    int began = 0, ready = 0, focus = 0, lost = 0;
    auto id = scenes.subscribe_scene(SceneSignal::Begin, [&](const auto&) { ++began; });
    ARK_CHECK(id);
    ARK_CHECK(scenes.subscribe_scene(SceneSignal::End, [&](const auto& v) { ends.push_back(v.transition.state); }));
    uint64_t once = 0;
    once = scenes.subscribe_scene(SceneSignal::Ready, [&](const auto& v) {
        ++ready;
        ARK_EXPECT(scenes.scene_snapshot().scene_generation == v.scene_generation);
        ARK_EXPECT(scenes.unsubscribe_scene(once));
        scenes.flush_observers();
    });
    ARK_CHECK(scenes.subscribe_scene(SceneSignal::Interactivity, [&](const auto&) { ++focus; }));
    ARK_CHECK(scenes.subscribe_scene(SceneSignal::MountLost, [&](const auto&) { ++lost; }));
    scenes.enter_root("MainMenuScene", 100, true);
    auto b = scenes.enter_root("GameScene", 101, true);
    ARK_CHECK(scenes.leave_root(101) == b);
    auto c = scenes.enter_root("SongSelectScene", fx.ss_root, true);
    scenes.post_enter(c);
    ARK_CHECK(!scenes.observe_running(fx.ss_root, true, false));
    ARK_CHECK(!scenes.resolve_mount("song_select").token);
    scenes.set_web_focus(1);
    scenes.set_focus({1, false, false});
    ARK_CHECK(scenes.observe_running(fx.ss_root, true, true));
    ARK_CHECK(scenes.scene_snapshot().ready() && !scenes.scene_snapshot().interactive);
    // Repeated cleanup must return both bounded pools even after invalidate().
    for (int i = 0; i < 513; ++i) {
        core::ModManifest manifest;
        manifest.id = "a13.retire";
        manifest.capabilities = ARK_CAP_HUD_OVERLAY;
        auto owner = core::issue_owner(manifest, core::Backend::Lua);
        {
            core::OwnerScope scope(owner);
            ARK_CHECK(scenes.resolve_mount("song_select").token);
            ARK_CHECK(scenes.subscribe_scene(SceneSignal::Ready, [](const auto&) {}));
        }
        owner->revoke();
    }
    const auto mount = scenes.resolve_mount("song_select");
    ARK_CHECK(mount.token && mount.root == fx.ss_root && mount.generation == c);
    ARK_CHECK(!scenes.resolve_mount("hud").token);
    scenes.set_web_focus(0);
    ARK_CHECK(scenes.scene_snapshot().interactive);
    scenes.set_focus({1, false, true});
    ARK_CHECK(scenes.scene_snapshot().ready() && !scenes.scene_snapshot().interactive);
    scenes.flush_observers();
    ARK_CHECK(began == 3 && ready == 1 && focus == 2 && !lost);
    ARK_CHECK((ends == std::vector{TransitionState::Superseded, TransitionState::Cancelled, TransitionState::Completed}));
    ARK_CHECK(scenes.unsubscribe_scene(id));
    ARK_CHECK(scenes.leave_root(fx.ss_root) == c);
    scenes.flush_observers();
    ARK_CHECK(lost == 1 && !scenes.release_mount(mount.token) && fx.bridge.is_valid(fx.ss_root));

    auto& s = fx.ss_svc;
    s.attach_scene(fx.ss_node, fx.ss_root, true, 10);
    s.set_song_lookup_override([&](auto) -> void* {
        s.detach_scene(fx.ss_node, 10);
        s.attach_scene(fx.ss_node, fx.ss_root, true, 11);
        return &fx.song_objs.at("fairytale");
    });
    ARK_CHECK(!s.resolve_native_song("fairytale"));
    s.detach_scene(fx.ss_node, 10);
    ARK_CHECK(s.is_scene_active() && s.current_selection().scene_generation == 11);

    // Causal order on single-tick ready+interactive: End(Completed) -> Ready -> Interactivity
    std::vector<const char*> order;
    const auto o_end = scenes.subscribe_scene(SceneSignal::End, [&](const auto&) { order.push_back("end"); });
    const auto o_rdy = scenes.subscribe_scene(SceneSignal::Ready, [&](const auto&) { order.push_back("ready"); });
    const auto o_int = scenes.subscribe_scene(SceneSignal::Interactivity, [&](const auto&) { order.push_back("interactive"); });
    scenes.set_focus({1, false, false});
    const auto d = scenes.enter_root("MainMenuScene", 102, true);
    scenes.post_enter(d);
    ARK_CHECK(scenes.observe_running(102, true, true));
    scenes.flush_observers();
    ARK_CHECK(order.size() == 3 && std::string_view(order[0]) == "end" &&
              std::string_view(order[1]) == "ready" && std::string_view(order[2]) == "interactive");
    ARK_CHECK(scenes.unsubscribe_scene(o_end) && scenes.unsubscribe_scene(o_rdy) && scenes.unsubscribe_scene(o_int));

    // LiveCatalogService cross-transition SongListLayer protection (same-address rebuild + destroy)
    LiveCatalogService live(nullptr, &fx.catalog);
    alignas(8) uint8_t fake_list[4096]{};
    live.on_song_select_enter(fx.ss_node, 10);
    const auto ep1 = live.handle_list_update_pre(fake_list);
    ARK_CHECK(ep1 != 0);
    // Simulate synchronous same-address SongSelectScene rebuild (gen 10 -> 11) during updateSongList
    live.on_song_select_enter(fx.ss_node, 11);
    live.handle_list_update_post(fake_list, nullptr, 2, 0, 0, 0, 0, nullptr, false, 0, ep1);
    ARK_CHECK(!live.status().has_active_list_view && live.active_song_select_generation() == 11);
    // Stale exit for gen 10 must not clear gen 11
    live.on_song_select_exit(fx.ss_node, 10);
    ARK_CHECK(live.active_song_select_scene() == fx.ss_node && live.active_song_select_generation() == 11);
    // Synchronous SongListLayer destruction during updateSongList must also block post-update write
    const auto ep2 = live.handle_list_update_pre(fake_list);
    ARK_CHECK(ep2 > ep1);
    live.handle_list_destroy(fake_list);
    live.handle_list_update_post(fake_list, nullptr, 2, 0, 0, 0, 0, nullptr, false, 0, ep2);
    ARK_CHECK(!live.status().has_active_list_view);
}

void test_a13_launch_priority_cancel_and_attribution() {
    using namespace ark::runtime;
    SongSelectResultsFixture fx("a13_queued");
    TweenEngine tweens(fx.bridge);
    SceneLifecycleService scenes(fx.resolver, fx.hook_reg, fx.bridge, tweens);
    LiveCatalogService live(nullptr, &fx.catalog);
    auto& s = fx.ss_svc;
    auto& g = fx.gctx;
    s.bind_scenes(&scenes);
    s.bind_live_catalog(&live);
    g.bind_live_catalog(&live);
    fx.catalog.sync_catalog_revision(17);
    s.invalidate_song_cache();
    s.invalidate_song_cache();
    const auto gen = scenes.enter_root("SongSelectScene", fx.ss_root, true);
    s.attach_scene(fx.ss_node, fx.ss_root, true, gen);
    scenes.post_enter(gen);
    ARK_CHECK(scenes.observe_running(fx.ss_root, true, true));
    scenes.set_focus({1, false, true});
    LaunchSpec spec;
    spec.song_id = "fairytale";
    spec.expected_scene_generation = gen;
    core::ModManifest manifest;
    manifest.id = "a13.queued";
    manifest.capabilities = ARK_CAP_SONG_SELECT;
    auto owner = core::issue_owner(manifest, core::Backend::Lua);
    {
        core::OwnerScope scope(owner);
        std::string explanation;
        ARK_CHECK(s.request_launch(spec, explanation));
        ARK_CHECK(s.set_filter({.query = "Fairy"}));
    }
    owner->revoke();
    ARK_CHECK(s.get_filter().query.empty() && !s.launch_in_progress());
    ARK_CHECK(!live.resolve_song_ref({"fairytale"}).pinned_count);
    spec.idempotency_key = "first";
    std::string error;
    auto first = s.request_launch(spec, error);
    ARK_CHECK(first && s.request_launch(spec, error) == first);
    spec.difficulty = 0;
    ARK_CHECK(!s.request_launch(spec, error) && error == "idempotency_conflict");
    spec.difficulty = 2;
    spec.idempotency_key.clear();
    ARK_CHECK(!s.request_launch(spec, error) && error == "busy");
    s.advance_launch();
    ARK_CHECK(s.launch_status(first)->phase == RequestPhase::Preparing && fx.g_launched == 0);
    ARK_CHECK(s.select_pack("custom_pack"));
    ARK_CHECK(s.launch_status(first)->diagnostic == "superseded");
    ARK_CHECK(live.resolve_song_ref({"fairytale"}).pinned_count == 0);
    // Native onPackClick must also preempt queued background launches with user priority
    live.on_song_select_enter(fx.ss_node, gen);
    live.set_native_pack_interaction_observer([&](std::string_view pack_id, bool user_click) {
        s.observe_native_pack_change(pack_id, user_click);
    });
    const auto native_preempted = s.request_launch(spec, error);
    ARK_CHECK(native_preempted && live.resolve_song_ref({"fairytale"}).pinned_count == 1);
    live.handle_pack_click();
    ARK_CHECK(s.launch_status(native_preempted)->phase == RequestPhase::Cancelled &&
              s.launch_status(native_preempted)->diagnostic == "superseded" &&
              !s.current_selection().programmatic &&
              live.resolve_song_ref({"fairytale"}).pinned_count == 0);
    // Native list update changing selected_pack must also preempt queued background launches
    {
        const auto& base_b = ark::bindings::ResolvedBindings::baseline();
        alignas(8) uint8_t fake_list[4096]{};
        alignas(8) uint8_t fake_inner[1024]{};
        void* inner_ptr = fake_inner;
        int pack_a = 1, pack_b = 2;
        void* pack_ptr = &pack_a;
        void* handle_ptr = &inner_ptr;
        std::memcpy(fake_list + base_b.live_catalog.song_list_state_handle_offset, &handle_ptr, sizeof(handle_ptr));
        std::memcpy(fake_inner + base_b.live_catalog.song_list_selected_pack_offset, &pack_ptr, sizeof(pack_ptr));
        const auto ep_a = live.handle_list_update_pre(fake_list);
        live.handle_list_update_post(fake_list, nullptr, 2, 0, 0, 0, 0, nullptr, false, 0, ep_a);
        const auto list_preempted = s.request_launch(spec, error);
        ARK_CHECK(list_preempted);
        const auto ep_b = live.handle_list_update_pre(fake_list);
        pack_ptr = &pack_b;
        std::memcpy(fake_inner + base_b.live_catalog.song_list_selected_pack_offset, &pack_ptr, sizeof(pack_ptr));
        live.handle_list_update_post(fake_list, nullptr, 2, 0, 0, 0, 0, nullptr, false, 0, ep_b);
        ARK_CHECK(s.launch_status(list_preempted)->phase == RequestPhase::Cancelled &&
                  s.launch_status(list_preempted)->diagnostic == "superseded");
    }
    live.set_native_pack_interaction_observer({});
    auto second = s.request_launch(spec, error);
    ARK_CHECK(s.cancel_launch(second) == RequestCancel::Cancelled);
    ARK_CHECK(s.launch_status(second)->phase == RequestPhase::Cancelled);
    auto third = s.request_launch(spec, error);
    ARK_CHECK(s.set_difficulty(0));
    scenes.set_focus({1, false, false});
    s.advance_launch();
    ARK_CHECK(s.launch_status(third)->phase == RequestPhase::Cancelled && fx.g_launched == 0);
    auto fourth = s.request_launch(spec, error);
    const auto home = scenes.enter_root("MainMenuScene", 155, true);
    s.detach_scene(fx.ss_node);
    s.advance_launch();
    ARK_CHECK(s.launch_status(fourth)->phase == RequestPhase::Cancelled);
    auto stale = s.request_launch(spec, error);
    ARK_CHECK(stale && s.launch_status(stale)->phase == RequestPhase::Failed);
    spec.expected_scene_generation = home;
    scenes.post_enter(home);
    ARK_CHECK(scenes.observe_running(155, true, true));
    spec.asset_version = "retired";
    auto invalid = s.request_launch(spec, error);
    ARK_CHECK(s.launch_status(invalid)->diagnostic == "stale_revision");
    spec.asset_version = "official";
    auto revoked = core::issue_owner(manifest, core::Backend::Lua);
    {
        core::OwnerScope scope(revoked);
        LaunchSpec other = spec;
        other.song_id = "grievouslady";
        ARK_CHECK(s.request_launch(other, error));
    }
    s.advance_launch();
    ARK_CHECK(s.launch_in_progress() && fx.retry_fallback_calls == 1);
    revoked->revoke();
    ARK_CHECK(!s.launch_in_progress() && !live.resolve_song_ref({"grievouslady"}).pinned_count);
    const auto submitted = s.request_launch(spec, error);
    s.advance_launch();
    ARK_CHECK(fx.retry_fallback_calls == 2 && !g.run_snapshot().run_id);
    ARK_CHECK(s.launch_status(submitted)->phase == RequestPhase::AwaitingConfirmation);
    ARK_CHECK(s.cancel_launch(submitted) == RequestCancel::TooLate);
    ARK_CHECK(!s.request_launch(spec, error) && !s.launch_song("fairytale", 2));
    alignas(16) std::array<char, 65536> game{};
    auto generation = scenes.enter_root("GameScene", 156, true);
    g.attach_game_scene(game.data(), "fairytale", 2);
    g.mark_gameplay_entered(game.data());
    s.observe_gameplay_entry(game.data());
    ARK_CHECK(s.launch_status(submitted)->phase == RequestPhase::AwaitingConfirmation);
    g.bind_scene_root(game.data(), 156, generation);
    s.observe_gameplay_entry(game.data());
    const auto status = s.launch_status(submitted);
    ARK_CHECK(status && status->phase == RequestPhase::Succeeded && s.session_snapshot().attributed());
    ARK_CHECK(status->target.root_generation == generation && status->target.run_id == g.run_snapshot().run_id);
    ARK_CHECK(status->target.catalog_revision == 17 && status->target.asset_version == "official");
    ARK_CHECK(status->target.asset_revision == 17 && status->target.provider == "official");
    g.detach_game_scene(game.data());
    ARK_CHECK(!live.resolve_song_ref({"fairytale"}).pinned_count);
    const auto result = scenes.enter_root("NormalGameResultScene", 157, true);
    scenes.post_enter(result);
    ARK_CHECK(scenes.observe_running(157, true, true));
    ARK_CHECK(s.retry_last_song() && fx.retry_fallback_calls == 3);
    const auto retry = s.last_launch_request_id();
    ARK_CHECK(retry && retry != submitted);
    g.attach_game_scene(game.data(), "sayonarahatsukoi", 2);
    g.mark_gameplay_entered(game.data());
    s.observe_gameplay_entry(game.data());
    ARK_CHECK(s.launch_status(retry)->phase == RequestPhase::Unconfirmed && !s.session_snapshot().attributed());
    g.detach_game_scene(game.data());
    g.bind_live_catalog(nullptr);
    s.bind_live_catalog(nullptr);
    s.bind_scenes(nullptr);
}

void test_a13_chart_studio_lua_and_isolation() {
    using namespace ark::runtime;
    SongSelectResultsFixture fx("a13_studio");
    TweenEngine tweens(fx.bridge);
    SceneLifecycleService scenes(fx.resolver, fx.hook_reg, fx.bridge, tweens);
    ProtectedRunIsolation isolation;
    // Simulate only the game's custom SongDatabase publication. Pin, policy,
    // Lua bindings, dispatcher, submit, entry and retry all use the real services.
    struct HostCatalog : LiveCatalogService {
        using LiveCatalogService::LiveCatalogService;
        bool applied = false;
        std::string revision = "v1";
        ResolvedSongSnapshot resolve_song_ref(const LogicalSongRef& ref) const override {
            auto snap = LiveCatalogService::resolve_song_ref(ref);
            if (snap.found) {
                snap.origin = CatalogSongOrigin::Custom;
                snap.provider_mod_id = "ark.chart_studio";
                snap.asset_revision = revision;
                snap.native_state = applied ? CatalogNativeApplyState::Applied : CatalogNativeApplyState::Pending;
                snap.playable = applied;
            }
            return snap;
        }
    } live(nullptr, &fx.catalog);
    auto& s = fx.ss_svc;
    auto& g = fx.gctx;
    s.detach_scene(fx.ss_node);
    s.bind_scenes(&scenes);
    s.bind_live_catalog(&live);
    s.bind_isolation(&isolation);
    g.bind_live_catalog(&live);
    const auto home = scenes.enter_root("MainMenuScene", fx.ss_root, true);
    scenes.post_enter(home);
    scenes.set_focus({1, false, false});
    ARK_CHECK(scenes.observe_running(fx.ss_root, true, true));
    TestLuaBindings sb;
    sb.live_catalog = &live;
    sb.catalog = &fx.catalog;
    sb.gameplay = &g;
    sb.song_select = &s;
    sb.scenes = &scenes;
    sb.isolator = &isolation;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    TestLuaHost lua(std::move(sb));
    const char* owner = "ark.chart_studio";
    lua.set_mod_capabilities(owner, ARK_CAP_SONG_SELECT | ARK_CAP_CUSTOM_CHART | ARK_CAP_HUD_OVERLAY);
    lua.set_mod_experimental_apis(owner, true);
    auto script = [&](std::string code) {
        std::string error;
        const bool ok = lua.execute_script(owner, 0, code, &error);
        if (!ok) std::cerr << error << '\n';
        return ok;
    };
    const auto source = files::read_text_file(std::filesystem::path(__FILE__).parent_path().parent_path() /
                                                "examples/ark.chart_studio/bridge/launch.lua");
    ARK_CHECK(!source.empty() && script("studio = (function()\n" + source + "\nend)()\n"
            "assert(ark.scenes.is_ready() and ark.scenes.is_interactive())\n"
            "assert(not studio.capture('fairytale', 2))\n"));
    live.applied = true;
    ARK_CHECK(script("target = assert(studio.capture('fairytale', 2)); assert(studio.submit(target)); "
                     "assert(studio.cancel()); assert(studio.poll().phase == 'cancelled')"));
    isolation.available = false;
    ARK_CHECK(script("assert(studio.submit(target))"));
    s.advance_launch();
    ARK_CHECK(script("local r = assert(studio.poll()); assert(r.phase == 'failed' and r.song_id == 'fairytale' and "
                     "r.provider == 'ark.chart_studio' and r.asset_revision == 'v1' and "
                     "r.source_generation == ark.scenes.generation())") && fx.retry_fallback_calls == 0);
    isolation.available = true;
    ARK_CHECK(script("assert(studio.submit(target))"));
    s.advance_launch();
    ARK_CHECK(script("local ok, e = studio.cancel(); assert(not ok and e == 'too_late'); assert(not studio.poll())"));
    alignas(16) std::array<char, 65536> game{};
    auto generation = scenes.enter_root("GameScene", 200, true);
    g.attach_game_scene(game.data(), "fairytale", 2);
    g.bind_scene_root(game.data(), 200, generation);
    g.mark_gameplay_entered(game.data());
    s.observe_gameplay_entry(game.data());
    ARK_CHECK(script(R"(
        local receipt = assert(studio.poll())
        local run = assert(ark.play.current_run())
        assert(receipt.phase == "succeeded" and run.attributed and run.run_id == receipt.run_id)
        assert(run.request_id == receipt.request_id and receipt.scene_generation == ark.scenes.generation())
        assert(run.asset_revision == "v1" and receipt.asset_revision == "v1")
    )"));
    g.detach_game_scene(game.data());
    const auto result = scenes.enter_root("NormalGameResultScene", 201, true);
    scenes.post_enter(result);
    ARK_CHECK(scenes.observe_running(201, true, true));
    ARK_CHECK(s.retry_last_song());
    const auto retry = s.last_launch_request_id();
    live.revision = "v2";
    g.attach_game_scene(game.data(), "fairytale", 2);
    g.mark_gameplay_entered(game.data());
    s.observe_gameplay_entry(game.data());
    ARK_CHECK(s.launch_status(retry)->phase == RequestPhase::Unconfirmed);
    ARK_CHECK(s.launch_status(retry)->diagnostic == "asset_changed");
    g.detach_game_scene(game.data());

    // Owning mod holding exclusive close_on_gameplay WebView curtain may launch while
    // SceneSnapshot remains blocked=WebView; other mods and modal/background blocks stay blocked.
    const auto menu2 = scenes.enter_root("MainMenuScene", fx.ss_root, true);
    scenes.post_enter(menu2);
    scenes.set_focus({1, false, false});
    ARK_CHECK(scenes.observe_running(fx.ss_root, true, true));
    scenes.set_web_focus(1, "ark.chart_studio");
    ARK_CHECK(!scenes.scene_snapshot().interactive && scenes.scene_snapshot().blocked == FocusBlock::WebView);
    ARK_CHECK(scenes.is_launch_interactive_for("ark.chart_studio"));
    ARK_CHECK(!scenes.is_launch_interactive_for("other.mod"));
    ARK_CHECK(!scenes.is_launch_interactive_for(""));
    scenes.set_focus({1, false, true}); // native modal still blocks even the curtain owner
    ARK_CHECK(!scenes.is_launch_interactive_for("ark.chart_studio"));
    scenes.set_focus({1, false, false});
    live.revision = "v1";
    ARK_CHECK(script("target = assert(studio.capture('fairytale', 2)); assert(studio.submit(target))"));
    const int before_curtain_calls = fx.retry_fallback_calls;
    s.advance_launch();
    ARK_CHECK(fx.retry_fallback_calls == before_curtain_calls + 1);
    scenes.set_web_focus(0);

    s.bind_live_catalog(nullptr);
    s.bind_scenes(nullptr);
    s.bind_isolation(nullptr);
    g.bind_live_catalog(nullptr);
}

ARK_REGISTER_TEST(audio_catalog, test_a13_scene_edges_mount_and_native_generation);
ARK_REGISTER_TEST(audio_catalog, test_a13_launch_priority_cancel_and_attribution);
ARK_REGISTER_TEST(audio_catalog, test_a13_chart_studio_lua_and_isolation);
ARK_REGISTER_TEST(audio_catalog, test_custom_chart_service_merge_and_sandbox);
ARK_REGISTER_TEST(audio_catalog, test_aff_document_parse_and_roundtrip_serialize);
ARK_REGISTER_TEST(audio_catalog, test_catalog_service_unlocks_and_lua_sdk);
ARK_REGISTER_TEST(audio_catalog, test_song_select_service_takeover_and_play_launch_lua);
ARK_REGISTER_TEST(audio_catalog, test_offline_history_grades_and_persistence);
ARK_REGISTER_TEST(audio_catalog, test_result_destinations_and_retry);
ARK_REGISTER_TEST(audio_catalog, test_history_commit_failures);
ARK_REGISTER_TEST(audio_catalog, test_pack_song_select_view_model_and_overrides);
ARK_REGISTER_TEST(audio_catalog, test_rejected_launch_preserves_selection_and_history);
ARK_REGISTER_TEST(audio_catalog, test_launch_revalidates_after_callbacks);
ARK_REGISTER_TEST(audio_catalog, test_launch_preserves_newer_user_writes);
ARK_REGISTER_TEST(audio_catalog, test_launch_cancellation_and_synchronous_entry);
ARK_REGISTER_TEST(audio_catalog, test_launch_request_attribution_and_reentry);
ARK_REGISTER_TEST(audio_catalog, test_launch_and_blank_carrier_do_not_share_entry);
ARK_REGISTER_TEST(audio_catalog, test_native_launch_preview_and_confirmed_retry);
ARK_REGISTER_TEST(audio_catalog, test_result_scene_layout_dispatch);
ARK_REGISTER_TEST(audio_catalog, test_offline_play_launch_cutscene_and_independent_results);
ARK_REGISTER_TEST(audio_catalog, test_catalog_pack_order_and_ownership);
ARK_REGISTER_TEST(audio_catalog, test_native_pack_position);
ARK_REGISTER_TEST(audio_catalog, test_live_catalog_pack_vfs_cleanup_and_concurrent_reads);
ARK_REGISTER_TEST(audio_catalog, test_live_song_hot_update_song_select_launch_and_failure_rollback);
ARK_REGISTER_TEST(audio_catalog, test_live_catalog_atomic_transactions_patch_validation_and_undo);

} // namespace ark::tests
