#ifndef ARK_NOTE_GROUP_RENDER_API_H
#define ARK_NOTE_GROUP_RENDER_API_H

/* AUTO-GENERATED from sdk/idl/note_group_render.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Import using `host->import_mod_api("ark", "note_group_render", ARK_NOTE_GROUP_RENDER_API_VERSION, &exp)`.
 * Every write entry point requires an active `const ArkModContext* ctx` and enforces
 * `OnlineSyncIsolator::protect_write()` (explicitly returning `ARK_NOTE_GROUP_OFFLINE_REQUIRED`
 * when the session is not in offline isolation).
 */

#define ARK_NOTE_GROUP_RENDER_API_MOD_ID "ark"
#define ARK_NOTE_GROUP_RENDER_API_NAME "note_group_render"
#define ARK_NOTE_GROUP_RENDER_API_VERSION 0x00010001u
#define ARK_NOTE_GROUP_STATE_MATRIX 0x0001u
#define ARK_NOTE_GROUP_STATE_COLOR 0x0002u
#define ARK_NOTE_GROUP_STATE_VISIBILITY 0x0004u
#define ARK_NOTE_GROUP_STATE_INDIVIDUAL 0x0008u
#define ARK_NOTE_GROUP_STATE_ANGLE 0x0010u
#define ARK_NOTE_GROUP_STATE_DROPRATE 0x0020u
#define ARK_NOTE_GROUP_STATE_STATIC_FLAGS 0x0040u
#define ARK_NOTE_GROUP_STATE_ARC_GAIN 0x0080u
#define ARK_NOTE_GROUP_STATIC_NO_ARC_CAP 0x0001u
#define ARK_NOTE_GROUP_STATIC_NO_HEIGHT_INDICATOR 0x0002u
#define ARK_NOTE_GROUP_STATIC_NO_HEAD 0x0004u
#define ARK_NOTE_GROUP_STATIC_NO_SHADOW 0x0008u
#define ARK_NOTE_GROUP_STATIC_NO_CONNECTION 0x0010u
#define ARK_NOTE_GROUP_STATIC_LIGHT 0x0020u
#define ARK_NOTE_GROUP_STATIC_CONFLICT 0x0040u
#define ARK_NOTE_GROUP_STATIC_NO_INPUT 0x0080u
#define ARK_NOTE_GROUP_STATIC_IGNORE_MIRROR 0x0100u
#define ARK_NOTE_GROUP_STATIC_MAYA 0x0200u
#define ARK_NOTE_GROUP_STATIC_FADING_HOLDS 0x0400u
#define ARK_NOTE_GROUP_STATIC_NO_CLIP 0x0800u
#define ARK_NOTE_DEPTH_CLIP_NONE 0x0000u
#define ARK_NOTE_DEPTH_CLIP_HOLD 0x0001u
#define ARK_NOTE_DEPTH_CLIP_ARC 0x0002u
#define ARK_NOTE_DEPTH_CLIP_ARC_CAP 0x0004u
#define ARK_NOTE_DEPTH_CLIP_ENTRANCE_PLANE 0x0008u
#define ARK_ARC_COLOR_FLAG_HAS_HIGH 0x0001u
#define ARK_ARC_COLOR_FLAG_HAS_LOW 0x0002u
#define ARK_ARC_COLOR_FLAG_HAS_ALPHA 0x0004u
#define ARK_NOTE_GROUP_CAP_MATRIX 0x0001u
#define ARK_NOTE_GROUP_CAP_COLOR 0x0002u
#define ARK_NOTE_GROUP_CAP_VISIBILITY 0x0004u
#define ARK_NOTE_GROUP_CAP_INDIVIDUAL 0x0008u
#define ARK_NOTE_GROUP_CAP_ANGLE 0x0010u
#define ARK_NOTE_GROUP_CAP_DROPRATE 0x0020u
#define ARK_NOTE_GROUP_CAP_STATIC_FLAGS 0x0040u
#define ARK_NOTE_GROUP_CAP_ARC_PALETTE 0x0080u
#define ARK_NOTE_GROUP_CAP_DEPTH_CLIP 0x0100u
#define ARK_NOTE_GROUP_CAP_REPROJECT 0x0200u
#define ARK_ARC_PALETTE_MAX_ENTRIES 4096u
#define ARK_NOTE_GROUP_MAX_GROUPS 4096u

typedef enum ArkNoteGroupRenderStatus {
    ARK_NOTE_GROUP_OK = 0,
    ARK_NOTE_GROUP_INVALID_ARG = 1,
    ARK_NOTE_GROUP_UNAVAILABLE = 2,
    ARK_NOTE_GROUP_OFFLINE_REQUIRED = 3,
    ARK_NOTE_GROUP_NO_ACTIVE_SCENE = 4,
    ARK_NOTE_GROUP_SESSION_CONFLICT = 5,
    ARK_NOTE_GROUP_INVALID_SESSION = 6,
    ARK_NOTE_GROUP_OUT_OF_RANGE = 7
} ArkNoteGroupRenderStatus;

typedef struct ArkNoteGroupRenderState {
    uint32_t struct_size;
    uint32_t flags;
    float matrix[16];
    float individual[16];
    float color[4];
    float angle_x;
    float angle_y;
    float drop_rate;
    float arc_gain;
    uint32_t static_flags;
    uint8_t visible;
    uint8_t reserved0[3];
} ArkNoteGroupRenderState;

typedef struct ArkArcColorEntry {
    int32_t color_id;
    uint32_t high_rgba;
    uint32_t low_rgba;
    uint32_t flags;
} ArkArcColorEntry;

typedef struct ArkChartBuildPaletteDesc {
    uint32_t struct_size;
    int32_t difficulty;
    uint64_t scene_generation;
    const char* song_id;
} ArkChartBuildPaletteDesc;

typedef struct ArkNoteGroupRenderAPI {
    uint32_t api_version;
    uint32_t struct_size;

    uint32_t (*get_capabilities)(void);
    ArkNoteGroupRenderStatus (*begin_group_session)(const ArkModContext* ctx, uint32_t group_count, uint64_t* out_session_id);
    ArkNoteGroupRenderStatus (*end_group_session)(const ArkModContext* ctx, uint64_t session_id);
    ArkNoteGroupRenderStatus (*set_group_render_state)(const ArkModContext* ctx, uint64_t session_id, uint32_t group_id, const ArkNoteGroupRenderState* state);
    ArkNoteGroupRenderStatus (*set_arc_palette)(const ArkModContext* ctx, uint64_t session_id, const ArkArcColorEntry* entries, size_t count);
    ArkNoteGroupRenderStatus (*set_note_depth_clip)(const ArkModContext* ctx, uint64_t session_id, uint32_t clip_mask, const float entrance_plane[4]);
    ArkNoteGroupRenderStatus (*reproject_groups)(const ArkModContext* ctx, uint64_t session_id);
    void (*unregister_mod)(const char* mod_id);
    ArkNoteGroupRenderStatus (*stage_chart_build_palette)(const ArkModContext* ctx, const ArkChartBuildPaletteDesc* desc, const ArkArcColorEntry* entries, size_t count);
} ArkNoteGroupRenderAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_NOTE_GROUP_RENDER_API_H */
