#pragma once

/**
 * Native Partner Catalog & 7.3.1 CharacterManager Bridge (`LivePartnerCatalog`).
 *
 * Implements Scheme A (zero official-server risk):
 *   - Native custom-ID injection (150..199) into `char/characters.json` and
 *     Arcaea 7.3.1 `CharacterManager` is strictly gated to Offline / Offline-Sandbox / Community mode.
 *   - In Official Standard mode, custom catalog mounts are cleanly unmounted and
 *     `OnlineSyncIsolator` is disarmed (`isolation_set_custom_partner_active(false, -1)`).
 *   - When a custom partner is active in Offline / Community mode, arms defense-in-depth
 *     HTTP isolation (`isolation_set_custom_partner_active(true, native_id)`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY (ADR-005).
 */

#include "partner_store.hpp"
#include "ark_sdk.hpp"
#include "ark_runtime_services_api.h"
#include "ark_ui_tree_api.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ark_partners_ext {

class LivePartnerCatalog {
public:
    using SkillDescResolver = std::function<std::string(const StoredPartnerRecord&)>;

    ~LivePartnerCatalog() { unbind(); }

    void bind(const ark::sdk::HostClient* sdk,
              const ArkRuntimeServicesAPI* services,
              const ArkUiTreeAPI* ui_tree,
              PartnerStore* store,
              SkillDescResolver skill_desc_resolver = {});
    void unbind();

    [[nodiscard]] static bool is_injection_allowed(ArkSandboxMode sandbox,
                                                   ArkNetworkMode network,
                                                   bool native_catalog_toggle) noexcept;

    [[nodiscard]] static bool synthesize_characters_json(std::string_view original_json,
                                                         const std::vector<StoredPartnerRecord>& partners,
                                                         const PartnerGlobalToggles& toggles,
                                                         std::string& out_merged_json,
                                                         std::string* out_err = nullptr);

    bool rebuild_and_mount(ArkSandboxMode sandbox, ArkNetworkMode network);
    void on_gl_scene_ready(std::string_view scene_name,
                           bool user_data_ready,
                           ArkSandboxMode sandbox,
                           ArkNetworkMode network);
    void unmount_all();
    bool select_native_partner(int32_t native_id);
    bool restore_native_selection();
    [[nodiscard]] int32_t get_native_selected_partner() const;
    [[nodiscard]] std::optional<std::string> resolve_ability_description(const void* ability_ptr) const;
    void sync_partner_select_dialog_ui(void* dialog_self);
    void update_isolation_guard(ArkSandboxMode sandbox,
                                ArkNetworkMode network,
                                std::string_view selected_custom_id);

    [[nodiscard]] bool is_catalog_mounted() const noexcept;
    [[nodiscard]] bool is_community_symbols_ready() const noexcept;
    [[nodiscard]] bool is_init_character_hooked() const noexcept;
    [[nodiscard]] bool is_update_character_ui_hooked() const noexcept;
    [[nodiscard]] uint32_t injected_partner_count() const noexcept;
    [[nodiscard]] std::string last_merged_json_path() const;

private:
    bool sync_native_character_manager_locked(std::unique_lock<std::mutex>& lock,
                                              const std::vector<StoredPartnerRecord>& partners);
    void configure_character_instance_locked(void* character_self, const StoredPartnerRecord& rec);
    void configure_all_custom_characters_locked(void* char_mgr, const std::vector<StoredPartnerRecord>& partners);
    bool set_native_selection_locked(int32_t native_id);
    bool set_catalog_guard_locked(bool active);
    bool handle_init_character(void* character_self, int32_t character_id);
    void handle_set_owned_characters(void* char_mgr, const void* ids_vec_ptr);
    void handle_set_character_skill_id(void* character_self, const void* skill_id_str_ptr);
    void handle_update_character_ui(void* dialog_self);

    static bool detour_init_character(void* character_self, int32_t character_id);
    static void detour_set_owned_characters(void* char_mgr, const void* ids_vec_ptr);
    static void detour_set_character_skill_id(void* character_self, const void* skill_id_str_ptr);
    static void detour_update_character_ui(void* dialog_self);

    mutable std::mutex mutex_;
    const ark::sdk::HostClient* sdk_ = nullptr;
    const ArkRuntimeServicesAPI* services_ = nullptr;
    const ArkUiTreeAPI* ui_tree_ = nullptr;
    PartnerStore* store_ = nullptr;
    SkillDescResolver skill_desc_resolver_;

    uintptr_t fn_get_char_mgr_ = 0;
    uintptr_t fn_set_owned_chars_ = 0;
    uintptr_t fn_init_char_ = 0;
    uintptr_t fn_set_char_skill_id_ = 0;
    uintptr_t fn_update_char_ui_ = 0;
    size_t off_owned_ids_ = 0;
    size_t off_all_chars_ = 24;
    size_t off_selected_char_ = 0x58;
    size_t off_char_id_ = 12;
    size_t off_char_over_ = 0xAC;
    size_t off_char_frag_ = 0xB0;
    size_t off_char_prog_ = 0xB4;
    size_t off_char_level_ = 0xC0;
    size_t off_char_ability_ = 0xD0;
    size_t off_ability_world_only_ = 0x38;
    size_t off_ability_no_link_play_ = 0x3A;
    size_t off_dialog_current_char_ = 0x310;
    size_t off_dialog_name_label_ = 0x438;
    size_t off_dialog_second_name_label_ = 0x440;
    size_t off_dialog_skill_desc_label_ = 0x528;
    size_t off_dialog_illust_label_ = 0x5A0;

    ark::sdk::ScopedNativeHook init_char_hook_;
    ark::sdk::ScopedNativeHook set_owned_chars_hook_;
    ark::sdk::ScopedNativeHook set_char_skill_id_hook_;
    ark::sdk::ScopedNativeHook update_char_ui_hook_;
    ark::sdk::ScopedCodePatch offline_partner_ui_patch_;
    std::unordered_map<const void*, std::string> ability_to_partner_id_;
    std::unordered_set<std::string> mounted_scopes_;
    bool catalog_mounted_ = false;
    bool native_catalog_allowed_ = false;
    bool catalog_guard_requested_ = false;
    int32_t previous_official_id_ = 0;
    std::unordered_set<int32_t> added_owned_ids_;
    bool gl_ready_ = false;
    bool user_data_ready_ = false;
    bool pending_catalog_merge_ = false;
    bool pending_char_mgr_sync_ = false;
    uint32_t injected_count_ = 0;
    std::string cached_orig_json_;
    std::string merged_json_path_;
    void* last_dialog_raw_ = nullptr;
    int32_t last_dialog_patched_cid_ = -1;
    uint64_t last_dialog_patched_rev_ = 0;
    bool has_dialog_name_base_y_ = false;
    float dialog_name_base_y_ = 0.0f;
};

} // namespace ark_partners_ext
