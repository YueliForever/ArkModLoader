#ifndef ARK_GAMEPLAY_VISUALS_API_H
#define ARK_GAMEPLAY_VISUALS_API_H

/* AUTO-GENERATED from sdk/idl/gameplay_visuals.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Import using `host->import_mod_api("ark", "gameplay_visuals", ARK_GAMEPLAY_VISUALS_API_VERSION, &exp)`.
 * Every write entry point requires an active `const ArkModContext* ctx` and enforces
 * `OnlineSyncIsolator::protect_write()` (explicitly returning `ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED`
 * when the session is not in offline isolation).
 */

#define ARK_GAMEPLAY_VISUALS_API_MOD_ID "ark"
#define ARK_GAMEPLAY_VISUALS_API_NAME "gameplay_visuals"
#define ARK_GAMEPLAY_VISUALS_API_VERSION 0x00010002u
#define ARK_SOURCE_TIME_FLAG_ACTIVE 0x0001u
#define ARK_SOURCE_TIME_FLAG_DISCONTINUITY 0x0002u
#define ARK_SOURCE_TIME_FLAG_MIRROR 0x0004u
#define ARK_SOURCE_TIME_FLAG_PAUSED 0x0008u
#define ARK_SOURCE_TIME_FLAG_FINISHED 0x0010u
#define ARK_SOURCE_TIME_FLAG_PRACTICE 0x0020u
#define ARK_SOURCE_TIME_FLAG_REPLAY 0x0040u
#define ARK_SOURCE_TIME_FLAG_FORCED_THEME 0x0080u
#define ARK_CAMERA_POSE_FLAG_POSITION 0x0001u
#define ARK_CAMERA_POSE_FLAG_QUATERNION 0x0002u
#define ARK_CAMERA_POSE_FLAG_FOV 0x0004u
#define ARK_CAMERA_POSE_FLAG_FAR_PLANE 0x0008u
#define ARK_CAMERA_POSE_FLAG_REPROJECT 0x0010u
#define ARK_CAMERA_POSE_FLAG_DISABLE_AUTO_AIM 0x0020u
#define ARK_CAMERA_POSE_FLAG_ABSOLUTE_FOV 0x0040u
#define ARK_CAMERA_POSE_FLAG_SKY_ONLY_FOV 0x0080u
#define ARK_CAMERA_POSE_FLAG_GROUND_CAMERA 0x0100u
#define ARK_CAMERA_POSE_FLAG_SKY_CAMERA 0x0200u
#define ARK_GAMEPLAY_VISUALS_CAP_SOURCE_TIME 0x0001u
#define ARK_GAMEPLAY_VISUALS_CAP_TIMING_QUERY 0x0002u
#define ARK_GAMEPLAY_VISUALS_CAP_CHART_END_EXTEND 0x0004u
#define ARK_GAMEPLAY_VISUALS_CAP_DUAL_CAMERA 0x0008u
#define ARK_GAMEPLAY_VISUALS_CAP_CAMERA_PLANE 0x0010u
#define ARK_GAMEPLAY_VISUALS_CAP_NATIVE_TARGETS 0x0020u
#define ARK_GAMEPLAY_VISUALS_CAP_TARGET_BASELINE 0x0040u
#define ARK_GAMEPLAY_VISUALS_CAP_VIDEO_BG 0x0080u
#define ARK_GAMEPLAY_VISUALS_CAP_ANOMALY_CONTROL 0x0100u
#define ARK_VIDEO_BG_FLAG_PLAYING 0x0001u
#define ARK_VIDEO_BG_FLAG_PAUSED 0x0002u
#define ARK_VIDEO_BG_FLAG_SEEK 0x0004u
#define ARK_VIDEO_BG_FLAG_LOOP 0x0008u
#define ARK_VIDEO_BG_FLAG_VISIBLE 0x0010u
#define ARK_VIDEO_BG_FLAG_HIDE_STATIC_BG 0x0020u
#define ARK_VISUAL_TARGET_STATE_POS_X 0x0001u
#define ARK_VISUAL_TARGET_STATE_POS_Y 0x0002u
#define ARK_VISUAL_TARGET_STATE_POS_Z 0x0004u
#define ARK_VISUAL_TARGET_STATE_ROT_X 0x0008u
#define ARK_VISUAL_TARGET_STATE_ROT_Y 0x0010u
#define ARK_VISUAL_TARGET_STATE_ROT_Z 0x0020u
#define ARK_VISUAL_TARGET_STATE_SCALE_X 0x0040u
#define ARK_VISUAL_TARGET_STATE_SCALE_Y 0x0080u
#define ARK_VISUAL_TARGET_STATE_SCALE_Z 0x0100u
#define ARK_VISUAL_TARGET_STATE_COLOR 0x0200u
#define ARK_VISUAL_TARGET_STATE_OPACITY 0x0400u
#define ARK_VISUAL_TARGET_STATE_VISIBLE 0x0800u
#define ARK_VISUAL_TARGET_STATE_TEXT 0x1000u
#define ARK_VISUAL_TARGET_STATE_BLEND 0x2000u
#define ARK_VISUAL_TARGET_STATE_LOCAL_Z 0x4000u
#define ARK_VISUAL_TARGET_STATE_GLOBAL_Z 0x8000u
#define ARK_VISUAL_TARGET_STATE_ANCHORED_OFFSET 0x10000u
#define ARK_VISUAL_TARGET_STATE_POSE_DELTA 0x20000u
#define ARK_VISUAL_TARGET_FLAG_AUTHORS_PAUSE 0x0001u
#define ARK_VISUAL_TARGET_FLAG_CREATE_FALLBACK 0x0002u
#define ARK_VISUAL_TARGET_FLAG_LAZY_BIND 0x0004u
#define ARK_VISUAL_TARGET_FLAG_CLONE 0x0008u
#define ARK_VISUAL_TARGET_HANDLE_FLAG_OWNED_FALLBACK 0x0002u
#define ARK_VISUAL_TARGET_HANDLE_FLAG_SCALE_X_ONLY 0x0004u
#define ARK_VISUAL_TARGET_HANDLE_FLAG_DEFERRED_VIDEO 0x0008u
#define ARK_VISUAL_TARGET_HANDLE_FLAG_CLONED 0x0010u
#define ARK_VISUAL_TARGET_HANDLE_FLAG_PREMULTIPLIED 0x0020u

typedef enum ArkGameplayVisualsStatus {
    ARK_GAMEPLAY_VISUALS_OK = 0,
    ARK_GAMEPLAY_VISUALS_INVALID_ARG = 1,
    ARK_GAMEPLAY_VISUALS_UNAVAILABLE = 2,
    ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED = 3,
    ARK_GAMEPLAY_VISUALS_NO_ACTIVE_SCENE = 4,
    ARK_GAMEPLAY_VISUALS_LEASE_CONFLICT = 5,
    ARK_GAMEPLAY_VISUALS_INVALID_LEASE = 6,
    ARK_GAMEPLAY_VISUALS_NOT_FOUND = 7
} ArkGameplayVisualsStatus;

typedef enum ArkNativeVisualTargetId {
    ARK_VISUAL_TARGET_NONE = 0,
    ARK_VISUAL_TARGET_SCENE = 1,
    ARK_VISUAL_TARGET_TRACK = 2,
    ARK_VISUAL_TARGET_BACKGROUND = 3,
    ARK_VISUAL_TARGET_HUD = 4,
    ARK_VISUAL_TARGET_HP_BAR = 5,
    ARK_VISUAL_TARGET_PAUSE_BUTTON = 6,
    ARK_VISUAL_TARGET_SINGLE_LINE_L = 7,
    ARK_VISUAL_TARGET_SINGLE_LINE_R = 8,
    ARK_VISUAL_TARGET_SKY_INPUT_LINE = 9,
    ARK_VISUAL_TARGET_SKY_INPUT_LABEL = 10,
    ARK_VISUAL_TARGET_SCORE_LABEL = 11,
    ARK_VISUAL_TARGET_COMBO_LABEL = 12,
    ARK_VISUAL_TARGET_JACKET = 13,
    ARK_VISUAL_TARGET_SONG_TITLE = 14,
    ARK_VISUAL_TARGET_SONG_COMPOSER = 15,
    ARK_VISUAL_TARGET_DIFFICULTY = 16,
    ARK_VISUAL_TARGET_TOP_BAR = 17,
    ARK_VISUAL_TARGET_INFO_PANEL = 18,
    ARK_VISUAL_TARGET_VIDEO_BG = 19,
    ARK_VISUAL_TARGET_DARKEN = 20,
    ARK_VISUAL_TARGET_SCORE_TITLE = 21,
    ARK_VISUAL_TARGET_PREDICTED_GRADE = 22,
    ARK_VISUAL_TARGET_PREDICTED_GRADE_BG = 23,
    ARK_VISUAL_TARGET_JACKET_BG = 24,
    ARK_VISUAL_TARGET_DIFF_BG = 25,
    ARK_VISUAL_TARGET_DIVLINE_01 = 26,
    ARK_VISUAL_TARGET_DIVLINE_12 = 27,
    ARK_VISUAL_TARGET_DIVLINE_23 = 28,
    ARK_VISUAL_TARGET_DIVLINE_34 = 29,
    ARK_VISUAL_TARGET_DIVLINE_45 = 30,
    ARK_VISUAL_TARGET_CRITLINE_0 = 31,
    ARK_VISUAL_TARGET_CRITLINE_1 = 32,
    ARK_VISUAL_TARGET_CRITLINE_2 = 33,
    ARK_VISUAL_TARGET_CRITLINE_3 = 34,
    ARK_VISUAL_TARGET_CRITLINE_4 = 35,
    ARK_VISUAL_TARGET_CRITLINE_5 = 36,
    ARK_VISUAL_TARGET_EXTRA_L = 37,
    ARK_VISUAL_TARGET_EXTRA_R = 38,
    ARK_VISUAL_TARGET_EDGE_EXTRA_L = 39,
    ARK_VISUAL_TARGET_EDGE_EXTRA_R = 40,
    ARK_VISUAL_TARGET_BEATLINES = 41,
    ARK_VISUAL_TARGET_WORLD_CANVAS = 42,
    ARK_VISUAL_TARGET_SCREEN_CANVAS = 43,
    ARK_VISUAL_TARGET_CAMERA_CANVAS = 44,
    ARK_VISUAL_TARGET_RESERVED_MAX = 64
} ArkNativeVisualTargetId;

typedef enum ArkAnomalyControlPolicy {
    ARK_ANOMALY_POLICY_PASSTHROUGH = 0,
    ARK_ANOMALY_POLICY_SUPPRESS = 1,
    ARK_ANOMALY_POLICY_CUSTOM_HOOK = 2
} ArkAnomalyControlPolicy;

typedef struct ArkVideoBgState {
    uint32_t struct_size;
    uint32_t flags;
    double source_ms;
    float rate;
    int32_t offset_ms;
    uint32_t color_rgba;
    uint32_t reserved0;
} ArkVideoBgState;

typedef struct ArkSourceTimeSnapshot {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t scene_generation;
    double source_ms;
    double raw_chart_ms;
    double chart_end_ms;
    float drop_rate;
    int32_t global_offset_ms;
    float screen_width;
    float screen_height;
    float design_width;
    float design_height;
    int32_t score;
    int32_t combo;
    int32_t max_combo;
    uint32_t timing_group_count;
    float held_arc_x;
    uint8_t has_held_arc;
    uint8_t reserved0[3];
    float current_bpm;
    float current_divisor;
} ArkSourceTimeSnapshot;

typedef struct ArkTimingQueryResult {
    uint32_t struct_size;
    uint32_t timing_group_id;
    double floor_position;
    float bpm;
    float divisor;
} ArkTimingQueryResult;

typedef struct ArkCameraPose {
    uint32_t struct_size;
    uint32_t flags;
    float pos_x;
    float pos_y;
    float pos_z;
    float quat_x;
    float quat_y;
    float quat_z;
    float quat_w;
    float fov_deg;
    float far_plane;
    float near_plane;
} ArkCameraPose;

typedef struct ArkCameraPlane {
    uint32_t struct_size;
    uint32_t flags;
    float world_matrix[16];
    float units_per_point;
    float depth;
    float half_width;
    float half_height;
} ArkCameraPlane;

typedef struct ArkNativeVisualTargetHandle {
    uint32_t struct_size;
    uint32_t target_id;
    uint64_t node_handle;
    uint64_t scene_generation;
    uint32_t flags;
    uint32_t reserved0;
} ArkNativeVisualTargetHandle;

typedef struct ArkScreenRect2D {
    float x;
    float y;
    float width;
    float height;
} ArkScreenRect2D;

typedef struct ArkNativeTargetState {
    uint32_t struct_size;
    uint32_t state_mask;
    float pos_x;
    float pos_y;
    float pos_z;
    float rot_x;
    float rot_y;
    float rot_z;
    float scale_x;
    float scale_y;
    float scale_z;
    uint32_t color_rgba;
    uint32_t blend_src;
    uint32_t blend_dst;
    int32_t local_z;
    float global_z;
    const char* text_utf8;
    uint8_t visible;
    uint8_t cascade_color;
    uint8_t cascade_opacity;
    uint8_t reserved0;
    uint32_t reserved1;
} ArkNativeTargetState;

typedef struct ArkGameplayVisualsAPI {
    uint32_t api_version;
    uint32_t struct_size;

    uint32_t (*get_capabilities)(void);
    ArkGameplayVisualsStatus (*get_source_time_snapshot)(const ArkModContext* ctx, ArkSourceTimeSnapshot* out_snapshot);
    ArkGameplayVisualsStatus (*query_timing)(const ArkModContext* ctx, uint32_t timing_group_id, double time_ms, ArkTimingQueryResult* out_result);
    ArkGameplayVisualsStatus (*set_chart_end_time_ms)(const ArkModContext* ctx, double end_ms);
    ArkGameplayVisualsStatus (*acquire_camera_control)(const ArkModContext* ctx, uint64_t* out_lease_id);
    ArkGameplayVisualsStatus (*release_camera_control)(const ArkModContext* ctx, uint64_t lease_id);
    ArkGameplayVisualsStatus (*set_camera_pose)(const ArkModContext* ctx, uint64_t lease_id, const ArkCameraPose* pose);
    ArkGameplayVisualsStatus (*get_camera_plane)(const ArkModContext* ctx, float half_w, float half_h, ArkCameraPlane* out_plane);
    ArkGameplayVisualsStatus (*resolve_native_visual_target)(const ArkModContext* ctx, ArkNativeVisualTargetId target_id, const char* target_name, ArkNativeVisualTargetHandle* out_handle);
    void (*unregister_mod)(const char* mod_id);
    ArkGameplayVisualsStatus (*attach_native_visual_target)(const ArkModContext* ctx, ArkNativeVisualTargetId target_id, const char* target_name, uint32_t attach_flags, ArkNativeVisualTargetHandle* out_handle);
    ArkGameplayVisualsStatus (*apply_native_target_state)(const ArkModContext* ctx, const ArkNativeVisualTargetHandle* handle, const ArkNativeTargetState* state);
    ArkGameplayVisualsStatus (*get_native_target_screen_rect)(const ArkModContext* ctx, const ArkNativeVisualTargetHandle* handle, ArkScreenRect2D* out_rect);
    ArkGameplayVisualsStatus (*set_pause_menu_suspended)(const ArkModContext* ctx, bool paused);
    ArkGameplayVisualsStatus (*reproject_track_targets)(const ArkModContext* ctx);
    ArkGameplayVisualsStatus (*release_native_visual_targets)(const ArkModContext* ctx);
    ArkGameplayVisualsStatus (*attach_video_background)(const ArkModContext* ctx, const char* resource_id, int32_t offset_ms, ArkNativeVisualTargetHandle* out_handle);
    ArkGameplayVisualsStatus (*sync_video_background)(const ArkModContext* ctx, const ArkNativeVisualTargetHandle* handle, const ArkVideoBgState* state);
    ArkGameplayVisualsStatus (*release_video_background)(const ArkModContext* ctx, const ArkNativeVisualTargetHandle* handle);
    ArkGameplayVisualsStatus (*set_anomaly_policy)(const ArkModContext* ctx, const char* class_pattern, ArkAnomalyControlPolicy policy);
    ArkGameplayVisualsStatus (*inspect_active_anomaly)(const ArkModContext* ctx, char* out_name, size_t out_cap, size_t* out_len);
} ArkGameplayVisualsAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_GAMEPLAY_VISUALS_API_H */
