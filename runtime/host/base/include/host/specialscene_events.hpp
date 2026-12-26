#pragma once

#include "ark/core/activation.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ark::runtime {

struct SpecialSceneAction {
    std::string op;
    std::string file;
    std::string shader;
    std::string slot;
    std::unordered_map<std::string, std::string> textures;

    std::string target;
    std::string key;
    bool enabled = true;
    int32_t side = -1;
    int32_t offset_ms = 0;
    uint8_t opacity = 255;
    std::unordered_map<std::string, float> floats;
    std::unordered_map<std::string, std::array<float, 2>> vec2s;
    std::unordered_map<std::string, std::array<float, 4>> vec4s;
    std::unordered_map<std::string, std::string> strings;
};

struct SpecialSceneEvent {
    int32_t at_ms = 0;
    std::vector<SpecialSceneAction> actions;
};

struct SpecialSceneSpec {
    std::string song_id;
    std::string owner_mod_id;
    std::vector<SpecialSceneAction> on_setup;
    std::vector<SpecialSceneEvent> events;
    core::OwnerToken activation = core::current_owner();
};

using SpecialSceneActionDispatcher = std::function<void(std::string_view song_id,
                                                        const SpecialSceneAction& action)>;

/* Domain-owned payload passed through LuaEventDispatcher::dispatch_payload for SpecialSceneAction. */
struct SpecialSceneActionLuaPayload {
    std::string_view song_id;
    const SpecialSceneAction* action = nullptr;
};

/* TypedEventBus event published by AnomalyModule when a SpecialScene timeline action executes. */
struct SpecialSceneActionBusEvent {
    std::string_view song_id;
    const SpecialSceneAction* action = nullptr;
};

} // namespace ark::runtime
