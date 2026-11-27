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
#define ARK_HOST_VFS_API_VERSION 0x00010001u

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
} ArkHostVfsAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_HOST_VFS_API_H */
