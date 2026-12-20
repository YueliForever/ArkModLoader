#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "gameplay_service/gameplay_events.hpp"
#include "generated/input_pipeline_deps.generated.hpp"
#include "input_pipeline/advanced_input_service.hpp"

namespace ark::runtime {
namespace {

class InputPipelineModule final : public InputPipelineModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        auto* gp = deps().gameplay;
        input_pipeline_ = std::make_unique<AdvancedInputService>(
            gp, deps().sandbox_isolation, ctx.logger);
        input_pipeline_->set_bindings(ctx.bindings);
        if (ctx.events) {
            TypedEventBus* events = ctx.events;
            input_pipeline_->set_high_risk_edit_callback(
                [events](std::string_view mod_id, std::string_view reason) {
                    events->publish(ModHighRiskEditEvent{std::string(mod_id), std::string(reason)});
                });
        }
        if (gp) gp->bind_input_delegate(input_pipeline_.get());
        if (auto* cp = deps().chart_pipeline) {
            input_pipeline_->bind_chart_pipeline(cp);
        }
        if (auto* tr = deps().touch_router) {
            input_pipeline_->bind_touch_router(tr);
        }
        if (deps().mod_bus_facet) {
            (void)input_pipeline_->export_to_mod_bus(deps().mod_bus_facet->mod_bus());
        }
        ctx.publish->provide_service(input_pipeline_.get());
        if (ctx.events) {
            subs_.subscribe<GameplayExitEvent>(*ctx.events, [this](const GameplayExitEvent& ev) {
                if (ev.exit && ev.exit->scene.active_game && input_pipeline_) {
                    input_pipeline_->reset_session_state();
                }
            });
            subs_.subscribe<ViewportChangedEvent>(*ctx.events, [this](const ViewportChangedEvent&) {
                if (input_pipeline_) {
                    input_pipeline_->cancel_active_gestures();
                }
            });
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                if (input_pipeline_) input_pipeline_->set_sandbox_mode(ev.mode);
            }, event_priority::kSandboxModule);
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!ctx.has_rtti() || !ctx.inline_hooks_available || !deps().hook_facet) return true;
        auto* bus = deps().mod_bus_facet ? &deps().mod_bus_facet->mod_bus() : nullptr;
        return input_pipeline_->install(*ctx.image, deps().hook_facet->hook_registry(), bus);
    }

    void shutdown() override {
        subs_.clear();
        if (input_pipeline_) {
            if (auto* gp = deps().gameplay) gp->unbind_input_delegate(*input_pipeline_);
            input_pipeline_->set_high_risk_edit_callback({});
            input_pipeline_->uninstall();
        }
    }

    std::vector<std::string> provided_capabilities() const override {
        return (input_pipeline_ && input_pipeline_->is_installed())
            ? std::vector<std::string>{"input_pipeline"}
            : std::vector<std::string>{};
    }

private:
    EventSubscriptionScope subs_;
    std::unique_ptr<AdvancedInputService> input_pipeline_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_input_pipeline_module() {
    return std::make_unique<InputPipelineModule>();
}

} // namespace ark::runtime
