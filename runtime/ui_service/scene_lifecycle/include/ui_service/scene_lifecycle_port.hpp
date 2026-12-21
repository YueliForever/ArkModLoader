#pragma once

#include <cstdint>
#include <functional>
#include <string_view>

#include "host/node_handle.hpp"
#include "host/scene_events.hpp"

namespace ark::runtime {

/**
 * Domain-Neutral Scene Activity Delegate Registry Port (`scene_lifecycle`).
 */
class ISceneDelegateRegistryPort {
public:
    static constexpr std::string_view kPortName = "ISceneDelegateRegistryPort";

    virtual ~ISceneDelegateRegistryPort() = default;

    [[nodiscard]] virtual uint64_t register_scene_delegate(
        std::string_view scene_name,
        std::function<bool(void* scene_ptr)> is_active_fn,
        std::function<void(const RuntimeSceneEvent&)> on_exit_fn) = 0;

    virtual bool unregister_scene_delegate(std::string_view scene_name, uint64_t token) = 0;
};

/**
 * Narrow Pure-Virtual Service Port for Custom Scene Presentation (`scene_lifecycle`).
 */
enum class SceneSignal : uint8_t { Ready, Begin, End, Interactivity, MountLost };
using SceneObserver = std::function<void(const SceneSnapshot&)>;
struct SceneMount {
    uint64_t token = 0;
    ArkNodeHandle root = 0;
    uint64_t generation = 0;
};

class ISceneLifecyclePort {
public:
    static constexpr std::string_view kPortName = "ISceneLifecyclePort";

    virtual ~ISceneLifecyclePort() = default;
    [[nodiscard]] virtual SceneSnapshot scene_snapshot() const { return {}; }
    [[nodiscard]] virtual bool is_launch_interactive_for(std::string_view /*owner_mod_id*/) const {
        const auto view = scene_snapshot();
        return view.interactive && view.ready() && view.transition.state == TransitionState::Completed;
    }

    [[nodiscard]] virtual uint64_t generation_of(ArkNodeHandle root) const {
        const auto view = scene_snapshot();
        if (!root || root == view.main) return view.scene_generation;
        return root == view.top ? view.top_generation : 0;
    }
    virtual uint64_t subscribe_scene(SceneSignal, SceneObserver) { return 0; }
    virtual bool unsubscribe_scene(uint64_t) { return false; }
    virtual SceneMount resolve_mount(std::string_view) { return {}; }
    virtual bool release_mount(uint64_t) { return false; }
    virtual ArkNodeHandle create_and_present_custom_scene(std::string_view scene_id,
                                                          bool push_mode = true,
                                                          void** out_native_scene = nullptr) = 0;
    virtual bool dismiss_custom_scene(ArkNodeHandle root, bool was_pushed = true) = 0;
    [[nodiscard]] virtual bool can_return_to_start_scene() const noexcept = 0;
    virtual bool return_to_start_scene() = 0;
    virtual bool purge_texture_cache() = 0;
};

} // namespace ark::runtime
