#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "host/node_handle.hpp"
#include "host/scene_events.hpp"

namespace ark::runtime {

[[nodiscard]] inline bool is_result_scene_name(std::string_view name) noexcept {
    return name == "NormalGameResultScene" ||
           name == "CourseGameResultScene" ||
           name == "WorldGameResultScene" ||
           name == "ParallelGameResultScene" ||
           name == "BeyondGameResultScene" ||
           name == "BreachedGameResultScene" ||
           name == "LinkPlayGameResultScene" ||
           name == "ParallelLinkPlayGameResultScene";
}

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
enum class SceneSignal : uint8_t { Ready, Begin, End, Interactivity, MountLost, Midpoint };
using SceneObserver = std::function<void(const SceneSnapshot&)>;
struct SceneMount {
    uint64_t token = 0;
    ArkNodeHandle root = 0;
    uint64_t generation = 0;
};

enum class NativeTransitionPhase : uint8_t {
    Idle = 0,
    Closing = 1,
    Midpoint = 2,
    Opening = 3,
    Custom = 4,
};

struct NativeTransitionState {
    bool active = false;
    NativeTransitionPhase phase = NativeTransitionPhase::Idle;
    std::string from_scene;
    std::string to_scene;
    uint64_t transition_id = 0;
    int32_t shutter_style = 0;
    bool used_shutter = false;
    bool redirected = false;
    bool custom_owned = false;
    std::string custom_owner_mod;
    int64_t started_ms = 0;
};

struct SceneTransitionCapabilities {
    bool custom_scenes = false;
    bool shutter_transition = false;
    bool song_banner_shutter = false;
    bool return_route_redirect = false;
    bool persistent_overlay = false;
    bool native_start_scene = false;
    bool native_main_menu = false;
    bool native_song_select = false;
};

struct CustomScenePresentOptions {
    bool push_mode = true;
    bool use_shutter = false;
    int32_t shutter_style = 0;
    bool allow_during_transition = false;
};

struct ReturnRouteInfo;

using ReturnRouteInterceptCallback = std::function<bool(const ReturnRouteInfo& route,
                                                        std::string_view intercepted_target,
                                                        std::string_view from_scene)>;

struct ReturnRouteSpec {
    std::vector<std::string> intercept_targets;
    std::vector<std::string> from_scenes;
    std::vector<std::string> keep_across;
    std::string target_scene;
    std::string params_json;
    bool use_shutter = true;
    int32_t shutter_style = 0;
    bool once = true;
    bool defer_redirect = false;
    ReturnRouteInterceptCallback on_intercept;
};

struct ReturnRouteInfo {
    uint64_t id = 0;
    std::string owner_mod_id;
    ReturnRouteSpec spec;
};

struct RedirectSceneResult {
    void* native_scene = nullptr;
    ArkNodeHandle root = kInvalidNodeHandle;
    std::string scene_name;
};

using ReturnRouteResolver = std::function<RedirectSceneResult(const ReturnRouteInfo& route,
                                                              std::string_view intercepted_target)>;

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
    virtual ArkNodeHandle create_and_present_custom_scene_ex(std::string_view scene_id,
                                                             const CustomScenePresentOptions& opts,
                                                             void** out_native_scene = nullptr,
                                                             std::string* out_error = nullptr) {
        (void)out_error;
        return create_and_present_custom_scene(scene_id, opts.push_mode, out_native_scene);
    }
    virtual ArkNodeHandle create_custom_scene_detached(std::string_view scene_id,
                                                       void** out_native_scene = nullptr,
                                                       std::string* out_error = nullptr) {
        (void)scene_id;
        if (out_native_scene) *out_native_scene = nullptr;
        if (out_error) *out_error = "detached custom scene creation unsupported";
        return kInvalidNodeHandle;
    }
    virtual bool present_custom_scene_detached(ArkNodeHandle root,
                                               std::string_view scene_id,
                                               const CustomScenePresentOptions& opts,
                                               std::string* out_error = nullptr) {
        (void)root;
        (void)scene_id;
        (void)opts;
        if (out_error) *out_error = "custom scene presentation unsupported";
        return false;
    }
    virtual uint64_t notify_custom_scene_enter(std::string_view scene_id, ArkNodeHandle root) {
        (void)scene_id;
        (void)root;
        return 0;
    }
    virtual bool dismiss_custom_scene(ArkNodeHandle root, bool was_pushed = true) = 0;
    [[nodiscard]] virtual bool can_return_to_start_scene() const noexcept = 0;
    virtual bool return_to_start_scene() = 0;
    virtual bool present_native_scene(std::string_view scene_name,
                                      bool use_shutter = true,
                                      int32_t shutter_style = 0,
                                      std::string* out_error = nullptr) {
        (void)scene_name; (void)use_shutter; (void)shutter_style;
        if (out_error) *out_error = "native scene presentation unsupported";
        return false;
    }
    virtual bool purge_texture_cache() = 0;

    [[nodiscard]] virtual NativeTransitionState native_transition_state() const { return {}; }
    [[nodiscard]] virtual bool is_transitioning() const { return native_transition_state().active; }
    virtual uint64_t begin_custom_transition(std::string_view owner_mod_id,
                                             std::string_view to_scene = {},
                                             std::string* out_error = nullptr) {
        (void)owner_mod_id; (void)to_scene;
        if (out_error) *out_error = "custom transition lock unsupported";
        return 0;
    }
    virtual bool end_custom_transition(uint64_t token, std::string_view owner_mod_id) {
        (void)token; (void)owner_mod_id;
        return false;
    }
    virtual ArkNodeHandle persistent_overlay_root() { return kInvalidNodeHandle; }
    [[nodiscard]] virtual SceneTransitionCapabilities transition_capabilities() const { return {}; }

    virtual uint64_t set_return_route(std::string_view owner_mod_id,
                                      ReturnRouteSpec spec,
                                      std::string* out_error = nullptr) {
        (void)owner_mod_id; (void)spec;
        if (out_error) *out_error = "return route redirection unsupported";
        return 0;
    }
    virtual bool clear_return_route(std::string_view owner_mod_id, uint64_t route_id = 0) {
        (void)owner_mod_id; (void)route_id;
        return false;
    }
    [[nodiscard]] virtual std::vector<ReturnRouteInfo> list_return_routes(
        std::string_view owner_mod_id = {}) const {
        (void)owner_mod_id;
        return {};
    }
    virtual void set_return_route_resolver(ReturnRouteResolver resolver) { (void)resolver; }
    virtual bool simulate_native_replace_scene(std::string_view target_scene_name, bool with_shutter = true) {
        (void)target_scene_name; (void)with_shutter;
        return false;
    }
};

} // namespace ark::runtime
