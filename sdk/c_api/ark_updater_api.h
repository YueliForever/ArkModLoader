#ifndef ARK_UPDATER_API_H
#define ARK_UPDATER_API_H

/* AUTO-GENERATED from sdk/idl/updater.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_UPDATER_API_MOD_ID "ark"
#define ARK_UPDATER_API_NAME "updater"
#define ARK_UPDATER_API_VERSION 0x00010000u

typedef struct ArkUpdaterStatus {
    uint32_t struct_size;
    uint32_t progress_percent;
    uint32_t current_version_code;
    uint32_t available_version_code;
    uint8_t update_available;
    uint8_t busy;
    uint8_t requires_native_repack;
    uint8_t safe_mode;
    char state[64];
    char platform[32];
    char current_version[64];
    char available_version[64];
    char manifest_url[256];
    char mirror_url[256];
    char ios_handoff[32];
    char last_message[512];
    char last_output_path[512];
} ArkUpdaterStatus;

typedef struct ArkUpdaterAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*get_status)(ArkUpdaterStatus* out_status);
    bool (*configure)(const char* manifest_url, const char* public_key_hex, const char* mirror_url, const char* ios_handoff, char* out_err, size_t out_err_cap);
    bool (*configure_android_signing)(const char* keystore_path, const char* alias, const char* password, bool skip_sign, char* out_err, size_t out_err_cap);
    bool (*check_for_updates)(char* out_err, size_t out_err_cap);
    bool (*verify_manifest_blob)(const char* manifest_json, size_t manifest_len, const char* signature_hex, char* out_err, size_t out_err_cap);
    bool (*apply_update)(bool allow_downgrade, char* out_err, size_t out_err_cap);
    uint32_t (*cleanup_temp_packages)(void);
} ArkUpdaterAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_UPDATER_API_H */
