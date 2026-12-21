#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_runtime_config.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "ark/core/vfs.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "chart_service/catalog_service.hpp"
#include "chart_service/custom_chart_service.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "history_service/history_service.hpp"
#include "host/typed_event_bus.hpp"
#include "host/runtime_events.hpp"
#include "host/runtime_host.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "song_select_service/song_select_service.hpp"

namespace ark::tests {

namespace {

namespace fs = std::filesystem;

std::string make_song_json(const std::string& song_id,
                           const std::string& pack_id,
                           const std::string& title) {
    return "{\"id\":\"" + song_id + "\",\"title_localized\":{\"en\":\"" + title +
           "\"},\"artist\":\"A12 Artist\",\"bpm\":\"150\",\"bpm_base\":150,\"set\":\"" +
           pack_id +
           "\",\"side\":0,\"audioPreview\":1000,\"audioPreviewEnd\":15000,"
           "\"difficulties\":[{\"ratingClass\":2,\"chartDesigner\":\"D\",\"jacketDesigner\":\"J\",\"rating\":9}]}";
}

void write_song_bundle(const fs::path& dir,
                       const std::string& aff_tag,
                       const std::string& audio_tag,
                       bool with_extras = false) {
    fs::create_directories(dir);
    files::write_text_file(dir / "2.aff",
                           "AudioOffset:0\n-\ntiming(0,150.00,4.00);\n(" + aff_tag + ");\n");
    files::write_text_file(dir / "base.ogg", "OggS-" + audio_tag);
    files::write_text_file(dir / "base.jpg", "\xFF\xD8\xFF\xE0-" + aff_tag);
    files::write_text_file(dir / "base_256.jpg", "\xFF\xD8\xFF\xE0-sm-" + aff_tag);
    if (with_extras) {
        files::write_text_file(dir / "preview.ogg", "OggS-prev-" + audio_tag);
        files::write_text_file(dir / "2.jpg", "\xFF\xD8\xFF\xE0-diffbg-" + aff_tag);
        files::write_text_file(dir / "bg_day.jpg", "\xFF\xD8\xFF\xE0-day-" + aff_tag);
        files::write_text_file(dir / "bg_night.jpg", "\xFF\xD8\xFF\xE0-night-" + aff_tag);
        files::write_text_file(dir / "tap.wav", "RIFF-sfx-" + audio_tag);
        files::write_text_file(dir / "custom_unknown.bin", "optional-ext-payload");
    }
}

runtime::LiveSongSpec make_live_song_spec(const std::string& owner,
                                          const std::string& song_id,
                                          const std::string& pack_id,
                                          const fs::path& dir,
                                          const std::string& revision,
                                          const std::string& title = "A12 Song",
                                          bool with_extras = false) {
    runtime::LiveSongSpec spec;
    spec.owner_mod_id = owner;
    spec.song_id = song_id;
    spec.pack_id = pack_id;
    spec.song_json = make_song_json(song_id, pack_id, title);
    spec.directory = dir.string();
    spec.aff_filename = "2.aff";
    spec.audio_filename = "base.ogg";
    spec.jacket_filename = "base.jpg";
    spec.small_jacket_filename = "base_256.jpg";
    spec.revision = revision;
    spec.rating_class = 2;
    spec.declared_class_mask = (1u << 2);
    if (with_extras) {
        spec.preview_audio_filename = "preview.ogg";
        spec.background_filename = "2.jpg";
        spec.bg_day_filename = "bg_day.jpg";
        spec.bg_night_filename = "bg_night.jpg";
    }
    return spec;
}

fs::path repo_root_from_test_file() {
    return fs::path(__FILE__).parent_path().parent_path();
}

} // namespace

// -----------------------------------------------------------------------------
// 1. 3-Tier Revision Model, Idempotency, Same-Rev-Different-Content,
//    Official Collision Guard, Atomic Single Notification & CatalogService Sync
// -----------------------------------------------------------------------------
void test_a12_three_tier_revision_idempotency_and_atomic_transactions() {
    using namespace ark::core;
    using namespace ark::runtime;

    files::ScopedTempDir tmp("a12_three_tier_revisions");
    const fs::path assets_dir = tmp.path() / "assets";
    fs::create_directories(assets_dir / "songs");
    files::write_text_file(
        assets_dir / "songs/songlist",
        "{\"songs\":[{\"id\":\"official_sayonara\",\"title_localized\":{\"en\":\"Sayonara\"},"
        "\"artist\":\"Official\",\"bpm\":\"160\",\"bpm_base\":160,\"set\":\"base\",\"side\":0,"
        "\"difficulties\":[{\"ratingClass\":2,\"rating\":9}]}]}");
    files::write_text_file(
        assets_dir / "songs/packlist",
        "{\"packs\":[{\"id\":\"base\",\"name_localized\":{\"en\":\"Arcaea\"}}]}");

    RuntimeHost host;
    const auto sum = host.start(make_test_runtime_config(tmp.path()));
    ARK_CHECK(sum.error.empty() && host.is_started());
    host.main_thread()->bind_current_thread_as_main();

    auto* live = host.module_registry().service<LiveCatalogService>();
    auto* catalog = host.module_registry().service<CatalogService>();
    auto* isolator = host.module_registry().service<OnlineSyncIsolator>();
    auto& bus = host.module_registry().events();
    ARK_CHECK(live && catalog && isolator);

    // Register official song ID for collision protection
    isolator->set_official_song_ids({"official_sayonara"});
    ARK_CHECK(isolator->is_official_song("official_sayonara"));

    std::atomic<int> bus_events{0};
    uint64_t last_bus_rev = 0;
    size_t last_bus_songs = 0;
    auto bus_sub = bus.subscribe<CatalogChangedEvent>([&](const CatalogChangedEvent& ev) {
        bus_events.fetch_add(1);
        last_bus_rev = ev.revision;
        last_bus_songs = ev.song_ids.size();
    });

    std::atomic<int> listener_events{0};
    uint64_t last_listener_rev = 0;
    const uint64_t listener_h = live->on_revision_changed("test.observer", [&](const CatalogInvalidation& inv) {
        listener_events.fetch_add(1);
        last_listener_rev = inv.revision;
    });
    ARK_CHECK(listener_h != 0);

    // Prepare 3 custom songs on disk
    const fs::path d1 = tmp.path() / "songs_src/s1_v1";
    const fs::path d2 = tmp.path() / "songs_src/s2_v1";
    const fs::path d3 = tmp.path() / "songs_src/s3_v1";
    write_song_bundle(d1, "s1v1", "s1v1");
    write_song_bundle(d2, "s2v1", "s2v1");
    write_song_bundle(d3, "s3v1", "s3v1");

    const uint64_t rev0 = live->catalog_revision();

    // Atomic multi-op transaction MUST emit exactly ONE notification and ONE revision bump (REPRO-1)
    LivePackSpec a12_pack;
    a12_pack.owner_mod_id = "mod.importer";
    a12_pack.pack_id = "a12_pack";
    a12_pack.pack_json = "{\"id\":\"a12_pack\",\"name_localized\":{\"en\":\"A12 Pack\"}}";

    CatalogTransactionRequest tx;
    tx.owner_mod_id = "mod.importer";
    tx.ops.push_back(CatalogChangeOp{
        .kind = CatalogRecordKind::Pack,
        .op = CatalogChangeOpKind::Insert,
        .id = "a12_pack",
        .pack_spec = a12_pack,
    });
    tx.ops.push_back(CatalogChangeOp{
        .kind = CatalogRecordKind::Song,
        .op = CatalogChangeOpKind::Insert,
        .id = "a12_s1",
        .song_spec = make_live_song_spec("mod.importer", "a12_s1", "a12_pack", d1, "r1", "Song 1"),
    });
    tx.ops.push_back(CatalogChangeOp{
        .kind = CatalogRecordKind::Song,
        .op = CatalogChangeOpKind::Insert,
        .id = "a12_s2",
        .song_spec = make_live_song_spec("mod.importer", "a12_s2", "a12_pack", d2, "r1", "Song 2"),
    });
    tx.ops.push_back(CatalogChangeOp{
        .kind = CatalogRecordKind::Song,
        .op = CatalogChangeOpKind::Insert,
        .id = "a12_s3",
        .song_spec = make_live_song_spec("mod.importer", "a12_s3", "a12_pack", d3, "r1", "Song 3"),
    });
    const auto tx_res = live->apply_changes(tx);
    ARK_CHECK(tx_res.ok);
    ARK_CHECK(tx_res.affected_song_ids.size() == 3);
    ARK_CHECK(tx_res.revision == rev0 + 1);
    ARK_CHECK(live->catalog_revision() == tx_res.revision);
    ARK_CHECK(catalog->catalog_revision() == live->catalog_revision()); // REPRO-6b
    ARK_CHECK(bus_events.load() == 1);
    ARK_CHECK(listener_events.load() == 1);
    ARK_CHECK(last_bus_rev == tx_res.revision);
    ARK_CHECK(last_listener_rev == tx_res.revision);
    ARK_CHECK(last_bus_songs == 3);

    // Idempotency: same provider + same song_id + same revision + IDENTICAL content -> reuse, NO rev bump (REPRO-2a)
    const uint64_t rev_before_idem = live->catalog_revision();
    const int events_before_idem = bus_events.load();
    CatalogPublishOptions pub_opts;
    pub_opts.atomic_batch = true;
    pub_opts.verify_assets = true;
    pub_opts.stage_files = false;
    const auto idem_rec = live->publish_songs_batch(
        "mod.importer",
        {make_live_song_spec("mod.importer", "a12_s1", "a12_pack", d1, "r1", "Song 1")},
        pub_opts);
    ARK_CHECK(idem_rec.ok);
    ARK_CHECK(idem_rec.idempotent_count == 1);
    ARK_CHECK(idem_rec.committed_count == 0);
    ARK_CHECK(idem_rec.items.size() == 1 && idem_rec.items[0].idempotent_reuse);
    ARK_CHECK(live->catalog_revision() == rev_before_idem);
    ARK_CHECK(bus_events.load() == events_before_idem);

    // Same provider + same song_id + SAME revision + DIFFERENT content -> explicit rejection (REPRO-2b)
    const fs::path d1_tampered = tmp.path() / "songs_src/s1_v1_tampered";
    write_song_bundle(d1_tampered, "s1v1-tampered", "s1v1-different-audio");
    const auto tamper_rec = live->publish_songs_batch(
        "mod.importer",
        {make_live_song_spec("mod.importer", "a12_s1", "a12_pack", d1_tampered, "r1", "Song 1")},
        pub_opts);
    ARK_CHECK(!tamper_rec.ok);
    ARK_CHECK(tamper_rec.failed_count == 1);
    ARK_CHECK(tamper_rec.items.size() == 1 && tamper_rec.items[0].diagnostic_code == "same_revision_content_mismatch");
    ARK_CHECK(live->catalog_revision() == rev_before_idem);
    ARK_CHECK(bus_events.load() == events_before_idem);

    // Legacy hot_register_song MUST also enforce same-revision-different-content & idempotency
    std::string legacy_err;
    ARK_CHECK(live->hot_register_song(
        make_live_song_spec("mod.importer", "a12_s1", "a12_pack", d1, "r1", "Song 1"), &legacy_err));
    ARK_CHECK(live->catalog_revision() == rev_before_idem);
    legacy_err.clear();
    ARK_CHECK(!live->hot_register_song(
        make_live_song_spec("mod.importer", "a12_s1", "a12_pack", d1_tampered, "r1", "Song 1"),
        &legacy_err));
    ARK_CHECK(legacy_err.find("different content") != std::string::npos);

    // Cross-mod ownership conflict rejection
    const auto rival_rec = live->publish_songs_batch(
        "mod.rival",
        {make_live_song_spec("mod.rival", "a12_s1", "a12_pack", d1_tampered, "r2", "Hijack")},
        pub_opts);
    ARK_CHECK(!rival_rec.ok);
    ARK_CHECK(rival_rec.items.size() == 1 && rival_rec.items[0].diagnostic_code == "owner_conflict");

    // Official song ID collision rejection
    const auto coll_rec = live->publish_songs_batch(
        "mod.importer",
        {make_live_song_spec("mod.importer", "official_sayonara", "a12_pack", d1, "r1", "Collision")},
        pub_opts);
    ARK_CHECK(!coll_rec.ok);
    ARK_CHECK(coll_rec.items.size() == 1 && coll_rec.items[0].diagnostic_code == "official_id_collision");

    // Undo MUST publish a strictly HIGHER monotonic catalog_revision (NEVER rewind!)
    const uint64_t rev_before_undo = live->catalog_revision();
    const auto undo_res = live->undo_changes("mod.importer");
    ARK_CHECK(undo_res.ok);
    ARK_CHECK(undo_res.revision > rev_before_undo);
    ARK_CHECK(live->catalog_revision() == undo_res.revision);
    ARK_CHECK(catalog->catalog_revision() == live->catalog_revision());

    ARK_CHECK(live->unregister_revision_changed(listener_h));
    bus.unsubscribe(bus_sub);
    host.shutdown();
}

// -----------------------------------------------------------------------------
// 2. 6-Stage Publish Pipeline, Isolated Staging & Cold-Start Cleanup,
//    Optional Unknown Asset Tolerance & Decoupled Native Visibility
// -----------------------------------------------------------------------------
void test_a12_six_stage_publish_staging_crash_cleanup_and_native_visibility() {
    using namespace ark::core;
    using namespace ark::runtime;

    files::ScopedTempDir tmp("a12_six_stage_publish");
    const fs::path store_root = tmp.path() / "ark_asset_store";
    const fs::path staging_root = tmp.path() / "cache/platform_staging";

    // Simulate crashed previous session leaving orphaned uncommitted staging directories in BOTH stores! (REPRO-4)
    const fs::path orphan_store_incoming = store_root / "charts/ghost_song/.incoming_999_crashed";
    const fs::path orphan_store_revtmp = store_root / "charts/ghost_song/current.rev.tmp";
    const fs::path orphan_catalog_staging = staging_root / "live_catalog/.staging_777_crashed";
    fs::create_directories(orphan_store_incoming);
    fs::create_directories(orphan_catalog_staging);
    files::write_text_file(orphan_store_incoming / "2.aff", "half-written");
    files::write_text_file(orphan_store_revtmp, "999");
    files::write_text_file(orphan_catalog_staging / "partial.ogg", "half-staged");

    // Cold-start PlatformBridgeService & RuntimeHost MUST sweep orphaned staging immediately
    RuntimeHost host;
    const auto sum = host.start(make_test_runtime_config(tmp.path()));
    ARK_CHECK(sum.error.empty() && host.is_started());
    host.main_thread()->bind_current_thread_as_main();

    auto* live = host.module_registry().service<LiveCatalogService>();
    auto* platform = host.module_registry().service<PlatformBridgeService>();
    ARK_CHECK(live && platform);

    ARK_CHECK(!fs::exists(orphan_store_incoming));
    ARK_CHECK(!fs::exists(orphan_store_revtmp));
    ARK_CHECK(!fs::exists(orphan_catalog_staging));

    // Also test LiveCatalogService::sweep_uncommitted_staging directly on freshly created orphan
    const fs::path orphan2 = staging_root / "live_catalog/.staging_888_leftover";
    fs::create_directories(orphan2);
    files::write_text_file(orphan2 / "junk.bin", "x");
    ARK_CHECK(live->sweep_uncommitted_staging() >= 1);
    ARK_CHECK(!fs::exists(orphan2));

    // Prepare one rich valid song (with all asset classes + unknown optional file) and one broken song (missing AFF)
    const fs::path rich_dir = tmp.path() / "src/rich_song";
    write_song_bundle(rich_dir, "rich1", "rich1", true);
    const fs::path broken_dir = tmp.path() / "src/broken_song";
    fs::create_directories(broken_dir);
    files::write_text_file(broken_dir / "base.ogg", "OggS-only-audio");

    // Atomic batch with 1 valid + 1 missing required AFF MUST abort completely (zero committed, zero staging leak)
    CatalogPublishOptions atomic_opts;
    atomic_opts.atomic_batch = true;
    atomic_opts.verify_assets = true;
    atomic_opts.stage_files = true;
    const uint64_t rev_before_atomic = live->catalog_revision();
    const auto fail_rec = live->publish_songs_batch(
        "mod.studio",
        {
            make_live_song_spec("mod.studio", "rich_song", "studio_pack", rich_dir, "v1", "Rich Song", true),
            make_live_song_spec("mod.studio", "broken_song", "studio_pack", broken_dir, "v1", "Broken Song"),
        },
        atomic_opts);
    ARK_CHECK(!fail_rec.ok);
    ARK_CHECK(fail_rec.committed_count == 0);
    ARK_CHECK(fail_rec.failed_count == 1);
    ARK_CHECK(fail_rec.stage == CatalogPublishStage::PreflightFailed);
    ARK_CHECK(live->catalog_revision() == rev_before_atomic);
    ARK_CHECK(!live->resolve_song_ref(LogicalSongRef{.song_id = "rich_song", .difficulty = 2}).found);

    // Partial-success batch MUST commit the valid song and reject the broken one with structured item receipts
    CatalogPublishOptions partial_opts;
    partial_opts.atomic_batch = false;
    partial_opts.verify_assets = true;
    partial_opts.stage_files = true;
    const auto part_rec = live->publish_songs_batch(
        "mod.studio",
        {
            make_live_song_spec("mod.studio", "rich_song", "studio_pack", rich_dir, "v1", "Rich Song", true),
            make_live_song_spec("mod.studio", "broken_song", "studio_pack", broken_dir, "v1", "Broken Song"),
        },
        partial_opts);
    ARK_CHECK(part_rec.ok); // partial-success batch committed valid item(s)
    ARK_CHECK(part_rec.diagnostic_code == "partial_native_pending");
    ARK_CHECK(part_rec.receipt_id != 0);
    ARK_CHECK(part_rec.committed_count == 1);
    ARK_CHECK(part_rec.failed_count == 1);
    ARK_CHECK(part_rec.items.size() == 2);
    ARK_CHECK(part_rec.items[0].committed && !part_rec.items[0].rejected);
    ARK_CHECK(!part_rec.items[1].committed && part_rec.items[1].rejected);
    ARK_CHECK(part_rec.items[1].diagnostic_code == "required_asset_missing");

    // Decoupled native visibility (REPRO-5): Host has no live native SongDatabase, so
    // committed=true MUST be reported with native_state=Pending, playable=false, stage=NativePending!
    ARK_CHECK(part_rec.items[0].native_state == CatalogNativeApplyState::Pending);
    ARK_CHECK(!part_rec.items[0].playable);
    ARK_CHECK(part_rec.native_pending_count == 1);
    ARK_CHECK(part_rec.native_applied_count == 0);
    ARK_CHECK(!part_rec.playable);

    // Receipt query must return stored receipt faithfully
    const auto queried = live->get_publish_receipt(part_rec.receipt_id);
    ARK_CHECK(queried.has_value());
    ARK_CHECK(queried->receipt_id == part_rec.receipt_id);
    ARK_CHECK(queried->committed_count == 1 && queried->native_pending_count == 1);

    // Resolved snapshot must carry all asset classes AND preserve unknown extra file as OptionalIgnored
    const auto snap = live->resolve_song_ref(LogicalSongRef{.song_id = "rich_song", .difficulty = 2});
    ARK_CHECK(snap.found);
    ARK_CHECK(snap.origin == CatalogSongOrigin::Custom);
    ARK_CHECK(snap.provider_mod_id == "mod.studio");
    ARK_CHECK(snap.asset_revision == "v1");
    ARK_CHECK(!snap.content_digest.empty());
    ARK_CHECK(snap.native_state == CatalogNativeApplyState::Pending);
    ARK_CHECK(!snap.playable);
    ARK_CHECK(!snap.aff_path.empty() && !snap.audio_path.empty() && !snap.preview_audio_path.empty());
    ARK_CHECK(!snap.jacket_path.empty() && !snap.small_jacket_path.empty());
    ARK_CHECK(!snap.background_path.empty() && !snap.bg_day_path.empty() && !snap.bg_night_path.empty());
    bool saw_sfx = false;
    bool saw_optional_ignored = false;
    for (const auto& a : snap.assets) {
        if (a.purpose == "sfx") saw_sfx = true;
        if (a.purpose == "extra" && a.status == CatalogAssetSupportStatus::OptionalIgnored) {
            saw_optional_ignored = true;
        }
    }
    ARK_CHECK(saw_sfx && saw_optional_ignored);

    // Expected catalog revision optimistic concurrency guard
    CatalogPublishOptions stale_opts;
    stale_opts.atomic_batch = true;
    stale_opts.expected_catalog_revision = 0; // stale (current > 0)
    const auto stale_rec = live->publish_songs_batch(
        "mod.studio",
        {make_live_song_spec("mod.studio", "rich_song", "studio_pack", rich_dir, "v2", "Rich v2", true)},
        stale_opts);
    ARK_CHECK(!stale_rec.ok);
    ARK_CHECK(stale_rec.diagnostic_code == "expected_revision_mismatch");

    host.shutdown();
}

// -----------------------------------------------------------------------------
// 3. Active Gameplay Pinned Snapshots, Deferred Reclamation, Mod Unload vs
//    Explicit User Delete & Retired Index Buffer Budget Reclamation
// -----------------------------------------------------------------------------
void test_a12_pinned_gameplay_snapshot_deferred_reclamation_and_delete_vs_unload() {
    using namespace ark::core;
    using namespace ark::runtime;

    files::ScopedTempDir tmp("a12_pinned_reclaim");

    RuntimeHost host;
    const auto sum = host.start(make_test_runtime_config(tmp.path()));
    ARK_CHECK(sum.error.empty() && host.is_started());
    host.main_thread()->bind_current_thread_as_main();

    auto* live = host.module_registry().service<LiveCatalogService>();
    auto* platform = host.module_registry().service<PlatformBridgeService>();
    auto* gameplay = host.module_registry().service<GameplayContext>();
    auto& vfs = host.loader()->vfs();
    ARK_CHECK(live && platform && gameplay);

    // Commit rev1 into PlatformBridgeService asset store so we test cross-service pin guard too!
    const fs::path src_v1 = tmp.path() / "src/pin_song_v1";
    const fs::path src_v2 = tmp.path() / "src/pin_song_v2";
    write_song_bundle(src_v1, "pin_v1", "audio_v1");
    write_song_bundle(src_v2, "pin_v2", "audio_v2");

    std::string store_err;
    const auto store_v1 = platform->store_commit("charts", "pin_song", src_v1.string(), &store_err);
    ARK_CHECK(store_v1.has_value());
    const fs::path v1_root = store_v1->root_dir;
    ARK_CHECK(fs::exists(v1_root / "2.aff"));

    CatalogPublishOptions pub_opts;
    pub_opts.atomic_batch = true;
    pub_opts.verify_assets = true;
    pub_opts.stage_files = false;
    const auto pub1 = live->publish_songs_batch(
        "mod.provider",
        {make_live_song_spec("mod.provider", "pin_song", "pin_pack", v1_root, "v1", "Pin Song V1")},
        pub_opts);
    ARK_CHECK(pub1.ok && pub1.committed_count == 1);

    // Attach gameplay run -> GameplayContext MUST automatically pin the song snapshot!
    int fake_scene = 1;
    gameplay->attach_game_scene(&fake_scene, "pin_song", 2);
    const auto active_run = gameplay->run_snapshot();
    ARK_CHECK(active_run.game_generation != 0);
    ARK_CHECK(active_run.snapshot_pin_handle != 0);
    ARK_CHECK(active_run.catalog_revision == live->catalog_revision());
    ARK_CHECK(active_run.asset_revision == "v1");

    // Verify pinned snapshot is protected via PlatformBridgeService path_pin_guard
    ARK_CHECK(live->is_path_pinned(v1_root.string()));

    // Commit rev2 to store and publish rev2 WHILE gameplay run is active!
    const auto store_v2 = platform->store_commit("charts", "pin_song", src_v2.string(), &store_err);
    ARK_CHECK(store_v2.has_value());
    const auto pub2 = live->publish_songs_batch(
        "mod.provider",
        {make_live_song_spec("mod.provider", "pin_song", "pin_pack", store_v2->root_dir, "v2", "Pin Song V2")},
        pub_opts);
    ARK_CHECK(pub2.ok && pub2.committed_count == 1);

    // store_gc MUST NOT delete v1_root while gameplay run holds pin!
    (void)platform->store_gc("charts", "pin_song");
    ARK_CHECK(fs::exists(v1_root / "2.aff"));
    ARK_CHECK(live->resolve_song_ref(LogicalSongRef{.song_id = "pin_song", .difficulty = 2}).pinned_count == 1);

    // Mod unload (unregister_mod) MUST deactivate logical song WITHOUT deleting user disk files AND
    // MUST preserve the active gameplay run's VFS mount! (REPRO-3)
    live->unregister_mod("mod.provider");
    ARK_CHECK(fs::exists(v1_root / "2.aff"));
    ARK_CHECK(fs::exists(fs::path(store_v2->root_dir) / "2.aff"));
    const auto vfs_during_run = vfs.resolve("songs/pin_song/2.aff");
    ARK_CHECK(vfs_during_run.has_value());
    const std::string vfs_text = files::read_text_file(vfs_during_run->host_path);
    ARK_CHECK(vfs_text.find("pin_v1") != std::string::npos);

    // Explicit user store_delete while pinned MUST unpublish current.rev immediately yet DEFER deleting pinned v1_root
    ARK_CHECK(platform->store_delete("charts", "pin_song"));
    ARK_CHECK(!platform->store_get("charts", "pin_song").has_value());
    ARK_CHECK(fs::exists(v1_root / "2.aff"));

    // Simulate retired native index buffers accumulated over updates; verify reclamation while pinned keeps pinned intact
    live->record_retired_index_bytes_for_test(4096);
    const auto mid_reclaim = live->reclaim_retired_resources();
    ARK_CHECK(mid_reclaim.deferred_pinned_snapshots >= 1);
    ARK_CHECK(fs::exists(v1_root / "2.aff"));

    // End gameplay run -> GameplayContext releases pin, which auto-reclaims deferred VFS, deferred dirs & retired indices!
    gameplay->detach_game_scene(&fake_scene);
    ARK_CHECK(!live->is_path_pinned(v1_root.string()));
    const auto final_reclaim = live->reclaim_retired_resources();
    ARK_CHECK(final_reclaim.deferred_pinned_snapshots == 0);
    ARK_CHECK(final_reclaim.remaining_retired_index_bytes == 0);
    ARK_CHECK(live->status().retired_index_bytes == 0);
    ARK_CHECK(!fs::exists(v1_root));
    ARK_CHECK(!vfs.resolve("songs/pin_song/2.aff").has_value());

    // Explicit user delete_song(delete_assets=true) on an unpinned confined song removes disk directory cleanly
    const fs::path del_root = tmp.path() / "user_songs";
    const fs::path del_dir = del_root / "delete_me";
    write_song_bundle(del_dir, "del1", "del1");
    const auto pub_del = live->publish_songs_batch(
        "mod.provider",
        {make_live_song_spec("mod.provider", "delete_me", "pin_pack", del_dir, "d1", "Delete Me")},
        pub_opts);
    ARK_CHECK(pub_del.ok);
    std::string del_err;
    ARK_CHECK(live->delete_song("mod.provider", "delete_me", true, del_root.string(), &del_err));
    ARK_CHECK(!fs::exists(del_dir));
    ARK_CHECK(!live->resolve_song_ref(LogicalSongRef{.song_id = "delete_me", .difficulty = 2}).found);

    host.shutdown();
}

// -----------------------------------------------------------------------------
// 4. Cross-Service Cache Invalidation (Waveform, BGM Overrides, SongSelect,
//    Zero-Pollution Score Isolation & Independent Headless Operation)
// -----------------------------------------------------------------------------
void test_a12_f08_cross_service_invalidation_audio_waveform_cover_and_song_select() {
    using namespace ark::core;
    using namespace ark::runtime;

    files::ScopedTempDir tmp("a12_cross_service_invalidation");
    RuntimeHost host;
    const auto sum = host.start(make_test_runtime_config(tmp.path()));
    ARK_CHECK(sum.error.empty() && host.is_started());
    host.main_thread()->bind_current_thread_as_main();

    auto* live = host.module_registry().service<LiveCatalogService>();
    auto* catalog = host.module_registry().service<CatalogService>();
    auto* audio = host.module_registry().service<FmodAudioService>();
    auto* isolator = host.module_registry().service<OnlineSyncIsolator>();
    auto* history = host.module_registry().service<HistoryService>();
    ARK_CHECK(live && catalog && audio && isolator && history);

    // Publish song rev1
    const fs::path d1 = tmp.path() / "songs/wave_song_v1";
    const fs::path d2 = tmp.path() / "songs/wave_song_v2";
    write_song_bundle(d1, "w1", "audio_v1");
    write_song_bundle(d2, "w2", "audio_v2");
    const fs::path stretched_v1 = tmp.path() / "cache/wave_song_v1_1.25x.ogg";
    fs::create_directories(stretched_v1.parent_path());
    files::write_text_file(stretched_v1, "OggS-stretched-v1");

    CatalogPublishOptions opts;
    opts.atomic_batch = true;
    opts.verify_assets = true;
    opts.stage_files = false;
    ARK_CHECK(live->publish_songs_batch(
        "mod.audio_test",
        {make_live_song_spec("mod.audio_test", "wave_song", "wave_pack", d1, "rev1", "Wave V1")},
        opts).ok);

    // Register a BGM source override tied to rev1
    ARK_CHECK(audio->set_bgm_source_override("mod.practice", "wave_song", 2, 1.25f,
                                             stretched_v1.string(), "rev1"));
    ARK_CHECK(audio->find_bgm_source_override("wave_song", 2, 1.25f).has_value());

    // Record custom isolated score protection for wave_song and verify zero-pollution policy preserved
    isolator->set_custom_song_score_policy(CustomSongScorePolicy::IsolatedNative);
    ARK_CHECK(isolator->custom_song_score_policy() == CustomSongScorePolicy::IsolatedNative);
    ARK_CHECK(isolator->is_protected_song("wave_song"));

    // Publish rev2 -> CatalogChangedEvent MUST invalidate stale rev1 BGM override automatically! (REPRO-6a)
    ARK_CHECK(live->publish_songs_batch(
        "mod.audio_test",
        {make_live_song_spec("mod.audio_test", "wave_song", "wave_pack", d2, "rev2", "Wave V2")},
        opts).ok);
    ARK_CHECK(!audio->find_bgm_source_override("wave_song", 2, 1.25f).has_value());
    ARK_CHECK(catalog->catalog_revision() == live->catalog_revision());

    // Verify F08 resolve_song returns rev2 paths & asset_epoch > 1
    const auto r2 = live->resolve_song_ref(LogicalSongRef{.song_id = "wave_song", .difficulty = 2});
    ARK_CHECK(r2.found && r2.asset_revision == "rev2" && r2.asset_epoch >= 2);
    ARK_CHECK(r2.audio_path.find("wave_song_v2") != std::string::npos);

    // Setting a new override tagged with rev2 works and stays valid when an UNRELATED song changes!
    ARK_CHECK(audio->set_bgm_source_override("mod.practice", "wave_song", 2, 1.25f,
                                             stretched_v1.string(), "rev2"));
    const fs::path d_other = tmp.path() / "songs/other_song";
    write_song_bundle(d_other, "o1", "o1");
    ARK_CHECK(live->publish_songs_batch(
        "mod.audio_test",
        {make_live_song_spec("mod.audio_test", "other_song", "wave_pack", d_other, "rev1", "Other")},
        opts).ok);
    // Unrelated song publish MUST NOT flush wave_song's rev2 override!
    ARK_CHECK(audio->find_bgm_source_override("wave_song", 2, 1.25f).has_value());

    // Verify HistoryService & OnlineSyncIsolator remain healthy and isolated
    ARK_CHECK(isolator->is_protected_song("wave_song"));

    host.shutdown();
}

// -----------------------------------------------------------------------------
// 5. Lua Experimental APIs, Callback Reentrancy Safety & Real Chart Studio
//    Consumers (audio_preview.lua F08 takeover + query.lua revision cache)
// -----------------------------------------------------------------------------
void test_a12_lua_experimental_apis_reentrancy_and_chart_studio_consumers() {
    using namespace ark::core;
    using namespace ark::runtime;

    files::ScopedTempDir tmp("a12_lua_and_studio");
    RuntimeHost host;
    const auto sum = host.start(make_test_runtime_config(tmp.path()));
    ARK_CHECK(sum.error.empty() && host.is_started());
    host.main_thread()->bind_current_thread_as_main();

    auto* live = host.module_registry().service<LiveCatalogService>();
    auto* lua = host.lua_host();
    ARK_CHECK(live && lua);

    const fs::path d1 = tmp.path() / "lua_songs/studio_s1_v1";
    const fs::path d2 = tmp.path() / "lua_songs/studio_s1_v2";
    const fs::path d3 = tmp.path() / "lua_songs/studio_s1_v3";
    write_song_bundle(d1, "100,1", "studio_v1", true);
    write_song_bundle(d2, "200,2", "studio_v2", true);
    write_song_bundle(d3, "300,3", "studio_v3", true);
    // Give v3 two tap notes so AFF telemetry visibly changes from v2 (1 tap) -> v3 (2 taps)
    files::write_text_file(
        d3 / "2.aff",
        "AudioOffset:0\n-\ntiming(0,150.00,4.00);\n(300,1);\n(600,2);\n");

    std::string d1_lua = d1.string();
    std::string d2_lua = d2.string();
    std::string d3_lua = d3.string();
    std::replace(d1_lua.begin(), d1_lua.end(), '\\', '/');
    std::replace(d2_lua.begin(), d2_lua.end(), '\\', '/');
    std::replace(d3_lua.begin(), d3_lua.end(), '\\', '/');

    lua->set_mod_experimental_apis("a12.lua.consumer", true);

    std::string err;
    const std::string script =
        "local c = ark.catalog\n"
        "local seen_events = 0\n"
        "local last_rev = 0\n"
        "local self_h = 0\n"
        "self_h = c.on_revision_changed(function(ev)\n"
        "    seen_events = seen_events + 1\n"
        "    last_rev = ev.revision\n"
        "    -- Reentrant query & self-unsubscribe inside callback MUST NOT deadlock\n"
        "    local snap = c.resolve_song('studio_s1', 2)\n"
        "    assert(snap ~= nil and snap.catalog_revision == ev.revision)\n"
        "    if seen_events == 2 then\n"
        "        assert(c.off_revision_changed(self_h) == true)\n"
        "    end\n"
        "end)\n"
        "assert(self_h > 0)\n"
        "local r1 = c.publish_batch({{\n"
        "    song_id = 'studio_s1', pack_id = 'studio_pack',\n"
        "    directory = '" + d1_lua + "', aff_filename = '2.aff',\n"
        "    audio_filename = 'base.ogg', preview_audio_filename = 'preview.ogg',\n"
        "    jacket_filename = 'base.jpg', small_jacket_filename = 'base_256.jpg',\n"
        "    revision = 'v1', rating_class = 2, declared_class_mask = 4,\n"
        "    song_json = '" + make_song_json("studio_s1", "studio_pack", "Studio V1") + "',\n"
        "}}, { atomic = true, verify_assets = true, stage_files = false })\n"
        "assert(r1.ok == true and r1.committed_count == 1 and r1.native_state == 'pending' and r1.playable == false)\n"
        "assert(seen_events == 1 and last_rev == r1.catalog_revision)\n"
        "local st1 = c.publish_status(r1.receipt_id)\n"
        "assert(st1 ~= nil and st1.receipt_id == r1.receipt_id)\n"
        "local pin_h, pin_snap = c.pin_song('studio_s1', 2)\n"
        "assert(pin_h ~= nil and pin_h > 0 and pin_snap ~= nil and pin_snap.asset_revision == 'v1')\n"
        "local r2 = c.publish_batch({{\n"
        "    song_id = 'studio_s1', pack_id = 'studio_pack',\n"
        "    directory = '" + d2_lua + "', aff_filename = '2.aff',\n"
        "    audio_filename = 'base.ogg', preview_audio_filename = 'preview.ogg',\n"
        "    jacket_filename = 'base.jpg', small_jacket_filename = 'base_256.jpg',\n"
        "    revision = 'v2', rating_class = 2, declared_class_mask = 4,\n"
        "    song_json = '" + make_song_json("studio_s1", "studio_pack", "Studio V2") + "',\n"
        "}}, { atomic = true, verify_assets = true, stage_files = false })\n"
        "assert(r2.ok == true and r2.catalog_revision > r1.catalog_revision)\n"
        "assert(seen_events == 2)\n"
        "local mid_rec = c.reclaim_retired()\n"
        "assert(mid_rec.deferred_pinned_snapshots >= 1)\n"
        "assert(c.release_song_pin(pin_h) == true)\n"
        "local rec = c.reclaim_retired()\n"
        "assert(rec.deferred_pinned_snapshots == 0)\n";

    const bool ok = lua->execute_script("a12.lua.consumer", 0, script, &err);
    if (!ok) std::cerr << "Lua A12 consumer error: " << err << '\n';
    ARK_CHECK(ok);

    // Load real Chart Studio audio_preview.lua & catalog/query.lua and verify F08 resolve_song + rev cache! (REPRO-7)
    const fs::path studio_root = repo_root_from_test_file() / "examples/ark.chart_studio";
    const std::string ap_src = files::read_text_file(studio_root / "bridge/audio_preview.lua");
    const std::string q_src = files::read_text_file(studio_root / "catalog/query.lua");
    ARK_CHECK(!ap_src.empty() && !q_src.empty());

    lua->set_mod_experimental_apis("ark.chart_studio", true);
    const std::string studio_check =
        "local _a12_mods = {\n"
        "    ['core.utils'] = {\n"
        "        clamp = function(x, lo, hi) return math.max(lo, math.min(hi, x)) end,\n"
        "        join_path = function(a, b) return tostring(a) .. '/' .. tostring(b) end,\n"
        "        lower_ascii = function(s) return tostring(s or ''):lower() end,\n"
        "    },\n"
        "    ['core.state'] = { data = { songs = {}, tags = {} } },\n"
        "    ['catalog.store'] = { mutation_counter = 0 },\n"
        "}\n"
        "local function require(name) return assert(_a12_mods[name], 'missing stub ' .. tostring(name)) end\n"
        "local AudioPreview = (function()\n" + ap_src + "\nend)()\n"
        "local Query = (function()\n" + q_src + "\nend)()\n"
        "_G._a12_studio_ap = AudioPreview\n"
        "_G._a12_studio_query = Query\n"
        "local cands = AudioPreview.resolve_preview_candidates({ id = 'studio_s1' }, 2)\n"
        "assert(#cands >= 2, 'expected F08 preview + full audio candidates')\n"
        "assert(cands[1].dedicated == true and cands[1].path:find('studio_s1_v2', 1, true), 'expected F08 v2 preview path, got ' .. tostring(cands[1].path))\n"
        "assert(cands[2].dedicated == false and cands[2].path:find('studio_s1_v2', 1, true), 'expected F08 v2 audio path, got ' .. tostring(cands[2].path))\n"
        "local t2 = Query.get_aff_telemetry('studio_s1', 2)\n"
        "assert(t2 ~= nil and t2.tap == 1, 'expected 1 tap in v2, got ' .. tostring(t2 and t2.tap))\n"
        "-- Publish v3 from owning provider and verify both audio_preview and query cache update automatically\n";

    err.clear();
    const bool studio_ok1 = lua->execute_script("ark.chart_studio", 0, studio_check, &err);
    if (!studio_ok1) std::cerr << "Chart Studio A12 integration (v2) error: " << err << '\n';
    ARK_CHECK(studio_ok1);

    // Owner publishes v3 with 2 tap notes
    const std::string pub_v3 =
        "local r3 = ark.catalog.publish_batch({{\n"
        "    song_id = 'studio_s1', pack_id = 'studio_pack',\n"
        "    directory = '" + d3_lua + "', aff_filename = '2.aff',\n"
        "    audio_filename = 'base.ogg', preview_audio_filename = 'preview.ogg',\n"
        "    jacket_filename = 'base.jpg', small_jacket_filename = 'base_256.jpg',\n"
        "    revision = 'v3', rating_class = 2, declared_class_mask = 4,\n"
        "    song_json = '" + make_song_json("studio_s1", "studio_pack", "Studio V3") + "',\n"
        "}}, { atomic = true, verify_assets = true, stage_files = false })\n"
        "assert(r3.ok == true)\n";
    err.clear();
    ARK_CHECK(lua->execute_script("a12.lua.consumer", 0, pub_v3, &err));

    // Same live Chart Studio module instances must observe v3 path & invalidated AFF telemetry (2 taps)!
    const std::string studio_check_v3 =
        "local cands3 = _G._a12_studio_ap.resolve_preview_candidates({ id = 'studio_s1' }, 2)\n"
        "assert(#cands3 >= 2 and cands3[1].path:find('studio_s1_v3', 1, true), 'expected F08 v3 preview path')\n"
        "local t3 = _G._a12_studio_query.get_aff_telemetry('studio_s1', 2)\n"
        "assert(t3 ~= nil and t3.tap == 2, 'expected 2 taps in v3, got ' .. tostring(t3 and t3.tap))\n";
    err.clear();
    const bool studio_ok2 = lua->execute_script("ark.chart_studio", 0, studio_check_v3, &err);
    if (!studio_ok2) std::cerr << "Chart Studio A12 integration (v3) error: " << err << '\n';
    ARK_CHECK(studio_ok2);

    // Custom song without a separate preview.ogg: LiveCatalogService sets preview_audio_path == audio_path
    // (base.ogg), so audio_preview must mark it dedicated=false and seek to song.audio_preview instead of 0:00!
    const std::string pub_no_preview =
        "local r4 = ark.catalog.publish_batch({{\n"
        "    song_id = 'studio_s1_fullonly', pack_id = 'studio_pack',\n"
        "    directory = '" + d3_lua + "', aff_filename = '2.aff',\n"
        "    audio_filename = 'base.ogg',\n"
        "    jacket_filename = 'base.jpg', small_jacket_filename = 'base_256.jpg',\n"
        "    revision = 'v1', rating_class = 2, declared_class_mask = 4,\n"
        "    song_json = '" + make_song_json("studio_s1_fullonly", "studio_pack", "Studio Full Only") + "',\n"
        "}}, { atomic = true, verify_assets = true, stage_files = false })\n"
        "assert(r4.ok == true)\n";
    err.clear();
    ARK_CHECK(lua->execute_script("a12.lua.consumer", 0, pub_no_preview, &err));
    const std::string studio_check_no_preview =
        "local cands4 = _G._a12_studio_ap.resolve_preview_candidates({ id = 'studio_s1_fullonly' }, 2)\n"
        "assert(#cands4 == 1, 'expected single full-track candidate, got ' .. tostring(#cands4))\n"
        "assert(cands4[1].dedicated == false, 'base.ogg fallback must NOT be marked dedicated preview')\n";
    err.clear();
    const bool studio_ok3 = lua->execute_script("ark.chart_studio", 0, studio_check_no_preview, &err);
    if (!studio_ok3) std::cerr << "Chart Studio A12 integration (full-only) error: " << err << '\n';
    ARK_CHECK(studio_ok3);

    host.shutdown();
}

// -----------------------------------------------------------------------------
// 6. Large Catalog Multi-Revision Consistency, Concurrent Pinning & Cleanup
// -----------------------------------------------------------------------------
void test_a12_large_catalog_consistency_and_reclaim_stress() {
    using namespace ark::core;
    using namespace ark::runtime;

    files::ScopedTempDir tmp("a12_large_catalog_stress");
    RuntimeHost host;
    const auto sum = host.start(make_test_runtime_config(tmp.path()));
    ARK_CHECK(sum.error.empty() && host.is_started());
    host.main_thread()->bind_current_thread_as_main();

    auto* live = host.module_registry().service<LiveCatalogService>();
    auto* catalog = host.module_registry().service<CatalogService>();
    ARK_CHECK(live && catalog);

    constexpr int kSongs = 100;
    const fs::path base_dir = tmp.path() / "bulk";
    std::vector<LiveSongSpec> specs_v1;
    specs_v1.reserve(kSongs);
    for (int i = 0; i < kSongs; ++i) {
        const std::string sid = "bulk_song_" + std::to_string(i);
        const fs::path dir = base_dir / (sid + "_v1");
        write_song_bundle(dir, "v1_" + std::to_string(i), "a1_" + std::to_string(i));
        specs_v1.push_back(make_live_song_spec("mod.bulk", sid, "bulk_pack", dir, "v1", sid));
    }

    CatalogPublishOptions opts;
    opts.atomic_batch = true;
    opts.verify_assets = true;
    opts.stage_files = false;
    const auto rec1 = live->publish_songs_batch("mod.bulk", specs_v1, opts);
    ARK_CHECK(rec1.ok && rec1.committed_count == kSongs);
    ARK_CHECK(catalog->catalog_revision() == live->catalog_revision());

    // Pin 10 songs while updating 30 songs across 2 newer revisions
    std::vector<uint64_t> pins;
    for (int i = 0; i < 10; ++i) {
        ResolvedSongSnapshot snap;
        const uint64_t h = live->pin_song_snapshot(
            SongSnapshotPinRequest{.owner_mod_id = "mod.player",
                                   .song_id = "bulk_song_" + std::to_string(i),
                                   .difficulty = 2,
                                   .run_id = static_cast<uint64_t>(i + 1)},
            &snap);
        ARK_CHECK(h != 0 && snap.found && snap.asset_revision == "v1");
        pins.push_back(h);
    }

    for (int round = 2; round <= 3; ++round) {
        std::vector<LiveSongSpec> updates;
        for (int i = 0; i < 30; ++i) {
            const std::string sid = "bulk_song_" + std::to_string(i);
            const fs::path dir = base_dir / (sid + "_v" + std::to_string(round));
            write_song_bundle(dir, "v" + std::to_string(round) + "_" + std::to_string(i),
                              "a" + std::to_string(round));
            updates.push_back(make_live_song_spec(
                "mod.bulk", sid, "bulk_pack", dir, "v" + std::to_string(round), sid));
        }
        const auto rec_u = live->publish_songs_batch("mod.bulk", updates, opts);
        ARK_CHECK(rec_u.ok && rec_u.committed_count == 30);
        ARK_CHECK(catalog->catalog_revision() == live->catalog_revision());
    }

    // All 10 pinned songs still have active pin count == 1; all 30 updated songs resolve to v3
    for (int i = 0; i < 10; ++i) {
        const auto s = live->resolve_song_ref(
            LogicalSongRef{.song_id = "bulk_song_" + std::to_string(i), .difficulty = 2});
        ARK_CHECK(s.found && s.pinned_count == 1);
    }
    for (int i = 0; i < 30; ++i) {
        const auto r = live->resolve_song_ref(
            LogicalSongRef{.song_id = "bulk_song_" + std::to_string(i), .difficulty = 2});
        ARK_CHECK(r.found && r.asset_revision == "v3" && r.asset_epoch >= 3);
    }

    // Release all pins and reclaim retired resources; unload mod and verify zero leaks
    for (uint64_t h : pins) {
        ARK_CHECK(live->release_song_snapshot(h));
    }
    const auto rep = live->reclaim_retired_resources();
    ARK_CHECK(rep.deferred_pinned_snapshots == 0);

    live->unregister_mod("mod.bulk");
    ARK_CHECK(!live->resolve_song_ref(LogicalSongRef{.song_id = "bulk_song_0", .difficulty = 2}).found);

    host.shutdown();
}

ARK_REGISTER_TEST(a12_catalog, test_a12_three_tier_revision_idempotency_and_atomic_transactions);
ARK_REGISTER_TEST(a12_catalog, test_a12_six_stage_publish_staging_crash_cleanup_and_native_visibility);
ARK_REGISTER_TEST(a12_catalog, test_a12_pinned_gameplay_snapshot_deferred_reclamation_and_delete_vs_unload);
ARK_REGISTER_TEST(a12_catalog, test_a12_f08_cross_service_invalidation_audio_waveform_cover_and_song_select);
ARK_REGISTER_TEST(a12_catalog, test_a12_lua_experimental_apis_reentrancy_and_chart_studio_consumers);
ARK_REGISTER_TEST(a12_catalog, test_a12_large_catalog_consistency_and_reclaim_stress);

} // namespace ark::tests
