#include <memory>
#include <string_view>
#include <vector>

#include "generated/touch_deps.generated.hpp"
#include "ui_service/touch_router_service.hpp"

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
        if (ctx.events) {
            if (touch_router_ && ctx.has_rtti()) {
                touch_router_->set_external_focus(false);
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
                if (touch_router_) touch_router_->set_external_focus(!web_focus_ && focus_.window == 1 && !focus_.picker);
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
                    touch_router_->register_child_layer_context(ev.scene.scene, ev.scene.generation);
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
    void publish_focus_if_changed(TypedEventBus* events) {
        if (!touch_router_ || !events) return;
        auto* input = deps().platform_input;
        const InputFocusEvent focus{input ? input->window_focus() : -1,
                                    input && input->has_pending_dialog(), touch_router_->has_active_modal()};
        if (focus_.window == focus.window && focus_.picker == focus.picker && focus_.modal == focus.modal) return;
        focus_ = focus;
        touch_router_->set_external_focus(!web_focus_ && focus.window == 1 && !focus.picker);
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
