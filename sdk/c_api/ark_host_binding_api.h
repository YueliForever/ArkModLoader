#ifndef ARK_HOST_BINDING_API_H
#define ARK_HOST_BINDING_API_H

/* AUTO-GENERATED from sdk/idl/host_binding.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Layered Host Binding Profile & Code-Patch ModBus service (`"ark"`, `"binding"`, ADR-004).
 * Discovered via `host->import_mod_api("ark", "binding", ARK_HOST_BINDING_API_VERSION, &exp)`.
 */

#define ARK_HOST_BINDING_API_MOD_ID "ark"
#define ARK_HOST_BINDING_API_NAME "binding"
#define ARK_HOST_BINDING_API_VERSION 0x00010001u

typedef struct ArkHostBindingAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*has_verified_binding_profile)(void);
    bool (*query_symbol)(const ArkModContext* ctx, const char* key, ArkVerifiedSymbolInfo* out_info);
    bool (*query_vtable_slot)(const ArkModContext* ctx, const char* key, size_t* out_slot);
    bool (*query_struct_offset)(const ArkModContext* ctx, const char* key, size_t* out_offset);
    bool (*has_code_patch)(const ArkModContext* ctx, const char* patch_key);
    bool (*apply_code_patch)(const ArkModContext* ctx, const char* patch_key);
    bool (*restore_code_patch)(const ArkModContext* ctx, const char* patch_key);
    bool (*query_class_metadata)(const ArkModContext* ctx, const char* rtti_name, ArkBindingClassMetadata* out_metadata);
} ArkHostBindingAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_HOST_BINDING_API_H */
