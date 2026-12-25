#include "ui_service/scene_lifecycle_internal.hpp"

#include <utility>

namespace ark::runtime {

namespace scene_lifecycle_detail {

bool& replace_scene_bypass_flag() noexcept {
    thread_local bool flag = false;
    return flag;
}

core::CallbackRoute<SceneLifecycleState>& active_route() noexcept {
    // Only the native callback route is process-wide. Subscriptions and cached
    // values belong to the service, even before installation and after teardown.
    static core::CallbackRoute<SceneLifecycleState> route;
    return route;
}

void reconcile_replaced_custom_scenes(SceneLifecycleState& st) {
    if (!st.has_custom_scenes.load(std::memory_order_acquire)) return;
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

        auto shutter_holds_scene = [&](void* wrapper, void* target) -> bool {
            if (!wrapper || !target) return false;
            void** vptr = core::ShadowVTableManager::canonical_vtable(wrapper);
            if (!vptr) return false;
            const bool is_trans = (st.shutter_vtable != nullptr && vptr == st.shutter_vtable) ||
                                  st.transition_vtables.contains(vptr);
            if (!is_trans) return false;
            const size_t in_off = st.bindings.get().director.scene_alloc_size;
            if (in_off < 0x100) return false;
            void* in_scene = nullptr;
            void* out_scene = nullptr;
            std::memcpy(&in_scene, static_cast<const uint8_t*>(wrapper) + in_off, sizeof(in_scene));
            std::memcpy(&out_scene, static_cast<const uint8_t*>(wrapper) + in_off + sizeof(void*), sizeof(out_scene));
            return in_scene == target || out_scene == target;
        };

        auto is_live_in_director = [&](void* ptr) -> bool {
            if (!ptr) return false;
            if (ptr == running || ptr == next) return true;
            if (shutter_holds_scene(running, ptr) || shutter_holds_scene(next, ptr) ||
                shutter_holds_scene(st.transition_fsm.active_shutter, ptr)) {
                return true;
            }
            if (stack_begin && stack_end && stack_end > stack_begin) {
                for (void** it = stack_begin; it < stack_end; ++it) {
                    if (*it == ptr || shutter_holds_scene(*it, ptr)) return true;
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
        st.has_custom_scenes.store(!st.custom_scenes.empty(), std::memory_order_release);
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

} // namespace scene_lifecycle_detail

namespace {

using namespace scene_lifecycle_detail;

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

bool hooked_scene_init(void* self) {
    if (!self) return false;
    auto route = active_route().acquire();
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

    struct InitScope {
        void* prev;
        explicit InitScope(void* cur) noexcept : prev(ui_current_init_scene()) {
            ui_set_current_init_scene(cur);
        }
        ~InitScope() noexcept { ui_set_current_init_scene(prev); }
    } scope(self);

#if defined(ARK_F01_NATIVE_TRACE)
    const auto call = st.trace(scene_name, "init.begin");
#endif
    const bool ok = orig ? orig(self) : false;
#if defined(ARK_F01_NATIVE_TRACE)
    st.trace(scene_name, "init.return", call);
#endif
    if (!ok) return false;

    const ArkNodeHandle root = get_or_register_root(st, self, scene_name, true);
#if defined(ARK_F01_NATIVE_TRACE)
    if (root) st.trace(scene_name, "init.emit", call, root);
#endif
    if (root) {
        for (const auto& cb : listeners) {
            cb(scene_name, root);
        }
        if (SceneLifecycleService::classify_role(scene_name) == SceneRole::Main) {
            std::lock_guard lock(st.mutex);
            auto& fsm = st.transition_fsm;
            if (fsm.state.phase == NativeTransitionPhase::Midpoint) {
                fsm.state.phase = NativeTransitionPhase::Opening;
            }
        }
    }
    return true;
}

void hooked_scene_on_enter(void* self) {
    if (!self) return;
    auto route = active_route().acquire();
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
    auto route = active_route().acquire();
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
    if (SceneLifecycleService::classify_role(scene_name) == SceneRole::Main) {
        std::lock_guard lock(st.mutex);
        auto& fsm = st.transition_fsm;
        if (fsm.state.active && fsm.active_shutter != nullptr &&
            fsm.state.phase == NativeTransitionPhase::Closing) {
            fsm.state.phase = NativeTransitionPhase::Midpoint;
            st.presentation.signal(SceneSignal::Midpoint, st.presentation.view);
        }
    }
}

void hooked_scene_cleanup(void* self) {
    if (!self) return;
    auto route = active_route().acquire();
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
    state_->owner_service = this;
    state_->logger = logger;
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
    const auto& cur = core::current_owner();
    std::erase_if(p.borrows, [&](const auto& row) { return row.second.owner == cur; });
    for (auto& [_, sub] : p.observers) {
        if (sub.owner == cur) retired.push_back(std::move(sub.callback));
    }
    std::erase_if(p.observers, [](const auto& row) { return !row.second.callback; });
    std::erase_if(state_->return_routes, [&](const auto& r) { return r.owner == cur; });
    if (state_->transition_fsm.state.custom_owned && state_->transition_fsm.custom_owner == cur) {
        state_->transition_fsm.custom_token = 0;
        state_->transition_fsm.custom_owner.reset();
        state_->transition_fsm.state.custom_owned = false;
        state_->transition_fsm.state.custom_owner_mod.clear();
        if (!state_->transition_fsm.active_shutter) {
            state_->transition_fsm.state.active = false;
            state_->transition_active.store(false, std::memory_order_release);
            state_->transition_fsm.state.phase = NativeTransitionPhase::Idle;
        }
    }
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
        !(slot == "results" && is_result_scene_name(name))) return {};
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
        state_->sync_fast_flags_locked();
    }
    return p.view.scene_generation;
}

SceneRole SceneLifecycleService::classify_role(std::string_view name) noexcept {
    using Names = bindings::CoreTargetNames;
    if (name == Names::kTopBar) return SceneRole::Embedded;
    if (name == Names::kPauseLayer || name == Names::kSettingsLayerV2 ||
        name == Names::kPartnerSelectDialog || name == Names::kPartnerSelectExpanded ||
        name == Names::kHiddenSongIntroLayer ||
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
    state_->sync_fast_flags_locked();
    return v.scene_generation;
}

void SceneLifecycleService::post_enter(uint64_t generation) {
    std::lock_guard lock(state_->mutex);
    auto& p = state_->presentation;
    if (p.view.scene_generation != generation || p.view.phase != ScenePhase::Entered) return;
    p.view.phase = ScenePhase::Posted;
    p.changed();
    state_->sync_fast_flags_locked();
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
        state_->sync_fast_flags_locked();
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
    // Lock-free steady-state check: when main root and phase have not changed, avoid acquiring mutex.
    const ArkNodeHandle fast_main = state_->fast_main_root.load(std::memory_order_acquire);
    const auto fast_phase = static_cast<ScenePhase>(state_->fast_phase.load(std::memory_order_acquire));
    if (!fast_main || fast_phase == ScenePhase::Entered) return false;
    const bool fast_shown = (fast_main == root && visible);
    const bool fast_mounted = fast_shown && layout_valid && state_->fast_initialized.load(std::memory_order_acquire);
    const auto fast_next = fast_mounted ? ScenePhase::Ready : fast_shown ? ScenePhase::Visible : ScenePhase::Posted;
    if (fast_phase == fast_next) return false;

    std::lock_guard lock(state_->mutex);
    auto& p = state_->presentation;
    auto& v = p.view;
    if (!v.main || v.phase == ScenePhase::Entered) return false;
    const bool shown = v.main == root && visible;
    const bool mounted = shown && layout_valid && v.initialized;
    const auto phase = mounted ? ScenePhase::Ready : shown ? ScenePhase::Visible : ScenePhase::Posted;
    if (v.phase == phase) {
        state_->sync_fast_flags_locked();
        return false;
    }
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
    state_->sync_fast_flags_locked();
    return newly_ready;
}

bool SceneLifecycleService::sample_running() {
    if (state_->has_custom_scenes.load(std::memory_order_acquire)) {
        reconcile_replaced_custom_scenes(*state_);
    }
    void* director = native_director_get_instance_ ? native_director_get_instance_() : nullptr;
    void* running = nullptr;
    void* next = nullptr;
    if (director) {
        const bindings::DirectorView dir(director, bindings_.get());
        running = dir.running_scene();
        next = dir.next_scene();
    }

    // Reconcile TransitionShutter & custom transition watchdog only while a transition is active.
    if (state_->transition_active.load(std::memory_order_acquire)) {
        std::lock_guard lock(state_->mutex);
        auto& fsm = state_->transition_fsm;
        if (fsm.state.active) {
            const int64_t elapsed = steady_now_ms() - fsm.state.started_ms;
            if (fsm.state.custom_owned) {
                if (elapsed > 12000) {
                    fsm.custom_token = 0;
                    fsm.custom_owner.reset();
                    fsm.state.custom_owned = false;
                    fsm.state.custom_owner_mod.clear();
                    if (!fsm.active_shutter) {
                        fsm.state.active = false;
                        fsm.state.phase = NativeTransitionPhase::Idle;
                    }
                }
            } else if (fsm.active_shutter != nullptr) {
                const bool still_in_director = (running == fsm.active_shutter) || (next == fsm.active_shutter);
                if ((!still_in_director && elapsed > 1200) || elapsed > 10000) {
                    fsm.active_shutter = nullptr;
                    fsm.state.active = false;
                    fsm.state.phase = NativeTransitionPhase::Idle;
                    fsm.state.redirected = false;
                }
            } else if (elapsed > 4000) {
                fsm.state.active = false;
                fsm.state.phase = NativeTransitionPhase::Idle;
                fsm.state.redirected = false;
            }
            state_->transition_active.store(fsm.state.active, std::memory_order_release);
        }
    }

    const ArkNodeHandle root = state_->fast_main_root.load(std::memory_order_acquire);
    if (!root || !director) return false;
    const auto* owner = bridge_.owner_scene_of(root);
    if (!owner || !bridge_.is_valid(root) || running != owner) {
        return observe_running(0, false, false);
    }
    if (state_->has_custom_scenes.load(std::memory_order_acquire)) {
        bool is_custom = false;
        {
            std::lock_guard lock(state_->mutex);
            is_custom = state_->custom_scenes.contains(const_cast<void*>(owner));
        }
        if (is_custom) {
            return observe_running(root, true, true);
        }
    }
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
    state_->has_custom_scenes.store(!state_->custom_scenes.empty(), std::memory_order_release);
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
        "BeyondGameResultScene",
        "BreachedGameResultScene",
        "LinkPlayGameResultScene",
        "ParallelLinkPlayGameResultScene",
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
        bindings::CoreTargetNames::kPartnerSelectExpanded,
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
    if (install_transition_shutter_hooks() && logger_) {
        logger_->log(ARK_LOG_INFO, "SceneLifecycle", "Hooked TransitionShutter onEnter/onExit for transition FSM");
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
    if (!active_route().claim(state_)) {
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
        if (st.vptr_map.empty()) active_route().release(state_);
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
        if (st.vptr_map.empty()) active_route().release(state_);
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
    cleanup_persistent_overlay();
    if (replace_scene_hook_handle_ != 0) {
        hook_registry_.unhook(replace_scene_hook_handle_, kHookOwner);
        replace_scene_hook_handle_ = 0;
    }
    for (uint64_t h : handles_) {
        hook_registry_.unhook(h, kHookOwner);
    }
    handles_.clear();

    active_route().release(state_);
    auto& st = *state_;
    st.bridge.store(nullptr, std::memory_order_release);
    st.tweens.store(nullptr, std::memory_order_release);
    SceneLifecycleState::Presentation retired;
    std::lock_guard lock(st.mutex);
    st.vptr_map.clear();
    st.active_roots.clear();
    std::swap(retired, st.presentation);
    st.custom_scenes.clear();
    st.sync_fast_flags_locked();
    st.return_routes.clear();
    st.return_route_resolver = {};
    st.transition_fsm = {};
    st.shutter_vtable = nullptr;
    st.transition_vtables.clear();
    st.next_shutter_on_enter = nullptr;
    st.next_shutter_on_exit = nullptr;
    st.fallback_shutter_on_enter = nullptr;
    st.fallback_shutter_on_exit = nullptr;
    st.next_replace_scene = nullptr;
    st.fallback_replace_scene = nullptr;
    st.shutter_create = nullptr;
    st.ref_retain = nullptr;
    st.ref_release = nullptr;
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

} // namespace ark::runtime
