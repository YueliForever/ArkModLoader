#ifndef ARK_REPLAY_API_H
#define ARK_REPLAY_API_H

/* AUTO-GENERATED from sdk/idl/replay.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_REPLAY_API_MOD_ID "ark"
#define ARK_REPLAY_API_NAME "replay"
#define ARK_REPLAY_API_VERSION 0x00010000u
#define ARK_REPLAY_TOPIC_GHOST_PACE "ark.replay.ghost_pace"
#define ARK_REPLAY_TAG_GHOST_PACE 0x41524750u

typedef struct ArkGhostPaceSnapshot {
    bool active;
    int32_t time_ms;
    int32_t live_score;
    int32_t ghost_score;
    int32_t score_delta;
    int32_t live_ex_score;
    int32_t ghost_ex_score;
    int32_t ex_delta;
    int32_t live_combo;
    int32_t ghost_combo;
    int32_t combo_delta;
    float ghost_hp;
    float progress_ratio;
    int32_t pace_sign;
    int32_t ghost_max_pure;
    int32_t ghost_pure;
    int32_t ghost_far;
    int32_t ghost_lost;
    char ghost_id[128];
    char ghost_label[128];
} ArkGhostPaceSnapshot;

typedef struct ArkReplayPlaybackSnapshot {
    bool active;
    bool free_camera;
    int32_t time_ms;
    int32_t duration_ms;
    int32_t difficulty;
    int32_t expected_score;
    int32_t expected_combo;
    float expected_hp;
    size_t touch_cursor;
    size_t judge_cursor;
    char replay_id[128];
    char song_id[128];
} ArkReplayPlaybackSnapshot;

typedef struct ArkReplayAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*is_ready)(void);
    void (*set_auto_record)(bool enabled);
    bool (*is_auto_record_enabled)(void);
    bool (*is_recording)(void);
    bool (*start_recording)(const char* song_id, int32_t difficulty);
    bool (*stop_and_save_recording)(char* out_replay_id, size_t out_cap);
    bool (*start_playback)(const char* mod_id, const char* replay_id, bool launch_song, bool free_camera);
    void (*stop_playback)(void);
    bool (*seek_playback)(int32_t target_ms);
    bool (*set_free_camera)(bool enabled);
    bool (*get_playback_snapshot)(ArkReplayPlaybackSnapshot* out_snapshot);
    void (*set_auto_pb_ghost)(bool enabled);
    void (*set_ghost_hud_enabled)(bool enabled);
    bool (*load_ghost)(const char* mod_id, const char* replay_id, const char* label);
    void (*clear_ghost)(void);
    bool (*get_ghost_pace)(ArkGhostPaceSnapshot* out_snapshot);
    bool (*get_pb_replay_id)(const char* song_id, int32_t difficulty, char* out_replay_id, size_t out_cap);
    void (*unregister_mod)(const char* mod_id);
} ArkReplayAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_REPLAY_API_H */
