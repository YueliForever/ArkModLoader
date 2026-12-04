#ifndef ARK_MODES_API_H
#define ARK_MODES_API_H

/* AUTO-GENERATED from sdk/idl/modes.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_MODES_API_MOD_ID "ark"
#define ARK_MODES_API_NAME "modes"
#define ARK_MODES_API_MODIFIER_VISITOR_VERSION 0x00010001u
#define ARK_MODES_API_VERSION 0x00010002u

typedef void (*ArkActiveModifierVisitor)(const char* modifier_id, void* user_data);

typedef enum ArkModifierCategory {
    ARK_MOD_CAT_VISUAL = 0,
    ARK_MOD_CAT_CHART = 1,
    ARK_MOD_CAT_TIMING = 2,
    ARK_MOD_CAT_GAUGE = 3,
    ARK_MOD_CAT_ASSIST = 4,
    ARK_MOD_CAT_CHALLENGE = 5
} ArkModifierCategory;

typedef enum ArkCourseGaugeMode {
    ARK_COURSE_GAUGE_NORMAL = 0,
    ARK_COURSE_GAUGE_HARD = 1,
    ARK_COURSE_GAUGE_TEMPEST = 2,
    ARK_COURSE_GAUGE_FATALIS = 3,
    ARK_COURSE_GAUGE_CARRYOVER = 4
} ArkCourseGaugeMode;

typedef struct ArkCourseRunSnapshot {
    bool active;
    bool completed;
    bool failed;
    uint64_t run_id;
    int32_t stage_index;
    int32_t stage_count;
    float current_hp;
    int32_t total_score;
    int32_t max_combo;
    int32_t total_max_pure;
    int32_t total_pure;
    int32_t total_far;
    int32_t total_lost;
    char course_id[128];
    char current_song_id[128];
    int32_t current_difficulty;
} ArkCourseRunSnapshot;

typedef struct ArkReplayModifierConfig {
    const char* modifier_id;
    const char* key;
    const char* value;
} ArkReplayModifierConfig;

typedef struct ArkModesAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*is_ready)(void);
    bool (*is_course_scene_active)(void);
    bool (*set_modifier_enabled)(const char* modifier_id, bool enabled, bool replace_conflicts);
    bool (*is_modifier_enabled)(const char* modifier_id);
    size_t (*active_modifier_count)(void);
    bool (*has_gameplay_affecting_modifiers)(void);
    bool (*set_modifier_config)(const char* modifier_id, const char* key, const char* value);
    bool (*get_modifier_config)(const char* modifier_id, const char* key, char* out_buf, size_t out_cap);
    size_t (*course_count)(void);
    bool (*start_course)(const char* course_id, uint64_t seed);
    bool (*abort_course)(void);
    bool (*get_active_course_run)(ArkCourseRunSnapshot* out_snapshot);
    void (*unregister_mod)(const char* mod_id);
    void (*visit_active_modifiers)(ArkActiveModifierVisitor visitor, void* user_data);
    bool (*begin_replay_modifiers)(const char* const* modifiers, size_t count, const ArkReplayModifierConfig* config, size_t config_count);
    void (*end_replay_modifiers)(void);
} ArkModesAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_MODES_API_H */
