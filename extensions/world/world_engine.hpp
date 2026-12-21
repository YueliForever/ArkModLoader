#pragma once

/**
 * Standalone First-Party Offline World Mode Extension.
 *
 * Strictly consumes `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 */

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ark_sdk.hpp"
#include "ark_extension_lifetime.hpp"
#include "ark_gameplay_api.h"
#include "ark_runtime_services_api.h"
#include "ark_ui_tree_api.h"

namespace ark_world_ext {

constexpr uint64_t kInvalidNodeHandle = 0;
constexpr uint64_t kInvalidTweenHandle = 0;

struct Vec2f {
    float x = 0.0f;
    float y = 0.0f;
};

struct PlayResultInfo {
    std::string song_id;
    int32_t difficulty = 2;
    int32_t score = 0;
    bool cleared = false;
};

struct WorldChapterSpec {
    std::string id;
    std::string owner_mod_id;
    std::string title;
    std::string subtitle;
    std::string banner_path;
    int32_t order = 0;
};

struct WorldRewardSpec {
    std::string id;
    std::string kind = "custom";
    std::string target_id;
    std::string label;
    int32_t amount = 1;
};

struct WorldStepSpec {
    int32_t index = 0;
    float required_steps = 10.0f;
    std::string restrict_song_id;
    std::string restrict_pack_id;
    int32_t restrict_difficulty = -1;
    std::vector<std::string> random_pool;
    std::optional<WorldRewardSpec> reward;
};

struct WorldMapSpec {
    std::string id;
    std::string chapter_id;
    std::string owner_mod_id;
    std::string title;
    std::string description;
    bool is_beyond = false;
    bool repeatable = false;
    std::vector<WorldStepSpec> steps;
};

struct WorldMapProgress {
    std::string map_id;
    int32_t current_step_index = 0;
    float step_progress = 0.0f;
    float total_steps_climbed = 0.0f;
    bool completed = false;
    std::vector<std::string> claimed_reward_ids;
};

struct WorldStepFormulaContext {
    std::string map_id;
    int32_t step_index = 0;
    std::string song_id;
    int32_t difficulty = 2;
    int32_t score = 0;
    bool cleared = false;
    float partner_step_stat = 50.0f;
    float base_progress = 0.0f;
    float final_progress = 0.0f;
};

struct WorldAttemptOutcome {
    bool ok = false;
    std::string map_id;
    int32_t from_step = 0;
    int32_t to_step = 0;
    float progress_added = 0.0f;
    bool map_completed = false;
    std::vector<WorldRewardSpec> newly_claimed_rewards;
    std::string error;
};

struct WorldViewState {
    bool active = false;
    std::string chapter_id;
    std::string map_id;
    int32_t selected_step_index = 0;
    std::string active_attempt_map_id;
};

struct WorldPresentationOptions {
    std::string map_id;
    float origin_x = 120.0f;
    float origin_y = 210.0f;
    float tile_width = 132.0f;
    float tile_height = 84.0f;
    float tile_spacing = 18.0f;
    int32_t max_visible_tiles = 8;
    int32_t z_order = 80;
    bool hide_native_map = false;
};

struct WorldPresentationState {
    bool active = false;
    bool native_map_hidden = false;
    std::string rendered_map_id;
    int32_t window_start_step = 0;
    int32_t visible_tile_count = 0;
    int32_t marker_step_index = 0;
    bool animating = false;
    uint64_t root_node = kInvalidNodeHandle;
    uint64_t marker_node = kInvalidNodeHandle;
};

class StandaloneWorldExtension {
public:
    bool init(const ArkModContext* ctx, const ArkHostAPI* host);
    void shutdown();

    void set_sandbox_mode(ArkSandboxMode mode) noexcept;
    [[nodiscard]] ArkSandboxMode sandbox_mode() const noexcept;

    void attach_scene(std::string_view scene_name, void* scene_ptr, uint64_t root_handle);
    void detach_scene(void* scene_ptr);
    [[nodiscard]] bool is_scene_active() const;
    [[nodiscard]] uint64_t active_root_handle() const;

    bool register_chapter(WorldChapterSpec spec, std::string* out_error = nullptr);
    bool register_map(WorldMapSpec spec, std::string* out_error = nullptr);
    void unregister_mod(std::string_view mod_id);

    [[nodiscard]] std::vector<WorldChapterSpec> list_chapters() const;
    [[nodiscard]] std::vector<WorldMapSpec> list_maps(std::string_view chapter_id = {}) const;
    [[nodiscard]] std::optional<WorldMapSpec> get_map(std::string_view map_id) const;

    bool select_chapter(std::string_view chapter_id);
    bool select_map(std::string_view map_id);
    bool select_step(int32_t step_index);
    [[nodiscard]] WorldViewState view_state() const;

    [[nodiscard]] std::optional<WorldMapProgress> get_progress(std::string_view map_id) const;
    bool reset_progress(std::string_view owner_mod_id, std::string_view map_id,
                        std::string* out_error = nullptr);

    [[nodiscard]] float compute_step_progress(WorldStepFormulaContext& ctx) const;

    bool start_attempt(std::string_view map_id,
                       std::string_view song_id,
                       int32_t difficulty,
                       std::string* out_error = nullptr);
    void on_gameplay_enter(uint64_t root, std::string_view song_id, int32_t difficulty);
    void on_gameplay_exit(uint64_t root, const PlayResultInfo* result);
    bool cancel_pending_attempt(std::string_view owner_mod_id);

    bool render_map_overlay(std::string_view owner_mod_id,
                            const WorldPresentationOptions& opts = {},
                            std::string* out_error = nullptr);
    void clear_map_overlay();
    bool play_step_animation(int32_t from_step,
                             int32_t to_step,
                             float duration_sec = 0.65f,
                             bool reward_pulse = false);
    bool set_native_map_hidden(bool hidden);
    [[nodiscard]] WorldPresentationState presentation_state() const;

    [[nodiscard]] const ArkHostAPI* host() const noexcept { return sdk_.host(); }
    [[nodiscard]] const ArkHostLuaBridgeAPI* lua_bridge() const noexcept { return sdk_.lua(); }
    [[nodiscard]] const ArkModContext* ctx() const noexcept { return sdk_.ctx(); }

private:
    struct Attempt {
        uint64_t id = 0;
        std::string map_id;
        std::string song_id;
        int32_t difficulty = 0;
        uint64_t root = kInvalidNodeHandle;
        bool settling = false;
    };

    void clear_attempt_locked();
    void teardown_presentation_handles(std::vector<uint64_t> nodes,
                                       std::vector<uint64_t> tweens,
                                       std::vector<std::pair<uint64_t, bool>> restore_native);
    [[nodiscard]] Vec2f tile_center_for_step_locked(int32_t step_index) const noexcept;
    [[nodiscard]] WorldMapProgress load_progress_locked(const WorldMapSpec& map) const;
    bool save_progress_locked(const WorldMapProgress& progress) const;
    std::optional<std::string> storage_get_str(std::string_view bucket, std::string_view key) const;

    static void on_scene_enter_cb(const ArkSceneEventInfo* ev, void* user_data);
    static void on_scene_exit_cb(const ArkSceneEventInfo* ev, void* user_data);
    static void on_sandbox_changed_cb(const ArkModBinaryEvent* ev, void* user_data);
    static void on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* user_data);
    static void on_chart_ready_cb(const ArkModBinaryEvent* ev, void* user_data);
    static void on_settle_cb(const ArkModBinaryEvent* ev, void* user_data);
    static void on_presentation_fallback_cb(void* user_data);
    static void on_marker_tween_complete_cb(void* user_data);

    ark::sdk::HostClient sdk_;
    ark::sdk::SubscriptionBag subs_;
    const ArkGameplayAPI* gameplay_ = nullptr;
    const ArkUiTreeAPI* ui_tree_ = nullptr;
    const ArkRuntimeServicesAPI* services_ = nullptr;

    std::atomic<ArkSandboxMode> sandbox_mode_{ARK_SANDBOX_STANDARD};

    mutable std::mutex mutex_;
    void* active_scene_ = nullptr;
    uint64_t active_root_ = kInvalidNodeHandle;
    WorldViewState view_{};
    WorldPresentationState presentation_{};
    WorldPresentationOptions presentation_opts_{};
    std::string presentation_owner_mod_;
    std::vector<uint64_t> overlay_nodes_;
    std::vector<uint64_t> active_tweens_;
    std::vector<std::pair<uint64_t, bool>> hidden_native_children_;
    std::optional<WorldAttemptOutcome> pending_anim_outcome_;
    std::unordered_map<std::string, WorldChapterSpec> chapters_;
    std::unordered_map<std::string, WorldMapSpec> maps_;
    uint64_t next_attempt_id_ = 1;
    std::optional<Attempt> attempt_;
};

ark::sdk::ExtensionCallGate<StandaloneWorldExtension>::Lease active_extension() noexcept;
bool register_world_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua, StandaloneWorldExtension* ext);
void unregister_world_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);

} // namespace ark_world_ext
