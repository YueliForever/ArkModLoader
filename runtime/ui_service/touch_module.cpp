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
            subs_.subscribe<SceneEnterEvent>(*ctx.events, [this](const SceneEnterEvent& ev) {
                if (touch_router_) touch_router_->set_active_scene(ev.scene.name);
            }, event_priority::kSceneEnterModule);
            subs_.subscribe<SceneExitEvent>(*ctx.events, [this](const SceneExitEvent& ev) {
                if (touch_router_ && ev.scene.scene) touch_router_->cleanup_scene(ev.scene.scene);
            });
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (touch_router_) touch_router_->unregister_mod(ev.mod_id);
            }, ctx.mod_unload_priority());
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
            touch_router_->bind_platform_input(nullptr);
            touch_router_->uninstall();
        }
    }

    std::vector<std::string> provided_capabilities() const override {
        if (touch_router_ && touch_router_->native_cancellation_available()) return {"native_touch_cancellation"};
        return {};
    }

private:
    EventSubscriptionScope subs_;
    std::unique_ptr<TouchRouterService> touch_router_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_touch_module() {
    return std::make_unique<TouchModule>();
}

} // namespace ark::runtime
