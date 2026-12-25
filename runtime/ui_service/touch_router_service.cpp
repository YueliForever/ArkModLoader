#include "ui_service/touch_router_service.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#include "ark/core/signature_resolver.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace {

constexpr std::string_view kHookOwner = "ark:touch_router";
using TouchesFn = void (*)(void* glview, int num, void* ids, float* xs, float* ys,
                           void* zs, float* forces, void* extra);

struct TouchHookState {
    std::atomic<TouchRouterService*> router{nullptr};
    std::atomic<void* const*> next_begin{nullptr};
    std::atomic<void* const*> next_move{nullptr};
    std::atomic<void* const*> next_end{nullptr};
    std::atomic<void* const*> next_cancel{nullptr};
};

TouchHookState& touch_state() {
    static TouchHookState s;
    return s;
}

bool handle_native_touch(ArkTrackTouchPhase phase, void* glview, int num, const void* ids,
                         float* xs, float* ys, uint64_t* out_consumed_mask) {
    if (out_consumed_mask) *out_consumed_mask = 0;
    auto* router = touch_state().router.load(std::memory_order_acquire);
    if (!router) return false;
    // Never forward physical touches through a platform surface to Cocos.
    if (!router->external_focus()) return true;

    const auto* id_arr = static_cast<const int64_t*>(ids);
    const FrameGeometrySnapshot frame_snap = router->current_frame_geometry();
    const uint64_t geom_rev = frame_snap.geometry_revision;

    // Single pass surface -> design conversion per batch (retiring 3x redundant transforms & hardcoded 0.5/720 fallback).
    constexpr int kStackMax = 16;
    const int capped = (num > 0 && xs && ys) ? std::min(num, kStackMax) : 0;
    float dxs[kStackMax]{};
    float dys[kStackMax]{};
    int64_t dids[kStackMax]{};
    int idx_map[kStackMax]{};
    bool converted[kStackMax]{};
    int valid_n = 0;
    Vec2f batch_design_sz{};
    for (int i = 0; i < capped; ++i) {
        float dx = 0.0f, dy = 0.0f;
        Vec2f dsz{};
        bool ok = TouchRouterService::surface_to_design(glview, xs[i], ys[i], dx, dy, &dsz, &router->bindings());
        if (!ok) {
            ok = surface_to_design_with_snapshot(frame_snap, xs[i], ys[i], dx, dy);
            dsz = {frame_snap.design_width, frame_snap.design_height};
        }
        if (ok) {
            converted[i] = true;
            if (i == 0 && dsz.x > 1.0f && dsz.y > 1.0f) batch_design_sz = dsz;
            dids[valid_n] = id_arr ? id_arr[i] : static_cast<int64_t>(i);
            dxs[valid_n] = dx;
            dys[valid_n] = dy;
            idx_map[valid_n] = i;
            ++valid_n;
        }
    }
    if (batch_design_sz.x > 1.0f && batch_design_sz.y > 1.0f) {
        router->set_last_design_size(batch_design_sz);
    }

    uint64_t ui_consumed_mask = 0;
    for (int k = 0; k < valid_n; ++k) {
        const int orig_idx = idx_map[k];
        const int64_t pid = dids[k];
        if (router->dispatch_design_touch_ex(phase, pid, dxs[k], dys[k], geom_rev)) {
            // Never swallow MOVE/END for a pointer that was already forwarded to the native game;
            // doing so leaves held notes/arcs permanently stuck.
            const bool tracked_by_game =
                (phase == ARK_TRACK_TOUCH_END || phase == ARK_TRACK_TOUCH_MOVE) &&
                id_arr && router->has_native_touch_id(pid);
            if (!tracked_by_game) {
                ui_consumed_mask |= (1ull << orig_idx);
            }
        }
    }

    if (router->has_active_modal() || router->is_touch_input_blocked()) {
        // Even under a modal/input-block, allow END events for already-tracked native pointers
        // to drain cleanly so multi-touch fingers are never stranded.
        if (phase == ARK_TRACK_TOUCH_END && id_arr && capped > 0) {
            uint64_t mask = 0;
            int pass_count = 0;
            for (int i = 0; i < capped; ++i) {
                if (router->has_native_touch_id(id_arr[i])) {
                    ++pass_count;
                } else {
                    mask |= (1ull << i);
                }
            }
            if (pass_count > 0) {
                if (out_consumed_mask) *out_consumed_mask = mask;
                return false;
            }
        }
        return true;
    }

    if (capped > 0 && ui_consumed_mask != 0) {
        const uint64_t all_mask = (capped >= 64) ? ~0ull : ((1ull << capped) - 1ull);
        if ((ui_consumed_mask & all_mask) == all_mask) {
            return true;
        }
    }

    if (!router->gameplay_input_ready()) {
        if (out_consumed_mask) *out_consumed_mask = ui_consumed_mask;
        return false;
    }

    if (ui_consumed_mask == 0) {
        router->observe_forwarded_touches(phase, glview, num, id_arr, xs, ys);
    } else if (id_arr && capped > 0) {
        int64_t rem_ids[kStackMax]{};
        float rem_xs[kStackMax]{};
        float rem_ys[kStackMax]{};
        int rem_n = 0;
        for (int i = 0; i < capped; ++i) {
            if ((ui_consumed_mask & (1ull << i)) != 0) continue;
            rem_ids[rem_n] = id_arr[i];
            rem_xs[rem_n] = xs[i];
            rem_ys[rem_n] = ys[i];
            ++rem_n;
        }
        if (rem_n > 0) {
            router->observe_forwarded_touches(phase, glview, rem_n, rem_ids, rem_xs, rem_ys);
        }
    }

    uint64_t gameplay_mask = 0;
    if (valid_n > 0 && id_arr) {
        const auto filter = router->gameplay_touch_filter();
        if (filter.intercept) {
            int64_t f_dids[kStackMax]{};
            float f_dxs[kStackMax]{};
            float f_dys[kStackMax]{};
            int f_idx_map[kStackMax]{};
            int f_n = 0;
            for (int k = 0; k < valid_n; ++k) {
                if ((ui_consumed_mask & (1ull << idx_map[k])) != 0) continue;
                f_dids[f_n] = dids[k];
                f_dxs[f_n] = dxs[k];
                f_dys[f_n] = dys[k];
                f_idx_map[f_n] = idx_map[k];
                ++f_n;
            }
            if (f_n > 0) {
                uint64_t local_mask = 0;
                filter.intercept(phase, f_n, f_dids, f_dxs, f_dys, &local_mask, filter.user_data);
                if (phase == ARK_TRACK_TOUCH_BEGIN && local_mask != 0) {
                    for (int k = 0; k < f_n; ++k) {
                        if ((local_mask & (1ull << k)) != 0) {
                            gameplay_mask |= (1ull << f_idx_map[k]);
                        }
                    }
                }
            }
        }
    }
    if (out_consumed_mask) *out_consumed_mask = ui_consumed_mask | gameplay_mask;
    return false;
}

void forward_touches_filtered(ArkTrackTouchPhase phase, TouchesFn orig,
                              void* self, int num, void* ids, float* xs, float* ys,
                              void* zs, float* forces, void* extra, uint64_t consumed_mask) {
    if (!orig) return;
    auto* router = touch_state().router.load(std::memory_order_acquire);
    const auto filter = router && router->gameplay_input_ready() ? router->gameplay_touch_filter() : GameplayTouchFilter{};

    if (consumed_mask != 0 && num > 0 && ids && xs && ys && num <= 16) {
        int64_t f_ids[16]{};
        float f_xs[16]{};
        float f_ys[16]{};
        float f_forces[16]{};
        const auto* src_ids = static_cast<const int64_t*>(ids);
        int rem = 0;
        for (int i = 0; i < num; ++i) {
            if ((consumed_mask & (1ull << i)) != 0) continue;
            f_ids[rem] = src_ids[i];
            f_xs[rem] = xs[i];
            f_ys[rem] = ys[i];
            if (forces) f_forces[rem] = forces[i];
            ++rem;
        }
        if (rem == 0) return;
        if (filter.pre_forward) filter.pre_forward(phase, filter.user_data);
        if (router) router->track_native_touches(phase, self, rem, f_ids, f_xs, f_ys);
        orig(self, rem, f_ids, f_xs, f_ys, zs, forces ? f_forces : nullptr, extra);
        if (filter.post_forward) filter.post_forward(phase, filter.user_data);
        return;
    }

    if (filter.pre_forward) filter.pre_forward(phase, filter.user_data);
    if (router) router->track_native_touches(phase, self, num, static_cast<const int64_t*>(ids), xs, ys);
    orig(self, num, ids, xs, ys, zs, forces, extra);
    if (filter.post_forward) filter.post_forward(phase, filter.user_data);
}

void hooked_touches_begin(void* self, int num, void* ids, float* xs, float* ys,
                          void* zs, float* forces, void* extra) {
    uint64_t consumed = 0;
    if (handle_native_touch(ARK_TRACK_TOUCH_BEGIN, self, num, ids, xs, ys, &consumed)) return;
    forward_touches_filtered(ARK_TRACK_TOUCH_BEGIN,
                             core::load_chained_next<TouchesFn>(touch_state().next_begin),
                             self, num, ids, xs, ys, zs, forces, extra, consumed);
}

void hooked_touches_move(void* self, int num, void* ids, float* xs, float* ys,
                         void* zs, float* forces, void* extra) {
    uint64_t consumed = 0;
    if (handle_native_touch(ARK_TRACK_TOUCH_MOVE, self, num, ids, xs, ys, &consumed)) return;
    forward_touches_filtered(ARK_TRACK_TOUCH_MOVE,
                             core::load_chained_next<TouchesFn>(touch_state().next_move),
                             self, num, ids, xs, ys, zs, forces, extra, consumed);
}

void hooked_touches_end(void* self, int num, void* ids, float* xs, float* ys,
                        void* zs, float* forces, void* extra) {
    uint64_t consumed = 0;
    if (handle_native_touch(ARK_TRACK_TOUCH_END, self, num, ids, xs, ys, &consumed)) return;
    forward_touches_filtered(ARK_TRACK_TOUCH_END,
                             core::load_chained_next<TouchesFn>(touch_state().next_end),
                             self, num, ids, xs, ys, zs, forces, extra, consumed);
}

void hooked_touches_cancel(void* self, int num, void* ids, float* xs, float* ys,
                           void* zs, float* forces, void* extra) {
    if (auto* router = touch_state().router.load(std::memory_order_acquire)) {
        router->dispatch_design_touch(3, 0.0f, 0.0f);
        const auto* touch_ids = static_cast<const int64_t*>(ids);
        router->track_native_touches(ARK_TRACK_TOUCH_END, self, num, touch_ids, xs, ys);
        router->observe_forwarded_touches(ARK_TRACK_TOUCH_END, self, num, touch_ids, xs, ys);
    }
    if (auto next = core::load_chained_next<TouchesFn>(touch_state().next_cancel)) {
        next(self, num, ids, xs, ys, zs, forces, extra);
    }
}

} // namespace

TouchRouterService::TouchRouterService(const core::RttiResolver& resolver,
                                       core::NativeHookRegistry& hook_registry,
                                       IUiBridgePort* bridge,
                                       core::ILogger* logger)
    : resolver_(resolver), hook_registry_(hook_registry), bridge_(bridge), logger_(logger) {
    bindings_.set_from_image(resolver_.image());
}

TouchRouterService::~TouchRouterService() {
    {
        std::lock_guard lock(mutex_);
        for (const auto& b : buttons_) release_entry_budget(b.owner, b.budget_reserved);
        for (const auto& s : scroll_areas_) release_entry_budget(s.owner, s.budget_reserved);
        for (const auto& k : key_listeners_) release_entry_budget(k.owner, k.budget_reserved);
        buttons_.clear();
        scroll_areas_.clear();
        key_listeners_.clear();
    }
    uninstall();
}

void TouchRouterService::release_entry_budget(const core::OwnerToken& owner, bool reserved) noexcept {
    if (reserved && owner) {
        if (auto* ledger = owner->budget_if_allocated()) {
            ledger->release(core::BudgetBucket::MountsAndSubscriptions, 1);
        }
    }
}

void TouchRouterService::notify_focus_changed() {
    std::function<void()> cb;
    {
        std::lock_guard lock(mutex_);
        cb = on_focus_changed_;
    }
    if (cb) cb();
}

void TouchRouterService::set_focus_changed_callback(std::function<void()> cb) {
    std::lock_guard lock(mutex_);
    on_focus_changed_ = std::move(cb);
}

const TouchRouterService::ActiveChildLayer* TouchRouterService::find_child_layer_locked(void* ptr) const noexcept {
    if (!ptr) return nullptr;
    for (const auto& layer : active_child_layers_) {
        if (layer.ptr == ptr) return &layer;
    }
    return nullptr;
}

const TouchRouterService::ActiveChildLayer* TouchRouterService::top_overlay_layer_locked() const noexcept {
    for (auto it = active_child_layers_.rbegin(); it != active_child_layers_.rend(); ++it) {
        if (it->overlay) return &*it;
    }
    return nullptr;
}

bool TouchRouterService::is_owner_scene_active_locked(void* owner_scene, void* running_scene) const noexcept {
    const bool stale_scene = (running_scene && active_scene_ptr_ && active_scene_ptr_ != running_scene);
    // Embedded children (e.g. TopBar) share focus. Only the last live
    // overlay may receive input while a dialog is on the screen.
    if (!stale_scene) {
        if (const auto* top_overlay = top_overlay_layer_locked()) {
            if (owner_scene != top_overlay->ptr) return false;
        }
    }
    if (!owner_scene) return true;
    if (find_child_layer_locked(owner_scene) != nullptr) {
        return !stale_scene;
    }
    if (running_scene && owner_scene != running_scene) return false;
    if (active_scene_ptr_ && owner_scene != active_scene_ptr_) return false;
    return true;
}

bool TouchRouterService::is_target_owner_active_locked(void* owner_scene,
                                                       const ModalEntry* modal,
                                                       void* running_scene) const noexcept {
    if (is_owner_scene_active_locked(owner_scene, running_scene)) return true;
    // When a modal takes focus above a native overlay (e.g. Practice Mode's panel mounted on
    // GameScene over PauseLayer), controls bound to that modal's owner scene or persistent root
    // remain eligible (still gated by modal_allows_target_locked).
    if (modal && (owner_scene == modal->owner_scene || owner_scene == nullptr)) return true;
    return false;
}

bool TouchRouterService::allows_native_click(void* owner_scene) const {
    if (!external_focus()) return false;
    const auto running = running_scene_raw();
    std::lock_guard lock(mutex_);
    return is_owner_scene_active_locked(owner_scene, running) &&
           !active_modal_locked(running) &&
           std::none_of(input_blocks_.begin(), input_blocks_.end(), [](const auto& block) {
               return block.opts.block_touch;
           });
}

bool TouchRouterService::is_modal_entry_valid_locked(const ModalEntry& m, void* running_scene) const noexcept {
    if (m.owner && !m.owner->active()) return false;
    if (!m.persistent) {
        if (m.owner_scene) {
            if (const auto* layer = find_child_layer_locked(m.owner_scene)) {
                if (running_scene && active_scene_ptr_ && active_scene_ptr_ != running_scene) return false;
                if (layer->generation != 0 && m.scene_generation != 0 &&
                    m.scene_generation != layer->generation) {
                    return false;
                }
                return true;
            }
            if (running_scene && m.owner_scene != running_scene) return false;
            if (active_scene_ptr_ && m.owner_scene != active_scene_ptr_) return false;
        }
        if (active_scene_generation_ != 0 && m.scene_generation != 0 &&
            m.scene_generation != active_scene_generation_) {
            return false;
        }
    }
    return true;
}

bool TouchRouterService::prune_invalid_modals_locked(void* running_scene) {
    const size_t before = modals_.size();
    modals_.erase(std::remove_if(modals_.begin(), modals_.end(),
                                 [&](const ModalEntry& m) {
                                     return !is_modal_entry_valid_locked(m, running_scene);
                                 }),
                  modals_.end());
    input_blocks_.erase(std::remove_if(input_blocks_.begin(), input_blocks_.end(),
                                       [](const InputBlockEntry& b) {
                                           return b.owner && !b.owner->active();
                                       }),
                        input_blocks_.end());
    return modals_.size() != before;
}

bool TouchRouterService::install() {
    if (installed_) return true;
    const auto* cls = resolver_.find_class(bindings::CoreTargetNames::kCocosGLViewImpl);
    if (!cls) {
        if (logger_) logger_->log(ARK_LOG_WARN, "TouchRouter", "GLViewImpl RTTI not found");
        return false;
    }
    if (!install_on_vtable(reinterpret_cast<void**>(cls->vtable_vaddr), cls->vfunc_count())) {
        return false;
    }
    if (resolver_.image().base_address() != 0) {
        core::SignatureResolver sig(resolver_.image());
        if (auto dir_inst = sig.verify_entry(bindings::GameplayRewindSignatures::kDirectorGetInstance)) {
            native_director_get_instance_ = reinterpret_cast<void* (*)()>(*dir_inst);
        }
    }
    return true;
}

bool TouchRouterService::install_on_vtable(void** glview_vtable, size_t slot_count) {
    if (installed_) return true;
    bindings_.set_from_image(resolver_.image());
    const auto& glv = bindings_.get().gl_view;
    if (!glview_vtable || slot_count < glv.expected_slot_count ||
        glv.handle_touches_begin_slot >= slot_count ||
        glv.handle_touches_move_slot >= slot_count ||
        glv.handle_touches_end_slot >= slot_count) {
        return false;
    }
    if (!hook_registry_.is_vtable_hooking_available()) {
        return false;
    }

    auto& st = touch_state();
    st.router.store(this, std::memory_order_release);

    ArkHookResult begin_res{};
    if (!hook_registry_.hook_vtable_slot(
            kHookOwner,
            &glview_vtable[glv.handle_touches_begin_slot],
            reinterpret_cast<void*>(&hooked_touches_begin),
            0,
            &begin_res)) {
        uninstall();
        return false;
    }
    begin_handle_ = begin_res.handle;
    st.next_begin.store(begin_res.next_fn_slot, std::memory_order_release);

    ArkHookResult move_res{};
    if (hook_registry_.hook_vtable_slot(
            kHookOwner,
            &glview_vtable[glv.handle_touches_move_slot],
            reinterpret_cast<void*>(&hooked_touches_move),
            0,
            &move_res)) {
        move_handle_ = move_res.handle;
        st.next_move.store(move_res.next_fn_slot, std::memory_order_release);
    }

    ArkHookResult end_res{};
    if (hook_registry_.hook_vtable_slot(
            kHookOwner,
            &glview_vtable[glv.handle_touches_end_slot],
            reinterpret_cast<void*>(&hooked_touches_end),
            0,
            &end_res)) {
        end_handle_ = end_res.handle;
        st.next_end.store(end_res.next_fn_slot, std::memory_order_release);
    }

    const auto cancel_slot = glv.handle_touches_cancel_slot;
    ArkHookResult cancel_res{};
    if (cancel_slot > glv.handle_touches_end_slot && cancel_slot < slot_count &&
        hook_registry_.hook_vtable_slot(kHookOwner, &glview_vtable[cancel_slot],
                                       reinterpret_cast<void*>(&hooked_touches_cancel), 0, &cancel_res)) {
        cancel_handle_ = cancel_res.handle;
        st.next_cancel.store(cancel_res.next_fn_slot, std::memory_order_release);
    }

    installed_ = true;
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "TouchRouter",
                     cancel_handle_ ? "Hooked GLViewImpl touch routing with native cancellation"
                                    : "Hooked GLViewImpl touch routing");
    }
    return true;
}

void TouchRouterService::uninstall() {
    if (begin_handle_ != 0) { hook_registry_.unhook(begin_handle_, kHookOwner); begin_handle_ = 0; }
    if (move_handle_ != 0)  { hook_registry_.unhook(move_handle_, kHookOwner);  move_handle_ = 0; }
    if (end_handle_ != 0)   { hook_registry_.unhook(end_handle_, kHookOwner);   end_handle_ = 0; }
    if (cancel_handle_ != 0) { hook_registry_.unhook(cancel_handle_, kHookOwner); cancel_handle_ = 0; }

    auto& st = touch_state();
    st.next_begin.store(nullptr, std::memory_order_release);
    st.next_move.store(nullptr, std::memory_order_release);
    st.next_end.store(nullptr, std::memory_order_release);
    st.next_cancel.store(nullptr, std::memory_order_release);
    st.router.store(nullptr, std::memory_order_release);
    native_director_get_instance_ = nullptr;
    installed_ = false;
    std::lock_guard lock(mutex_);
    forwarded_touch_observer_ = {};
    gameplay_filter_ = {};
    native_touch_view_ = nullptr;
    native_touch_count_ = 0;
}

bool TouchRouterService::set_forwarded_touch_observer(ForwardedTouchObserver observer) {
    if (!installed_ || move_handle_ == 0 || end_handle_ == 0) return false;
    std::lock_guard lock(mutex_);
    forwarded_touch_observer_ = observer;
    return true;
}

bool TouchRouterService::set_gameplay_touch_filter(GameplayTouchFilter filter) {
    if (!installed_ || move_handle_ == 0 || end_handle_ == 0) return false;
    std::lock_guard lock(mutex_);
    gameplay_filter_ = filter;
    return true;
}

GameplayTouchFilter TouchRouterService::gameplay_touch_filter() const {
    std::lock_guard lock(mutex_);
    return gameplay_filter_;
}

void TouchRouterService::observe_forwarded_touches(ArkTrackTouchPhase phase, const void* glview,
                                                   int count, const int64_t* ids, const float* xs,
                                                   const float* ys) {
    if (count <= 0 || !ids || !xs || !ys) return;
    ForwardedTouchObserver observer{};
    {
        std::lock_guard lock(mutex_);
        observer = forwarded_touch_observer_;
    }
    if (!observer.callback) return;
    for (int i = 0; i < count; ++i) {
        float x = 0.0f, y = 0.0f;
        if (surface_to_design(glview, xs[i], ys[i], x, y, nullptr, &bindings_.get())) {
            observer.callback(phase, ids[i], x, y, observer.user_data);
        }
    }
}

void TouchRouterService::track_native_touches(ArkTrackTouchPhase phase, void* glview, int count,
                                              const int64_t* ids, const float* xs, const float* ys) {
    if (!cancel_handle_ || count <= 0 || !ids || !xs || !ys) return;
    std::lock_guard lock(mutex_);
    if (native_touch_view_ != glview) {
        native_touch_view_ = glview;
        native_touch_count_ = 0;
    }
    for (int i = 0; i < count; ++i) {
        auto* end = native_touches_.data() + native_touch_count_;
        auto* touch = std::find_if(native_touches_.data(), end, [&](const auto& item) { return item.id == ids[i]; });
        if (phase == ARK_TRACK_TOUCH_END) {
            if (touch != end) *touch = native_touches_[--native_touch_count_];
        } else if (touch != end) {
            touch->x = xs[i];
            touch->y = ys[i];
        } else if (phase == ARK_TRACK_TOUCH_BEGIN && native_touch_count_ < native_touches_.size()) {
            native_touches_[native_touch_count_++] = {ids[i], xs[i], ys[i]};
        }
    }
}

void TouchRouterService::cancel_native_touches() {
    auto cancel = core::load_chained_next<TouchesFn>(touch_state().next_cancel);
    if (!cancel) return;
    std::array<int64_t, 16> ids{};
    std::array<float, 16> xs{}, ys{};
    void* view;
    int count;
    {
        std::lock_guard lock(mutex_);
        view = native_touch_view_;
        count = static_cast<int>(native_touch_count_);
        for (int i = 0; i < count; ++i) {
            ids[i] = native_touches_[i].id;
            xs[i] = native_touches_[i].x;
            ys[i] = native_touches_[i].y;
        }
        native_touch_count_ = 0;
    }
    if (count == 0 || !view) return;
    observe_forwarded_touches(ARK_TRACK_TOUCH_END, view, count, ids.data(), xs.data(), ys.data());
    const auto filter = gameplay_touch_filter();
    if (filter.intercept) {
        for (int i = 0; i < count; ++i) {
            float dx = 0.0f, dy = 0.0f;
            if (surface_to_design(view, xs[i], ys[i], dx, dy, nullptr, &bindings_.get())) {
                uint64_t consumed = 0;
                filter.intercept(ARK_TRACK_TOUCH_END, 1, &ids[i], &dx, &dy, &consumed, filter.user_data);
            }
        }
    }
    cancel(view, count, ids.data(), xs.data(), ys.data(), nullptr, nullptr, nullptr);
}

uint64_t TouchRouterService::register_button(std::string mod_id,
                                             void* owner_scene,
                                             ArkNodeHandle visual_handle,
                                             DesignRect fallback_rect,
                                             bool modal_only,
                                             ButtonClickCallback on_click,
                                             ButtonPressCallback on_press) {
    if (!on_click) return 0;
    std::lock_guard lock(mutex_);
    if (!ownership_.track(mod_id, [this](std::string_view id) { unregister_mod(id); }, 590)) return 0;
    const auto owner = core::current_owner();
    bool reserved = false;
    if (owner) {
        if (owner->budget().try_reserve(core::BudgetBucket::MountsAndSubscriptions, 1) != core::BudgetRejectCode::Ok) {
            return 0;
        }
        reserved = true;
    }
    const uint64_t id = next_id_++;
    buttons_.push_back(ButtonEntry{
        id, std::move(mod_id), owner_scene, visual_handle, fallback_rect,
        modal_only, core::owned_callback(std::move(on_click)), core::owned_callback(std::move(on_press)),
        owner, reserved});
    return id;
}

uint64_t TouchRouterService::register_scroll_area(std::string mod_id,
                                                  void* owner_scene,
                                                  ArkNodeHandle bounds_handle,
                                                  DesignRect fallback_rect,
                                                  bool modal_only,
                                                  ScrollDeltaCallback on_scroll) {
    if (!on_scroll) return 0;
    std::lock_guard lock(mutex_);
    if (!ownership_.track(mod_id, [this](std::string_view id) { unregister_mod(id); }, 590)) return 0;
    const auto owner = core::current_owner();
    bool reserved = false;
    if (owner) {
        if (owner->budget().try_reserve(core::BudgetBucket::MountsAndSubscriptions, 1) != core::BudgetRejectCode::Ok) {
            return 0;
        }
        reserved = true;
    }
    const uint64_t id = next_id_++;
    scroll_areas_.push_back(ScrollAreaEntry{
        id, std::move(mod_id), owner_scene, bounds_handle, fallback_rect,
        modal_only, core::owned_callback(std::move(on_scroll)), nullptr, owner, reserved});
    return id;
}

uint64_t TouchRouterService::register_drag_area(std::string mod_id,
                                                void* owner_scene,
                                                ArkNodeHandle bounds_handle,
                                                DesignRect fallback_rect,
                                                bool modal_only,
                                                Drag2DCallback on_drag) {
    if (!on_drag) return 0;
    return register_drag_area_filter(
        std::move(mod_id), owner_scene, bounds_handle, fallback_rect, modal_only,
        [cb = std::move(on_drag)](int phase, float x, float y, float dx, float dy) {
            cb(phase, x, y, dx, dy);
            return true;
        });
}

uint64_t TouchRouterService::register_drag_area_filter(std::string mod_id,
                                                       void* owner_scene,
                                                       ArkNodeHandle bounds_handle,
                                                       DesignRect fallback_rect,
                                                       bool modal_only,
                                                       Drag2DFilterCallback on_drag) {
    if (!on_drag) return 0;
    std::lock_guard lock(mutex_);
    if (!ownership_.track(mod_id, [this](std::string_view id) { unregister_mod(id); }, 590)) return 0;
    const auto owner = core::current_owner();
    bool reserved = false;
    if (owner) {
        if (owner->budget().try_reserve(core::BudgetBucket::MountsAndSubscriptions, 1) != core::BudgetRejectCode::Ok) {
            return 0;
        }
        reserved = true;
    }
    const uint64_t id = next_id_++;
    scroll_areas_.push_back(ScrollAreaEntry{
        id, std::move(mod_id), owner_scene, bounds_handle, fallback_rect, modal_only, nullptr,
        core::owned_callback(std::move(on_drag)), owner, reserved});
    return id;
}

bool TouchRouterService::unregister_button(uint64_t button_id) {
    std::lock_guard lock(mutex_);
    const auto it = std::ranges::find(buttons_, button_id, &ButtonEntry::id);
    if (it == buttons_.end() || !core::same_owner(it->owner)) return false;
    release_entry_budget(it->owner, it->budget_reserved);
    buttons_.erase(it);
    if (pressed_btn_id_ == button_id) {
        pressed_btn_id_ = 0;
        pressed_btn_inside_ = false;
        if (active_scroll_id_ == 0) active_pointer_id_.reset();
    }
    return true;
}

bool TouchRouterService::unregister_scroll_area(uint64_t scroll_id) {
    std::lock_guard lock(mutex_);
    const auto it = std::ranges::find(scroll_areas_, scroll_id, &ScrollAreaEntry::id);
    if (it == scroll_areas_.end() || !core::same_owner(it->owner)) return false;
    release_entry_budget(it->owner, it->budget_reserved);
    scroll_areas_.erase(it);
    if (active_scroll_id_ == scroll_id) {
        active_scroll_id_ = 0;
        scroll_dragging_ = false;
        active_drag_began_ = false;
        if (pressed_btn_id_ == 0) active_pointer_id_.reset();
    }
    return true;
}

void TouchRouterService::prune_gestures_locked() {
    if (pressed_btn_id_ && std::ranges::find(buttons_, pressed_btn_id_, &ButtonEntry::id) == buttons_.end()) {
        pressed_btn_id_ = 0;
        pressed_btn_inside_ = false;
    }
    if (active_scroll_id_ &&
        std::ranges::find(scroll_areas_, active_scroll_id_, &ScrollAreaEntry::id) == scroll_areas_.end()) {
        active_scroll_id_ = 0;
        scroll_dragging_ = false;
        active_drag_began_ = false;
    }
    if (pressed_btn_id_ == 0 && active_scroll_id_ == 0) {
        active_pointer_id_.reset();
        active_gesture_geometry_rev_ = 0;
    }
}

size_t TouchRouterService::unregister_mod(std::string_view mod_id) {
    IPlatformInputPort* pi = nullptr;
    bool win_touch = false, win_back = false, win_kbd = false;
    bool modal_changed = false;
    size_t removed_buttons = 0;
    {
        std::lock_guard lock(mutex_);
        const size_t before = buttons_.size();
        const size_t modals_before = modals_.size();
        buttons_.erase(std::remove_if(buttons_.begin(), buttons_.end(),
                                      [&](const ButtonEntry& b) {
                                          if (b.mod_id == mod_id && b.owner == core::current_owner()) {
                                              release_entry_budget(b.owner, b.budget_reserved);
                                              return true;
                                          }
                                          return false;
                                      }),
                       buttons_.end());
        scroll_areas_.erase(std::remove_if(scroll_areas_.begin(), scroll_areas_.end(),
                                           [&](const ScrollAreaEntry& s) {
                                               if (s.mod_id == mod_id && s.owner == core::current_owner()) {
                                                   release_entry_budget(s.owner, s.budget_reserved);
                                                   return true;
                                               }
                                               return false;
                                           }),
                            scroll_areas_.end());
        if (!mod_id.empty()) {
            modals_.erase(std::remove_if(modals_.begin(), modals_.end(),
                                         [&](const ModalEntry& m) { return m.mod_id == mod_id && m.owner == core::current_owner(); }),
                          modals_.end());
            input_blocks_.erase(std::remove_if(input_blocks_.begin(), input_blocks_.end(),
                                               [&](const InputBlockEntry& b) { return b.mod_id == mod_id && b.owner == core::current_owner(); }),
                                input_blocks_.end());
            key_listeners_.erase(std::remove_if(key_listeners_.begin(), key_listeners_.end(),
                                                [&](const KeyListenerEntry& k) {
                                                    if (k.mod_id == mod_id && k.owner == core::current_owner()) {
                                                        release_entry_budget(k.owner, k.budget_reserved);
                                                        return true;
                                                    }
                                                    return false;
                                                }),
                                 key_listeners_.end());
        } else if (core::current_owner()) {
            modals_.erase(std::remove_if(modals_.begin(), modals_.end(),
                                         [&](const ModalEntry& m) { return m.owner == core::current_owner(); }),
                          modals_.end());
        }
        void* const running_scene = running_scene_raw();
        (void)prune_invalid_modals_locked(running_scene);
        prune_gestures_locked();
        removed_buttons = before - buttons_.size();
        modal_changed = (modals_.size() != modals_before);
        pi = platform_input_;
        compute_window_block_state_locked(running_scene, win_touch, win_back, win_kbd);
    }
    push_window_block_state(pi, win_touch, win_back, win_kbd);
    if (modal_changed) notify_focus_changed();
    return removed_buttons;
}

size_t TouchRouterService::cleanup_scene(void* scene_ptr) {
    if (!scene_ptr) return 0;
    // Cancel in-flight touches only when exiting the active main scene or tearing down
    // UI registrations owned by this scene/layer (never let an exiting background child
    // layer such as an outgoing TopBar cancel touches on a newly entered scene).
    bool should_cancel = false;
    {
        std::lock_guard lock(mutex_);
        const auto* exiting_layer = find_child_layer_locked(scene_ptr);
        should_cancel = (active_scene_ptr_ == nullptr || active_scene_ptr_ == scene_ptr) ||
            (exiting_layer && exiting_layer->overlay) ||
            std::any_of(buttons_.begin(), buttons_.end(),
                        [scene_ptr](const ButtonEntry& b) { return b.owner_scene == scene_ptr; }) ||
            std::any_of(scroll_areas_.begin(), scroll_areas_.end(),
                        [scene_ptr](const ScrollAreaEntry& s) { return s.owner_scene == scene_ptr; }) ||
            std::any_of(modals_.begin(), modals_.end(),
                        [scene_ptr](const ModalEntry& m) { return m.owner_scene == scene_ptr; });
    }
    if (should_cancel) {
        (void)dispatch_design_touch(3, 0.0f, 0.0f);
        cancel_native_touches();
    }

    IPlatformInputPort* pi = nullptr;
    bool win_touch = false, win_back = false, win_kbd = false;
    bool modal_changed = false;
    size_t removed_buttons = 0;
    {
        std::lock_guard lock(mutex_);
        void* const running_scene = running_scene_raw();
        const ModalEntry* active_modal_before = active_modal_locked(running_scene);
        const bool is_active_main = (active_scene_ptr_ == nullptr || active_scene_ptr_ == scene_ptr);
        const size_t before = buttons_.size();
        const size_t modals_before = modals_.size();
        buttons_.erase(std::remove_if(buttons_.begin(), buttons_.end(),
                                      [&](const ButtonEntry& b) {
                                          if (b.owner_scene == scene_ptr || (b.owner && !b.owner->active())) {
                                              release_entry_budget(b.owner, b.budget_reserved);
                                              return true;
                                          }
                                          return false;
                                      }),
                       buttons_.end());
        scroll_areas_.erase(std::remove_if(scroll_areas_.begin(), scroll_areas_.end(),
                                           [&](const ScrollAreaEntry& s) {
                                               if (s.owner_scene == scene_ptr || (s.owner && !s.owner->active())) {
                                                   release_entry_budget(s.owner, s.budget_reserved);
                                                   return true;
                                               }
                                               return false;
                                           }),
                            scroll_areas_.end());
        active_child_layers_.erase(
            std::remove_if(active_child_layers_.begin(), active_child_layers_.end(),
                           [scene_ptr](const ActiveChildLayer& l) { return l.ptr == scene_ptr; }),
            active_child_layers_.end());
        modals_.erase(std::remove_if(modals_.begin(), modals_.end(),
                                     [&](const ModalEntry& m) {
                                         if (m.owner && !m.owner->active()) return true;
                                         if (m.owner_scene == scene_ptr) return true;
                                         if (is_active_main && m.owner_scene == nullptr && !m.persistent) return true;
                                         return false;
                                     }),
                      modals_.end());
        input_blocks_.erase(std::remove_if(input_blocks_.begin(), input_blocks_.end(),
                                           [](const InputBlockEntry& b) {
                                               return b.owner && !b.owner->active();
                                           }),
                            input_blocks_.end());
        if (is_active_main) {
            native_touch_count_ = 0;
            if (active_scene_ptr_ == scene_ptr) {
                active_scene_ptr_ = nullptr;
                active_child_layers_.clear();
            }
        }
        prune_gestures_locked();
        removed_buttons = before - buttons_.size();
        const ModalEntry* active_modal_after = active_modal_locked(running_scene);
        modal_changed = (modals_.size() != modals_before) || (active_modal_after != active_modal_before);
        pi = platform_input_;
        compute_window_block_state_locked(running_scene, win_touch, win_back, win_kbd);
    }
    push_window_block_state(pi, win_touch, win_back, win_kbd);
    if (modal_changed) notify_focus_changed();
    return removed_buttons;
}

void TouchRouterService::push_modal(std::string modal_id, void* owner_scene, std::string owner_mod_id) {
    ModalOptions opts;
    opts.owner_scene = owner_scene;
    opts.owner_mod_id = std::move(owner_mod_id);
    opts.block_back_key = true;
    push_modal_ex(std::move(modal_id), std::move(opts));
}

void TouchRouterService::push_modal_ex(std::string modal_id, ModalOptions opts) {
    if (modal_id.empty()) return;
    IPlatformInputPort* pi = nullptr;
    bool win_touch = false, win_back = false, win_kbd = false;
    {
        std::lock_guard lock(mutex_);
        const auto cur_owner = core::current_owner();
        if (opts.owner_mod_id.empty() && cur_owner) {
            opts.owner_mod_id = cur_owner->mod_id;
        }
        if (!ownership_.track(opts.owner_mod_id, [this](std::string_view id) { unregister_mod(id); }, 590)) return;
        void* const running_scene = running_scene_raw();
        (void)prune_invalid_modals_locked(running_scene);
        void* resolved_scene = opts.owner_scene;
        if (!resolved_scene && !opts.persistent) {
            resolved_scene = active_scene_ptr_ ? active_scene_ptr_ : running_scene;
        }
        uint64_t resolved_gen = opts.scene_generation;
        if (resolved_gen == 0 && !opts.persistent) {
            if (const auto* layer = find_child_layer_locked(resolved_scene)) {
                resolved_gen = layer->generation;
            } else {
                resolved_gen = active_scene_generation_;
            }
        }
        const uint64_t seq = ++focus_seq_;

        for (auto it = modals_.begin(); it != modals_.end(); ++it) {
            if (it->id == modal_id && core::same_owner(it->owner)) {
                ModalEntry updated = std::move(*it);
                modals_.erase(it);
                updated.owner_scene = resolved_scene;
                if (!opts.owner_mod_id.empty()) updated.mod_id = std::move(opts.owner_mod_id);
                updated.block_back_key = opts.block_back_key;
                updated.allow_nodes = std::move(opts.allow_nodes);
                updated.on_back_key = core::owned_callback(std::move(opts.on_back_key));
                updated.persistent = opts.persistent;
                updated.scene_generation = resolved_gen;
                updated.focus_seq = seq;
                // Promote re-pushed modal to the top of the focus stack.
                modals_.push_back(std::move(updated));
                pi = platform_input_;
                compute_window_block_state_locked(running_scene, win_touch, win_back, win_kbd);
                goto sync_modal;
            }
        }
        modals_.push_back(ModalEntry{
            std::move(modal_id),
            resolved_scene,
            std::move(opts.owner_mod_id),
            opts.block_back_key,
            std::move(opts.allow_nodes),
            core::owned_callback(std::move(opts.on_back_key)),
            cur_owner,
            opts.persistent,
            resolved_gen,
            seq,
        });
        pi = platform_input_;
        compute_window_block_state_locked(running_scene, win_touch, win_back, win_kbd);
    }
sync_modal:
    (void)dispatch_design_touch(3, 0, 0);
    cancel_native_touches();
    push_window_block_state(pi, win_touch, win_back, win_kbd);
    notify_focus_changed();
}

void TouchRouterService::pop_modal(std::string_view modal_id) {
    IPlatformInputPort* pi = nullptr;
    bool win_touch = false, win_back = false, win_kbd = false;
    bool modal_changed = false;
    {
        std::lock_guard lock(mutex_);
        const size_t before = modals_.size();
        modals_.erase(std::remove_if(modals_.begin(), modals_.end(),
                                     [&](const ModalEntry& m) { return m.id == modal_id && core::same_owner(m.owner); }),
                      modals_.end());
        void* const running_scene = running_scene_raw();
        (void)prune_invalid_modals_locked(running_scene);
        modal_changed = (modals_.size() != before);
        pi = platform_input_;
        compute_window_block_state_locked(running_scene, win_touch, win_back, win_kbd);
    }
    push_window_block_state(pi, win_touch, win_back, win_kbd);
    if (modal_changed) {
        (void)dispatch_design_touch(3, 0, 0);
        notify_focus_changed();
    }
}

const TouchRouterService::ModalEntry* TouchRouterService::active_modal_locked(void* running_scene) const noexcept {
    const bool stale_scene = (running_scene && active_scene_ptr_ && active_scene_ptr_ != running_scene);
    const auto* top_overlay = stale_scene ? nullptr : top_overlay_layer_locked();
    for (auto it = modals_.rbegin(); it != modals_.rend(); ++it) {
        if (!is_modal_entry_valid_locked(*it, running_scene)) continue;
        // A native overlay that opened AFTER a scene-local modal temporarily suspends it,
        // while a modal pushed AFTER the overlay (e.g. Practice Mode opened from PauseLayer)
        // takes focus above that overlay.
        if (it->persistent ||
            is_owner_scene_active_locked(it->owner_scene, running_scene) ||
            (top_overlay && it->focus_seq > top_overlay->focus_seq) ||
            (!top_overlay && !it->owner_scene)) {
            return &*it;
        }
    }
    return nullptr;
}

bool TouchRouterService::has_active_modal() const {
    void* const running_scene = running_scene_raw();
    std::lock_guard lock(mutex_);
    return active_modal_locked(running_scene) != nullptr;
}

std::string TouchRouterService::top_modal_id() const {
    void* const running_scene = running_scene_raw();
    std::lock_guard lock(mutex_);
    if (const auto* top = active_modal_locked(running_scene)) return top->id;
    return {};
}

std::string TouchRouterService::top_modal_owner() const {
    void* const running_scene = running_scene_raw();
    std::lock_guard lock(mutex_);
    if (const auto* top = active_modal_locked(running_scene)) return top->mod_id;
    return {};
}

size_t TouchRouterService::active_native_touch_count() const {
    std::lock_guard lock(mutex_);
    return native_touch_count_;
}

bool TouchRouterService::has_native_touch_id(int64_t touch_id) const {
    std::lock_guard lock(mutex_);
    for (size_t i = 0; i < native_touch_count_; ++i) {
        if (native_touches_[i].id == touch_id) return true;
    }
    return false;
}

void TouchRouterService::compute_window_block_state_locked(void* running_scene,
                                                          bool& block_touch,
                                                          bool& block_back,
                                                          bool& block_kbd) const noexcept {
    block_touch = false;
    block_back = false;
    block_kbd = false;
    const bool stale_scene = (running_scene && active_scene_ptr_ && active_scene_ptr_ != running_scene);
    const auto* top_overlay = stale_scene ? nullptr : top_overlay_layer_locked();
    for (const auto& m : modals_) {
        if (!m.block_back_key) continue;
        if (!is_modal_entry_valid_locked(m, running_scene)) continue;
        if (m.persistent ||
            is_owner_scene_active_locked(m.owner_scene, running_scene) ||
            (top_overlay && m.focus_seq > top_overlay->focus_seq) ||
            (!top_overlay && !m.owner_scene)) {
            block_back = true;
            break;
        }
    }
    for (const auto& b : input_blocks_) {
        if (b.opts.block_touch && !b.opts.allow_ui_overlays) block_touch = true;
        if (b.opts.block_back_key) block_back = true;
        if (b.opts.block_keyboard) block_kbd = true;
    }
}

void TouchRouterService::push_window_block_state(IPlatformInputPort* target,
                                                 bool block_touch,
                                                 bool block_back,
                                                 bool block_kbd) const {
    if (target) {
        (void)target->set_window_input_block(block_touch, block_back, block_kbd);
    }
}

void TouchRouterService::bind_platform_input(IPlatformInputPort* platform_input) {
    IPlatformInputPort* prev = nullptr;
    bool win_touch = false, win_back = false, win_kbd = false;
    {
        std::lock_guard lock(mutex_);
        prev = platform_input_;
        platform_input_ = platform_input;
        compute_window_block_state_locked(running_scene_raw(), win_touch, win_back, win_kbd);
    }
    if (prev && prev != platform_input) {
        prev->set_key_event_handler(nullptr);
        (void)prev->set_window_input_block(false, false, false);
    }
    if (platform_input) {
        platform_input->set_key_event_handler([this](const PlatformKeyEvent& ev) {
            return dispatch_key_event(ev);
        });
        push_window_block_state(platform_input, win_touch, win_back, win_kbd);
    }
}

bool TouchRouterService::set_game_input_blocked(std::string_view mod_id,
                                                bool blocked,
                                                GameInputBlockOptions opts) {
    if (mod_id.empty()) return false;
    IPlatformInputPort* pi = nullptr;
    bool win_touch = false, win_back = false, win_kbd = false;
    {
        std::lock_guard lock(mutex_);
        if (!ownership_.track(mod_id, [this](std::string_view id) { unregister_mod(id); }, 590)) return false;
        input_blocks_.erase(std::remove_if(input_blocks_.begin(), input_blocks_.end(),
                                           [&](const InputBlockEntry& e) { return e.mod_id == mod_id && e.owner == core::current_owner(); }),
                            input_blocks_.end());
        if (blocked) {
            input_blocks_.push_back(InputBlockEntry{std::string(mod_id), opts});
        }
        pi = platform_input_;
        compute_window_block_state_locked(running_scene_raw(), win_touch, win_back, win_kbd);
    }
    if (blocked && opts.block_touch) {
        cancel_native_touches();
        if (!opts.allow_ui_overlays) dispatch_design_touch(3, 0.0f, 0.0f);
    }
    push_window_block_state(pi, win_touch, win_back, win_kbd);
    return true;
}

bool TouchRouterService::is_game_input_blocked() const {
    std::lock_guard lock(mutex_);
    return !input_blocks_.empty();
}

bool TouchRouterService::is_touch_input_blocked() const {
    std::lock_guard lock(mutex_);
    for (const auto& b : input_blocks_) {
        if (b.opts.block_touch) return true;
    }
    return false;
}

uint64_t TouchRouterService::register_key_listener(std::string mod_id,
                                                   KeyEventCallback cb,
                                                   int32_t priority,
                                                   std::vector<std::string> scene_filters) {
    if (!cb) return 0;
    std::lock_guard lock(mutex_);
    if (!ownership_.track(mod_id, [this](std::string_view id) { unregister_mod(id); }, 590)) return 0;
    const auto owner = core::current_owner();
    bool reserved = false;
    if (owner) {
        if (owner->budget().try_reserve(core::BudgetBucket::MountsAndSubscriptions, 1) != core::BudgetRejectCode::Ok) {
            return 0;
        }
        reserved = true;
    }
    const uint64_t id = next_id_++;
    key_listeners_.push_back(KeyListenerEntry{
        id, std::move(mod_id), priority, std::move(scene_filters), core::owned_callback(std::move(cb)),
        owner, reserved});
    std::stable_sort(key_listeners_.begin(), key_listeners_.end(),
                     [](const KeyListenerEntry& a, const KeyListenerEntry& b) {
                         return a.priority > b.priority;
                     });
    return id;
}

bool TouchRouterService::unregister_key_listener(uint64_t listener_id) {
    if (listener_id == 0) return false;
    std::lock_guard lock(mutex_);
    const size_t before = key_listeners_.size();
    key_listeners_.erase(std::remove_if(key_listeners_.begin(), key_listeners_.end(),
                                        [this, listener_id](const KeyListenerEntry& k) {
                                            if (k.id == listener_id && core::same_owner(k.owner)) {
                                                release_entry_budget(k.owner, k.budget_reserved);
                                                return true;
                                            }
                                            return false;
                                        }),
                         key_listeners_.end());
    return key_listeners_.size() != before;
}

void TouchRouterService::set_external_focus(bool available) {
    if (external_focus_.exchange(available) && !available) {
        dispatch_design_touch(3, 0, 0);
        cancel_native_touches();
    }
}

void TouchRouterService::set_active_scene(std::string_view scene_name) {
    std::lock_guard lock(mutex_);
    active_scene_name_ = std::string(scene_name);
}

void TouchRouterService::set_active_scene_context(std::string_view scene_name,
                                                  void* scene_ptr,
                                                  uint64_t scene_generation) {
    bool scene_replaced = false;
    bool modal_changed = false;
    IPlatformInputPort* pi = nullptr;
    bool win_touch = false, win_back = false, win_kbd = false;
    {
        std::lock_guard lock(mutex_);
        scene_replaced = (active_scene_ptr_ != nullptr && scene_ptr != nullptr && active_scene_ptr_ != scene_ptr) ||
                         (active_scene_generation_ != 0 && scene_generation != 0 &&
                          active_scene_generation_ != scene_generation);
        active_scene_name_ = std::string(scene_name);
        if (scene_ptr) active_scene_ptr_ = scene_ptr;
        if (scene_generation != 0) active_scene_generation_ = scene_generation;
        if (scene_replaced) {
            active_child_layers_.clear();
            void* const target_running = scene_ptr ? scene_ptr : running_scene_raw();
            modal_changed = prune_invalid_modals_locked(target_running);
            pi = platform_input_;
            compute_window_block_state_locked(target_running, win_touch, win_back, win_kbd);
        }
    }
    if (scene_replaced) {
        (void)dispatch_design_touch(3, 0.0f, 0.0f);
        cancel_native_touches();
        push_window_block_state(pi, win_touch, win_back, win_kbd);
        if (modal_changed) notify_focus_changed();
    }
}

void TouchRouterService::register_child_layer_context(void* layer_ptr, uint64_t layer_generation, bool overlay) {
    if (!layer_ptr) return;
    IPlatformInputPort* pi = nullptr;
    bool win_touch = false, win_back = false, win_kbd = false;
    bool modal_focus_changed = false;
    bool overlay_transition = overlay;
    {
        std::lock_guard lock(mutex_);
        if (layer_ptr == active_scene_ptr_) return;
        bool was_overlay = false;
        auto it = std::ranges::find(active_child_layers_, layer_ptr, &ActiveChildLayer::ptr);
        if (it != active_child_layers_.end()) {
            if ((!layer_generation || layer_generation == it->generation) && it->overlay == overlay) return;
            was_overlay = it->overlay;
            active_child_layers_.erase(it);
        }
        overlay_transition = overlay || was_overlay;
        void* const running_scene = running_scene_raw();
        const ModalEntry* prev_modal = active_modal_locked(running_scene);
        active_child_layers_.push_back(ActiveChildLayer{layer_ptr, layer_generation, overlay, ++focus_seq_});
        if (overlay_transition) {
            modal_focus_changed = (active_modal_locked(running_scene) != prev_modal);
            pi = platform_input_;
            compute_window_block_state_locked(running_scene, win_touch, win_back, win_kbd);
        }
    }
    if (overlay_transition) {
        if (overlay) {
            (void)dispatch_design_touch(3, 0, 0);
            cancel_native_touches();
        }
        push_window_block_state(pi, win_touch, win_back, win_kbd);
        if (modal_focus_changed) notify_focus_changed();
    }
}

void TouchRouterService::set_running_scene_for_test(void* running_scene) noexcept {
    test_running_scene_.store(running_scene, std::memory_order_release);
    has_test_running_scene_.store(true, std::memory_order_release);
}

void TouchRouterService::clear_running_scene_for_test() noexcept {
    has_test_running_scene_.store(false, std::memory_order_release);
    test_running_scene_.store(nullptr, std::memory_order_release);
}

void TouchRouterService::on_viewport_changed(const FrameGeometrySnapshot& snap) {
    viewport_generation_.store(snap.viewport_generation, std::memory_order_release);
    geometry_revision_.store(snap.geometry_revision, std::memory_order_release);
    if (snap.design_width > 1.0f && snap.design_height > 1.0f) {
        set_last_design_size({snap.design_width, snap.design_height});
    }
    // Rotation or viewport resize invalidates all in-flight touch coordinates -> auto-cancel UI & native touches.
    (void)dispatch_design_touch(3, 0.0f, 0.0f);
    cancel_native_touches();
}

FrameGeometrySnapshot TouchRouterService::current_frame_geometry() const {
    if (bridge_) return bridge_->frame_geometry_snapshot();
    FrameGeometrySnapshot snap{};
    const Vec2f dsz = last_design_size();
    snap.design_width = dsz.x > 1.0f ? dsz.x : 1280.0f;
    snap.design_height = dsz.y > 1.0f ? dsz.y : 720.0f;
    snap.surface_width = snap.design_width;
    snap.surface_height = snap.design_height;
    snap.viewport_width = snap.design_width;
    snap.viewport_height = snap.design_height;
    snap.visible_width = snap.design_width;
    snap.visible_height = snap.design_height;
    snap.viewport_generation = viewport_generation_.load(std::memory_order_acquire);
    snap.geometry_revision = geometry_revision_.load(std::memory_order_acquire);
    return snap;
}

bool TouchRouterService::simulate_native_tap_node(ArkNodeHandle node_handle) {
    if (!bridge_ || node_handle == kInvalidNodeHandle || !bridge_->is_visible_in_hierarchy(node_handle) ||
        has_active_modal() || is_touch_input_blocked()) {
        return false;
    }
    // Chart Studio explicitly hands off to vanilla Play under its closing
    // WebView. The scene and its input layer must still own that node.
    {
        std::lock_guard lock(mutex_);
        if (!is_owner_scene_active_locked(bridge_->owner_scene_of(node_handle), running_scene_raw())) return false;
    }
    const auto bounds = bridge_->get_design_bounds(node_handle);
    if (!bounds || !(bounds->width > 1.0f) || !(bounds->height > 1.0f)) {
        return false;
    }
    auto orig_begin = core::load_chained_next<TouchesFn>(touch_state().next_begin);
    auto orig_end = core::load_chained_next<TouchesFn>(touch_state().next_end);
    if (!orig_begin || !orig_end || !native_director_get_instance_) {
        return false;
    }
    void* director = native_director_get_instance_();
    if (!director) return false;
    void* glview = bindings::DirectorView(director, bindings_.get()).open_gl_view().raw();
    if (!glview) return false;

    GlViewRawMetrics raw{};
    if (!extract_glview_metrics(glview, raw, &bindings_.get())) return false;
    FrameGeometrySnapshot snap{};
    populate_viewport_from_glview_metrics(raw, snap);
    float sx = 0.0f, sy = 0.0f;
    if (!design_to_surface_with_snapshot(snap, bounds->cx, bounds->cy, sx, sy)) return false;

    int64_t tid = 0x5A70;
    orig_begin(glview, 1, &tid, &sx, &sy, nullptr, nullptr, nullptr);
    orig_end(glview, 1, &tid, &sx, &sy, nullptr, nullptr, nullptr);
    return true;
}

bool TouchRouterService::dispatch_key_event(const PlatformKeyEvent& ev) {
    if (!external_focus()) return false;
    // Hard safety guard: hardware volume / power / camera / headset keys ALWAYS pass through untouched.
    if (IPlatformInputPort::is_protected_system_key(ev.key_code)) {
        return false;
    }

    std::vector<KeyEventCallback> listeners;
    std::function<void()> modal_back_cb;
    bool modal_blocks_back = false;
    bool block_back = false;
    bool block_keyboard = false;
    {
        std::lock_guard lock(mutex_);
        (void)prune_invalid_modals_locked(running_scene_raw());
        for (const auto& k : key_listeners_) {
            if (!k.scene_filters.empty()) {
                bool match = false;
                for (const auto& s : k.scene_filters) {
                    if (s == "*" || s == active_scene_name_) {
                        match = true;
                        break;
                    }
                }
                if (!match) continue;
            }
            if (k.cb) listeners.push_back(k.cb);
        }
        if (const auto* top = active_modal_locked(running_scene_raw())) {
            modal_blocks_back = top->block_back_key;
            modal_back_cb = top->on_back_key;
        }
        for (const auto& b : input_blocks_) {
            if (b.opts.block_back_key) block_back = true;
            if (b.opts.block_keyboard) block_keyboard = true;
        }
    }

    for (const auto& cb : listeners) {
        if (cb(ev)) return true;
    }

    const bool is_back = (ev.key_code == 4) || (ev.key_name == "back") ||
                         (ev.key_name == "BACK") || (ev.key_name == "escape");
    if (is_back) {
        if (ev.action == 0 && modal_back_cb) {
            modal_back_cb();
            return true;
        }
        if (modal_blocks_back || block_back) return true;
        return false;
    }

    return block_keyboard;
}

bool TouchRouterService::modal_allows_target_locked(const ModalEntry* modal, ArkNodeHandle h,
                                                     bool modal_only, std::string_view mod_id) const {
    if (!modal) return !modal_only;
    if (modal_only && (modal->mod_id.empty() || modal->mod_id == mod_id)) return true;
    if (h == kInvalidNodeHandle) return false;
    const auto& allowed = modal->allow_nodes;
    if (allowed.empty()) return false;
    ArkNodeHandle cur = h;
    for (int depth = 0; depth < 16 && cur != kInvalidNodeHandle; ++depth) {
        if (std::find(allowed.begin(), allowed.end(), cur) != allowed.end()) {
            return true;
        }
        if (!bridge_) break;
        cur = bridge_->get_parent(cur);
    }
    return false;
}

void TouchRouterService::set_last_design_size(Vec2f size) {
    std::lock_guard lock(mutex_);
    last_design_size_ = size;
}

Vec2f TouchRouterService::last_design_size() const {
    std::lock_guard lock(mutex_);
    return last_design_size_;
}

bool TouchRouterService::extract_glview_metrics(const void* glview,
                                                GlViewRawMetrics& out,
                                                const bindings::ResolvedBindings* resolved) noexcept {
    if (!glview) return false;
    const bindings::GLViewView gv(glview, resolved ? *resolved : bindings::ResolvedBindings::baseline());
    const float design_h = gv.design_height();
    if (!(std::isfinite(design_h) && design_h > 1.0f)) return false;
    out.valid = true;
    out.design_width = gv.design_width();
    out.design_height = design_h;
    out.surface_width = gv.surface_width();
    out.surface_height = gv.surface_height();
    out.viewport_x = gv.viewport_x();
    out.viewport_y = gv.viewport_y();
    out.viewport_width = gv.viewport_width();
    out.viewport_height = gv.viewport_height();
    out.scale_x = gv.scale_x();
    out.scale_y = gv.scale_y();
    out.resolution_policy = gv.resolution_policy();
    // Validate scale can be derived cleanly (reject degenerate zero-sized GLViews)
    const bool has_valid_sy = (std::isfinite(out.scale_y) && out.scale_y > 0.01f && out.scale_y < 64.0f) ||
                              (std::isfinite(out.viewport_height) && out.viewport_height > 1.0f) ||
                              (std::isfinite(out.surface_height) && out.surface_height > 1.0f);
    return has_valid_sy;
}

bool TouchRouterService::surface_to_design(const void* glview, float sx, float sy,
                                           float& out_dx, float& out_dy,
                                           Vec2f* out_design_size,
                                           const bindings::ResolvedBindings* resolved) noexcept {
    GlViewRawMetrics raw{};
    if (!extract_glview_metrics(glview, raw, resolved)) return false;
    FrameGeometrySnapshot snap{};
    populate_viewport_from_glview_metrics(raw, snap);
    if (!surface_to_design_with_snapshot(snap, sx, sy, out_dx, out_dy)) return false;
    if (out_design_size && raw.design_width > 1.0f) {
        out_design_size->x = snap.design_width;
        out_design_size->y = snap.design_height;
    }
    return true;
}

bool TouchRouterService::hit_test(ArkNodeHandle h, const DesignRect& fallback, float x, float y) const {
    if (h && bridge_) return is_handle_interactive(h) && bridge_->contains_design_point(h, x, y);
    return fallback.contains(x, y);
}

bool TouchRouterService::is_handle_interactive(ArkNodeHandle h) const {
    if (h == kInvalidNodeHandle || !bridge_) return true;
    return bridge_->is_visible_in_hierarchy(h);
}

void* TouchRouterService::running_scene_raw() const noexcept {
    if (has_test_running_scene_.load(std::memory_order_acquire)) {
        return test_running_scene_.load(std::memory_order_acquire);
    }
    if (!native_director_get_instance_) return nullptr;
    void* director = native_director_get_instance_();
    if (!director) return nullptr;
    return bindings::DirectorView(director, bindings_.get()).running_scene();
}

bool TouchRouterService::dispatch_design_touch(int phase, float design_x, float design_y) {
    return dispatch_design_touch_ex(phase, 0, design_x, design_y, 0);
}

bool TouchRouterService::dispatch_design_touch_ex(int phase, int64_t pointer_id,
                                                  float design_x, float design_y,
                                                  uint64_t geometry_revision) {
    if (phase != 3 && !external_focus()) return false;
    ButtonPressCallback press_cb;
    bool press_arg = false;
    ButtonClickCallback click_cb;
    ScrollDeltaCallback scroll_cb;
    Drag2DFilterCallback drag_cb;
    uint64_t drag_begin_id = 0;
    bool modal_was_active = false;
    bool emit_synthetic_drag_begin = false;
    float synthetic_begin_x = 0.0f;
    float synthetic_begin_y = 0.0f;
    float scroll_dy = 0.0f;
    float drag_dx = 0.0f;
    float drag_dy = 0.0f;
    bool consumed = false;
    int effective_phase = phase;

    {
        std::lock_guard lock(mutex_);
        void* const running_scene = running_scene_raw();
        (void)prune_invalid_modals_locked(running_scene);
        const auto* modal = active_modal_locked(running_scene);
        bool touch_blocked = false;
        bool block_overlays = false;
        for (const auto& ib : input_blocks_) {
            if (ib.opts.block_touch) {
                touch_blocked = true;
                if (!ib.opts.allow_ui_overlays) block_overlays = true;
            }
        }
        if (block_overlays && effective_phase != 3) {
            return true;
        }
        modal_was_active = modal || touch_blocked;
        consumed = modal_was_active;

        // Multi-touch pointer isolation & geometry-revision mismatch cancellation
        if (effective_phase == 0 && active_pointer_id_.has_value() && *active_pointer_id_ != pointer_id &&
            (pressed_btn_id_ != 0 || active_scroll_id_ != 0)) {
            return modal_was_active;
        }
        if ((effective_phase == 1 || effective_phase == 2) && active_pointer_id_.has_value() &&
            *active_pointer_id_ != pointer_id) {
            return modal_was_active;
        }
        if ((effective_phase == 1 || effective_phase == 2) &&
            geometry_revision != 0 && active_gesture_geometry_rev_ != 0 &&
            geometry_revision != active_gesture_geometry_rev_) {
            effective_phase = 3;
        }

        auto is_target_owner_active = [this, modal, running_scene](void* owner_scene) noexcept -> bool {
            return is_target_owner_active_locked(owner_scene, modal, running_scene);
        };

        if (effective_phase == 0) {
            // Touch begin: capture top-most matching button AND optional scroll/drag region
            pressed_btn_id_ = 0;
            pressed_btn_inside_ = false;
            active_scroll_id_ = 0;
            scroll_dragging_ = false;
            active_drag_began_ = false;
            active_pointer_id_.reset();
            active_gesture_geometry_rev_ = geometry_revision;
            touch_start_x_ = design_x;
            touch_start_y_ = design_y;
            touch_last_x_ = design_x;
            touch_last_y_ = design_y;

            for (auto it = scroll_areas_.rbegin(); it != scroll_areas_.rend(); ++it) {
                if (!is_target_owner_active(it->owner_scene)) continue;
                if (!modal_allows_target_locked(modal, it->bounds_handle, it->modal_only, it->mod_id)) continue;
                if (hit_test(it->bounds_handle, it->fallback_rect, design_x, design_y)) {
                    active_scroll_id_ = it->id;
                    active_pointer_id_ = pointer_id;
                    if (it->on_drag) {
                        drag_cb = it->on_drag;
                        drag_begin_id = it->id;
                        active_drag_began_ = true;
                        consumed = true;
                    }
                    break;
                }
            }

            for (auto it = buttons_.rbegin(); it != buttons_.rend(); ++it) {
                if (!is_target_owner_active(it->owner_scene)) continue;
                if (!modal_allows_target_locked(modal, it->handle, it->modal_only, it->mod_id)) continue;
                if (hit_test(it->handle, it->fallback_rect, design_x, design_y)) {
                    pressed_btn_id_ = it->id;
                    pressed_btn_inside_ = true;
                    active_pointer_id_ = pointer_id;
                    press_cb = it->on_press;
                    press_arg = true;
                    if (drag_begin_id != 0) {
                        active_scroll_id_ = 0;
                    }
                    drag_cb = nullptr;
                    drag_begin_id = 0;
                    active_drag_began_ = false;
                    consumed = true;
                    break;
                }
            }
        } else if (effective_phase == 1) {
            // Touch move: check drag/scroll threshold first; cancel button press if dragging or moved outside!
            const float dx = design_x - touch_last_x_;
            const float dy = design_y - touch_last_y_;
            touch_last_x_ = design_x;
            touch_last_y_ = design_y;

            bool is_drag_2d = false;
            for (const auto& s : scroll_areas_) {
                if (s.id == active_scroll_id_) {
                    is_drag_2d = static_cast<bool>(s.on_drag);
                    break;
                }
            }
            const bool moved_enough =
                is_drag_2d ? (std::fabs(design_x - touch_start_x_) >= 3.0f || std::fabs(design_y - touch_start_y_) >= 3.0f)
                           : (std::fabs(design_y - touch_start_y_) >= 8.0f);

            if (active_scroll_id_ != 0 && (scroll_dragging_ || moved_enough)) {
                scroll_dragging_ = true;
                consumed = true;

                // Cancel any pressed button inside the scrolling/dragging viewport
                if (pressed_btn_id_ != 0) {
                    if (pressed_btn_inside_) {
                        for (const auto& b : buttons_) {
                            if (b.id == pressed_btn_id_) {
                                press_cb = b.on_press;
                                press_arg = false;
                                break;
                            }
                        }
                    }
                    pressed_btn_id_ = 0;
                    pressed_btn_inside_ = false;
                }

                for (const auto& s : scroll_areas_) {
                    if (s.id == active_scroll_id_) {
                        if (s.on_drag) {
                            if (!active_drag_began_) {
                                active_drag_began_ = true;
                                emit_synthetic_drag_begin = true;
                                synthetic_begin_x = touch_start_x_;
                                synthetic_begin_y = touch_start_y_;
                            }
                            drag_cb = s.on_drag;
                            drag_dx = dx;
                            drag_dy = dy;
                        } else {
                            scroll_cb = s.on_scroll;
                            scroll_dy = dy;
                        }
                        break;
                    }
                }
            } else if (pressed_btn_id_ != 0) {
                consumed = true;
                for (const auto& b : buttons_) {
                    if (b.id == pressed_btn_id_) {
                        const bool inside = hit_test(b.handle, b.fallback_rect, design_x, design_y);
                        if (inside != pressed_btn_inside_) {
                            pressed_btn_inside_ = inside;
                            press_cb = b.on_press;
                            press_arg = inside;
                        }
                        break;
                    }
                }
            }
        } else if (effective_phase == 2 || effective_phase == 3) {
            // Touch end or cancel: release button or end 2D drag
            if (effective_phase == 3) {
                design_x = touch_last_x_;
                design_y = touch_last_y_;
            }
            if (pressed_btn_id_ != 0) {
                consumed = true;
                const uint64_t bid = pressed_btn_id_;
                const bool was_inside = pressed_btn_inside_;
                const bool was_dragging = scroll_dragging_;
                pressed_btn_id_ = 0;
                pressed_btn_inside_ = false;

                for (const auto& b : buttons_) {
                    if (b.id == bid) {
                        const bool inside = effective_phase == 2 && !was_dragging &&
                                            is_target_owner_active(b.owner_scene) &&
                                            hit_test(b.handle, b.fallback_rect, design_x, design_y);
                        if (was_inside) {
                            press_cb = b.on_press;
                            press_arg = false;
                        }
                        if (inside) {
                            click_cb = b.on_click;
                        }
                        break;
                    }
                }
            }
            if (active_scroll_id_ != 0 && active_drag_began_) {
                for (const auto& s : scroll_areas_) {
                    if (s.id == active_scroll_id_ && s.on_drag) {
                        drag_cb = s.on_drag;
                        consumed = true;
                        break;
                    }
                }
            }
            active_scroll_id_ = 0;
            scroll_dragging_ = false;
            active_drag_began_ = false;
            active_pointer_id_.reset();
            active_gesture_geometry_rev_ = 0;
        }
    }

    if (press_cb) press_cb(press_arg);
    if (drag_cb && emit_synthetic_drag_begin) (void)drag_cb(0, synthetic_begin_x, synthetic_begin_y, 0.0f, 0.0f);
    if (drag_cb) {
        const bool accepted = drag_cb(effective_phase, design_x, design_y, drag_dx, drag_dy);
        if (effective_phase == 0 && !accepted) {
            {
                std::lock_guard lock(mutex_);
                if (active_scroll_id_ == drag_begin_id) {
                    active_scroll_id_ = 0;
                    scroll_dragging_ = false;
                    active_drag_began_ = false;
                    if (pressed_btn_id_ == 0) {
                        active_pointer_id_.reset();
                        active_gesture_geometry_rev_ = 0;
                    }
                }
            }
            consumed = modal_was_active;
        }
    }
    if (scroll_cb && std::fabs(scroll_dy) > 0.01f) scroll_cb(scroll_dy);
    if (click_cb) click_cb();
    return consumed;
}

uint64_t TouchRouterService::bind_slider(std::string mod_id,
                                         ArkNodeHandle slider_h,
                                         DesignRect fallback_rect,
                                         bool modal_only,
                                         SliderChangeCallback on_change) {
    if (!bridge_ || slider_h == kInvalidNodeHandle) return 0;
    DesignRect hit_rect = fallback_rect;
    hit_rect.height = std::max(hit_rect.height, 36.0f);
    if (auto b = bridge_->get_design_bounds(slider_h); b && b->width > 1.0f) {
        hit_rect = DesignRect{b->cx, b->cy, b->width, std::max(b->height, 36.0f)};
    }
    void* owner_scene = bridge_->is_persistent_node(slider_h) ? nullptr : bridge_->owner_scene_of(slider_h);
    IUiBridgePort* bridge = bridge_;
    return register_drag_area_filter(
        std::move(mod_id), owner_scene, slider_h, hit_rect, modal_only,
        [bridge, slider_h, on_change = std::move(on_change)](
            int phase, float x, float /*y*/, float /*dx*/, float /*dy*/) -> bool {
            if (!bridge || !bridge->is_valid(slider_h)) return false;
            const auto updated = phase == 3 ? bridge->get_slider_value(slider_h)
                                            : bridge->update_slider_from_design_x(slider_h, x);
            if (!updated) return false;
            if (on_change) on_change(*updated, phase);
            return true;
        });
}

} // namespace ark::runtime
