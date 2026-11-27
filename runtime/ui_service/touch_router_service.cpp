#include "ui_service/touch_router_service.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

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
    if (num > 0 && xs && ys) {
        float dx = xs[0];
        float dy = ys[0];
        Vec2f design_sz{};
        if (TouchRouterService::surface_to_design(glview, xs[0], ys[0], dx, dy, &design_sz, &router->bindings())) {
            if (design_sz.x > 1.0f && design_sz.y > 1.0f) {
                router->set_last_design_size(design_sz);
            }
        } else {
            dx = xs[0] * 0.5f;
            dy = 720.0f - ys[0] * 0.5f;
        }
        if (router->dispatch_design_touch(phase, dx, dy)) {
            return true;
        }
    }
    if (router->has_active_modal()) return true;
    const auto* id_arr = static_cast<const int64_t*>(ids);
    router->observe_forwarded_touches(phase, glview, num, id_arr, xs, ys);

    if (num > 0 && id_arr && xs && ys) {
        const auto filter = router->gameplay_touch_filter();
        if (filter.intercept) {
            constexpr int kStackMax = 16;
            const int capped = std::min(num, kStackMax);
            float dxs[kStackMax]{};
            float dys[kStackMax]{};
            int64_t dids[kStackMax]{};
            int valid_n = 0;
            int idx_map[kStackMax]{};
            for (int i = 0; i < capped; ++i) {
                float dx = 0.0f, dy = 0.0f;
                if (TouchRouterService::surface_to_design(glview, xs[i], ys[i], dx, dy, nullptr, &router->bindings())) {
                    dids[valid_n] = id_arr[i];
                    dxs[valid_n] = dx;
                    dys[valid_n] = dy;
                    idx_map[valid_n] = i;
                    ++valid_n;
                }
            }
            if (valid_n > 0) {
                uint64_t local_mask = 0;
                filter.intercept(phase, valid_n, dids, dxs, dys, &local_mask, filter.user_data);
                if (out_consumed_mask && phase == ARK_TRACK_TOUCH_BEGIN && local_mask != 0) {
                    uint64_t mapped = 0;
                    for (int k = 0; k < valid_n; ++k) {
                        if ((local_mask & (1ull << k)) != 0) {
                            mapped |= (1ull << idx_map[k]);
                        }
                    }
                    *out_consumed_mask = mapped;
                }
            }
        }
    }
    return false;
}

void forward_touches_filtered(ArkTrackTouchPhase phase, TouchesFn orig,
                              void* self, int num, void* ids, float* xs, float* ys,
                              void* zs, float* forces, void* extra, uint64_t consumed_mask) {
    if (!orig) return;
    auto* router = touch_state().router.load(std::memory_order_acquire);
    const auto filter = router ? router->gameplay_touch_filter() : GameplayTouchFilter{};

    if (phase == ARK_TRACK_TOUCH_BEGIN && consumed_mask != 0 && num > 0 && ids && xs && ys && num <= 16) {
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
        orig(self, rem, f_ids, f_xs, f_ys, zs, forces ? f_forces : nullptr, extra);
        if (filter.post_forward) filter.post_forward(phase, filter.user_data);
        return;
    }

    if (filter.pre_forward) filter.pre_forward(phase, filter.user_data);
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
    if (handle_native_touch(ARK_TRACK_TOUCH_MOVE, self, num, ids, xs, ys, nullptr)) return;
    forward_touches_filtered(ARK_TRACK_TOUCH_MOVE,
                             core::load_chained_next<TouchesFn>(touch_state().next_move),
                             self, num, ids, xs, ys, zs, forces, extra, 0);
}

void hooked_touches_end(void* self, int num, void* ids, float* xs, float* ys,
                        void* zs, float* forces, void* extra) {
    if (handle_native_touch(ARK_TRACK_TOUCH_END, self, num, ids, xs, ys, nullptr)) return;
    forward_touches_filtered(ARK_TRACK_TOUCH_END,
                             core::load_chained_next<TouchesFn>(touch_state().next_end),
                             self, num, ids, xs, ys, zs, forces, extra, 0);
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
    uninstall();
}

bool TouchRouterService::install() {
    if (installed_) return true;
    const auto* cls = resolver_.find_class(bindings::CoreTargetNames::kCocosGLViewImpl);
    if (!cls) {
        if (logger_) logger_->log(ARK_LOG_WARN, "TouchRouter", "GLViewImpl RTTI not found");
        return false;
    }
    return install_on_vtable(reinterpret_cast<void**>(cls->vtable_vaddr), cls->vfunc_count());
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

    installed_ = true;
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "TouchRouter",
                     "Hooked GLViewImpl VTable touch slots [28 begin, 29 move, 30 end] via NativeHookRegistry");
    }
    return true;
}

void TouchRouterService::uninstall() {
    if (begin_handle_ != 0) { hook_registry_.unhook(begin_handle_, kHookOwner); begin_handle_ = 0; }
    if (move_handle_ != 0)  { hook_registry_.unhook(move_handle_, kHookOwner);  move_handle_ = 0; }
    if (end_handle_ != 0)   { hook_registry_.unhook(end_handle_, kHookOwner);   end_handle_ = 0; }

    auto& st = touch_state();
    st.next_begin.store(nullptr, std::memory_order_release);
    st.next_move.store(nullptr, std::memory_order_release);
    st.next_end.store(nullptr, std::memory_order_release);
    st.router.store(nullptr, std::memory_order_release);
    installed_ = false;
    std::lock_guard lock(mutex_);
    forwarded_touch_observer_ = {};
    gameplay_filter_ = {};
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

uint64_t TouchRouterService::register_button(std::string mod_id,
                                             void* owner_scene,
                                             ArkNodeHandle visual_handle,
                                             DesignRect fallback_rect,
                                             bool modal_only,
                                             ButtonClickCallback on_click,
                                             ButtonPressCallback on_press) {
    if (!on_click) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_id_++;
    buttons_.push_back(ButtonEntry{
        id, std::move(mod_id), owner_scene, visual_handle, fallback_rect,
        modal_only, std::move(on_click), std::move(on_press)});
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
    const uint64_t id = next_id_++;
    scroll_areas_.push_back(ScrollAreaEntry{
        id, std::move(mod_id), owner_scene, bounds_handle, fallback_rect,
        modal_only, std::move(on_scroll), nullptr});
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
    const uint64_t id = next_id_++;
    scroll_areas_.push_back(ScrollAreaEntry{
        id, std::move(mod_id), owner_scene, bounds_handle, fallback_rect, modal_only, nullptr, std::move(on_drag)});
    return id;
}

bool TouchRouterService::unregister_button(uint64_t button_id) {
    std::lock_guard lock(mutex_);
    if (pressed_btn_id_ == button_id) {
        pressed_btn_id_ = 0;
        pressed_btn_inside_ = false;
    }
    const size_t before = buttons_.size();
    buttons_.erase(std::remove_if(buttons_.begin(), buttons_.end(),
                                  [&](const ButtonEntry& b) { return b.id == button_id; }),
                   buttons_.end());
    return buttons_.size() != before;
}

bool TouchRouterService::unregister_scroll_area(uint64_t scroll_id) {
    std::lock_guard lock(mutex_);
    if (active_scroll_id_ == scroll_id) {
        active_scroll_id_ = 0;
        scroll_dragging_ = false;
    }
    const size_t before = scroll_areas_.size();
    scroll_areas_.erase(std::remove_if(scroll_areas_.begin(), scroll_areas_.end(),
                                       [&](const ScrollAreaEntry& s) { return s.id == scroll_id; }),
                        scroll_areas_.end());
    return scroll_areas_.size() != before;
}

size_t TouchRouterService::unregister_mod(std::string_view mod_id) {
    std::lock_guard lock(mutex_);
    const size_t before = buttons_.size();
    buttons_.erase(std::remove_if(buttons_.begin(), buttons_.end(),
                                  [&](const ButtonEntry& b) { return b.mod_id == mod_id; }),
                   buttons_.end());
    scroll_areas_.erase(std::remove_if(scroll_areas_.begin(), scroll_areas_.end(),
                                       [&](const ScrollAreaEntry& s) { return s.mod_id == mod_id; }),
                        scroll_areas_.end());
    if (!mod_id.empty()) {
        modals_.erase(std::remove_if(modals_.begin(), modals_.end(),
                                     [&](const ModalEntry& m) { return m.mod_id == mod_id; }),
                      modals_.end());
    }
    pressed_btn_id_ = 0;
    pressed_btn_inside_ = false;
    active_scroll_id_ = 0;
    scroll_dragging_ = false;
    active_drag_began_ = false;
    return before - buttons_.size();
}

size_t TouchRouterService::cleanup_scene(void* scene_ptr) {
    if (!scene_ptr) return 0;
    std::lock_guard lock(mutex_);
    const size_t before = buttons_.size();
    buttons_.erase(std::remove_if(buttons_.begin(), buttons_.end(),
                                  [&](const ButtonEntry& b) { return b.owner_scene == scene_ptr; }),
                   buttons_.end());
    scroll_areas_.erase(std::remove_if(scroll_areas_.begin(), scroll_areas_.end(),
                                       [&](const ScrollAreaEntry& s) { return s.owner_scene == scene_ptr; }),
                        scroll_areas_.end());
    modals_.erase(std::remove_if(modals_.begin(), modals_.end(),
                                 [&](const ModalEntry& m) { return m.owner_scene == scene_ptr; }),
                  modals_.end());
    pressed_btn_id_ = 0;
    pressed_btn_inside_ = false;
    active_scroll_id_ = 0;
    scroll_dragging_ = false;
    active_drag_began_ = false;
    return before - buttons_.size();
}

void TouchRouterService::push_modal(std::string modal_id, void* owner_scene, std::string owner_mod_id) {
    if (modal_id.empty()) return;
    std::lock_guard lock(mutex_);
    for (const auto& m : modals_) {
        if (m.id == modal_id) return;
    }
    modals_.push_back({std::move(modal_id), owner_scene, std::move(owner_mod_id)});
}

void TouchRouterService::pop_modal(std::string_view modal_id) {
    std::lock_guard lock(mutex_);
    modals_.erase(std::remove_if(modals_.begin(), modals_.end(),
                                 [&](const ModalEntry& m) { return m.id == modal_id; }),
                  modals_.end());
}

bool TouchRouterService::has_active_modal() const {
    std::lock_guard lock(mutex_);
    return !modals_.empty();
}

void TouchRouterService::set_last_design_size(Vec2f size) {
    std::lock_guard lock(mutex_);
    last_design_size_ = size;
}

Vec2f TouchRouterService::last_design_size() const {
    std::lock_guard lock(mutex_);
    return last_design_size_;
}

bool TouchRouterService::surface_to_design(const void* glview, float sx, float sy,
                                           float& out_dx, float& out_dy,
                                           Vec2f* out_design_size,
                                           const bindings::ResolvedBindings* resolved) noexcept {
    if (!glview) return false;
    const bindings::GLViewView gv(glview, resolved ? *resolved : bindings::ResolvedBindings::baseline());
    const float design_w  = gv.design_width();
    const float design_h  = gv.design_height();
    const float vp_x      = gv.viewport_x();
    const float vp_y      = gv.viewport_y();
    const float vp_w      = gv.viewport_width();
    const float vp_h      = gv.viewport_height();
    float scale_x         = gv.scale_x();
    float scale_y         = gv.scale_y();

    if (!(design_h > 1.0f)) return false;

    // Exact Cocos2d-x 3.12 transform verified at GLView::handleTouchesBegin (0xAE5CA4..0xAE5CB8)
    // + Director::convertToGL():
    //   ui_x     = (surface_x - _viewPortRect.origin.x) / _scaleX
    //   ui_y     = (surface_y - _viewPortRect.origin.y) / _scaleY
    //   design_x = ui_x
    //   design_y = _designResolutionSize.height - ui_y
    // Note: _viewPortRect.origin.x/y MAY be NEGATIVE under ResolutionPolicy::NO_BORDER!
    if (!(scale_x > 0.01f && scale_x < 64.0f)) {
        if (vp_w > 1.0f && design_w > 1.0f) {
            scale_x = vp_w / design_w;
        } else {
            const float surface_w = gv.surface_width();
            scale_x = (surface_w > 1.0f && design_w > 1.0f) ? (surface_w / design_w) : 0.0f;
        }
    }
    if (!(scale_y > 0.01f && scale_y < 64.0f)) {
        if (vp_h > 1.0f) {
            scale_y = vp_h / design_h;
        } else {
            const float surface_h = gv.surface_height();
            scale_y = (surface_h > 1.0f) ? (surface_h / design_h) : 0.0f;
        }
    }
    if (!(scale_y > 0.01f)) return false;
    if (!(scale_x > 0.01f)) scale_x = scale_y;

    const float safe_vx = (std::fabs(vp_x) < 16384.0f) ? vp_x : 0.0f;
    const float safe_vy = (std::fabs(vp_y) < 16384.0f) ? vp_y : 0.0f;

    out_dx = (sx - safe_vx) / scale_x;
    out_dy = design_h - ((sy - safe_vy) / scale_y);
    if (out_design_size && design_w > 1.0f) {
        out_design_size->x = design_w;
        out_design_size->y = design_h;
    }
    return true;
}

DesignRect TouchRouterService::resolve_rect(ArkNodeHandle h, const DesignRect& fallback) const {
    if (h != kInvalidNodeHandle && bridge_) {
        if (auto b = bridge_->get_design_bounds(h)) {
            if (b->width > 1.0f && b->height > 1.0f) {
                return DesignRect{b->cx, b->cy, b->width, b->height};
            }
        }
    }
    return fallback;
}

bool TouchRouterService::is_handle_interactive(ArkNodeHandle h) const {
    if (h == kInvalidNodeHandle || !bridge_) return true;
    return bridge_->is_visible_in_hierarchy(h);
}

bool TouchRouterService::dispatch_design_touch(int phase, float design_x, float design_y) {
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

    {
        std::lock_guard lock(mutex_);
        const bool modal_active = !modals_.empty();
        modal_was_active = modal_active;
        consumed = modal_active;

        if (phase == 0) {
            // Touch begin: capture top-most matching button AND optional scroll/drag region
            pressed_btn_id_ = 0;
            pressed_btn_inside_ = false;
            active_scroll_id_ = 0;
            scroll_dragging_ = false;
            active_drag_began_ = false;
            touch_start_x_ = design_x;
            touch_start_y_ = design_y;
            touch_last_x_ = design_x;
            touch_last_y_ = design_y;

            for (auto it = scroll_areas_.rbegin(); it != scroll_areas_.rend(); ++it) {
                if (modal_active && !it->modal_only) continue;
                if (!modal_active && it->modal_only) continue;
                if (!is_handle_interactive(it->bounds_handle)) continue;
                const DesignRect r = resolve_rect(it->bounds_handle, it->fallback_rect);
                if (r.contains(design_x, design_y)) {
                    active_scroll_id_ = it->id;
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
                if (modal_active && !it->modal_only) continue;
                if (!modal_active && it->modal_only) continue;
                if (!is_handle_interactive(it->handle)) continue;
                const DesignRect r = resolve_rect(it->handle, it->fallback_rect);
                if (r.contains(design_x, design_y)) {
                    pressed_btn_id_ = it->id;
                    pressed_btn_inside_ = true;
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
        } else if (phase == 1) {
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
                        const bool inside = is_handle_interactive(b.handle) &&
                                            resolve_rect(b.handle, b.fallback_rect).contains(design_x, design_y);
                        if (inside != pressed_btn_inside_) {
                            pressed_btn_inside_ = inside;
                            press_cb = b.on_press;
                            press_arg = inside;
                        }
                        break;
                    }
                }
            }
        } else if (phase == 2) {
            // Touch end: release button or end 2D drag
            if (pressed_btn_id_ != 0) {
                consumed = true;
                const uint64_t bid = pressed_btn_id_;
                const bool was_inside = pressed_btn_inside_;
                const bool was_dragging = scroll_dragging_;
                pressed_btn_id_ = 0;
                pressed_btn_inside_ = false;

                for (const auto& b : buttons_) {
                    if (b.id == bid) {
                        const bool inside = !was_dragging && is_handle_interactive(b.handle) &&
                                            resolve_rect(b.handle, b.fallback_rect).contains(design_x, design_y);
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
        }
    }

    if (press_cb) press_cb(press_arg);
    if (drag_cb && emit_synthetic_drag_begin) (void)drag_cb(0, synthetic_begin_x, synthetic_begin_y, 0.0f, 0.0f);
    if (drag_cb) {
        const bool accepted = drag_cb(phase, design_x, design_y, drag_dx, drag_dy);
        if (phase == 0 && !accepted) {
            {
                std::lock_guard lock(mutex_);
                if (active_scroll_id_ == drag_begin_id) {
                    active_scroll_id_ = 0;
                    scroll_dragging_ = false;
                    active_drag_began_ = false;
                }
            }
            consumed = modal_was_active;
        }
    }
    if (scroll_cb && std::fabs(scroll_dy) > 0.01f) scroll_cb(scroll_dy);
    if (click_cb) click_cb();
    return consumed;
}

} // namespace ark::runtime
