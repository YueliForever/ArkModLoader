#ifndef ARK_INPUT_JUDGE_EXT_API_H
#define ARK_INPUT_JUDGE_EXT_API_H

/* AUTO-GENERATED from sdk/idl/input_judge_ext.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Import using `host->import_mod_api("ark", "input_judge_ext", ARK_INPUT_JUDGE_EXT_API_VERSION, &exp)`.
 * Every write entry point requires an active `const ArkModContext* ctx` and enforces
 * `OnlineSyncIsolator::protect_write()` (explicitly returning `ARK_INPUT_JUDGE_OFFLINE_REQUIRED`
 * when the session is not in offline isolation).
 */

#define ARK_INPUT_JUDGE_EXT_API_MOD_ID "ark"
#define ARK_INPUT_JUDGE_EXT_API_NAME "input_judge_ext"
#define ARK_INPUT_JUDGE_EXT_API_VERSION 0x00010000u
#define ARK_INPUT_JUDGE_CAP_LANE_RANGE 0x0001u
#define ARK_INPUT_JUDGE_CAP_JUDGE_TRANSFORM 0x0002u
#define ARK_INPUT_JUDGE_CAP_FEEDBACK_OFFSET 0x0004u
#define ARK_INPUT_JUDGE_CAP_IGNORE_MIRROR 0x0008u
#define ARK_INPUT_JUDGE_CAP_AUTOPLAY 0x0010u
#define ARK_INPUT_JUDGE_CAP_JUDGE_MAP 0x0020u
#define ARK_INPUT_JUDGE_CAP_NO_CLIP 0x0040u
#define ARK_INPUT_JUDGE_CAP_EARLY_JUDGE 0x0080u
#define ARK_INPUT_JUDGE_CAP_SLOPPY_JUDGE 0x0100u
#define ARK_INPUT_JUDGE_CAP_POST_STREAM 0x0200u
#define ARK_JUDGE_GROUP_FLAG_IGNORE_MIRROR 0x0001u
#define ARK_JUDGE_GROUP_FLAG_AUTOPLAY 0x0002u
#define ARK_JUDGE_GROUP_FLAG_NO_INPUT 0x0004u
#define ARK_JUDGE_GROUP_FLAG_NO_CLIP 0x0008u
#define ARK_JUDGE_GROUP_FLAG_EARLY_JUDGE 0x0010u
#define ARK_JUDGE_GROUP_FLAG_SLOPPY_JUDGE 0x0020u
#define ARK_JUDGE_GROUP_FLAG_RESULT_MAP 0x0040u
#define ARK_JUDGE_GROUP_FLAG_OFFSET_SIZE 0x0080u
#define ARK_JUDGEMENT_EVENT_FLAG_REMAPPED 0x0001u
#define ARK_JUDGEMENT_EVENT_FLAG_AUTOPLAY 0x0002u
#define ARK_JUDGEMENT_EVENT_FLAG_SYNTHETIC 0x0004u
#define ARK_JUDGEMENT_MAP_IDENTITY 0xFFu
#define ARK_INPUT_JUDGE_MAX_GROUPS 4096u

typedef enum ArkInputJudgeExtStatus {
    ARK_INPUT_JUDGE_OK = 0,
    ARK_INPUT_JUDGE_INVALID_ARG = 1,
    ARK_INPUT_JUDGE_UNAVAILABLE = 2,
    ARK_INPUT_JUDGE_OFFLINE_REQUIRED = 3,
    ARK_INPUT_JUDGE_NO_ACTIVE_SCENE = 4,
    ARK_INPUT_JUDGE_SESSION_CONFLICT = 5,
    ARK_INPUT_JUDGE_INVALID_SESSION = 6,
    ARK_INPUT_JUDGE_OUT_OF_RANGE = 7,
    ARK_INPUT_JUDGE_NOT_FOUND = 8
} ArkInputJudgeExtStatus;

typedef enum ArkJudgementKind {
    ARK_JUDGEMENT_MAX = 0,
    ARK_JUDGEMENT_PERFECT_EARLY = 1,
    ARK_JUDGEMENT_PERFECT_LATE = 2,
    ARK_JUDGEMENT_GOOD_EARLY = 3,
    ARK_JUDGEMENT_GOOD_LATE = 4,
    ARK_JUDGEMENT_MISS_EARLY = 5,
    ARK_JUDGEMENT_MISS_LATE = 6,
    ARK_JUDGEMENT_PERFECT_MAPPED = 7,
    ARK_JUDGEMENT_GOOD_MAPPED = 8,
    ARK_JUDGEMENT_MISS_MAPPED = 9
} ArkJudgementKind;

typedef struct ArkGroupJudgeTransform {
    uint32_t struct_size;
    uint32_t flags;
    float offset[3];
    float size[2];
    uint8_t result_map[7];
    uint8_t reserved0;
} ArkGroupJudgeTransform;

typedef struct ArkJudgementStreamEvent {
    uint32_t struct_size;
    int32_t source_timing_ms;
    ArkJudgementKind judgement_kind;
    int32_t timing_group;
    int32_t post_score;
    int32_t post_combo;
    int32_t raw_timing_ms;
    uint32_t flags;
} ArkJudgementStreamEvent;

typedef struct ArkChartIgnoreMirrorDesc {
    uint32_t struct_size;
    int32_t difficulty;
    uint64_t scene_generation;
    const char* song_id;
} ArkChartIgnoreMirrorDesc;

typedef void (*ArkPostJudgementStreamFn)(const ArkJudgementStreamEvent* event, void* user_data);

typedef struct ArkInputJudgeExtAPI {
    uint32_t api_version;
    uint32_t struct_size;

    uint32_t (*get_capabilities)(void);
    ArkInputJudgeExtStatus (*begin_judge_session)(const ArkModContext* ctx, uint32_t group_count, uint64_t* out_session_id);
    ArkInputJudgeExtStatus (*end_judge_session)(const ArkModContext* ctx, uint64_t session_id);
    ArkInputJudgeExtStatus (*set_input_lane_range)(const ArkModContext* ctx, uint64_t session_id, float lane_from, float lane_to);
    ArkInputJudgeExtStatus (*clear_input_lane_range)(const ArkModContext* ctx, uint64_t session_id);
    ArkInputJudgeExtStatus (*set_group_judge_transform)(const ArkModContext* ctx, uint64_t session_id, uint32_t group_id, const ArkGroupJudgeTransform* transform);
    ArkInputJudgeExtStatus (*stage_chart_ignore_mirror)(const ArkModContext* ctx, const ArkChartIgnoreMirrorDesc* desc, const uint32_t* group_ids, size_t count);
    ArkInputJudgeExtStatus (*subscribe_post_judgement_stream)(const ArkModContext* ctx, ArkPostJudgementStreamFn cb, void* user_data, uint64_t* out_sub_id);
    ArkInputJudgeExtStatus (*unsubscribe_post_judgement_stream)(const ArkModContext* ctx, uint64_t sub_id);
    void (*unregister_mod)(const char* mod_id);
} ArkInputJudgeExtAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_INPUT_JUDGE_EXT_API_H */
