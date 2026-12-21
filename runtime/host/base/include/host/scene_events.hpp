#pragma once

#include <string_view>
#include <string>

#include "host/frame_geometry.hpp"
#include "host/node_handle.hpp"

namespace ark::runtime {

/**
 * Generic Engine Scene Lifecycle Event Payloads.
 *
 * Domain-neutral (zero gameplay, geometry, or Arcaea-specific types) so foundational
 * modules (`isolation`, `ui_bridge`, `scene_lifecycle`, `touch`) and higher-level
 * services can communicate over `TypedEventBus` without bloating `IRuntimeModule`.
 */
enum class SceneRole : uint8_t {
    Main = 0,          // Top-level Director running scene (e.g. MainMenuScene, SongSelectScene, GameScene)
    OverlayLayer = 1,  // Modal/dialog/pause child layer inside a Main scene (e.g. PauseLayer, SettingsLayerV2)
    Embedded = 2,      // Structural child element inside a Main scene (e.g. TopBar)
};

struct RuntimeSceneEvent {
    std::string_view name;
    void* scene = nullptr;
    ArkNodeHandle root = kInvalidNodeHandle;
    bool active_game = false;
    bool initialized = false;
    uint64_t generation = 0;  // Lifecycle identity, distinct from the GameScene sequence.
    bool destroyed = false;   // No native reads during destructor notification.
    SceneRole role = SceneRole::Main;

    [[nodiscard]] constexpr bool is_main_scene() const noexcept { return role == SceneRole::Main; }
};

// Value-only edge. Subscribers can compare run_id after reading the current snapshot.
enum class ScenePhase : uint8_t { Absent, Entered, Posted, Visible, Ready, Exited };
enum class TransitionState : uint8_t { None, Pending, Completed, Cancelled, Superseded };
enum class FocusBlock : uint8_t { None, Unknown, Background, Picker, WebView, Modal, Layer, NotReady };
struct SceneTransition {
    uint64_t id = 0;
    ArkNodeHandle from = 0, to = 0;
    TransitionState state = TransitionState::None;
};
struct SceneSnapshot {
    uint64_t sequence = 0, scene_generation = 0;
    ArkNodeHandle main = 0, top = 0;
    ScenePhase phase = ScenePhase::Absent;
    SceneTransition transition, previous;
    bool initialized = false, mounted = false, visible = false, paused = false;
    bool interactive = false;
    FocusBlock blocked = FocusBlock::Unknown;
    std::string name, top_name;
    uint64_t top_generation = 0;
    [[nodiscard]] bool ready() const {
        return main && mounted && visible && initialized && phase == ScenePhase::Ready;
    }
};
struct SceneReadyEvent { SceneSnapshot scene; };
struct SceneChangedEvent { SceneSnapshot scene; };
struct SceneRootLostEvent { ArkNodeHandle handle; void* identity; };
struct InputFocusEvent {
    // Reports the window as unknown until an adapter has actually observed it.
    int window = -1;
    bool picker = false, modal = false;
};
struct WebFocusEvent {
    uint32_t visible = 0;
    // Non-empty iff every currently visible WebView belongs to a single mod with
    // close_on_gameplay=true (e.g., Chart Studio acting as a pre-gameplay curtain).
    std::string exclusive_gameplay_curtain_owner;

    bool operator==(const WebFocusEvent&) const = default;
};

struct ViewportChangedEvent {
    FrameGeometrySnapshot snapshot;
    uint64_t previous_viewport_generation = 0;
};

struct RunChangedEvent {
    uint64_t run_id;
    ArkNodeHandle root;
    bool entered;
    bool chart_ready;
    uint64_t generation = 0;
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
