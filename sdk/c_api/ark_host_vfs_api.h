#ifndef ARK_HOST_VFS_API_H
#define ARK_HOST_VFS_API_H

/* AUTO-GENERATED from sdk/idl/host_vfs.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Layered Host Virtual File System ModBus service (`"ark"`, `"vfs"`, ADR-005).
 * Discovered via `host->import_mod_api("ark", "vfs", ARK_HOST_VFS_API_VERSION, &exp)`.
 */

#define ARK_HOST_VFS_API_MOD_ID "ark"
#define ARK_HOST_VFS_API_NAME "vfs"
#define ARK_HOST_VFS_API_VERSION 0x00010002u

typedef bool (*ArkVfsAssetVisitor)(const char* virtual_path, void* user_data);

typedef struct ArkVfsRewriteRuleSpec {
    uint32_t struct_size;
    int32_t priority;
    uint32_t match_mode;
    uint32_t reserved;
    const char* scope;
    const char* pattern;
    const char* target;
    const char* const* excludes;
    size_t exclude_count;
    const char* const* scene_filters;
    size_t scene_filter_count;
} ArkVfsRewriteRuleSpec;

typedef struct ArkHostVfsAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*mount_file)(const ArkModContext* ctx, int32_t priority, const char* virtual_path, const char* host_file_path);
    bool (*mount_directory)(const ArkModContext* ctx, int32_t priority, const char* virtual_prefix, const char* host_dir_path);
    void (*unmount_mod)(const ArkModContext* ctx);
    bool (*mount_file_scoped)(const ArkModContext* ctx, const char* sub_owner, int32_t priority, const char* virtual_path, const char* host_file_path);
    void (*unmount_scoped)(const ArkModContext* ctx, const char* sub_owner);
    bool (*mount_directory_scoped)(const ArkModContext* ctx, const char* sub_owner, int32_t priority, const char* virtual_prefix, const char* host_dir_path);
    bool (*unmount_directory)(const ArkModContext* ctx, const char* virtual_prefix);
    uint64_t (*add_rewrite_rule)(const ArkModContext* ctx, const ArkVfsRewriteRuleSpec* spec, char* out_err, size_t out_err_cap);
    bool (*remove_rewrite_rule)(const ArkModContext* ctx, uint64_t rule_id);
    size_t (*clear_rewrite_scope)(const ArkModContext* ctx, const char* sub_owner);
    size_t (*list_assets)(const char* virtual_prefix, bool recursive, bool include_apk, bool include_vfs, ArkVfsAssetVisitor visitor, void* user_data);
} ArkHostVfsAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_HOST_VFS_API_H */
