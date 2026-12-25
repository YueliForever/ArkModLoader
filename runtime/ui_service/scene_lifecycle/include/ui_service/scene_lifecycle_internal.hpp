#pragma once

#include "ui_service/scene_lifecycle_service.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/callback_route.hpp"
#include "ark/core/owned_callback.hpp"
#include "ark/core/shadow_vtable_manager.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace scene_lifecycle_detail {

inline constexpr std::string_view kHookOwner = "ark:scene_lifecycle";
using InitFn         = bool (*)(void* self);
using LifecycleFn    = void (*)(void* self);
using ReplaceSceneFn = void (*)(void* director, void* scene);

inline int64_t steady_now_ms() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

inline std::string canonical_route_scene_name(std::string_view raw) {
    if (raw == "Start" || raw == "StartScene") return "StartScene";
    if (raw == "MainMenu" || raw == "MainMenuScene") return "MainMenuScene";
    if (raw == "SongSelect" || raw == "SongSelectScene" || raw == "PackSelect" || raw == "PackSelectScene") {
        return "SongSelectScene";
    }
    if (raw == "Game" || raw == "GameScene") return "GameScene";
    if (raw == "Results" || raw == "ResultsScene" ||
        raw == "NormalGameResultScene" || raw == "CourseGameResultScene" ||
        raw == "WorldGameResultScene" || raw == "ParallelGameResultScene" ||
        raw == "BeyondGameResultScene" || raw == "BreachedGameResultScene" ||
        raw == "LinkPlayGameResultScene" || raw == "ParallelLinkPlayGameResultScene") {
        return "ResultsScene";
    }
    return std::string(raw);
}

inline bool route_name_matches(const std::vector<std::string>& list, std::string_view canonical_name) {
    if (list.empty() || canonical_name.empty()) return false;
    for (const auto& entry : list) {
        if (entry == "*" || canonical_route_scene_name(entry) == canonical_name) return true;
    }
    return false;
}

inline bool is_supported_native_scene_target(std::string_view name) {
    const std::string c = canonical_route_scene_name(name);
    return c == "StartScene" || c == "MainMenuScene" || c == "SongSelectScene";
}

bool& replace_scene_bypass_flag() noexcept;

struct HookedSceneEntry {
    std::string scene_name;
    void* const* next_init = nullptr;
    void* const* next_on_enter = nullptr;
    void* const* next_on_exit = nullptr;
    void* const* next_cleanup = nullptr;
    InitFn fallback_init = nullptr;
    LifecycleFn fallback_on_enter = nullptr;
    LifecycleFn fallback_on_exit = nullptr;
    LifecycleFn fallback_cleanup = nullptr;
    bool has_cleanup_hook = false;
};

} // namespace scene_lifecycle_detail

struct SceneLifecycleState {
#if defined(ARK_F01_NATIVE_TRACE)
    // Test-only log, outside the scene lock. Pair calls even when onEnter nests
    // inside init. Never log self, vtable addresses, paths or player data.
    core::ILogger* trace_logger = nullptr;
    std::atomic<unsigned> trace_sequence{0};
    unsigned trace(const std::string& name, const char* event, unsigned call = 0, ArkNodeHandle root = 0) {
        if (!trace_logger) return 0;
        const auto sequence = trace_sequence.fetch_add(1, std::memory_order_relaxed) + 1;
        if (sequence > 2048) return 0;
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        trace_logger->log(ARK_LOG_INFO, "F01Native",
            "F01N|" + std::to_string(sequence) + "|" + std::to_string(call ? call : sequence) +
            "|" + event + "|" + name + "|" + std::to_string(root) + "|" + std::to_string(us));
        return sequence;
    }
#endif
    std::atomic<IUiBridgePort*> bridge{nullptr};
    std::atomic<ITweenPort*> tweens{nullptr};
    std::atomic<bool> has_custom_scenes{false};
    std::atomic<bool> transition_active{false};
    std::atomic<ArkNodeHandle> fast_main_root{kInvalidNodeHandle};
    std::atomic<uint8_t> fast_phase{static_cast<uint8_t>(ScenePhase::Entered)};
    std::atomic<bool> fast_initialized{false};

    mutable std::mutex mutex;
    std::unordered_map<void**, scene_lifecycle_detail::HookedSceneEntry> vptr_map;
    struct SceneRoot {
        ArkNodeHandle handle;
        bool initialized;
        bool entered = false;
        std::string name{};
        uint64_t generation = 0;
    };
    struct Layer {
        ArkNodeHandle root;
        uint64_t generation;
        bool pause;
        std::string name;
    };
    struct Presentation {
        SceneSnapshot view;
        InputFocusEvent focus;
        uint32_t web_views = 0;
        std::string web_curtain_owner;
        uint64_t next = 0;
        bool ready_sent = false;
        std::vector<Layer> layers;

        struct Observer {
            SceneSignal signal;
            SceneObserver callback;
            core::OwnerToken owner = core::current_owner();
        };
        struct Borrow {
            SceneMount mount;
            core::OwnerToken owner = core::current_owner();
        };
        struct Edge {
            SceneSignal signal;
            SceneSnapshot value;
            uint64_t limit;
            core::OwnerToken recipient{};
        };
        std::unordered_map<uint64_t, Observer> observers;
        std::unordered_map<uint64_t, Borrow> borrows;
        std::vector<Edge> edges;
        uint64_t next_token = 1;
        bool dispatching = false;

        void signal(SceneSignal kind, const SceneSnapshot& snapshot) {
            if (!observers.empty()) edges.push_back({kind, snapshot, next_token});
        }

        bool changed(bool defer_interactivity = false) {
            const bool was_interactive = view.interactive;
            view.top_name = layers.empty() ? view.name : layers.back().name;
            view.top_generation = layers.empty() ? view.scene_generation : layers.back().generation;
            view.top = layers.empty() ? view.main : layers.back().root;
            view.paused = std::any_of(layers.begin(), layers.end(), [](const auto& layer) { return layer.pause; });
            view.blocked = focus.window < 0 ? FocusBlock::Unknown :
                           !focus.window ? FocusBlock::Background :
                           focus.picker ? FocusBlock::Picker :
                           web_views ? FocusBlock::WebView :
                           focus.modal ? FocusBlock::Modal :
                           !layers.empty() ? FocusBlock::Layer :
                           !view.ready() || view.transition.state != TransitionState::Completed
                               ? FocusBlock::NotReady : FocusBlock::None;
            view.interactive = view.blocked == FocusBlock::None;
            ++view.sequence;
            const bool interactivity_changed = was_interactive != view.interactive;
            if (interactivity_changed && !defer_interactivity) signal(SceneSignal::Interactivity, view);
            if (!borrows.empty()) {
                std::vector<core::OwnerToken> affected;
                std::erase_if(borrows, [&](const auto& entry) {
                    const auto& m = entry.second.mount;
                    if (view.ready() && ((m.root == view.main && m.generation == view.scene_generation) ||
                        (m.root == view.top && m.generation == view.top_generation))) return false;
                    const auto& owner = entry.second.owner;
                    if (std::find(affected.begin(), affected.end(), owner) == affected.end()) affected.push_back(owner);
                    return true;
                });
                for (auto& owner : affected) edges.push_back({SceneSignal::MountLost, view, next_token, owner});
            }
            return interactivity_changed;
        }
    };
    Presentation presentation;
    SceneRoot* find_root(ArkNodeHandle root) {
        for (auto& [_, active] : active_roots) if (active.handle == root) return &active;
        return nullptr;
    }
    struct CustomSceneRecord {
        ArkNodeHandle root = kInvalidNodeHandle;
        std::string scene_id;
    };
    struct StoredReturnRoute {
        uint64_t id = 0;
        std::string owner_mod_id;
        core::OwnerToken owner;
        ReturnRouteSpec spec;
    };
    struct TransitionFsm {
        NativeTransitionState state{};
        void* active_shutter = nullptr;
        uint64_t next_id = 1;
        uint64_t custom_token = 0;
        core::OwnerToken custom_owner{};
    };
    void sync_fast_flags_locked() noexcept {
        has_custom_scenes.store(!custom_scenes.empty(), std::memory_order_release);
        transition_active.store(transition_fsm.state.active, std::memory_order_release);
        fast_main_root.store(presentation.view.main, std::memory_order_release);
        fast_phase.store(static_cast<uint8_t>(presentation.view.phase), std::memory_order_release);
        fast_initialized.store(presentation.view.initialized, std::memory_order_release);
    }

    std::unordered_map<void*, SceneRoot> active_roots;
    std::unordered_map<void*, CustomSceneRecord> custom_scenes;
    std::vector<StoredReturnRoute> return_routes;
    uint64_t next_route_id = 1;
    ReturnRouteResolver return_route_resolver;
    std::function<void(std::string_view, void*, ArkNodeHandle, uint64_t)> custom_scene_enter_publisher;
    TransitionFsm transition_fsm;
    void** shutter_vtable = nullptr;
    std::unordered_set<void**> transition_vtables;
    void* const* next_shutter_on_enter = nullptr;
    void* const* next_shutter_on_exit = nullptr;
    scene_lifecycle_detail::LifecycleFn fallback_shutter_on_enter = nullptr;
    scene_lifecycle_detail::LifecycleFn fallback_shutter_on_exit = nullptr;
    void* const* next_replace_scene = nullptr;
    scene_lifecycle_detail::ReplaceSceneFn fallback_replace_scene = nullptr;
    void* (*shutter_create)(void* scene, int32_t style) = nullptr;
    void (*ref_retain)(void* ref) = nullptr;
    void (*ref_release)(void* ref) = nullptr;
    SceneLifecycleService* owner_service = nullptr;
    core::ILogger* logger = nullptr;
    void* (*director_get_instance)() = nullptr;
    bindings::BindingsHolder bindings{};

    struct PreInitSub { uint64_t id; ScenePreInitListener cb; };
    struct InitSub  { uint64_t id; SceneInitListener cb; };
    struct EnterSub { uint64_t id; SceneEnterListener cb; };
    struct ExitSub  { uint64_t id; SceneExitListener cb; };
    std::vector<PreInitSub> pre_init_subs;
    std::vector<InitSub>  init_subs;
    std::vector<EnterSub> enter_subs;
    std::vector<ExitSub>  exit_subs;
    uint64_t next_sub_id = 1;
};

namespace scene_lifecycle_detail {

core::CallbackRoute<SceneLifecycleState>& active_route() noexcept;

void reconcile_replaced_custom_scenes(SceneLifecycleState& st);

std::string resolve_scene_name_locked(const SceneLifecycleState& st, void* scene_ptr);

void* unwrap_shutter_target_locked(const SceneLifecycleState& st, void* scene_ptr, bool* out_was_shutter);

std::optional<ReturnRouteInfo> evaluate_return_route_locked(SceneLifecycleState& st,
                                                            std::string_view current_main,
                                                            std::string_view raw_target_name);

void hooked_shutter_on_enter(void* self);
void hooked_shutter_on_exit(void* self);
void hooked_director_replace_scene(void* director, void* incoming_scene);

} // namespace scene_lifecycle_detail

} // namespace ark::runtime
