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
#define ARK_GAMEPLAY_VISUALS_API_VERSION 0x00010000u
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
    ARK_VISUAL_TARGET_RESERVED_MAX = 64
} ArkNativeVisualTargetId;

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
} ArkGameplayVisualsAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_GAMEPLAY_VISUALS_API_H */
