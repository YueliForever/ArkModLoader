#pragma once

#include "ark/core/activation.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "anomaly_service/specialscene_port.hpp"

namespace ark::runtime {

/**
 * Declarative Custom Anomaly / SpecialScene Timeline Engine.
 */
class SpecialSceneTimelineEngine : public ISpecialSceneTimelinePort {
    core::ResourceDomain ownership_;
    bool track_owner(std::string_view owner) {
        return ownership_.track(owner, [this](std::string_view id) { unregister_mod(id); }, 760);
    }

public:
    ~SpecialSceneTimelineEngine() override = default;

    [[nodiscard]] static std::optional<std::string> sanitize_resource_path(
        std::string_view song_id,
        std::string_view raw_path,
        std::string* out_error = nullptr);

    [[nodiscard]] static bool parse_specialscene_json(
        std::string_view song_id,
        std::string_view json_text,
        SpecialSceneSpec& out_spec,
        std::string* out_error = nullptr);

    bool register_scene(SpecialSceneSpec spec, std::string* out_error = nullptr) override;
    bool register_json(std::string_view song_id,
                       std::string_view json_text,
                       std::string* out_error = nullptr,
                       std::string_view owner_mod_id = {}) override;
    void unregister_song(std::string_view song_id) override;
    size_t unregister_mod(std::string_view owner_mod_id) override;
    [[nodiscard]] std::optional<SpecialSceneSpec> find_scene(std::string_view song_id) const override;

    void set_action_dispatcher(SpecialSceneActionDispatcher dispatcher);

    size_t fire_setup(std::string_view song_id) const;
    size_t advance_timeline(std::string_view song_id, int32_t prev_ms, int32_t cur_ms) const;

    bool begin_song(std::string_view song_id);
    size_t tick_song(int32_t cur_ms);
    void end_song();
    [[nodiscard]] std::string active_song_id() const override;

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::string, SpecialSceneSpec> scenes_;
    SpecialSceneActionDispatcher dispatcher_;
    std::string active_song_id_;
    int32_t last_time_ms_ = std::numeric_limits<int32_t>::min();
};

} // namespace ark::runtime
