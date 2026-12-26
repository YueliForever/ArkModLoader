/* Independent C11 consumer. Only public SDK headers may be included here. */
#include "ark_audio_api.h"
#include "ark_geometry_api.h"
#include "ark_host_json_api.h"
#include "ark_live_catalog_api.h"
#include "ark_platform_bridge_api.h"
#include "ark_replay_api.h"
#include "ark_runtime_services_api.h"
#include "ark_timing_api.h"
#include "ark_scene_api.h"
#include "ark_song_select_api.h"

#include <math.h>
#include <string.h>

_Static_assert(sizeof(void*) != 8 || sizeof(ArkHostAPI) == 152, "bootstrap layout changed");
_Static_assert(sizeof(void*) != 8 || sizeof(ArkAudioAPI) == 168, "ArkAudioAPI layout changed");
_Static_assert(sizeof(void*) != 8 || sizeof(ArkTimingAPI) == 104, "ArkTimingAPI layout changed");
_Static_assert(sizeof(void*) != 8 || sizeof(ArkLiveCatalogAPI) == 232, "ArkLiveCatalogAPI layout changed");
_Static_assert(sizeof(void*) != 8 || sizeof(ArkLiveSongSpec) == 88, "ArkLiveSongSpec layout changed");

bool ark_test_c_integer(const ArkHostAPI* host, const char* bytes, size_t len, int64_t* value) {
    ArkModApiExport exp = {0};
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) || !host->import_mod_api ||
        !host->import_mod_api(ARK_HOST_JSON_API_MOD_ID, ARK_HOST_JSON_API_NAME, ARK_HOST_JSON_API_VERSION, &exp) ||
        !exp.api_table || exp.struct_size < sizeof(ArkHostJsonAPI)) return false;
    const ArkHostJsonAPI* json = (const ArkHostJsonAPI*)exp.api_table;
    if (json->api_version != exp.api_version || json->api_version != ARK_HOST_JSON_API_VERSION ||
        json->struct_size > exp.struct_size || !ARK_API_HAS_FIELD(json, ArkHostJsonAPI, as_i64) ||
        !json->parse || !json->destroy || !json->root || !json->as_i64) return false;
    ArkJsonDoc* doc = json->parse(bytes, len, NULL, 0);
    if (!doc) return false;
    const bool ok = json->as_i64(doc, json->root(doc), value);
    json->destroy(doc);
    return ok;
}

bool ark_test_c_replay_ready(const ArkHostAPI* host) {
    ArkModApiExport exp = {0};
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) || !host->import_mod_api ||
        !host->import_mod_api(ARK_REPLAY_API_MOD_ID, ARK_REPLAY_API_NAME, ARK_REPLAY_API_VERSION, &exp) ||
        !exp.api_table || exp.struct_size < offsetof(ArkReplayAPI, set_auto_record)) return false;
    const ArkReplayAPI* api = (const ArkReplayAPI*)exp.api_table;
    return api->api_version == exp.api_version && api->api_version == ARK_REPLAY_API_VERSION &&
           api->struct_size <= exp.struct_size && ARK_API_HAS_FIELD(api, ArkReplayAPI, is_ready) &&
           api->is_ready && api->is_ready();
}

static bool c_audio_resolver_stub(const char* orig_path, size_t orig_len,
                                  char* out_path, size_t out_cap,
                                  size_t* out_len, void* ud) {
    (void)orig_len;
    (void)ud;
    if (!orig_path || !out_path || out_cap < 16u) return false;
    const char* repl = "/c11_consumer/sfx.ogg";
    const size_t n = strlen(repl);
    if (n + 1u > out_cap) return false;
    memcpy(out_path, repl, n + 1u);
    if (out_len) *out_len = n;
    return true;
}

static void c_audio_state_cb(const ArkAudioStateEvent* ev, void* ud) {
    if (ev && ud) {
        int* count = (int*)ud;
        (*count)++;
    }
}

bool ark_test_c_audio_and_timing_contract(const ArkHostAPI* host,
                                          const ArkModContext* owner_ctx,
                                          const ArkModContext* rival_ctx,
                                          int* out_stage) {
    ArkModApiExport a_exp = {0};
    ArkModApiExport t_exp = {0};
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) || !host->import_mod_api) {
        if (out_stage) *out_stage = 1;
        return false;
    }
    if (!host->import_mod_api(ARK_AUDIO_API_MOD_ID, ARK_AUDIO_API_NAME, ARK_AUDIO_API_VERSION, &a_exp) ||
        !a_exp.api_table || a_exp.struct_size < sizeof(ArkAudioAPI)) {
        if (out_stage) *out_stage = 2;
        return false;
    }
    if (!host->import_mod_api(ARK_TIMING_API_MOD_ID, ARK_TIMING_API_NAME, ARK_TIMING_API_VERSION, &t_exp) ||
        !t_exp.api_table || t_exp.struct_size < sizeof(ArkTimingAPI)) {
        if (out_stage) *out_stage = 3;
        return false;
    }

    const ArkAudioAPI* audio = (const ArkAudioAPI*)a_exp.api_table;
    const ArkTimingAPI* timing = (const ArkTimingAPI*)t_exp.api_table;
    if (audio->api_version != a_exp.api_version || audio->struct_size > a_exp.struct_size ||
        !ARK_API_HAS_FIELD(audio, ArkAudioAPI, unsubscribe_audio_state) ||
        !ARK_API_HAS_FIELD(audio, ArkAudioAPI, get_bgm_dsp_time_ms)) {
        if (out_stage) *out_stage = 4;
        return false;
    }
    if (timing->api_version != t_exp.api_version || timing->struct_size > t_exp.struct_size ||
        !ARK_API_HAS_FIELD(timing, ArkTimingAPI, seek)) {
        if (out_stage) *out_stage = 5;
        return false;
    }

    /* Read-only queries */
    ArkAudioStatus ast = {0};
    ast.struct_size = (uint32_t)sizeof(ast);
    if (audio->get_status(owner_ctx, &ast) != ARK_AUDIO_OK) {
        if (out_stage) *out_stage = 6;
        return false;
    }
    ArkAudioRateStatus rst = {0};
    rst.struct_size = (uint32_t)sizeof(rst);
    if (audio->get_rate_status(owner_ctx, &rst) != ARK_AUDIO_OK) {
        if (out_stage) *out_stage = 7;
        return false;
    }
    ArkTimelineStatus tst = {0};
    tst.struct_size = (uint32_t)sizeof(tst);
    if (timing->get_timeline_status(owner_ctx, &tst) != ARK_TIMING_OK) {
        if (out_stage) *out_stage = 8;
        return false;
    }
    ArkTimingClockSample cs = {0};
    cs.struct_size = (uint32_t)sizeof(cs);
    if (timing->get_clock_sample(owner_ctx, &cs) != ARK_TIMING_OK) {
        if (out_stage) *out_stage = 9;
        return false;
    }

    /* Audio BGM control, conflict rejection, resolver & state subscription */
    if (audio->acquire_bgm_control(owner_ctx, 0u) != ARK_AUDIO_OK) {
        if (out_stage) *out_stage = 10;
        return false;
    }
    if (audio->acquire_bgm_control(rival_ctx, 0u) != ARK_AUDIO_ERR_CONFLICT) {
        if (out_stage) *out_stage = 11;
        return false;
    }
    uint64_t res_h = 0u;
    if (audio->register_sfx_resolver(owner_ctx, c_audio_resolver_stub, NULL, 10, &res_h) != ARK_AUDIO_OK || res_h == 0u) {
        if (out_stage) *out_stage = 12;
        return false;
    }
    int sub_hits = 0;
    uint64_t sub_h = 0u;
    if (audio->subscribe_audio_state(owner_ctx, c_audio_state_cb, &sub_hits, &sub_h) != ARK_AUDIO_OK || sub_h == 0u) {
        if (out_stage) *out_stage = 13;
        return false;
    }
    if (audio->unsubscribe_audio_state(owner_ctx, sub_h) != ARK_AUDIO_OK ||
        audio->unregister_sfx_resolver(owner_ctx, res_h) != ARK_AUDIO_OK ||
        audio->release_bgm_control(owner_ctx) != ARK_AUDIO_OK) {
        if (out_stage) *out_stage = 14;
        return false;
    }

    /* Timing control, playback plan apply, rival conflict, status query, recover & release */
    ArkTimingControlReceipt ctrl = {0};
    ctrl.struct_size = (uint32_t)sizeof(ctrl);
    if (timing->acquire_control(owner_ctx, 0u, &ctrl) != ARK_TIMING_OK || ctrl.lease_id == 0u) {
        if (out_stage) *out_stage = 15;
        return false;
    }
    ArkTimingControlReceipt rival_ctrl = {0};
    rival_ctrl.struct_size = (uint32_t)sizeof(rival_ctrl);
    if (timing->acquire_control(rival_ctx, 0u, &rival_ctrl) != ARK_TIMING_ERR_CONFLICT) {
        if (out_stage) *out_stage = 16;
        return false;
    }

    ArkPlaybackPlanSpec plan = {0};
    plan.struct_size = (uint32_t)sizeof(plan);
    plan.rate_op = ARK_TIMING_FIELD_SET;
    plan.rate_value = 0.80f;
    plan.preserve_scroll_op = ARK_TIMING_FIELD_SET;
    plan.preserve_scroll_value = 1u;
    plan.range_op = ARK_TIMING_FIELD_SET;
    plan.range_a_ms = 1000;
    plan.range_b_ms = 5000;
    plan.action = ARK_PLAYBACK_ACTION_APPLY_ONLY;

    ArkPlaybackPlanReceipt rec = {0};
    rec.struct_size = (uint32_t)sizeof(rec);
    if (timing->apply_playback_plan(owner_ctx, &plan, &rec) != ARK_TIMING_OK ||
        rec.ok == 0u || rec.state != ARK_PLAYBACK_PLAN_ACTIVE || rec.plan_id == 0u ||
        fabsf(rec.applied_rate - 0.80f) > 1e-4f) {
        if (out_stage) *out_stage = 17;
        return false;
    }

    ArkPlaybackPlanReceipt rival_rec = {0};
    rival_rec.struct_size = (uint32_t)sizeof(rival_rec);
    if (timing->apply_playback_plan(rival_ctx, &plan, &rival_rec) != ARK_TIMING_ERR_CONFLICT) {
        if (out_stage) *out_stage = 18;
        return false;
    }

    ArkPlaybackPlanReceipt status = {0};
    status.struct_size = (uint32_t)sizeof(status);
    if (timing->get_playback_plan_status(owner_ctx, rec.plan_id, &status) != ARK_TIMING_OK ||
        status.plan_id != rec.plan_id || status.state != ARK_PLAYBACK_PLAN_ACTIVE) {
        if (out_stage) *out_stage = 19;
        return false;
    }

    ArkPlaybackPlanReceipt recovered = {0};
    recovered.struct_size = (uint32_t)sizeof(recovered);
    if (timing->recover_playback(owner_ctx, 0u, &recovered) != ARK_TIMING_OK || recovered.ok == 0u) {
        if (out_stage) *out_stage = 20;
        return false;
    }

    if (timing->release_control(owner_ctx, ctrl.lease_id) != ARK_TIMING_OK) {
        if (out_stage) *out_stage = 21;
        return false;
    }

    if (out_stage) *out_stage = 0;
    return true;
}

static void c_catalog_rev_cb(const ArkCatalogRevisionEvent* ev, void* ud) {
    if (ev && ud) {
        int* count = (int*)ud;
        (*count)++;
    }
}

bool ark_test_c_live_catalog_contract(const ArkHostAPI* host,
                                      const char* owner_mod_id,
                                      const char* song_id,
                                      const char* pack_id,
                                      const char* song_dir,
                                      int* out_stage) {
    ArkModApiExport exp = {0};
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) || !host->import_mod_api ||
        !host->import_mod_api(ARK_LIVE_CATALOG_API_MOD_ID, ARK_LIVE_CATALOG_API_NAME,
                              ARK_LIVE_CATALOG_API_VERSION, &exp) ||
        !exp.api_table || exp.struct_size < sizeof(ArkLiveCatalogAPI)) {
        if (out_stage) *out_stage = 1;
        return false;
    }
    const ArkLiveCatalogAPI* cat = (const ArkLiveCatalogAPI*)exp.api_table;
    if (cat->api_version != exp.api_version || cat->struct_size > exp.struct_size ||
        !ARK_API_HAS_FIELD(cat, ArkLiveCatalogAPI, reclaim_retired_resources) ||
        !cat->get_catalog_revision || !cat->resolve_song_ref || !cat->publish_songs_batch_v2 ||
        !cat->get_publish_receipt || !cat->subscribe_catalog_changed ||
        !cat->unsubscribe_catalog_changed || !cat->pin_song_snapshot ||
        !cat->release_song_snapshot || !cat->reclaim_retired_resources) {
        if (out_stage) *out_stage = 2;
        return false;
    }

    int sub_hits = 0;
    const uint64_t sub_h = cat->subscribe_catalog_changed(owner_mod_id, c_catalog_rev_cb, &sub_hits);
    if (sub_h == 0u) {
        if (out_stage) *out_stage = 3;
        return false;
    }

    const uint64_t rev_before = cat->get_catalog_revision();

    ArkLiveSongSpec base = {0};
    base.song_id = song_id;
    base.pack_id = pack_id;
    base.song_json = "{\"id\":\"c11_song\",\"title_localized\":{\"en\":\"C11 Song\"},\"artist\":\"A12\",\"bpm\":\"150\",\"bpm_base\":150,\"set\":\"c11_pack\",\"side\":0,\"audioPreview\":0,\"audioPreviewEnd\":1000,\"difficulties\":[{\"ratingClass\":2,\"chartDesigner\":\"D\",\"jacketDesigner\":\"J\",\"rating\":8}]}";
    base.directory = song_dir;
    base.aff_filename = "2.aff";
    base.audio_filename = "base.ogg";
    base.jacket_filename = "base.jpg";
    base.revision = "rev1";
    base.rating_class = 2;
    base.declared_class_mask = (1u << 2);

    ArkLiveSongSpecV2 spec2 = {0};
    spec2.struct_size = (uint32_t)sizeof(spec2);
    spec2.base = &base;
    spec2.keep_local_scores = 1;

    ArkCatalogPublishBatchRequest req = {0};
    req.struct_size = (uint32_t)sizeof(req);
    req.flags = ARK_CATALOG_PUBLISH_FLAG_ATOMIC | ARK_CATALOG_PUBLISH_FLAG_VERIFY_ASSETS;
    req.expected_catalog_revision = rev_before;
    req.owner_mod_id = owner_mod_id;
    req.specs = &spec2;
    req.spec_count = 1u;

    ArkCatalogPublishReceipt rec = {0};
    rec.struct_size = (uint32_t)sizeof(rec);
    const int32_t pub_rc = cat->publish_songs_batch_v2(&req, &rec);
    if ((pub_rc != ARK_CATALOG_OK && pub_rc != ARK_CATALOG_PENDING) || rec.ok == 0 ||
        rec.receipt_id == 0u || rec.committed_count != 1u || rec.catalog_revision <= rev_before) {
        cat->unsubscribe_catalog_changed(sub_h);
        if (out_stage) *out_stage = 4;
        return false;
    }

    ArkCatalogPublishReceipt queried = {0};
    queried.struct_size = (uint32_t)sizeof(queried);
    if (cat->get_publish_receipt(rec.receipt_id, &queried) != ARK_CATALOG_OK ||
        queried.receipt_id != rec.receipt_id || queried.catalog_revision != rec.catalog_revision) {
        cat->unsubscribe_catalog_changed(sub_h);
        if (out_stage) *out_stage = 5;
        return false;
    }

    ArkSongRef ref = {0};
    ref.struct_size = (uint32_t)sizeof(ref);
    ref.difficulty = 2;
    if (strlen(song_id) >= sizeof(ref.song_id)) return false;
    memcpy(ref.song_id, song_id, strlen(song_id) + 1);
    ArkResolvedSong resolved = {0};
    resolved.struct_size = (uint32_t)sizeof(resolved);
    if (cat->resolve_song_ref(&ref, &resolved) != ARK_CATALOG_OK || resolved.found == 0 ||
        resolved.origin != ARK_CATALOG_ORIGIN_CUSTOM || strcmp(resolved.asset_revision, "rev1") != 0) {
        cat->unsubscribe_catalog_changed(sub_h);
        if (out_stage) *out_stage = 6;
        return false;
    }

    ArkSongPinRequest pin_req = {0};
    pin_req.struct_size = (uint32_t)sizeof(pin_req);
    pin_req.difficulty = 2;
    if (strlen(owner_mod_id) >= sizeof(pin_req.owner_mod_id)) return false;
    memcpy(pin_req.owner_mod_id, owner_mod_id, strlen(owner_mod_id) + 1);
    if (strlen(song_id) >= sizeof(pin_req.song_id)) return false;
    memcpy(pin_req.song_id, song_id, strlen(song_id) + 1);
    uint64_t pin_h = 0u;
    ArkResolvedSong pinned = {0};
    pinned.struct_size = (uint32_t)sizeof(pinned);
    if (cat->pin_song_snapshot(&pin_req, &pin_h, &pinned) != ARK_CATALOG_OK || pin_h == 0u || pinned.found == 0) {
        cat->unsubscribe_catalog_changed(sub_h);
        if (out_stage) *out_stage = 7;
        return false;
    }
    if (cat->release_song_snapshot(pin_h) != ARK_CATALOG_OK) {
        cat->unsubscribe_catalog_changed(sub_h);
        if (out_stage) *out_stage = 8;
        return false;
    }

    ArkCatalogReclaimReport rep = {0};
    rep.struct_size = (uint32_t)sizeof(rep);
    if (cat->reclaim_retired_resources(&rep) != ARK_CATALOG_OK) {
        cat->unsubscribe_catalog_changed(sub_h);
        if (out_stage) *out_stage = 9;
        return false;
    }

    if (cat->unsubscribe_catalog_changed(sub_h) != ARK_CATALOG_OK || sub_hits < 1) {
        if (out_stage) *out_stage = 10;
        return false;
    }
    if (out_stage) *out_stage = 0;
    return true;
}

bool ark_test_c_short_table_safety(const ArkHostAPI* host) {
    ArkModApiExport exp = {0};
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) || !host->import_mod_api) return false;
    /* Absent or truncated table must be rejected gracefully without dereferencing past struct_size. */
    if (host->import_mod_api(ARK_AUDIO_API_MOD_ID, ARK_AUDIO_API_NAME, ARK_AUDIO_API_VERSION, &exp)) {
        const ArkAudioAPI* audio = (const ArkAudioAPI*)exp.api_table;
        if (!audio || exp.struct_size < sizeof(ArkAudioAPI) ||
            !ARK_API_HAS_FIELD(audio, ArkAudioAPI, unsubscribe_audio_state)) {
            return true;
        }
        return false;
    }
    return true;
}

_Static_assert(sizeof(void*) != 8 || sizeof(ArkSceneAPI) == 104, "scene ABI");
_Static_assert(sizeof(void*) != 8 || sizeof(ArkSongSelectAPI) == 152, "song select ABI");

static void observe_scene(const ArkSceneSnapshot* value, void* user) {
    if (value && user) ++*(int*)user;
}
static void observe_selection(const ArkSongSelection* value, void* user) {
    if (value && user) ++*(int*)user;
}

int ark_test_c_scene_selection(const ArkHostAPI* host, const ArkModContext* ctx,
                               const ArkModContext* rival, const ArkModContext* denied) {
    ArkModApiExport exp = {0};
    if (!host->import_mod_api("ark", "scene", ARK_SCENE_API_VERSION, &exp) ||
        exp.struct_size < sizeof(ArkSceneAPI)) return 1;
    const ArkSceneAPI* scene = (const ArkSceneAPI*)exp.api_table;
    if (!host->import_mod_api("ark", "song_select", ARK_SONG_SELECT_API_VERSION, &exp) ||
        exp.struct_size < sizeof(ArkSongSelectAPI)) return 2;
    const ArkSongSelectAPI* songs = (const ArkSongSelectAPI*)exp.api_table;
    ArkSceneSnapshot snapshot = {0};
    bool ready = false, interactive = false;
    uint64_t generation = 0, token = 0;
    if (scene->get_current_scene(ctx, &snapshot) != ARK_SCENE_INVALID_ARGUMENT) return 3;
    snapshot.struct_size = sizeof(snapshot);
    if (scene->get_current_scene(ctx, &snapshot) || !snapshot.ready || snapshot.interactive ||
        scene->is_scene_ready(ctx, &ready) || !ready || scene->is_scene_interactive(ctx, &interactive) ||
        interactive || scene->get_scene_generation(ctx, snapshot.main_root, &generation) ||
        generation != snapshot.generation) return 4;
    if (scene->subscribe_transition_begin(ctx, observe_scene, NULL, &token) || !token ||
        !scene->unsubscribe(rival, token) || scene->unsubscribe(ctx, token) ||
        scene->subscribe_transition_end(ctx, observe_scene, NULL, &token) || scene->unsubscribe(ctx, token) ||
        scene->subscribe_interactivity_changed(ctx, observe_scene, NULL, &token) || scene->unsubscribe(ctx, token) ||
        scene->subscribe_mount_lost(ctx, observe_scene, NULL, &token) || scene->unsubscribe(ctx, token)) return 5;
    ArkSceneMount mount = {0};
    mount.struct_size = sizeof(mount);
    if (scene->resolve_mount(ctx, "pause", &mount) != ARK_SCENE_UNSUPPORTED ||
        scene->resolve_mount(denied, "home", &mount) != ARK_SCENE_DENIED) return 6;
    ArkSongSelection selection = {0};
    selection.struct_size = sizeof(selection);
    if (songs->get_selection(ctx, &selection) || !selection.catalog_loaded ||
        songs->select_pack(denied, "base") != ARK_SONG_SELECT_DENIED ||
        songs->select_pack(ctx, NULL) != ARK_SONG_SELECT_INVALID_ARGUMENT ||
        songs->select_pack(ctx, "") != ARK_SONG_SELECT_INVALID_ARGUMENT ||
        songs->select_song(ctx, "missing", 2, false) != ARK_SONG_SELECT_INVALID_ARGUMENT ||
        songs->set_difficulty(ctx, 12) != ARK_SONG_SELECT_INVALID_ARGUMENT) return 7;
    int events = 0;
    if (songs->subscribe_selection_changed(ctx, observe_selection, &events, &token) ||
        songs->select_pack(ctx, "base") || events != 1 ||
        !songs->unsubscribe_selection_changed(rival, token) || songs->unsubscribe_selection_changed(ctx, token)) return 8;

    ArkSelectionPage page = {0};
    ArkPackRow pack = {0};
    ArkSongRow song = {0};
    pack.struct_size = sizeof(pack);
    song.struct_size = sizeof(song);
    page.struct_size = sizeof(page);
    page.capacity = 1;
    if (songs->get_visible_packs(ctx, &page, &pack) || page.count != 1 || !page.revision) return 9;
    page.cursor = 0;
    if (songs->get_visible_songs(ctx, &page, &song) || page.count != 1 || page.total != 2 || page.cursor != 1) return 10;
    ArkSongSelectFilter filter = {0};
    filter.struct_size = sizeof(filter);
    filter.side = -1;
    filter.difficulty = -1;
    filter.max_rating = 15;
    memcpy(filter.query, "Fairy", 6);
    if (songs->set_filter(ctx, &filter) || songs->clear_filter(rival) != ARK_SONG_SELECT_BUSY ||
        songs->get_filter(ctx, &filter) || strcmp(filter.query, "Fairy") ||
        songs->get_visible_songs(ctx, &page, &song) != ARK_SONG_SELECT_STALE_REVISION ||
        songs->get_visible_packs(ctx, &page, &pack) != ARK_SONG_SELECT_STALE_REVISION) return 11;
    page.revision = page.cursor = 0;
    if (songs->get_visible_songs(ctx, &page, &song) || page.total != 1 || strcmp(song.song_id, "fairytale") ||
        songs->clear_filter(ctx)) return 12;
    ArkSongSelectSort sort = {0};
    sort.struct_size = sizeof(sort);
    sort.key = ARK_SONG_SELECT_TITLE;
    if (songs->set_sort(ctx, &sort) || songs->set_sort(rival, &sort) != ARK_SONG_SELECT_BUSY ||
        songs->get_sort(ctx, &sort) || sort.key != ARK_SONG_SELECT_TITLE || songs->clear_sort(ctx)) return 13;
    ArkSongLaunchSpec input = {0};
    input.struct_size = sizeof(input);
    input.song_id = "fairytale";
    input.difficulty = 2;
    input.expected_scene_generation = generation;
    ArkSongLaunchStatus status = {0};
    status.struct_size = sizeof(status);
    uint64_t id = 0, other = 0;
    if (songs->request_launch(denied, &input, &id) != ARK_SONG_SELECT_DENIED ||
        songs->request_launch(ctx, &input, &id) || !id ||
        songs->get_last_launch_id(ctx, &other) || other != id ||
        songs->get_launch_status(ctx, id, &status) || status.phase != ARK_SONG_SELECT_PREPARING ||
        songs->get_launch_status(rival, id, &status) != ARK_SONG_SELECT_NOT_FOUND ||
        songs->request_launch(rival, &input, &other) != ARK_SONG_SELECT_BUSY ||
        !songs->cancel_launch(rival, id) || songs->cancel_launch(ctx, id) ||
        songs->get_launch_status(ctx, id, &status) || status.phase != ARK_SONG_SELECT_CANCELLED) return 14;
    return 0;
}

_Static_assert(sizeof(void*) != 8 || sizeof(ArkFrameGeometry) == 304, "frame geometry ABI");
_Static_assert(sizeof(void*) != 8 || sizeof(ArkGeometryAPI) == 176, "geometry v1.1 ABI");
_Static_assert(sizeof(void*) != 8 || sizeof(ArkPlatformCapabilities) == 56, "platform caps ABI");
_Static_assert(sizeof(void*) != 8 || sizeof(ArkPlatformBridgeAPI) == 232, "platform bridge v1.7 ABI");

static void observe_viewport(const ArkFrameGeometry* snap, uint64_t prev_gen, void* user) {
    if (snap && user) {
        int* hits = (int*)user;
        (*hits) += (snap->viewport_generation > prev_gen || prev_gen == 0) ? 1 : 0;
    }
}

int ark_test_c_a14_geometry_and_platform(const ArkHostAPI* host,
                                         const ArkModContext* ctx,
                                         const ArkModContext* rival) {
    ArkModApiExport g_exp = {0};
    if (!host->import_mod_api(ARK_GEOMETRY_API_MOD_ID, ARK_GEOMETRY_API_NAME,
                              ARK_GEOMETRY_API_VERSION, &g_exp) ||
        !g_exp.api_table || g_exp.struct_size < sizeof(ArkGeometryAPI)) return 1;
    const ArkGeometryAPI* geom = (const ArkGeometryAPI*)g_exp.api_table;
    if (geom->api_version != g_exp.api_version ||
        !ARK_API_HAS_FIELD(geom, ArkGeometryAPI, unsubscribe_viewport_changed) ||
        !geom->get_frame_geometry || !geom->project_batch || !geom->unproject_batch ||
        !geom->subscribe_viewport_changed || !geom->unsubscribe_viewport_changed) return 2;

    ArkFrameGeometry fg = {0};
    if (geom->get_frame_geometry(ctx, &fg) != ARK_GEOMETRY_INVALID_ARGUMENT) return 3;
    fg.struct_size = (uint32_t)sizeof(fg);
    if (geom->get_frame_geometry(ctx, &fg) != ARK_GEOMETRY_OK) return 4;
    if (fg.handedness != ARK_HANDEDNESS_RIGHT ||
        fg.matrix_order != ARK_MATRIX_COLUMN_MAJOR ||
        fg.clip_space != ARK_CLIP_SPACE_OPENGL_NEG1_TO_1 ||
        fg.transform_direction != ARK_TRANSFORM_WORLD_TO_CLIP ||
        fg.viewport.width <= 0.0f || fg.viewport.height <= 0.0f || fg.pixel_ratio <= 0.0f) return 5;

    const ArkVec3 world_pts[2] = { { 0.0f, 0.0f, 0.0f }, { 2.0f, 1.0f, -2.0f } };
    ArkProjectedPoint proj[2] = {0};
    size_t written = 0;
    if (geom->project_batch(ctx, fg.scene_generation + 999u, world_pts, 2u, proj, &written) !=
        ARK_GEOMETRY_STALE_GENERATION) return 6;
    if (geom->project_batch(ctx, fg.scene_generation, world_pts, 2u, proj, &written) != ARK_GEOMETRY_OK ||
        written != 2u || proj[0].visible == 0u || proj[1].visible == 0u) return 7;

    ArkScreenPoint scr[2] = { { proj[0].x, proj[0].y }, { proj[1].x, proj[1].y } };
    ArkWorldRay rays[2] = {0};
    written = 0;
    if (geom->unproject_batch(ctx, fg.scene_generation, scr, 2u, rays, &written) != ARK_GEOMETRY_OK ||
        written != 2u) return 8;
    for (size_t i = 0; i < 2u; ++i) {
        if (fabsf(rays[i].direction.z) < 1e-5f) return 9;
        const float t = (world_pts[i].z - rays[i].origin.z) / rays[i].direction.z;
        const float rx = rays[i].origin.x + rays[i].direction.x * t;
        const float ry = rays[i].origin.y + rays[i].direction.y * t;
        if (fabsf(rx - world_pts[i].x) > 1e-3f || fabsf(ry - world_pts[i].y) > 1e-3f) return 10;
    }

    int vp_hits = 0;
    uint64_t tok = 0;
    if (geom->subscribe_viewport_changed(ctx, observe_viewport, &vp_hits, &tok) != ARK_GEOMETRY_OK || tok == 0u) return 11;
    if (geom->unsubscribe_viewport_changed(rival, tok) != ARK_GEOMETRY_NOT_FOUND) return 12;
    if (geom->unsubscribe_viewport_changed(ctx, tok) != ARK_GEOMETRY_OK) return 13;
    if (geom->unsubscribe_viewport_changed(ctx, tok) != ARK_GEOMETRY_NOT_FOUND) return 14;

    ArkModApiExport p_exp = {0};
    if (!host->import_mod_api(ARK_PLATFORM_BRIDGE_API_MOD_ID, ARK_PLATFORM_BRIDGE_API_NAME,
                              ARK_PLATFORM_BRIDGE_API_VERSION, &p_exp) ||
        !p_exp.api_table || p_exp.struct_size < sizeof(ArkPlatformBridgeAPI)) return 15;
    const ArkPlatformBridgeAPI* plat = (const ArkPlatformBridgeAPI*)p_exp.api_table;
    if (!ARK_API_HAS_FIELD(plat, ArkPlatformBridgeAPI, get_capabilities) || !plat->get_capabilities) return 16;

    ArkPlatformCapabilities caps = {0};
    if (plat->get_capabilities(&caps) != 0) return 17;
    caps.struct_size = (uint32_t)sizeof(caps);
    if (plat->get_capabilities(&caps) == 0 || caps.platform[0] == '\0') return 18;
    const uint32_t combined = caps.file_storage_mask | caps.system_ui_mask |
                              caps.lifecycle_input_mask | caps.background_task_mask;
    if (caps.supported_mask != combined) return 19;
    if ((caps.supported_mask & ARK_PLATFORM_CAP_TOAST) == 0u && plat->show_toast("a14", 0) != 0) return 20;

    return 0;
}

_Static_assert(sizeof(void*) != 8 || sizeof(ArkRuntimeServicesAPI) == 552, "runtime services v1.12 ABI");

int ark_test_c_a15_diagnostics_snapshot(const ArkHostAPI* host,
                                        bool shareable_redacted,
                                        char* out_buf,
                                        size_t out_cap,
                                        size_t* out_len) {
    ArkModApiExport exp = {0};
    if (!host || !ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) || !host->import_mod_api) return 1;
    if (!host->import_mod_api(ARK_RUNTIME_SERVICES_API_MOD_ID, ARK_RUNTIME_SERVICES_API_NAME,
                              ARK_RUNTIME_SERVICES_API_VERSION, &exp) ||
        !exp.api_table || exp.struct_size < sizeof(ArkRuntimeServicesAPI)) return 2;
    const ArkRuntimeServicesAPI* svc = (const ArkRuntimeServicesAPI*)exp.api_table;
    if (svc->api_version != exp.api_version || svc->struct_size > exp.struct_size ||
        !ARK_API_HAS_FIELD(svc, ArkRuntimeServicesAPI, diagnostics_get_snapshot_json) ||
        !svc->diagnostics_get_snapshot_json) return 3;

    /* Small buffer must truncate cleanly and never overflow. */
    char tiny[32];
    memset(tiny, 0x5A, sizeof(tiny));
    size_t tiny_len = 0;
    if (svc->diagnostics_get_snapshot_json(shareable_redacted, tiny, sizeof(tiny), &tiny_len) ||
        tiny_len < sizeof(tiny) || tiny[sizeof(tiny) - 1] != '\0') return 4;

    /* Full snapshot must be non-empty, valid JSON object, and NUL-terminated within capacity. */
    if (!out_buf || out_cap < 128u) return 5;
    size_t n = 0;
    if (!svc->diagnostics_get_snapshot_json(shareable_redacted, out_buf, out_cap, &n)) return 6;
    if (n == 0u || n >= out_cap || out_buf[n] != '\0' || out_buf[0] != '{' || out_buf[n - 1u] != '}') return 6;
    if (out_len) *out_len = n;
    return 0;
}
