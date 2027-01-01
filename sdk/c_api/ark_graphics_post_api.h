#ifndef ARK_GRAPHICS_POST_API_H
#define ARK_GRAPHICS_POST_API_H

/* AUTO-GENERATED from sdk/idl/graphics_post.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Import using `host->import_mod_api("ark", "graphics_post", ARK_GRAPHICS_POST_API_VERSION, &exp)`.
 * Every write entry point requires an active `const ArkModContext* ctx` and enforces
 * `OnlineSyncIsolator::protect_write()` (explicitly returning `ARK_GRAPHICS_POST_OFFLINE_REQUIRED`
 * when the session is not in offline isolation).
 */

#define ARK_GRAPHICS_POST_API_MOD_ID "ark"
#define ARK_GRAPHICS_POST_API_NAME "graphics_post"
#define ARK_GRAPHICS_POST_API_VERSION 0x00010003u
#define ARK_GRAPHICS_POST_CAP_TEXT_RASTER 0x0001u
#define ARK_GRAPHICS_POST_CAP_CUSTOM_SHADER 0x0002u
#define ARK_GRAPHICS_POST_CAP_BLEND_FUNC 0x0004u
#define ARK_GRAPHICS_POST_CAP_BLEND_EQUATION 0x0008u
#define ARK_GRAPHICS_POST_CAP_FB_FETCH 0x0010u
#define ARK_GRAPHICS_POST_CAP_UV_REPEAT 0x0020u
#define ARK_GRAPHICS_POST_CAP_GLOBAL_Z 0x0040u
#define ARK_GRAPHICS_POST_CAP_NATIVE_LABEL 0x0080u
#define ARK_GRAPHICS_POST_CAP_RENDERER_RECREATED 0x0100u
#define ARK_GRAPHICS_POST_CAP_FULLSCREEN_POST 0x0200u
#define ARK_GRAPHICS_POST_CAP_FB_FETCH_ARM 0x0400u
#define ARK_GRAPHICS_POST_CAP_GRAB_PASS 0x0800u
#define ARK_GRAPHICS_POST_CAP_HANDLE_COLOR 0x1000u
#define ARK_POST_STATE_FLAG_BLOOM_FAST 0x0001u
#define ARK_POST_STATE_FLAG_CHROMA_FAST 0x0002u
#define ARK_POST_STATE_FLAG_VIGNETTE_ROUNDED 0x0004u
#define ARK_POST_STATE_FLAG_EXPOSURE_FIXED 0x0008u
#define ARK_POST_STATE_FLAG_RESET_GRAIN_SEED 0x0010u
#define ARK_POST_Z_BEFORE_HUD (-2147483647 - 1)
#define ARK_TEX_WRAP_CLAMP 0u
#define ARK_TEX_WRAP_REPEAT 1u
#define ARK_BLEND_EQ_ADD 0x8006u
#define ARK_BLEND_EQ_MIN 0x8007u
#define ARK_BLEND_EQ_MAX 0x8008u
#define ARK_BLEND_EQ_SUBTRACT 0x800Au
#define ARK_SPRITE_CREATE_FLIP_X 0x0001u
#define ARK_SPRITE_CREATE_FLIP_Y 0x0002u
#define ARK_SPRITE_CREATE_CASCADE_COLOR 0x0004u
#define ARK_SPRITE_CREATE_CASCADE_OPACITY 0x0008u
#define ARK_SPRITE_CREATE_SOLID_COLOR 0x0010u
#define ARK_SPRITE_CREATE_EXPLICIT_BLEND 0x0020u
#define ARK_SPRITE_CREATE_CONTAINER 0x0040u
#define ARK_RICH_TEXT_ALIGN_LEFT 0u
#define ARK_RICH_TEXT_ALIGN_CENTER 1u
#define ARK_RICH_TEXT_ALIGN_RIGHT 2u
#define ARK_RICH_TEXT_VALIGN_TOP 0u
#define ARK_RICH_TEXT_VALIGN_MIDDLE 1u
#define ARK_RICH_TEXT_VALIGN_BOTTOM 2u
#define ARK_RICH_TEXT_FLAG_PARSE_TMP 0x0001u
#define ARK_RICH_TEXT_FLAG_WORD_WRAP 0x0002u
#define ARK_RICH_TEXT_FLAG_BOLD 0x0004u
#define ARK_RICH_TEXT_FLAG_INTRINSIC_SIZE 0x0010u
#define ARK_RICH_TEXT_FLAG_ITALIC 0x0008u

typedef enum ArkGraphicsPostStatus {
    ARK_GRAPHICS_POST_OK = 0,
    ARK_GRAPHICS_POST_INVALID_ARG = 1,
    ARK_GRAPHICS_POST_UNAVAILABLE = 2,
    ARK_GRAPHICS_POST_OFFLINE_REQUIRED = 3,
    ARK_GRAPHICS_POST_NO_ACTIVE_SCENE = 4,
    ARK_GRAPHICS_POST_NOT_FOUND = 5,
    ARK_GRAPHICS_POST_UNSUPPORTED = 6,
    ARK_GRAPHICS_POST_COMPILE_FAILED = 7,
    ARK_GRAPHICS_POST_LIMIT_EXCEEDED = 8
} ArkGraphicsPostStatus;

typedef enum ArkPostEffectMask {
    ARK_POST_EFFECT_NONE = 0x0000u,
    ARK_POST_EFFECT_AUTO_EXPOSURE = 0x0001u,
    ARK_POST_EFFECT_BLOOM = 0x0002u,
    ARK_POST_EFFECT_CHROMATIC_ABERRATION = 0x0004u,
    ARK_POST_EFFECT_COLOR_GRADING = 0x0008u,
    ARK_POST_EFFECT_DEPTH_OF_FIELD = 0x0010u,
    ARK_POST_EFFECT_GRAIN = 0x0020u,
    ARK_POST_EFFECT_LENS_DISTORTION = 0x0040u,
    ARK_POST_EFFECT_MOTION_BLUR = 0x0080u,
    ARK_POST_EFFECT_VIGNETTE = 0x0100u,
    ARK_POST_EFFECT_CORE_7 = 0x016Fu
} ArkPostEffectMask;

typedef struct ArkSpriteCreateDesc {
    uint32_t struct_size;
    uint32_t flags;
    float pivot_x;
    float pivot_y;
    uint32_t wrap_mode;
    uint32_t camera_mask;
    int32_t local_z;
    float global_z;
    uint32_t blend_src;
    uint32_t blend_dst;
    uint32_t blend_equation;
    uint32_t solid_rgba;
    float width;
    float height;
    uint32_t reserved0;
    uint32_t reserved1;
} ArkSpriteCreateDesc;

typedef struct ArkRichTextDesc {
    uint32_t struct_size;
    uint32_t flags;
    const char* text_utf8;
    size_t text_len;
    const char* font_vfs_path;
    uint64_t text_revision;
    float font_size;
    float line_spacing;
    float max_width;
    float max_height;
    uint32_t h_align;
    uint32_t v_align;
    uint32_t base_rgba;
    uint32_t max_chars;
} ArkRichTextDesc;

typedef struct ArkPostProcessState {
    uint32_t struct_size;
    uint32_t active_mask;
    uint32_t flags;
    uint32_t grain_frame_seed;
    float lens[8];
    float vignette[12];
    float chroma[4];
    float grain[4];
    float bloom_color[4];
    float bloom_threshold[4];
    float bloom_params[4];
    float grade[36];
    float exposure[4];
    float dof[4];
    float motion_blur[4];
} ArkPostProcessState;

typedef void (*ArkRendererRecreatedFn)(uint64_t generation, void* user_data);

typedef struct ArkGraphicsPostAPI {
    uint32_t api_version;
    uint32_t struct_size;

    uint32_t (*get_capabilities)(void);
    ArkGraphicsPostStatus (*create_textured_sprite)(const ArkModContext* ctx, uint64_t parent_handle, const char* asset_vfs_path, const ArkSpriteCreateDesc* desc, uint64_t* out_handle);
    ArkGraphicsPostStatus (*destroy_node)(const ArkModContext* ctx, uint64_t handle);
    ArkGraphicsPostStatus (*set_node_blend_func)(const ArkModContext* ctx, uint64_t handle, uint32_t src, uint32_t dst);
    ArkGraphicsPostStatus (*set_node_blend_equation)(const ArkModContext* ctx, uint64_t handle, uint32_t equation);
    ArkGraphicsPostStatus (*set_node_global_z)(const ArkModContext* ctx, uint64_t handle, float global_z);
    ArkGraphicsPostStatus (*set_node_cascade_color)(const ArkModContext* ctx, uint64_t handle, bool enabled);
    ArkGraphicsPostStatus (*set_sprite_flipped)(const ArkModContext* ctx, uint64_t handle, bool flip_x, bool flip_y);
    ArkGraphicsPostStatus (*set_sprite_texture_rect)(const ArkModContext* ctx, uint64_t handle, float x, float y, float w, float h);
    ArkGraphicsPostStatus (*set_sprite_uv_transform)(const ArkModContext* ctx, uint64_t handle, float off_x, float off_y, float scale_x, float scale_y);
    ArkGraphicsPostStatus (*set_clipping_params)(const ArkModContext* ctx, uint64_t handle, bool inverted, float alpha_threshold);
    ArkGraphicsPostStatus (*compile_custom_program)(const ArkModContext* ctx, const char* key, const char* vert_src, const char* frag_src);
    ArkGraphicsPostStatus (*apply_program_to_handle)(const ArkModContext* ctx, uint64_t handle, const char* key);
    ArkGraphicsPostStatus (*set_handle_uniform_float)(const ArkModContext* ctx, uint64_t handle, const char* uniform_name, float value);
    ArkGraphicsPostStatus (*set_handle_uniform_vec2)(const ArkModContext* ctx, uint64_t handle, const char* uniform_name, float x, float y);
    ArkGraphicsPostStatus (*set_handle_uniform_vec4)(const ArkModContext* ctx, uint64_t handle, const char* uniform_name, float x, float y, float z, float w);
    ArkGraphicsPostStatus (*set_handle_uniform_int)(const ArkModContext* ctx, uint64_t handle, const char* uniform_name, int32_t value);
    ArkGraphicsPostStatus (*set_handle_uniform_texture)(const ArkModContext* ctx, uint64_t handle, const char* uniform_name, const char* vfs_path);
    ArkGraphicsPostStatus (*rasterize_rich_text_to_sprite)(const ArkModContext* ctx, uint64_t handle, const ArkRichTextDesc* desc, uint32_t* out_pixel_w, uint32_t* out_pixel_h);
    ArkGraphicsPostStatus (*register_renderer_recreated_callback)(const ArkModContext* ctx, ArkRendererRecreatedFn cb, void* user_data, uint64_t* out_token);
    ArkGraphicsPostStatus (*unregister_renderer_recreated_callback)(const ArkModContext* ctx, uint64_t token);
    void (*unregister_mod)(const char* mod_id);
    ArkGraphicsPostStatus (*post_attach)(const ArkModContext* ctx, uint64_t scene_h, int32_t z_order, uint32_t requested_mask, uint32_t* out_supported_mask, uint64_t* out_pass_id);
    ArkGraphicsPostStatus (*post_update)(const ArkModContext* ctx, uint64_t pass_id, const ArkPostProcessState* state, bool discontinuity);
    ArkGraphicsPostStatus (*post_release)(const ArkModContext* ctx, uint64_t pass_id);
    ArkGraphicsPostStatus (*set_handle_color)(const ArkModContext* ctx, uint64_t handle, uint8_t r, uint8_t g, uint8_t b);
    ArkGraphicsPostStatus (*set_node_grab_pass_enabled)(const ArkModContext* ctx, uint64_t handle, bool enabled);
    uint64_t (*get_renderer_generation)(void);
    ArkGraphicsPostStatus (*set_node_order)(const ArkModContext* ctx, uint64_t handle, int32_t local_z, float global_z, uint32_t camera_mask);
    ArkGraphicsPostStatus (*post_attach_with_filters)(const ArkModContext* ctx, uint64_t scene_h, int32_t z_order, uint32_t requested_mask, const char* depth_fragment, const char* flow_fragment, const char* temporal_fragment, uint32_t* out_supported_mask, uint64_t* out_pass_id);
} ArkGraphicsPostAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_GRAPHICS_POST_API_H */
