/* Independent C11 consumer. Only public SDK headers may be included here. */
#include "ark_audio_api.h"
#include "ark_host_json_api.h"
#include "ark_replay_api.h"
#include "ark_timing_api.h"

#include <math.h>
#include <string.h>

_Static_assert(sizeof(void*) != 8 || sizeof(ArkHostAPI) == 152, "bootstrap layout changed");
_Static_assert(sizeof(void*) != 8 || sizeof(ArkAudioAPI) == 136, "ArkAudioAPI layout changed");
_Static_assert(sizeof(void*) != 8 || sizeof(ArkTimingAPI) == 104, "ArkTimingAPI layout changed");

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
        !ARK_API_HAS_FIELD(audio, ArkAudioAPI, unsubscribe_audio_state)) {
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
