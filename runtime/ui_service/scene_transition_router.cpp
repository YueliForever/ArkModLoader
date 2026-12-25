#include "ui_service/scene_lifecycle_internal.hpp"

namespace ark::runtime {

namespace scene_lifecycle_detail {

std::string resolve_scene_name_locked(const SceneLifecycleState& st, void* scene_ptr) {
    if (!scene_ptr) return {};
    if (const auto cit = st.custom_scenes.find(scene_ptr); cit != st.custom_scenes.end()) {
        return cit->second.scene_id;
    }
    if (const auto ait = st.active_roots.find(scene_ptr); ait != st.active_roots.end() && !ait->second.name.empty()) {
        return ait->second.name;
    }
    void** vptr = core::ShadowVTableManager::canonical_vtable(scene_ptr);
    if (const auto vit = st.vptr_map.find(vptr); vit != st.vptr_map.end()) {
        return vit->second.scene_name;
    }
    return {};
}

void* unwrap_shutter_target_locked(const SceneLifecycleState& st, void* scene_ptr, bool* out_was_shutter) {
    if (out_was_shutter) *out_was_shutter = false;
    if (!scene_ptr) return scene_ptr;
    void** vptr = core::ShadowVTableManager::canonical_vtable(scene_ptr);
    if (!vptr) return scene_ptr;
    const bool is_shutter = (st.shutter_vtable != nullptr && vptr == st.shutter_vtable);
    const bool is_transition = is_shutter || st.transition_vtables.contains(vptr);
    if (!is_transition) return scene_ptr;
    if (out_was_shutter) *out_was_shutter = is_transition;
    const size_t in_off = st.bindings.get().director.scene_alloc_size;
    if (in_off < 0x100) return scene_ptr;
    void* in_scene = nullptr;
    std::memcpy(&in_scene, static_cast<const uint8_t*>(scene_ptr) + in_off, sizeof(in_scene));
    return in_scene ? in_scene : scene_ptr;
}

std::optional<ReturnRouteInfo> evaluate_return_route_locked(SceneLifecycleState& st,
                                                            std::string_view current_main,
                                                            std::string_view raw_target_name) {
    if (st.return_routes.empty() || raw_target_name.empty()) return std::nullopt;
    const std::string cur_canon = canonical_route_scene_name(current_main);
    const std::string tgt_canon = canonical_route_scene_name(raw_target_name);
    std::optional<ReturnRouteInfo> matched;
    std::vector<uint64_t> expired_ids;

    for (auto it = st.return_routes.rbegin(); it != st.return_routes.rend(); ++it) {
        const auto& r = *it;
        if (r.owner && !r.owner->active()) {
            expired_ids.push_back(r.id);
            continue;
        }
        if (route_name_matches(r.spec.keep_across, tgt_canon)) {
            continue;
        }
        const bool from_ok = r.spec.from_scenes.empty() || route_name_matches(r.spec.from_scenes, cur_canon);
        if (from_ok && route_name_matches(r.spec.intercept_targets, tgt_canon)) {
            matched = ReturnRouteInfo{r.id, r.owner_mod_id, r.spec};
            if (r.spec.once) expired_ids.push_back(r.id);
            break;
        }
        // Expire stale one-shot routes if we already left a guarded source scene toward an unrelated destination.
        if (r.spec.once && !r.spec.from_scenes.empty() && route_name_matches(r.spec.from_scenes, cur_canon) &&
            !route_name_matches(r.spec.keep_across, tgt_canon)) {
            expired_ids.push_back(r.id);
        }
    }
    if (!expired_ids.empty()) {
        std::erase_if(st.return_routes, [&](const auto& r) {
            return std::find(expired_ids.begin(), expired_ids.end(), r.id) != expired_ids.end();
        });
    }
    return matched;
}

void hooked_shutter_on_enter(void* self) {
    if (!self) return;
    auto route = active_route().acquire();
    if (!route) return;
    auto& st = *route;
    LifecycleFn orig = nullptr;
    std::optional<ReturnRouteInfo> matched;
    ReturnRouteResolver resolver;
    SceneLifecycleService* svc = nullptr;
    core::ILogger* log = nullptr;
    void (*ref_retain)(void*) = nullptr;
    void (*ref_release)(void*) = nullptr;
    void* old_target = nullptr;
    size_t in_off = 0;
    std::string from_name;
    std::string to_name;
    {
        std::lock_guard lock(st.mutex);
        orig = core::load_chained_next_slot<LifecycleFn>(st.next_shutter_on_enter);
        if (!orig) orig = st.fallback_shutter_on_enter;
        bool was_shutter = false;
        void* target = unwrap_shutter_target_locked(st, self, &was_shutter);
        to_name = resolve_scene_name_locked(st, target);
        from_name = st.presentation.view.name;
        auto& fsm = st.transition_fsm;
        fsm.active_shutter = self;
        fsm.state.active = true;
        st.transition_active.store(true, std::memory_order_release);
        fsm.state.phase = NativeTransitionPhase::Closing;
        fsm.state.used_shutter = true;
        fsm.state.from_scene = from_name;
        if (!to_name.empty()) fsm.state.to_scene = to_name;
        fsm.state.transition_id = fsm.next_id++;
        fsm.state.started_ms = steady_now_ms();

        // Fallback return-route redirection via TransitionShutter VTable swap when
        // Director::replaceScene inline hooking is unavailable (e.g. AOT-bridged APK
        // without an inline stub at Director::replaceScene).
        const bool replace_hook_active = (st.next_replace_scene != nullptr);
        in_off = st.bindings.get().director.scene_alloc_size;
        if (!replace_hook_active && !replace_scene_bypass_flag() && was_shutter &&
            target != nullptr && target != self && !to_name.empty() &&
            in_off >= 0x100 && st.ref_retain && st.ref_release && st.owner_service) {
            matched = evaluate_return_route_locked(st, from_name, to_name);
            if (matched) {
                resolver = st.return_route_resolver;
                svc = st.owner_service;
                log = st.logger;
                ref_retain = st.ref_retain;
                ref_release = st.ref_release;
                old_target = target;
                if (!matched->spec.target_scene.empty()) {
                    fsm.state.to_scene = matched->spec.target_scene;
                    fsm.state.redirected = true;
                }
            }
        }
    }

    if (matched && svc && old_target) {
        struct BypassGuard {
            bool prev;
            BypassGuard() : prev(replace_scene_bypass_flag()) { replace_scene_bypass_flag() = true; }
            ~BypassGuard() { replace_scene_bypass_flag() = prev; }
        } guard;

        if (matched->spec.defer_redirect && matched->spec.on_intercept) {
            const bool handled = matched->spec.on_intercept(*matched, to_name, from_name);
            if (handled) {
                {
                    std::lock_guard lock(st.mutex);
                    st.transition_fsm.state.redirected = true;
                }
                if (log) {
                    log->log(ARK_LOG_INFO, "SceneLifecycle",
                             "Return route #" + std::to_string(matched->id) + " deferred " + to_name +
                             " (from " + from_name + ") to owner '" + matched->owner_mod_id +
                             "' (TransitionShutter fallback)");
                }
                return;
            }
        }

        if (!matched->spec.target_scene.empty()) {
            void* new_scene = nullptr;
            ArkNodeHandle new_root = kInvalidNodeHandle;
            std::string redirected_name = matched->spec.target_scene;
            bool is_custom_target = false;

            if (is_supported_native_scene_target(matched->spec.target_scene)) {
                std::string err;
                // TransitionShutter invokes _inScene->init() at shutter midpoint; keep uninitialized now.
                new_scene = svc->construct_native_scene_object(matched->spec.target_scene, /*call_init_now=*/false, &err);
                if (!new_scene && log) {
                    log->log(ARK_LOG_WARN, "SceneLifecycle",
                             "Return route #" + std::to_string(matched->id) + " shutter-swap native target failed: " + err);
                }
            } else if (resolver) {
                RedirectSceneResult res = resolver(*matched, to_name);
                if (res.native_scene != nullptr) {
                    new_scene = res.native_scene;
                    new_root = res.root;
                    is_custom_target = true;
                    if (!res.scene_name.empty()) redirected_name = res.scene_name;
                }
            }

            if (new_scene != nullptr) {
                if (is_custom_target) {
                    // Custom scenes are already initialized by create_custom_scene_detached();
                    // present them directly via Director::replaceScene instead of letting
                    // TransitionShutter invoke _inScene->init() a second time at shutter midpoint.
                    CustomScenePresentOptions popts{};
                    popts.push_mode = false;
                    popts.use_shutter = false;
                    popts.allow_during_transition = true;
                    std::string perr;
                    if (svc->present_custom_scene_detached(new_root, redirected_name, popts, &perr)) {
                        {
                            std::lock_guard lock(st.mutex);
                            st.transition_fsm.active_shutter = nullptr;
                            st.transition_fsm.state.active = false;
                            st.transition_active.store(false, std::memory_order_release);
                            st.transition_fsm.state.phase = NativeTransitionPhase::Idle;
                            st.transition_fsm.state.to_scene = redirected_name;
                            st.transition_fsm.state.redirected = true;
                        }
                        if (log) {
                            log->log(ARK_LOG_INFO, "SceneLifecycle",
                                     "Return route #" + std::to_string(matched->id) + " redirected " + to_name +
                                     " -> " + redirected_name + " (direct custom handoff from TransitionShutter)");
                        }
                        return;
                    }
                }
                // Native uninitialized target: swap TransitionShutter::_inScene before orig(self) runs
                // so the original target scene is released uninitialized and never flashes on screen.
                ref_retain(new_scene);
                std::memcpy(static_cast<uint8_t*>(self) + in_off, &new_scene, sizeof(new_scene));
                ref_release(old_target);
                {
                    std::lock_guard lock(st.mutex);
                    st.transition_fsm.state.to_scene = redirected_name;
                    st.transition_fsm.state.redirected = true;
                }
                if (log) {
                    log->log(ARK_LOG_INFO, "SceneLifecycle",
                             "Return route #" + std::to_string(matched->id) + " redirected " + to_name +
                             " -> " + redirected_name + " (TransitionShutter VTable swap)");
                }
                if (new_root != kInvalidNodeHandle) {
                    (void)svc->notify_custom_scene_enter(redirected_name, new_root);
                }
            } else {
                std::lock_guard lock(st.mutex);
                st.transition_fsm.state.to_scene = to_name;
                st.transition_fsm.state.redirected = false;
            }
        }
    }

    if (orig) orig(self);
}

void hooked_shutter_on_exit(void* self) {
    if (!self) return;
    auto route = active_route().acquire();
    if (!route) return;
    auto& st = *route;
    LifecycleFn orig = nullptr;
    {
        std::lock_guard lock(st.mutex);
        orig = core::load_chained_next_slot<LifecycleFn>(st.next_shutter_on_exit);
        if (!orig) orig = st.fallback_shutter_on_exit;
    }
    if (orig) orig(self);
    {
        std::lock_guard lock(st.mutex);
        auto& fsm = st.transition_fsm;
        if (fsm.active_shutter == self) {
            fsm.active_shutter = nullptr;
            if (!fsm.state.custom_owned) {
                fsm.state.active = false;
                st.transition_active.store(false, std::memory_order_release);
                fsm.state.phase = NativeTransitionPhase::Idle;
                fsm.state.redirected = false;
            }
        }
    }
}

void hooked_director_replace_scene(void* director, void* incoming_scene) {
    auto route = active_route().acquire();
    if (!route) return;
    auto& st = *route;

    ReplaceSceneFn orig = nullptr;
    {
        std::lock_guard lock(st.mutex);
        orig = core::load_chained_next_slot<ReplaceSceneFn>(st.next_replace_scene);
        if (!orig) orig = st.fallback_replace_scene;
    }
    if (!orig) return;

    if (replace_scene_bypass_flag() || !director || !incoming_scene) {
        orig(director, incoming_scene);
        return;
    }

    std::optional<ReturnRouteInfo> matched;
    std::string target_name;
    std::string from_scene_name;
    bool incoming_was_shutter = false;
    ReturnRouteResolver resolver;
    SceneLifecycleService* svc = nullptr;
    core::ILogger* log = nullptr;
    size_t route_count_before = 0;
    {
        std::lock_guard lock(st.mutex);
        route_count_before = st.return_routes.size();
        log = st.logger;
        void* unwrapped = unwrap_shutter_target_locked(st, incoming_scene, &incoming_was_shutter);
        target_name = resolve_scene_name_locked(st, unwrapped);
        from_scene_name = st.presentation.view.name;
        if (!target_name.empty()) {
            matched = evaluate_return_route_locked(st, from_scene_name, target_name);
        }
        if (matched) {
            resolver = st.return_route_resolver;
            svc = st.owner_service;
        }
    }

    if (!matched || !svc) {
        if (route_count_before > 0 && log) {
            log->log(ARK_LOG_DEBUG, "SceneLifecycle",
                     "replaceScene pass-through: from='" + from_scene_name + "' target='" + target_name +
                     "' wrapped=" + std::string(incoming_was_shutter ? "1" : "0") +
                     " active_routes=" + std::to_string(route_count_before));
        }
        orig(director, incoming_scene);
        return;
    }

    struct BypassGuard {
        bool prev;
        BypassGuard() : prev(replace_scene_bypass_flag()) { replace_scene_bypass_flag() = true; }
        ~BypassGuard() { replace_scene_bypass_flag() = prev; }
    } guard;

    if (matched->spec.defer_redirect && matched->spec.on_intercept) {
        const bool handled = matched->spec.on_intercept(*matched, target_name, from_scene_name);
        if (handled) {
            if (log) {
                log->log(ARK_LOG_INFO, "SceneLifecycle",
                         "Return route #" + std::to_string(matched->id) + " deferred " + target_name +
                         " (from " + from_scene_name + ") to owner '" + matched->owner_mod_id + "'");
            }
            return;
        }
        orig(director, incoming_scene);
        return;
    }

    void* redirected_scene = nullptr;
    ArkNodeHandle res_root = kInvalidNodeHandle;
    std::string redirected_name = matched->spec.target_scene;
    const bool want_shutter = matched->spec.use_shutter;

    if (is_supported_native_scene_target(matched->spec.target_scene)) {
        std::string err;
        // Native redirect: build target native scene cleanly.
        if (svc->present_native_scene(matched->spec.target_scene, want_shutter, matched->spec.shutter_style, &err)) {
            std::lock_guard lock(st.mutex);
            st.transition_fsm.state.redirected = true;
            if (log) {
                log->log(ARK_LOG_INFO, "SceneLifecycle",
                         "Return route #" + std::to_string(matched->id) + " redirected " + target_name +
                         " -> native " + matched->spec.target_scene);
            }
            return;
        }
        if (log) {
            log->log(ARK_LOG_WARN, "SceneLifecycle",
                     "Return route #" + std::to_string(matched->id) + " native redirect failed: " + err);
        }
        orig(director, incoming_scene);
        return;
    }

    NativeTransitionState prev_fsm_state{};
    {
        std::lock_guard lock(st.mutex);
        prev_fsm_state = st.transition_fsm.state;
        if (want_shutter && st.shutter_create != nullptr) {
            st.transition_fsm.state.active = true;
            st.transition_active.store(true, std::memory_order_release);
            st.transition_fsm.state.phase = NativeTransitionPhase::Closing;
            st.transition_fsm.state.from_scene = st.presentation.view.name;
            st.transition_fsm.state.to_scene = redirected_name;
            st.transition_fsm.state.shutter_style = matched->spec.shutter_style;
            st.transition_fsm.state.used_shutter = true;
            st.transition_fsm.state.redirected = true;
            st.transition_fsm.state.started_ms = steady_now_ms();
            st.transition_fsm.state.transition_id = st.transition_fsm.next_id++;
        }
    }

    if (resolver) {
        RedirectSceneResult res = resolver(*matched, target_name);
        if (res.native_scene != nullptr) {
            redirected_scene = res.native_scene;
            res_root = res.root;
            if (!res.scene_name.empty()) redirected_name = res.scene_name;
        }
    }

    if (!redirected_scene) {
        {
            std::lock_guard lock(st.mutex);
            st.transition_fsm.state = prev_fsm_state;
        }
        if (log) {
            log->log(ARK_LOG_WARN, "SceneLifecycle",
                     "Return route #" + std::to_string(matched->id) + " could not construct target '" +
                     matched->spec.target_scene + "'; falling back to original " + target_name);
        }
        orig(director, incoming_scene);
        return;
    }

    void* presented = redirected_scene;
    void* (*shutter_fn)(void*, int32_t) = nullptr;
    {
        std::lock_guard lock(st.mutex);
        shutter_fn = st.shutter_create;
        st.transition_fsm.state.redirected = true;
        st.transition_fsm.state.to_scene = redirected_name;
        st.transition_fsm.state.shutter_style = matched->spec.shutter_style;
    }
    if (want_shutter && shutter_fn) {
        if (void* wrapped = shutter_fn(redirected_scene, matched->spec.shutter_style)) {
            presented = wrapped;
            std::lock_guard lock(st.mutex);
            st.transition_fsm.active_shutter = wrapped;
        }
    }
    if (log) {
        log->log(ARK_LOG_INFO, "SceneLifecycle",
                 "Return route #" + std::to_string(matched->id) + " redirected " + target_name +
                 " -> " + redirected_name + (presented != redirected_scene ? " (TransitionShutter)" : " (direct)"));
    }
    if (res_root != kInvalidNodeHandle) {
        (void)svc->notify_custom_scene_enter(redirected_name, res_root);
    }
    orig(director, presented);
    if (presented == redirected_scene && res_root != kInvalidNodeHandle) {
        (void)svc->observe_running(res_root, true, true);
    }
}

} // namespace scene_lifecycle_detail

using namespace scene_lifecycle_detail;

bool SceneLifecycleService::install_transition_shutter_hooks() {
    bindings_.set_from_image(resolver_.image());
    {
        std::lock_guard lock(state_->mutex);
        state_->transition_vtables.clear();
        for (const auto& [cls_name, cls_info] : resolver_.classes()) {
            if (!cls_info.vtable_vaddr) continue;
            if (cls_name == "TransitionShutter" ||
                cls_name == "N7cocos2d15TransitionSceneE" ||
                cls_name == "TransitionScene" ||
                resolver_.is_derived_from(cls_name, "N7cocos2d15TransitionSceneE") ||
                resolver_.is_derived_from(cls_name, "TransitionScene")) {
                state_->transition_vtables.insert(reinterpret_cast<void**>(cls_info.vtable_vaddr));
            }
        }
    }
    const auto* rc = resolver_.find_class("TransitionShutter");
    if (!rc) return false;
    const auto& cn = bindings_.get().cocos_node;
    void** vtable_base = reinterpret_cast<void**>(rc->vtable_vaddr);
    if (!vtable_base || rc->vfunc_count() <= std::max(cn.on_enter_slot, cn.on_exit_slot)) return false;
    if (!hook_registry_.is_vtable_hooking_available()) return false;
    if (!active_route().claim(state_)) return false;

    auto read_slot_fn = [&](size_t slot_idx) -> void* {
        const uintptr_t va = reinterpret_cast<uintptr_t>(&vtable_base[slot_idx]);
        if (auto pristine = resolver_.image().read_relro_pointer(va)) {
            return reinterpret_cast<void*>(*pristine);
        }
        return vtable_base[slot_idx];
    };
    {
        std::lock_guard lock(state_->mutex);
        if (state_->shutter_vtable == vtable_base) return true;
        state_->shutter_vtable = vtable_base;
        state_->fallback_shutter_on_enter = reinterpret_cast<LifecycleFn>(read_slot_fn(cn.on_enter_slot));
        state_->fallback_shutter_on_exit = reinterpret_cast<LifecycleFn>(read_slot_fn(cn.on_exit_slot));
    }

    ArkHookResult enter_res{};
    if (!hook_registry_.hook_vtable_slot(kHookOwner, &vtable_base[cn.on_enter_slot],
                                         reinterpret_cast<void*>(&hooked_shutter_on_enter), 0, &enter_res)) {
        std::lock_guard lock(state_->mutex);
        state_->shutter_vtable = nullptr;
        return false;
    }
    ArkHookResult exit_res{};
    if (!hook_registry_.hook_vtable_slot(kHookOwner, &vtable_base[cn.on_exit_slot],
                                         reinterpret_cast<void*>(&hooked_shutter_on_exit), 0, &exit_res)) {
        hook_registry_.unhook(enter_res.handle, kHookOwner);
        std::lock_guard lock(state_->mutex);
        state_->shutter_vtable = nullptr;
        return false;
    }
    handles_.push_back(enter_res.handle);
    handles_.push_back(exit_res.handle);
    {
        std::lock_guard lock(state_->mutex);
        state_->next_shutter_on_enter = enter_res.next_fn_slot;
        state_->next_shutter_on_exit = exit_res.next_fn_slot;
        state_->fallback_shutter_on_enter = reinterpret_cast<LifecycleFn>(enter_res.original_fn);
        state_->fallback_shutter_on_exit = reinterpret_cast<LifecycleFn>(exit_res.original_fn);
    }
    return true;
}

bool SceneLifecycleService::install_replace_scene_hook() {
    if (replace_scene_hook_handle_ != 0) return true;
    if (!hook_registry_.is_inline_hooking_available()) return false;
    if (!active_route().claim(state_)) return false;
    {
        std::lock_guard lock(state_->mutex);
        state_->fallback_replace_scene = native_director_replace_scene_;
    }
    ArkHookResult res{};
    if (!hook_registry_.hook_inline_verified(kHookOwner,
                                             bindings::GameplayRewindSignatures::kDirectorReplaceScene,
                                             reinterpret_cast<void*>(&hooked_director_replace_scene),
                                             50, &res)) {
        if (logger_) {
            bool has_shutter_fallback = false;
            {
                std::lock_guard lock(state_->mutex);
                has_shutter_fallback =
                    (state_->shutter_vtable != nullptr && state_->ref_retain != nullptr && state_->ref_release != nullptr);
            }
            if (has_shutter_fallback) {
                logger_->log(ARK_LOG_INFO, "SceneLifecycle",
                             "Director::replaceScene inline hook unavailable; using TransitionShutter VTable return-route redirect");
            } else {
                logger_->log(ARK_LOG_WARN, "SceneLifecycle",
                             "Could not install Director::replaceScene inline hook; return route redirect degraded");
            }
        }
        return false;
    }
    replace_scene_hook_handle_ = res.handle;
    {
        std::lock_guard lock(state_->mutex);
        state_->next_replace_scene = res.next_fn_slot;
        state_->fallback_replace_scene = reinterpret_cast<ReplaceSceneFn>(res.original_fn);
    }
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "SceneLifecycle",
                     "Installed Director::replaceScene inline hook for return route redirection");
    }
    return true;
}

NativeTransitionState SceneLifecycleService::native_transition_state() const {
    std::lock_guard lock(state_->mutex);
    return state_->transition_fsm.state;
}

bool SceneLifecycleService::is_transitioning() const {
    bool fsm_active = false;
    bool custom_owned = false;
    void* shutter_ptr = nullptr;
    int64_t started_ms = 0;
    {
        std::lock_guard lock(state_->mutex);
        const auto& fsm = state_->transition_fsm;
        fsm_active = fsm.state.active;
        custom_owned = fsm.state.custom_owned;
        shutter_ptr = fsm.active_shutter;
        started_ms = fsm.state.started_ms;
    }
    if (native_director_get_instance_) {
        if (void* director = native_director_get_instance_()) {
            const bindings::DirectorView dir(director, bindings_.get());
            if (dir.next_scene() != nullptr) return true;
            if (shutter_ptr && dir.running_scene() == shutter_ptr) return true;
            if (fsm_active && !custom_owned && shutter_ptr && dir.running_scene() != shutter_ptr &&
                (steady_now_ms() - started_ms) > 1200) {
                std::lock_guard lock(state_->mutex);
                auto& fsm = state_->transition_fsm;
                if (fsm.active_shutter == shutter_ptr && !fsm.state.custom_owned) {
                    fsm.active_shutter = nullptr;
                    fsm.state.active = false;
                    state_->transition_active.store(false, std::memory_order_release);
                    fsm.state.phase = NativeTransitionPhase::Idle;
                    return false;
                }
            }
        }
    }
    return fsm_active;
}

uint64_t SceneLifecycleService::begin_custom_transition(std::string_view owner_mod_id,
                                                        std::string_view to_scene,
                                                        std::string* out_error) {
    if (!track_observer()) {
        if (out_error) *out_error = "retired owner";
        return 0;
    }
    if (is_transitioning()) {
        if (out_error) *out_error = "transition_in_progress";
        return 0;
    }
    std::lock_guard lock(state_->mutex);
    auto& fsm = state_->transition_fsm;
    if (fsm.state.active) {
        if (out_error) *out_error = "transition_in_progress";
        return 0;
    }
    const uint64_t tok = fsm.next_id++;
    fsm.custom_token = tok;
    fsm.custom_owner = core::current_owner();
    fsm.state.active = true;
    state_->transition_active.store(true, std::memory_order_release);
    fsm.state.phase = NativeTransitionPhase::Custom;
    fsm.state.from_scene = state_->presentation.view.name;
    fsm.state.to_scene = std::string(to_scene);
    fsm.state.transition_id = tok;
    fsm.state.used_shutter = false;
    fsm.state.redirected = false;
    fsm.state.custom_owned = true;
    fsm.state.custom_owner_mod = std::string(owner_mod_id);
    fsm.state.started_ms = steady_now_ms();
    return tok;
}

bool SceneLifecycleService::end_custom_transition(uint64_t token, std::string_view owner_mod_id) {
    std::lock_guard lock(state_->mutex);
    auto& fsm = state_->transition_fsm;
    if (!fsm.state.custom_owned || fsm.custom_token == 0) return false;
    if (token != 0 && fsm.custom_token != token) return false;
    const auto cur = core::current_owner();
    if (fsm.custom_owner && cur && fsm.custom_owner != cur) return false;
    if (!owner_mod_id.empty() && !fsm.state.custom_owner_mod.empty() &&
        fsm.state.custom_owner_mod != owner_mod_id) {
        return false;
    }
    fsm.custom_token = 0;
    fsm.custom_owner.reset();
    fsm.state.custom_owned = false;
    fsm.state.custom_owner_mod.clear();
    if (!fsm.active_shutter) {
        fsm.state.active = false;
        state_->transition_active.store(false, std::memory_order_release);
        fsm.state.phase = NativeTransitionPhase::Idle;
    }
    return true;
}

uint64_t SceneLifecycleService::set_return_route(std::string_view owner_mod_id,
                                                 ReturnRouteSpec spec,
                                                 std::string* out_error) {
    if (owner_mod_id.empty()) {
        if (out_error) *out_error = "owner_mod_id required";
        return 0;
    }
    if (spec.intercept_targets.empty()) {
        if (out_error) *out_error = "intercept target required";
        return 0;
    }
    if (spec.target_scene.empty() && !(spec.defer_redirect && spec.on_intercept)) {
        if (out_error) *out_error = "target scene required";
        return 0;
    }
    if (!track_observer()) {
        if (out_error) *out_error = "retired owner";
        return 0;
    }
    std::lock_guard lock(state_->mutex);
    if (state_->return_routes.size() >= 64) {
        if (out_error) *out_error = "return route capacity reached";
        return 0;
    }
    const uint64_t id = state_->next_route_id++;
    state_->return_routes.push_back(SceneLifecycleState::StoredReturnRoute{
        id,
        std::string(owner_mod_id),
        core::current_owner(),
        std::move(spec),
    });
    return id;
}

bool SceneLifecycleService::clear_return_route(std::string_view owner_mod_id, uint64_t route_id) {
    std::lock_guard lock(state_->mutex);
    const auto cur = core::current_owner();
    const size_t before = state_->return_routes.size();
    std::erase_if(state_->return_routes, [&](const auto& r) {
        if (route_id != 0 && r.id != route_id) return false;
        if (!owner_mod_id.empty() && r.owner_mod_id != owner_mod_id) return false;
        if (r.owner && cur && r.owner != cur) return false;
        return true;
    });
    return state_->return_routes.size() != before;
}

std::vector<ReturnRouteInfo> SceneLifecycleService::list_return_routes(std::string_view owner_mod_id) const {
    std::lock_guard lock(state_->mutex);
    std::vector<ReturnRouteInfo> out;
    for (const auto& r : state_->return_routes) {
        if (r.owner && !r.owner->active()) continue;
        if (!owner_mod_id.empty() && r.owner_mod_id != owner_mod_id) continue;
        out.push_back(ReturnRouteInfo{r.id, r.owner_mod_id, r.spec});
    }
    return out;
}

void SceneLifecycleService::set_return_route_resolver(ReturnRouteResolver resolver) {
    std::lock_guard lock(state_->mutex);
    state_->return_route_resolver = std::move(resolver);
}

bool SceneLifecycleService::simulate_native_replace_scene(std::string_view target_scene_name, bool with_shutter) {
    std::optional<ReturnRouteInfo> matched;
    std::string from_scene_name;
    ReturnRouteResolver resolver;
    {
        std::lock_guard lock(state_->mutex);
        from_scene_name = state_->presentation.view.name;
        matched = evaluate_return_route_locked(*state_, from_scene_name, target_scene_name);
        if (matched) resolver = state_->return_route_resolver;
    }
    if (!matched) return false;
    if (matched->spec.defer_redirect && matched->spec.on_intercept) {
        return matched->spec.on_intercept(*matched, target_scene_name, from_scene_name);
    }
    if (is_supported_native_scene_target(matched->spec.target_scene)) {
        std::lock_guard lock(state_->mutex);
        state_->transition_fsm.state.redirected = true;
        state_->transition_fsm.state.to_scene = canonical_route_scene_name(matched->spec.target_scene);
        state_->transition_fsm.state.used_shutter = matched->spec.use_shutter && with_shutter;
        return true;
    }
    if (!resolver) return false;
    RedirectSceneResult res = resolver(*matched, target_scene_name);
    if (res.root == kInvalidNodeHandle) return false;
    const auto gen = enter_root(res.scene_name.empty() ? matched->spec.target_scene : res.scene_name, res.root, true);
    post_enter(gen);
    (void)observe_running(res.root, true, true);
    {
        std::lock_guard lock(state_->mutex);
        state_->transition_fsm.state.redirected = true;
        state_->transition_fsm.state.to_scene = res.scene_name.empty() ? matched->spec.target_scene : res.scene_name;
        state_->transition_fsm.state.used_shutter = matched->spec.use_shutter && with_shutter;
    }
    return true;
}

} // namespace ark::runtime
