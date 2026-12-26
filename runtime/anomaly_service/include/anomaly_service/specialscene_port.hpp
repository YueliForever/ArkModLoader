#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "host/specialscene_events.hpp"

namespace ark::runtime {

/**
 * Narrow Pure-Virtual Service Port for Declarative SpecialScene Timelines (`anomaly`).
 */
class ISpecialSceneTimelinePort {
public:
    static constexpr std::string_view kPortName = "ISpecialSceneTimelinePort";

    virtual ~ISpecialSceneTimelinePort() = default;

    virtual bool register_scene(SpecialSceneSpec spec, std::string* out_error = nullptr) = 0;
    virtual bool register_json(std::string_view song_id,
                               std::string_view json_text,
                               std::string* out_error = nullptr,
                               std::string_view owner_mod_id = {}) = 0;
    virtual void unregister_song(std::string_view song_id) = 0;
    virtual size_t unregister_mod(std::string_view owner_mod_id) = 0;
    [[nodiscard]] virtual std::optional<SpecialSceneSpec> find_scene(std::string_view song_id) const = 0;
    [[nodiscard]] virtual std::string active_song_id() const = 0;
};

} // namespace ark::runtime
