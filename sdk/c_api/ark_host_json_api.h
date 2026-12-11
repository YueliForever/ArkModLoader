#ifndef ARK_HOST_JSON_API_H
#define ARK_HOST_JSON_API_H

/* AUTO-GENERATED from sdk/idl/host_json.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Layered Host RFC 8259 UTF-8 JSON ModBus service (`"ark"`, `"json"`, ADR-R4).
 * Discovered via `host->import_mod_api("ark", "json", ARK_HOST_JSON_API_VERSION, &exp)`.
 * Backed by `ark::core::json` with full `\uXXXX` UTF-16 surrogate pair decoding,
 * exact 64-bit integer support, nesting depth and value count limits.
 */

#define ARK_HOST_JSON_API_MOD_ID "ark"
#define ARK_HOST_JSON_API_NAME "json"
#define ARK_HOST_JSON_API_VERSION 0x00010000u

typedef struct ArkJsonDoc ArkJsonDoc;

typedef uint32_t ArkJsonNodeId;

#define ARK_JSON_INVALID_NODE ((ArkJsonNodeId)0u)

typedef enum ArkJsonKind {
    ARK_JSON_INVALID = 0,
    ARK_JSON_NULL = 1,
    ARK_JSON_BOOL = 2,
    ARK_JSON_NUMBER = 3,
    ARK_JSON_STRING = 4,
    ARK_JSON_ARRAY = 5,
    ARK_JSON_OBJECT = 6
} ArkJsonKind;

typedef struct ArkHostJsonAPI {
    uint32_t api_version;
    uint32_t struct_size;

    ArkJsonDoc* (*parse)(const char* utf8, size_t len, char* out_err, size_t err_cap);
    void (*destroy)(ArkJsonDoc* doc);
    ArkJsonNodeId (*root)(const ArkJsonDoc* doc);
    int32_t (*node_kind)(const ArkJsonDoc* doc, ArkJsonNodeId node);
    size_t (*size)(const ArkJsonDoc* doc, ArkJsonNodeId node);
    ArkJsonNodeId (*at_index)(const ArkJsonDoc* doc, ArkJsonNodeId node, size_t idx);
    ArkJsonNodeId (*find_key)(const ArkJsonDoc* doc, ArkJsonNodeId node, const char* key);
    bool (*as_bool)(const ArkJsonDoc* doc, ArkJsonNodeId node, bool* out_val);
    bool (*as_i64)(const ArkJsonDoc* doc, ArkJsonNodeId node, int64_t* out_val);
    bool (*as_f64)(const ArkJsonDoc* doc, ArkJsonNodeId node, double* out_val);
    bool (*as_string_view)(const ArkJsonDoc* doc, ArkJsonNodeId node, ArkStringView* out_sv);
    bool (*escape_string)(const char* utf8, size_t len, char* out_buf, size_t cap, size_t* out_len);
} ArkHostJsonAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_HOST_JSON_API_H */
