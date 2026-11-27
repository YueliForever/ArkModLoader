#ifndef ARK_GRAPHICS_MEDIA_API_H
#define ARK_GRAPHICS_MEDIA_API_H

/* AUTO-GENERATED from sdk/idl/graphics_media.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_GRAPHICS_MEDIA_API_MOD_ID "ark"
#define ARK_GRAPHICS_MEDIA_API_NAME "graphics_media"
#define ARK_GRAPHICS_MEDIA_API_VERSION ((1u << 16) | 1u)

typedef struct ArkQuadVertex3D {
    float x;
    float y;
    float z;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
    float u;
    float v;
} ArkQuadVertex3D;

typedef enum ArkRenderPassStage {
    ARK_RENDER_PASS_PRE_FRAME = 0,
    ARK_RENDER_PASS_POST_FRAME = 1
} ArkRenderPassStage;

typedef void (*ArkRenderPassFn)(ArkRenderPassStage stage, float dt, void* user_data);

typedef struct ArkGraphicsMediaAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*is_ready)(void);
    bool (*compile_shader_source)(const char* key, const char* fragment_source);
    bool (*apply_shader_to_node)(void* cocos_node, const char* key);
    bool (*apply_screen_shader)(const char* key);
    bool (*clear_screen_shader)(void);
    bool (*set_node_uniform_float)(void* cocos_node, const char* uniform_name, float value);
    bool (*set_node_uniform_vec2)(void* cocos_node, const char* uniform_name, float x, float y);
    bool (*set_node_uniform_vec4)(void* cocos_node, const char* uniform_name, float x, float y, float z, float w);
    bool (*set_node_uniform_texture)(void* cocos_node, const char* uniform_name, const char* vfs_path);
    bool (*set_screen_uniform_float)(const char* uniform_name, float value);
    bool (*set_screen_uniform_vec2)(const char* uniform_name, float x, float y);
    bool (*set_screen_uniform_vec4)(const char* uniform_name, float x, float y, float z, float w);
    bool (*set_screen_uniform_texture)(const char* uniform_name, const char* vfs_path);
    bool (*set_sprite_quad_vertices)(void* cocos_sprite, const ArkQuadVertex3D verts[4]);
    bool (*get_sprite_quad_vertices)(void* cocos_sprite, ArkQuadVertex3D out_verts[4]);
    bool (*play_video)(const char* resource_id, int32_t offset_ms);
    bool (*set_track_display)(bool visible);
    bool (*mask_song_info)(bool masked);
    bool (*set_ui_group_opacity)(void* cocos_node, uint8_t opacity);
    uint64_t (*register_render_pass)(const char* mod_id, ArkRenderPassStage stage, int32_t priority, ArkRenderPassFn fn, void* user_data);
    bool (*unregister_render_pass)(const char* mod_id, uint64_t handle);
    void (*unregister_mod)(const char* mod_id);
    uint64_t (*play_video_on_node)(const char* mod_id, uint64_t parent_handle, const char* resource_id, int32_t offset_ms, int32_t z_order);
    bool (*apply_shader_to_handle)(uint64_t node_handle, const char* key);
    bool (*get_capabilities_status)(bool* out_video_ready, bool* out_shader_ready);
} ArkGraphicsMediaAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_GRAPHICS_MEDIA_API_H */
