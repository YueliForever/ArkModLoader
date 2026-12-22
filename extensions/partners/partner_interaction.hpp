#pragma once

/**
 * Partner Spine Coordinator, Touch Hit-Zone Interaction, Exclusive Voice Channel,
 * and Live Scene Drag-Calibration Engine (`extensions/partners/partner_interaction.*`).
 *
 * Coordinates with `ark.live_art` via `ArkLiveArtAPI` v1.3 (never installs duplicate
 * `BackgroundCharacter` hooks) and uses `ArkUiTreeAPI` v1.7 touch/drag C-ABI plus
 * `ArkRuntimeServicesAPI` v1.11 `audio_unload_sfx_file`.
 *
 * Compiles strictly against `sdk/c_api/` ONLY (ADR-005).
 */

#include "partner_store.hpp"
#include "ark_live_art_api.h"
#include "ark_runtime_services_api.h"
#include "ark_scene_api.h"
#include "ark_sdk.hpp"
#include "ark_ui_tree_api.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ark_partners_ext {

class PartnerInteractionEngine {
public:
    using InteractCallback = std::function<void(const std::string& partner_id,
                                                const std::string& zone_id,
                                                const std::string& scene_name)>;

    void bind(const ark::sdk::HostClient* sdk,
              const ArkUiTreeAPI* ui_tree,
              const ArkRuntimeServicesAPI* services,
              PartnerStore* store,
              InteractCallback on_interact);
    void unbind();

    void sync_spine_bindings();
    void clear_spine_bindings();

    void on_partner_selected(std::string_view partner_id);
    void refresh_live_partner_visuals(const StoredPartnerRecord& rec, bool reload_textures = true);
    void restore_live_partner_visuals(int32_t official_fallback_id = 0);
    void on_scene_enter(std::string_view scene_name,
                        uint64_t scene_root,
                        std::string_view selected_partner_id,
                        bool is_init = false);
    void on_scene_exit(std::string_view scene_name, uint64_t scene_root);
    void refresh_scene_if_needed(float dt);
    void on_settle(std::string_view partner_id,
                   bool cleared,
                   bool track_lost,
                   bool full_recall,
                   bool pure_memory);
    bool on_song_selected(std::string_view partner_id,
                          std::string_view song_id,
                          bool programmatic = false);
    void reset_song_select_dedup();
    bool on_gameplay_start(std::string_view partner_id);
    void on_gameplay_exit();

    bool trigger_interaction(std::string_view partner_id,
                             std::string_view zone_id,
                             std::string_view scene_name = {});
    bool play_voice_group(std::string_view partner_id, std::string_view voice_group);
    void stop_voice();

    bool begin_drag_calibration(std::string_view partner_id, std::string_view scene_key);
    bool preview_transform(std::string_view partner_id,
                           std::string_view scene_key,
                           const PartnerTransform& tf);
    void clear_preview();
    bool end_drag_calibration(bool commit);
    [[nodiscard]] bool is_drag_calibrating() const noexcept;

    [[nodiscard]] std::string active_voice_path() const;
    [[nodiscard]] size_t registered_hit_zone_count() const noexcept;

private:
    struct TouchZoneContext {
        PartnerInteractionEngine* engine = nullptr;
        std::string partner_id;
        std::string zone_id;
        std::string scene_name;
    };

    struct SceneVisualBaseline {
        uint64_t scene_root = 0;
        uint64_t container_h = 0;
        uint64_t live_art_h = 0;
        int32_t native_id = -1;
        uint64_t main_sp_h = 0;
        uint64_t shadow_sp_h = 0;
        uint64_t bg_char_h = 0;
        uint64_t top_icon_h = 0;
        bool has_main_base = false;
        bool main_tf_applied = false;
        float main_x = 0.0f, main_y = 0.0f, main_sx = 1.0f, main_sy = 1.0f, main_rot = 0.0f;
        bool has_shadow_base = false;
        float shadow_x = 0.0f, shadow_y = 0.0f, shadow_sx = 1.0f, shadow_sy = 1.0f, shadow_rot = 0.0f;
        bool has_bg_base = false;
        bool bg_tf_applied = false;
        bool bg_is_sprite = false;
        float bg_x = 0.0f, bg_y = 0.0f, bg_sx = 1.0f, bg_sy = 1.0f, bg_rot = 0.0f;
        float bg_ax = 0.0f, bg_ay = 1.0f, bg_w = 0.0f, bg_h = 0.0f;
        bool has_icon_base = false;
        float icon_vis_w = 0.0f, icon_vis_h = 0.0f;
        bool icon_is_sprite = false;
    };
    struct SuspendedScene {
        std::string name;
        uint64_t root;
        SceneVisualBaseline visual;
    };

    const ArkLiveArtAPI* resolve_live_art_locked();
    const ArkSceneAPI* resolve_scene_api_locked();
    void clear_scene_touch_zones_locked();
    void resolve_scene_visual_targets_locked(bool rescan = false);
    uint64_t touch_anchor_locked() const;
    void bind_drag_locked();
    void sync_zones_locked(const StoredPartnerRecord& rec);
    void apply_static_transform_locked(const PartnerTransform& tf);
    void register_scene_touch_zones_locked(const StoredPartnerRecord& rec,
                                           std::string_view scene_name,
                                           uint64_t scene_root);
    void apply_transform_to_live_node(int32_t native_id,
                                      std::string_view scene_name,
                                      const PartnerTransform& tf);
    void play_spine_one_shot(int32_t native_id,
                             std::string_view scene_name,
                             std::string_view anim_name,
                             std::string_view idle_anim);
    void on_drag_event(int32_t phase, float x, float y, float dx, float dy);

    static void on_touch_zone_click_cb(void* ud);
    static bool on_drag_rect_cb(int32_t phase, float x, float y, float dx, float dy, void* ud);

    mutable std::mutex mutex_;
    const ark::sdk::HostClient* sdk_ = nullptr;
    const ArkUiTreeAPI* ui_tree_ = nullptr;
    const ArkRuntimeServicesAPI* services_ = nullptr;
    const ArkLiveArtAPI* live_art_ = nullptr;
    const ArkSceneAPI* scene_api_ = nullptr;
    PartnerStore* store_ = nullptr;
    InteractCallback on_interact_;

    std::vector<uint64_t> spine_binding_ids_;

    std::string active_scene_name_;
    uint64_t active_scene_root_ = 0;
    void* active_raw_scene_ = nullptr;
    SceneVisualBaseline scene_visual_{};
    std::vector<SuspendedScene> suspended_scenes_;
    float refresh_delay_ = 0;
    float fast_guard_sec_ = 0;
    uint64_t touch_anchor_ = 0;
    std::optional<int32_t> restored_official_id_;
    std::optional<PartnerTransform> preview_;

    std::vector<uint64_t> touch_button_ids_;
    std::vector<std::unique_ptr<TouchZoneContext>> touch_zone_contexts_;
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> zone_last_trigger_;

    std::string active_voice_path_;
    std::unordered_map<std::string, size_t> last_voice_index_;

    std::string last_song_select_id_;
    std::chrono::steady_clock::time_point last_song_select_voice_at_{};
    bool has_last_song_select_voice_ = false;
    bool game_start_voice_fired_ = false;

    bool pending_greeting_ = false;
    float pending_greeting_elapsed_sec_ = 0.0f;
    std::string pending_greeting_partner_id_;
    uint64_t pending_greeting_root_ = 0;
    uint64_t greeting_armed_root_ = 0;

    bool pending_settle_ = false;
    std::string pending_settle_partner_id_;
    std::string pending_settle_anim_;
    std::string pending_settle_voice_group_;

    bool drag_active_ = false;
    std::string drag_partner_id_;
    std::string drag_scene_key_;
    PartnerTransform drag_working_tf_{};
    uint64_t drag_rect_id_ = 0;
    uint64_t tex_bust_seq_ = 1;
};

} // namespace ark_partners_ext
