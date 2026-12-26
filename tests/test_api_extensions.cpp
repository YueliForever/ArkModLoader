#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_audio_fixtures.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_nodes.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "ark/core/core_facets.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "chart_service/catalog_service.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "data/zip_archive.hpp"
#include "game/views.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_timing_service.hpp"
#include "history_service/history_service.hpp"
#include "hook_service/hook_arbitration_service.hpp"
#include "i18n_theme_service/i18n_theme_service.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "ipc_service/ipc_jsonrpc.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/tween_engine.hpp"
#include "webview_service/webview_service.hpp"

namespace ark::tests {
namespace {

namespace fs = std::filesystem;

void write_text_file(const fs::path& p, std::string_view content) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void write_test_wav_16bit(const fs::path& p, uint32_t sample_rate, uint16_t channels, uint32_t frames) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    const uint32_t data_bytes = frames * channels * 2u;
    const uint32_t riff_size = 36u + data_bytes;
    const uint32_t byte_rate = sample_rate * channels * 2u;
    const uint16_t block_align = static_cast<uint16_t>(channels * 2u);
    auto write_u16 = [&](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    auto write_u32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };

    out.write("RIFF", 4);
    write_u32(riff_size);
    out.write("WAVE", 4);
    out.write("fmt ", 4);
    write_u32(16u);
    write_u16(1u); // PCM
    write_u16(channels);
    write_u32(sample_rate);
    write_u32(byte_rate);
    write_u16(block_align);
    write_u16(16u);
    out.write("data", 4);
    write_u32(data_bytes);

    constexpr double kTwoPi = 6.283185307179586;
    for (uint32_t i = 0; i < frames; ++i) {
        const double env = (i < frames / 2u) ? 0.25 : 0.90;
        const double s = env * std::sin(kTwoPi * 440.0 * static_cast<double>(i) / static_cast<double>(sample_rate));
        const int16_t pcm = static_cast<int16_t>(std::clamp(s, -1.0, 1.0) * 32000.0);
        for (uint16_t ch = 0; ch < channels; ++ch) {
            out.write(reinterpret_cast<const char*>(&pcm), 2);
        }
    }
}

bool has_png_signature_and_dimensions(const fs::path& p, uint32_t expected_w, uint32_t expected_h) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() < 33u) return false;
    static constexpr uint8_t kSig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    if (std::memcmp(bytes.data(), kSig, 8) != 0) return false;
    if (std::memcmp(bytes.data() + 12, "IHDR", 4) != 0) return false;
    const uint32_t w = (uint32_t(bytes[16]) << 24) | (uint32_t(bytes[17]) << 16) | (uint32_t(bytes[18]) << 8) | bytes[19];
    const uint32_t h = (uint32_t(bytes[20]) << 24) | (uint32_t(bytes[21]) << 16) | (uint32_t(bytes[22]) << 8) | bytes[23];
    if (w != expected_w || h != expected_h) return false;
    static constexpr uint8_t kIend[8] = {'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82};
    return std::memcmp(bytes.data() + bytes.size() - 8, kIend, 8) == 0;
}

} // namespace

// -----------------------------------------------------------------------------
// 1. VFS Glob/Prefix/Exact Rewrite Rules, Protected Paths, Anti-Loop & list_assets
// -----------------------------------------------------------------------------
void test_vfs_rewrite_rules_protection_and_list_assets() {
    using namespace ark::core;
    using namespace ark::runtime;

    const files::ScopedTempDir temp_root("vfs");
    const auto& tmp = temp_root.path();
    const fs::path custom_bg = tmp / "my_bg.jpg";
    const fs::path custom_track = tmp / "my_track.png";
    const fs::path mounted_dir = tmp / "dir_bg";
    write_text_file(custom_bg, "bg-bytes");
    write_text_file(custom_track, "track-bytes");
    write_text_file(mounted_dir / "custom_one.jpg", "c1");
    write_text_file(mounted_dir / "sub" / "nested.png", "c2");

    VirtualFileSystem vfs(nullptr);

    // Glob matcher unit checks
    ARK_CHECK(VirtualFileSystem::glob_match("img/bg/1080/*.jpg", "img/bg/1080/single_light.jpg"));
    ARK_CHECK(!VirtualFileSystem::glob_match("img/bg/1080/*.jpg", "img/bg/1080/sub/single_light.jpg"));
    ARK_CHECK(VirtualFileSystem::glob_match("img/bg/**/*.jpg", "img/bg/1080/sub/single_light.jpg"));
    ARK_CHECK(VirtualFileSystem::glob_match("img/track_?.png", "img/track_1.png"));
    ARK_CHECK(!VirtualFileSystem::glob_match("img/track_?.png", "img/track_12.png"));

    // Protected paths MUST be refused
    std::string err;
    for (const char* blocked : {"songs/songlist", "songs/packlist", "songs/unlocks", "st3.db", "data/local.sqlite"}) {
        VfsRewriteRuleSpec bad;
        bad.mod_id = "mod.a:theme";
        bad.pattern = blocked;
        bad.target = custom_bg.generic_string();
        ARK_CHECK(vfs.add_rewrite_rule(bad, &err) == 0u);
    }

    // Glob rewrite rule with excludes + scene filter
    VfsRewriteRuleSpec bg_rule;
    bg_rule.mod_id = "mod.a:bg";
    bg_rule.priority = 10;
    bg_rule.match_mode = VfsRewriteMatchMode::Glob;
    bg_rule.pattern = "img/bg/**/*.jpg";
    bg_rule.target = custom_bg.generic_string();
    bg_rule.excludes = {"img/bg/1080/keep_me.jpg"};
    bg_rule.scene_filters = {"GameScene"};
    const uint64_t bg_id = vfs.add_rewrite_rule(bg_rule, &err);
    ARK_CHECK(bg_id != 0u);

    // Scene mismatch -> not applied
    vfs.set_active_scene("SongSelect");
    ARK_CHECK(!vfs.resolve("img/bg/1080/base_light.jpg").has_value());

    // Scene matches -> applied, except excluded path
    vfs.set_active_scene("GameScene");
    auto r1 = vfs.resolve("img/bg/1080/base_light.jpg");
    ARK_CHECK(r1.has_value() && r1->host_path == custom_bg.generic_string());
    ARK_CHECK(!vfs.resolve("img/bg/1080/keep_me.jpg").has_value());

    // Exact file mount beats rewrite rule at equal priority
    ARK_CHECK(vfs.mount_file("mod.b", 10, "img/bg/1080/base_light.jpg", custom_track.generic_string()));
    auto r2 = vfs.resolve("img/bg/1080/base_light.jpg");
    ARK_CHECK(r2.has_value() && r2->host_path == custom_track.generic_string());

    // Virtual alias + anti-loop flag (allow_rewrite_rules = false)
    VfsRewriteRuleSpec alias_rule;
    alias_rule.mod_id = "mod.a:alias";
    alias_rule.priority = 20;
    alias_rule.match_mode = VfsRewriteMatchMode::Prefix;
    alias_rule.pattern = "img/tracks";
    alias_rule.target = "vfs://img/track_dark.png";
    const uint64_t alias_id = vfs.add_rewrite_rule(alias_rule, &err);
    ARK_CHECK(alias_id != 0u);
    auto r_alias = vfs.resolve("img/tracks/light.png", true);
    ARK_CHECK(r_alias.has_value() && r_alias->is_virtual_alias && r_alias->host_path == "img/track_dark.png");
    ARK_CHECK(!vfs.resolve("img/tracks_other.png", true).has_value()); // directory boundary preserved
    ARK_CHECK(!vfs.resolve("img/tracks/light.png", false).has_value()); // anti-loop skips rewrite rules

    // Cross-mod removal rejected; owner removal & scoped clear work
    ARK_CHECK(!vfs.remove_rewrite_rule("mod.other", bg_id));
    ARK_CHECK(vfs.remove_rewrite_rule("mod.a", bg_id));
    ARK_CHECK(vfs.clear_rewrite_scope("mod.a:alias") == 1u);
    ARK_CHECK(vfs.rewrite_rule_count() == 0u);

    // list_assets merges mock APK lister + VFS mounts + ext filter + non-recursive
    ARK_CHECK(vfs.mount_directory("mod.a", 10, "img/bg", mounted_dir.generic_string()));
    vfs.set_apk_asset_lister([](std::string_view, bool, const std::function<bool(std::string_view)>& emit) {
        (void)emit("img/bg/stock_light.jpg");
        (void)emit("img/bg/sub/stock_nested.jpg");
        (void)emit("img/bg/readme.txt");
    });

    VfsListOptions non_rec{};
    non_rec.recursive = false;
    non_rec.extensions = {".jpg"};
    const auto top_jpgs = vfs.list_assets("img/bg", non_rec);
    ARK_CHECK(top_jpgs.size() == 2u);
    ARK_CHECK(std::find(top_jpgs.begin(), top_jpgs.end(), "img/bg/custom_one.jpg") != top_jpgs.end());
    ARK_CHECK(std::find(top_jpgs.begin(), top_jpgs.end(), "img/bg/stock_light.jpg") != top_jpgs.end());

    // Lua binding round-trip
    TestLuaBindings binds;
    binds.vfs = &vfs;
    TestLuaHost lua(binds);
    lua.set_mod_capabilities("demo.vfs", ARK_CAP_VFS_OVERLAY);
    std::string lua_err;
    const std::string script =
        "local id, e = ark.vfs.add_rewrite_rule('bg', 'img/bg/*.jpg', '" + custom_bg.generic_string() +
        "', { priority = 50, match_mode = 'glob', scenes = {'GameScene'} })\n"
        "assert(id and id > 0 and e == nil)\n"
        "local bad_id, bad_e = ark.vfs.add_rewrite_rule('bg', 'songs/songlist', '" + custom_bg.generic_string() + "')\n"
        "assert(bad_id == nil and type(bad_e) == 'string')\n"
        "local assets = ark.vfs.list_assets('img/bg', { recursive = true, ext = {'.jpg', '.png'} })\n"
        "assert(#assets >= 4)\n"
        "assert(ark.vfs.remove_rewrite_rule(id) == true)\n"
        "assert(ark.vfs.clear_rewrite_scope('bg') == 0)\n";
    ARK_CHECK(lua.execute_script("demo.vfs", 10, script, &lua_err));
}

// -----------------------------------------------------------------------------
// 2. Catalog Extended Metadata, resolve_bg_path & Custom Categories
// -----------------------------------------------------------------------------
void test_catalog_extended_metadata_bg_resolution_and_categories() {
    using namespace ark::runtime;

    const std::string songlist_json = R"({
      "songs": [
        {
          "id": "demo_song",
          "title_localized": {"en": "Demo Song", "ja": "デモ曲"},
          "artist": "Composer",
          "bpm": "180",
          "bpm_base": 180.0,
          "set": "demo_pack",
          "side": 1,
          "bg": "single_conflict",
          "bg_inverse": "single_light",
          "bg_daynight": {"day": "day_bg", "night": "night_bg"},
          "source_localized": {"en": "Arcaea"},
          "search_title": {"en": ["demo", "song"]},
          "search_artist": {"en": ["composer"]},
          "remote_dl": true,
          "world_unlock": true,
          "byd_local_unlock": true,
          "no_stream": true,
          "date": 1700000000,
          "version": "5.10",
          "audioPreview": 12000,
          "audioPreviewEnd": 32000,
          "difficulties": [
            {"ratingClass": 2, "rating": 10, "ratingPlus": true, "chartDesigner": "CD", "jacketDesigner": "JD"},
            {
              "ratingClass": 3, "rating": 11, "chartDesigner": "BYD CD", "jacketDesigner": "BYD JD",
              "bg": "byd_special", "bg_inverse": "byd_inv",
              "title_localized": {"en": "Demo BYD"}, "artist": "BYD Artist",
              "jacket_night": "night_jacket", "date": 1710000000, "version": "6.0", "hidden_until": "always"
            }
          ]
        }
      ]
    })";
    const std::string packlist_json = R"({
      "packs": [
        {
          "id": "demo_pack",
          "section": "mainstory",
          "img": "pack_demo.png",
          "cutout_pack_image": true,
          "is_extend_pack": true,
          "plus_character": 5,
          "name_localized": {"en": "Demo Pack"},
          "description_localized": {"en": "Pack Desc"}
        }
      ]
    })";

    CatalogService catalog;
    catalog.set_asset_reader([&](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/songlist") return songlist_json;
        if (p == "songs/packlist") return packlist_json;
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    const auto song = catalog.get_song("demo_song");
    ARK_CHECK(song.has_value());
    ARK_CHECK(song->bg_inverse == "single_light");
    ARK_CHECK(song->bg_day == "day_bg" && song->bg_night == "night_bg");
    ARK_CHECK(song->remote_dl && song->world_unlock && song->byd_local_unlock && song->no_stream);
    ARK_CHECK(song->version == "5.10" && song->date == 1700000000);
    ARK_CHECK(song->source_localized.at("en") == "Arcaea");
    ARK_CHECK(song->search_title.at("en").size() == 2u);
    ARK_CHECK(song->difficulties.size() == 2u);
    ARK_CHECK(song->difficulties[1].bg == "byd_special");
    ARK_CHECK(song->difficulties[1].bg_inverse == "byd_inv");
    ARK_CHECK(song->difficulties[1].artist == "BYD Artist");
    ARK_CHECK(song->difficulties[1].hidden_until == "always");

    const auto pack = catalog.get_pack("demo_pack");
    ARK_CHECK(pack.has_value());
    ARK_CHECK(pack->section == "mainstory" && pack->img == "pack_demo.png");
    ARK_CHECK(pack->cutout_pack_image && pack->is_extend_pack && pack->plus_character == 5);

    // resolve_bg_path precedence
    CatalogBgResolveOptions opts{};
    opts.resolution = "1080";
    ARK_CHECK(catalog.resolve_bg_path("demo_song", 3, opts) == std::optional<std::string>("img/bg/1080/byd_special.jpg"));
    opts.prefer_inverse = true;
    ARK_CHECK(catalog.resolve_bg_path("demo_song", 3, opts) == std::optional<std::string>("img/bg/1080/byd_inv.jpg"));
    opts.prefer_inverse = false;
    opts.night = true;
    ARK_CHECK(catalog.resolve_bg_path("demo_song", 2, opts) == std::optional<std::string>("img/bg/1080/night_bg.jpg"));
    opts.night = false;
    opts.resolution = "720";
    ARK_CHECK(catalog.resolve_bg_path("demo_song", 2, opts) == std::optional<std::string>("img/bg/720/day_bg.jpg"));

    // Custom categories CRUD + ownership + unregister_mod
    std::string err;
    CatalogCustomCategory cat{};
    cat.id = "practice_favs";
    cat.owner_mod_id = "mod.prac";
    cat.title_fallback = "Practice Favorites";
    cat.order = 10;
    cat.accent_color = "#9A7CFF";
    ARK_CHECK(catalog.define_custom_category(cat, &err));
    const auto listed = catalog.list_custom_categories();
    ARK_CHECK(listed.size() == 1u && listed[0].title_localized.at("en") == "Practice Favorites");

    CatalogCustomCategory hijack = cat;
    hijack.owner_mod_id = "mod.other";
    ARK_CHECK(!catalog.define_custom_category(hijack, &err));
    ARK_CHECK(!catalog.remove_custom_category("mod.other", "practice_favs"));
    catalog.unregister_mod("mod.prac");
    ARK_CHECK(catalog.list_custom_categories().empty());
}

// -----------------------------------------------------------------------------
// 3. Multi-Diff LiveCatalogService + Pack Lifecycle (update/move/cover/cascade)
// -----------------------------------------------------------------------------
void test_live_catalog_multi_diff_and_pack_lifecycle() {
    using namespace ark::core;
    using namespace ark::runtime;

    const files::ScopedTempDir temp_root("live_cat");
    const auto& tmp = temp_root.path();
    const fs::path song_dir = tmp / "custom_multi";
    const fs::path pack_cover = tmp / "pack_cover.png";
    write_text_file(song_dir / "0.aff", "AudioOffset:0\n-\ntiming(0,120.00,4.00);\n");
    write_text_file(song_dir / "2.aff", "AudioOffset:0\n-\ntiming(0,180.00,4.00);\n");
    write_text_file(song_dir / "3.aff", "AudioOffset:0\n-\ntiming(0,200.00,4.00);\n");
    write_text_file(song_dir / "base.jpg", "jbase");
    write_text_file(song_dir / "3.jpg", "jbyd");
    write_text_file(song_dir / "base.ogg", "abase");
    write_text_file(song_dir / "3.ogg", "abyd");
    write_text_file(song_dir / "preview.ogg", "aprev");
    write_text_file(song_dir / "bg_byd.jpg", "bgbyd");
    write_text_file(pack_cover, "pngbytes");

    VirtualFileSystem vfs(nullptr);
    CatalogService catalog;
    catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/songlist") return R"({"songs":[{"id":"official_sayonara","set":"base","title_localized":{"en":"Official"}}]})";
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}}]})";
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());
    OnlineSyncIsolator isolator;
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator);
    int song_select_scene = 0;
    int other_scene = 0;
    alignas(8) uint8_t song_list[4096]{};
    live.handle_list_update_post(song_list, nullptr, 2, 0, 0, 0, 0, nullptr, false, 0);
    ARK_CHECK(!live.status().has_active_list_view);
    live.on_song_select_enter(&song_select_scene);
    live.handle_list_update_post(song_list, nullptr, 2, 0, 0, 0, 0, nullptr, false, 0);
    live.on_song_select_exit(&other_scene);
    ARK_CHECK(live.status().has_active_list_view);
    live.on_song_select_exit(&song_select_scene);
    live.handle_list_update_post(song_list, nullptr, 2, 0, 0, 0, 0, nullptr, false, 0);
    ARK_CHECK(!live.status().has_active_list_view);
    live.on_song_select_enter(&other_scene);
    ARK_CHECK(!live.status().has_active_list_view);

    // Regression check: SongListLayer::updateSongList crashes with OOB read if rows > m_cells.size().
    // Verify cell_pool_size() and clamp_list_rows_to_cell_pool() clamp cleanly to m_cells capacity.
    {
        const auto& base_bindings = ark::bindings::ResolvedBindings::baseline();
        const size_t pool_off = base_bindings.live_catalog.song_list_state_handle_offset + sizeof(void*);
        void* fake_cells[3] = {reinterpret_cast<void*>(0x1110), reinterpret_cast<void*>(0x2220),
                               reinterpret_cast<void*>(0x3330)};
        uintptr_t vec_hdr[3] = {reinterpret_cast<uintptr_t>(fake_cells),
                                reinterpret_cast<uintptr_t>(fake_cells + 3),
                                reinterpret_cast<uintptr_t>(fake_cells + 3)};
        std::memcpy(song_list + pool_off, vec_hdr, sizeof(vec_hdr));
        ARK_CHECK(ark::bindings::SongListLayerView(song_list, base_bindings).cell_pool_size() == 3);

        LiveCatalogService::ListRow input_rows[5] = {
            {reinterpret_cast<void*>(0xA001), 2, 0},
            {reinterpret_cast<void*>(0xA002), 2, 0},
            {reinterpret_cast<void*>(0xA003), 2, 0},
            {reinterpret_cast<void*>(0xA004), 2, 0},
            {reinterpret_cast<void*>(0xA005), 2, 0},
        };
        struct {
            LiveCatalogService::ListRow* b;
            LiveCatalogService::ListRow* e;
            LiveCatalogService::ListRow* c;
        } row_vec{input_rows, input_rows + 5, input_rows + 5};
        std::vector<LiveCatalogService::ListRow> clamped;
        ARK_CHECK(live.clamp_list_rows_to_cell_pool(song_list, &row_vec, clamped));
        ARK_CHECK(clamped.size() == 3);
        std::memset(song_list + pool_off, 0, sizeof(vec_hdr));
    }

    std::string err;
    LivePackSpec pack_a{};
    pack_a.owner_mod_id = "mod.mgr";
    pack_a.pack_id = "custom_pack_a";
    pack_a.pack_json = R"({"id":"custom_pack_a","name_localized":{"en":"Pack A"}})";
    pack_a.cover_path = pack_cover.generic_string();
    ARK_CHECK(live.hot_register_pack(pack_a, &err));

    LivePackSpec pack_b{};
    pack_b.owner_mod_id = "mod.mgr";
    pack_b.pack_id = "custom_pack_b";
    pack_b.pack_json = R"({"id":"custom_pack_b","name_localized":{"en":"Pack B"}})";
    ARK_CHECK(live.hot_register_pack(pack_b, &err));

    LiveSongSpec song{};
    song.owner_mod_id = "mod.mgr";
    song.song_id = "custom_multi_song";
    song.pack_id = "custom_pack_a";
    song.directory = song_dir.generic_string();
    song.song_json = R"({"id":"custom_multi_song","set":"custom_pack_a","extra":{"tags":["one","two"]},"title_localized":{"en":"Multi"},"difficulties":[{"ratingClass":0,"rating":3},{"ratingClass":2,"rating":9},{"ratingClass":3,"rating":11}]})";
    song.aff_files = {{0, "0.aff"}, {2, "2.aff"}, {3, "3.aff"}};
    song.jacket_files = {{3, "3.jpg"}};
    song.audio_files = {{3, "3.ogg"}};
    song.background_files = {{3, "bg_byd.jpg"}};
    song.preview_audio_filename = "preview.ogg";
    ARK_CHECK(live.hot_register_song(song, &err));

    TestLuaBindings bindings;
    bindings.catalog = &catalog;
    bindings.live_catalog = &live;
    TestLuaHost lua(bindings);
    ARK_CHECK(lua.execute_script("mod.mgr", 10, R"(
        local read = ark.catalog.read_record_json
        assert(ark.json.decode(read("song", "official_sayonara")).set == "base")
        assert(ark.json.decode(read("pack", "base")).name_localized.en == "Arcaea")
        local song = ark.json.decode(read("song", "custom_multi_song"))
        assert(song.set == "custom_pack_a" and song.extra.tags[2] == "two")
        assert(not read("invalid", "custom_multi_song") and not read("song", "missing"))
    )", &err));

    // Per-difficulty resolution checks
    const auto aff0 = live.resolve_custom_aff_path("custom_multi_song", 0);
    const auto aff3 = live.resolve_custom_aff_path("custom_multi_song", 3);
    const auto jkt2 = live.resolve_custom_jacket_path("custom_multi_song", 2, false);
    const auto jkt3 = live.resolve_custom_jacket_path("custom_multi_song", 3, false);
    const auto aud2 = live.resolve_custom_audio_path("custom_multi_song", 2, false);
    const auto aud3 = live.resolve_custom_audio_path("custom_multi_song", 3, false);
    const auto prev = live.resolve_custom_audio_path("custom_multi_song", 2, true);
    ARK_CHECK(aff0 && aff0->ends_with("/0.aff"));
    ARK_CHECK(aff3 && aff3->ends_with("/3.aff"));
    ARK_CHECK(jkt2 && jkt2->ends_with("/base.jpg"));
    ARK_CHECK(jkt3 && jkt3->ends_with("/3.jpg"));
    ARK_CHECK(aud2 && aud2->ends_with("/base.ogg"));
    ARK_CHECK(aud3 && aud3->ends_with("/3.ogg"));
    ARK_CHECK(prev && prev->ends_with("/preview.ogg"));
    ARK_CHECK(vfs.resolve("songs/custom_multi_song/bg_byd.jpg").has_value());

    // Pack cover & update
    ARK_CHECK(live.set_pack_cover("mod.mgr", "custom_pack_b", pack_cover.generic_string(), &err));
    LivePackUpdateSpec patch{};
    patch.owner_mod_id = "mod.mgr";
    patch.pack_id = "custom_pack_b";
    patch.pack_json = R"({"id":"custom_pack_b","name_localized":{"en":"Pack B Renamed"}})";
    patch.custom_category = std::string("my_cat");
    ARK_CHECK(live.hot_update_pack(patch, &err));

    // Move custom song: official targets refused, custom->custom succeeds
    ARK_CHECK(!live.move_custom_song("mod.mgr", "official_sayonara", "custom_pack_b", &err));
    ARK_CHECK(!live.move_custom_song("mod.mgr", "custom_multi_song", "base", &err));
    ARK_CHECK(live.move_custom_song("mod.mgr", "custom_multi_song", "custom_pack_b", &err));
    ARK_CHECK(live.get_custom_song_pack_id("custom_multi_song") == std::optional<std::string>("custom_pack_b"));

    ARK_CHECK(lua.execute_script("mod.mgr", 10, R"(
        local read = ark.catalog.read_record_json
        local song = ark.json.decode(read("song", "custom_multi_song"))
        assert(song.set == "custom_pack_b" and song.extra.tags[1] == "one")
        assert(ark.json.decode(read("pack", "custom_pack_b")).name_localized.en == "Pack B Renamed")
    )", &err));

    // Unregister non-empty pack refused without cascade_songs, succeeds with cascade_songs
    ARK_CHECK(!live.hot_unregister_pack("mod.mgr", "custom_pack_b", false, &err));
    ARK_CHECK(live.hot_unregister_pack("mod.mgr", "custom_pack_b", true, &err));
    ARK_CHECK(!live.get_custom_song_pack_id("custom_multi_song").has_value());
    ARK_CHECK(lua.execute_script("mod.mgr", 10, R"(
        assert(not ark.catalog.read_record_json("song", "custom_multi_song"))
        assert(not ark.catalog.read_record_json("pack", "custom_pack_b"))
    )", &err));
    ARK_CHECK(live.hot_unregister_pack("mod.mgr", "custom_pack_a", false, &err));
}

// -----------------------------------------------------------------------------
// 4. Platform Image Processing, Placeholder Cover, Toast & Protected Keys
// -----------------------------------------------------------------------------
void test_platform_image_processing_toast_and_key_guard() {
    using namespace ark::runtime;

    const files::ScopedTempDir temp_root("platform");
    const auto& tmp = temp_root.path();
    MainThreadDispatcher dispatcher(1);
    PlatformBridgeService bridge((tmp / "store").generic_string(), (tmp / "stage").generic_string(), nullptr, &dispatcher);

    // Toast via JNI dispatch
    std::string seen_toast;
    bool seen_long = false;
    PlatformBridgeService::JniDispatch jni{};
    jni.show_toast = [&](const std::string& msg, bool is_long) {
        seen_toast = msg;
        seen_long = is_long;
    };
    bridge.bind_jni_dispatch(std::move(jni));
    ARK_CHECK(bridge.show_toast("Practice Saved", true));
    ARK_CHECK(seen_toast == "Practice Saved" && seen_long);

    // Render placeholder cover via pure-C++ host fallback -> valid PNG with exact dimensions
    const fs::path placeholder_path = tmp / "stage" / "cover.png";
    PlaceholderCoverSpec cover{};
    cover.dst_path = placeholder_path.generic_string();
    cover.width = 128;
    cover.height = 160;
    cover.title = "Custom Pack";
    ImageProcessResult cover_res{};
    bool cover_called = false;
    const uint64_t r1 = bridge.render_placeholder_cover("mod.p", cover, [&](uint64_t, const ImageProcessResult& r) {
        cover_res = r;
        cover_called = true;
    });
    ARK_CHECK(r1 != 0u && !cover_called);
    for (int i = 0; i < 1000 && !cover_called; ++i) {
        bridge.drain_on_main_thread();
        if (!cover_called) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ARK_CHECK(cover_called && cover_res.ok && cover_res.width == 128 && cover_res.height == 160 && cover_res.bytes > 0u);
    ARK_CHECK(has_png_signature_and_dimensions(placeholder_path, 128, 160));

    // Resizing requires a codec backend, even when placeholder rendering is available.
    const fs::path out_small = tmp / "stage" / "resized.png";
    ImageProcessSpec resize{};
    resize.src_path = placeholder_path.generic_string();
    resize.dst_path = out_small.generic_string();
    resize.width = 64;
    resize.height = 64;
    resize.format = "jpeg";
    ImageProcessResult image_result{};
    unsigned image_calls = 0;
    (void)bridge.process_image("mod.p", resize, [&](uint64_t, const ImageProcessResult& r) {
        image_result = r;
        ++image_calls;
    });
    bridge.drain_on_main_thread();
    ARK_CHECK(image_calls == 1 && !image_result.ok && image_result.error.starts_with("UNSUPPORTED"));
    ARK_CHECK(image_result.width == 0 && image_result.height == 0 && image_result.bytes == 0);
    ARK_CHECK(!fs::exists(out_small));

    // Protected hardware keys MUST never be intercepted
    ARK_CHECK(PlatformBridgeService::is_protected_system_key(24));  // VOLUME_UP
    ARK_CHECK(PlatformBridgeService::is_protected_system_key(25));  // VOLUME_DOWN
    ARK_CHECK(PlatformBridgeService::is_protected_system_key(26));  // POWER
    ARK_CHECK(PlatformBridgeService::is_protected_system_key(164)); // VOLUME_MUTE
    ARK_CHECK(!PlatformBridgeService::is_protected_system_key(4));  // BACK
    ARK_CHECK(!PlatformBridgeService::is_protected_system_key(62)); // SPACE

    int key_cb_calls = 0;
    bridge.set_key_event_handler([&](const PlatformKeyEvent&) {
        if (!dispatcher.is_main_thread()) return false;
        ++key_cb_calls;
        return true;
    });
    PlatformKeyEvent vol{};
    vol.key_code = 24;
    vol.key_name = "VOLUME_UP";
    ARK_CHECK(!PlatformBridgeService::dispatch_native_key_event(vol));
    ARK_CHECK(key_cb_calls == 0);

    PlatformKeyEvent back{};
    back.key_code = 4;
    back.key_name = "BACK";
    ARK_CHECK(PlatformBridgeService::dispatch_native_key_event(back));
    ARK_CHECK(key_cb_calls == 1);

    // The UI thread can return before GL runs. A key that yielded to the
    // original window callback must not also invoke a script later.
    bool consumed = false;
    bool claimable = true;
    auto window_key = [&] {
        return PlatformBridgeService::post_native_key_event(back, [&] { return claimable; },
            [&](bool result) { consumed = result; });
    };
    ARK_CHECK(std::async(std::launch::async, window_key).get());
    ARK_CHECK(!consumed && key_cb_calls == 1);
    ARK_CHECK(dispatcher.drain() == 1 && consumed && key_cb_calls == 2);
    ARK_CHECK(dispatcher.post([] {}) != 0);
    ARK_CHECK(!std::async(std::launch::async, window_key).get());
    ARK_CHECK(dispatcher.drain() == 1 && key_cb_calls == 2);
    consumed = false;
    ARK_CHECK(std::async(std::launch::async, window_key).get());
    claimable = false;
    ARK_CHECK(dispatcher.drain() == 1 && !consumed && key_cb_calls == 2);
}

// -----------------------------------------------------------------------------
// 5. Input Block, Key Routing, Persistent Overlays, Toast & Interactive Slider
// -----------------------------------------------------------------------------
void test_input_block_key_routing_persistent_overlay_and_slider() {
    using namespace ark::core;
    using namespace ark::runtime;

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* scene_a = ops_raw->alloc_node("SongSelect");
    MockNode* scene_b = ops_raw->alloc_node("GameScene");
    scene_a->ignore_anchor = true;
    scene_b->ignore_anchor = true;
    CocosBridge ui(std::move(ops));

    DummyBinaryImage img;
    RttiResolver rtti(img);
    WritableVTableHookBackend backend;
    NativeHookRegistry hooks(&img, &backend);
    TouchRouterService tr(rtti, hooks, &ui);

    // Mock IPlatformInputPort tracking window input blocks
    struct MockPlatformInput final : IPlatformInputPort {
        bool bt = false, bb = false, bk = false;
        KeyEventHandler handler;
        bool set_window_input_block(bool t, bool b, bool k) override { bt = t; bb = b; bk = k; return true; }
        void set_key_event_handler(KeyEventHandler h) override { handler = std::move(h); }
    } plat;
    tr.bind_platform_input(&plat);

    // Persistent overlay survives scene_a -> scene_b transition and obeys scene filters
    const ArkNodeHandle root_a = ui.register_scene_root(scene_a, "SongSelect");
    ui.on_scene_entered(scene_a, root_a, "SongSelect");
    const ArkNodeHandle ov = ui.create_persistent_overlay("mod.hud", "practice_bar", 9100, false, {"GameScene"}, true);
    ARK_CHECK(ov != kInvalidNodeHandle && ui.is_persistent_node(ov));
    ARK_CHECK(ui.is_visible(ov) == std::optional<bool>(false)); // hidden on SongSelect

    // Create toast banner on active scene
    const ArkNodeHandle toast_h = ui.create_toast_banner("mod.hud", "Saved!", false, kInvalidNodeHandle);
    ARK_CHECK(toast_h != kInvalidNodeHandle && ui.is_valid(toast_h));

    // Scene transition: scene_a exits & cleans up, scene_b enters -> persistent overlay survives and becomes visible!
    ui.on_scene_will_exit(scene_a);
    (void)ui.cleanup_scene(scene_a, true);
    ARK_CHECK(ui.is_valid(ov));      // persistent node survived!
    ARK_CHECK(!ui.is_valid(toast_h)); // non-persistent toast cleaned up!

    const ArkNodeHandle root_b = ui.register_scene_root(scene_b, "GameScene");
    ui.on_scene_entered(scene_b, root_b, "GameScene");
    ARK_CHECK(ui.is_valid(ov));
    ARK_CHECK(ui.is_visible(ov) == std::optional<bool>(true));
    ARK_CHECK(ui.set_persistent_overlay_scene_list("mod.hud", "practice_bar", {"all"}));

    // Slider creation + TouchRouter drag step snapping
    SliderSpec sl{};
    sl.x = 200.0f;
    sl.y = 100.0f;
    sl.width = 200.0f; // spans [100..300]
    sl.height = 30.0f;
    sl.min_value = 0.0f;
    sl.max_value = 100.0f;
    sl.initial_value = 20.0f;
    sl.step = 10.0f;
    const ArkNodeHandle slider_h = ui.create_slider("mod.hud", root_b, sl);
    ARK_CHECK(slider_h != kInvalidNodeHandle);
    ARK_CHECK(ui.get_slider_value(slider_h).has_value() && std::fabs(*ui.get_slider_value(slider_h) - 20.0f) < 0.01f);

    float last_val = -1.0f;
    int last_phase = -1;
    const uint64_t drag_id = tr.bind_slider("mod.hud", slider_h, {sl.x, sl.y, sl.width, sl.height}, false,
                                            [&](float v, int ph) { last_val = v; last_phase = ph; });
    ARK_CHECK(drag_id != 0u);
    ARK_CHECK(tr.dispatch_design_touch(0, 250.0f, 100.0f)); // 75% across [100..300] -> 75 -> snaps to 80
    ARK_CHECK(last_phase == 0 && std::fabs(last_val - 80.0f) < 0.01f);
    ARK_CHECK(tr.dispatch_design_touch(3, 0.0f, 0.0f));
    ARK_CHECK(last_phase == 3 && std::fabs(last_val - 80.0f) < 0.01f);

    // Modal allow_nodes + on_back_key
    bool allowed_clicked = false;
    bool blocked_clicked = false;
    const ArkNodeHandle btn_allow = ui.create_draw_node("mod.hud", root_b, 50);
    const ArkNodeHandle btn_block = ui.create_draw_node("mod.hud", root_b, 50);
    ui.set_position(btn_allow, 400.0f, 300.0f);
    ui.set_content_size(btn_allow, 80.0f, 40.0f);
    ui.set_position(btn_block, 600.0f, 300.0f);
    ui.set_content_size(btn_block, 80.0f, 40.0f);
    (void)tr.register_button("mod.hud", scene_b, btn_allow, {400.0f, 300.0f, 80.0f, 40.0f}, false,
                             [&]() { allowed_clicked = true; });
    (void)tr.register_button("mod.hud", scene_b, btn_block, {600.0f, 300.0f, 80.0f, 40.0f}, false,
                             [&]() { blocked_clicked = true; });

    bool modal_back_fired = false;
    ModalOptions mopts{};
    mopts.owner_mod_id = "mod.hud";
    mopts.owner_scene = scene_b;
    mopts.block_back_key = true;
    mopts.allow_nodes = {btn_allow};
    mopts.on_back_key = [&]() { modal_back_fired = true; };
    tr.push_modal_ex("settings_modal", std::move(mopts));

    ARK_CHECK(tr.dispatch_design_touch(0, 600.0f, 300.0f));
    ARK_CHECK(tr.dispatch_design_touch(2, 600.0f, 300.0f));
    ARK_CHECK(!blocked_clicked);

    ARK_CHECK(tr.dispatch_design_touch(0, 400.0f, 300.0f));
    ARK_CHECK(tr.dispatch_design_touch(3, 400.0f, 300.0f));
    ARK_CHECK(!allowed_clicked);
    ARK_CHECK(tr.dispatch_design_touch(0, 400.0f, 300.0f));
    ARK_CHECK(tr.dispatch_design_touch(2, 400.0f, 300.0f));
    ARK_CHECK(allowed_clicked);

    // Key listener priority + scene filter + modal back key + protected volume bypass
    tr.set_active_scene("GameScene");
    std::vector<int> key_order;
    (void)tr.register_key_listener("mod.hud", [&](const PlatformKeyEvent&) { key_order.push_back(1); return false; }, 10, {"GameScene"});
    (void)tr.register_key_listener("mod.hud", [&](const PlatformKeyEvent&) { key_order.push_back(2); return false; }, 50, {"GameScene"});
    (void)tr.register_key_listener("mod.hud", [&](const PlatformKeyEvent&) { key_order.push_back(3); return true; }, 100, {"SongSelect"});

    PlatformKeyEvent back_ev{};
    back_ev.key_code = 4;
    back_ev.key_name = "BACK";
    back_ev.action = 0;
    ARK_CHECK(tr.dispatch_key_event(back_ev));
    ARK_CHECK(key_order.size() == 2u && key_order[0] == 2 && key_order[1] == 1);
    ARK_CHECK(modal_back_fired);

    PlatformKeyEvent vol_ev{};
    vol_ev.key_code = 25;
    vol_ev.key_name = "VOLUME_DOWN";
    ARK_CHECK(!tr.dispatch_key_event(vol_ev));

    // Per-mod game input block syncs to IPlatformInputPort and respects allow_ui_overlays
    tr.pop_modal("settings_modal");
    GameInputBlockOptions ib{};
    ib.block_touch = true;
    ib.block_back_key = true;
    ib.block_keyboard = true;
    ib.allow_ui_overlays = false;
    ARK_CHECK(tr.set_game_input_blocked("mod.hud", true, ib));
    ARK_CHECK(tr.is_game_input_blocked() && plat.bt && plat.bb && plat.bk);
    allowed_clicked = false;
    ARK_CHECK(tr.dispatch_design_touch(0, 400.0f, 300.0f));
    ARK_CHECK(tr.dispatch_design_touch(2, 400.0f, 300.0f));
    ARK_CHECK(!allowed_clicked); // blocked when allow_ui_overlays == false
    ARK_CHECK(tr.set_game_input_blocked("mod.hud", false, ib));
    ARK_CHECK(!tr.is_game_input_blocked() && !plat.bt && !plat.bb && !plat.bk);
}

// -----------------------------------------------------------------------------
// 6. Audio Dual-Stage Pitch DSP, Async Waveform Extractor + LRU & BGM Override
// -----------------------------------------------------------------------------
void test_audio_dual_pitch_dsp_waveform_and_bgm_override() {
    using namespace ark::runtime;

    // Pure math check for dual-stage PitchShift DSP cascade below 0.5x
    float s1 = 1.0f, s2 = 1.0f;
    ARK_CHECK(FmodAudioService::compute_pitch_dsp_stages(1.0f, s1, s2) == 0);
    ARK_CHECK(FmodAudioService::compute_pitch_dsp_stages(0.75f, s1, s2) == 1);
    ARK_CHECK(std::fabs(s1 - (1.0f / 0.75f)) < 0.001f);
    ARK_CHECK(FmodAudioService::compute_pitch_dsp_stages(0.25f, s1, s2) == 2);
    ARK_CHECK(std::fabs(s1 - 2.0f) < 0.001f && std::fabs(s2 - 2.0f) < 0.001f);
    ARK_CHECK(std::fabs(s1 * s2 - 4.0f) < 0.001f);

    // Mock FMOD dual-stage DSP attach/downgrade/detach
    struct MockDsp { float pitch = 1.0f; bool attached = false; bool released = false; };
    static std::vector<std::unique_ptr<MockDsp>> g_dsps;
    g_dsps.clear();
    static int g_mock_sys = 1;

    MockFmodChannel ch{};
    MockFmodGroup grp{&ch};
    FmodApiTable api = make_mock_fmod_api();
    api.channel_get_system_object = [](void*, void** sys) -> int { *sys = &g_mock_sys; return 0; };
    api.system_create_dsp_by_type = [](void*, int, void** dsp) -> int {
        g_dsps.push_back(std::make_unique<MockDsp>());
        *dsp = g_dsps.back().get();
        return 0;
    };
    api.channel_add_dsp = [](void*, int, void* dsp) -> int { static_cast<MockDsp*>(dsp)->attached = true; return 0; };
    api.channel_remove_dsp = [](void*, void* dsp) -> int { static_cast<MockDsp*>(dsp)->attached = false; return 0; };
    api.dsp_set_parameter_float = [](void* dsp, int, float v) -> int { static_cast<MockDsp*>(dsp)->pitch = v; return 0; };
    api.dsp_release = [](void* dsp) -> int { static_cast<MockDsp*>(dsp)->released = true; return 0; };

    MainThreadDispatcher dispatcher(1);
    FmodAudioService audio;
    audio.bind_main_thread(&dispatcher);
    audio.bind_api_table(api);
    audio.set_pitch_preserve(true);
    ARK_CHECK(audio.set_rate(&grp, 0.25f));
    ARK_CHECK(g_dsps.size() == 2u && g_dsps[0]->attached && g_dsps[1]->attached);
    ARK_CHECK(std::fabs(g_dsps[0]->pitch - 2.0f) < 0.01f && std::fabs(g_dsps[1]->pitch - 2.0f) < 0.01f);

    // Upgrading rate to 0.75x must cleanly detach stage 2 DSP
    ARK_CHECK(audio.set_rate(&grp, 0.75f));
    ARK_CHECK(g_dsps[0]->attached && !g_dsps[1]->attached && g_dsps[1]->released);

    // Disabling pitch_preserve must detach stage 1 DSP too
    audio.set_pitch_preserve(false);
    ARK_CHECK(audio.set_rate(&grp, 0.80f));
    ARK_CHECK(!g_dsps[0]->attached && g_dsps[0]->released);
    g_dsps.clear();

    // Async WAV waveform extraction + LRU cache hit
    const files::ScopedTempDir temp_root("audio");
    const auto& tmp = temp_root.path();
    const fs::path wav_path = tmp / "tone.wav";
    write_test_wav_16bit(wav_path, 44100u, 2u, 44100u); // 1 second stereo 16-bit PCM

    WaveformRequest req{};
    req.resolved_path = wav_path.generic_string();
    req.bins = 32;
    req.rms_mode = false;

    WaveformResult r1{};
    bool done1 = false;
    ARK_CHECK(dispatcher.post([] {}) != 0);
    ARK_CHECK(audio.extract_waveform("mod.prac", req, [&](uint64_t, const WaveformResult& r) { r1 = r; done1 = true; }) != 0u);
    for (int i = 0; i < 200 && dispatcher.pending_count() < 2; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ARK_CHECK(dispatcher.pending_count() == 2);
    ARK_CHECK(dispatcher.drain() == 1 && !done1);
    ARK_CHECK(dispatcher.drain() == 1 && dispatcher.pending_count() == 0);
    ARK_CHECK(done1 && r1.ok && !r1.cache_hit);
    ARK_CHECK(r1.bins.size() == 32u && r1.sample_rate == 44100 && r1.channels == 2);
    ARK_CHECK(r1.duration_ms >= 990 && r1.duration_ms <= 1010);
    // Second half of WAV has higher amplitude than first half
    ARK_CHECK(r1.bins[24] > r1.bins[4] && r1.bins[24] > 0.7f);

    // Second identical request hits LRU cache immediately
    WaveformResult r2{};
    bool done2 = false;
    ARK_CHECK(dispatcher.post([] {}) != 0);
    ARK_CHECK(audio.extract_waveform("mod.prac", req, [&](uint64_t, const WaveformResult& r) { r2 = r; done2 = true; }) != 0u);
    ARK_CHECK(dispatcher.pending_count() == 2);
    ARK_CHECK(dispatcher.drain() == 1 && !done2);
    ARK_CHECK(dispatcher.drain() == 1 && dispatcher.pending_count() == 0);
    ARK_CHECK(done2 && r2.ok && r2.cache_hit && r2.bins.size() == 32u);

    // A cached result competes with cancellation like a worker result. A new
    // activation may reuse the audio data but must never receive the old callback.
    {
        ark::core::ModManifest manifest;
        manifest.id = "wave.test";
        auto old = ark::core::issue_owner(manifest, ark::core::Backend::Lua,
                                          dispatcher.begin_mod_generation(manifest.id));
        int calls = 0;
        uint64_t retired = 0;
        {
            ark::core::OwnerScope scope(old);
            auto id = audio.extract_waveform(manifest.id, req, [&](uint64_t id, const WaveformResult& result) {
                ARK_EXPECT(!result.ok && result.error == "cancelled");
                ARK_EXPECT(dispatcher.find_request(id).phase() == RequestPhase::Cancelled);
                ++calls;
            });
            ARK_CHECK(dispatcher.find_request(id).cancel() == RequestCancel::Cancelled && calls == 0);
            ARK_CHECK(dispatcher.drain() == 1 && calls == 1);
            retired = audio.extract_waveform(manifest.id, req, [&](auto, const auto&) { ++calls; });
            ARK_CHECK(retired && dispatcher.pending_count() == 1);
        }
        old->revoke();
        auto next = ark::core::issue_owner(manifest, ark::core::Backend::Lua,
                                           dispatcher.begin_mod_generation(manifest.id));
        ark::core::OwnerScope scope(next);
        ARK_CHECK(!dispatcher.find_request(retired));
        auto id = audio.extract_waveform(manifest.id, req, [&](uint64_t, const WaveformResult& result) {
            ARK_EXPECT(result.ok && result.cache_hit && ark::core::current_owner() == next);
            ++calls;
        });
        ARK_CHECK(id && id != retired && dispatcher.drain() == 1 && calls == 2);
    }

    // BGM source override matching (exact difficulty beats wildcard -1)
    audio.set_desired_song_rate(0.5f);
    ARK_CHECK(audio.set_bgm_source_override("mod.prac", "testify", -1, 0.5f, "/cache/testify_base_050.ogg"));
    ARK_CHECK(audio.set_bgm_source_override("mod.prac", "testify", 3, 0.5f, "/cache/testify_byd_050.ogg"));
    ARK_CHECK(audio.find_bgm_source_override("testify", 2, 0.5f) == std::optional<std::string>("/cache/testify_base_050.ogg"));
    ARK_CHECK(audio.find_bgm_source_override("testify", 3, 0.5f) == std::optional<std::string>("/cache/testify_byd_050.ogg"));
    ARK_CHECK(audio.resolve_bgm_override_for_path("songs/testify/3.ogg") == "/cache/testify_byd_050.ogg");
    ARK_CHECK(audio.resolve_bgm_override_for_path("songs/testify/preview.ogg").empty());
    ARK_CHECK(!audio.register_bgm_source_override("mod.prac", "testify", 3, 0.5f, {}));
    audio.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(audio.register_bgm_source_override("mod.prac", "testify", 3, 0.5f, {}));
    ARK_CHECK(audio.find_bgm_source_override("testify", 3, 0.5f) ==
              std::optional<std::string>("/cache/testify_base_050.ogg"));
}

// -----------------------------------------------------------------------------
// 7. Gameplay Timing Policy, Segment Lead-In Math & Dynamic Autoplay Window
// -----------------------------------------------------------------------------
void test_gameplay_timing_policy_segment_lead_and_autoplay_window() {
    using namespace ark::runtime;

    // Playback-rate device offset scaling: aff + round(device * rate)
    ARK_CHECK(GameplayTimingService::compute_scaled_timeline_offset(100, 180, 0.5f, true) == 140);
    ARK_CHECK(GameplayTimingService::compute_scaled_timeline_offset(100, 180, 1.5f, true) == 220);
    ARK_CHECK(GameplayTimingService::compute_scaled_timeline_offset(100, 180, 0.5f, false) == 180);

    // Smooth audio sync deadband (<=12ms), throttle (<32ms), smooth step [2..24], hard-anchor (>=180ms)
    ARK_CHECK(GameplayTimingService::compute_smooth_sync_correction(10, 50, true) == 0);
    ARK_CHECK(GameplayTimingService::compute_smooth_sync_correction(-12, 50, true) == 0);
    ARK_CHECK(GameplayTimingService::compute_smooth_sync_correction(40, 10, true) == 0);
    ARK_CHECK(GameplayTimingService::compute_smooth_sync_correction(40, 40, true) == 10);
    ARK_CHECK(GameplayTimingService::compute_smooth_sync_correction(-120, 40, true) == -24);
    ARK_CHECK(GameplayTimingService::compute_smooth_sync_correction(200, 10, true) == 200);
    ARK_CHECK(GameplayTimingService::compute_smooth_sync_correction(40, 40, false) == 0);

    // Segment lead-in scales wall-clock lead_real_ms by clock_rate
    ARK_CHECK(GameplayContext::compute_segment_lead_start_ms(10000, 2000, 0.5f) == 9000);
    ARK_CHECK(GameplayContext::compute_segment_lead_start_ms(10000, 2000, 1.5f) == 7000);
    ARK_CHECK(GameplayContext::compute_segment_lead_start_ms(500, 2000, 1.0f, -3000) == -1500);

    // Autoplay dynamic window scales with frame dt and playback rate within [35..160]ms
    const int32_t w_normal = AdvancedInputService::compute_autoplay_window_ms(16, 1.0f);
    const int32_t w_fast = AdvancedInputService::compute_autoplay_window_ms(16, 2.0f);
    const int32_t w_spike = AdvancedInputService::compute_autoplay_window_ms(80, 2.0f);
    ARK_CHECK(w_normal >= 35 && w_normal <= 60);
    ARK_CHECK(w_fast > w_normal);
    ARK_CHECK(w_spike == 160);
}

void test_platform_terminal_delivery_and_shutdown() {
    using namespace ark::runtime;
    const files::ScopedTempDir temp_root("platform_shutdown");
    const auto& tmp = temp_root.path();
    MainThreadDispatcher dispatcher(1);
    int calls = 0;
    {
        PlatformBridgeService bridge((tmp / "store").string(), (tmp / "stage").string(), nullptr, &dispatcher);
        ARK_CHECK(dispatcher.post([] {}) != 0);
        auto callback = [&](uint64_t, bool, const std::string&) { ++calls; };
        // The host fallback posts a terminal event synchronously into the full queue.
        auto id = bridge.show_alert("demo", "title", "text", "OK", callback);
        ARK_CHECK(id != 0);
        bridge.post_dialog_result(id, true, "duplicate");
        ARK_CHECK(dispatcher.drain() == 1 && calls == 0);
        ARK_CHECK(dispatcher.drain() == 1 && calls == 1);
        ARK_CHECK(bridge.status().pending_requests == 0);
        bool released = false;
        auto subscription = std::shared_ptr<void>(nullptr, [&](void*) {
            released = bridge.status().pending_requests == 0;
        });
        const auto pending = bridge.show_alert("demo", "title", "text", "OK",
            [&, subscription = std::move(subscription)](auto, auto, const auto&) { ++calls; });
        ARK_CHECK(pending != 0);
        bridge.unregister_mod("demo");
        ARK_CHECK(released);
        dispatcher.drain();
        ARK_CHECK(calls == 1 && bridge.status().pending_requests == 0);
        bridge.shutdown();
        ARK_CHECK(bridge.status().pending_requests == 0);
        ARK_CHECK(bridge.show_alert("demo", "title", "text", "OK", callback) == 0);
    }
    dispatcher.drain();
    ARK_CHECK(calls == 1);
}

void test_platform_late_results_after_rebind() {
    using namespace ark::runtime;
    using Bridge = PlatformBridgeService;
    const files::ScopedTempDir temp_root("platform_rebind");
    const auto& tmp = temp_root.path();
    MainThreadDispatcher dispatcher;
    Bridge::JniDispatch jni{};
    jni.show_alert = [](auto, const auto&, const auto&, const auto&) {};
    std::vector<std::string> delivered;
    auto request = [&](Bridge& service) {
        return service.show_alert("demo", "title", "text", "OK",
            [&](uint64_t, bool, const std::string& value) { delivered.push_back(value); });
    };
    uint64_t stale = 0;
    {
        Bridge first((tmp / "store").string(), (tmp / "stage").string(), nullptr, &dispatcher);
        first.bind_jni_dispatch(jni);
        stale = request(first);
        ARK_CHECK(stale != 0);
    }
    ARK_CHECK(!Bridge::acquire_callback_target());
    Bridge second((tmp / "store").string(), (tmp / "stage").string(), nullptr, &dispatcher);
    second.bind_jni_dispatch(jni);
    dispatcher.begin_mod_generation("demo");
    const auto previous = request(second);
    ARK_CHECK(previous != 0 && previous != stale);
    auto previous_ticket = dispatcher.find_request(previous);
    ARK_CHECK(previous_ticket && previous_ticket.phase() == RequestPhase::AwaitingConfirmation);
    dispatcher.end_mod_generation("demo");
    second.unregister_mod("demo");
    ARK_CHECK(previous_ticket.released() && second.status().pending_requests == 0);
    dispatcher.begin_mod_generation("demo");
    const auto current = request(second);
    ARK_CHECK(current != 0);
    {
        auto target = Bridge::acquire_callback_target();
        ARK_CHECK(target);
        target->post_dialog_result(stale, true, "old service");
        target->post_dialog_result(previous, true, "old mod");
        target->post_dialog_result(previous, false, "duplicate");
        target->post_dialog_result(current, true, "current");
    }
    dispatcher.drain();
    ARK_CHECK(delivered == std::vector<std::string>{"current"});
    ARK_CHECK(previous_ticket.phase() == RequestPhase::Succeeded && !previous_ticket.receipt());
    ARK_CHECK(second.status().pending_requests == 0);
}

void test_platform_shutdown_joins_update_worker() {
    using namespace ark::runtime;
    using Bridge = PlatformBridgeService;
    const files::ScopedTempDir temp_root("platform_worker");
    const auto& tmp = temp_root.path();
    MainThreadDispatcher dispatcher;
    std::promise<void> started, callback_released;
    auto running = started.get_future();
    auto released = callback_released.get_future();
    bool finished = false;
    int calls = 0;
    Bridge bridge((tmp / "store").string(), (tmp / "stage").string(), nullptr, &dispatcher, {},
        [&](const std::string&, const Bridge::UpdateProgress& progress) -> Bridge::UpdateResult {
            started.set_value();
            // A timeout only bounds a regression where shutdown joins before releasing callbacks.
            if (released.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
                return {false, {}, "callback still retained"};
            progress(100, "late progress");
            finished = true;
            return {true, {}, "late completion"};
        });
    auto lifetime = std::shared_ptr<void>(nullptr, [&](void*) { callback_released.set_value(); });
    const auto id = bridge.repackage_and_install_update("demo", "{}", {},
        [&, lifetime = std::move(lifetime)](auto, auto, const auto&, const auto&) { ++calls; });
    ARK_CHECK(id != 0);
    ARK_CHECK(running.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    bridge.shutdown();
    ARK_CHECK(finished && bridge.status().pending_requests == 0);
    ARK_CHECK(dispatcher.drain() == 0 && calls == 0);
}

void test_e3_store_watch_asset_describe_invalidation_and_theme_6k_restore() {
    using namespace ark::core;
    using namespace ark::runtime;

    const files::ScopedTempDir temp_root("e3_resources");
    const auto& tmp = temp_root.path();
    const fs::path store_root = tmp / "store";
    const fs::path stage_root = tmp / "stage";
    const fs::path data_root = tmp / "mod_data";
    const fs::path outside_dir = tmp / "forbidden_outside";
    std::error_code ec;
    fs::create_directories(store_root, ec);
    fs::create_directories(stage_root, ec);
    fs::create_directories(data_root, ec);
    fs::create_directories(outside_dir, ec);

    struct MockScenesPort final : ISceneLifecyclePort {
        int texture_purges = 0;
        ArkNodeHandle create_and_present_custom_scene(std::string_view, bool, void**) override {
            return kInvalidNodeHandle;
        }
        bool dismiss_custom_scene(ArkNodeHandle, bool) override { return false; }
        bool can_return_to_start_scene() const noexcept override { return false; }
        bool return_to_start_scene() override { return false; }
        bool purge_texture_cache() override {
            ++texture_purges;
            return true;
        }
    };

    MainThreadDispatcher dispatcher;
    VirtualFileSystem vfs(nullptr);
    MockScenesPort mock_scenes;
    ModStorageService storage(data_root.generic_string());
    PlatformBridgeService bridge(store_root.generic_string(), stage_root.generic_string(),
                                 nullptr, &dispatcher, tmp.generic_string());
    I18nThemeService theme_svc(&vfs, nullptr, nullptr, nullptr, nullptr);
    theme_svc.set_texture_cache_invalidator([&]() { return mock_scenes.purge_texture_cache(); });

    // Prepare custom cover + theme textures (4K track, 6K extra lanes, judgeline, background)
    const fs::path mod_a_dir = fs::path(storage.mod_files_root("mod.a"));
    const fs::path mod_b_dir = fs::path(storage.mod_files_root("mod.b"));
    const fs::path cover_file = mod_a_dir / "pack_cover.png";
    const fs::path track_4k = mod_a_dir / "track.png";
    const fs::path track_6k_l = mod_a_dir / "track_extra_l.png";
    const fs::path track_6k_r = mod_a_dir / "track_extra_r.png";
    const fs::path judgeline = mod_a_dir / "judgeline.png";
    const fs::path bg_file = mod_a_dir / "bg_theme.jpg";
    const fs::path mod_b_secret = mod_b_dir / "secret.png";
    write_text_file(cover_file, "cover-v1");
    write_text_file(track_4k, "track-4k-v1");
    write_text_file(track_6k_l, "track-6k-left");
    write_text_file(track_6k_r, "track-6k-right");
    write_text_file(judgeline, "judgeline-custom");
    write_text_file(bg_file, "bg-custom");
    write_text_file(mod_b_secret, "mod-b-private");

    TestLuaBindings bindings{};
    bindings.vfs = &vfs;
    bindings.platform_bridge = &bridge;
    bindings.storage = &storage;
    bindings.i18n_theme = &theme_svc;
    bindings.scene_port = &mock_scenes;
    TestLuaHost lua(bindings);

    const uint32_t caps = static_cast<uint32_t>(
        ARK_CAP_VFS_OVERLAY | ARK_CAP_FILE_IMPORT | ARK_CAP_HUD_OVERLAY | ARK_CAP_PLATFORM_UI);
    lua.set_mod_capabilities("mod.a", caps);
    lua.set_mod_capabilities("mod.b", caps);

    // 1. Authorized store watch: coalesced external changes, authorization denial, hot-reload dedupe, unload cleanup
    std::string err;
    ARK_CHECK(lua.execute_script("mod.a", 0, (
        "watch_events = {}\n"
        "-- Outside-scope and cross-mod namespace watch must be rejected\n"
        "local bad1, e1 = ark.platform.watch_store({ path = [[" + outside_dir.generic_string() + "]] }, function() end)\n"
        "assert(bad1 == nil and type(e1) == 'string')\n"
        "local bad2, e2 = ark.platform.watch_store({ namespace = 'mod.b' }, function() end)\n"
        "assert(bad2 == nil and type(e2) == 'string')\n"
        "-- Register authorized watch on mod.a private data dir; re-registering same key deduplicates (hot-reload safe)\n"
        "w1 = assert(ark.platform.watch_store({ key = 'songs_dir', path = [[" + mod_a_dir.generic_string() + "]], poll_interval_ms = 100 }, function(ev)\n"
        "    watch_events[#watch_events + 1] = ev\n"
        "end))\n"
        "w2 = assert(ark.platform.watch_store({ key = 'songs_dir', path = [[" + mod_a_dir.generic_string() + "]], poll_interval_ms = 100 }, function(ev)\n"
        "    watch_events[#watch_events + 1] = ev\n"
        "end))\n"
        "assert(w2 ~= w1)\n"
    ), &err));
    ARK_CHECK(err.empty());
    ARK_CHECK(bridge.active_store_watch_count("mod.a") == 1u);

    // No spurious initial events on idle poll
    ARK_CHECK(bridge.poll_store_watches("mod.a") == 0u);
    dispatcher.drain();

    // Perform multiple external filesystem changes before a single coalesced poll
    write_text_file(mod_a_dir / "ext_added_1.aff", "AudioOffset:0\n-\n");
    write_text_file(mod_a_dir / "ext_added_2.json", "{\"id\":\"s1\"}");
    write_text_file(cover_file, "cover-v2-longer-payload");
    std::error_code rm_ec;
    fs::remove(bg_file, rm_ec);

    // Tick past poll_interval_ms (100ms) -> delivers exactly ONE coalesced batch event
    bridge.tick_store_watches(0.15f);
    for (int i = 0; i < 1000 && !dispatcher.pending_count(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    ARK_CHECK(dispatcher.drain() == 1);

    ARK_CHECK(lua.execute_script("mod.a", 0, R"LUA(
        assert(#watch_events == 1, "expected 1 coalesced watch batch, got " .. tostring(#watch_events))
        local ev = watch_events[1]
        assert(ev.key == "songs_dir" and ev.scope_kind == "mod_data")
        assert(#ev.added == 2, "expected 2 added files, got " .. tostring(#ev.added))
        assert(ev.added[1] == "ext_added_1.aff" and ev.added[2] == "ext_added_2.json")
        assert(#ev.modified == 1 and ev.modified[1] == "pack_cover.png")
        assert(#ev.removed == 1 and ev.removed[1] == "bg_theme.jpg")
        -- Must expose ONLY relative paths (never leak absolute host root)
        assert(ev.added[1]:sub(1, 1) ~= "/" and not ev.added[1]:find(":", 1, true))
    )LUA", &err));
    ARK_CHECK(err.empty());

    // Unload mod.a -> watch automatically removed; further external edits fire ZERO callbacks
    {
        // Explicit unregister leaves the Lua environment alive for the late-event assertion.
        std::lock_guard lock(lua.vm_mutex());
        ark::runtime::LuaScriptHost::ScopedVm selected(lua, "mod.a");
        ARK_CHECK(selected.state());
        bridge.unregister_mod("mod.a");
    }
    ARK_CHECK(bridge.active_store_watch_count("mod.a") == 0u);
    write_text_file(mod_a_dir / "after_unload.txt", "ignored");
    bridge.tick_store_watches(0.20f);
    dispatcher.drain();
    ARK_CHECK(lua.execute_script("mod.a", 0, "assert(#watch_events == 1)", &err));
    ARK_CHECK(err.empty());

    // 2. vfs.describe_asset authorization filtering + cover refresh via vfs.invalidate_scope
    write_text_file(bg_file, "bg-custom-restored");
    ARK_CHECK(lua.execute_script("mod.b", 0, (
        "assert(ark.vfs.mount_file_scoped('private_skin', 'img/modb_only.png', [[" + mod_b_secret.generic_string() + "]]))\n"
        "local own = assert(ark.vfs.describe_asset('img/modb_only.png'))\n"
        "assert(own.exists == true and own.source == 'exact_file' and own.owned_by_caller == true and own.authorized == true)\n"
        "assert(own.scope == 'private_skin' and own.host_path == [[" + mod_b_secret.generic_string() + "]])\n"
    ), &err));
    ARK_CHECK(err.empty());

    ARK_CHECK(lua.execute_script("mod.a", 0, (
        "-- mod.a querying mod.b's private overlay must NOT leak mod.b's host_path or owner\n"
        "local other = assert(ark.vfs.describe_asset('img/modb_only.png'))\n"
        "assert(other.exists == true and other.is_override == true)\n"
        "assert(other.owned_by_caller == false and other.authorized == false)\n"
        "assert(other.host_path == nil and other.owner_mod_id == nil)\n"
        "-- Cover mount, external refresh, and scoped cache invalidation\n"
        "assert(ark.vfs.mount_file_scoped('covers', 'img/packs/pack_x.png', [[" + cover_file.generic_string() + "]]))\n"
        "d1 = assert(ark.vfs.describe_asset('img/packs/pack_x.png'))\n"
        "assert(d1.exists == true and d1.authorized == true and d1.size_bytes == " + std::to_string(std::string("cover-v2-longer-payload").size()) + ")\n"
    ), &err));
    ARK_CHECK(err.empty());

    const int purges_before = mock_scenes.texture_purges;
    write_text_file(cover_file, "cover-v3-refreshed-texture-data-bytes");
    ARK_CHECK(lua.execute_script("mod.a", 0, R"LUA(
        local inv = assert(ark.vfs.invalidate_scope("covers", { purge_textures = true }))
        assert(inv.ok == true and inv.texture_cache_purged == true and inv.mount_generation > d1.mount_generation)
        local d2 = assert(ark.vfs.describe_asset("img/packs/pack_x.png"))
        assert(d2.size_bytes > d1.size_bytes)
        -- Unmount only the covers scope via invalidate_scope
        local inv2 = assert(ark.vfs.invalidate_scope("covers", { unmount = true, purge_textures = true }))
        assert(inv2.ok == true and inv2.removed_entries >= 1)
        local d3 = assert(ark.vfs.describe_asset("img/packs/pack_x.png"))
        assert(d3.exists == false and d3.source == "missing")
    )LUA", &err));
    ARK_CHECK(err.empty());
    ARK_CHECK(mock_scenes.texture_purges >= purges_before + 2);

    // 3. Theme activation + restore synchronizing 4K track, 6K extra lanes, judgement line, rewrite rules & TextureCache
    const int purges_before_theme = mock_scenes.texture_purges;
    ARK_CHECK(lua.execute_script("mod.a", 0, (
        "assert(ark.theme.register('neon_6k', {\n"
        "    name = 'Neon 6K',\n"
        "    assets = {\n"
        "        ['img/track.png'] = [[" + track_4k.generic_string() + "]],\n"
        "        ['img/track_extra_l.png'] = [[" + track_6k_l.generic_string() + "]],\n"
        "        ['img/track_extra_r.png'] = [[" + track_6k_r.generic_string() + "]],\n"
        "        ['img/judgeline.png'] = [[" + judgeline.generic_string() + "]],\n"
        "    },\n"
        "    rewrite_rules = {\n"
        "        { pattern = 'img/bg/**/*.jpg', target = [[" + bg_file.generic_string() + "]], match_mode = 'glob' },\n"
        "    },\n"
        "}))\n"
        "assert(ark.theme.activate('neon_6k'))\n"
        "-- Also mount a caller-scoped extra judgeline override under scope 'theme_6k'\n"
        "assert(ark.vfs.mount_file_scoped('theme_6k', 'img/track_judgeline.png', [[" + judgeline.generic_string() + "]]))\n"
        "assert(ark.vfs.describe_asset('img/track.png').is_override == true)\n"
        "assert(ark.vfs.describe_asset('img/track_extra_l.png').is_override == true)\n"
        "assert(ark.vfs.describe_asset('img/track_extra_r.png').is_override == true)\n"
        "assert(ark.vfs.describe_asset('img/judgeline.png').is_override == true)\n"
        "assert(ark.vfs.describe_asset('img/track_judgeline.png').is_override == true)\n"
        "assert(ark.vfs.describe_asset('img/bg/1080/single_light.jpg').source == 'rewrite_rule')\n"
        "-- Restore theme + caller's theme_6k scope in one atomic call\n"
        "local rep = assert(ark.theme.restore({ scopes = { 'theme_6k' }, verify_paths = { 'img/bg/1080/single_light.jpg' } }))\n"
        "assert(rep.restored == true and rep.had_base_theme == true)\n"
        "assert(rep.texture_cache_purged == true)\n"
        "assert(rep.cleared_vfs_entries >= 1)\n"
        "assert(ark.theme.get_active() == '')\n"
        "-- Verify every 4K/6K track, judgeline, and theme background rewrite is cleanly restored\n"
        "local seen = {}\n"
        "for _, item in ipairs(rep.synced_assets) do\n"
        "    assert(item.overridden == false, 'still overridden after restore: ' .. tostring(item.path))\n"
        "    seen[item.path] = true\n"
        "end\n"
        "assert(seen['img/track.png'] and seen['img/track_extra_l.png'] and seen['img/track_extra_r.png'])\n"
        "assert(seen['img/judgeline.png'] and seen['img/track_judgeline.png'] and seen['img/bg/1080/single_light.jpg'])\n"
        "-- Unrelated mod.b mount must remain completely untouched\n"
        "assert(ark.vfs.describe_asset('img/modb_only.png').is_override == true)\n"
    ), &err));
    ARK_CHECK(err.empty());
    ARK_CHECK(mock_scenes.texture_purges >= purges_before_theme + 2);
}

void test_live_catalog_official_pack_hiding_and_mod_unload_restore() {
    using namespace ark::core;
    using namespace ark::runtime;

    VirtualFileSystem vfs;
    CatalogService catalog;
    catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") {
            return R"({"packs":[
                {"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}},
                {"id":"single","section":"arcaea","name_localized":{"en":"Memory Archive"}},
                {"id":"core","section":"mainstory","name_localized":{"en":"Eternal Core"}}
            ]})";
        }
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"sayonarahatsukoi","set":"base","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        }
        return std::nullopt;
    });
    catalog.set_original_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") {
            return R"({"packs":[
                {"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}},
                {"id":"single","section":"arcaea","name_localized":{"en":"Memory Archive"}},
                {"id":"core","section":"mainstory","name_localized":{"en":"Eternal Core"}}
            ]})";
        }
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"sayonarahatsukoi","set":"base","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        }
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    OnlineSyncIsolator isolator;
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);

    int song_select_invalidations = 0;
    live.set_catalog_invalidator([&](const CatalogInvalidation& inv) {
        if (inv.song_select) ++song_select_invalidations;
    });

    TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    sb.isolator = &isolator;
    TestLuaHost lua(std::move(sb));

    std::string err;
    ARK_CHECK(lua.execute_script("mod.studio", 10, R"LUA(
        local c = ark.catalog
        assert(#c.list_hidden_packs() == 0)
        assert(c.is_pack_hidden("single") == false)
        local ok_empty, err_empty = c.set_pack_hidden("", true)
        assert(ok_empty == false and type(err_empty) == "string")

        assert(c.set_pack_hidden("single", true))
        assert(c.set_pack_hidden("core", true))
        assert(c.is_pack_hidden("single") == true)
        assert(c.is_pack_hidden("core") == true)
        assert(c.is_pack_hidden("base") == false)

        local hidden = c.list_hidden_packs()
        assert(#hidden == 2 and hidden[1] == "core" and hidden[2] == "single")
        local st = c.live_status()
        assert(#st.hidden_packs == 2 and st.hidden_packs[1] == "core")

        -- Official pack remains readable in ark.catalog.list_packs() so UI can unhide it
        assert(c.get_pack("single") ~= nil)
    )LUA", &err));
    ARK_CHECK(err.empty());
    ARK_CHECK(song_select_invalidations >= 2);

    // Multi-mod reference counting: mod.other also hides "single"
    ARK_CHECK(lua.execute_script("mod.other", 10, R"LUA(
        assert(ark.catalog.set_pack_hidden("single", true))
    )LUA", &err));
    ARK_CHECK(err.empty());

    // mod.studio unhides "single" -> still hidden because mod.other still hides it
    ARK_CHECK(lua.execute_script("mod.studio", 10, R"LUA(
        assert(ark.catalog.set_pack_hidden("single", false))
        assert(ark.catalog.is_pack_hidden("single") == true)
        assert(ark.catalog.is_pack_hidden("core") == true)
    )LUA", &err));
    ARK_CHECK(err.empty());

    // Unloading mod.other restores "single"; unloading mod.studio restores "core"
    lua.remove_callbacks_for_mod("mod.other");
    ARK_CHECK(!live.is_pack_hidden("single"));
    ARK_CHECK(live.is_pack_hidden("core"));

    lua.remove_callbacks_for_mod("mod.studio");
    ARK_CHECK(!live.is_pack_hidden("core"));
    ARK_CHECK(live.list_hidden_pack_ids().empty());
}

void test_platform_copy_import_file_store_patch_and_data_dir_helpers() {
    using namespace ark::core;
    using namespace ark::runtime;

    const files::ScopedTempDir temp_root("platform_gap_b");
    const auto& tmp = temp_root.path();
    const fs::path store_root = tmp / "store";
    const fs::path stage_root = tmp / "stage";
    const fs::path storage_root = tmp / "mod_storage";
    const fs::path outside_file = tmp / "outside_secret.txt";
    fs::create_directories(store_root);
    fs::create_directories(stage_root / "src_bundle");
    fs::create_directories(storage_root);

    write_text_file(outside_file, "secret");
    // Minimal valid 1x1 PNG bytes for validate_import_media
    static constexpr uint8_t kPng1x1Bytes[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89,
        0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41, 0x54,
        0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00, 0x05, 0x00, 0x01,
        0x0D, 0x0A, 0x2D, 0xB4,
        0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82
    };
    const std::string png_1x1(reinterpret_cast<const char*>(kPng1x1Bytes), sizeof(kPng1x1Bytes));
    write_text_file(stage_root / "src_bundle" / "2.aff", "AudioOffset:0\n-\ntiming(0,160.00,4.00);\n");
    write_text_file(stage_root / "src_bundle" / "base.jpg", png_1x1);
    write_text_file(stage_root / "src_bundle" / "new_cover.png", png_1x1 + "extra");
    write_text_file(stage_root / "src_bundle" / "extra_3.aff", "AudioOffset:0\n-\ntiming(0,180.00,4.00);\n");
    write_text_file(stage_root / "src_bundle" / "bad_elf.bin", std::string("\x7f""ELF\x02\x01\x01\x00", 8));
    write_text_file(stage_root / "src_bundle" / "bad.so", "not_allowed");

    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    PlatformBridgeService bridge(store_root.generic_string(), stage_root.generic_string(), nullptr, &dispatcher);
    ModStorageService storage(storage_root.generic_string());

    TestLuaBindings sb;
    sb.platform_bridge = &bridge;
    sb.storage = &storage;
    TestLuaHost lua(std::move(sb));
    lua.set_mod_capabilities("mod.studio", ARK_CAP_FILE_IMPORT | ARK_CAP_PLATFORM_UI);

    std::string err;
    const std::string script =
        "local stage = [[" + (stage_root / "src_bundle").generic_string() + "]]\n"
        "local outside = [[" + outside_file.generic_string() + "]]\n"
        "local store_root = [[" + store_root.generic_string() + "]]\n"
        "local data_dir = assert(ark.storage.data_dir())\n"
        "local work_dir = data_dir .. '/work_song'\n"
        "\n"
        "-- 1. copy_import_file: valid staging -> data_dir copy\n"
        "local ok1, e1 = ark.platform.copy_import_file(stage .. '/2.aff', work_dir .. '/2.aff')\n"
        "assert(ok1 == true, tostring(e1))\n"
        "assert(ark.platform.copy_import_file(stage .. '/base.jpg', work_dir .. '/base.jpg'))\n"
        "\n"
        "-- Reject ELF binary magic, executable extension, escaping root, and direct store writes\n"
        "local ok_elf = ark.platform.copy_import_file(stage .. '/bad_elf.bin', work_dir .. '/bad_elf.bin')\n"
        "assert(ok_elf == false)\n"
        "local ok_so = ark.platform.copy_import_file(stage .. '/bad.so', work_dir .. '/bad.so')\n"
        "assert(ok_so == false)\n"
        "local ok_esc = ark.platform.copy_import_file(outside, work_dir .. '/leak.txt')\n"
        "assert(ok_esc == false)\n"
        "local ok_store_wr = ark.platform.copy_import_file(stage .. '/2.aff', store_root .. '/mod.studio/direct.aff')\n"
        "assert(ok_store_wr == false)\n"
        "\n"
        "-- 2. import_entries / read_import_text / validate_import_media work inside storage.data_dir()\n"
        "local entries, e_ent = ark.platform.import_entries(work_dir)\n"
        "assert(entries and entries['2.aff'] == 'file' and entries['base.jpg'] == 'file', tostring(e_ent))\n"
        "local aff_txt, e_txt = ark.platform.read_import_text(work_dir, '2.aff')\n"
        "assert(aff_txt and aff_txt:find('160.00', 1, true), tostring(e_txt))\n"
        "local img_info, e_img = ark.platform.validate_import_media(work_dir, 'base.jpg', 'image')\n"
        "assert(img_info and img_info.format == 'png' and img_info.width == 1 and img_info.height == 1, tostring(e_img))\n"
        "\n"
        "-- 3. store_commit + store_patch_file (replace, add, remove, verify, guard rails)\n"
        "local rec0, e_c = ark.platform.store_commit('mod.studio', 'song_alpha', work_dir)\n"
        "assert(rec0 and rec0.file_count == 2, tostring(e_c))\n"
        "assert(ark.platform.verify_assets('song_alpha'))\n"
        "\n"
        "-- Replace base.jpg\n"
        "local rec1, e_p1 = ark.platform.store_patch_file('mod.studio', 'song_alpha', 'base.jpg', stage .. '/new_cover.png')\n"
        "assert(rec1 and rec1.file_count == 2 and rec1.revision ~= rec0.revision, tostring(e_p1))\n"
        "assert(ark.platform.verify_assets('song_alpha'))\n"
        "\n"
        "-- Add 3.aff\n"
        "local rec2, e_p2 = ark.platform.store_patch_file('mod.studio', 'song_alpha', '3.aff', stage .. '/extra_3.aff')\n"
        "assert(rec2 and rec2.file_count == 3 and rec2.revision ~= rec1.revision, tostring(e_p2))\n"
        "assert(ark.platform.verify_assets('song_alpha'))\n"
        "\n"
        "-- Remove 3.aff (src_path omitted/nil)\n"
        "local rec3, e_p3 = ark.platform.store_patch_file('mod.studio', 'song_alpha', '3.aff')\n"
        "assert(rec3 and rec3.file_count == 2 and rec3.revision == rec1.revision, tostring(e_p3))\n"
        "assert(ark.platform.verify_assets('song_alpha'))\n"
        "\n"
        "-- Reject cross-namespace patch and ELF payload\n"
        "local bad_ns = ark.platform.store_patch_file('mod.other', 'song_alpha', '2.aff', stage .. '/2.aff')\n"
        "assert(bad_ns == nil)\n"
        "local bad_elf = ark.platform.store_patch_file('mod.studio', 'song_alpha', '2.aff', stage .. '/bad_elf.bin')\n"
        "assert(bad_elf == nil)\n"
        "\n"
        "-- Reject deleting the last remaining file\n"
        "assert(ark.platform.store_patch_file('mod.studio', 'song_alpha', 'base.jpg') ~= nil)\n"
        "local last_del = ark.platform.store_patch_file('mod.studio', 'song_alpha', '2.aff')\n"
        "assert(last_del == nil)\n";

    ARK_CHECK(lua.execute_script("mod.studio", 10, script, &err));
    if (!err.empty()) std::cerr << err << '\n';
    ARK_CHECK(err.empty());
}

// A worker can only deliver after the Lua entry point returns to the host.
// Simulate that boundary without charging disk latency to the Lua frame budget.
static bool drain_studio_imports(ark::runtime::PlatformBridgeService& bridge) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (bridge.status().pending_requests != 0) {
        bridge.drain_on_main_thread();
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::yield();
    }
    return true;
}

static bool run_studio_import_script(TestLuaHost& lua, ark::runtime::PlatformBridgeService& bridge,
                                     const std::string& script, std::string& error) {
    constexpr auto mod = "ark.chart_studio";
    if (!lua.execute_script(mod, 0,
            "_G.__import_case = coroutine.create(function()\n"
            "local function pump_frames(queue, frames)\n"
            "    for _ = 1, frames do\n"
            "        if queue:pending() == 0 then break end\n"
            "        queue:step(4)\n"
            "        coroutine.yield()\n"
            "    end\n"
            "end\n" + script + "\nend)", &error)) return false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < deadline) {
        if (!lua.execute_script(mod, 0, "assert(coroutine.resume(_G.__import_case))", &error)) return false;
        const auto status = lua.eval_repl(mod, "coroutine.status(_G.__import_case)");
        if (!status.ok) {
            error = status.error;
            return false;
        }
        if (status.result == "dead") return lua.execute_script(mod, 0, "_G.__import_case = nil", &error);
        if (!drain_studio_imports(bridge)) break;
    }
    error = "Chart Studio import did not complete before the test deadline";
    return false;
}

void test_chart_studio_mod_end_to_end() {
    using namespace ark::core;
    using namespace ark::runtime;

    const fs::path repo_root = fs::path(__FILE__).parent_path().parent_path();
    const fs::path mod_dir = repo_root / "examples" / "ark.chart_studio";
    ARK_CHECK(fs::is_regular_file(mod_dir / "mod.json"));
    ARK_CHECK(fs::is_regular_file(mod_dir / "main.lua"));

    const files::ScopedTempDir temp_root("chart_studio_e2e");
    const auto& tmp = temp_root.path();
    const fs::path store_root = tmp / "store";
    const fs::path stage_root = tmp / "stage";
    const fs::path storage_root = tmp / "mod_storage";
    const fs::path bundle_root = stage_root / "pick_nested_bundle";
    fs::create_directories(store_root);
    fs::create_directories(storage_root);

    // Minimal valid 1x1 PNG + valid OGG Vorbis header
    static constexpr uint8_t kPng1x1[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89,
        0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41, 0x54,
        0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00, 0x05, 0x00, 0x01,
        0x0D, 0x0A, 0x2D, 0xB4,
        0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82
    };
    const std::string png_data(reinterpret_cast<const char*>(kPng1x1), sizeof(kPng1x1));
    const std::string aff_sample =
        "AudioOffset:12\n-\n"
        "timing(0,185.00,4.00);\n"
        "(1000,1);\n(1500,2);\nhold(2000,3000,3);\n"
        "arc(3500,4500,0.00,1.00,s,1.00,1.00,0,none,false);\n"
        "arc(5000,6000,0.50,0.50,s,1.00,1.00,0,none,true)[arctap(5200),arctap(5600)];\n"
        "camera(6500,0,0,0,0,0,0,l,500);\n";

    // Build a multi-level nested bundle with:
    //  - __MACOSX junk (must be ignored)
    //  - packlist with BOM, comment, trailing comma, invalid section "free", and official collision "base"
    //  - shared songlist with broken trailing comma & missing BPM (inferred from .aff!)
    //  - track_alpha (complete playable song in pack_nebula)
    //  - track_broken (missing .aff & .ogg -> must go to incomplete_queue!)
    const fs::path inner = bundle_root / "OuterWrapper" / "NebulaPack_v1";
    write_text_file(inner / "__MACOSX" / "packlist", "junk");
    write_text_file(inner / "packlist",
        "\xEF\xBB\xBF// Fanmade packlist with invalid sections\n"
        "{\"packs\":[\n"
        "  {\"id\":\"pack_nebula\",\"section\":\"free\",\"name_localized\":{\"en\":\"Nebula Works\"},},\n"
        "  {\"id\":\"base\",\"section\":\"story\",\"name_localized\":{\"en\":\"Colliding Base\"}},\n"
        "]}\n");
    write_text_file(inner / "select_pack_nebula.png", png_data);
    write_text_file(inner / "songs" / "songlist",
        "{\"songs\":[\n"
        "  {\"id\":\"track_alpha\",\"set\":\"pack_nebula\",\"title_localized\":{\"en\":\"Starlight Prism\"},\"artist\":\"Astra\",},\n"
        "  {\"id\":\"track_broken\",\"set\":\"pack_nebula\",\"title_localized\":{\"en\":\"Missing Chart\"}},\n"
        "]}\n");
    write_text_file(inner / "songs" / "track_alpha" / "2.aff", aff_sample);
    write_text_file(inner / "songs" / "track_alpha" / "base.ogg", "OggS_mock_audio_payload");
    write_text_file(inner / "songs" / "track_alpha" / "base.jpg", png_data);
    write_text_file(stage_root / "replacement_jacket.png", png_data + "v2");
    write_text_file(stage_root / "missing_chart.aff", aff_sample);
    write_text_file(stage_root / "missing_audio.ogg", "OggS_mock_audio_payload_2");

    VirtualFileSystem vfs;
    CatalogService catalog;
    catalog.set_asset_reader([&vfs](std::string_view p) -> std::optional<std::string> {
        if (auto res = vfs.resolve(p); res && !res->host_path.empty()) {
            std::ifstream ifs(res->host_path, std::ios::binary);
            if (ifs.good()) {
                return std::string(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
            }
        }
        if (p == "songs/packlist") {
            return R"({"packs":[
                {"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}},
                {"id":"single","section":"arcaea","name_localized":{"en":"Memory Archive"}}
            ]})";
        }
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"sayonarahatsukoi","set":"base","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        }
        return std::nullopt;
    });
    catalog.set_original_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") {
            return R"({"packs":[
                {"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}},
                {"id":"single","section":"arcaea","name_localized":{"en":"Memory Archive"}}
            ]})";
        }
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"sayonarahatsukoi","set":"base","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        }
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    OnlineSyncIsolator isolator;
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);
    PlatformBridgeService bridge(store_root.generic_string(), stage_root.generic_string(), nullptr, &dispatcher);
    ModStorageService storage(storage_root.generic_string());
    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    ops_raw->visible_size = {1280.0f, 720.0f};
    MockNode* main_menu_root = ops_raw->alloc_node("MainMenuScene");
    main_menu_root->ignore_anchor = true;
    main_menu_root->size = {1280.0f, 720.0f};
    MockNode* story_btn = ops_raw->alloc_node("storyButton");
    ops_raw->add_child(main_menu_root, story_btn, 1);
    MockNode* ss_root = ops_raw->alloc_node("SongSelectScene");
    ss_root->ignore_anchor = true;
    ss_root->size = {1280.0f, 720.0f};
    CocosBridge ui(std::move(ops));
    const ArkNodeHandle mm_handle = ui.register_scene_root(main_menu_root, "MainMenuScene");
    const ArkNodeHandle ss_handle = ui.register_scene_root(ss_root, "SongSelectScene");
    DummyBinaryImage dummy_img;
    RttiResolver dummy_rtti(dummy_img);
    WritableVTableHookBackend dummy_hk;
    NativeHookRegistry dummy_hooks(&dummy_img, &dummy_hk);
    TouchRouterService touch(dummy_rtti, dummy_hooks, &ui);
    SettingsRegistry settings;

    TestLuaBindings sb;
    UiTreeService ui_tree(&ui);
    ops_raw->button_release_dispatcher = [&](void* raw) { return ui_tree.dispatch_button_release_up(raw); };
    sb.vfs = &vfs;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    sb.isolator = &isolator;
    sb.platform_bridge = &bridge;
    sb.storage = &storage;
    sb.ui = &ui;
    sb.ui_tree = &ui_tree;
    sb.touch = &touch;
    sb.settings = &settings;
    TestLuaHost lua(std::move(sb));
    lua.set_mod_script_root("ark.chart_studio", mod_dir.generic_string());
    lua.set_mod_experimental_apis("ark.chart_studio", true);
    lua.set_mod_memory_limit("ark.chart_studio", 32);
    lua.set_mod_capabilities("ark.chart_studio",
        ARK_CAP_CUSTOM_CHART | ARK_CAP_PLATFORM_UI | ARK_CAP_FILE_IMPORT |
        ARK_CAP_VFS_OVERLAY | ARK_CAP_HUD_OVERLAY | ARK_CAP_SONG_SELECT | ARK_CAP_AUDIO_CONTROL);

    std::string err;
    // 1. Load main.lua directly from disk (compiles & wires ALL 16 modules!)
    ARK_CHECK(lua.execute_file("ark.chart_studio", 0, (mod_dir / "main.lua").generic_string(), &err));
    if (!err.empty()) std::cerr << "main.lua load err: " << err << '\n';
    ARK_CHECK(err.empty());

    // 2. Exercise repair, scanner, pipeline, store, query, hiding, asset patch, layout, UI & MainMenu
    const std::string test_script =
        "local bundle = [[" + bundle_root.generic_string() + "]]\n"
        "local stage = [[" + stage_root.generic_string() + "]]\n"
        "local mm_root = " + std::to_string(mm_handle) + "\n"
        "local ss_root = " + std::to_string(ss_handle) + "\n"
        "local utils = require('core.utils')\n"
        "local state = require('core.state')\n"
        "local store = require('catalog.store')\n"
        "local query = require('catalog.query')\n"
        "local repair = require('importer.songlist_repair')\n"
        "local scanner = require('importer.scanner')\n"
        "local pipeline = require('importer.pipeline')\n"
        "local extensions = require('bridge.extensions')\n"
        "local conflicts = require('bridge.conflicts')\n"
        "local mod_dock = require('bridge.mod_dock')\n"
        "local main_menu = require('bridge.main_menu')\n"
        "local shell = require('ui.shell')\n"
        "\n"
        "-- Responsive layout tiers (desktop / tablet / phone)\n"
        "assert(utils.compute_layout(1280, 720, {left=40, right=40}).tier == 'desktop')\n"
        "assert(utils.compute_layout(900, 700, {}).tier == 'tablet')\n"
        "assert(utils.compute_layout(640, 480, {}).tier == 'phone')\n"
        "\n"
        "-- Tolerant salvage of broken/truncated songlist JSON\n"
        "local broken_json = '{\"id\":\"salvaged_song\", \"artist\":\"Glitch\", \"title_localized\":{\"en\":\"Broken Sky\" BROKEN_END'\n"
        "local parsed_b, mode_b = repair.parse_tolerant(broken_json)\n"
        "assert(parsed_b and mode_b == 'salvaged' and parsed_b.id == 'salvaged_song' and parsed_b.artist == 'Glitch')\n"
        "\n"
        "-- Nested multi-pack directory scan & plan\n"
        "local done_summary = nil\n"
        "assert(pipeline.import_directory(bundle, {}, function(sum) done_summary = sum end))\n"
        "pump_frames(state.runtime.frame_queue, 30)\n"
        "assert(done_summary ~= nil, 'import_directory did not finish')\n"
        "assert(done_summary.packs_imported == 2, 'expected 2 packs, got ' .. tostring(done_summary.packs_imported))\n"
        "assert(done_summary.songs_imported == 1, 'expected 1 song, got ' .. tostring(done_summary.songs_imported))\n"
        "assert(done_summary.songs_incomplete == 1, 'expected 1 incomplete, got ' .. tostring(done_summary.songs_incomplete))\n"
        "\n"
        "-- Verify packlist section fix & official pack collision isolation\n"
        "local pn = ark.json.decode(ark.catalog.read_record_json('pack', 'pack_nebula'))\n"
        "assert(pn and pn.section == 'arcaea' and pn.name_localized.en == 'Nebula Works')\n"
        "local cb = ark.json.decode(ark.catalog.read_record_json('pack', 'custom_base'))\n"
        "assert(cb and cb.section == 'mainstory')\n"
        "\n"
        "-- Verify song BPM inferred from AFF (185) and placed in pack_nebula\n"
        "local sa = ark.json.decode(ark.catalog.read_record_json('song', 'track_alpha'))\n"
        "assert(sa and sa.set == 'pack_nebula' and math.floor(sa.bpm_base + 0.5) == 185)\n"
        "assert(ark.platform.verify_assets('song_track_alpha'))\n"
        "\n"
        "-- AFF telemetry analysis\n"
        "local tele = query.get_aff_telemetry('track_alpha', 2)\n"
        "assert(tele and tele.tap == 2 and tele.hold == 1 and tele.arc == 1 and tele.arctap == 2 and tele.camera_events == 1)\n"
        "\n"
        "-- Single-file hot asset patch via store_patch_file\n"
        "local ok_p, patched = store.patch_song_asset('track_alpha', 'jacket', stage .. '/replacement_jacket.png')\n"
        "assert(ok_p and patched and ark.platform.verify_assets('song_track_alpha'))\n"
        "\n"
        "-- Move song between custom packs\n"
        "assert(store.move_song('track_alpha', 'custom_base'))\n"
        "assert(ark.json.decode(ark.catalog.read_record_json('song', 'track_alpha')).set == 'custom_base')\n"
        "\n"
        "-- Official pack native hiding\n"
        "assert(store.set_pack_hidden('single', true))\n"
        "assert(ark.catalog.is_pack_hidden('single') == true)\n"
        "assert(store.set_pack_hidden('single', false))\n"
        "assert(ark.catalog.is_pack_hidden('single') == false)\n"
        "\n"
        "-- Complete the incomplete song draft with user-supplied .aff and .ogg\n"
        "assert(#state.data.incomplete_queue == 1)\n"
        "local ok_c, ce = pipeline.complete_incomplete(1, {\n"
        "    title = 'Restored Track', artist = 'Studio', bpm = '190',\n"
        "    aff_path = stage .. '/missing_chart.aff', audio_path = stage .. '/missing_audio.ogg',\n"
        "})\n"
        "assert(ok_c, tostring(ce))\n"
        "assert(#state.data.incomplete_queue == 0 and ark.catalog.get_song('track_broken') ~= nil)\n"
        "\n"
        "-- Extensions probe, conflict scanner, Mod Dock registration, font API, standalone scene & modal touch\n"
        "extensions.probe_all()\n"
        "conflicts.scan()\n"
        "assert(mod_dock.register_entry({ id = 'demo.ext', title = 'Demo', order = 40 }))\n"
        "assert(#mod_dock.collect_items({}) >= 2)\n"
        "state.settings.entry_mode = state.ENTRY_MODE.HIJACK_PLAY\n"
        "main_menu.apply(mm_root)\n"
        "main_menu.teardown()\n"
        "local lbl_f = ark.ui.create_label(ss_root, 'Blossoms', 0.7, 5)\n"
        "assert(lbl_f ~= 0)\n"
        "-- set_font exists & safely handles host mock (no crash, rejects traversal)\n"
        "assert(type(ark.ui.set_font) == 'function')\n"
        "assert(ark.ui.set_font(lbl_f, '../escape.ttf') == false)\n"
        "ark.ui.remove(lbl_f)\n"
        "-- Verify monotonic clock (toast auto-fade + deferred SongSelect hijack!), audio_preview channel=0,\n"
        "-- and interactive Mod Settings / Extension quick-config modals\n"
        "local utils = require('core.utils')\n"
        "local audio_preview = require('bridge.audio_preview')\n"
        "assert(audio_preview.channel == 0, 'audio_preview channel must be 0, not -1')\n"
        "local t0 = utils.now_ms()\n"
        "utils.tick_clock(0.5)\n"
        "assert(utils.now_ms() >= t0 + 490, 'utils.now_ms() must advance with tick_clock(dt)')\n"
        "-- Without WebView, shell.mount returns false (CocosUI fallback removed) while passthrough pill works\n"
        "assert(shell.mount(ss_root, 'custom_scene') == false)\n"
        "state.notify('FadeCheck', 0.4)\n"
        "shell.on_frame(0.016)\n"
        "assert(state.runtime.toast_text == 'FadeCheck')\n"
        "utils.tick_clock(0.45)\n"
        "shell.on_frame(0.016)\n"
        "assert(state.runtime.toast_text == '', 'toast must auto-clear after duration expires')\n"
        "shell.mount_passthrough_pill(ss_root)\n"
        "shell.clear_passthrough_pill()\n"
        "shell.unmount(false)\n"
        "\n"
        "-- Cleanup delete\n"
        "assert(store.delete_song('track_alpha', false))\n"
        "assert(store.delete_pack('pack_nebula', 'cascade'))\n";

    const bool e2e_ok = run_studio_import_script(lua, bridge, test_script, err);
    if (!err.empty()) std::cerr << "chart_studio e2e err: " << err << '\n';
    ARK_CHECK(e2e_ok);
    ARK_CHECK(err.empty());

    // 3. Verify real TouchRouter click dispatch for passthrough pill / helper button & cleanup
    const std::string touch_script =
        "local ss_root = " + std::to_string(ss_handle) + "\n"
        "local theme = require('core.theme')\n"
        "_G.__studio_btn_clicks = 0\n"
        "_G.__studio_test_btn = theme.make_button(ss_root, {\n"
        "    x = 100, y = 100, w = 120, h = 44, z = 25, text = 'ClickMe',\n"
        "    on_click = function() _G.__studio_btn_clicks = _G.__studio_btn_clicks + 1 end,\n"
        "})\n";
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0, touch_script, &err));
    ARK_CHECK(err.empty());
    ARK_CHECK(!touch.has_active_modal());
    // Dispatch a real touch tap onto the Studio button (must hit & fire!)
    ARK_CHECK(touch.dispatch_design_touch(0, 160.0f, 122.0f));
    ARK_CHECK(touch.dispatch_design_touch(2, 160.0f, 122.0f));
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0,
        "assert(_G.__studio_btn_clicks == 1, 'studio button did not receive click!')\n"
        "_G.__studio_test_btn:destroy()\n",
        &err));
    ARK_CHECK(err.empty());
    ARK_CHECK(!touch.has_active_modal());

    // Redirect via prioritized Widget::releaseUpEvent() chain (zero dummy child widgets,
    // preserves vanilla press animation & falls through cleanly on teardown / passthrough).
    auto* menu = ops_raw->alloc_node("MainMenuScene");
    auto* solo = ops_raw->alloc_node("soloButton");
    int vanilla_clicks = 0;
    solo->vanilla_click = [&]() { ++vanilla_clicks; };
    ops_raw->add_child(menu, solo, 0);
    menu->named_children["soloButton"] = solo;
    const auto menu_h = ui.register_scene_root(menu, "MainMenuScene");
    ui.set_native_input_gate([&](void* owner) { return touch.allows_native_click(owner); });
    touch.set_running_scene_for_test(menu);
    touch.set_active_scene_context("MainMenuScene", menu, 1);
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0,
        "local root = " + std::to_string(menu_h) + "\n" + R"LUA(
        local state = require("core.state")
        state.settings.entry_mode = state.ENTRY_MODE.HIJACK_PLAY
        state.runtime.native_passthrough = false
        state.runtime.studio_open = false
        local mm = require("bridge.main_menu")
        _G.redirects = 0
        mm.set_on_open_studio(function() _G.redirects = _G.redirects + 1 end)
        mm.apply(root)
        mm.sync()
        assert(mm.is_attached_to(root))
    )LUA", &err));
    ARK_CHECK(solo->children.empty());
    ARK_CHECK(!touch.dispatch_design_touch(0, 0, 0));
    ops_raw->simulate_native_click(solo);
    ARK_CHECK(vanilla_clicks == 0);
    // Child overlay layer blocks both redirect and vanilla click
    touch.register_child_layer_context(ss_root, 2);
    ops_raw->simulate_native_click(solo);
    ARK_CHECK(vanilla_clicks == 0);
    touch.cleanup_scene(ss_root);
    // Teardown restores vanilla Play
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0,
        "assert(_G.redirects == 1)\nrequire('bridge.main_menu').teardown()", &err));
    ARK_CHECK(solo->children.empty());
    ops_raw->simulate_native_click(solo);
    ARK_CHECK(vanilla_clicks == 1);
    ui.set_native_input_gate({});
}

void test_chart_studio_webview_frontend_end_to_end() {
    using namespace ark::core;
    using namespace ark::runtime;

    struct StudioVfsFacet final : public IVfsFacet {
        VirtualFileSystem& ref;
        explicit StudioVfsFacet(VirtualFileSystem& r) : ref(r) {}
        VirtualFileSystem& vfs() noexcept override { return ref; }
        const VirtualFileSystem& vfs() const noexcept override { return ref; }
    };

    struct StudioWebViewRecorder {
        std::vector<WebViewBackendOpenRequest> opened;
        std::vector<uint64_t> closed;
        std::vector<std::pair<uint64_t, std::string>> evals;

        WebViewBackend make_backend() {
            WebViewBackend b;
            b.open = [this](const WebViewBackendOpenRequest& req, std::string&) {
                opened.push_back(req);
                return true;
            };
            b.close = [this](uint64_t h) { closed.push_back(h); };
            b.set_visible = [](uint64_t, bool) {};
            b.set_paused = [](uint64_t, bool) {};
            b.eval_js = [this](uint64_t h, const std::string& js) { evals.emplace_back(h, js); };
            b.reload = [](uint64_t) {};
            b.get_safe_area = []() { return WebViewSafeAreaInsets{0.0f, 0.0f, 0.0f, 0.0f}; };
            return b;
        }
    };

    const fs::path repo_root = fs::path(__FILE__).parent_path().parent_path();
    const fs::path mod_dir = repo_root / "examples" / "ark.chart_studio";
    ARK_CHECK(fs::is_regular_file(mod_dir / "web" / "index.html"));
    ARK_CHECK(fs::is_regular_file(mod_dir / "web" / "styles.css"));
    ARK_CHECK(fs::is_regular_file(mod_dir / "web" / "app.js"));
    ARK_CHECK(fs::is_regular_file(mod_dir / "web" / "art" / "bg_light.jpg"));
    ARK_CHECK(fs::is_regular_file(mod_dir / "web" / "art" / "bg_dark.jpg"));
    ARK_CHECK(fs::is_regular_file(mod_dir / "web" / "art" / "cover_default.jpg"));

    const files::ScopedTempDir temp_root("chart_studio_webview_e2e");
    const auto& tmp = temp_root.path();
    const fs::path store_root = tmp / "store";
    const fs::path stage_root = tmp / "stage";
    const fs::path storage_root = tmp / "mod_storage";
    const fs::path bundle_root = stage_root / "pack_bundle";
    fs::create_directories(store_root);
    fs::create_directories(storage_root);

    static constexpr uint8_t kPng1x1[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89,
        0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41, 0x54,
        0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00, 0x05, 0x00, 0x01,
        0x0D, 0x0A, 0x2D, 0xB4,
        0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82
    };
    const std::string png_data(reinterpret_cast<const char*>(kPng1x1), sizeof(kPng1x1));
    const std::string aff_sample =
        "AudioOffset:12\n-\n"
        "timing(0,185.00,4.00);\n"
        "(1000,1);\n(1500,2);\nhold(2000,3000,3);\n"
        "arc(3500,4500,0.00,1.00,s,1.00,1.00,0,none,false);\n"
        "arc(5000,6000,0.50,0.50,s,1.00,1.00,0,none,true)[arctap(5200),arctap(5600)];\n";

    write_text_file(bundle_root / "packlist",
        R"({"packs":[{"id":"pack_nebula","section":"arcaea","name_localized":{"en":"Nebula Works"}}]})");
    write_text_file(bundle_root / "select_pack_nebula.png", png_data);
    write_text_file(bundle_root / "songs" / "songlist",
        R"({"songs":[{"id":"track_alpha","set":"pack_nebula","title_localized":{"en":"Starlight Prism"},"artist":"Astra","bpm":"185","bpm_base":185,"difficulties":[{"ratingClass":2,"rating":10,"ark_difficulty_label":"Spherical","ark_difficulty_color":"#D6CA30FF","ark_diff_side":0}]}]})");
    write_text_file(bundle_root / "songs" / "track_alpha" / "2.aff", aff_sample);
    write_text_file(bundle_root / "songs" / "track_alpha" / "base.ogg", "OggS_mock_audio_payload");
    write_text_file(bundle_root / "songs" / "track_alpha" / "base.jpg", png_data);

    VirtualFileSystem vfs;
    CatalogService catalog;
    catalog.set_asset_reader([&vfs](std::string_view p) -> std::optional<std::string> {
        if (auto res = vfs.resolve(p); res && !res->host_path.empty()) {
            std::ifstream ifs(res->host_path, std::ios::binary);
            if (ifs.good()) {
                return std::string(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
            }
        }
        if (p == "songs/packlist") {
            return R"({"packs":[
                {"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}},
                {"id":"single","section":"arcaea","name_localized":{"en":"Memory Archive"}}
            ]})";
        }
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"sayonarahatsukoi","set":"base","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        }
        return std::nullopt;
    });
    catalog.set_original_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") {
            return R"({"packs":[
                {"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}},
                {"id":"single","section":"arcaea","name_localized":{"en":"Memory Archive"}}
            ]})";
        }
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"sayonarahatsukoi","set":"base","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        }
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    OnlineSyncIsolator isolator;
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);
    PlatformBridgeService bridge(store_root.generic_string(), stage_root.generic_string(), nullptr, &dispatcher);
    ModStorageService storage(storage_root.generic_string());
    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    ops_raw->visible_size = {1280.0f, 720.0f};
    MockNode* ss_root = ops_raw->alloc_node("SongSelectScene");
    ss_root->ignore_anchor = true;
    ss_root->size = {1280.0f, 720.0f};
    CocosBridge ui(std::move(ops));
    const ArkNodeHandle ss_handle = ui.register_scene_root(ss_root, "SongSelectScene");
    DummyBinaryImage dummy_img;
    RttiResolver dummy_rtti(dummy_img);
    WritableVTableHookBackend dummy_hk;
    NativeHookRegistry dummy_hooks(&dummy_img, &dummy_hk);
    TouchRouterService touch(dummy_rtti, dummy_hooks, &ui);
    SettingsRegistry settings;

    StudioVfsFacet vfs_facet(vfs);
    StudioWebViewRecorder rec;
    WebViewService wv_svc((repo_root / "examples").generic_string(), false, nullptr, &dispatcher);
    wv_svc.bind_backend(rec.make_backend());
    wv_svc.set_vfs_facet(&vfs_facet);

    TestLuaBindings sb;
    UiTreeService ui_tree(&ui);
    ops_raw->button_release_dispatcher = [&](void* raw) { return ui_tree.dispatch_button_release_up(raw); };
    sb.vfs = &vfs;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    sb.isolator = &isolator;
    sb.platform_bridge = &bridge;
    sb.storage = &storage;
    sb.ui = &ui;
    sb.ui_tree = &ui_tree;
    sb.touch = &touch;
    sb.settings = &settings;
    sb.webview = &wv_svc;
    TestLuaHost lua(std::move(sb));
    lua.set_mod_script_root("ark.chart_studio", mod_dir.generic_string());
    lua.set_mod_experimental_apis("ark.chart_studio", true);
    lua.set_mod_memory_limit("ark.chart_studio", 32);
    lua.set_mod_capabilities("ark.chart_studio",
        ARK_CAP_CUSTOM_CHART | ARK_CAP_PLATFORM_UI | ARK_CAP_FILE_IMPORT |
        ARK_CAP_VFS_OVERLAY | ARK_CAP_HUD_OVERLAY | ARK_CAP_SONG_SELECT | ARK_CAP_AUDIO_CONTROL);

    std::string err;
    ARK_CHECK(lua.execute_file("ark.chart_studio", 0, (mod_dir / "main.lua").generic_string(), &err));
    if (!err.empty()) std::cerr << "chart_studio webview main.lua err: " << err << '\n';
    ARK_CHECK(err.empty());

    const std::string setup_script =
        "local bundle = [[" + bundle_root.generic_string() + "]]\n"
        "local ss_root = " + std::to_string(ss_handle) + "\n"
        "local state = require('core.state')\n"
        "local pipeline = require('importer.pipeline')\n"
        "local shell = require('ui.shell')\n"
        "local web_shell = require('ui.web_shell')\n"
        "assert(ark.webview.is_available() == true)\n"
        "assert(web_shell.should_use_webview() == true)\n"
        "local done_sum = nil\n"
        "assert(pipeline.import_directory(bundle, {}, function(sum) done_sum = sum end))\n"
        "pump_frames(state.runtime.frame_queue, 20)\n"
        "assert(done_sum and done_sum.packs_imported == 1 and done_sum.songs_imported == 1)\n"
        "assert(shell.mount(ss_root, 'custom_scene'))\n"
        "assert(web_shell.is_open() == true)\n";
    ARK_CHECK(run_studio_import_script(lua, bridge, setup_script, err));
    if (!err.empty()) std::cerr << "chart_studio webview setup err: " << err << '\n';
    ARK_CHECK(err.empty());

    // 1. Verify WebView opened cleanly without blocking initial_data, then async get_snapshot returns catalog
    ARK_CHECK(rec.opened.size() == 1);
    const uint64_t h = rec.opened[0].handle;
    ARK_CHECK(rec.opened[0].entry_url == "ark-mod://ark.chart_studio/web/index.html");

    auto step_studio_frames = [&](int count) {
        std::string step_err;
        ARK_CHECK(lua.execute_script("ark.chart_studio", 0,
            "local web_shell = require('ui.web_shell')\n"
            "for _ = 1, " + std::to_string(count) + " do web_shell.on_frame(0.016) end\n",
            &step_err));
        ARK_CHECK(step_err.empty());
    };

    rec.evals.clear();
    wv_svc.post_js_message(h, R"({"type":"invoke","id":99,"method":"get_snapshot","payload":{}})");
    wv_svc.drain_on_main_thread();
    step_studio_frames(12);
    auto has_custom_difficulty = [](std::string_view js) {
        return js.find("\"diff_label\":\"Spherical\"") != std::string_view::npos &&
               js.find("\"diff_color\":\"#D6CA30FF\"") != std::string_view::npos &&
               js.find("\"diff_side\":0") != std::string_view::npos;
    };
    bool saw_snapshot = false;
    for (const auto& [eh, js] : rec.evals) {
        if (eh == h && js.find("id:99,ok:true") != std::string::npos &&
            js.find("track_alpha") != std::string::npos &&
            js.find("pack_nebula") != std::string::npos) {
            ARK_CHECK(has_custom_difficulty(js));
            saw_snapshot = true;
        }
    }
    ARK_CHECK(saw_snapshot);

    // 2. Verify all frontend static assets, bespoke artwork, and /_ark/vfs/ jackets resolve 200 OK
    const auto r_html = wv_svc.resolve_asset(h, "ark-mod://ark.chart_studio/web/index.html");
    ARK_CHECK(r_html.status_code == 200);
    ARK_CHECK(r_html.mime_type == "text/html; charset=utf-8");
    ARK_CHECK(r_html.csp_header.find("connect-src 'none'") != std::string::npos);
    ARK_CHECK(r_html.body.find("id=\"sceneCurtain\"") != std::string::npos);
    ARK_CHECK(r_html.body.find("id=\"viewWipe\"") != std::string::npos);

    const auto r_css = wv_svc.resolve_asset(h, "https://ark-mod.invalid/ark.chart_studio/web/styles.css");
    ARK_CHECK(r_css.status_code == 200);
    ARK_CHECK(r_css.mime_type == "text/css; charset=utf-8");
    ARK_CHECK(r_css.body.find("art/bg_light.jpg") != std::string::npos);
    ARK_CHECK(r_css.body.find("art/bg_dark.jpg") != std::string::npos);
    ARK_CHECK(r_css.body.find("crystalRippleOut") != std::string::npos);

    const auto r_js = wv_svc.resolve_asset(h, "ark-mod://ark.chart_studio/web/app.js");
    ARK_CHECK(r_js.status_code == 200);
    ARK_CHECK(r_js.mime_type == "application/javascript; charset=utf-8");
    ARK_CHECK(r_js.body.find("playIntroCurtain") != std::string::npos);
    ARK_CHECK(r_js.body.find("playCrystalSynth") != std::string::npos);

    for (const char* art_name : {"bg_light.jpg", "bg_dark.jpg", "cover_default.jpg"}) {
        const auto r_art = wv_svc.resolve_asset(
            h, std::string("ark-mod://ark.chart_studio/web/art/") + art_name);
        ARK_CHECK(r_art.status_code == 200);
        ARK_CHECK(r_art.mime_type == "image/jpeg");
        ARK_CHECK(r_art.body.size() > 100000);
    }

    const auto r_vfs_jacket = wv_svc.resolve_asset(
        h, "ark-mod://ark.chart_studio/_ark/vfs/songs/track_alpha/base.jpg?r=1");
    ARK_CHECK(r_vfs_jacket.status_code == 200);
    ARK_CHECK(r_vfs_jacket.body == png_data);

    // Lua source & chart .aff files MUST remain strictly blocked from WebView
    ARK_CHECK(wv_svc.resolve_asset(h, "ark-mod://ark.chart_studio/main.lua").status_code == 403);
    ARK_CHECK(wv_svc.resolve_asset(h, "ark-mod://ark.chart_studio/_ark/vfs/songs/track_alpha/2.aff").status_code == 403);

    // 3. Exercise live JS -> Lua RPCs (detail telemetry, favorite, theme/lang/sfx prefs, pack hide, audio seek/fade, SFX)
    rec.evals.clear();
    wv_svc.post_js_message(h, R"({"type":"invoke","id":1,"method":"get_song_detail","payload":{"song_id":"track_alpha","diff":2,"auto_play":false}})");
    wv_svc.post_js_message(h, R"({"type":"invoke","id":2,"method":"toggle_favorite","payload":{"song_id":"track_alpha"}})");
    wv_svc.post_js_message(h, R"({"type":"invoke","id":3,"method":"update_ui_prefs","payload":{"web_theme":"dark","web_lang":"en","web_sfx":"crystal"}})");
    wv_svc.post_js_message(h, R"({"type":"invoke","id":4,"method":"set_pack_hidden","payload":{"pack_id":"single","hidden":true}})");
    wv_svc.post_js_message(h, R"({"type":"invoke","id":5,"method":"get_mod_settings_list","payload":{}})");
    wv_svc.post_js_message(h, R"({"type":"invoke","id":7,"method":"audio_seek","payload":{"ratio":0.5}})");
    wv_svc.post_js_message(h, R"({"type":"invoke","id":8,"method":"audio_fade_stop","payload":{"duration":0.2}})");
    wv_svc.post_js_message(h, R"({"type":"event","event":"sfx","payload":{"kind":"pack_open","id":13}})");
    wv_svc.drain_on_main_thread();
    step_studio_frames(24);

    bool saw_detail_telemetry = false;
    bool saw_mod_settings = false;
    for (const auto& [eh, js] : rec.evals) {
        if (eh == h && js.find("id:1,ok:true") != std::string::npos && js.find("Starlight Prism") != std::string::npos &&
            js.find("\"arctap\":2") != std::string::npos) {
            ARK_CHECK(has_custom_difficulty(js));
            saw_detail_telemetry = true;
        }
        if (eh == h && js.find("id:5,ok:true") != std::string::npos && js.find("ark.chart_studio") != std::string::npos) {
            saw_mod_settings = true;
        }
    }
    ARK_CHECK(saw_detail_telemetry);
    ARK_CHECK(saw_mod_settings);

    const std::string verify_mutations =
        "local state = require('core.state')\n"
        "local ap = require('bridge.audio_preview')\n"
        "assert(state.data.favorites.track_alpha == true)\n"
        "assert(state.data.ui.web_theme == 'dark')\n"
        "assert(state.data.ui.web_lang == 'en')\n"
        "assert(state.data.ui.web_sfx == 'crystal')\n"
        "assert(ark.catalog.is_pack_hidden('single') == true)\n"
        "local st = ap.get_status()\n"
        "assert(type(st) == 'table' and st.progress == 0)\n";
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0, verify_mutations, &err));
    ARK_CHECK(err.empty());

    // 4. Verify legacy CocosUI switch is removed and prepare_exit + finish_exit close WebView cleanly
    ARK_CHECK(r_js.body.find("switch_to_cocos") == std::string::npos);
    wv_svc.post_js_message(h, R"({"type":"invoke","id":6,"method":"prepare_exit","payload":{"mode":"return_parent"}})");
    wv_svc.post_js_message(h, R"({"type":"invoke","id":9,"method":"finish_exit","payload":{"mode":"return_parent"}})");
    wv_svc.drain_on_main_thread();
    step_studio_frames(6);

    const std::string verify_exit =
        "local web_shell = require('ui.web_shell')\n"
        "local shell = require('ui.shell')\n"
        "assert(web_shell.is_open() == false)\n"
        "shell.unmount(false)\n";
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0, verify_exit, &err));
    ARK_CHECK(err.empty());

    wv_svc.shutdown();
}

void test_security_audit_regressions() {
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. P1 #1: ModScanner confines entry_script, native_entry, asset_root inside mod_dir
    {
        std::string err;
        ARK_CHECK(!ModScanner::parse_manifest_json(
            R"({"id":"evil.esc1","entry_script":"../outside.lua"})", "/mods/evil", &err).has_value());
        ARK_CHECK(!ModScanner::parse_manifest_json(
            R"({"id":"evil.esc2","entry_script":"/etc/passwd"})", "/mods/evil", &err).has_value());
        ARK_CHECK(!ModScanner::parse_manifest_json(
            R"({"id":"evil.esc3","native_entry":"../../libevil.so"})", "/mods/evil", &err).has_value());
        ARK_CHECK(!ModScanner::parse_manifest_json(
            R"({"id":"evil.esc4","asset_root":"../other_mod/assets"})", "/mods/evil", &err).has_value());
        ARK_CHECK(!ModScanner::parse_manifest_json(
            R"({"id":"evil.esc5","asset_root":"/tmp/abs"})", "/mods/evil", &err).has_value());
        auto ok_dot = ModScanner::parse_manifest_json(
            R"({"id":"ok.dot","entry_script":"main.lua","asset_root":"."})", "/mods/ok", &err);
        ARK_CHECK(ok_dot.has_value());
        ARK_CHECK(ok_dot->manifest.entry_script == "/mods/ok/main.lua");
        ARK_CHECK(ok_dot->manifest.asset_root == "/mods/ok");
    }

    // 2. P2 #5: HookArbitrationService epoch guard stops stale default_fallback from clobbering new claim
    {
        HookArbitrationService hooks;
        int fallback_calls = 0;
        HookPointDescriptor desc{};
        desc.id = "test.epoch.point";
        desc.allowed_modes = kHookModeReplace;
        ARK_CHECK(hooks.register_point(desc, [&]() { ++fallback_calls; }));

        ark::runtime::HookHandle h1 = kInvalidHookHandle;
        ark::runtime::HookHandle h2 = kInvalidHookHandle;
        auto r1 = hooks.claim_replace(
            "test.epoch.point", "mod.a", ClaimOptions{},
            [](HookPayload&) { return true; },
            [&](std::string_view) {
                // Re-entrantly install a new claim during mod.a's on_release!
                auto r2 = hooks.claim_replace(
                    "test.epoch.point", "mod.b", ClaimOptions{},
                    [](HookPayload&) { return true; });
                ARK_CHECK(r2.ok);
                h2 = r2.handle;
            });
        ARK_CHECK(r1.ok);
        h1 = r1.handle;
        ARK_CHECK(hooks.release(h1, "mod.a"));
        // mod.b claimed the slot during on_release, so default_fallback MUST NOT have fired!
        ARK_CHECK(fallback_calls == 0);
        ARK_CHECK(hooks.has_active_claim("test.epoch.point"));
        // Now releasing mod.b with no superseding claim MUST fire default_fallback!
        ARK_CHECK(hooks.release(h2, "mod.b"));
        ARK_CHECK(fallback_calls == 1);
    }

    // An explicit, unmanaged unregister must withdraw the endpoint and wait
    // for the borrowed callback. Managed retirement uses the A06 owner gate.
    {
        ModBus bus;
        uint32_t payload = 42;
        std::promise<void> entered, release;
        auto started = entered.get_future();
        auto released = release.get_future();
        std::atomic<bool> finished{false};
        bool drained = false;
        size_t delivered = 0;
        size_t removed = 0;
        const auto timeout = std::chrono::seconds(10);
        ARK_CHECK(bus.export_native_api("mod.bin_sub", "status", 1, &payload, sizeof(payload)));
        ArkModApiExport status{};
        auto visible = [&] { return bus.import_native_api("mod.bin_sub", "status", 1, &status); };
        ARK_CHECK(visible());
        const auto h = bus.subscribe_binary("mod.bin_sub", "test.topic", [&](const ArkModBinaryEvent&) {
            entered.set_value();
            if (released.wait_for(timeout) == std::future_status::ready) finished.store(true);
        });
        ARK_CHECK(h != 0);
        std::jthread publisher([&] {
            delivered = bus.publish_binary("sender", "test.topic", 1u, &payload, sizeof(payload));
        });
        ARK_CHECK(started.wait_for(timeout) == std::future_status::ready);
        std::jthread unregister([&] {
            removed = bus.unregister_mod("mod.bin_sub");
            drained = finished.load();
        });
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (visible() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        const bool withdrawn = !visible() && !finished.load();
        release.set_value();
        publisher.join();
        unregister.join();
        ARK_CHECK(withdrawn && drained && finished.load());
        ARK_CHECK(delivered == 1u && removed == 2u);
    }

    // 4. P2 #7: VFS dynamic_host_dir must not serve stale positive cache after file deletion
    {
        const files::ScopedTempDir temp_root("vfs_dyn_cache");
        const auto& tmp = temp_root.path();
        const fs::path f = tmp / "track.ogg";
        write_text_file(f, "OggS");

        class FsStorage final : public IStorageProvider {
        public:
            std::string mods_root_dir() const override { return {}; }
            std::string cache_dir() const override { return {}; }
            std::string logs_dir() const override { return {}; }
            bool file_exists(std::string_view p) const override {
                std::error_code ec;
                return fs::is_regular_file(core::path_from_utf8(p), ec);
            }
        } storage;

        VirtualFileSystem vfs(&storage);
        VfsMountOptions dyn_opts{};
        dyn_opts.dynamic_host_dir = true;
        ARK_CHECK(vfs.mount_directory("mod.dyn", 10, "songs/dyn", core::path_to_generic_utf8(tmp), dyn_opts));
        ARK_CHECK(vfs.resolve("songs/dyn/track.ogg").has_value());
        std::error_code ec;
        fs::remove(f, ec);
        // Without a mount_generation change, the deleted file MUST NOT remain cached!
        ARK_CHECK(!vfs.resolve("songs/dyn/track.ogg").has_value());
    }

    // 5. P2 #9: Custom JSON-RPC methods enforce client mod_scope against method owner
    {
        IpcJsonRpcRouter router;
        router.set_session_token("tok-scope-check");
        router.authorize_dev_mod_scope("mod.a");
        router.authorize_dev_mod_scope("mod.b");
        std::string err;
        ARK_CHECK(router.register_custom_method(
            "mod.b", "b.secret",
            [](uint64_t, const json::JsonVal&) {
                IpcJsonRpcRouter::RpcCallResult r;
                r.ok = true;
                r.result = json::JsonVal{1.0};
                return r;
            },
            &err));
        const std::string hs_a = router.process_request_json(
            1, R"({"jsonrpc":"2.0","id":1,"method":"ark.handshake","params":{"protocol_version":"1.0","token":"tok-scope-check","mod_scope":["mod.a"]}})");
        ARK_CHECK(hs_a.find("\"authenticated\":true") != std::string::npos);
        const std::string denied = router.process_request_json(
            1, R"({"jsonrpc":"2.0","id":2,"method":"b.secret","params":{}})");
        ARK_CHECK(denied.find("-32005") != std::string::npos);
        const std::string hs_b = router.process_request_json(
            2, R"({"jsonrpc":"2.0","id":3,"method":"ark.handshake","params":{"protocol_version":"1.0","token":"tok-scope-check","mod_scope":["mod.b"]}})");
        ARK_CHECK(hs_b.find("\"authenticated\":true") != std::string::npos);
        const std::string allowed = router.process_request_json(
            2, R"({"jsonrpc":"2.0","id":4,"method":"b.secret","params":{}})");
        ARK_CHECK(allowed.find("\"result\":1") != std::string::npos);
    }
}

void test_phase1_runtime_vfs_exists_lenient_json_side_and_zip() {
    using namespace ark::core;
    using namespace ark::runtime;

    const files::ScopedTempDir temp_root("phase1_runtime");
    const auto& tmp = temp_root.path();
    const fs::path store_root = tmp / "store";
    const fs::path stage_root = tmp / "stage";
    const fs::path storage_root = tmp / "mod_storage";
    const fs::path big_dir = stage_root / "pick_big";
    fs::create_directories(store_root);
    fs::create_directories(storage_root);
    fs::create_directories(big_dir);

    VirtualFileSystem vfs;
    vfs.set_apk_asset_lister([](std::string_view prefix, bool /*recursive*/,
                                const std::function<bool(std::string_view)>& emit) {
        static const char* kAssets[] = {
            "img/bg/1080/native_sky.jpg",
            "img/bg/base_light.jpg",
        };
        for (const char* a : kAssets) {
            std::string_view sv(a);
            if (prefix.empty() || sv.starts_with(prefix)) {
                if (!emit(sv)) break;
            }
        }
    });

    CatalogService catalog;
    catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}}]})";
        if (p == "songs/songlist") return R"({"songs":[]})";
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    OnlineSyncIsolator isolator;
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);
    PlatformBridgeService bridge(store_root.generic_string(), stage_root.generic_string(), nullptr, &dispatcher);
    ModStorageService storage(storage_root.generic_string());

    // Create a >2.1 MiB songlist file to verify read_import_text 16 MiB cap for songlist
    {
        std::string huge = "{\"songs\":[";
        for (int i = 0; i < 5500; ++i) {
            if (i > 0) huge += ",";
            huge += "{\"id\":\"s" + std::to_string(i) + "\",\"artist\":\"Composer_" + std::to_string(i) +
                    "\",\"title_localized\":{\"en\":\"Long Track Title Padding For Two Megabyte Boundary Test " +
                    std::to_string(i) + "\",\"ja\":\"テスト曲タイトルパディング" + std::to_string(i) +
                    "\"},\"bpm\":\"180\",\"bpm_base\":180,\"side\":4,\"bg\":\"base_light\",\"difficulties\":["
                    "{\"ratingClass\":0,\"rating\":3,\"chartDesigner\":\"D\",\"jacketDesigner\":\"J\"},"
                    "{\"ratingClass\":1,\"rating\":6,\"chartDesigner\":\"D\",\"jacketDesigner\":\"J\"},"
                    "{\"ratingClass\":2,\"rating\":9,\"chartDesigner\":\"D\",\"jacketDesigner\":\"J\"}]}";
        }
        huge += "]}";
        ARK_CHECK(huge.size() > 2u * 1024u * 1024u);
        write_text_file(big_dir / "songlist", huge);
    }

    // Create a custom song with side = 4 (Konzetsu) + custom background to verify side preservation & resolve_bg_path
    const fs::path song_dir = big_dir / "konzetsu_song";
    write_text_file(song_dir / "2.aff", "AudioOffset:0\n-\ntiming(0,180.00,4.00);\n(1000,1);\n");
    write_text_file(song_dir / "base.ogg", "OggS_mock");
    write_text_file(song_dir / "base.jpg", "jpg_mock");
    write_text_file(song_dir / "bg.png", "png_mock");

    // Create a small ZIP archive to verify optional opts.max_entries argument on extract_zip_secure
    const fs::path zip_path = stage_root / "pick_z.zip";
    const fs::path zip_src = tmp / "zip_src";
    write_text_file(zip_src / "a.txt", "hello");
    write_text_file(zip_src / "b.txt", "world");
    std::vector<ZipWriteEntry> zentries;
    SecureZipWriter::collect_directory_entries(zip_src, "", zentries);
    ARK_CHECK(SecureZipWriter::create_from_entries(zip_path.generic_string(), zentries).ok);

    TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    sb.isolator = &isolator;
    sb.platform_bridge = &bridge;
    sb.storage = &storage;
    TestLuaHost lua(std::move(sb));
    lua.set_mod_capabilities("test.phase1",
        ARK_CAP_VFS_OVERLAY | ARK_CAP_FILE_IMPORT | ARK_CAP_PLATFORM_UI | ARK_CAP_CUSTOM_CHART);

    const std::string script =
        "local big_dir = [[" + big_dir.generic_string() + "]]\n"
        "local song_dir = [[" + song_dir.generic_string() + "]]\n"
        "local zip_path = [[" + zip_path.generic_string() + "]]\n"
        "local out_tight = [[" + (stage_root / "out_tight").generic_string() + "]]\n"
        "local out_ok = [[" + (stage_root / "out_ok").generic_string() + "]]\n"
        "-- 1. ark.vfs.exists\n"
        "assert(ark.vfs.exists('img/bg/1080/native_sky.jpg') == true)\n"
        "assert(ark.vfs.exists('img/bg/1080/missing_sky.jpg') == false)\n"
        "-- 2. ark.json.decode_lenient: BOM, comments, trailing commas, strings with // & ,}\n"
        "local messy = '\\239\\187\\191// header\\n{\"url\":\"https://a.b/,}\", /* mid */ \"arr\":[1,2,],}'\n"
        "local v, info = ark.json.decode_lenient(messy)\n"
        "assert(v and v.url == 'https://a.b/,}' and #v.arr == 2 and info.mode == 'cleaned')\n"
        "-- 3. ark.json.decode_lenient: salvage broken aggregated songlist\n"
        "local broken = '{\"songs\":[{\"id\":\"ok1\",\"side\":4}, {\"id\":\"bad\", BROKEN}, {\"id\":\"ok2\",\"side\":1}]}'\n"
        "local sv, sinfo = ark.json.decode_lenient(broken)\n"
        "assert(sv and type(sv.songs) == 'table' and #sv.songs == 2)\n"
        "assert(sv.songs[1].id == 'ok1' and sv.songs[2].id == 'ok2')\n"
        "assert(sinfo.mode == 'salvaged' and sinfo.salvaged_count == 2 and sinfo.skipped_count == 1)\n"
        "-- 4. read_import_text supports >2 MiB songlist\n"
        "local huge_txt, herr = ark.platform.read_import_text(big_dir, 'songlist')\n"
        "assert(type(huge_txt) == 'string' and #huge_txt > 2097152, tostring(herr))\n"
        "local huge_doc = ark.json.decode(huge_txt)\n"
        "assert(huge_doc and #huge_doc.songs == 5500 and huge_doc.songs[1].side == 4)\n"
        "-- 5. live_catalog_json preserves side = 4 (Konzetsu) & resolve_bg_path reflects custombg_\n"
        "assert(ark.catalog.hot_register_pack({\n"
        "  pack_id = 'pk_kon', pack_json = '{\"id\":\"pk_kon\",\"section\":\"arcaea\",\"name_localized\":{\"en\":\"Kon\"}}'\n"
        "}))\n"
        "assert(ark.catalog.hot_register_song({\n"
        "  song_id = 'konzetsu_song', pack_id = 'pk_kon', directory = song_dir, revision = 'rev42',\n"
        "  aff_filename = '2.aff', audio_filename = 'base.ogg', jacket_filename = 'base.jpg', background_filename = 'bg.png',\n"
        "  song_json = '{\"id\":\"konzetsu_song\",\"set\":\"pk_kon\",\"title_localized\":{\"en\":\"K\"},\"artist\":\"A\",\"bpm\":\"180\",\"bpm_base\":180,\"side\":4,\"bg\":\"orig_bg\",\"difficulties\":[{\"ratingClass\":2,\"rating\":10}]}'\n"
        "}))\n"
        "local reg_json = ark.json.decode(ark.catalog.read_record_json('song', 'konzetsu_song'))\n"
        "assert(reg_json and reg_json.side == 4, 'side=4 must not be clamped to 0..3!')\n"
        "local bgp = ark.catalog.resolve_bg_path('konzetsu_song', 2)\n"
        "assert(bgp == 'img/bg/1080/custombg_konzetsu_song_rev42.jpg', 'got bgp=' .. tostring(bgp))\n"
        "assert(ark.vfs.exists('img/bg/1080/custombg_konzetsu_song_rev42.jpg') == true)\n"
        "-- 6. extract_zip_secure optional opts.max_entries\n"
        "local ok_tight, err_tight = ark.platform.extract_zip_secure(zip_path, out_tight, { max_entries = 1 })\n"
        "assert(ok_tight == false and tostring(err_tight):find('limit', 1, true))\n"
        "local ok_z, cnt_z = ark.platform.extract_zip_secure(zip_path, out_ok, { max_entries = 16 })\n"
        "assert(ok_z == true and cnt_z == 2)\n";

    std::string err;
    const bool ok = lua.execute_script("test.phase1", 0, script, &err);
    if (!err.empty()) std::cerr << "phase1 runtime err: " << err << '\n';
    ARK_CHECK(ok);
    ARK_CHECK(err.empty());

    lua.set_mod_experimental_apis("test.phase1", true);
    const auto async_out = (stage_root / "async_out").generic_string();
    const auto target = (stage_root / "copied.txt").generic_string();
    ARK_CHECK(lua.execute_script("test.phase1", 0,
        "local zip, dir, dst = [[" + zip_path.generic_string() + "]], [[" + async_out + "]], [[" + target + "]]\n"
        "local outside = [[" + (tmp / "outside.txt").generic_string() + "]]\n" + R"LUA(
        local p = ark.platform
        async_steps = 0
        local unpack, copy, denied
        unpack = assert(p.extract_zip_secure_async(zip, dir, 16, function(n, err, id)
            assert(id == unpack and n == 2 and err == "" and async_steps == 0)
            async_steps = 1
            copy = assert(p.copy_import_file_async(dir .. "/a.txt", dst, function(count, msg, rid)
                assert(rid == copy and count == 1 and msg == "" and async_steps == 1)
                async_steps = 2
                denied = assert(p.copy_import_file_async(dst, outside, function(bad, reason, token)
                    assert(token == denied and bad == nil and #reason > 0 and async_steps == 2)
                    async_steps = 3
                end))
            end))
        end))
        assert(unpack > 0 and async_steps == 0)
    )LUA", &err));
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (bridge.status().pending_requests && std::chrono::steady_clock::now() < limit) {
        dispatcher.drain();
        std::this_thread::yield();
    }
    ARK_CHECK(!bridge.status().pending_requests && !fs::exists(tmp / "outside.txt"));
    ARK_CHECK(lua.execute_script("test.phase1", 0, "assert(async_steps == 3)", &err));
    ARK_CHECK(PlatformBridgeService::sha256_file(target) == PlatformBridgeService::sha256_file((zip_src / "a.txt").generic_string()));
}

void test_chart_studio_phase1_bg_hash_chain_unknown_and_aggregated() {
    using namespace ark::core;
    using namespace ark::runtime;

    const fs::path repo_root = fs::path(__FILE__).parent_path().parent_path();
    const fs::path mod_dir = repo_root / "examples" / "ark.chart_studio";
    const files::ScopedTempDir temp_root("chart_studio_phase1");
    const auto& tmp = temp_root.path();
    const fs::path store_root = tmp / "store";
    const fs::path stage_root = tmp / "stage";
    const fs::path storage_root = tmp / "mod_storage";
    fs::create_directories(store_root);
    fs::create_directories(storage_root);

    static constexpr uint8_t kPng1x1[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89,
        0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41, 0x54,
        0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00, 0x05, 0x00, 0x01,
        0x0D, 0x0A, 0x2D, 0xB4,
        0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82
    };
    const std::string png_data(reinterpret_cast<const char*>(kPng1x1), sizeof(kPng1x1));
    const std::string aff_v1 = "AudioOffset:0\n-\ntiming(0,180.00,4.00);\n(1000,1);\n(2000,2);\n";
    const std::string aff_v2 = "AudioOffset:0\n-\ntiming(0,190.00,4.00);\n(1000,3);\n(2500,4);\n";
    const std::string aff_byd = "AudioOffset:0\n-\ntiming(0,180.00,4.00);\n(500,1);\n(750,2);\n";

    // Bundle 1: Aggregated songlist with:
    //  - UTF-8 BOM, comments, trailing commas, AND 1 broken entry inside songs[] (tests pure-Lua salvager!)
    //  - Stray .ogg in parent songs/ dir (must NOT misclassify parent dir as single song!)
    //  - deleted: true entry (must be filtered out, NOT sent to incomplete_queue!)
    //  - dl_ocean_song folder with missing package BG "custom_ocean", local "custom_ocean.png", NO base.jpg
    //    (must match BG without misassigning it as jacket!), explicit rating: 0, AND unknown extra files + subfolder!
    //  - test (aff_v1) with native_sky BG (exists in package -> native_ok)
    //  - fallback_bg_song with nonexistent BG & bg_daynight -> missing_fallback & cleaned bg_daynight
    //  - orphan_song (in songlist without folder -> unmatched_shared)
    const fs::path b1 = stage_root / "pick_b1";
    write_text_file(b1 / "songs" / "stray_preview.ogg", "OggS_stray_in_parent");
    write_text_file(b1 / "songs" / "songlist",
        "\xEF\xBB\xBF// Aggregated songlist with broken item & deleted entry\n"
        "{\"songs\":[\n"
        "  {\"id\":\"deleted_old\",\"deleted\":true,\"title_localized\":{\"en\":\"Gone\"},\"artist\":\"X\"},\n"
        "  {\"id\":\"ocean_song\",\"title_localized\":{\"en\":\"Ocean Drift\"},\"artist\":\"Wave\",\"bg\":\"custom_ocean\",\"side\":0,\"difficulties\":[{\"ratingClass\":2,\"rating\":0,\"chartDesigner\":\"D\",\"jacketDesigner\":\"J\"}]},\n"
        "  {\"id\":\"broken_entry\",\"title_localized\":{\"en\":\"Oops\" BROKEN_SYNTAX},\n"
        "  { COMPLETELY_UNPARSEABLE_NO_ID },\n"
        "  {\"id\":\"test\",\"title_localized\":{\"en\":\"Test V1\"},\"artist\":\"Author1\",\"bg\":\"native_sky\",\"side\":0,\"difficulties\":[{\"ratingClass\":2,\"rating\":9,\"chartDesigner\":\"D\",\"jacketDesigner\":\"J\"}]},\n"
        "  {\"id\":\"fallback_bg_song\",\"title_localized\":{\"en\":\"Dark Sky\"},\"artist\":\"Night\",\"bg\":\"no_such_bg\",\"bg_daynight\":{\"day\":\"no_day\",\"night\":\"no_night\"},\"side\":1,\"difficulties\":[{\"ratingClass\":2,\"rating\":10}]},\n"
        "  {\"id\":\"orphan_song\",\"title_localized\":{\"en\":\"No Dir\"},\"artist\":\"Ghost\",\"difficulties\":[{\"ratingClass\":2,\"rating\":8}]},\n"
        "]}\n");
    write_text_file(b1 / "songs" / "dl_ocean_song" / "2.aff", aff_v1);
    write_text_file(b1 / "songs" / "dl_ocean_song" / "base.ogg", "OggS_ocean");
    write_text_file(b1 / "songs" / "dl_ocean_song" / "custom_ocean.png", png_data + "BG");
    write_text_file(b1 / "songs" / "dl_ocean_song" / "tap_glass.wav", "RIFF_wav_sfx");
    write_text_file(b1 / "songs" / "dl_ocean_song" / "sfx" / "custom_hit.ogg", "OggS_custom_hit");
    write_text_file(b1 / "songs" / "dl_ocean_song" / "story" / "extra.txt", "extra_storyboard_data");

    write_text_file(b1 / "songs" / "test" / "2.aff", aff_v1);
    write_text_file(b1 / "songs" / "test" / "base.ogg", "OggS_test1");
    write_text_file(b1 / "songs" / "test" / "base.jpg", png_data + "J1");

    write_text_file(b1 / "songs" / "fallback_bg_song" / "2.aff", aff_v1);
    write_text_file(b1 / "songs" / "fallback_bg_song" / "base.ogg", "OggS_fb");
    write_text_file(b1 / "songs" / "fallback_bg_song" / "base.jpg", png_data + "FB");

    // Bundle 2: Re-import id=test with SAME full-difficulty AFF (aff_v1), updated title, local background.png, and new sfx!
    const fs::path b2 = stage_root / "pick_b2_same_hash";
    write_text_file(b2 / "test" / "songlist",
        "{\"id\":\"test\",\"title_localized\":{\"en\":\"Test V1 Updated\"},\"artist\":\"Author1_New\",\"bg\":\"missing_bg_2\",\"difficulties\":[{\"ratingClass\":2,\"rating\":9}]}");
    write_text_file(b2 / "test" / "2.aff", aff_v1);
    write_text_file(b2 / "test" / "base.ogg", "OggS_test1_remaster");
    write_text_file(b2 / "test" / "base.jpg", png_data + "J1_NEW");
    write_text_file(b2 / "test" / "background.png", png_data + "BG_NEW");
    write_text_file(b2 / "test" / "special_tap.wav", "RIFF_special");

    // Bundle 3: Re-import id=test with DIFFERENT AFF (aff_v2) -> must collide and allocate test_1!
    const fs::path b3 = stage_root / "pick_b3_collision";
    write_text_file(b3 / "test" / "songlist",
        "{\"id\":\"test\",\"title_localized\":{\"en\":\"Test Different Chart\"},\"artist\":\"Author2\",\"difficulties\":[{\"ratingClass\":2,\"rating\":10}]}");
    write_text_file(b3 / "test" / "2.aff", aff_v2);
    write_text_file(b3 / "test" / "base.ogg", "OggS_test2");
    write_text_file(b3 / "test" / "base.jpg", png_data + "J2");

    // Bundle 4: Re-import id=test with SAME AFF as test_1 (aff_v2) -> must chain-match test_1 (NOT test)!
    const fs::path b4 = stage_root / "pick_b4_match_test_1";
    write_text_file(b4 / "test" / "songlist",
        "{\"id\":\"test\",\"title_localized\":{\"en\":\"Test_1 Updated\"},\"artist\":\"Author2_New\",\"difficulties\":[{\"ratingClass\":2,\"rating\":10}]}");
    write_text_file(b4 / "test" / "2.aff", aff_v2);
    write_text_file(b4 / "test" / "base.ogg", "OggS_test2_v2");
    write_text_file(b4 / "test" / "base.jpg", png_data + "J2_NEW");

    // Bundle 5: Re-import id=test with aff_v1 + EXTRA BYD difficulty -> NOT all-difficulty equal -> collide as test_2!
    const fs::path b5 = stage_root / "pick_b5_extra_diff";
    write_text_file(b5 / "test" / "songlist",
        "{\"id\":\"test\",\"title_localized\":{\"en\":\"Test Plus BYD\"},\"artist\":\"Author1\",\"difficulties\":[{\"ratingClass\":2,\"rating\":9},{\"ratingClass\":3,\"rating\":11}]}");
    write_text_file(b5 / "test" / "2.aff", aff_v1);
    write_text_file(b5 / "test" / "3.aff", aff_byd);
    write_text_file(b5 / "test" / "base.ogg", "OggS_test3");
    write_text_file(b5 / "test" / "base.jpg", png_data + "J3");

    // Bundle 6: Partial incomplete song (has .aff + jacket, missing .ogg) in a pick_* stage to verify asset preservation after release_import_stage!
    const fs::path b6 = stage_root / "pick_b6_incomplete";
    write_text_file(b6 / "partial_song" / "2.aff", aff_v1);
    write_text_file(b6 / "partial_song" / "base.jpg", png_data + "PART");
    write_text_file(stage_root / "late_audio.ogg", "OggS_late_audio");

    VirtualFileSystem vfs;
    vfs.set_apk_asset_lister([](std::string_view prefix, bool /*recursive*/,
                                const std::function<bool(std::string_view)>& emit) {
        static const char* kAssets[] = {
            "img/bg/1080/native_sky.jpg",
            "img/bg/1080/base_light.jpg",
            "img/bg/1080/base_conflict.jpg",
        };
        for (const char* a : kAssets) {
            std::string_view sv(a);
            if (prefix.empty() || sv.starts_with(prefix)) {
                if (!emit(sv)) break;
            }
        }
    });
    CatalogService catalog;
    catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}}]})";
        if (p == "songs/songlist") return R"({"songs":[]})";
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    OnlineSyncIsolator isolator;
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);
    PlatformBridgeService bridge(store_root.generic_string(), stage_root.generic_string(), nullptr, &dispatcher);
    ModStorageService storage(storage_root.generic_string());
    auto ops = std::make_unique<MockNodeOps>();
    auto* ops_raw = ops.get();
    CocosBridge ui(std::move(ops));
    DummyBinaryImage dummy_img;
    RttiResolver dummy_rtti(dummy_img);
    WritableVTableHookBackend dummy_hk;
    NativeHookRegistry dummy_hooks(&dummy_img, &dummy_hk);
    TouchRouterService touch(dummy_rtti, dummy_hooks, &ui);
    SettingsRegistry settings;

    TestLuaBindings sb;
    UiTreeService ui_tree(&ui);
    ops_raw->button_release_dispatcher = [&](void* raw) { return ui_tree.dispatch_button_release_up(raw); };
    sb.vfs = &vfs;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    sb.isolator = &isolator;
    sb.platform_bridge = &bridge;
    sb.storage = &storage;
    sb.ui = &ui;
    sb.ui_tree = &ui_tree;
    sb.touch = &touch;
    sb.settings = &settings;
    TestLuaHost lua(std::move(sb));
    lua.set_mod_script_root("ark.chart_studio", mod_dir.generic_string());
    lua.set_mod_experimental_apis("ark.chart_studio", true);
    lua.set_mod_memory_limit("ark.chart_studio", 32);
    lua.set_mod_capabilities("ark.chart_studio",
        ARK_CAP_CUSTOM_CHART | ARK_CAP_PLATFORM_UI | ARK_CAP_FILE_IMPORT |
        ARK_CAP_VFS_OVERLAY | ARK_CAP_HUD_OVERLAY | ARK_CAP_SONG_SELECT | ARK_CAP_AUDIO_CONTROL);

    std::string err;
    ARK_CHECK(lua.execute_file("ark.chart_studio", 0, (mod_dir / "main.lua").generic_string(), &err));
    if (!err.empty()) std::cerr << "main.lua err: " << err << '\n';
    ARK_CHECK(err.empty());

    const std::string script =
        "local b1 = [[" + b1.generic_string() + "]]\n"
        "local b2 = [[" + b2.generic_string() + "]]\n"
        "local b3 = [[" + b3.generic_string() + "]]\n"
        "local b4 = [[" + b4.generic_string() + "]]\n"
        "local b5 = [[" + b5.generic_string() + "]]\n"
        "local b6 = [[" + b6.generic_string() + "]]\n"
        "local late_audio = [[" + (stage_root / "late_audio.ogg").generic_string() + "]]\n"
        "local state = require('core.state')\n"
        "local store = require('catalog.store')\n"
        "local pipeline = require('importer.pipeline')\n"
        "local function pump() pump_frames(state.runtime.frame_queue, 80) end\n"
        "-- 1. Prepare & inspect Bundle 1 (aggregated broken songlist + BG detection + dl_ + deleted + unknown files)\n"
        "local prev1, perr1 = nil, nil\n"
        "assert(pipeline.prepare_plan_from_directory(b1, { source_label = 'b1' }, function(p, e) prev1 = p; perr1 = e end))\n"
        "pump()\n"
        "assert(prev1 ~= nil, 'b1 preview failed: ' .. tostring(perr1))\n"
        "assert(prev1.deleted_skipped_count == 1, 'deleted:true must be filtered out')\n"
        "assert(prev1.ready_total == 3, 'expected 3 ready songs, got ' .. tostring(prev1.ready_total))\n"
        "assert(prev1.incomplete_total == 2, 'expected 2 unmatched_shared (broken_entry salvaged + orphan_song), got ' .. tostring(prev1.incomplete_total))\n"
        "assert(prev1.default_incomplete_policy == 'skip', 'unmatched_shared bundle should default to skip incomplete')\n"
        "assert(prev1.import_unknown_files_default == true, 'unknown files must default ON')\n"
        "local by_id = {}\n"
        "for _, s in ipairs(prev1.ready_songs) do by_id[s.song_id] = s end\n"
        "assert(by_id.ocean_song and by_id.ocean_song.bg_status == 'local_matched', 'ocean_song must match custom_ocean.png as BG')\n"
        "assert(by_id.ocean_song.has_jacket == false, 'custom_ocean.png must NOT be misassigned as jacket!')\n"
        "assert(by_id.ocean_song.extra_file_count >= 3, 'ocean_song must count unknown extra files + subdir')\n"
        "assert(by_id.test and by_id.test.bg_status == 'native_ok')\n"
        "assert(by_id.fallback_bg_song and by_id.fallback_bg_song.bg_status == 'missing_fallback')\n"
        "-- Verify paginated preview query\n"
        "local page_inc = pipeline.get_preview_page(prev1.plan_id, 'incomplete', 1, 10)\n"
        "assert(page_inc and page_inc.total == 2)\n"
        "-- Commit Bundle 1 skipping unmatched_shared incomplete entries & keeping unknown files\n"
        "local sum1 = nil\n"
        "assert(pipeline.commit_pending_plan(prev1.plan_id, { incomplete_policy = 'skip', import_unknown_files = true }, function(s) sum1 = s end))\n"
        "pump()\n"
        "assert(sum1 and sum1.songs_imported == 3 and sum1.songs_incomplete == 0 and sum1.songs_incomplete_skipped == 2)\n"
        "-- Verify explicit rating == 0 preserved, bg_daynight stripped, BG mounted in VFS, and unknown files mounted in VFS!\n"
        "local ocean_rec = ark.json.decode(ark.catalog.read_record_json('song', 'ocean_song'))\n"
        "assert(ocean_rec and ocean_rec.difficulties[3].rating == 0, 'explicit rating=0 must not be overwritten')\n"
        "local fb_rec = ark.json.decode(ark.catalog.read_record_json('song', 'fallback_bg_song'))\n"
        "assert(fb_rec and fb_rec.bg == 'base_conflict' and fb_rec.bg_daynight == nil)\n"
        "assert(ark.vfs.find_song_asset('ocean_song', 'sfx/custom_hit.ogg') ~= nil, 'unknown subdir sfx/custom_hit.ogg must be mounted!')\n"
        "assert(ark.vfs.find_song_asset('ocean_song', 'story/extra.txt') ~= nil, 'unknown subdir story/extra.txt must be mounted!')\n"
        "assert(ark.vfs.find_song_asset('ocean_song', 'tap_glass.wav') ~= nil, 'special tap_glass.wav must be mounted!')\n"
        "local oc_state = state.data.songs.ocean_song\n"
        "assert(oc_state and oc_state.background_filename == 'bg.png')\n"
        "assert(ark.vfs.describe_asset('img/bg/1080/custombg_ocean_song_' .. oc_state.revision .. '.png').exists == true)\n"
        "\n"
        "-- 2. Simulate LEGACY v1.3.1 database record (no aff_hashes saved!) then re-import SAME AFF (Bundle 2)\n"
        "state.data.songs.test.aff_hashes = nil\n"
        "local prev2 = nil\n"
        "assert(pipeline.prepare_plan_from_directory(b2, { source_label = 'b2' }, function(p) prev2 = p end))\n"
        "pump()\n"
        "assert(prev2 and prev2.is_single_song == true and prev2.ready_songs[1].conflict_kind == 'same_chart_update', 'legacy record must lazily hash and match same_chart_update!')\n"
        "assert(prev2.ready_songs[1].matched_existing_id == 'test')\n"
        "assert(prev2.ready_songs[1].bg_status == 'local_matched')\n"
        "local sum2 = nil\n"
        "assert(pipeline.commit_pending_plan(prev2.plan_id, { update_policy = 'overwrite', import_unknown_files = true }, function(s) sum2 = s end))\n"
        "pump()\n"
        "assert(sum2 and sum2.songs_updated == 1)\n"
        "local test_upd = ark.json.decode(ark.catalog.read_record_json('song', 'test'))\n"
        "assert(test_upd and test_upd.title_localized.en == 'Test V1 Updated')\n"
        "assert(ark.vfs.find_song_asset('test', 'special_tap.wav') ~= nil)\n"
        "assert(state.data.songs.test.background_filename == 'bg.png')\n"
        "\n"
        "-- 3. Re-import id=test with DIFFERENT AFF (Bundle 3) -> MUST collide and allocate test_1!\n"
        "local prev3 = nil\n"
        "assert(pipeline.prepare_plan_from_directory(b3, { source_label = 'b3' }, function(p) prev3 = p end))\n"
        "pump()\n"
        "assert(prev3 and prev3.ready_songs[1].conflict_kind == 'id_collision')\n"
        "assert(prev3.ready_songs[1].suggested_new_id == 'test_1')\n"
        "local sum3 = nil\n"
        "assert(pipeline.commit_pending_plan(prev3.plan_id, { collision_policy = 'rename' }, function(s) sum3 = s end))\n"
        "pump()\n"
        "assert(sum3 and sum3.songs_renamed == 1 and state.data.songs.test_1 ~= nil)\n"
        "-- Ensure original 'test' was NOT overwritten!\n"
        "assert(ark.json.decode(ark.catalog.read_record_json('song', 'test')).title_localized.en == 'Test V1 Updated')\n"
        "\n"
        "-- 4. Re-import id=test with SAME AFF as test_1 (Bundle 4) -> chain matches test (no) -> test_1 (YES)!\n"
        "local prev4 = nil\n"
        "assert(pipeline.prepare_plan_from_directory(b4, { source_label = 'b4' }, function(p) prev4 = p end))\n"
        "pump()\n"
        "assert(prev4 and prev4.ready_songs[1].conflict_kind == 'same_chart_update')\n"
        "assert(prev4.ready_songs[1].matched_existing_id == 'test_1', 'must chain-match test_1, got ' .. tostring(prev4.ready_songs[1].matched_existing_id))\n"
        "local sum4 = nil\n"
        "assert(pipeline.commit_pending_plan(prev4.plan_id, { update_policy = 'overwrite' }, function(s) sum4 = s end))\n"
        "pump()\n"
        "assert(sum4 and sum4.songs_updated == 1)\n"
        "assert(ark.json.decode(ark.catalog.read_record_json('song', 'test_1')).title_localized.en == 'Test_1 Updated')\n"
        "\n"
        "-- 5. Re-import id=test with aff_v1 + EXTRA BYD difficulty (Bundle 5) -> NOT all diffs equal -> collide as test_2!\n"
        "local prev5 = nil\n"
        "assert(pipeline.prepare_plan_from_directory(b5, { source_label = 'b5' }, function(p) prev5 = p end))\n"
        "pump()\n"
        "assert(prev5 and prev5.ready_songs[1].conflict_kind == 'id_collision', 'added difficulty changes full-difficulty hash -> must collide!')\n"
        "assert(prev5.ready_songs[1].suggested_new_id == 'test_2')\n"
        "local sum5 = nil\n"
        "assert(pipeline.commit_pending_plan(prev5.plan_id, { collision_policy = 'rename' }, function(s) sum5 = s end))\n"
        "pump()\n"
        "assert(sum5 and sum5.songs_renamed == 1 and state.data.songs.test_2 ~= nil)\n"
        "\n"
        "-- 6. Incomplete queue asset preservation across release_import_stage + completion!\n"
        "local prev6 = nil\n"
        "assert(pipeline.prepare_plan_from_directory(b6, { release_stage = b6, source_label = 'b6' }, function(p) prev6 = p end))\n"
        "pump()\n"
        "assert(prev6 and prev6.incomplete_total == 1)\n"
        "local sum6 = nil\n"
        "assert(pipeline.commit_pending_plan(prev6.plan_id, { incomplete_policy = 'enqueue' }, function(s) sum6 = s end))\n"
        "pump()\n"
        "assert(sum6 and sum6.songs_incomplete == 1 and #state.data.incomplete_queue == 1)\n"
        "-- Even though release_import_stage deleted b6, completing with ONLY audio MUST succeed because .aff was persisted!\n"
        "local ok_c, ce = pipeline.complete_incomplete(1, { audio_path = late_audio })\n"
        "assert(ok_c, 'complete_incomplete after release_import_stage failed: ' .. tostring(ce))\n"
        "assert(#state.data.incomplete_queue == 0 and state.data.songs.partial_song ~= nil)\n"
        "assert(pipeline.clear_incomplete_queue() == 0)\n";

    const bool ok = run_studio_import_script(lua, bridge, script, err);
    if (!err.empty()) std::cerr << "chart_studio phase1 err: " << err << '\n';
    ARK_CHECK(ok);
    ARK_CHECK(err.empty());
}

void test_chart_studio_large_catalog_watchdog_and_pick_file_budget() {
    using namespace ark::core;
    using namespace ark::runtime;

    struct StudioVfsFacet final : public IVfsFacet {
        VirtualFileSystem& ref;
        explicit StudioVfsFacet(VirtualFileSystem& r) : ref(r) {}
        VirtualFileSystem& vfs() noexcept override { return ref; }
        const VirtualFileSystem& vfs() const noexcept override { return ref; }
    };

    struct StudioWebViewRecorder {
        std::vector<WebViewBackendOpenRequest> opened;
        std::vector<std::pair<uint64_t, std::string>> evals;

        WebViewBackend make_backend() {
            WebViewBackend b;
            b.open = [this](const WebViewBackendOpenRequest& req, std::string&) {
                opened.push_back(req);
                return true;
            };
            b.close = [](uint64_t) {};
            b.set_visible = [](uint64_t, bool) {};
            b.set_paused = [](uint64_t, bool) {};
            b.eval_js = [this](uint64_t h, const std::string& js) { evals.emplace_back(h, js); };
            b.reload = [](uint64_t) {};
            b.get_safe_area = []() { return WebViewSafeAreaInsets{0.0f, 0.0f, 0.0f, 0.0f}; };
            return b;
        }
    };

    const fs::path repo_root = fs::path(__FILE__).parent_path().parent_path();
    const fs::path mod_dir = repo_root / "examples" / "ark.chart_studio";
    const files::ScopedTempDir temp_root("chart_studio_watchdog_stress");
    const auto& tmp = temp_root.path();
    const fs::path store_root = tmp / "store";
    const fs::path stage_root = tmp / "stage";
    const fs::path storage_root = tmp / "mod_storage";
    const fs::path bundle_root = stage_root / "stress_bundle";
    const fs::path replacement_png = stage_root / "replacement_cover.png";
    fs::create_directories(store_root);
    fs::create_directories(storage_root);

    static constexpr uint8_t kPng1x1[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89,
        0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41, 0x54,
        0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00, 0x05, 0x00, 0x01,
        0x0D, 0x0A, 0x2D, 0xB4,
        0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82
    };
    const std::string png_data(reinterpret_cast<const char*>(kPng1x1), sizeof(kPng1x1));
    write_text_file(replacement_png, png_data + "PATCHED");

    // Build a 66-pack / 650-song vanilla catalog (exceeding real Arcaea 7.3.1's 66 packs / 578 songs)
    std::string packlist_json = "{\"packs\":[{\"id\":\"base\",\"section\":\"arcaea\",\"name_localized\":{\"en\":\"Arcaea\"}}";
    for (int p = 1; p < 66; ++p) {
        packlist_json += ",{\"id\":\"pack_" + std::to_string(p) +
                         "\",\"section\":\"sidestory\",\"name_localized\":{\"en\":\"Official Pack " +
                         std::to_string(p) + "\"}}";
    }
    packlist_json += "]}";

    std::string songlist_json = "{\"songs\":[";
    for (int i = 0; i < 650; ++i) {
        if (i > 0) songlist_json += ",";
        const std::string pid = (i % 66 == 0) ? "base" : ("pack_" + std::to_string(i % 66));
        songlist_json += "{\"id\":\"vanilla_song_" + std::to_string(i) + "\",\"set\":\"" + pid +
                         "\",\"title_localized\":{\"en\":\"Official Track " + std::to_string(i) +
                         "\"},\"artist\":\"Composer " + std::to_string(i % 40) +
                         "\",\"bpm\":\"180\",\"bpm_base\":180,\"side\":" + std::to_string(i % 3) +
                         ",\"bg\":\"base_light\",\"difficulties\":["
                         "{\"ratingClass\":0,\"rating\":3,\"chartDesigner\":\"D\",\"jacketDesigner\":\"J\"},"
                         "{\"ratingClass\":1,\"rating\":6,\"chartDesigner\":\"D\",\"jacketDesigner\":\"J\"},"
                         "{\"ratingClass\":2,\"rating\":9,\"ratingPlus\":true,\"chartDesigner\":\"D\",\"jacketDesigner\":\"J\"},"
                         "{\"ratingClass\":3,\"rating\":11,\"chartDesigner\":\"D\",\"jacketDesigner\":\"J\"}]}";
    }
    songlist_json += "]}";

    // Build a 12-song custom import bundle
    write_text_file(bundle_root / "packlist",
        R"({"packs":[{"id":"stress_pack","section":"arcaea","name_localized":{"en":"Stress Pack"}}]})");
    std::string bundle_sl = "{\"songs\":[";
    for (int i = 0; i < 12; ++i) {
        if (i > 0) bundle_sl += ",";
        const std::string sid = "custom_stress_" + std::to_string(i);
        bundle_sl += "{\"id\":\"" + sid + "\",\"set\":\"stress_pack\",\"title_localized\":{\"en\":\"Custom Stress " +
                     std::to_string(i) + "\"},\"artist\":\"Charter\",\"bpm\":\"190\",\"bpm_base\":190,"
                     "\"difficulties\":[{\"ratingClass\":2,\"rating\":10}]}";
        write_text_file(bundle_root / "songs" / sid / "2.aff",
            "AudioOffset:0\n-\ntiming(0,190.00,4.00);\n(1000,1);\n(2000,2);\n");
        write_text_file(bundle_root / "songs" / sid / "base.ogg", "OggS_stress");
        write_text_file(bundle_root / "songs" / sid / "base.jpg", png_data);
    }
    bundle_sl += "]}";
    write_text_file(bundle_root / "songs" / "songlist", bundle_sl);

    VirtualFileSystem vfs;
    CatalogService catalog;
    catalog.set_asset_reader([&](std::string_view p) -> std::optional<std::string> {
        if (auto res = vfs.resolve(p); res && !res->host_path.empty()) {
            std::ifstream ifs(res->host_path, std::ios::binary);
            if (ifs.good()) {
                return std::string(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
            }
        }
        if (p == "songs/packlist") return packlist_json;
        if (p == "songs/songlist") return songlist_json;
        return std::nullopt;
    });
    catalog.set_original_asset_reader([&](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") return packlist_json;
        if (p == "songs/songlist") return songlist_json;
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    // Populate 1,300 personal-best score records so serialize_song_summary exercises PB formatting on every song!
    HistoryService history;
    for (int i = 0; i < 650; ++i) {
        for (int diff : {2, 3}) {
            CompletedRunRecord r;
            r.song_id = "vanilla_song_" + std::to_string(i);
            r.pack_id = (i % 66 == 0) ? "base" : ("pack_" + std::to_string(i % 66));
            r.difficulty = diff;
            r.score = 9850000 + (i % 150000);
            r.pure = 800;
            r.max_pure = 750;
            r.hp = 100.0f;
            r.timestamp = 1700000000 + i;
            history.record_run(r);
        }
    }

    OnlineSyncIsolator isolator;
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);
    PlatformBridgeService bridge(store_root.generic_string(), stage_root.generic_string(), nullptr, &dispatcher);
    std::vector<uint64_t> pending_pick_reqs;
    PlatformBridgeService::JniDispatch jni;
    jni.pick_file = [&](uint64_t req_id, const std::string&) { pending_pick_reqs.push_back(req_id); };
    bridge.bind_jni_dispatch(std::move(jni));

    ModStorageService storage(storage_root.generic_string());
    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    ops_raw->visible_size = {1280.0f, 720.0f};
    MockNode* ss_root = ops_raw->alloc_node("SongSelectScene");
    ss_root->ignore_anchor = true;
    ss_root->size = {1280.0f, 720.0f};
    CocosBridge ui(std::move(ops));
    const ArkNodeHandle ss_handle = ui.register_scene_root(ss_root, "SongSelectScene");
    DummyBinaryImage dummy_img;
    RttiResolver dummy_rtti(dummy_img);
    WritableVTableHookBackend dummy_hk;
    NativeHookRegistry dummy_hooks(&dummy_img, &dummy_hk);
    TouchRouterService touch(dummy_rtti, dummy_hooks, &ui);
    SettingsRegistry settings;

    StudioVfsFacet vfs_facet(vfs);
    StudioWebViewRecorder rec;
    WebViewService wv_svc((repo_root / "examples").generic_string(), false, nullptr, &dispatcher);
    wv_svc.bind_backend(rec.make_backend());
    wv_svc.set_vfs_facet(&vfs_facet);

    TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    sb.history = &history;
    sb.isolator = &isolator;
    sb.platform_bridge = &bridge;
    sb.storage = &storage;
    sb.ui = &ui;
    sb.touch = &touch;
    sb.settings = &settings;
    sb.webview = &wv_svc;
    TestLuaHost lua(std::move(sb));
    lua.set_mod_script_root("ark.chart_studio", mod_dir.generic_string());
    lua.set_mod_experimental_apis("ark.chart_studio", true);
    lua.set_mod_memory_limit("ark.chart_studio", 32);
    lua.set_mod_capabilities("ark.chart_studio",
        ARK_CAP_CUSTOM_CHART | ARK_CAP_PLATFORM_UI | ARK_CAP_FILE_IMPORT |
        ARK_CAP_VFS_OVERLAY | ARK_CAP_HUD_OVERLAY | ARK_CAP_SONG_SELECT | ARK_CAP_AUDIO_CONTROL);

    std::vector<std::string> mod_errors;
    lua.set_mod_error_callback([&](std::string_view mid, std::string_view emsg, bool) {
        mod_errors.push_back(std::string(mid) + ": " + std::string(emsg));
    });

    std::string err;
    ARK_CHECK(lua.execute_file("ark.chart_studio", 0, (mod_dir / "main.lua").generic_string(), &err));
    ARK_CHECK(err.empty());

    // Mount Chart Studio WebView
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0,
        "local shell = require('ui.shell')\n"
        "assert(shell.mount(" + std::to_string(ss_handle) + ", 'custom_scene'))\n",
        &err));
    ARK_CHECK(err.empty());
    ARK_CHECK(rec.opened.size() == 1);
    const uint64_t h = rec.opened[0].handle;

    auto pump_real_frames = [&](int n) {
        for (int i = 0; i < n; ++i) {
            wv_svc.drain_on_main_thread();
            bridge.drain_on_main_thread();
            lua.dispatch_frame(0.016f);
        }
    };

    auto has_reply_ok = [&](int id, const std::string& needle = {}) {
        const std::string tag = "id:" + std::to_string(id) + ",ok:true";
        for (const auto& [eh, js] : rec.evals) {
            if (eh == h && js.find(tag) != std::string::npos &&
                (needle.empty() || js.find(needle) != std::string::npos)) {
                return true;
            }
        }
        return false;
    };

    // 1. Cold get_snapshot over 650 songs + 66 packs + 1,300 scores via real on_frame watchdog ticks
    rec.evals.clear();
    wv_svc.post_js_message(h, R"({"type":"invoke","id":101,"method":"get_snapshot","payload":{}})");
    pump_real_frames(180);
    if (!mod_errors.empty()) std::cerr << "watchdog stress mod_errors[1]: " << mod_errors[0] << '\n';
    ARK_CHECK(mod_errors.empty());
    ARK_CHECK(has_reply_ok(101, "vanilla_song_649"));

    // 2. Concurrent 12-song import (via frame_queue) + simultaneous get_snapshot refresh (via web.jobs)
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0,
        "local pipeline = require('importer.pipeline')\n"
        "assert(pipeline.import_directory([[" + bundle_root.generic_string() + "]], {},\n"
        "  function(summary) _G.__stress_imported = summary.songs_imported end))\n",
        &err));
    ARK_CHECK(err.empty());
    rec.evals.clear();
    wv_svc.post_js_message(h, R"({"type":"invoke","id":102,"method":"get_snapshot","payload":{"refresh":true}})");
    for (int frame = 0; frame < 220; ++frame) {
        pump_real_frames(1);
        ARK_CHECK(drain_studio_imports(bridge));
    }
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0, "assert(_G.__stress_imported == 12)", &err));
    if (!mod_errors.empty()) std::cerr << "watchdog stress mod_errors[2]: " << mod_errors[0] << '\n';
    ARK_CHECK(mod_errors.empty());
    ARK_CHECK(has_reply_ok(102, "vanilla_song_0"));

    // 3. Exact regression for v1.3.1 web_shell.lua:266 crash: patch_song_asset & patch_pack_cover
    //    inside ark.platform.pick_file C++ callback over 662 songs + 1,300 scores!
    rec.evals.clear();
    pending_pick_reqs.clear();
    wv_svc.post_js_message(h,
        R"({"type":"invoke","id":103,"method":"patch_song_asset","payload":{"song_id":"custom_stress_0","role":"jacket","mime":"image/*"}})");
    pump_real_frames(10);
    ARK_CHECK(pending_pick_reqs.size() == 1);
    bridge.post_picker_result(pending_pick_reqs[0], true, replacement_png.generic_string(), "");
    pump_real_frames(180);
    if (!mod_errors.empty()) std::cerr << "watchdog stress mod_errors[3a]: " << mod_errors[0] << '\n';
    ARK_CHECK(mod_errors.empty());
    ARK_CHECK(has_reply_ok(103, "custom_stress_0"));

    rec.evals.clear();
    pending_pick_reqs.clear();
    wv_svc.post_js_message(h,
        R"({"type":"invoke","id":104,"method":"patch_pack_cover","payload":{"pack_id":"stress_pack"}})");
    pump_real_frames(10);
    ARK_CHECK(pending_pick_reqs.size() == 1);
    bridge.post_picker_result(pending_pick_reqs[0], true, replacement_png.generic_string(), "");
    pump_real_frames(180);
    if (!mod_errors.empty()) std::cerr << "watchdog stress mod_errors[3b]: " << mod_errors[0] << '\n';
    ARK_CHECK(mod_errors.empty());
    ARK_CHECK(has_reply_ok(104, "stress_pack"));

    // 4. Bulk hide 8 official packs, then restore_all_hidden_packs via WebView RPC
    for (int p = 1; p <= 8; ++p) {
        wv_svc.post_js_message(h,
            "{\"type\":\"invoke\",\"id\":" + std::to_string(200 + p) +
            ",\"method\":\"set_pack_hidden\",\"payload\":{\"pack_id\":\"pack_" + std::to_string(p) +
            "\",\"hidden\":true}}");
    }
    pump_real_frames(900);
    ARK_CHECK(mod_errors.empty());

    rec.evals.clear();
    wv_svc.post_js_message(h, R"({"type":"invoke","id":105,"method":"restore_all_hidden_packs","payload":{}})");
    pump_real_frames(180);
    if (!mod_errors.empty()) std::cerr << "watchdog stress mod_errors[4]: " << mod_errors[0] << '\n';
    ARK_CHECK(mod_errors.empty());
    ARK_CHECK(has_reply_ok(105, "8"));

    // 5. Large 300 KiB AFF chart telemetry + 600-song broken aggregated songlist salvage under real watchdog!
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0,
        "local state = require('core.state')\n"
        "local query = require('catalog.query')\n"
        "local repair = require('importer.songlist_repair')\n"
        "local aff_parts = { 'AudioOffset:15\\n-\\ntiming(0,180.00,4.00);\\n' }\n"
        "for i = 1, 9000 do\n"
        "  aff_parts[#aff_parts + 1] = '(' .. tostring(i * 15) .. ',' .. tostring((i % 4) + 1) .. ');\\n'\n"
        "end\n"
        "local big_aff = table.concat(aff_parts)\n"
        "assert(#big_aff > 100000)\n"
        "local sl_parts = { '{\"songs\":[' }\n"
        "for i = 1, 600 do\n"
        "  if i > 1 then sl_parts[#sl_parts + 1] = ',' end\n"
        "  if i == 150 then\n"
        "    sl_parts[#sl_parts + 1] = '{\"id\":\"unclosed_mid\",\"title_localized\":{\"en\":\"Broken\" '\n"
        "  else\n"
        "    sl_parts[#sl_parts + 1] = '{\"id\":\"agg_' .. i .. '\",\"title_localized\":{\"en\":\"Track ' .. i .. '\"},\"artist\":\"A\",\"difficulties\":[{\"ratingClass\":2,\"rating\":9}]}'\n"
        "  end\n"
        "end\n"
        "sl_parts[#sl_parts + 1] = ']}'\n"
        "local big_sl = table.concat(sl_parts)\n"
        "_G.__watchdog_aff_ok = false\n"
        "_G.__watchdog_sl_ok = false\n"
        "_G.__watchdog_err = ''\n"
        "state.runtime.frame_queue:push(function()\n"
        "  local tele = query.analyze_aff_text(big_aff)\n"
        "  assert(tele and tele.tap == 9000 and tele.audio_offset == 15, 'bad tele: ' .. tostring(tele and tele.tap))\n"
        "  _G.__watchdog_aff_ok = true\n"
        "end, 'stress_aff', function(e) _G.__watchdog_err = 'aff:' .. tostring(e) end)\n"
        "state.runtime.frame_queue:push(function()\n"
        "  local doc = repair.parse_tolerant(big_sl)\n"
        "  local songs = repair.extract_songs(doc)\n"
        "  assert(type(songs) == 'table' and #songs >= 599, 'got ' .. tostring(songs and #songs))\n"
        "  _G.__watchdog_sl_ok = true\n"
        "end, 'stress_sl', function(e) _G.__watchdog_err = 'sl:' .. tostring(e) end)\n",
        &err));
    ARK_CHECK(err.empty());
    pump_real_frames(800);
    if (!mod_errors.empty()) std::cerr << "watchdog stress mod_errors[5]: " << mod_errors[0] << '\n';
    ARK_CHECK(mod_errors.empty());
    const bool ok_s5 = lua.execute_script("ark.chart_studio", 0,
        "assert(_G.__watchdog_aff_ok == true and _G.__watchdog_sl_ok == true, 'aff=' .. tostring(_G.__watchdog_aff_ok) .. ' sl=' .. tostring(_G.__watchdog_sl_ok) .. ' err=' .. tostring(_G.__watchdog_err))\n", &err);
    if (!err.empty()) std::cerr << "watchdog step5 assert err: " << err << '\n';
    ARK_CHECK(ok_s5);
    ARK_CHECK(err.empty());
}

void test_phase2_score_isolation_watchdog_and_cell_wrap() {
    using namespace ark::core;
    using namespace ark::runtime;

    const files::ScopedTempDir temp_root("phase2_iso_watchdog");
    const auto& tmp = temp_root.path();
    const fs::path history_file = tmp / "history.json";
    const fs::path backup_dir = tmp / "st3_backups";

    VirtualFileSystem vfs;
    CatalogService catalog;
    catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}}]})";
        if (p == "songs/songlist") return R"({"songs":[{"id":"sayonarahatsukoi","set":"base","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","side":0,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    OnlineSyncIsolator isolator;
    isolator.set_official_song_ids({"sayonarahatsukoi"});
    isolator.set_st3_backup_dir(backup_dir.generic_string());
    // Register iso_song WITH keep_local_scores=true to prove IsolatedNative ignores legacy local_score_songs_
    ARK_CHECK(isolator.register_protected_song("iso_song", true));
    ARK_CHECK(isolator.register_protected_song("iso_song_2", false));

    // 1. Bidirectional ClearLamp <-> Native ClearType mapping (all 7 states)
    const std::array<std::pair<int32_t, int32_t>, 7> kLampMap = {{
        {0, -1}, // None
        {1,  0}, // TrackLost
        {2,  4}, // EasyClear
        {3,  1}, // NormalClear
        {4,  5}, // HardClear
        {5,  2}, // FullRecall
        {6,  3}, // PureMemory
    }};
    for (const auto& [lamp, native_ct] : kLampMap) {
        ARK_CHECK(OnlineSyncIsolator::lamp_to_native_clear_type(lamp) == native_ct);
        ARK_CHECK(OnlineSyncIsolator::native_clear_type_to_lamp(native_ct) == lamp);
    }

    // 2. Fail-safe degradation when IsolatedNative is selected but ScoreManager hooks are absent
    isolator.set_custom_song_score_policy(CustomSongScorePolicy::IsolatedNative);
    isolator.begin_gameplay_session("iso_song");
    ARK_CHECK(isolator.should_force_result_not_saved("iso_song"));
    ARK_CHECK(isolator.should_block_online_submit("iso_song"));
    ARK_CHECK(isolator.should_isolate_native_scores("iso_song"));
    ARK_CHECK(!isolator.should_isolate_native_scores("sayonarahatsukoi"));

    // 3. Active IsolatedNative: pre-run snapshot for NEW BEST delta + zero st3 write + monotonic clear lamp
    isolator.set_native_isolated_scores_hooked_for_test(true);
    IsolatedScoreEntry initial{};
    initial.song_id = "iso_song";
    initial.difficulty = 2;
    initial.score = 9500000;
    initial.pure = 900;
    initial.max_pure = 800;
    initial.far = 10;
    initial.lost = 5;
    initial.clear_lamp = 3; // NormalClear (native 1)
    initial.updated_epoch = 1700000000;
    isolator.upsert_isolated_custom_score(initial);
    ARK_CHECK(isolator.isolated_custom_score_count() == 1u);

    isolator.begin_gameplay_session("iso_song");
    ARK_CHECK(!isolator.should_force_result_not_saved("iso_song"));
    ARK_CHECK(!isolator.is_gameplay_modified_not_saved("iso_song"));
    ARK_CHECK(isolator.should_block_online_submit("iso_song"));
    {
        const auto pre = isolator.query_isolated_score_for_native("iso_song", 2);
        ARK_CHECK(pre.has_value() && pre->score == 9500000);
        ARK_CHECK(isolator.query_isolated_clear_type_for_native("iso_song", 2) == 1);
    }
    // ResultScene saves a new PB 9,950,000 + FullRecall (native 2)
    ARK_CHECK(isolator.intercept_native_save_score("iso_song", 2, 9950000, 950, 990, 2, 0, 0, 100.0f, 1700001000));
    ARK_CHECK(isolator.intercept_native_save_clear_type("iso_song", 2, 2)); // FullRecall -> lamp 5
    // Lower clear type (TrackLost = 0) must NOT downgrade FullRecall (lamp 5)
    ARK_CHECK(isolator.intercept_native_save_clear_type("iso_song", 2, 0));
    // During ResultScene (before clear_pre_run_score_snapshot), native getScore sees pre-run PB (9,500,000)
    // so NormalGameResultScene displays accurate "+450,000 NEW BEST"!
    {
        const auto during_result = isolator.query_isolated_score_for_native("iso_song", 2);
        ARK_CHECK(during_result.has_value() && during_result->score == 9500000);
        const auto stored = isolator.get_isolated_custom_score("iso_song", 2);
        ARK_CHECK(stored.has_value() && stored->score == 9950000 && stored->clear_lamp == 5);
    }
    // Returning to SongSelect clears snapshot -> SongSelect immediately reads updated 9,950,000 & FullRecall (2)!
    isolator.clear_pre_run_score_snapshot();
    {
        const auto post_result = isolator.query_isolated_score_for_native("iso_song", 2);
        ARK_CHECK(post_result.has_value() && post_result->score == 9950000);
        ARK_CHECK(isolator.query_isolated_clear_type_for_native("iso_song", 2) == 2);
    }
    // Official song is never intercepted by score isolation hooks
    ARK_CHECK(!isolator.intercept_native_save_score("sayonarahatsukoi", 2, 9999999, 1000, 1000, 0, 0, 0, 100.0f, 1700002000));

    // 4. Gameplay-modified session (practice/rate/autoplay) sets NOT SAVED and refuses overwriting isolated PB
    isolator.begin_gameplay_session("iso_song");
    isolator.mark_session_modified("practice");
    ARK_CHECK(isolator.is_gameplay_modified_not_saved("iso_song"));
    ARK_CHECK(isolator.should_force_result_not_saved("iso_song"));
    ARK_CHECK(isolator.intercept_native_save_score("iso_song", 2, 10000000, 1000, 1000, 0, 0, 0, 100.0f, 1700003000));
    {
        const auto after_mod = isolator.get_isolated_custom_score("iso_song", 2);
        ARK_CHECK(after_mod.has_value() && after_mod->score == 9950000);
    }

    // 5. HistoryService skip_best_update + change callback wiring + Lua APIs + active_song_select_scene cell wrap + tiered watchdog
    HistoryService history(history_file.generic_string());
    int history_cb_hits = 0;
    history.set_change_callback([&](const HistoryBestRecord* updated, std::string_view removed_id, int32_t removed_diff) {
        if (updated) {
            ++history_cb_hits;
            IsolatedScoreEntry e{};
            e.song_id = updated->song_id;
            e.difficulty = updated->difficulty;
            e.score = updated->best_score;
            e.clear_lamp = static_cast<int32_t>(updated->best_lamp);
            isolator.upsert_isolated_custom_score(e);
        } else if (!removed_id.empty()) {
            isolator.remove_isolated_custom_score(removed_id, removed_diff);
        }
    });
    CompletedRunRecord skip_rec{};
    skip_rec.song_id = "iso_song_2";
    skip_rec.difficulty = 2;
    skip_rec.score = 10000000;
    skip_rec.clear_lamp = ClearLamp::PureMemory;
    skip_rec.skip_best_update = true;
    (void)history.record_run(skip_rec);
    ARK_CHECK(!history.get_best("iso_song_2", 2).has_value());
    ARK_CHECK(history_cb_hits == 0);

    CompletedRunRecord clean_rec = skip_rec;
    clean_rec.score = 9850000;
    clean_rec.clear_lamp = ClearLamp::HardClear;
    clean_rec.skip_best_update = false;
    (void)history.record_run(clean_rec);
    ARK_CHECK(history_cb_hits == 1);
    ARK_CHECK(isolator.get_isolated_custom_score("iso_song_2", 2).has_value());
    ARK_CHECK(isolator.get_isolated_custom_score("iso_song_2", 2)->score == 9850000);

    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);
    auto ops = std::make_unique<MockNodeOps>();
    auto* ops_raw = ops.get();
    CocosBridge ui(std::move(ops));

    TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    sb.isolator = &isolator;
    sb.history = &history;
    sb.ui = &ui;
    TestLuaHost lua(std::move(sb));
    lua.set_mod_capabilities("test.phase2", ARK_CAP_CUSTOM_CHART | ARK_CAP_HUD_OVERLAY | ARK_CAP_SONG_SELECT);
    lua.set_mod_experimental_apis("test.phase2", true);

    // 5a. Phase 2C-1: active_song_select_scene passed to wrap_borrowed_node (no longer nullptr!)
    MockNode* fake_scene = ops_raw->alloc_node("SongSelectScene");
    MockNode* fake_cell = ops_raw->alloc_node("SongCell");
    const ArkNodeHandle root_h = ui.wrap_borrowed_node(fake_scene, fake_scene);
    ui.on_scene_entered(fake_scene, root_h, "SongSelectScene");
    live.on_song_select_enter(fake_scene);
    ARK_CHECK(live.active_song_select_scene() == fake_scene);
    const ArkNodeHandle cell_h = ui.wrap_borrowed_node(fake_cell, live.active_song_select_scene());
    ARK_CHECK(cell_h != 0 && ui.is_valid(cell_h));
    live.on_song_select_exit(fake_scene);
    ARK_CHECK(live.active_song_select_scene() == nullptr);

    // 5b. Phase 2B Lua APIs + Phase 2D-2 Tiered Watchdog & Linear plain string.find
    std::string err;
    const bool ok_p2 = lua.execute_script("test.phase2", 0, R"LUA(
        assert(ark.catalog.set_custom_score_policy("isolated_native") == true)
        assert(ark.catalog.get_custom_score_policy() == "isolated_native")
        local iso = ark.catalog.get_score_isolation_status()
        assert(type(iso) == "table" and iso.policy == "isolated_native")
        assert(iso.native_isolated_scores_hooked == true)
        assert(iso.isolated_score_count == 2)
        local mig = ark.history.migrate_custom_st3_to_offline({ dry_run = true })
        assert(type(mig) == "table" and mig.dry_run == true)

        -- Interactive 2M budget: ~750k instructions succeeds inside execute_script!
        local acc = 0
        for i = 1, 180000 do acc = acc + (i % 7) end
        assert(acc > 0)

        -- Linear plain string.find in a 2000-iteration cursor loop inside on_frame (500k budget) MUST succeed!
        local big = string.rep("abcdefghij", 25000) .. "NEEDLE"
        _G.__find_frame_ok = false
        ark.events.on_frame(function()
            if _G.__find_frame_ok then return end
            local pos = 1
            local hits = 0
            for k = 1, 2000 do
                local f = string.find(big, "efgh", pos, true)
                if not f then break end
                hits = hits + 1
                pos = f + 4
            end
            assert(hits == 2000, "expected 2000 plain hits, got " .. tostring(hits))
            _G.__find_frame_ok = true
        end)
    )LUA", &err);
    if (!err.empty()) std::cerr << "phase2 lua err: " << err << '\n';
    ARK_CHECK(ok_p2);
    ARK_CHECK(err.empty());

    lua.dispatch_frame(0.016f);
    ARK_CHECK(lua.execute_script("test.phase2", 0, "assert(_G.__find_frame_ok == true)", &err));

    // Frame callback exceeding 500k budget MUST still be terminated by frame watchdog!
    std::string frame_err;
    lua.set_mod_error_callback([&](std::string_view, std::string_view e, bool) { frame_err = std::string(e); });
    ARK_CHECK(lua.execute_script("test.phase2", 0, R"LUA(
        ark.events.on_frame(function()
            local s = 0
            for i = 1, 250000 do s = s + (i % 5) end
        end)
    )LUA", &err));
    lua.dispatch_frame(0.016f);
    ARK_CHECK(frame_err.find("instruction budget") != std::string::npos);

    // Interactive runaway loop (>2M instructions) MUST still be terminated by interactive watchdog!
    std::string runaway_err;
    ARK_CHECK(!lua.execute_script("test.phase2", 0, "while true do end", &runaway_err));
    ARK_CHECK(runaway_err.find("instruction budget") != std::string::npos);
}

void test_chart_studio_dual_version_compat_and_gif_pack_cover_fix() {
    using namespace ark::core;
    using namespace ark::runtime;

    struct StudioVfsFacet final : public IVfsFacet {
        VirtualFileSystem& ref;
        explicit StudioVfsFacet(VirtualFileSystem& r) : ref(r) {}
        VirtualFileSystem& vfs() noexcept override { return ref; }
        const VirtualFileSystem& vfs() const noexcept override { return ref; }
    };

    const fs::path repo_root = fs::path(__FILE__).parent_path().parent_path();
    const fs::path mod_dir = repo_root / "examples" / "ark.chart_studio";
    const files::ScopedTempDir temp_root("chart_studio_dual_ver_gif");
    const auto& tmp = temp_root.path();

    static constexpr uint8_t kPng1x1[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89,
        0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41, 0x54,
        0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00, 0x05, 0x00, 0x01,
        0x0D, 0x0A, 0x2D, 0xB4,
        0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82
    };
    static constexpr uint8_t kGif89a1x1[] = {
        'G', 'I', 'F', '8', '9', 'a', 0x01, 0x00, 0x01, 0x00,
        0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF,
        0x2C, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00,
        0x00, 0x02, 0x02, 0x44, 0x01, 0x00, 0x3B
    };
    auto run_scenario = [&](bool simulate_320_host) {
        const fs::path sub = tmp / (simulate_320_host ? "env_320" : "env_330");
        const fs::path store_root = sub / "store";
        const fs::path stage_root = sub / "stage";
        const fs::path storage_root = sub / "mod_storage";
        fs::create_directories(store_root);
        fs::create_directories(stage_root);
        fs::create_directories(storage_root);

        const fs::path valid_png = stage_root / "valid_cover.png";
        const fs::path anim_gif = stage_root / "animated_cover.gif";
        const fs::path fake_png_gif = stage_root / "legacy_gif_as.png";
        write_text_file(valid_png, std::string_view(reinterpret_cast<const char*>(kPng1x1), sizeof(kPng1x1)));
        write_text_file(anim_gif, std::string_view(reinterpret_cast<const char*>(kGif89a1x1), sizeof(kGif89a1x1)));
        write_text_file(fake_png_gif, std::string_view(reinterpret_cast<const char*>(kGif89a1x1), sizeof(kGif89a1x1)));

        VirtualFileSystem vfs;
        StudioVfsFacet vfs_facet(vfs);
        CatalogService catalog;
        catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
            if (p == "songs/packlist") return R"({"packs":[{"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}}]})";
            if (p == "songs/songlist") return R"({"songs":[]})";
            return std::nullopt;
        });
        ARK_CHECK(catalog.reload());

        OnlineSyncIsolator isolator;
        isolator.set_native_isolated_scores_hooked_for_test(!simulate_320_host);
        HistoryService history((sub / "history.json").generic_string());
        MainThreadDispatcher dispatcher;
        dispatcher.bind_current_thread_as_main();
        LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);
        PlatformBridgeService bridge(store_root.generic_string(), stage_root.generic_string(), nullptr, &dispatcher);
        ModStorageService storage(storage_root.generic_string());
        auto ops = std::make_unique<MockNodeOps>();
        CocosBridge ui(std::move(ops));
        DummyBinaryImage dummy_img;
        RttiResolver dummy_rtti(dummy_img);
        WritableVTableHookBackend dummy_hk;
        NativeHookRegistry dummy_hooks(&dummy_img, &dummy_hk);
        TouchRouterService touch(dummy_rtti, dummy_hooks, &ui);
        SettingsRegistry settings;

        TestLuaBindings sb;
        sb.vfs = &vfs;
        sb.catalog = &catalog;
        sb.live_catalog = &live;
        sb.isolator = &isolator;
        sb.history = &history;
        sb.platform_bridge = &bridge;
        sb.storage = &storage;
        sb.ui = &ui;
        sb.touch = &touch;
        sb.settings = &settings;
        TestLuaHost lua(std::move(sb));
        lua.set_mod_script_root("ark.chart_studio", mod_dir.generic_string());
        lua.set_mod_experimental_apis("ark.chart_studio", true);
        lua.set_mod_memory_limit("ark.chart_studio", 32);
        lua.set_mod_capabilities("ark.chart_studio",
            ARK_CAP_CUSTOM_CHART | ARK_CAP_PLATFORM_UI | ARK_CAP_FILE_IMPORT |
            ARK_CAP_VFS_OVERLAY | ARK_CAP_HUD_OVERLAY | ARK_CAP_SONG_SELECT | ARK_CAP_AUDIO_CONTROL);

        std::string err;
        if (simulate_320_host) {
            // Simulate 3.2.0-beta host by shadowing read-only _G.ark with a proxy hiding all 3.2.1+ APIs!
            ARK_CHECK(lua.execute_script("ark.chart_studio", 0, R"LUA(
                local real_ark = _G.ark
                local function wrap_ns(ns, hidden)
                    if type(ns) ~= "table" then return ns end
                    return setmetatable({}, {
                        __index = function(_, k)
                            if hidden[k] then return nil end
                            return ns[k]
                        end
                    })
                end
                local orig_zip = real_ark.platform and real_ark.platform.extract_zip_secure
                local plat_proxy = setmetatable({}, {
                    __index = function(_, k)
                        if k == "extract_zip_secure_async" or k == "copy_import_file_async" or
                            k == "store_commit_async" then return nil end
                        if k == "extract_zip_secure" and orig_zip then
                            return function(src, dst) return orig_zip(src, dst) end
                        end
                        return real_ark.platform and real_ark.platform[k]
                    end
                })
                local ns_overrides = {
                    catalog = wrap_ns(real_ark.catalog, { get_score_isolation_status = true }),
                    history = wrap_ns(real_ark.history, { migrate_custom_st3_to_offline = true }),
                    vfs = wrap_ns(real_ark.vfs, { exists = true }),
                    json = wrap_ns(real_ark.json, { decode_lenient = true }),
                    platform = plat_proxy,
                }
                _G.ark = setmetatable({}, {
                    __index = function(_, k)
                        if ns_overrides[k] ~= nil then return ns_overrides[k] end
                        return real_ark[k]
                    end
                })
            )LUA", &err));
            if (!err.empty()) std::cerr << "320 proxy err: " << err << '\n';
            ARK_CHECK(err.empty());
        }

        ARK_CHECK(lua.execute_file("ark.chart_studio", 0, (mod_dir / "main.lua").generic_string(), &err));
        if (!err.empty()) std::cerr << "dual_ver main.lua err (" << simulate_320_host << "): " << err << '\n';
        ARK_CHECK(err.empty());

        const std::string script =
            std::string("local is_320 = ") + (simulate_320_host ? "true\n" : "false\n") +
            "local valid_png = [[" + valid_png.generic_string() + "]]\n"
            "local anim_gif = [[" + anim_gif.generic_string() + "]]\n"
            "local fake_png_gif = [[" + fake_png_gif.generic_string() + "]]\n"
            "local state = require('core.state')\n"
            "local store = require('catalog.store')\n"
            "local repair = require('importer.songlist_repair')\n"
            "-- 1. Capability detection & score_policy degradation\n"
            "local caps = state.detect_host_capabilities(true)\n"
            "state.refresh_settings()\n"
            "if is_320 then\n"
            "  assert(caps.isolated_native_scores == false)\n"
            "  assert(caps.migrate_custom_st3 == false)\n"
            "  assert(caps.vfs_exists == false)\n"
            "  assert(caps.lenient_json == false)\n"
            "  assert(state.settings.score_policy == 'local_only', 'expected local_only on 3.2.0, got ' .. tostring(state.settings.score_policy))\n"
            "else\n"
            "  assert(caps.isolated_native_scores == true)\n"
            "  assert(caps.migrate_custom_st3 == true)\n"
            "  assert(caps.vfs_exists == true)\n"
            "  assert(caps.lenient_json == true)\n"
            "  assert(state.settings.score_policy == 'isolated_native', 'expected isolated_native on 3.2.1, got ' .. tostring(state.settings.score_policy))\n"
            "end\n"
            "-- Tolerant songlist parse works on BOTH 3.2.0-beta (pure Lua) and 3.2.1+ (C++ decode_lenient)\n"
            "local doc, mode = repair.parse_tolerant('\\239\\187\\191// comment\\n{\"songs\":[{\"id\":\"s1\",\"title_localized\":{\"en\":\"One\"}},{\"id\":\"s2\",\"title_localized\":{\"en\":\"Two\" BROKEN},{\"id\":\"s3\",\"title_localized\":{\"en\":\"Three\"},}]}')\n"
            "local songs = repair.extract_songs(doc)\n"
            "assert(type(songs) == 'table' and #songs == 3, 'expected 3 salvaged songs, got ' .. tostring(songs and #songs))\n"
            "\n"
            "-- 2. GIF / Dual Pack Cover Crash Fix (pure 3.2.0-beta APIs!)\n"
            "assert(store.upsert_pack({ id = 'pk_gif', pack_obj = { id = 'pk_gif', section = 'arcaea', name_localized = { en = 'GIF Pack' } } }))\n"
            "-- 2a. Auto-picking a .gif MUST set manager display cover ONLY and NEVER touch native cover!\n"
            "local ok_g, res_g = store.patch_pack_cover('pk_gif', anim_gif, 'auto')\n"
            "assert(ok_g and type(res_g) == 'table' and res_g.display_only == true)\n"
            "assert(state.data.packs.pk_gif.display_cover_rel == 'pack_display_covers/pk_gif/display.gif')\n"
            "assert(state.data.packs.pk_gif.native_cover_path == '')\n"
            "assert(store.resolve_native_pack_cover(state.data.packs.pk_gif) == '')\n"
            "-- 2b. Explicitly picking GIF or misnamed GIF-as-PNG for 'native' MUST be rejected!\n"
            "local ok_n1, err_n1 = store.patch_pack_cover('pk_gif', anim_gif, 'native')\n"
            "assert(ok_n1 == false and tostring(err_n1):find('PNG', 1, true))\n"
            "local ok_n2, err_n2 = store.patch_pack_cover('pk_gif', fake_png_gif, 'native')\n"
            "assert(ok_n2 == false and tostring(err_n2):find('PNG', 1, true))\n"
            "-- 2c. Picking valid PNG for 'native' sets native cover while PRESERVING manager GIF!\n"
            "local ok_n3, res_n3 = store.patch_pack_cover('pk_gif', valid_png, 'native')\n"
            "assert(ok_n3 and state.data.packs.pk_gif.native_cover_path ~= '')\n"
            "assert(state.data.packs.pk_gif.display_cover_rel == 'pack_display_covers/pk_gif/display.gif')\n"
            "-- 2d. Updating manager 'display' cover with GIF MUST preserve existing valid PNG native cover!\n"
            "local saved_native = state.data.packs.pk_gif.native_cover_path\n"
            "local ok_d2 = store.patch_pack_cover('pk_gif', anim_gif, 'display')\n"
            "assert(ok_d2 and state.data.packs.pk_gif.native_cover_path == saved_native)\n";

        const bool ok1 = lua.execute_script("ark.chart_studio", 0, script, &err);
        if (!err.empty()) std::cerr << "dual_ver script1 err (" << simulate_320_host << "): " << err << '\n';
        ARK_CHECK(ok1);
        ARK_CHECK(err.empty());
        // Native PNG cover MUST be mounted in VFS now
        ARK_CHECK(vfs.resolve("songs/pack/1080_select_pk_gif.png").has_value());

        // 2e. Clear native cover -> immediately unmounts native VFS pack cover while preserving manager GIF!
        const bool ok2 = lua.execute_script("ark.chart_studio", 0, R"LUA(
            local state = require('core.state')
            local store = require('catalog.store')
            assert(store.clear_pack_cover('pk_gif', 'native'))
            assert(state.data.packs.pk_gif.native_cover_path == '')
            assert(state.data.packs.pk_gif.display_cover_rel == 'pack_display_covers/pk_gif/display.gif')
        )LUA", &err);
        ARK_CHECK(ok2 && err.empty());
        ARK_CHECK(!vfs.resolve("songs/pack/1080_select_pk_gif.png").has_value());

        // 2f. Legacy v1.3.1 pack self-heal on startup: cover_path points to GIF misnamed as .png!
        const std::string heal_script =
            "local state = require('core.state')\n"
            "local store = require('catalog.store')\n"
            "local rec = state.data.packs.pk_gif\n"
            "rec.cover_path = [[" + fake_png_gif.generic_string() + "]]\n"
            "rec.display_cover_rel = nil\n"
            "rec.native_cover_path = nil\n"
            "rec.native_cover_cleared = nil\n"
            "state.save(true)\n"
            "store.enqueue_startup_restore()\n"
            "for _ = 1, 20 do state.runtime.frame_queue:step(4) end\n"
            "assert(rec.display_cover_rel == 'pack_display_covers/pk_gif/display.gif', 'got ' .. tostring(rec.display_cover_rel))\n"
            "assert(store.resolve_native_pack_cover(rec) == '')\n";
        const bool ok3 = lua.execute_script("ark.chart_studio", 0, heal_script, &err);
        if (!err.empty()) std::cerr << "dual_ver heal err (" << simulate_320_host << "): " << err << '\n';
        ARK_CHECK(ok3 && err.empty());
        // Native VFS MUST NOT have the misnamed GIF mounted!
        ARK_CHECK(!vfs.resolve("songs/pack/1080_select_pk_gif.png").has_value());

        // More than 32 batches must wait for native readiness without blocking
        // unrelated frame jobs. Only readiness is simulated, registration uses the real service.
        auto restore_step = [&](std::string_view code) {
            const bool ok = lua.execute_script("ark.chart_studio", 0, code, &err);
            if (!err.empty()) std::cerr << "startup restore: " << err << '\n';
            ARK_CHECK(ok && err.empty());
        };
        restore_step(simulate_320_host ? "restore = { hooked = false }" : "restore = { hooked = true }");
        restore_step(R"LUA(
            local t, real, state = restore, ark, require('core.state')
            t.batches, t.seen, t.done, t.largest = 0, {}, 0, 0
            local catalog = setmetatable({}, { __index = real.catalog })
            function catalog.live_status()
                return { hooks_installed = t.hooked, catalogue_ready = t.ready == true }
            end
            function catalog.hot_register_songs(rows)
                t.batches, t.largest = t.batches + 1, math.max(t.largest, #rows)
                for _, row in ipairs(rows) do t.seen[row.song_id] = (t.seen[row.song_id] or 0) + 1 end
                return real.catalog.hot_register_songs(rows)
            end
            _G.ark = setmetatable({ catalog = catalog }, { __index = real })
            local n = t.hooked and 259 or 2
            for i = 1, n do
                local id = 'restore_' .. i
                state.data.songs[id] = { id = id, pack_id = 'pk_gif', keep_local_scores = false,
                    song_json = i == n and '' or '{"difficulties":[{"ratingClass":2,"rating":8}]}' }
            end
            require('catalog.store').enqueue_startup_restore(function(_, accepted, total)
                t.done, t.accepted, t.total = t.done + 1, accepted, total
            end)
            state.runtime.frame_queue:push(function() t.other_job = true end)
        )LUA");
        for (int i = 0; i < 40; ++i) lua.dispatch_frame(0.016f);
        restore_step("assert(restore.other_job)");
        if (!simulate_320_host) {
            restore_step(R"LUA(
                assert(restore.batches == 0 and restore.done == 0)
                local songs = require('core.state').data.songs
                songs.restore_1, songs.restore_2, songs.added = nil, { id = 'restore_2' }, { id = 'added' }
                restore.ready = true
            )LUA");
            for (int i = 0; i < 80; ++i) lua.dispatch_frame(0.016f);
        }
        restore_step(R"LUA(
            local t = restore
            assert(t.done == 1 and t.total == (t.hooked and 259 or 2))
            assert(t.accepted == (t.hooked and 256 or 1)) -- last record lacks song_json
            assert(t.batches == (t.hooked and 33 or 1) and t.largest <= 8)
            if t.hooked then assert(not t.seen.restore_1 and not t.seen.restore_2 and not t.seen.added) end
            for i = (t.hooked and 3 or 1), t.total do assert(t.seen['restore_' .. i] == 1) end
        )LUA");
        ARK_CHECK(live.status().active_custom_songs == (simulate_320_host ? 1u : 256u));
    };

    run_scenario(/*simulate_320_host=*/true);
    run_scenario(/*simulate_320_host=*/false);
}

ARK_REGISTER_TEST(api_extensions, test_e3_store_watch_asset_describe_invalidation_and_theme_6k_restore);
ARK_REGISTER_TEST(api_extensions, test_phase1_runtime_vfs_exists_lenient_json_side_and_zip);
ARK_REGISTER_TEST(api_extensions, test_chart_studio_phase1_bg_hash_chain_unknown_and_aggregated);
ARK_REGISTER_TEST(api_extensions, test_chart_studio_large_catalog_watchdog_and_pick_file_budget);
ARK_REGISTER_TEST(api_extensions, test_phase2_score_isolation_watchdog_and_cell_wrap);
ARK_REGISTER_TEST(api_extensions, test_chart_studio_dual_version_compat_and_gif_pack_cover_fix);
ARK_REGISTER_TEST(api_extensions, test_live_catalog_official_pack_hiding_and_mod_unload_restore);
ARK_REGISTER_TEST(api_extensions, test_platform_copy_import_file_store_patch_and_data_dir_helpers);
ARK_REGISTER_TEST(api_extensions, test_chart_studio_mod_end_to_end);
ARK_REGISTER_TEST(api_extensions, test_chart_studio_webview_frontend_end_to_end);
ARK_REGISTER_TEST(api_extensions, test_security_audit_regressions);
ARK_REGISTER_TEST(api_extensions, test_platform_late_results_after_rebind);
ARK_REGISTER_TEST(api_extensions, test_platform_shutdown_joins_update_worker);
ARK_REGISTER_TEST(api_extensions, test_platform_terminal_delivery_and_shutdown);
ARK_REGISTER_TEST(api_extensions, test_vfs_rewrite_rules_protection_and_list_assets);
ARK_REGISTER_TEST(api_extensions, test_catalog_extended_metadata_bg_resolution_and_categories);
ARK_REGISTER_TEST(api_extensions, test_live_catalog_multi_diff_and_pack_lifecycle);
ARK_REGISTER_TEST(api_extensions, test_platform_image_processing_toast_and_key_guard);
ARK_REGISTER_TEST(api_extensions, test_input_block_key_routing_persistent_overlay_and_slider);
ARK_REGISTER_TEST(api_extensions, test_audio_dual_pitch_dsp_waveform_and_bgm_override);
ARK_REGISTER_TEST(api_extensions, test_gameplay_timing_policy_segment_lead_and_autoplay_window);

} // namespace ark::tests
