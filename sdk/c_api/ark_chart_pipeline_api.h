#ifndef ARK_CHART_PIPELINE_API_H
#define ARK_CHART_PIPELINE_API_H

/* AUTO-GENERATED from sdk/idl/chart_pipeline.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_CHART_PIPELINE_API_MOD_ID "ark"
#define ARK_CHART_PIPELINE_API_NAME "chart_pipeline"
#define ARK_CHART_PIPELINE_API_VERSION ((1u << 16) | 4u)
#define ARK_CHART_BUILD_CAP_AFF_PREPROCESS (1u << 0)
#define ARK_CHART_BUILD_CAP_TIMING_INJECT (1u << 1)
#define ARK_CHART_BUILD_CAP_SYNTHETIC_AST (1u << 2)
#define ARK_CHART_BUILD_CAP_LOGIC_INSPECT (1u << 3)
#define ARK_CHART_BUILD_CAP_DIRECT_NOTE_CTOR (1u << 4)
#define ARK_CHART_BUILD_CAP_HOT_REBUILD_BRIDGE (1u << 5)
#define ARK_LOGIC_NOTE_KIND_UNKNOWN 0u
#define ARK_LOGIC_NOTE_KIND_TAP 1u
#define ARK_LOGIC_NOTE_KIND_HOLD 2u
#define ARK_LOGIC_NOTE_KIND_ARC 3u
#define ARK_LOGIC_NOTE_KIND_ARCTAP 4u

typedef struct ArkTokenStreamOps {
    bool (*peek_token_text)(void* token_stream, char* out_buf, size_t buf_size);
    bool (*read_ident)(void* token_stream, const char* label, char* out_buf, size_t buf_size);
    bool (*read_int)(void* token_stream, const char* label, int32_t* out_val);
    bool (*read_float)(void* token_stream, const char* label, float* out_val);
    bool (*expect_lparen)(void* token_stream);
    bool (*expect_rparen)(void* token_stream);
    bool (*expect_comma)(void* token_stream);
    bool (*expect_semicolon)(void* token_stream);
} ArkTokenStreamOps;

typedef struct ArkTimingGroupProps {
    int32_t anglex_tenths;
    int32_t angley_tenths;
    uint8_t has_trace_color;
    uint8_t trace_r;
    uint8_t trace_g;
    uint8_t trace_b;
    uint8_t override_solid_arc_color;
    uint8_t reserved[3];
} ArkTimingGroupProps;

typedef struct ArkTimingInjectionEvent {
    int32_t timing_group;
    int32_t time_ms;
    float raw_bpm;
    float beats_per_bar;
    float scroll_speed;
} ArkTimingInjectionEvent;

typedef struct ArkChartTimeRange {
    int32_t start_ms;
    int32_t end_ms;
} ArkChartTimeRange;

typedef void* (*ArkNativeNoteParserFn)(void* token_stream, const char* keyword, const ArkTokenStreamOps* ops, void* user_data);
typedef bool (*ArkNativeDirectiveFn)(void* ast_chart, const char* keyword, const char* const* args, size_t arg_count, void* user_data);
typedef void (*ArkTimingGroupAttrFn)(void* ast_chart, int32_t group_index, const char* raw_attrs, ArkTimingGroupProps* io_props, void* user_data);
typedef void (*ArkLogicPreBuildFn)(void* logic_chart, void* ast_chart, uint32_t parse_mode, void* user_data);
typedef void (*ArkLogicPostBuildFn)(void* logic_chart, void* ast_chart, uint32_t parse_mode, void* user_data);
typedef void (*ArkChartLifetimeFn)(void* ptr, void* user_data);
typedef void (*ArkRenderArcTapBuiltFn)(void* render_arctap, void* logic_arctap, void* logic_chart, void* user_data);
typedef float (*ArkNoteOpacityFn)(void* logic_note, int32_t progress_z, uint8_t note_kind, void* user_data);
typedef bool (*ArkAffWriteFn)(const char* data, size_t len, void* write_ctx);
typedef bool (*ArkAffPreprocessFn)(const char* aff_text, size_t aff_len, ArkAffWriteFn write_out, void* write_ctx, void* user_data);

typedef struct ArkAffSourceInfo {
    uint32_t struct_size;
    int32_t difficulty;
    uint64_t scene_generation;
    uint64_t revision;
    const char* origin;
    const char* song_id;
    const char* aff_path;
} ArkAffSourceInfo;

typedef bool (*ArkAffSourcePreprocessFn)(const ArkAffSourceInfo* source, const char* aff_text, size_t aff_len, ArkAffWriteFn write_out, void* write_ctx, void* user_data);
typedef size_t (*ArkSkyRangesFn)(const char* song_id, int32_t last_note_ms, ArkChartTimeRange* out_ranges, size_t max_ranges, void* user_data);

typedef struct ArkLogicArcTapInfo {
    void* logic_arctap;
    int32_t time_ms;
    int32_t timing_group;
    float world_x;
} ArkLogicArcTapInfo;

typedef struct ArkChartBuildCaps {
    uint32_t struct_size;
    uint32_t capability_flags;
    uint32_t stage_flags;
    uint32_t reserved;
} ArkChartBuildCaps;

typedef struct ArkLogicNoteInfo {
    uint32_t struct_size;
    uint8_t note_kind;
    uint8_t is_skyline;
    uint8_t chart_is_mirror;
    uint8_t reserved;
    void* logic_note;
    void* parent_logic_arc;
    int32_t timing_group;
    int32_t start_time_ms;
    int32_t end_time_ms;
    uint32_t child_index;
    int32_t arc_color;
    float start_x;
    float end_x;
    float start_y;
    float end_y;
} ArkLogicNoteInfo;

typedef struct ArkLogicArcTapDetail {
    uint32_t struct_size;
    uint32_t child_index;
    void* logic_arctap;
    void* parent_logic_arc;
    int32_t time_ms;
    int32_t timing_group;
    int32_t parent_start_ms;
    int32_t parent_end_ms;
    int32_t parent_color;
    uint8_t parent_is_skyline;
    uint8_t chart_is_mirror;
    uint8_t reserved[2];
    float world_x;
    float world_y;
    float parent_start_x;
    float parent_end_x;
    float parent_start_y;
    float parent_end_y;
} ArkLogicArcTapDetail;

typedef struct ArkChartPipelineAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*is_ready)(void);
    bool (*set_extended_ast_mode)(const char* mod_id, bool enabled);
    uint64_t (*register_note_parser)(const char* mod_id, const char* keyword, ArkNativeNoteParserFn fn, void* user_data);
    uint64_t (*register_directive)(const char* mod_id, const char* keyword, ArkNativeDirectiveFn fn, void* user_data);
    uint64_t (*register_timinggroup_hook)(const char* mod_id, ArkTimingGroupAttrFn fn, void* user_data);
    uint64_t (*register_logic_pre_build)(const char* mod_id, int32_t priority, ArkLogicPreBuildFn fn, void* user_data);
    uint64_t (*register_logic_post_build)(const char* mod_id, int32_t priority, ArkLogicPostBuildFn fn, void* user_data);
    uint64_t (*register_ast_destroy)(const char* mod_id, ArkChartLifetimeFn fn, void* user_data);
    uint64_t (*register_chart_destroy)(const char* mod_id, ArkChartLifetimeFn fn, void* user_data);
    uint64_t (*register_render_arctap_hook)(const char* mod_id, ArkRenderArcTapBuiltFn fn, void* user_data);
    uint64_t (*register_note_opacity_hook)(const char* mod_id, ArkNoteOpacityFn fn, void* user_data);
    bool (*unregister_callback)(const char* mod_id, uint64_t handle);
    void (*unregister_mod)(const char* mod_id);
    bool (*set_ast_flag)(void* ast_chart, const char* flag_key, bool value);
    bool (*get_chart_flag)(void* logic_chart, const char* flag_key);
    bool (*set_note_props)(void* logic_chart, void* logic_note, const ArkTimingGroupProps* props);
    bool (*set_note_maya_hidden)(void* logic_chart, void* logic_note, bool hidden);
    bool (*set_note_arctap_scale_x)(void* logic_chart, void* logic_arctap, float scale_x);
    bool (*inject_timing_events)(void* logic_chart, const ArkTimingInjectionEvent* events, size_t count);
    bool (*resolve_note_position)(void* ast_lane_num, bool mirror, float* out_x, float* out_y, float* out_lane);
    void* (*parse_synthetic_aff)(const char* aff_text, uint32_t parse_mode);
    void (*destroy_synthetic_ast)(void* ast_chart);
    uint64_t (*register_aff_preprocessor)(const char* mod_id, int32_t priority, ArkAffPreprocessFn fn, void* user_data);
    uint64_t (*register_sky_ranges)(const char* mod_id, ArkSkyRangesFn fn, void* user_data);
    uint64_t (*register_aff_source_preprocessor)(const char* mod_id, int32_t priority, ArkAffSourcePreprocessFn fn, void* user_data);
    size_t (*get_logic_arctaps)(void* logic_chart, ArkLogicArcTapInfo* out_items, size_t max_count);
    bool (*get_build_caps)(ArkChartBuildCaps* out_caps);
    size_t (*get_logic_notes)(void* logic_chart, ArkLogicNoteInfo* out_items, size_t max_count);
    size_t (*get_logic_arctap_details)(void* logic_chart, ArkLogicArcTapDetail* out_items, size_t max_count);
} ArkChartPipelineAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_CHART_PIPELINE_API_H */
