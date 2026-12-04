#pragma once

#include <string_view>

#include "host/node_handle.hpp"

namespace ark::runtime {

/**
 * Generic Engine Scene Lifecycle Event Payloads.
 *
 * Domain-neutral (zero gameplay, geometry, or Arcaea-specific types) so foundational
 * modules (`isolation`, `ui_bridge`, `scene_lifecycle`, `touch`) and higher-level
 * services can communicate over `TypedEventBus` without bloating `IRuntimeModule`.
 */
struct RuntimeSceneEvent {
    std::string_view name;
    void* scene = nullptr;
    ArkNodeHandle root = kInvalidNodeHandle;
    bool active_game = false;
    bool initialized = false;
};

struct ScenePreInitEvent {
    std::string_view name;
    void* native_scene = nullptr;
};

struct SceneInitEvent {
    RuntimeSceneEvent scene;
};

struct SceneEnterEvent {
    RuntimeSceneEvent scene;
};

struct PostSceneEnterEvent {
    RuntimeSceneEvent scene;
};

struct SceneExitPreEvent {
    RuntimeSceneEvent scene;
};

struct SceneExitEvent {
    RuntimeSceneEvent scene;
};

} // namespace ark::runtime
