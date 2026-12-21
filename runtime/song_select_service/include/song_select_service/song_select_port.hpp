#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ark::runtime {

struct SongDisplayOverride {
    std::string title;
    std::string artist;
    std::string difficulty_text;
    std::string jacket_path;
};

struct PlayLaunchOptions {
    int32_t game_mode = 0;  /* 0=Normal, 1=World, etc. */
    std::optional<int32_t> partner_id;
    std::string aff_override;
    std::optional<float> scroll_speed;
    int32_t side = -1;
    std::string track_texture;
    std::string background_texture;
    std::string title;
    std::string artist;
    std::string difficulty_text;
    std::string jacket_path;

    // Provided only by the non-blank sandbox entry.
    std::optional<bool> suppress_finish;
    int32_t frozen_ms = -1;

    // Native transition presentation options (used for programmatic/standalone launches).
    bool use_shutter = true;
    bool song_banner = true;
    int32_t shutter_style = 0;

    bool operator==(const PlayLaunchOptions&) const = default;
    [[nodiscard]] bool has_offline_gameplay_overrides() const noexcept {
        return suppress_finish.has_value() || frozen_ms >= 0 ||
               !aff_override.empty() || scroll_speed.has_value() || side >= 0 ||
               !track_texture.empty() || !background_texture.empty() ||
               !title.empty() || !artist.empty() || !difficulty_text.empty() ||
               !jacket_path.empty();
    }
};

/**
 * Narrow Pure-Virtual Service Port for Song Select & Launch Pipeline (`song_select`).
 */
class ISongSelectPort {
public:
    static constexpr std::string_view kPortName = "ISongSelectPort";

    virtual ~ISongSelectPort() = default;

    [[nodiscard]] virtual bool installed() const noexcept = 0;
    [[nodiscard]] virtual bool is_scene_active() const = 0;

    [[nodiscard]] virtual int32_t get_partner() const = 0;
    virtual bool set_partner(int32_t partner_id) = 0;
    [[nodiscard]] virtual std::string selected_pack() const = 0;
    virtual bool select_song(std::string_view song_id, int32_t difficulty, bool play_preview = true) = 0;
    virtual bool set_difficulty(int32_t difficulty) = 0;

    virtual bool launch_song(std::string_view song_id,
                             int32_t difficulty,
                             int32_t game_mode = 0,
                             std::string* out_error = nullptr) = 0;
    virtual bool launch_song_with_options(std::string_view song_id,
                                          int32_t difficulty,
                                          const PlayLaunchOptions& options,
                                          std::string* out_error = nullptr) = 0;

    virtual bool set_display_override(std::string mod_id,
                                      std::string song_id,
                                      SongDisplayOverride ov) = 0;
    virtual bool clear_display_override(std::string_view mod_id,
                                        std::string_view song_id = {}) = 0;
};

} // namespace ark::runtime
