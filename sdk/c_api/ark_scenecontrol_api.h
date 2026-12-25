#ifndef ARK_SCENECONTROL_API_H
#define ARK_SCENECONTROL_API_H

/* AUTO-GENERATED from sdk/idl/scenecontrol.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_SCENECONTROL_API_MOD_ID "ark"
#define ARK_SCENECONTROL_API_NAME "scenecontrol"
#define ARK_SCENECONTROL_API_VERSION 0x00010000u

typedef struct ArkScenecontrolStatus {
    uint32_t struct_size;
    uint8_t ready;
    uint8_t has_active_graph;
    uint8_t lua_compiler_available;
    uint8_t reserved0;
    uint32_t feature_flags;
    uint32_t required_context;
    uint32_t node_count;
    uint32_t controller_count;
    uint32_t runnable_controllers;
    uint32_t degraded_controllers;
    char active_source_id[128];
} ArkScenecontrolStatus;

typedef struct ArkArcpkgImportSummary {
    uint32_t struct_size;
    uint32_t level_count;
    uint32_t pack_count;
    uint32_t difficulty_count;
    uint8_t has_lua_scenecontrol;
    uint8_t has_compiled_scenecontrol;
    uint8_t reserved0;
    uint8_t reserved1;
    char first_song_id[128];
    char first_output_dir[512];
} ArkArcpkgImportSummary;

typedef struct ArkScenecontrolAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*is_ready)(void);
    bool (*get_status)(ArkScenecontrolStatus* out_status);
    bool (*is_arcpkg_file)(const char* archive_path);
    bool (*import_arcpkg)(const char* archive_path, const char* output_root, ArkArcpkgImportSummary* out_summary, char* out_err, size_t out_err_cap);
    bool (*lower_arccreate_aff)(const char* aff_text, size_t aff_len, const char* song_dir, char* out_native_aff, size_t out_cap, size_t* out_len, char* out_err, size_t out_err_cap);
    bool (*load_sc_json)(const char* source_id, const char* json_utf8, size_t json_len, uint32_t available_context, char* out_err, size_t out_err_cap);
    bool (*compile_lua_dir)(const char* source_id, const char* scenecontrol_dir, const char* chart_stem, const char* aff_text, size_t aff_len, uint32_t available_context, bool export_sc_json, char* out_json, size_t out_json_cap, size_t* out_json_len, char* out_err, size_t out_err_cap);
    bool (*sample_active)(double timing_ms, double score, double combo, double bpm, bool is_mirror_on);
    void (*reset_active)(bool reset_random);
    void (*clear_active)(void);
    void (*unregister_mod)(const char* mod_id);
} ArkScenecontrolAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_SCENECONTROL_API_H */
