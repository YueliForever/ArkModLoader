#ifndef ARK_PARTNER_API_H
#define ARK_PARTNER_API_H

/* AUTO-GENERATED from sdk/idl/partners.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_PARTNER_API_MOD_ID "ark"
#define ARK_PARTNER_API_NAME "partners"
#define ARK_PARTNER_API_VERSION 0x00010001u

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
} ArkPartnerSkillAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_PARTNER_API_H */
