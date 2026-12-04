#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "ark_api.h"

namespace ark::core {

struct EventKeys {
    std::string_view scene_name{};
    std::string_view node_id{};
    std::string_view topic{};
    std::string_view song_id{};
};

struct EventFilter {
    std::string scene_name;
    std::string node_id;
    std::string topic_prefix;
    std::string song_id;

    [[nodiscard]] bool empty() const noexcept {
        return scene_name.empty() && node_id.empty() && topic_prefix.empty() && song_id.empty();
    }

    [[nodiscard]] bool matches(const EventKeys& keys) const noexcept {
        return (scene_name.empty() || scene_name == keys.scene_name) &&
               (node_id.empty() || node_id == keys.node_id) &&
               (topic_prefix.empty() || keys.topic.starts_with(topic_prefix)) &&
               (song_id.empty() || song_id == keys.song_id);
    }
};

struct EventDelivery {
    size_t count = 0;
    ArkEventResult result = ARK_EVENT_PROPAGATE;

    bool add(ArkEventResult flags) noexcept {
        ++count;
        result = static_cast<ArkEventResult>(result | (flags & (ARK_EVENT_STOP | ARK_EVENT_CANCEL_DEFAULT)));
        return (result & ARK_EVENT_STOP) == 0;
    }

    [[nodiscard]] bool allows_default() const noexcept {
        return (result & ARK_EVENT_CANCEL_DEFAULT) == 0;
    }
};

} // namespace ark::core
