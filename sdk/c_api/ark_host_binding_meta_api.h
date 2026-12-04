#ifndef ARK_HOST_BINDING_META_API_H
#define ARK_HOST_BINDING_META_API_H

/* AUTO-GENERATED from sdk/idl/host_binding_meta.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Import using `host->import_mod_api("ark", "binding_meta", ARK_HOST_BINDING_META_API_VERSION, &exp)`.
 * Class names and base name arrays are read-only and valid for the process lifetime.
 * A successful bridge status query reports ARK_AOT_BRIDGE_NONE on platforms with no active bridge.
 */

#define ARK_HOST_BINDING_META_API_MOD_ID "ark"
#define ARK_HOST_BINDING_META_API_NAME "binding_meta"
#define ARK_HOST_BINDING_META_API_VERSION 0x00010000u

typedef struct ArkHostBindingMetaAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*get_aot_bridge_status)(ArkAotBridgeStatus* out_status);
    bool (*query_class_metadata)(const ArkModContext* ctx, const char* rtti_name, ArkBindingClassMetadata* out_metadata);
} ArkHostBindingMetaAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_HOST_BINDING_META_API_H */
