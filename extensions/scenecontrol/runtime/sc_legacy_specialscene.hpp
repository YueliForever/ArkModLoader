#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark_gameplay_visuals_api.h"
#include "ark_graphics_media_api.h"
#include "ark_graphics_post_api.h"

namespace ark_scenecontrol_ext {

struct LegacySpecialSceneAction {
    std::string op;
    std::string file;
    std::string shader;
    std::string target;
    std::string key;
    bool enabled = true;
    int32_t side = -1;
    int32_t offset_ms = 0;
    uint8_t opacity = 255u;
    std::unordered_map<std::string, float> floats;
    std::unordered_map<std::string, std::array<float, 2>> vec2s;
    std::unordered_map<std::string, std::array<float, 4>> vec4s;
    std::unordered_map<std::string, std::string> textures;
    std::unordered_map<std::string, std::string> strings;
};

struct LegacySpecialSceneEvent {
    int32_t at_ms = 0;
    std::vector<LegacySpecialSceneAction> actions;
};

struct LegacySpecialSceneSpec {
    std::string song_id;
    std::vector<LegacySpecialSceneAction> on_setup;
    std::vector<LegacySpecialSceneEvent> events;
};

struct LegacySpecialSceneStateSnapshot {
    bool active = false;
    std::string song_id;
    bool hud_visible = true;
    bool health_visible = true;
    bool track_visible = true;
    bool track_display_visible = true;
    bool jacket_visible = true;
    bool song_info_masked = false;
    std::string background_file;
    std::string active_screen_shader;
    std::string active_video_file;
    std::unordered_map<std::string, float> shader_floats;
    std::unordered_map<std::string, std::array<float, 2>> shader_vec2s;
    std::unordered_map<std::string, std::array<float, 4>> shader_vec4s;
    std::unordered_map<std::string, std::string> shader_textures;
    uint64_t applied_action_count = 0;
    uint64_t rewind_rebuild_count = 0;
    uint64_t cleanup_count = 0;
};

/**
 * Pure public-SDK legacy `specialscene.json` v1 compatibility adapter (`ark.scenecontrol`).
 *
 * Supports `on_setup` and `events` (`set_background`, `set_jacket_visibility`,
 * `set_shader_uniform` including `target` + `uniform`/`value` shortcuts, `shader_filter`,
 * `screen_shader`, `clear_screen_shader`, `show_hud`, `show_health`, `show_track`,
 * `set_track_display`, `mask_song_info`, `ui_group_opacity`, `play_video`, `play_audio`),
 * deterministic state reconstruction on arbitrary backward rewinds, and 100% baseline
 * restoration + screen shader cleanup on `end_song()`.
 *
 * Compiles strictly against public `sdk/c_api/` headers ONLY (zero kernel dependencies).
 */
class ScLegacySpecialSceneAdapter {
public:
    using ActionObserver = std::function<void(std::string_view song_id,
                                              const LegacySpecialSceneAction& action)>;

    ScLegacySpecialSceneAdapter() = default;
    ~ScLegacySpecialSceneAdapter();

    ScLegacySpecialSceneAdapter(const ScLegacySpecialSceneAdapter&) = delete;
    ScLegacySpecialSceneAdapter& operator=(const ScLegacySpecialSceneAdapter&) = delete;

    void bind_host_apis(const ArkModContext* ctx,
                        const ArkGameplayVisualsAPI* visuals_api,
                        const ArkGraphicsMediaAPI* media_api = nullptr,
                        const ArkGraphicsPostAPI* post_api = nullptr) noexcept;

    void set_action_observer(ActionObserver observer);

    [[nodiscard]] static std::optional<std::string> sanitize_resource_path(
        std::string_view song_id,
        std::string_view raw_path,
        std::string* out_error = nullptr);

    [[nodiscard]] static bool parse_v1_json(std::string_view song_id,
                                            std::string_view json_text,
                                            LegacySpecialSceneSpec& out_spec,
                                            std::string* out_error = nullptr);

    bool load_json(std::string_view song_id,
                   std::string_view json_text,
                   std::string* out_error = nullptr);

    bool begin_song(std::string_view song_id);
    size_t tick_song(int32_t cur_ms);
    void end_song();
    void clear_all();

    [[nodiscard]] bool has_song(std::string_view song_id) const;
    [[nodiscard]] bool is_song_active() const noexcept { return state_.active; }
    [[nodiscard]] LegacySpecialSceneStateSnapshot inspect_state() const { return state_; }

private:
    void reset_runtime_state_to_baseline(bool emit_cleanup_actions);
    void execute_action(std::string_view song_id, const LegacySpecialSceneAction& act);
    void apply_visual_target_visibility(ArkNativeVisualTargetId target_id,
                                        const char* name,
                                        bool visible);

    const ArkModContext* ctx_ = nullptr;
    const ArkGameplayVisualsAPI* visuals_api_ = nullptr;
    const ArkGraphicsMediaAPI* media_api_ = nullptr;
    const ArkGraphicsPostAPI* post_api_ = nullptr;
    ActionObserver observer_;

    std::unordered_map<std::string, LegacySpecialSceneSpec> specs_;
    LegacySpecialSceneStateSnapshot state_{};
    ArkNativeVisualTargetHandle active_video_handle_{};
    bool has_attached_visual_targets_ = false;
    int32_t last_time_ms_ = std::numeric_limits<int32_t>::min();
};

} // namespace ark_scenecontrol_ext
