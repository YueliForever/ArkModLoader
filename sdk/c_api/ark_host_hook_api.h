#ifndef ARK_HOST_HOOK_API_H
#define ARK_HOST_HOOK_API_H

/* AUTO-GENERATED from sdk/idl/host_hook.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Layered Host Native Hooking & RTTI ModBus service (`"ark"`, `"hook"`, ADR-004).
 * Discovered via `host->import_mod_api("ark", "hook", ARK_HOST_HOOK_API_VERSION, &exp)`.
 */

#define ARK_HOST_HOOK_API_MOD_ID "ark"
#define ARK_HOST_HOOK_API_NAME "hook"
#define ARK_HOST_HOOK_API_VERSION 0x00010001u

typedef struct ArkHostHookAPI {
    uint32_t api_version;
    uint32_t struct_size;

    uintptr_t (*get_host_image_base)(const ArkModContext* ctx);
    uintptr_t (*get_module_base)(const ArkModContext* ctx, const char* module_name);
    void* (*find_module_symbol)(const ArkModContext* ctx, const char* module_name, const char* symbol_name);
    bool (*resolve_rtti_class)(const ArkModContext* ctx, const char* rtti_name, ArkRttiClassInfo* out_info);
    size_t (*get_rtti_class_count)(const ArkModContext* ctx);
    size_t (*find_rtti_classes_with_prefix)(const ArkModContext* ctx, const char* prefix, ArkRttiClassVisitor visitor, void* user_data);
    bool (*is_rtti_derived_from)(const ArkModContext* ctx, const char* derived_name, const char* base_name);
    bool (*read_pristine_bytes)(const ArkModContext* ctx, uintptr_t target_addr, uint8_t* out_buf, size_t len);
    bool (*hook_vtable_slot)(const ArkModContext* ctx, void** vtable_slot_addr, void* detour_fn, int32_t priority, ArkHookResult* out_result);
    bool (*hook_inline_verified)(const ArkModContext* ctx, uintptr_t rva_or_addr, bool is_rva, const uint8_t* expected_16_bytes, void* detour_fn, int32_t priority, ArkHookResult* out_result);
    bool (*unhook_native)(const ArkModContext* ctx, uint64_t hook_handle);
    size_t (*unhook_mod_all)(const ArkModContext* ctx);
    bool (*is_vtable_hooking_available)(void);
    bool (*is_inline_hooking_available)(void);
    bool (*is_code_patching_available)(void);
    bool (*get_aot_bridge_status)(ArkAotBridgeStatus* out_status);
} ArkHostHookAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_HOST_HOOK_API_H */
