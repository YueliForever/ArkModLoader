#include <memory>
#include <string_view>
#include <vector>

#include "generated/touch_deps.generated.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/ui_tree_port.hpp"

namespace ark::runtime {
namespace {

class TouchModule final : public TouchModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        if (deps().rtti_facet && deps().hook_facet) {
            touch_router_ = std::make_unique<TouchRouterService>(
                deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(),
                deps().ui_bridge, ctx.logger);
            if (deps().platform_input) {
                touch_router_->bind_platform_input(deps().platform_input);
            }
        }
        ctx.publish->provide_service(touch_router_.get());
        ctx.publish->provide_port<ITouchRouterPort>(touch_router_.get());
        if (touch_router_ && deps().ui_bridge) {
            deps().ui_bridge->set_native_input_gate([this](void* scene) {
                return touch_router_->allows_native_click(scene);
            });
        }
        if (touch_router_ && deps().ui_tree) {
            UiTreeTouchOps tops{};
            tops.ctx = touch_router_.get();
            tops.register_button = [](void* ud, const char* mod_id, void* owner_scene,
                                      ArkNodeHandle visual_handle, float cx, float cy, float w, float h,
                                      bool modal_only, void (*on_click)(void*),
                                      void (*on_press)(bool, void*), void* user_data) -> uint64_t {
                auto* tr = static_cast<TouchRouterService*>(ud);
                if (!tr || !mod_id) return 0;
                ButtonClickCallback click_cb;
                if (on_click) {
                    click_cb = [on_click, user_data]() { on_click(user_data); };
                }
                ButtonPressCallback press_cb;
                if (on_press) {
                    press_cb = [on_press, user_data](bool pressed) { on_press(pressed, user_data); };
                }
                return tr->register_button(mod_id, owner_scene, visual_handle,
                                           DesignRect{cx, cy, w, h}, modal_only,
                                           std::move(click_cb), std::move(press_cb));
            };
            tops.unregister_button = [](void* ud, uint64_t button_id) -> bool {
                auto* tr = static_cast<TouchRouterService*>(ud);
                return tr && tr->unregister_button(button_id);
            };
            tops.register_drag_rect = [](void* ud, const char* mod_id, void* owner_scene,
                                         ArkNodeHandle bounds_handle, float cx, float cy, float w, float h,
                                         bool modal_only,
                                         bool (*on_drag)(int32_t, float, float, float, float, void*),
                                         void* user_data) -> uint64_t {
                auto* tr = static_cast<TouchRouterService*>(ud);
                if (!tr || !mod_id || !on_drag) return 0;
                return tr->register_drag_area_filter(
                    mod_id, owner_scene, bounds_handle, DesignRect{cx, cy, w, h}, modal_only,
                    [on_drag, user_data](int phase, float x, float y, float dx, float dy) -> bool {
                        return on_drag(static_cast<int32_t>(phase), x, y, dx, dy, user_data);
                    });
            };
            tops.unregister_drag_rect = [](void* ud, uint64_t drag_id) -> bool {
                auto* tr = static_cast<TouchRouterService*>(ud);
                return tr && tr->unregister_scroll_area(drag_id);
            };
            tops.push_modal = [](void* ud, const char* modal_id, void* owner_scene,
                                 const char* owner_mod_id) -> bool {
                auto* tr = static_cast<TouchRouterService*>(ud);
                if (!tr || !modal_id) return false;
                tr->push_modal(modal_id, owner_scene, owner_mod_id ? owner_mod_id : "");
                return true;
            };
            tops.pop_modal = [](void* ud, const char* modal_id) -> bool {
                auto* tr = static_cast<TouchRouterService*>(ud);
                if (!tr || !modal_id) return false;
                tr->pop_modal(modal_id);
                return true;
            };
            tops.set_game_input_blocked = [](void* ud, const char* mod_id, bool blocked,
                                             bool allow_ui_overlays) -> bool {
                auto* tr = static_cast<TouchRouterService*>(ud);
                if (!tr || !mod_id) return false;
                GameInputBlockOptions opts{};
                opts.allow_ui_overlays = allow_ui_overlays;
                return tr->set_game_input_blocked(mod_id, blocked, opts);
            };
            deps().ui_tree->set_touch_ops(tops);
        }
        if (ctx.events) {
            if (touch_router_ && ctx.has_rtti()) {
                touch_router_->set_scene_interactive(false);
            }
            if (touch_router_) {
                touch_router_->set_focus_changed_callback([this, events = ctx.events]() {
                    publish_focus_if_changed(events);
                });
            }
            subs_.subscribe<ViewportChangedEvent>(*ctx.events, [this](const ViewportChangedEvent& ev) {
                if (touch_router_) touch_router_->on_viewport_changed(ev.snapshot);
            });
            subs_.subscribe<SceneChangedEvent>(*ctx.events, [this](const SceneChangedEvent& ev) {
                if (touch_router_) touch_router_->set_scene_interactive(ev.scene.interactive);
            });
            subs_.subscribe<WebFocusEvent>(*ctx.events, [this](const WebFocusEvent& ev) {
                web_focus_ = ev.visible != 0;
                if (touch_router_) update_external_focus();
            });
            subs_.subscribe<FrameTickEvent>(*ctx.events, [this, events = ctx.events](const FrameTickEvent&) {
                publish_focus_if_changed(events);
            });
            subs_.subscribe<SceneEnterEvent>(*ctx.events, [this](const SceneEnterEvent& ev) {
                if (!touch_router_) return;
                if (ev.scene.active_game) touch_router_->set_scene_interactive(false);
                if (ev.scene.is_main_scene()) {
                    touch_router_->set_active_scene_context(ev.scene.name, ev.scene.scene, ev.scene.generation);
                } else if (ev.scene.scene) {
                    touch_router_->register_child_layer_context(ev.scene.scene, ev.scene.generation,
                                                               ev.scene.role == SceneRole::OverlayLayer);
                }
            }, event_priority::kSceneEnterModule);
            subs_.subscribe<SceneExitEvent>(*ctx.events, [this](const SceneExitEvent& ev) {
                if (touch_router_ && ev.scene.scene) touch_router_->cleanup_scene(ev.scene.scene);
            });
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!touch_router_ || !ctx.has_rtti()) return true;
        const bool ok = touch_router_->install();
        if (ctx.summary) ctx.summary->set_health("touch", ok);
        return ok;
    }

    void shutdown() override {
        if (deps().ui_bridge) deps().ui_bridge->set_native_input_gate({});
        if (deps().ui_tree) {
            deps().ui_tree->set_touch_ops({});
        }
        subs_.clear();
        if (touch_router_) {
            touch_router_->set_focus_changed_callback({});
            touch_router_->bind_platform_input(nullptr);
            touch_router_->uninstall();
        }
    }

    std::vector<std::string> provided_capabilities() const override {
        if (touch_router_ && touch_router_->native_cancellation_available()) return {"native_touch_cancellation"};
        return {};
    }

private:
    void update_external_focus() {
        // Some platforms do not report window focus until the first transition.
        // An unknown initial state must not swallow every Cocos touch at startup.
        touch_router_->set_external_focus(!web_focus_ && focus_.window != 0 && !focus_.picker);
    }

    void publish_focus_if_changed(TypedEventBus* events) {
        if (!touch_router_ || !events) return;
        auto* input = deps().platform_input;
        const InputFocusEvent focus{input ? input->window_focus() : -1,
                                    input && input->has_pending_dialog(), touch_router_->has_active_modal()};
        if (focus_.window == focus.window && focus_.picker == focus.picker && focus_.modal == focus.modal) return;
        focus_ = focus;
        update_external_focus();
        events->publish(focus);
    }

    InputFocusEvent focus_{-2};
    bool web_focus_ = false;
    EventSubscriptionScope subs_;
    std::unique_ptr<TouchRouterService> touch_router_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_touch_module() {
    return std::make_unique<TouchModule>();
}

} // namespace ark::runtime
