#ifndef ARK_CAPABILITIES_API_H
#define ARK_CAPABILITIES_API_H

/* AUTO-GENERATED from sdk/idl/capabilities.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Extensible String Capability IDs ModBus service (`"ark"`, `"capabilities"`, ADR-004).
 * Discovered via `host->import_mod_api("ark", "capabilities", ARK_CAPABILITIES_API_VERSION, &exp)`.
 * Preserves `ArkCapabilityFlags` (32-bit) strictly as a compatibility projection.
 */

#define ARK_CAPABILITIES_API_MOD_ID "ark"
#define ARK_CAPABILITIES_API_NAME "capabilities"
#define ARK_CAPABILITIES_API_VERSION 0x00010000u
#define ARK_CAP_ID_VFS_OVERLAY "ark.cap.vfs_overlay"
#define ARK_CAP_ID_HUD_OVERLAY "ark.cap.hud_overlay"
#define ARK_CAP_ID_CUSTOM_CHART "ark.cap.custom_chart"
#define ARK_CAP_ID_TIMELINE_CONTROL "ark.cap.timeline_control"
#define ARK_CAP_ID_ANOMALY_VISUAL "ark.cap.anomaly_visual"
#define ARK_CAP_ID_STORY_SCRIPT "ark.cap.story_script"
#define ARK_CAP_ID_LOCAL_IPC "ark.cap.local_ipc"
#define ARK_CAP_ID_AUDIO_CONTROL "ark.cap.audio_control"
#define ARK_CAP_ID_SONG_SELECT "ark.cap.song_select"
#define ARK_CAP_ID_NET_OBSERVE "ark.cap.net_observe"
#define ARK_CAP_ID_NET_ROUTE "ark.cap.net_route"
#define ARK_CAP_ID_NATIVE_HOOK "ark.cap.native_hook"
#define ARK_CAP_ID_PLATFORM_UI "ark.cap.platform_ui"
#define ARK_CAP_ID_FILE_IMPORT "ark.cap.file_import"
#define ARK_CAP_ID_COMMUNITY_SERVER "ark.cap.community_server"
#define ARK_CAP_ID_ENGINE_REFLECT "ark.cap.engine_reflect"

typedef bool (*ArkCapabilityIdVisitor)(const char* capability_id, void* user_data);

typedef struct ArkCapabilitiesAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*has_mod_capability_id)(const ArkModContext* ctx, const char* capability_id);
    size_t (*list_mod_capability_ids)(const ArkModContext* ctx, ArkCapabilityIdVisitor visitor, void* user_data);
    uint32_t (*get_legacy_capability_mask)(const ArkModContext* ctx);
    bool (*normalize_capability_id)(const char* name_or_id, char* out_buf, size_t out_cap);
    uint32_t (*capability_id_to_legacy_flag)(const char* capability_id);
    const char* (*legacy_flag_to_capability_id)(uint32_t single_flag);
    bool (*is_high_risk_capability_id)(const char* capability_id);
    bool (*is_offline_sandbox_capability_id)(const char* capability_id);
} ArkCapabilitiesAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_CAPABILITIES_API_H */
