#ifndef ARK_INPUT_PIPELINE_API_H
#define ARK_INPUT_PIPELINE_API_H

/* AUTO-GENERATED from sdk/idl/input_pipeline.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_INPUT_PIPELINE_API_MOD_ID "ark"
#define ARK_INPUT_PIPELINE_API_NAME "input_pipeline"
#define ARK_INPUT_PIPELINE_API_VERSION ((1u << 16) | 3u)

typedef struct ArkActiveFingerSample {
    int32_t touch_id;
    uint32_t reserved;
    void* native_touch;
    float screen_x;
    float screen_y;
    float sky_x;
    float sky_y;
    float ground_x;
    float ground_z;
    uint8_t has_sky;
    uint8_t has_ground;
    uint8_t pad[2];
} ArkActiveFingerSample;

typedef struct ArkGestureRuleSpec {
    void* logic_note;
    int32_t timing_ms;
    int32_t early_ms;
    int32_t late_ms;
    float min_x;
    float max_x;
    float min_y;
    float max_y;
    float dir_x;
    float dir_y;
    float max_angle_deg;
    float min_displacement;
    uint8_t auto_settle;
    uint8_t judge_type;
    uint8_t reserved[2];
} ArkGestureRuleSpec;

typedef struct ArkDynamicAreaBounds {
    uint8_t active;
    uint8_t plane;
    uint8_t reserved[2];
    float min_x;
    float max_x;
    float min_v;
    float max_v;
} ArkDynamicAreaBounds;

typedef struct ArkTimingWindowOverride {
    int32_t max_pure_ms;
    int32_t pure_ms;
    int32_t far_ms;
    int32_t lost_ms;
} ArkTimingWindowOverride;

typedef struct ArkReplayJudgeEvent {
    int32_t time_ms;
    int32_t note_time_ms;
    int32_t delta_ms;
    int32_t judge_type;
    int32_t early_late;
    uint8_t note_kind;
    uint8_t reserved[3];
    int32_t lane;
    float x;
    float y;
} ArkReplayJudgeEvent;

typedef void (*ArkActiveTouchMoveFn)(void* game_model, int32_t clock_ms, const ArkActiveFingerSample* fingers, size_t finger_count, void* user_data);
typedef void (*ArkContinuousTickFn)(void* game_model, int32_t clock_ms, void* user_data);
typedef void (*ArkGestureTriggeredFn)(void* game_model, void* logic_note, int32_t touch_id, int32_t clock_ms, int32_t delta_ms, void* user_data);
typedef bool (*ArkDynamicAreaEvalFn)(void* logic_note, int32_t clock_ms, ArkDynamicAreaBounds* out_bounds, void* user_data);

typedef struct ArkReplaySeekState {
    int32_t score;
    int32_t combo;
    int32_t max_combo;
    int32_t max_pure;
    int32_t pure;
    int32_t far;
    int32_t lost;
    float hp;
    int32_t pure_early;
    int32_t pure_late;
    int32_t far_early;
    int32_t far_late;
} ArkReplaySeekState;

typedef struct ArkInputPipelineAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*is_ready)(void);
    bool (*is_input_bypassed)(void* game_model);
    uint64_t (*register_touch_move_hook)(const char* mod_id, ArkActiveTouchMoveFn fn, void* user_data);
    uint64_t (*register_continuous_hook)(const char* mod_id, ArkContinuousTickFn fn, void* user_data);
    uint64_t (*register_gesture_rule)(const char* mod_id, const ArkGestureRuleSpec* spec, ArkGestureTriggeredFn on_trigger, void* user_data);
    uint64_t (*register_dynamic_area)(const char* mod_id, void* logic_note, ArkDynamicAreaEvalFn evaluator, void* user_data);
    bool (*set_arctap_horizontal_span)(const char* mod_id, void* logic_arctap, float center_x, float half_width_px);
    bool (*set_autoplay)(const char* mod_id, bool enabled, int32_t target_delta_ms);
    bool (*set_timing_window_override)(const char* mod_id, const ArkTimingWindowOverride* win);
    bool (*clear_timing_window_override)(const char* mod_id);
    bool (*settle_note_judge)(void* game_model, void* logic_note, int32_t judge_type, int32_t early_late, int32_t hit_time_ms);
    bool (*settle_note_miss)(void* game_model, void* logic_note);
    bool (*unregister_callback)(const char* mod_id, uint64_t handle);
    void (*unregister_mod)(const char* mod_id);
    bool (*set_game_input_blocked)(const char* mod_id, bool blocked, bool allow_ui_overlays);
    bool (*start_replay_playback)(const char* mod_id, const ArkReplayJudgeEvent* events, size_t count, int32_t start_ms);
    bool (*seek_replay_playback)(const char* mod_id, int32_t target_ms);
    bool (*stop_replay_playback)(const char* mod_id);
    bool (*restore_replay_playback)(const char* mod_id, int32_t target_ms, const ArkReplaySeekState* state);
    bool (*set_playfield_participants)(const char* owner_mod_id, const char* const* participants, size_t count);
} ArkInputPipelineAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_INPUT_PIPELINE_API_H */
