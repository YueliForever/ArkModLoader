#pragma once

/**
 * Single-Writer Persistent Partner Repository (`extensions/partners/partner_store.*`).
 *
 * Layout under `<root_dir>/`:
 *   - `index.json`                 (custom_id <-> native_id [150..199], selected_id, global toggles)
 *   - `<partner_id>/partner.json`  (Schema v1 record)
 *   - `<partner_id>/assets/...`    (standing, awakened, icon, cutin)
 *   - `<partner_id>/spine/...`     (Spine 4.2.43 .json / .atlas / .png textures)
 *   - `<partner_id>/voices/...`    (Voice clips .ogg / .wav / .mp3)
 *   - `_merged/characters.json`    (Synthesized native characters.json for LivePartnerCatalog)
 *
 * Compiles strictly against `sdk/c_api/` + C++20 stdlib ONLY (ADR-005).
 */

#include "partner_json.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ark_partners_ext {

// Arcaea 7.3.x CharacterManager::init() iterates IDs 0..199 (official IDs use 0..102).
// Custom partner native slots live cleanly in [150..199] so native Character::create(id)
// and PartnerSelectDialog materialize genuine Character objects with zero official collisions.
constexpr int32_t kPartnerNativeIdMin = 150;
constexpr int32_t kPartnerNativeIdMax = 199;

std::string normalize_scene_key(std::string_view key);

struct PartnerTransform {
    float offset_x = 0.0f;
    float offset_y = 0.0f;
    float scale = 1.0f;
    float rotation = 0.0f;
};

struct PartnerIconCrop {
    std::string source = "standing";
    float cx = 0.5f;
    float cy = 0.5f;
    float scale = 1.0f;
};

struct PartnerHitZone {
    std::string id;
    float x = 0.26f;
    float y = 0.28f;
    float w = 0.48f;
    float h = 0.42f;
    std::string motion;
    std::string voice_group;
    uint32_t cooldown_ms = 1200;
};

struct PartnerDynamicArtConfig {
    bool enabled = false;
    std::string backend = "none"; // "none" | "spine" | "layered" | "flipbook" | "sprite3d" | "external"
    std::string spine_model_rel;
    std::string spine_atlas_rel;
    std::string spine_model_uncap_rel;
    std::string spine_atlas_uncap_rel;
    float spine_scale = 0.25f;
    std::string spine_skin;
    std::string spine_skin_uncap;
    bool two_color_tint = false;
    bool lip_sync = false;

    std::string anim_idle = "idle";
    std::string anim_greeting = "greeting";
    std::string anim_select = "greeting";
    std::vector<std::string> anim_tap;
    std::string anim_result_clear = "result_clear";
    std::string anim_result_fail = "result_fail";

    bool touch_enabled = true;
    bool voice_enabled = true;
    uint32_t cooldown_ms = 1200;
    float song_select_voice_chance = 0.35f;
    uint32_t song_select_voice_cooldown_ms = 2500;
    bool game_start_voice_enabled = true;
    std::vector<PartnerHitZone> hit_zones;
};

struct PartnerSkillBinding {
    std::string mod_id;
    std::string skill_id;
    bool enabled = true;
    std::string config_json = "{}";
};

struct StoredPartnerRecord {
    int32_t schema_version = 1;
    std::string id;
    int32_t native_id = 0;
    std::string owner_mod_id = "ark.partners";
    std::string name;
    std::string title;
    std::string description;
    std::string flavor_quote;
    std::string skill_description;
    bool awakened = false;
    int32_t char_type = 0;
    float frag_stat = 50.0f;
    float step_stat = 50.0f;
    float over_stat = 50.0f;

    std::string standing_art;
    std::string awakened_art;
    std::string icon;
    PartnerIconCrop icon_crop;
    std::string cutin_image;
    std::string cutin_sfx;

    PartnerDynamicArtConfig dynamic_art;
    std::map<std::string, std::vector<std::string>> voices;
    std::map<std::string, PartnerTransform> transforms;
    std::vector<PartnerSkillBinding> skill_bindings;
    uint64_t revision = 1;
};

struct PartnerGlobalToggles {
    bool spine_enabled = true;
    bool interaction_enabled = true;
    bool voice_enabled = true;
    bool lip_sync_enabled = true;
    bool native_catalog_enabled = true;
};

class PartnerStore {
public:
    bool open(const std::filesystem::path& root_dir, std::string* out_err = nullptr);
    void close();
    [[nodiscard]] bool is_open() const noexcept;
    [[nodiscard]] std::filesystem::path root_dir() const;
    [[nodiscard]] std::filesystem::path partner_dir(std::string_view partner_id) const;
    [[nodiscard]] std::filesystem::path resolve_asset_path(const StoredPartnerRecord& rec,
                                                           std::string_view rel_or_abs) const;

    bool create_from_json(std::string_view partner_json,
                          StoredPartnerRecord& out_record,
                          std::string* out_err = nullptr);
    bool update_from_json(std::string_view partner_id,
                          std::string_view patch_json,
                          StoredPartnerRecord& out_record,
                          std::string* out_err = nullptr);
    bool upsert_record(StoredPartnerRecord record,
                       StoredPartnerRecord* out_saved = nullptr,
                       std::string* out_err = nullptr);
    bool delete_partner(std::string_view partner_id, std::string* out_err = nullptr);
    bool duplicate_partner(std::string_view source_id,
                           std::string_view new_name_or_empty,
                           StoredPartnerRecord& out_copy,
                           std::string* out_err = nullptr);

    bool set_asset_file(std::string_view partner_id,
                        std::string_view slot,
                        const std::filesystem::path& src_host_file,
                        std::string& out_rel_path,
                        std::string* out_err = nullptr);

    bool set_transform(std::string_view partner_id,
                       std::string_view scene_key,
                       const PartnerTransform& tf,
                       std::string* out_err = nullptr);
    [[nodiscard]] PartnerTransform get_transform(std::string_view partner_id,
                                                 std::string_view scene_key) const;

    bool set_skill_binding(std::string_view partner_id,
                           std::string_view mod_id,
                           std::string_view skill_id,
                           bool enabled,
                           std::optional<std::string_view> config_json,
                           std::string* out_err = nullptr);

    bool set_selected_partner(std::string_view partner_id, std::string* out_err = nullptr);
    [[nodiscard]] std::string selected_partner_id() const;

    bool set_global_toggles(const PartnerGlobalToggles& toggles, std::string* out_err = nullptr);
    [[nodiscard]] PartnerGlobalToggles global_toggles() const;

    [[nodiscard]] std::optional<StoredPartnerRecord> get(std::string_view partner_id) const;
    [[nodiscard]] std::optional<StoredPartnerRecord> find_by_native_id(int32_t native_id) const;
    [[nodiscard]] std::vector<StoredPartnerRecord> list() const;

    [[nodiscard]] static bool is_valid_partner_id(std::string_view id) noexcept;
    [[nodiscard]] static bool is_safe_relative_asset_path(std::string_view rel) noexcept;
    [[nodiscard]] static bool is_forbidden_executable_ext(std::string_view path_or_name) noexcept;
    [[nodiscard]] static JsonValue record_to_json(const StoredPartnerRecord& rec);
    [[nodiscard]] static bool record_from_json(const JsonValue& j,
                                               StoredPartnerRecord& out,
                                               bool allow_partial,
                                               std::string* out_err = nullptr);
    [[nodiscard]] static bool atomic_write_file(const std::filesystem::path& target,
                                                std::string_view content,
                                                std::string* out_err = nullptr);
    [[nodiscard]] static bool read_text_file(const std::filesystem::path& path, std::string& out);

private:
    bool load_index_locked(std::string* out_err);
    bool save_index_locked(std::string* out_err) const;
    bool save_record_locked(const StoredPartnerRecord& rec, std::string* out_err) const;
    int32_t allocate_native_id_locked(int32_t preferred_id = 0);
    std::string generate_unique_id_locked(std::string_view base_hint) const;

    mutable std::mutex mutex_;
    bool open_ = false;
    std::filesystem::path root_dir_;
    int32_t next_native_id_ = kPartnerNativeIdMin;
    std::string selected_partner_id_;
    PartnerGlobalToggles toggles_{};
    std::unordered_map<std::string, StoredPartnerRecord> records_;
    std::unordered_map<int32_t, std::string> native_to_custom_;
};

} // namespace ark_partners_ext
