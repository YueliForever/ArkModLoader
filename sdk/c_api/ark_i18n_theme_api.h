#ifndef ARK_I18N_THEME_API_H
#define ARK_I18N_THEME_API_H

/* AUTO-GENERATED from sdk/idl/i18n_theme.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_I18N_THEME_API_MOD_ID "ark"
#define ARK_I18N_THEME_API_NAME "i18n_theme"
#define ARK_I18N_THEME_API_VERSION 0x00010000u

typedef struct ArkI18nThemeAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*is_ready)(void);
    bool (*is_mo_hooked)(void);
    bool (*is_bin_loc_hooked)(void);
    void (*set_locale)(const char* locale);
    bool (*set_translation)(const char* mod_id, const char* locale, const char* key, const char* value, int32_t priority);
    bool (*load_mo_bytes)(const char* mod_id, const char* locale, const uint8_t* data, size_t size, int32_t priority);
    bool (*lookup_translation)(const char* key, char* out_buf, size_t out_cap);
    bool (*register_font_override)(const char* mod_id, const char* target_vfs_path, const char* host_file_path, int32_t priority);
    bool (*activate_theme)(const char* theme_id);
    bool (*deactivate_theme)(void);
    void (*unregister_mod)(const char* mod_id);
} ArkI18nThemeAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_I18N_THEME_API_H */
