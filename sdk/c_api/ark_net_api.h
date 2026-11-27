#ifndef ARK_NET_API_H
#define ARK_NET_API_H

/* AUTO-GENERATED from sdk/idl/net.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Layered Host & Community Network ModBus service (`"ark"`, `"net"`).
 * Discovered via `host->import_mod_api("ark", "net", ARK_NET_API_VERSION, &exp)`.
 * Provides native C++ mods with network mode management, CommunityServerProfile
 * configuration, backend prefix routing, official-vs-community server detection,
 * full HTTP requests with custom headers/redirects, and streaming disk downloads.
 */

#define ARK_NET_API_MOD_ID "ark"
#define ARK_NET_API_NAME "net"
#define ARK_NET_API_VERSION 0x00010000u

typedef struct ArkNetHeader {
    const char* name;
    const char* value;
} ArkNetHeader;

typedef struct ArkNetCommunityProfile {
    char id[64];
    char name[128];
    char api_origin[256];
    char auth_origin[256];
    char from_api_origin[256];
    char from_auth_origin[256];
    uint8_t allow_mod_endpoints;
    uint8_t allow_custom_song_scores;
    uint8_t allow_modified_gameplay_scores;
    uint8_t allow_cloud_sync_custom_songs;
    uint32_t _reserved;
} ArkNetCommunityProfile;

typedef struct ArkNetRequestSpec {
    const char* endpoint;
    const char* url;
    const char* method;
    const char* path;
    const char* body;
    size_t body_len;
    const ArkNetHeader* headers;
    uint32_t header_count;
    uint32_t connect_timeout_ms;
    uint32_t read_timeout_ms;
    uint32_t total_timeout_ms;
    uint32_t max_body_bytes;
    uint8_t follow_redirects;
    uint8_t max_redirects;
    uint8_t _pad[2];
    const char* download_path;
    const char* expected_sha256;
} ArkNetRequestSpec;

typedef struct ArkNetResponseView {
    uint64_t request_id;
    int32_t status;
    uint32_t header_count;
    const char* body;
    size_t body_len;
    const char* error;
    const char* final_url;
    const char* downloaded_path;
    const char* sha256;
    uint64_t bytes_received;
    const ArkNetHeader* headers;
} ArkNetResponseView;

typedef struct ArkNetServerInfo {
    ArkNetworkMode mode;
    uint8_t is_official;
    uint8_t has_community_profile;
    uint8_t _pad[2];
    char connected_url[512];
} ArkNetServerInfo;

typedef void (*ArkNetResponseCallback)(const ArkNetResponseView* response, void* user_data);
typedef void (*ArkNetProgressCallback)(uint64_t request_id, uint64_t bytes_received, int64_t total_bytes, void* user_data);

typedef struct ArkNetAPI {
    uint32_t api_version;
    uint32_t struct_size;

    ArkNetworkMode (*get_mode)(void);
    bool (*set_mode)(const char* owner_mod_id, ArkNetworkMode mode, char* err_buf, size_t err_cap);
    bool (*get_server_info)(ArkNetServerInfo* out_info);
    bool (*is_official_url)(const char* url);
    bool (*configure_community_server)(const char* owner_mod_id, const ArkNetCommunityProfile* profile, bool activate, char* err_buf, size_t err_cap);
    bool (*get_community_server)(ArkNetCommunityProfile* out_profile);
    bool (*clear_community_server)(const char* owner_mod_id);
    bool (*register_backend_route)(const char* owner_mod_id, const char* from_prefix, const char* to_prefix, char* err_buf, size_t err_cap);
    size_t (*clear_backend_routes)(const char* owner_mod_id);
    uint64_t (*request)(const char* owner_mod_id, const ArkNetRequestSpec* spec, ArkNetResponseCallback on_complete, ArkNetProgressCallback on_progress, void* user_data, char* err_buf, size_t err_cap);
    bool (*cancel_request)(const char* owner_mod_id, uint64_t request_id);
    void (*unregister_mod)(const char* owner_mod_id);
} ArkNetAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_NET_API_H */
