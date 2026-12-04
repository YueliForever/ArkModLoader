#ifndef ARK_GAMEPLAY_API_H
#define ARK_GAMEPLAY_API_H

/* AUTO-GENERATED from sdk/idl/gameplay.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_GAMEPLAY_API_MOD_ID "ark"
#define ARK_GAMEPLAY_API_NAME "gameplay"
#define ARK_GAMEPLAY_API_VERSION 0x00010006u
#define ARK_GAMEPLAY_TOPIC_CHART_READY "ark.gameplay.chart_ready"
#define ARK_GAMEPLAY_TAG_CHART_READY 0x41474352u
#define ARK_GAMEPLAY_TOPIC_FRAME "ark.gameplay.frame"
#define ARK_GAMEPLAY_TAG_FRAME 0x41474652u
#define ARK_GAMEPLAY_TOPIC_NOTE_JUDGED "ark.gameplay.note_judged"
#define ARK_GAMEPLAY_TAG_NOTE_JUDGED 0x41474E4Au
#define ARK_GAMEPLAY_TOPIC_TOUCH_SAMPLE "ark.gameplay.touch_sample"
#define ARK_GAMEPLAY_TAG_TOUCH_SAMPLE 0x41475453u
#define ARK_GAMEPLAY_TOPIC_EXIT "ark.gameplay.exit"
#define ARK_GAMEPLAY_TAG_EXIT 0x41474558u
#define ARK_GAMEPLAY_TOPIC_SETTLE "ark.gameplay.settle"
#define ARK_GAMEPLAY_TAG_SETTLE 0x41475354u
#define ARK_GAMEPLAY_TOPIC_ACTIVE_ENTER "ark.gameplay.active_enter"
#define ARK_GAMEPLAY_TAG_ACTIVE_ENTER 0x41474145u
#define ARK_GAMEPLAY_TOPIC_ACTIVE_EXIT "ark.gameplay.active_exit"
#define ARK_GAMEPLAY_TAG_ACTIVE_EXIT 0x41474158u

typedef struct ArkGameplaySnapshot {
    uint8_t active;
    uint8_t paused;
    uint8_t finished;
    uint8_t _pad0;
    int32_t time_ms;
    float hp;
    int32_t score;
    int32_t combo;
    int32_t max_pure;
    int32_t pure;
    int32_t far;
    int32_t lost;
} ArkGameplaySnapshot;

typedef struct ArkNoteJudgedInfo {
    int32_t judge_type;
    int32_t early_late;
    uint8_t note_kind;
    uint8_t has_timing_delta;
    uint16_t _pad0;
    int32_t note_id;
    int32_t timing_group;
    int32_t note_time_ms;
    int32_t note_end_ms;
    int32_t hit_time_ms;
    int32_t delta_ms;
    float lane;
    float x;
    float y;
    double mean_delta_ms;
    double unstable_rate;
} ArkNoteJudgedInfo;

typedef struct ArkGameplayChartReadyEvent {
    uint64_t root_node_handle;
    uint64_t chart_revision;
    int32_t difficulty;
    uint32_t _pad0;
    char song_id[128];
} ArkGameplayChartReadyEvent;

typedef struct ArkGameplayFrameEvent {
    ArkGameplaySnapshot snapshot;
} ArkGameplayFrameEvent;

typedef struct ArkGameplayNoteJudgedEvent {
    ArkNoteJudgedInfo note;
    ArkGameplaySnapshot snapshot;
    uint32_t _pad0;
} ArkGameplayNoteJudgedEvent;

typedef struct ArkGameplayTouchSampleEvent {
    int64_t touch_id;
    int32_t time_ms;
    uint32_t phase;
    float design_x;
    float design_y;
} ArkGameplayTouchSampleEvent;

#define ARK_GAMEPLAY_EXIT_FLAG_NOT_SAVED 0x0001u

typedef struct ArkGameplayExitEvent {
    uint64_t root_node_handle;
    ArkGameplaySnapshot final_state;
    uint8_t has_final_state;
    uint8_t has_telemetry;
    uint16_t _pad0;
    double mean_delta_ms;
    double unstable_rate;
} ArkGameplayExitEvent;

typedef void (*ArkNoteJudgedCallback)(const ArkNoteJudgedInfo* info, void* user_data);

typedef struct ArkGameplaySettleEvent {
    uint64_t root_node_handle;
    uint8_t active_game;
    uint8_t has_result;
    uint8_t cleared;
    uint8_t track_lost;
    int32_t chart_difficulty;
    int32_t result_difficulty;
    int32_t score;
    float hp;
    int32_t max_combo;
    int32_t max_pure;
    int32_t pure;
    int32_t far;
    int32_t lost;
    char chart_song_id[128];
    char result_song_id[128];
} ArkGameplaySettleEvent;

typedef struct ArkGameplayActiveSceneEvent {
    uint64_t root_node_handle;
    uint8_t active_game;
    uint8_t reserved[7];
} ArkGameplayActiveSceneEvent;

typedef struct ArkPlayLaunchOptions {
    int32_t game_mode;
    uint8_t has_scroll_speed;
    uint8_t reserved[3];
    float scroll_speed;
    uint32_t _pad0;
    const char* aff_override;
    const char* title_override;
} ArkPlayLaunchOptions;

typedef struct ArkNoteRenderTransformCtx {
    int32_t time_ms;
    uint8_t kind;
    uint8_t flipped_sky;
    uint8_t hidden;
    uint8_t reserved;
    float pos_x;
    float pos_y;
    float pos_z;
    float offset_x;
    float offset_y;
    float offset_z;
    float rot_x;
    float rot_y;
    float rot_z;
    float scale_x;
    float scale_y;
    float scale_z;
    float alpha;
    uint32_t _pad0;
} ArkNoteRenderTransformCtx;

typedef void (*ArkGlobalNoteRenderTransformFn)(ArkNoteRenderTransformCtx* ctx, void* user_data);

typedef struct ArkGameplayGaugeContext {
    int32_t partner_id;
    int32_t scene_gauge_type;
    int32_t effective_gauge_type;
    int32_t gauge_visual;
    int8_t skill_sealed;
    int8_t skill_active;
    uint8_t valid;
    uint8_t _pad0;
} ArkGameplayGaugeContext;

typedef struct ArkGameplayEligibilitySnapshot {
    uint8_t active;
    uint8_t offline_sandbox;
    uint8_t isolation_ready;
    uint8_t timeline_ready;
    uint8_t practice_eligible;
    uint8_t preview_eligible;
    uint16_t _pad0;
    int32_t mode;
    uint32_t _pad1;
    uint64_t scene_generation;
    uint64_t chart_revision;
    char mode_name[32];
    char deny_code[64];
    char deny_reason[192];
} ArkGameplayEligibilitySnapshot;

typedef struct ArkGameplayPreviewRequest {
    uint64_t preview_id;
    uint64_t expected_scene_generation;
    uint64_t expected_chart_revision;
    int32_t target_ms;
    uint8_t keep_audio_paused;
    uint8_t reset_notes;
    uint16_t _pad0;
} ArkGameplayPreviewRequest;

typedef struct ArkGameplayPreviewResult {
    uint8_t ok;
    uint8_t stale_rejected;
    uint8_t rolled_back;
    uint8_t audio_paused;
    uint8_t not_saved_latched;
    uint8_t _pad0[3];
    uint64_t preview_id;
    uint64_t scene_generation;
    uint64_t chart_revision;
    int32_t settled_ms;
    uint32_t _pad1;
    char error_code[64];
    char error[192];
} ArkGameplayPreviewResult;

typedef struct ArkGameplayAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*get_gameplay_snapshot)(ArkGameplaySnapshot* out_snapshot);
    uint64_t (*subscribe_note_judged)(ArkNoteJudgedCallback cb, void* user_data);
    void (*unsubscribe_note_judged)(uint64_t handle);
    bool (*play_sfx)(int32_t sfx_id);
    bool (*launch_song)(const char* song_id, int32_t difficulty, int32_t game_mode);
    bool (*apply_chart_aff)(const char* aff_text);
    bool (*seek_to_ms)(int32_t target_ms, bool pause_after, bool keep_combo);
    bool (*latch_chart_not_saved)(const char* reason);
    bool (*set_hp)(float new_hp);
    bool (*end_game)(bool track_lost);
    uint64_t (*get_hp_bar_handle)(void);
    uint64_t (*get_ui_layer_handle)(void);
    uint64_t (*get_scene_handle)(void);
    double (*get_telemetry_elapsed_ms)(void);
    bool (*is_isolation_inline_hooks_installed)(void);
    bool (*launch_song_ex)(const char* song_id, int32_t difficulty, const ArkPlayLaunchOptions* options, char* out_err, size_t out_err_cap);
    int32_t (*get_selected_partner)(void);
    uint64_t (*add_note_render_transform)(const char* owner_mod_id, int32_t priority, ArkGlobalNoteRenderTransformFn fn, void* user_data);
    bool (*remove_note_render_transform)(const char* owner_mod_id, uint64_t transform_id);
    bool (*prepare_segment)(int32_t start_ms, int32_t lead_real_ms, bool freeze_enwiden, bool suppress_until_start, bool pause_after, bool keep_combo);
    bool (*set_timing_policy)(bool scale_device_offset, bool smooth_audio_sync);
    bool (*set_no_fail)(bool enabled);
    bool (*is_no_fail)(void);
    bool (*quit_to_song_select)(void);
    bool (*set_judgement_suppressed)(bool suppress_judge, bool suppress_burst, bool suppress_hit_sfx);
    bool (*get_gauge_context)(ArkGameplayGaugeContext* out_ctx);
    bool (*set_next_launch_gauge_override)(const ArkGameplayGaugeContext* override_ctx);
    void (*clear_gauge_override)(void);
    bool (*get_eligibility)(ArkGameplayEligibilitySnapshot* out_snapshot);
    bool (*execute_preview_transaction)(const ArkGameplayPreviewRequest* req, ArkGameplayPreviewResult* out_result);
    bool (*cancel_preview)(bool has_restore_ms, int32_t restore_ms, ArkGameplayPreviewResult* out_result);
    bool (*prepare_segment_strict)(int32_t start_ms, bool has_strict_end_ms, int32_t strict_end_ms, int32_t lead_real_ms, bool freeze_enwiden, bool suppress_until_start, bool pause_after, bool keep_combo);
} ArkGameplayAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_GAMEPLAY_API_H */
