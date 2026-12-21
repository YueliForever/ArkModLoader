#include "ui_service/scene_lifecycle_service.hpp"

#include "ark/core/owned_callback.hpp"
#include "ark/core/callback_route.hpp"
#include <algorithm>
#include <atomic>
#if defined(ARK_F01_NATIVE_TRACE)
#include <chrono>
#endif
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "ark/core/shadow_vtable_manager.hpp"
#include "ark/core/signature_resolver.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace {

constexpr std::string_view kHookOwner = "ark:scene_lifecycle";
using InitFn      = bool (*)(void* self);
using LifecycleFn = void (*)(void* self);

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

} // namespace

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

    mutable std::mutex mutex;
    std::unordered_map<void**, HookedSceneEntry> vptr_map;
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
    std::unordered_map<void*, SceneRoot> active_roots;
    std::unordered_map<void*, CustomSceneRecord> custom_scenes;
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

namespace {

// Only the native callback route is process-wide. Subscriptions and cached
// values belong to the service, even before installation and after teardown.
core::CallbackRoute<SceneLifecycleState> active_route;

ArkNodeHandle get_or_register_root(SceneLifecycleState& st, void* self, std::string_view scene_name, bool initialized = false) {
    auto* br = st.bridge.load(std::memory_order_acquire);
    if (!br) return kInvalidNodeHandle;

    {
        std::lock_guard lock(st.mutex);
        if (auto it = st.active_roots.find(self); it != st.active_roots.end()) {
            if (br->is_valid(it->second.handle)) {
                it->second.initialized |= initialized;
                return it->second.handle;
            }
        }
    }

    const ArkNodeHandle root = br->register_scene_root(self, scene_name);
    std::lock_guard lock(st.mutex);
    st.active_roots.insert_or_assign(self, SceneLifecycleState::SceneRoot{root, initialized, false, std::string(scene_name)});
    return root;
}

void reconcile_replaced_custom_scenes(SceneLifecycleState& st) {
    struct DeadCustom {
        void* scene_ptr = nullptr;
        ArkNodeHandle root = kInvalidNodeHandle;
        std::string scene_id;
    };
    std::vector<DeadCustom> dead;
    std::vector<SceneExitListener> exit_cbs;
    {
        std::lock_guard lock(st.mutex);
        if (st.custom_scenes.empty() || !st.director_get_instance) return;
        void* director = st.director_get_instance();
        if (!director) return;

        const bindings::DirectorView dir(director, st.bindings.get());
        void* running = dir.running_scene();
        void* next = dir.next_scene();
        void** stack_begin = dir.scenes_stack_begin();
        void** stack_end = dir.scenes_stack_end();

        auto is_live_in_director = [&](void* ptr) -> bool {
            if (!ptr) return false;
            if (ptr == running || ptr == next) return true;
            if (stack_begin && stack_end && stack_end > stack_begin) {
                for (void** it = stack_begin; it < stack_end; ++it) {
                    if (*it == ptr) return true;
                }
            }
            return false;
        };

        for (auto it = st.custom_scenes.begin(); it != st.custom_scenes.end();) {
            if (!is_live_in_director(it->first)) {
                dead.push_back({it->first, it->second.root, std::move(it->second.scene_id)});
                st.active_roots.erase(it->first);
                it = st.custom_scenes.erase(it);
            } else {
                ++it;
            }
        }
        if (dead.empty()) return;
        exit_cbs.reserve(st.exit_subs.size());
        for (const auto& s : st.exit_subs) {
            if (s.cb) exit_cbs.push_back(s.cb);
        }
    }

    auto* tw = st.tweens.load(std::memory_order_acquire);
    auto* br = st.bridge.load(std::memory_order_acquire);
    for (const auto& d : dead) {
        for (const auto& cb : exit_cbs) {
            cb(d.scene_id, d.root);
        }
        if (tw) tw->cancel_for_scene(d.scene_ptr);
        if (br) br->cleanup_scene(d.scene_ptr, false);
    }
}

bool hooked_scene_init(void* self) {
    if (!self) return false;
    auto route = active_route.acquire();
    if (!route) return false;
    auto& st = *route;
    reconcile_replaced_custom_scenes(st);

    void** vptr = core::ShadowVTableManager::canonical_vtable(self);
    InitFn orig = nullptr;
    std::string scene_name;
    std::vector<ScenePreInitListener> pre_listeners;
    std::vector<SceneInitListener> listeners;

    {
        std::lock_guard lock(st.mutex);
        auto it = st.vptr_map.find(vptr);
        if (it == st.vptr_map.end()) return false;
        orig = core::load_chained_next_slot<InitFn>(it->second.next_init);
        if (!orig) orig = it->second.fallback_init;
        scene_name = it->second.scene_name;
        pre_listeners.reserve(st.pre_init_subs.size());
        for (const auto& s : st.pre_init_subs) {
            if (s.cb) pre_listeners.push_back(s.cb);
        }
        listeners.reserve(st.init_subs.size());
        for (const auto& s : st.init_subs) {
            if (s.cb) listeners.push_back(s.cb);
        }
    }

    for (const auto& cb : pre_listeners) {
        cb(scene_name, self);
    }

    // Track the constructing Scene* on this thread so CSB loads inside Scene::init()
    // bind their owner_scene to the incoming scene rather than Director::_runningScene.
    void* prev_init = ui_current_init_scene();
    ui_set_current_init_scene(self);
#if defined(ARK_F01_NATIVE_TRACE)
    const auto call = st.trace(scene_name, "init.begin");
#endif
    const bool ok = orig ? orig(self) : true;
    ui_set_current_init_scene(prev_init);
#if defined(ARK_F01_NATIVE_TRACE)
    st.trace(scene_name, ok ? "init.return" : "init.failed", call);
#endif
    if (!ok) return false;

    const ArkNodeHandle root = get_or_register_root(st, self, scene_name, true);
#if defined(ARK_F01_NATIVE_TRACE)
    st.trace(scene_name, "init.emit", call, root);
#endif
    for (const auto& cb : listeners) {
        cb(scene_name, root);
    }
    return true;
}

void hooked_scene_on_enter(void* self) {
    if (!self) return;
    auto route = active_route.acquire();
    if (!route) return;
    auto& st = *route;
    reconcile_replaced_custom_scenes(st);

    void** vptr = core::ShadowVTableManager::canonical_vtable(self);
    LifecycleFn orig = nullptr;
    std::string scene_name;
    std::vector<SceneEnterListener> listeners;

    {
        std::lock_guard lock(st.mutex);
        auto it = st.vptr_map.find(vptr);
        if (it == st.vptr_map.end()) return;
        orig = core::load_chained_next_slot<LifecycleFn>(it->second.next_on_enter);
        if (!orig) orig = it->second.fallback_on_enter;
        scene_name = it->second.scene_name;
        listeners.reserve(st.enter_subs.size());
        for (const auto& s : st.enter_subs) {
            if (s.cb) listeners.push_back(s.cb);
        }
    }

#if defined(ARK_F01_NATIVE_TRACE)
    const auto call = st.trace(scene_name, "enter.begin");
#endif
    if (orig) orig(self);
#if defined(ARK_F01_NATIVE_TRACE)
    st.trace(scene_name, "enter.return", call);
#endif
    const ArkNodeHandle root = get_or_register_root(st, self, scene_name);
    {
        std::lock_guard lock(st.mutex);
        auto it = st.active_roots.find(self);
        if (!root || it == st.active_roots.end() || std::exchange(it->second.entered, true)) return;
        it->second.name = scene_name;
    }
#if defined(ARK_F01_NATIVE_TRACE)
    st.trace(scene_name, "enter.emit", call, root);
#endif
    for (const auto& cb : listeners) {
        cb(scene_name, root);
    }
}

void hooked_scene_on_exit(void* self) {
    if (!self) return;
    auto route = active_route.acquire();
    if (!route) return;
    auto& st = *route;

    void** vptr = core::ShadowVTableManager::canonical_vtable(self);
    LifecycleFn orig = nullptr;
    bool has_cleanup_hook = false;
    std::string scene_name;
    ArkNodeHandle root = kInvalidNodeHandle;
    std::vector<SceneExitListener> listeners;

    {
        std::lock_guard lock(st.mutex);
        auto it = st.vptr_map.find(vptr);
        if (it == st.vptr_map.end()) return;
        orig = core::load_chained_next_slot<LifecycleFn>(it->second.next_on_exit);
        if (!orig) orig = it->second.fallback_on_exit;
        has_cleanup_hook = it->second.has_cleanup_hook;
        scene_name = it->second.scene_name;
        if (auto rit = st.active_roots.find(self); rit != st.active_roots.end()) {
            if (rit->second.entered || !rit->second.name.empty()) {
                root = rit->second.handle;
                rit->second.entered = false;
                rit->second.name.clear();
            }
            if (!has_cleanup_hook) {
                st.active_roots.erase(rit);
            }
        }
        listeners.reserve(st.exit_subs.size());
        for (const auto& s : st.exit_subs) {
            if (s.cb) listeners.push_back(s.cb);
        }
    }

#if defined(ARK_F01_NATIVE_TRACE)
    const auto call = root ? st.trace(scene_name, "exit.begin", 0, root) : 0;
#endif
    if (root) {
        for (const auto& cb : listeners) cb(scene_name, root);
    }
    bool reentered = false;
    {
        std::lock_guard lock(st.mutex);
        auto it = st.active_roots.find(self);
        reentered = it != st.active_roots.end() && it->second.entered;
    }
    if (!reentered) {
        if (auto* tw = st.tweens.load(std::memory_order_acquire)) {
            tw->cancel_for_scene(self);
        }
        if (!has_cleanup_hook && root) {
            if (auto* br = st.bridge.load(std::memory_order_acquire)) br->cleanup_scene(self, true);
        }
    }

    if (orig) orig(self);
#if defined(ARK_F01_NATIVE_TRACE)
    if (call) st.trace(scene_name, "exit.return", call, root);
#endif
}

void hooked_scene_cleanup(void* self) {
    if (!self) return;
    auto route = active_route.acquire();
    if (!route) return;
    auto& st = *route;

    void** vptr = core::ShadowVTableManager::canonical_vtable(self);
    LifecycleFn orig = nullptr;
    ArkNodeHandle root = kInvalidNodeHandle;
    std::string name;
    std::vector<SceneExitListener> listeners;
    {
        std::lock_guard lock(st.mutex);
        auto it = st.vptr_map.find(vptr);
        if (it == st.vptr_map.end()) return;
        orig = core::load_chained_next_slot<LifecycleFn>(it->second.next_cleanup);
        if (!orig) orig = it->second.fallback_cleanup;
        if (auto rit = st.active_roots.find(self); rit != st.active_roots.end()) {
            if (!rit->second.name.empty()) {
                name = it->second.scene_name;
                root = rit->second.handle;
                for (const auto& sub : st.exit_subs) if (sub.cb) listeners.push_back(sub.cb);
            }
            st.active_roots.erase(rit);
        }
    }
#if defined(ARK_F01_NATIVE_TRACE)
    if (root) st.trace(name, "cleanup.exit", 0, root);
#endif
    for (const auto& cb : listeners) cb(name, root);

    // Invalidate all managed handles & native click callbacks BEFORE Cocos ~Node() frees children!
    // Do NOT detach from parent here; Cocos's own destructor releases children safely.
    if (auto* tw = st.tweens.load(std::memory_order_acquire)) {
        tw->cancel_for_scene(self);
    }
    if (auto* br = st.bridge.load(std::memory_order_acquire)) {
        br->cleanup_scene(self, false);
    }

    if (orig) orig(self);
}

} // namespace

SceneLifecycleService::SceneLifecycleService(const core::RttiResolver& resolver,
                                             core::NativeHookRegistry& hook_registry,
                                             IUiBridgePort& bridge,
                                             ITweenPort& tweens,
                                             core::ILogger* logger)
    : state_(std::make_shared<SceneLifecycleState>()),
      resolver_(resolver), hook_registry_(hook_registry), bridge_(bridge), tweens_(tweens), logger_(logger) {
#if defined(ARK_F01_NATIVE_TRACE)
    state_->trace_logger = logger;
#endif
    bindings_.set_from_image(resolver_.image());
}

SceneLifecycleService::~SceneLifecycleService() {
    uninstall();
}

SceneSnapshot SceneLifecycleService::scene_snapshot() const {
    std::lock_guard lock(state_->mutex);
    return state_->presentation.view;
}

bool SceneLifecycleService::is_launch_interactive_for(std::string_view owner_mod_id) const {
    std::lock_guard lock(state_->mutex);
    const auto& p = state_->presentation;
    if (!p.view.ready() || p.view.transition.state != TransitionState::Completed) return false;
    if (p.view.interactive) return true;
    // Allow a mod that exclusively owns the sole visible close_on_gameplay WebView curtain
    // to launch gameplay while keeping its curtain over the underlying scene, provided no
    // background/picker/modal/layer block is also active.
    return p.view.blocked == FocusBlock::WebView &&
           p.focus.window > 0 && !p.focus.picker && !p.focus.modal && p.layers.empty() &&
           !owner_mod_id.empty() && p.web_curtain_owner == owner_mod_id;
}

uint64_t SceneLifecycleService::generation_of(ArkNodeHandle root) const {
    std::lock_guard lock(state_->mutex);
    const auto& p = state_->presentation;
    if (!root || root == p.view.main) return p.view.main ? p.view.scene_generation : 0;
    for (const auto& layer : p.layers) if (layer.root == root) return layer.generation;
    auto* entry = state_->find_root(root);
    return entry && entry->entered ? entry->generation : 0;
}

bool SceneLifecycleService::track_observer() {
    const auto& owner = core::current_owner();
    return !owner || ownership_.track(owner->mod_id, [this](std::string_view) { retire_observers(); }, 900);
}

void SceneLifecycleService::retire_observers() {
    std::vector<SceneObserver> retired;
    std::lock_guard lock(state_->mutex);
    auto& p = state_->presentation;
    std::erase_if(p.borrows, [](const auto& row) { return row.second.owner == core::current_owner(); });
    for (auto& [_, sub] : p.observers) {
        if (sub.owner == core::current_owner()) retired.push_back(std::move(sub.callback));
    }
    std::erase_if(p.observers, [](const auto& row) { return !row.second.callback; });
}

uint64_t SceneLifecycleService::subscribe_scene(SceneSignal signal, SceneObserver cb) {
    if (!cb || !track_observer()) return 0;
    std::lock_guard lock(state_->mutex);
    auto& p = state_->presentation;
    if (p.observers.size() >= 512) return 0;
    const auto token = p.next_token++;
    p.observers.emplace(token, SceneLifecycleState::Presentation::Observer{signal, core::owned_callback(std::move(cb))});
    return token;
}

bool SceneLifecycleService::unsubscribe_scene(uint64_t token) {
    SceneObserver retired;
    std::lock_guard lock(state_->mutex);
    auto& subs = state_->presentation.observers;
    auto it = subs.find(token);
    if (it == subs.end() || !core::same_owner(it->second.owner)) return false;
    retired.swap(it->second.callback);
    subs.erase(it);
    return true;
}

// Keep every logical transition, even when several roots are replaced before
// the next draw. Only copied values leave the lock. Reentry queues a new batch.
void SceneLifecycleService::flush_observers() {
    auto& p = state_->presentation;
    std::vector<SceneLifecycleState::Presentation::Edge> edges;
    {
        std::lock_guard lock(state_->mutex);
        if (p.dispatching || p.edges.empty()) return;
        p.dispatching = true;
        edges.swap(p.edges);
    }
    for (const auto& edge : edges) {
        std::vector<uint64_t> ids;
        {
            std::lock_guard lock(state_->mutex);
            for (const auto& [id, sub] : p.observers) {
                if (id < edge.limit && sub.signal == edge.signal &&
                    (edge.signal != SceneSignal::MountLost || edge.recipient == sub.owner)) ids.push_back(id);
            }
        }
        std::sort(ids.begin(), ids.end());
        for (auto id : ids) {
            SceneObserver cb;
            {
                std::lock_guard lock(state_->mutex);
                if (edge.signal == SceneSignal::Ready &&
                    (!p.view.ready() || p.view.scene_generation != edge.value.scene_generation)) break;
                if (auto it = p.observers.find(id); it != p.observers.end()) cb = it->second.callback;
            }
            if (cb) {
                try { cb(edge.value); }
                catch (...) { /* A throwing observer cannot strand the dispatch queue. */ }
            }
        }
    }
    std::lock_guard lock(state_->mutex);
    p.dispatching = false;
}

SceneMount SceneLifecycleService::resolve_mount(std::string_view slot) {
    const auto& owner = core::current_owner();
    if ((owner && !owner->permits(ARK_CAP_HUD_OVERLAY)) || !track_observer()) return {};
    auto view = scene_snapshot();
    if (!view.ready()) return {};
    const auto& name = view.name;
    const bool pause = slot == "pause" && view.top_name == "PauseLayer";
    if (!pause && !(slot == "home" && (name == "MainMenuScene" || name == "StartScene")) &&
        !(slot == "song_select" && name == "SongSelectScene") &&
        !(slot == "hud" && name == "GameScene") &&
        !(slot == "results" && (name == "NormalGameResultScene" || name == "CourseGameResultScene" ||
                               name == "WorldGameResultScene" || name == "ParallelGameResultScene"))) return {};
    const auto root = pause ? view.top : view.main;
    if (!bridge_.is_valid(root)) return {};
    std::lock_guard lock(state_->mutex);
    auto& p = state_->presentation;
    if (view.sequence != p.view.sequence || p.borrows.size() >= 256) return {};
    SceneMount mount{p.next_token++, root, pause ? view.top_generation : view.scene_generation};
    p.borrows.emplace(mount.token, SceneLifecycleState::Presentation::Borrow{mount});
    return mount;
}

bool SceneLifecycleService::release_mount(uint64_t token) {
    std::lock_guard lock(state_->mutex);
    auto& borrows = state_->presentation.borrows;
    auto it = borrows.find(token);
    if (it == borrows.end() || !core::same_owner(it->second.owner)) return false;
    borrows.erase(it);
    return true;
}

uint64_t SceneLifecycleService::init_root(ArkNodeHandle root) {
    std::lock_guard lock(state_->mutex);
    auto& p = state_->presentation;
    if (!root) return 0;
    if (p.view.main != root) {
        auto* active = state_->find_root(root);
        if (!active) return 0;
        if (!active->generation) active->generation = ++p.next;
        return active->generation;
    }
    if (!p.view.initialized) {
        p.view.initialized = true;
        p.changed();
    }
    return p.view.scene_generation;
}

SceneRole SceneLifecycleService::classify_role(std::string_view name) noexcept {
    using Names = bindings::CoreTargetNames;
    if (name == Names::kTopBar) return SceneRole::Embedded;
    if (name == Names::kPauseLayer || name == Names::kSettingsLayerV2 ||
        name == Names::kPartnerSelectDialog || name == Names::kHiddenSongIntroLayer ||
        name == Names::kFinaleSongIntroLayer || name == "KonzetsuChallengeHubLayer" ||
        name == "KonzetsuSongIntroLayer" || name == "KonzetsuChallengeDialog") {
        return SceneRole::OverlayLayer;
    }
    return SceneRole::Main;
}

uint64_t SceneLifecycleService::enter_root(std::string_view name, ArkNodeHandle root, bool initialized) {
    if (!root) return 0;
    std::lock_guard lock(state_->mutex);
    auto& p = state_->presentation;
    auto& v = p.view;
    auto* active = state_->find_root(root);
    const auto id = active && active->generation ? active->generation : ++p.next;
    if (active) active->generation = id;
    const SceneRole role = classify_role(name);
    if (role == SceneRole::Embedded) return id;
    if (role == SceneRole::OverlayLayer) {
        for (const auto& layer : p.layers) if (layer.root == root) return layer.generation;
        p.layers.push_back({root, id, name == bindings::CoreTargetNames::kPauseLayer, std::string(name)});
        p.changed();
        return id;
    }
    if (root == v.main) return v.scene_generation;
    p.layers.clear();
    if (v.transition.state == TransitionState::Pending) {
        v.transition.state = TransitionState::Superseded;
        p.signal(SceneSignal::End, v);
    }
    v.previous = v.transition;
    v.name = name;
    const auto from = v.main ? v.main : v.previous.to;
    v.scene_generation = id;
    v.transition = {v.scene_generation, from, root, TransitionState::Pending};
    v.main = root;
    v.initialized = initialized;
    v.visible = v.mounted = p.ready_sent = false;
    v.phase = ScenePhase::Entered;
    p.changed();
    p.signal(SceneSignal::Begin, v);
    return v.scene_generation;
}

void SceneLifecycleService::post_enter(uint64_t generation) {
    std::lock_guard lock(state_->mutex);
    auto& p = state_->presentation;
    if (p.view.scene_generation != generation || p.view.phase != ScenePhase::Entered) return;
    p.view.phase = ScenePhase::Posted;
    p.changed();
}

uint64_t SceneLifecycleService::leave_root(ArkNodeHandle root) {
    if (!root) return 0;
    std::lock_guard lock(state_->mutex);
    auto& p = state_->presentation;
    auto& v = p.view;
    auto* active = state_->find_root(root);
    const auto known = active ? std::exchange(active->generation, 0) : 0;
    if (v.main == root) {
        if (v.transition.state == TransitionState::Pending) {
            v.transition.state = TransitionState::Cancelled;
            p.signal(SceneSignal::End, v);
        }
        v.name.clear();
        v.main = 0;
        v.phase = ScenePhase::Exited;
        v.visible = v.mounted = false;
        p.layers.clear();
        p.changed();
        return v.scene_generation;
    }
    for (auto it = p.layers.begin(); it != p.layers.end(); ++it) {
        if (it->root != root) continue;
        const auto id = it->generation;
        p.layers.erase(it);
        p.changed();
        return id;
    }
    return v.previous.to == root ? v.previous.id : known;
}

void SceneLifecycleService::set_focus(InputFocusEvent focus) {
    std::lock_guard lock(state_->mutex);
    auto& p = state_->presentation;
    if (p.focus.window == focus.window && p.focus.picker == focus.picker && p.focus.modal == focus.modal) return;
    p.focus = focus;
    p.changed();
}

void SceneLifecycleService::set_web_focus(uint32_t count, std::string exclusive_curtain_owner) {
    std::lock_guard lock(state_->mutex);
    auto& p = state_->presentation;
    std::string next_owner = count > 0 ? std::move(exclusive_curtain_owner) : std::string{};
    const bool count_changed = (p.web_views != count);
    if (!count_changed && p.web_curtain_owner == next_owner) return;
    p.web_views = count;
    p.web_curtain_owner = std::move(next_owner);
    if (count_changed) p.changed();
}

bool SceneLifecycleService::observe_running(ArkNodeHandle root, bool visible, bool layout_valid) {
    std::lock_guard lock(state_->mutex);
    auto& p = state_->presentation;
    auto& v = p.view;
    if (!v.main || v.phase == ScenePhase::Entered) return false;
    const bool shown = v.main == root && visible;
    const bool mounted = shown && layout_valid && v.initialized;
    const auto phase = mounted ? ScenePhase::Ready : shown ? ScenePhase::Visible : ScenePhase::Posted;
    if (v.phase == phase) return false;
    v.visible = shown;
    v.mounted = mounted;
    v.phase = phase;
    const bool completed = shown && v.transition.state == TransitionState::Pending;
    if (completed) v.transition.state = TransitionState::Completed;
    const bool interactivity_changed = p.changed(true);
    if (completed) p.signal(SceneSignal::End, v);
    const bool newly_ready = mounted && !std::exchange(p.ready_sent, true);
    if (newly_ready) p.signal(SceneSignal::Ready, v);
    if (interactivity_changed) p.signal(SceneSignal::Interactivity, v);
    return newly_ready;
}

bool SceneLifecycleService::sample_running() {
    const auto root = scene_snapshot().main;
    if (!root || !native_director_get_instance_) return false;
    auto* director = native_director_get_instance_();
    const auto* owner = bridge_.owner_scene_of(root);
    if (!director || !owner || !bridge_.is_valid(root) ||
        bindings::DirectorView(director, bindings_.get()).running_scene() != owner)
        return observe_running(0, false, false);
    const auto size = bridge_.get_content_size(root);
    return observe_running(root, bridge_.is_visible(root).value_or(false),
                           size && size->x > 0 && size->y > 0 && bridge_.is_valid(root));
}

std::string SceneLifecycleService::forget_root(void* identity, ArkNodeHandle handle) {
    std::lock_guard lock(state_->mutex);
    const auto it = state_->active_roots.find(identity);
    if (it == state_->active_roots.end() || it->second.handle != handle) return {};
    auto name = std::move(it->second.name);
    state_->active_roots.erase(it);
    state_->custom_scenes.erase(identity);
    return name;
}

size_t SceneLifecycleService::install_default_scenes() {
    static constexpr std::string_view kDefaultTargets[] = {
        bindings::CoreTargetNames::kStartScene,
        bindings::CoreTargetNames::kMainMenuScene,
        bindings::CoreTargetNames::kTopBar,
        bindings::CoreTargetNames::kSongSelectScene,
        bindings::CoreTargetNames::kNormalGameResultScene,
        bindings::CoreTargetNames::kCourseGameResultScene,
        bindings::CoreTargetNames::kWorldGameResultScene,
        "ParallelGameResultScene",
        bindings::CoreTargetNames::kHiddenSongIntroLayer,
        bindings::CoreTargetNames::kFinaleSongIntroLayer,
        bindings::CoreTargetNames::kStorySceneV2,
        bindings::CoreTargetNames::kVNScene,
        bindings::CoreTargetNames::kChapterSelectScene,
        bindings::CoreTargetNames::kMapSelectScene,
        bindings::CoreTargetNames::kMapScene,
        bindings::CoreTargetNames::kCourseSelectScene,
        bindings::CoreTargetNames::kGameScene,
        bindings::CoreTargetNames::kSettingsLayerV2,
        bindings::CoreTargetNames::kPauseLayer,
        bindings::CoreTargetNames::kPartnerSelectDialog,
        /* Arcaea 7.3.1+ optional Konzetsu challenge UI scenes (gracefully skipped when absent on 6.x) */
        "KonzetsuChallengeHubLayer",
        "KonzetsuSongIntroLayer",
        "KonzetsuChallengeDialog",
    };

    size_t installed = 0;
    for (std::string_view name : kDefaultTargets) {
        const auto* rc = resolver_.find_class(name);
        if (!rc) continue;
        if (install_scene_vtable(std::string(name),
                                 reinterpret_cast<void**>(rc->vtable_vaddr),
                                 rc->vfunc_count())) {
            ++installed;
        }
    }
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "SceneLifecycle",
                     "Hooked onEnter/onExit on " + std::to_string(installed) + " frontend/gameplay scenes");
    }
    return installed;
}

bool SceneLifecycleService::install_scene_vtable(std::string scene_name,
                                                 void** vtable_base,
                                                 size_t slot_count) {
    bindings_.set_from_image(resolver_.image());
    const auto& cn = bindings_.get().cocos_node;
    if (!vtable_base || slot_count < cn.expected_slot_count ||
        cn.init_slot >= slot_count || cn.on_enter_slot >= slot_count ||
        cn.on_exit_slot >= slot_count || cn.cleanup_slot >= slot_count) {
        return false;
    }
    if (!hook_registry_.is_vtable_hooking_available()) return false;

    auto& st = *state_;
    if (!active_route.claim(state_)) {
        return false;
    }
    state_->bridge.store(&bridge_, std::memory_order_release);
    state_->tweens.store(&tweens_, std::memory_order_release);
    // Pre-populate fallback function pointers BEFORE patching VTable slots to eliminate
    // any concurrent call race window where a detour observes a missing vptr_map entry
    // (reading pristine targets via read_relro_pointer when backed by an AOT vtable bridge).
    auto read_slot_fn = [&](size_t slot_idx) -> void* {
        const uintptr_t va = reinterpret_cast<uintptr_t>(&vtable_base[slot_idx]);
        if (auto pristine = resolver_.image().read_relro_pointer(va)) {
            return reinterpret_cast<void*>(*pristine);
        }
        return vtable_base[slot_idx];
    };
    void* orig_init_ptr = read_slot_fn(cn.init_slot);
    void* orig_enter_ptr = read_slot_fn(cn.on_enter_slot);
    void* orig_exit_ptr = read_slot_fn(cn.on_exit_slot);
    void* orig_cleanup_ptr = read_slot_fn(cn.cleanup_slot);
    {
        std::lock_guard lock(st.mutex);
        if (st.vptr_map.count(vtable_base) > 0) return true;
        st.vptr_map.emplace(
            vtable_base,
            HookedSceneEntry{
                std::move(scene_name),
                nullptr,
                nullptr,
                nullptr,
                nullptr,
                reinterpret_cast<InitFn>(orig_init_ptr),
                reinterpret_cast<LifecycleFn>(orig_enter_ptr),
                reinterpret_cast<LifecycleFn>(orig_exit_ptr),
                reinterpret_cast<LifecycleFn>(orig_cleanup_ptr),
                orig_cleanup_ptr != nullptr,
            });
    }

    ArkHookResult enter_res{};
    if (!hook_registry_.hook_vtable_slot(
            kHookOwner,
            &vtable_base[cn.on_enter_slot],
            reinterpret_cast<void*>(&hooked_scene_on_enter),
            0,
            &enter_res)) {
        std::lock_guard lock(st.mutex);
        st.vptr_map.erase(vtable_base);
        if (st.vptr_map.empty()) active_route.release(state_);
        return false;
    }

    ArkHookResult exit_res{};
    if (!hook_registry_.hook_vtable_slot(
            kHookOwner,
            &vtable_base[cn.on_exit_slot],
            reinterpret_cast<void*>(&hooked_scene_on_exit),
            0,
            &exit_res)) {
        hook_registry_.unhook(enter_res.handle, kHookOwner);
        std::lock_guard lock(st.mutex);
        st.vptr_map.erase(vtable_base);
        if (st.vptr_map.empty()) active_route.release(state_);
        return false;
    }

    ArkHookResult init_res{};
    bool init_ok = false;
    if (orig_init_ptr != nullptr) {
        init_ok = hook_registry_.hook_vtable_slot(
            kHookOwner,
            &vtable_base[cn.init_slot],
            reinterpret_cast<void*>(&hooked_scene_init),
            0,
            &init_res);
    }

    ArkHookResult cleanup_res{};
    bool cleanup_ok = false;
    if (orig_cleanup_ptr != nullptr) {
        cleanup_ok = hook_registry_.hook_vtable_slot(
            kHookOwner,
            &vtable_base[cn.cleanup_slot],
            reinterpret_cast<void*>(&hooked_scene_cleanup),
            0,
            &cleanup_res);
    }

    handles_.push_back(enter_res.handle);
    handles_.push_back(exit_res.handle);
    if (init_ok) handles_.push_back(init_res.handle);
    if (cleanup_ok) handles_.push_back(cleanup_res.handle);

    std::lock_guard lock(st.mutex);
    if (auto it = st.vptr_map.find(vtable_base); it != st.vptr_map.end()) {
        it->second.next_init = init_ok ? init_res.next_fn_slot : nullptr;
        it->second.next_on_enter = enter_res.next_fn_slot;
        it->second.next_on_exit = exit_res.next_fn_slot;
        it->second.next_cleanup = cleanup_ok ? cleanup_res.next_fn_slot : nullptr;
        it->second.fallback_init = init_ok ? reinterpret_cast<InitFn>(init_res.original_fn) : nullptr;
        it->second.fallback_on_enter = reinterpret_cast<LifecycleFn>(enter_res.original_fn);
        it->second.fallback_on_exit = reinterpret_cast<LifecycleFn>(exit_res.original_fn);
        it->second.fallback_cleanup = cleanup_ok ? reinterpret_cast<LifecycleFn>(cleanup_res.original_fn) : nullptr;
        it->second.has_cleanup_hook = cleanup_ok;
    }
    return true;
}

void SceneLifecycleService::uninstall() {
    for (uint64_t h : handles_) {
        hook_registry_.unhook(h, kHookOwner);
    }
    handles_.clear();

    active_route.release(state_);
    auto& st = *state_;
    st.bridge.store(nullptr, std::memory_order_release);
    st.tweens.store(nullptr, std::memory_order_release);
    SceneLifecycleState::Presentation retired;
    std::lock_guard lock(st.mutex);
    st.vptr_map.clear();
    st.active_roots.clear();
    std::swap(retired, st.presentation);
    st.custom_scenes.clear();
    st.director_get_instance = nullptr;
    st.pre_init_subs.clear();
    st.init_subs.clear();
    st.enter_subs.clear();
    st.exit_subs.clear();
}

uint64_t SceneLifecycleService::add_pre_init_listener(ScenePreInitListener cb) {
    auto& st = *state_;
    std::lock_guard lock(st.mutex);
    const uint64_t id = st.next_sub_id++;
    st.pre_init_subs.push_back({id, std::move(cb)});
    return id;
}

bool SceneLifecycleService::is_scene_initialized(void* scene) const {
    auto& st = *state_;
    std::lock_guard lock(st.mutex);
    const auto it = st.active_roots.find(scene);
    return it != st.active_roots.end() && it->second.initialized;
}

uint64_t SceneLifecycleService::add_init_listener(SceneInitListener cb) {
    auto& st = *state_;
    std::lock_guard lock(st.mutex);
    const uint64_t id = st.next_sub_id++;
    st.init_subs.push_back({id, std::move(cb)});
    return id;
}

uint64_t SceneLifecycleService::add_enter_listener(SceneEnterListener cb) {
    auto& st = *state_;
    std::lock_guard lock(st.mutex);
    const uint64_t id = st.next_sub_id++;
    st.enter_subs.push_back({id, std::move(cb)});
    return id;
}

uint64_t SceneLifecycleService::add_exit_listener(SceneExitListener cb) {
    auto& st = *state_;
    std::lock_guard lock(st.mutex);
    const uint64_t id = st.next_sub_id++;
    st.exit_subs.push_back({id, std::move(cb)});
    return id;
}

void SceneLifecycleService::remove_listener(uint64_t id) {
    auto& st = *state_;
    std::lock_guard lock(st.mutex);
    st.pre_init_subs.erase(
        std::remove_if(st.pre_init_subs.begin(), st.pre_init_subs.end(),
                       [&](const auto& s) { return s.id == id; }),
        st.pre_init_subs.end());
    st.init_subs.erase(
        std::remove_if(st.init_subs.begin(), st.init_subs.end(),
                       [&](const auto& s) { return s.id == id; }),
        st.init_subs.end());
    st.enter_subs.erase(
        std::remove_if(st.enter_subs.begin(), st.enter_subs.end(),
                       [&](const auto& s) { return s.id == id; }),
        st.enter_subs.end());
    st.exit_subs.erase(
        std::remove_if(st.exit_subs.begin(), st.exit_subs.end(),
                       [&](const auto& s) { return s.id == id; }),
        st.exit_subs.end());
}

size_t SceneLifecycleService::hooked_scene_count() const {
    std::lock_guard lock(state_->mutex);
    return state_->vptr_map.size();
}

void* SceneLifecycleService::current_init_scene() noexcept {
    return ui_current_init_scene();
}

bool SceneLifecycleService::bind_scene_factory(const core::IBinaryImage& image) {
    bindings_.set_from_image(image);
    core::SignatureResolver sig(image);
    using RW = bindings::GameplayRewindSignatures;
    using HR = bindings::GameplayHotRebuildSignatures;
    using CF = bindings::CustomSceneFactorySignatures;

    auto op_new = sig.verify_entry(RW::kOperatorNewPlt);
    auto ctor = sig.verify_entry(CF::kSceneCtor);
    auto start_ctor = sig.verify_entry(CF::kStartSceneCtor);
    auto autorelease = sig.verify_entry(HR::kRefAutorelease);
    auto release = sig.verify_entry(HR::kRefRelease);
    auto dir_inst = sig.verify_entry(RW::kDirectorGetInstance);
    auto dir_push = sig.verify_entry(CF::kDirectorPushScene);
    auto dir_replace = sig.verify_entry(RW::kDirectorReplaceScene);
    auto tex_get = sig.verify_entry(CF::kTextureCacheGet);
    auto tex_remove_unused = sig.verify_entry(CF::kTextureCacheRemoveUnused);
    if (start_ctor) {
        native_start_scene_ctor_ = reinterpret_cast<decltype(native_start_scene_ctor_)>(*start_ctor);
    }
    if (tex_get && tex_remove_unused) {
        native_director_get_texture_cache_ =
            reinterpret_cast<decltype(native_director_get_texture_cache_)>(*tex_get);
        native_texture_cache_remove_unused_ =
            reinterpret_cast<decltype(native_texture_cache_remove_unused_)>(*tex_remove_unused);
    }
    if (dir_inst) native_director_get_instance_ = reinterpret_cast<decltype(native_director_get_instance_)>(*dir_inst);
    if (!op_new || !ctor || !autorelease || !release || !dir_inst || !dir_push || !dir_replace) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "SceneLifecycle",
                         "Custom scene factory signature verification incomplete; falling back to host-scoped roots");
        }
        return false;
    }

    native_op_new_ = reinterpret_cast<decltype(native_op_new_)>(*op_new);
    native_scene_ctor_ = reinterpret_cast<decltype(native_scene_ctor_)>(*ctor);
    native_ref_autorelease_ = reinterpret_cast<decltype(native_ref_autorelease_)>(*autorelease);
    native_ref_release_ = reinterpret_cast<decltype(native_ref_release_)>(*release);
    native_director_push_scene_ = reinterpret_cast<decltype(native_director_push_scene_)>(*dir_push);
    native_director_replace_scene_ = reinterpret_cast<decltype(native_director_replace_scene_)>(*dir_replace);
    {
        std::lock_guard lock(state_->mutex);
        state_->director_get_instance = native_director_get_instance_;
        state_->bindings.set_from_image(image);
    }
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "SceneLifecycle",
                     "Bound native cocos2d::Scene factory & Director push/pop/replace adapter");
    }
    return true;
}

bool SceneLifecycleService::has_native_scene_factory() const noexcept {
    return native_op_new_ != nullptr && native_scene_ctor_ != nullptr &&
           native_ref_autorelease_ != nullptr && native_ref_release_ != nullptr &&
           native_director_get_instance_ != nullptr &&
           native_director_push_scene_ != nullptr && native_director_replace_scene_ != nullptr;
}

ArkNodeHandle SceneLifecycleService::create_and_present_custom_scene(std::string_view scene_id,
                                                                     bool push_mode,
                                                                     void** out_native_scene) {
    if (out_native_scene) *out_native_scene = nullptr;
    if (scene_id.empty()) return kInvalidNodeHandle;

    void* scene_ptr = nullptr;
    if (has_native_scene_factory()) {
        void* director = native_director_get_instance_();
        if (!director) return kInvalidNodeHandle;

        const auto& b = bindings_.get();
        const size_t alloc_sz = b.director.scene_alloc_size;
        void* mem = native_op_new_(alloc_sz);
        if (!mem) return kInvalidNodeHandle;
        std::memset(mem, 0, alloc_sz);
        native_scene_ctor_(mem);

        void** vptr = nullptr;
        std::memcpy(&vptr, mem, sizeof(vptr));
        bool init_ok = false;
        if (vptr && vptr[b.director.scene_init_slot]) {
            init_ok = reinterpret_cast<InitFn>(vptr[b.director.scene_init_slot])(mem);
        }
        if (!init_ok) {
            native_ref_release_(mem);
            return kInvalidNodeHandle;
        }
        native_ref_autorelease_(mem);
        scene_ptr = mem;

        const ArkNodeHandle root = bridge_.register_scene_root(scene_ptr, scene_id);
        {
            std::lock_guard lock(state_->mutex);
            state_->active_roots.insert_or_assign(scene_ptr, SceneLifecycleState::SceneRoot{root, true});
            state_->custom_scenes.insert_or_assign(
                scene_ptr, SceneLifecycleState::CustomSceneRecord{root, std::string(scene_id)});
        }

        if (push_mode) {
            native_director_push_scene_(director, scene_ptr);
        } else {
            native_director_replace_scene_(director, scene_ptr);
        }
        if (out_native_scene) *out_native_scene = scene_ptr;
        return root;
    }

    // Host / synthetic fallback (preserves identical SceneHandle & lifecycle semantics without native Director)
    const uint64_t seq = next_synthetic_scene_id_++;
    scene_ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(0x4B530000ull + (seq << 8)));
    const ArkNodeHandle root = bridge_.register_scene_root(scene_ptr, scene_id);
    {
        std::lock_guard lock(state_->mutex);
        state_->active_roots.insert_or_assign(scene_ptr, SceneLifecycleState::SceneRoot{root, true});
    }
    if (out_native_scene) *out_native_scene = scene_ptr;
    return root;
}

bool SceneLifecycleService::dismiss_custom_scene(ArkNodeHandle root, bool was_pushed) {
    if (root == kInvalidNodeHandle) return false;
    void* scene_ptr = bridge_.owner_scene_of(root);
    if (!scene_ptr) return false;

    tweens_.cancel_for_scene(scene_ptr);
    std::vector<SceneExitListener> exit_cbs;
    {
        std::lock_guard lock(state_->mutex);
        state_->active_roots.erase(scene_ptr);
        state_->custom_scenes.erase(scene_ptr);
        for (const auto& s : state_->exit_subs) exit_cbs.push_back(s.cb);
    }
    for (const auto& cb : exit_cbs) {
        if (cb) cb("CustomScene", root);
    }
    bridge_.cleanup_scene(scene_ptr, !has_native_scene_factory());

    if (has_native_scene_factory() && was_pushed) {
        void* director = native_director_get_instance_();
        if (director) {
            const bindings::DirectorView dir(director, bindings_.get());
            void** stack_begin = dir.scenes_stack_begin();
            void** stack_end = dir.scenes_stack_end();
            void* running_scene = dir.running_scene();
            void* next_scene = dir.next_scene();

            if (stack_begin && stack_end && (stack_end - stack_begin) >= 2 && *(stack_end - 1) == scene_ptr) {
                void** new_end = stack_end - 1;
                dir.set_scenes_stack_end(new_end);
                if (running_scene == scene_ptr) {
                    dir.set_send_cleanup_to_scene(1);
                    dir.set_next_scene(*(new_end - 1));
                } else if (next_scene == scene_ptr) {
                    dir.set_next_scene(nullptr);
                }
                native_ref_release_(scene_ptr);
            }
        }
    }
    return true;
}

bool SceneLifecycleService::can_return_to_start_scene() const noexcept {
    return native_op_new_ != nullptr &&
           native_start_scene_ctor_ != nullptr &&
           native_director_get_instance_ != nullptr &&
           native_director_replace_scene_ != nullptr;
}

bool SceneLifecycleService::return_to_start_scene() {
    if (!can_return_to_start_scene()) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "SceneLifecycle",
                         "return_to_start_scene unavailable: StartScene/Director signatures not bound");
        }
        return false;
    }
    void* director = native_director_get_instance_();
    if (!director) return false;

    const auto& b = bindings_.get();
    const size_t alloc_sz = b.director.start_scene_alloc_size;
    if (alloc_sz < b.director.scene_alloc_size) return false;

    void* mem = native_op_new_(alloc_sz);
    if (!mem) return false;
    std::memset(mem, 0, alloc_sz);
    // Verified across 6.x and 7.3.1+: StartScene::StartScene calls Scene::Scene and Ref::autorelease().
    native_start_scene_ctor_(mem);

    void** vptr = nullptr;
    std::memcpy(&vptr, mem, sizeof(vptr));
    bool init_ok = false;
    if (vptr && vptr[b.director.scene_init_slot]) {
        init_ok = reinterpret_cast<InitFn>(vptr[b.director.scene_init_slot])(mem);
    }
    if (!init_ok) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "SceneLifecycle", "StartScene::init() returned false");
        }
        return false;
    }
    native_director_replace_scene_(director, mem);
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "SceneLifecycle", "Scheduled safe Director::replaceScene(StartScene)");
    }
    return true;
}

bool SceneLifecycleService::purge_texture_cache() {
    if (!native_director_get_instance_ || !native_director_get_texture_cache_ ||
        !native_texture_cache_remove_unused_) {
        return false;
    }
    void* director = native_director_get_instance_();
    if (!director) return false;
    void* tex_cache = native_director_get_texture_cache_(director);
    if (!tex_cache) return false;
    native_texture_cache_remove_unused_(tex_cache);
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "SceneLifecycle", "Purged unused Cocos2d-x TextureCache entries");
    }
    return true;
}

} // namespace ark::runtime
