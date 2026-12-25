#pragma once

#include "ark/core/activation.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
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

/* TypedEventBus event published by GfxModule when a SpecialScene timeline action executes. */
struct SpecialSceneActionBusEvent {
    std::string_view song_id;
    const SpecialSceneAction* action = nullptr;
};

/**
 * Narrow Pure-Virtual Service Port for Declarative SpecialScene Timelines (`gfx`).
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
