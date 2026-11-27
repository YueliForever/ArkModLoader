#ifndef ARK_STORY_VN_API_H
#define ARK_STORY_VN_API_H

/* AUTO-GENERATED from sdk/idl/story_vn.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_STORY_VN_API_MOD_ID "ark"
#define ARK_STORY_VN_API_NAME "story_vn"
#define ARK_STORY_VN_API_VERSION 0x00010001u

typedef struct ArkNativeVnCommandEvent {
    const char* command_type;
    const char* entry_id;
    const char* text_or_arg;
    int32_t command_index;
    char* override_text_buf;
    size_t override_text_cap;
    bool text_overridden;
} ArkNativeVnCommandEvent;

typedef void (*ArkNativeVnCommandFn)(ArkNativeVnCommandEvent* event, void* user_data);

typedef struct ArkStoryVnStatus {
    bool story_hooks_installed;
    uint32_t hooked_vn_command_classes;
    bool browser_active;
    bool native_vn_active;
    uint32_t custom_routes;
    uint32_t custom_acts;
    uint32_t custom_entries;
    uint32_t dialogue_overrides;
    uint32_t vn_interceptors;
    uint32_t variables_count;
} ArkStoryVnStatus;

typedef struct ArkStoryVnAPI {
    uint32_t api_version;
    uint32_t struct_size;

    uint64_t (*register_vn_command_interceptor)(const char* mod_id, const char* command_filter, ArkNativeVnCommandFn cb, void* user_data);
    bool (*unregister_vn_command_interceptor)(uint64_t handle);
    bool (*register_dialogue_override)(const char* mod_id, const char* match_key, const char* replacement_utf8);
    void (*clear_mod_story_extensions)(const char* mod_id);
    bool (*set_var)(const char* key, const char* value);
    bool (*get_var)(const char* key, char* out_buf, size_t out_cap);
    bool (*set_post_game_return_entry)(const char* entry_id, int32_t segment_index);
    void (*clear_post_game_return)(void);
    bool (*get_status)(ArkStoryVnStatus* out_status);
    bool (*mount_native_vn_asset)(const char* mod_id, const char* asset_name, const char* host_file_path, int32_t priority);
    bool (*mount_native_vn_script)(const char* mod_id, const char* script_name, const char* host_file_path, int32_t priority);
    bool (*register_vn_script_override)(const char* mod_id, const char* target_script_name, const char* replacement_vfs_path);
} ArkStoryVnAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_STORY_VN_API_H */
