#ifndef ARK_PARTNER_API_H
#define ARK_PARTNER_API_H

/* AUTO-GENERATED from sdk/idl/partners.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_PARTNER_API_MOD_ID "ark"
#define ARK_PARTNER_API_NAME "partners"
#define ARK_PARTNER_API_VERSION 0x00010002u

typedef enum ArkPartnerGaugeKind {
    ARK_GAUGE_NORMAL = 0,
    ARK_GAUGE_EASY = 1,
    ARK_GAUGE_HARD = 2,
    ARK_GAUGE_TEMPEST = 3,
    ARK_GAUGE_FATALIS = 4,
    ARK_GAUGE_OVERLOAD = 5,
    ARK_GAUGE_CUSTOM = 6
} ArkPartnerGaugeKind;

typedef struct ArkPartnerVisualOverride {
    int32_t official_partner_id;
    const char* standing_art_path;
    const char* awakened_art_path;
    const char* icon_path;
    const char* cutin_image_path;
    const char* cutin_sfx_path;
    const char* display_name;
    const char* flavor_quote;
} ArkPartnerVisualOverride;

typedef struct ArkCustomPartnerSpec {
    const char* id;
    const char* name;
    const char* title;
    const char* standing_art_path;
    const char* awakened_art_path;
    const char* icon_path;
    const char* cutin_image_path;
    const char* cutin_sfx_path;
    const char* skill_id;
    const char* skill_description;
    int32_t awakened;
    float frag_stat;
    float step_stat;
    float over_stat;
} ArkCustomPartnerSpec;

typedef struct ArkCustomSkillSpec {
    const char* id;
    const char* name;
    const char* description;
    int32_t gauge_kind;
    float initial_hp;
    float max_hp;
    float clear_threshold;
    int32_t fail_on_zero;
    int32_t hide_lifebar;
    float max_pure_hp_delta;
    float pure_hp_delta;
    float far_hp_delta;
    float lost_hp_delta;
    float drain_hp_per_sec;
    float world_step_multiplier;
} ArkCustomSkillSpec;

typedef struct ArkSkillTickState {
    int32_t time_ms;
    float hp;
    float max_hp;
    int32_t score;
    int32_t combo;
    int32_t max_pure;
    int32_t pure;
    int32_t far;
    int32_t lost;
    int32_t last_judge_type;
    int32_t last_early_late;
    float elapsed_sec;
} ArkSkillTickState;

typedef struct ArkSkillDecision {
    float hp_delta;
    int32_t fail_now;
    int32_t trigger_cutin;
    const char* cutin_caption;
} ArkSkillDecision;

typedef void (*ArkSkillJudgeFn)(const ArkSkillTickState* state, ArkSkillDecision* out_decision, void* user_data);
typedef void (*ArkSkillTickFn)(float dt, const ArkSkillTickState* state, ArkSkillDecision* out_decision, void* user_data);

typedef struct ArkPartnerServiceStatus {
    int32_t background_char_hooked;
    int32_t ability_vtable_hooked;
    uint32_t hooked_ability_subclasses;
    uint32_t visual_overrides_count;
    uint32_t custom_partners_count;
    uint32_t custom_skills_count;
    char selected_custom_partner[128];
    char active_skill_id[128];
} ArkPartnerServiceStatus;

typedef struct ArkPartnerDisplayInfo {
    uint8_t valid;
    uint8_t is_custom;
    uint8_t stats_enabled;
    uint8_t reserved;
    int32_t official_partner_id;
    float frag_stat;
    float step_stat;
    float over_stat;
    char partner_id[128];
    char display_name[128];
    char flavor_quote[256];
    char skill_description[256];
} ArkPartnerDisplayInfo;

typedef struct ArkPartnerTransformSpec {
    uint32_t struct_size;
    float offset_x;
    float offset_y;
    float scale;
    float rotation;
} ArkPartnerTransformSpec;

typedef struct ArkPartnerGlobalToggles {
    uint32_t struct_size;
    uint8_t spine_enabled;
    uint8_t interaction_enabled;
    uint8_t voice_enabled;
    uint8_t lip_sync_enabled;
    uint8_t native_catalog_enabled;
    uint8_t reserved[3];
} ArkPartnerGlobalToggles;

typedef enum ArkPartnerSkillEventKind {
    ARK_PARTNER_EVENT_SELECTED = 0,
    ARK_PARTNER_EVENT_INTERACT = 1,
    ARK_PARTNER_EVENT_GAMEPLAY_ENTER = 2,
    ARK_PARTNER_EVENT_JUDGE = 3,
    ARK_PARTNER_EVENT_COMBO_MILESTONE = 4,
    ARK_PARTNER_EVENT_HP_THRESHOLD = 5,
    ARK_PARTNER_EVENT_TICK = 6,
    ARK_PARTNER_EVENT_GAMEPLAY_EXIT = 7,
    ARK_PARTNER_EVENT_SETTLE = 8
} ArkPartnerSkillEventKind;

typedef struct ArkPartnerSkillEventContext {
    uint32_t struct_size;
    uint32_t event_kind;
    float dt;
    int32_t native_partner_id;
    ArkSkillTickState tick_state;
    uint8_t cleared;
    uint8_t track_lost;
    uint8_t full_recall;
    uint8_t pure_memory;
    uint32_t reserved0;
    const char* partner_id;
    const char* scene_name;
    const char* zone_id;
    const char* config_json;
} ArkPartnerSkillEventContext;

typedef void (*ArkPartnerSkillEventFn)(const ArkPartnerSkillEventContext* ctx, ArkSkillDecision* out_decision, void* user_data);

typedef struct ArkPartnerSkillV2Spec {
    uint32_t struct_size;
    uint32_t event_mask;
    uint8_t requires_offline;
    uint8_t reserved0[3];
    int32_t combo_milestone_step;
    float hp_threshold;
    uint32_t reserved1;
    const ArkCustomSkillSpec* base;
    const char* config_schema_json;
    ArkPartnerSkillEventFn on_event;
    void* user_data;
} ArkPartnerSkillV2Spec;

typedef struct ArkPartnerSkillAPI {
    uint32_t api_version;
    uint32_t struct_size;

    void (*get_status)(ArkPartnerServiceStatus* out_status);
    int32_t (*register_override)(const char* owner_mod_id, const ArkPartnerVisualOverride* spec);
    int32_t (*unregister_override)(const char* owner_mod_id, int32_t official_partner_id);
    int32_t (*register_custom_partner)(const char* owner_mod_id, const ArkCustomPartnerSpec* spec);
    int32_t (*unregister_custom_partner)(const char* owner_mod_id, const char* partner_id);
    int32_t (*select_custom_partner)(const char* partner_id_or_null);
    int32_t (*register_skill)(const char* owner_mod_id, const ArkCustomSkillSpec* spec, ArkSkillJudgeFn on_judge, ArkSkillTickFn on_tick, void* user_data);
    int32_t (*unregister_skill)(const char* owner_mod_id, const char* skill_id);
    int32_t (*set_active_skill)(const char* skill_id_or_null);
    int32_t (*trigger_cutin)(const char* image_path, const char* caption_utf8, const char* sfx_path, float duration_sec);
    void (*unregister_mod)(const char* owner_mod_id);
    float (*get_active_world_step_multiplier)(void);
    bool (*get_display_override)(int32_t official_partner_id, ArkPartnerDisplayInfo* out_info);
    bool (*get_selected_custom_display)(ArkPartnerDisplayInfo* out_info);
    bool (*create_partner_json)(const char* partner_json, char* out_id_buf, size_t out_id_cap, int32_t* out_native_id, char* out_err, size_t out_err_cap);
    bool (*update_partner_json)(const char* partner_id, const char* patch_json, char* out_err, size_t out_err_cap);
    bool (*delete_partner)(const char* partner_id, char* out_err, size_t out_err_cap);
    bool (*duplicate_partner)(const char* source_partner_id, const char* new_name_or_null, char* out_id_buf, size_t out_id_cap, int32_t* out_native_id, char* out_err, size_t out_err_cap);
    bool (*get_partner_json)(const char* partner_id, char* out_json, size_t out_cap, size_t* out_len);
    bool (*list_partners_json)(char* out_json, size_t out_cap, size_t* out_len);
    bool (*set_partner_asset)(const char* partner_id, const char* asset_slot, const char* src_file_path, char* out_rel_buf, size_t out_rel_cap, char* out_err, size_t out_err_cap);
    bool (*set_partner_transform)(const char* partner_id, const char* scene_key, const ArkPartnerTransformSpec* spec);
    bool (*get_partner_transform)(const char* partner_id, const char* scene_key, ArkPartnerTransformSpec* out_spec);
    bool (*set_global_toggles)(const ArkPartnerGlobalToggles* toggles);
    bool (*get_global_toggles)(ArkPartnerGlobalToggles* out_toggles);
    bool (*reload_native_catalog)(void);
    bool (*trigger_interaction)(const char* partner_id_or_null, const char* zone_id_or_null, const char* scene_name_or_null);
    bool (*play_partner_voice)(const char* partner_id_or_null, const char* voice_group);
    void (*stop_partner_voice)(void);
    bool (*begin_drag_calibration)(const char* partner_id, const char* scene_key);
    bool (*end_drag_calibration)(bool commit);
    bool (*preview_partner_transform)(const char* partner_id, const char* scene_key, const ArkPartnerTransformSpec* spec);
    bool (*register_skill_v2)(const char* owner_mod_id, const ArkPartnerSkillV2Spec* spec);
    bool (*set_partner_skill_binding)(const char* partner_id, const char* mod_id, const char* skill_id, bool enabled, const char* config_json_or_null, char* out_err, size_t out_err_cap);
    bool (*get_skill_mod_status_json)(const char* mod_id, char* out_json, size_t out_cap, size_t* out_len);
    bool (*request_manager_consent)(const char* mod_id);
    bool (*export_partner_archive)(const char* partner_id, const char* dst_zip_path, char* out_report_json, size_t out_report_cap, char* out_err, size_t out_err_cap);
    bool (*import_partner_archive)(const char* src_zip_path, const char* conflict_policy, char* out_report_json, size_t out_report_cap, char* out_err, size_t out_err_cap);
} ArkPartnerSkillAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_PARTNER_API_H */
