#pragma once

/**
 * Standalone First-Party Custom Partners & Polymorphic CharacterAbility Extension (`ark.partners`).
 *
 * 100% VTable hooks (zero inline patching; W^X safe on Android ARM64, Houdini, and iOS).
 * Exports `ArkPartnerSkillAPI` (`"ark:partners"` v1.2) onto ModBus and registers `ark.partners.*`.
 *
 * Subsystems:
 *   - `PartnerStore`: atomic Schema v1 persistence & isolated native ID allocation (150..199)
 *   - `LivePartnerCatalog`: `char/characters.json` synthesis, VFS mounting, Scheme A gating & isolation guard
 *   - `PartnerInteractionEngine`: Spine 4.2 coordination, hit-zone touch buttons, exclusive voice slot & drag calibration
 *   - `PartnerArchiveManager`: portable data-only `.arkpartner.zip` export & secure import
 *   - Multi-event Skill Mod engine + read-only Manager consent bridge
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 */

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark_sdk.hpp"
#include "ark_extension_lifetime.hpp"
#include "ark_gameplay_api.h"
#include "ark_partner_api.h"
#include "ark_platform_bridge_api.h"
#include "ark_runtime_services_api.h"
#include "ark_song_select_api.h"
#include "ark_ui_tree_api.h"

#include "live_partner_catalog.hpp"
#include "partner_archive.hpp"
#include "partner_interaction.hpp"
#include "partner_store.hpp"

namespace ark_partners_ext {

constexpr uint64_t kInvalidNodeHandle = 0;

struct PartnerVisualOverride {
    std::string owner_mod_id;
    int32_t official_partner_id = -1;
    std::string standing_art_path;
    std::string awakened_art_path;
    std::string icon_path;
    std::string cutin_image_path;
    std::string cutin_sfx_path;
    std::string display_name;
    std::string flavor_quote;
};

struct CustomPartnerSpec {
    std::string owner_mod_id;
    std::string id;
    std::string name;
    std::string title;
    std::string standing_art_path;
    std::string awakened_art_path;
    std::string icon_path;
    std::string cutin_image_path;
    std::string cutin_sfx_path;
    std::string skill_id;
    std::string skill_description;
    bool awakened = false;
    float frag_stat = 50.0f;
    float step_stat = 50.0f;
    float over_stat = 50.0f;
    std::string flavor_quote;
};

struct SkillRuntimeDecision {
    float hp_delta = 0.0f;
    bool fail_now = false;
    bool trigger_cutin = false;
    std::string cutin_caption;
    std::string cutin_image;
    std::string cutin_sfx;
};

struct CustomSkillSpec {
    std::string owner_mod_id;
    std::string id;
    std::string name;
    std::string description;
    ArkPartnerGaugeKind gauge_kind = ARK_GAUGE_NORMAL;
    float initial_hp = 0.0f;
    float max_hp = 100.0f;
    float clear_threshold = 70.0f;
    bool fail_on_zero = false;
    bool hide_lifebar = false;
    float max_pure_hp_delta = 0.0f;
    float pure_hp_delta = 0.0f;
    float far_hp_delta = 0.0f;
    float lost_hp_delta = 0.0f;
    float drain_hp_per_sec = 0.0f;
    float world_step_multiplier = 1.0f;

    /* v1.2 Multi-event & declarative config schema */
    bool requires_offline = true;
    int32_t combo_milestone_step = 0;
    float hp_threshold = 0.0f;
    uint32_t event_mask = 0xFFFFFFFFu;
    std::string config_schema_json;

    /* Native C-ABI callbacks */
    ArkSkillJudgeFn c_on_judge = nullptr;
    ArkSkillTickFn c_on_tick = nullptr;
    ArkPartnerSkillEventFn c_on_event = nullptr;
    void* c_user_data = nullptr;

    /* Retained Lua callbacks (released on overwrite/unregister/unload/shutdown) */
    ArkLuaCallbackRef lua_on_judge = ARK_INVALID_LUA_CALLBACK_REF;
    ArkLuaCallbackRef lua_on_tick = ARK_INVALID_LUA_CALLBACK_REF;
    ArkLuaCallbackRef lua_on_partner_selected = ARK_INVALID_LUA_CALLBACK_REF;
    ArkLuaCallbackRef lua_on_interact = ARK_INVALID_LUA_CALLBACK_REF;
    ArkLuaCallbackRef lua_on_gameplay_enter = ARK_INVALID_LUA_CALLBACK_REF;
    ArkLuaCallbackRef lua_on_combo_milestone = ARK_INVALID_LUA_CALLBACK_REF;
    ArkLuaCallbackRef lua_on_hp_threshold = ARK_INVALID_LUA_CALLBACK_REF;
    ArkLuaCallbackRef lua_on_gameplay_exit = ARK_INVALID_LUA_CALLBACK_REF;
    ArkLuaCallbackRef lua_on_settle = ARK_INVALID_LUA_CALLBACK_REF;
};

struct PartnerServiceStatus {
    bool background_char_hooked = false;
    bool ability_vtable_hooked = false;
    uint32_t hooked_ability_subclasses = 0;
    uint32_t visual_overrides_count = 0;
    uint32_t custom_partners_count = 0;
    uint32_t custom_skills_count = 0;
    std::string selected_custom_partner;
    std::string active_skill_id;
};

struct PartnerDisplayInfo {
    bool valid = false;
    bool is_custom = false;
    bool stats_enabled = false;
    int32_t official_partner_id = -1;
    std::string owner_mod_id;
    std::string partner_id;
    std::string display_name;
    std::string title;
    std::string flavor_quote;
    std::string skill_description;
    float frag_stat = 0.0f;
    float step_stat = 0.0f;
    float over_stat = 0.0f;
};

class StandalonePartnersExtension {
public:
    bool init(const ArkModContext* ctx, const ArkHostAPI* host);
    void detach_sources();
    void shutdown();

    void set_sandbox_mode(ArkSandboxMode mode) noexcept;

    bool register_override(PartnerVisualOverride spec);
    bool unregister_override(std::string_view owner_mod_id, int32_t official_partner_id);
    [[nodiscard]] std::optional<PartnerVisualOverride> get_override(int32_t official_partner_id) const;

    bool register_custom_partner(CustomPartnerSpec spec);
    bool unregister_custom_partner(std::string_view owner_mod_id, std::string_view partner_id);
    bool select_custom_partner(std::string_view partner_id);
    [[nodiscard]] std::string selected_custom_partner_id() const;
    [[nodiscard]] std::optional<CustomPartnerSpec> get_custom_partner(std::string_view partner_id) const;
    [[nodiscard]] std::vector<CustomPartnerSpec> list_custom_partners() const;

    bool register_skill(CustomSkillSpec spec);
    bool register_skill_v2(std::string_view owner_mod_id, const ArkPartnerSkillV2Spec& spec);
    bool unregister_skill(std::string_view owner_mod_id, std::string_view skill_id);
    bool set_active_skill(std::string_view skill_id);
    [[nodiscard]] std::string active_skill_id() const;
    [[nodiscard]] std::optional<CustomSkillSpec> get_skill(std::string_view skill_id) const;
    [[nodiscard]] std::vector<CustomSkillSpec> list_skills() const;
    [[nodiscard]] float active_world_step_multiplier() const;
    [[nodiscard]] std::optional<PartnerDisplayInfo> resolve_display_override(int32_t official_partner_id) const;
    [[nodiscard]] std::optional<PartnerDisplayInfo> resolve_selected_custom_display() const;
    [[nodiscard]] std::optional<PartnerDisplayInfo> resolve_active_display(int32_t official_partner_id = -1) const;
    bool apply_native_display(uint64_t root_handle, int32_t official_partner_id = -1);
    int32_t restore_native_display();

    /* v1.2 Persistent Store, Native Catalog, Interaction, Consent Bridge & Archive */
    bool create_partner_json(std::string_view partner_json,
                             std::string& out_id,
                             int32_t& out_native_id,
                             std::string* out_err = nullptr);
    bool update_partner_json(std::string_view partner_id,
                             std::string_view patch_json,
                             std::string* out_err = nullptr);
    bool delete_partner(std::string_view partner_id, std::string* out_err = nullptr);
    bool duplicate_partner(std::string_view source_id,
                           std::string_view new_name,
                           std::string& out_id,
                           int32_t& out_native_id,
                           std::string* out_err = nullptr);
    bool get_partner_json(std::string_view partner_id, std::string& out_json) const;
    std::string list_partners_json() const;
    bool set_partner_asset(std::string_view partner_id,
                           std::string_view slot,
                           std::string_view src_file_path,
                           std::string& out_rel_path,
                           std::string* out_err = nullptr);
    bool set_partner_transform(std::string_view partner_id,
                               std::string_view scene_key,
                               const PartnerTransform& tf);
    PartnerTransform get_partner_transform(std::string_view partner_id,
                                           std::string_view scene_key) const;
    bool set_global_toggles(const PartnerGlobalToggles& toggles);
    PartnerGlobalToggles get_global_toggles() const;
    bool reload_native_catalog();

    bool trigger_interaction(std::string_view partner_id,
                             std::string_view zone_id,
                             std::string_view scene_name);
    bool play_partner_voice(std::string_view partner_id, std::string_view voice_group);
    void stop_partner_voice();
    bool begin_drag_calibration(std::string_view partner_id, std::string_view scene_key);
    bool end_drag_calibration(bool commit);
    bool preview_partner_transform(std::string_view partner_id,
                                   std::string_view scene_key,
                                   const PartnerTransform& tf);

    bool set_partner_skill_binding(std::string_view partner_id,
                                   std::string_view mod_id,
                                   std::string_view skill_id,
                                   bool enabled,
                                   std::optional<std::string_view> config_json,
                                   std::string* out_err = nullptr);
    std::string get_skill_mod_status_json(std::string_view mod_id) const;
    bool request_manager_consent(std::string_view mod_id) const;

    bool export_partner_archive(std::string_view partner_id,
                                std::string_view dst_zip_path,
                                std::string& out_report_json,
                                std::string* out_err = nullptr);
    bool import_partner_archive(std::string_view src_zip_path,
                                std::string_view conflict_policy,
                                std::string& out_report_json,
                                std::string* out_err = nullptr);

    void on_gameplay_enter();
    void on_gameplay_exit();
    void on_note_judged(const ArkGameplayNoteJudgedEvent& ev);
    void on_settle(const ArkGameplaySettleEvent& ev);
    void on_frame_tick(float dt);
    bool trigger_cutin(std::string_view image_path,
                       std::string_view caption_utf8,
                       std::string_view sfx_path = {},
                       float duration_sec = 1.35f);

    std::optional<int32_t> query_native_gauge_type() const;
    std::optional<int32_t> query_native_gauge_visual() const;
    std::optional<float> query_native_extra_lost_damage() const;
    std::optional<float> query_native_drain_interval_sec() const;
    std::optional<std::string> query_native_ability_description(const void* ability_ptr) const;
    bool init_game_std_string(void* raw_24b, std::string_view value) const noexcept;
    void on_native_skill_banner_shown();
    std::string resolve_partner_skill_description(const StoredPartnerRecord& rec) const;

    void unregister_mod(std::string_view mod_id);
    [[nodiscard]] PartnerServiceStatus status() const;

    [[nodiscard]] const ArkHostAPI* host() const noexcept { return sdk_.host(); }
    [[nodiscard]] const ArkHostLuaBridgeAPI* lua_bridge() const noexcept { return sdk_.lua(); }
    [[nodiscard]] const ArkModContext* ctx() const noexcept { return sdk_.ctx(); }

private:
    struct PendingDecisionEffects {
        bool apply_hp = false;
        float target_hp = 0.0f;
        bool trigger_fail = false;
        bool trigger_cutin = false;
        std::string cutin_image;
        std::string cutin_caption;
        std::string cutin_sfx;
    };

    struct BoundSkillEntry {
        CustomSkillSpec skill;
        std::string effective_config_json;
    };

    void install_vtable_hooks();
    void uninstall_vtable_hooks();
    void log(ArkLogLevel level, std::string_view msg) const;
    void hydrate_custom_partners_from_store();
    void sync_native_selection();
    void refresh_selector(float dt);
    void sync_custom_partner_cache_entry(const StoredPartnerRecord& rec);
    std::vector<BoundSkillEntry> resolve_active_bound_skills_locked() const;
    std::string merge_skill_config_with_schema(std::string_view schema_json,
                                               std::string_view override_json) const;
    SkillRuntimeDecision dispatch_skill_event_single(const BoundSkillEntry& entry,
                                                     ArkPartnerSkillEventKind kind,
                                                     float dt,
                                                     const ArkSkillTickState& st,
                                                     std::string_view partner_id,
                                                     int32_t native_id,
                                                     std::string_view scene_name,
                                                     std::string_view zone_id,
                                                     bool cleared,
                                                     bool track_lost,
                                                     bool full_recall,
                                                     bool pure_memory) const;
    void dispatch_non_gameplay_skill_event(ArkPartnerSkillEventKind kind,
                                           std::string_view partner_id,
                                           std::string_view scene_name,
                                           std::string_view zone_id);

    PendingDecisionEffects apply_decision_locked(const SkillRuntimeDecision& dec, const CustomPartnerSpec* partner);
    void execute_decision_effects(const PendingDecisionEffects& fx);
    void refresh_vfs_mounts_for_override(const PartnerVisualOverride& ov);
    void clear_cutin_nodes();
    std::optional<CustomSkillSpec> resolve_effective_skill_locked() const;
    void release_skill_lua_callbacks(const CustomSkillSpec& sk) const;
    SkillRuntimeDecision invoke_skill_judge(const CustomSkillSpec& sk, const ArkSkillTickState& st) const;
    SkillRuntimeDecision invoke_skill_tick(const CustomSkillSpec& sk, float dt, const ArkSkillTickState& st) const;

    static void on_sandbox_changed_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_active_enter_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_active_exit_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_note_judged_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_settle_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_frame_tick_cb(float dt, void* ud);
    static void on_scene_init_cb(const ArkSceneEventInfo* ev, void* ud);
    static void on_scene_enter_cb(const ArkSceneEventInfo* ev, void* ud);
    static void on_scene_exit_cb(const ArkSceneEventInfo* ev, void* ud);
    void handle_scene_event(const ArkSceneEventInfo* ev, bool is_init);
    static void on_song_selection_changed_cb(const ArkSongSelection* sel, void* ud);

    ark::sdk::HostClient sdk_;
    ark::sdk::ScopedModApiExport api_export_;
    ark::sdk::SubscriptionBag subs_;
    const ArkGameplayAPI* gameplay_ = nullptr;
    const ArkUiTreeAPI* ui_tree_ = nullptr;
    const ArkRuntimeServicesAPI* services_ = nullptr;
    const ArkPlatformBridgeAPI* platform_ = nullptr;
    const ArkDispatchAPI* dispatch_ = nullptr;
    const ArkSongSelectAPI* song_select_ = nullptr;
    uint64_t song_select_sub_token_ = 0;

    PartnerStore store_;
    LivePartnerCatalog catalog_;
    PartnerInteractionEngine interaction_;
    PartnerArchiveManager archive_;

    std::vector<ark::sdk::ScopedNativeHook> hooks_;
    bool ability_vtable_hooked_ = false;
    bool cutin_vtable_hooked_ = false;
    uint32_t hooked_ability_subclasses_ = 0;

    std::atomic<ArkSandboxMode> sandbox_mode_{ARK_SANDBOX_STANDARD};
    std::atomic<bool> in_gameplay_{false};
    bool initial_selection_applied_ = false;
    int32_t last_observed_native_partner_ = -1;
    std::vector<std::pair<uint64_t, std::string>> display_scenes_;
    float selector_delay_ = 0;

    mutable std::mutex mutex_;
    std::unordered_map<int32_t, PartnerVisualOverride> overrides_;
    std::unordered_map<std::string, CustomPartnerSpec> custom_partners_;
    std::unordered_map<std::string, CustomSkillSpec> skills_;
    std::string selected_custom_partner_;
    std::string active_skill_id_;

    float live_hp_ = 0.0f;
    float live_max_hp_ = 100.0f;
    float elapsed_sec_ = 0.0f;
    bool skill_failed_ = false;
    int32_t last_combo_milestone_ = 0;
    bool hp_threshold_fired_ = false;

    mutable std::mutex cutin_mutex_;
    std::vector<uint64_t> cutin_nodes_;
    float cutin_remaining_sec_ = 0.0f;

    mutable std::mutex display_mutex_;
    std::unordered_map<uint64_t, std::string> patched_display_nodes_;
    std::unordered_map<uint64_t, std::string> applied_display_text_;
    uint64_t selector_caption_ = 0;
    uint64_t patched_display_root_ = kInvalidNodeHandle;
    std::string patched_display_owner_mod_;
};

ark::sdk::ExtensionCallGate<StandalonePartnersExtension>::Lease active_extension() noexcept;
void push_skill_tick_state_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ArkSkillTickState& st);
void push_skill_event_context_arg(ArkLuaCallContext* call,
                                  const ArkHostLuaBridgeAPI* lua,
                                  const ArkPartnerSkillEventContext& ev);
SkillRuntimeDecision parse_skill_decision_value(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ArkValue& val);
bool register_partners_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);
void unregister_partners_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);

} // namespace ark_partners_ext
