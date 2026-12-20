#ifndef ARK_TIMING_API_H
#define ARK_TIMING_API_H

/* AUTO-GENERATED from sdk/idl/timing.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Independent Timing & Playback Control ModBus service (`"ark"`, `"timing"`),
 * exported directly by the `timing` kernel module.
 * Discovered via `host->import_mod_api("ark", "timing", ARK_TIMING_API_VERSION, &exp)`.
 * Provides read-only clock snapshots, timeline status, timing policy controls,
 * fixed-order control leases, single-commit recoverable playback plans, restart
 * requests, and structured seek operations with pre-write isolation protection.
 */

#define ARK_TIMING_API_MOD_ID "ark"
#define ARK_TIMING_API_NAME "timing"
#define ARK_TIMING_API_VERSION 0x00010000u
#define ARK_TIMING_CTRL_FLAG_WITH_AUDIO 0x0001u
#define ARK_TIMING_POLICY_MASK_SCALE_DEVICE_OFFSET 0x0001u
#define ARK_TIMING_POLICY_MASK_SMOOTH_AUDIO_SYNC 0x0002u
#define ARK_TIMING_POLICY_MASK_SAMPLE_INTERVAL_MS 0x0004u
#define ARK_TIMING_POLICY_MASK_DEADBAND_MS 0x0008u
#define ARK_TIMING_POLICY_MASK_MAX_STEP_MS 0x0010u
#define ARK_TIMING_POLICY_MASK_HARD_SYNC_MS 0x0020u
#define ARK_TIMING_POLICY_MASK_REJECT_DRIFT_MS 0x0040u
#define ARK_TIMING_POLICY_MASK_SAMPLE_AT_UNITY 0x0080u
#define ARK_PLAYBACK_PLAN_FLAG_ALLOW_DEGRADE 0x0001u
#define ARK_PLAYBACK_PLAN_FLAG_PAUSE_AFTER 0x0002u
#define ARK_PLAYBACK_PLAN_FLAG_KEEP_COMBO 0x0004u
#define ARK_PLAYBACK_PLAN_FLAG_SUPPRESS_UNTIL_START 0x0008u
#define ARK_PLAYBACK_PLAN_FLAG_FREEZE_ENWIDEN 0x0010u
#define ARK_PLAYBACK_PLAN_FLAG_WITH_AUDIO 0x0020u
#define ARK_PLAYBACK_RECOVER_FLAG_FORCE_CLEAR 0x0001u

typedef enum ArkTimingStatusCode {
    ARK_TIMING_OK = 0,
    ARK_TIMING_DEGRADED = 1,
    ARK_TIMING_PENDING = 2,
    ARK_TIMING_ERR_INVALID_ARG = -1,
    ARK_TIMING_ERR_UNAUTHORIZED = -2,
    ARK_TIMING_ERR_PERMISSION_DENIED = -3,
    ARK_TIMING_ERR_UNAVAILABLE = -4,
    ARK_TIMING_ERR_NOT_OFFLINE = -5,
    ARK_TIMING_ERR_CONFLICT = -6,
    ARK_TIMING_ERR_STALE_GENERATION = -7,
    ARK_TIMING_ERR_NOT_FOUND = -8,
    ARK_TIMING_ERR_FAILED = -9,
    ARK_TIMING_ERR_CANCELLED = -10,
    ARK_TIMING_ERR_TIMED_OUT = -11,
    ARK_TIMING_ERR_UNCONFIRMED = -12,
    ARK_TIMING_ERR_HELD_FAILURE = -13,
    ARK_TIMING_ERR_WRONG_THREAD = -14,
    ARK_TIMING_ERR_NOT_ELIGIBLE = -15
} ArkTimingStatusCode;

typedef enum ArkTimingClockStatus {
    ARK_CLOCK_STATUS_NEVER = 0,
    ARK_CLOCK_STATUS_RESET = 1,
    ARK_CLOCK_STATUS_MISSING = 2,
    ARK_CLOCK_STATUS_INTERRUPTED = 3,
    ARK_CLOCK_STATUS_SOURCE_CHANGED = 4,
    ARK_CLOCK_STATUS_REJECTED = 5,
    ARK_CLOCK_STATUS_VALID = 6
} ArkTimingClockStatus;

typedef enum ArkTimingFieldOp {
    ARK_TIMING_FIELD_UNCHANGED = 0,
    ARK_TIMING_FIELD_SET = 1,
    ARK_TIMING_FIELD_CLEAR = 2
} ArkTimingFieldOp;

typedef enum ArkPlaybackAction {
    ARK_PLAYBACK_ACTION_APPLY_ONLY = 0,
    ARK_PLAYBACK_ACTION_SEEK = 1,
    ARK_PLAYBACK_ACTION_PREPARE_SEGMENT = 2,
    ARK_PLAYBACK_ACTION_RESTART = 3
} ArkPlaybackAction;

typedef enum ArkPlaybackPlanState {
    ARK_PLAYBACK_PLAN_NONE = 0,
    ARK_PLAYBACK_PLAN_REJECTED = 1,
    ARK_PLAYBACK_PLAN_ACCEPTED = 2,
    ARK_PLAYBACK_PLAN_APPLYING = 3,
    ARK_PLAYBACK_PLAN_ACTIVE = 4,
    ARK_PLAYBACK_PLAN_DEGRADED = 5,
    ARK_PLAYBACK_PLAN_FAILED = 6,
    ARK_PLAYBACK_PLAN_CANCELLED = 7,
    ARK_PLAYBACK_PLAN_TIMED_OUT = 8,
    ARK_PLAYBACK_PLAN_UNCONFIRMED = 9,
    ARK_PLAYBACK_PLAN_HELD_FAILURE = 10
} ArkPlaybackPlanState;

typedef struct ArkTimingClockSample {
    uint32_t struct_size;
    uint32_t status;
    uint64_t sequence;
    int64_t monotonic_ms;
    int64_t drift_ms;
    uint64_t source_generation;
    uint64_t run_id;
    int32_t chart_ms;
    int32_t audio_ms;
    int32_t audio_origin_ms;
    int32_t correction_ms;
    uint8_t rejected;
    uint8_t valid;
    uint8_t _pad0[6];
} ArkTimingClockSample;

typedef struct ArkTimelineStatus {
    uint32_t struct_size;
    uint32_t active_plan_state;
    uint64_t scene_generation;
    uint64_t run_id;
    uint64_t chart_revision;
    uint64_t source_generation;
    uint64_t write_version;
    uint64_t active_plan_id;
    uint64_t control_lease_id;
    float clock_rate;
    int32_t chart_time_ms;
    int32_t range_a_ms;
    int32_t range_b_ms;
    uint8_t active;
    uint8_t clock_hooked;
    uint8_t scroll_speed_hooked;
    uint8_t preserve_scroll_speed;
    uint8_t has_range_a;
    uint8_t has_range_b;
    uint8_t relaunching;
    uint8_t restart_pending;
    uint8_t held_failure;
    uint8_t control_busy;
    uint8_t control_owned_by_caller;
    uint8_t _pad0[5];
    char held_failure_reason[64];
} ArkTimelineStatus;

typedef struct ArkTimingPolicy {
    uint32_t struct_size;
    int32_t sample_interval_ms;
    int32_t deadband_ms;
    int32_t max_step_ms;
    int32_t hard_sync_ms;
    int32_t reject_drift_ms;
    uint8_t scale_device_offset;
    uint8_t smooth_audio_sync;
    uint8_t sample_at_unity;
    uint8_t _pad0[5];
} ArkTimingPolicy;

typedef struct ArkTimingPolicyPatch {
    uint32_t struct_size;
    uint32_t field_mask;
    int32_t sample_interval_ms;
    int32_t deadband_ms;
    int32_t max_step_ms;
    int32_t hard_sync_ms;
    int32_t reject_drift_ms;
    uint8_t scale_device_offset;
    uint8_t smooth_audio_sync;
    uint8_t sample_at_unity;
    uint8_t _pad0;
} ArkTimingPolicyPatch;

typedef struct ArkTimingControlReceipt {
    uint32_t struct_size;
    int32_t status_code;
    uint64_t lease_id;
    uint64_t scene_generation;
    uint64_t run_id;
    uint8_t owns_timeline;
    uint8_t owns_audio;
    uint8_t _pad0[6];
} ArkTimingControlReceipt;

typedef struct ArkPlaybackPlanSpec {
    uint32_t struct_size;
    uint32_t flags;
    uint32_t action;
    uint32_t timeout_ms;
    uint64_t expected_scene_generation;
    uint64_t expected_run_id;
    uint64_t expected_chart_revision;
    uint64_t expected_source_generation;
    uint8_t rate_op;
    uint8_t preserve_scroll_op;
    uint8_t pitch_preserve_op;
    uint8_t range_op;
    uint8_t preserve_scroll_value;
    uint8_t pitch_preserve_value;
    uint8_t _pad0[2];
    float rate_value;
    int32_t range_a_ms;
    int32_t range_b_ms;
    int32_t preroll_real_ms;
    int32_t target_ms;
    int32_t _pad1;
} ArkPlaybackPlanSpec;

typedef struct ArkPlaybackPlanReceipt {
    uint32_t struct_size;
    uint32_t state;
    int32_t status_code;
    int32_t settled_ms;
    uint64_t plan_id;
    uint64_t request_id;
    uint64_t scene_generation;
    uint64_t run_id;
    uint64_t chart_revision;
    uint64_t source_generation;
    uint64_t write_version;
    float requested_rate;
    float applied_rate;
    float measured_rate;
    uint32_t _pad_rate;
    uint8_t ok;
    uint8_t terminal;
    uint8_t degraded;
    uint8_t rolled_back;
    uint8_t held_failure;
    uint8_t not_saved_latched;
    uint8_t has_measured_rate;
    uint8_t _pad0;
    char error_code[64];
    char diagnostic_code[64];
} ArkPlaybackPlanReceipt;

typedef struct ArkTimingSeekRequest {
    uint32_t struct_size;
    int32_t target_ms;
    uint64_t expected_scene_generation;
    uint64_t expected_chart_revision;
    uint8_t with_audio;
    uint8_t reset_notes;
    uint8_t reset_score;
    uint8_t _pad0[5];
} ArkTimingSeekRequest;

typedef struct ArkTimingSeekReceipt {
    uint32_t struct_size;
    int32_t status_code;
    uint64_t scene_generation;
    uint64_t run_id;
    uint64_t chart_revision;
    int32_t settled_ms;
    uint8_t ok;
    uint8_t not_saved_latched;
    uint8_t _pad0[2];
    char error_code[64];
} ArkTimingSeekReceipt;

typedef struct ArkTimingAPI {
    uint32_t api_version;
    uint32_t struct_size;

    int32_t (*get_clock_sample)(const ArkModContext* ctx, ArkTimingClockSample* out_sample);
    int32_t (*get_timeline_status)(const ArkModContext* ctx, ArkTimelineStatus* out_status);
    int32_t (*get_timing_policy)(const ArkModContext* ctx, ArkTimingPolicy* out_policy);
    int32_t (*set_timing_policy)(const ArkModContext* ctx, const ArkTimingPolicyPatch* patch);
    int32_t (*acquire_control)(const ArkModContext* ctx, uint32_t flags, ArkTimingControlReceipt* out_receipt);
    int32_t (*release_control)(const ArkModContext* ctx, uint64_t lease_id);
    int32_t (*apply_playback_plan)(const ArkModContext* ctx, const ArkPlaybackPlanSpec* spec, ArkPlaybackPlanReceipt* out_receipt);
    int32_t (*get_playback_plan_status)(const ArkModContext* ctx, uint64_t plan_id, ArkPlaybackPlanReceipt* out_receipt);
    int32_t (*cancel_playback_plan)(const ArkModContext* ctx, uint64_t plan_id, ArkPlaybackPlanReceipt* out_receipt);
    int32_t (*recover_playback)(const ArkModContext* ctx, uint32_t flags, ArkPlaybackPlanReceipt* out_receipt);
    int32_t (*request_restart)(const ArkModContext* ctx, int32_t start_ms, uint64_t expected_scene_generation, uint32_t timeout_ms, ArkPlaybackPlanReceipt* out_receipt);
    int32_t (*seek)(const ArkModContext* ctx, const ArkTimingSeekRequest* req, ArkTimingSeekReceipt* out_receipt);
} ArkTimingAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_TIMING_API_H */
