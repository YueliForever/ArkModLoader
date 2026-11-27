#ifndef ARK_LIVE_ART_API_H
#define ARK_LIVE_ART_API_H

/* AUTO-GENERATED from sdk/idl/live_art.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_LIVE_ART_API_MOD_ID "ark"
#define ARK_LIVE_ART_API_NAME "live_art"
#define ARK_LIVE_ART_API_VERSION 0x00010001u

typedef struct ArkLiveArtTilt {
    float x;
    float y;
    float z;
} ArkLiveArtTilt;

typedef void* (*ArkLiveArtPluginCreateFn)(void* parent_cocos_node, const char* model_path, const char* config_json, void* user_data);
typedef void (*ArkLiveArtPluginDestroyFn)(void* instance, void* user_data);
typedef void (*ArkLiveArtPluginUpdateFn)(void* instance, float dt, const ArkLiveArtTilt* tilt, void* user_data);
typedef bool (*ArkLiveArtPluginSetExprFn)(void* instance, const char* expr_name, void* user_data);
typedef bool (*ArkLiveArtPluginTriggerMotionFn)(void* instance, const char* motion_name, float intensity, void* user_data);

typedef struct ArkLiveArtBackendDriver {
    const char* backend_name;
    ArkLiveArtPluginCreateFn create;
    ArkLiveArtPluginDestroyFn destroy;
    ArkLiveArtPluginUpdateFn update;
    ArkLiveArtPluginSetExprFn set_expression;
    ArkLiveArtPluginTriggerMotionFn trigger_motion;
    void* user_data;
} ArkLiveArtBackendDriver;

typedef struct ArkLiveArtSimplePart {
    const char* id;
    const char* texture;
    float breath_amp_y;
    uint32_t reserved;
} ArkLiveArtSimplePart;

typedef struct ArkLiveArtSimpleExpr {
    const char* name;
    const char* part_id;
    const char* texture;
} ArkLiveArtSimpleExpr;

typedef struct ArkLiveArtSimpleSpawnSpec {
    float x;
    float y;
    float scale_x;
    float scale_y;
    int32_t z_order;
    uint32_t reserved;
    const ArkLiveArtSimplePart* parts;
    size_t part_count;
    const ArkLiveArtSimpleExpr* expressions;
    size_t expression_count;
} ArkLiveArtSimpleSpawnSpec;

typedef struct ArkLiveArtAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*is_ready)(void);
    void (*get_tilt)(ArkLiveArtTilt* out_tilt);
    void (*set_synthetic_tilt)(float x, float y, float z, bool enabled);
    void* (*create_sprite_3d)(const char* model_vfs_path);
    bool (*register_backend)(const char* mod_id, const ArkLiveArtBackendDriver* driver);
    bool (*unregister_backend)(const char* mod_id, const char* backend_name);
    void (*unregister_mod)(const char* mod_id);
    uint64_t (*spawn_layered)(const char* owner_mod_id, uint64_t parent_handle, const ArkLiveArtSimpleSpawnSpec* spec);
    bool (*destroy_instance)(const char* owner_mod_id, uint64_t art_handle);
    bool (*set_expression)(uint64_t art_handle, const char* expression_name);
    bool (*trigger_motion)(uint64_t art_handle, const char* motion_name, float intensity);
} ArkLiveArtAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_LIVE_ART_API_H */
