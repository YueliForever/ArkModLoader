#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "chart_pipeline/chart_pipeline_port.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "gameplay_service/telemetry_port.hpp"
#include "generated/input_pipeline_deps.generated.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "input_pipeline/input_judge_ext_service.hpp"

namespace ark::runtime {
namespace {

class InputPipelineModule final : public InputPipelineModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        auto* gp = deps().gameplay;
        input_pipeline_ = std::make_unique<AdvancedInputService>(
            gp, deps().sandbox_isolation, ctx.logger);
        input_pipeline_->set_bindings(ctx.bindings);

        judge_ext_ = std::make_unique<InputJudgeExtService>(InputJudgeExtServiceConfig{
            .gameplay = gp,
            .isolator = deps().sandbox_isolation,
            .mod_bus_facet = deps().mod_bus_facet,
            .logger = ctx.logger,
        });
        judge_ext_->set_bindings(ctx.bindings);
        judge_ext_->bind_advanced_input(input_pipeline_.get());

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
            InputJudgeExtService* jext = judge_ext_.get();
            cp->set_ignore_mirror_provider([jext](uint32_t group_id, size_t total_groups) {
                return jext && jext->is_group_ignore_mirror_staged(group_id, total_groups);
            });
        }
        if (auto* tr = deps().touch_router) {
            input_pipeline_->bind_touch_router(tr);
        }
        if (deps().mod_bus_facet) {
            (void)input_pipeline_->export_to_mod_bus(deps().mod_bus_facet->mod_bus());
            (void)judge_ext_->export_to_mod_bus(deps().mod_bus_facet->mod_bus());
        }
        ctx.publish->provide_service(input_pipeline_.get());
        ctx.publish->provide_service(judge_ext_.get());
        if (ctx.events) {
            subs_.subscribe<GameplayExitEvent>(*ctx.events, [this](const GameplayExitEvent& ev) {
                if (ev.exit && ev.exit->scene.active_game) {
                    if (input_pipeline_) input_pipeline_->reset_session_state();
                    if (judge_ext_) judge_ext_->on_scene_exit();
                }
            });
            subs_.subscribe<ViewportChangedEvent>(*ctx.events, [this](const ViewportChangedEvent&) {
                if (input_pipeline_) {
                    input_pipeline_->cancel_active_gestures();
                }
            });
            subs_.subscribe<NoteJudgedBusEvent>(*ctx.events, [this](const NoteJudgedBusEvent& ev) {
                if (!judge_ext_ || !ev.note || !ev.telemetry) return;
                const int32_t score = (deps().gameplay && deps().gameplay->is_active())
                                          ? deps().gameplay->read_state().score
                                          : 0;
                judge_ext_->on_post_judgement_bus_event(*ev.note, *ev.telemetry, score);
            });
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                if (input_pipeline_) input_pipeline_->set_sandbox_mode(ev.mode);
                if (judge_ext_) judge_ext_->set_sandbox_mode(ev.mode);
            }, event_priority::kSandboxModule);
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!ctx.has_rtti() || !ctx.inline_hooks_available || !deps().hook_facet) return true;
        auto* bus = deps().mod_bus_facet ? &deps().mod_bus_facet->mod_bus() : nullptr;
        const bool base_ok = input_pipeline_->install(*ctx.image, deps().hook_facet->hook_registry(), bus);
        if (judge_ext_) {
            (void)judge_ext_->install(*ctx.image, deps().hook_facet->hook_registry(), bus);
        }
        return base_ok;
    }

    void shutdown() override {
        subs_.clear();
        if (auto* cp = deps().chart_pipeline) {
            cp->set_ignore_mirror_provider({});
        }
        if (judge_ext_) {
            judge_ext_->bind_advanced_input(nullptr);
            judge_ext_->uninstall();
            judge_ext_->unexport();
        }
        if (input_pipeline_) {
            if (auto* gp = deps().gameplay) gp->unbind_input_delegate(*input_pipeline_);
            input_pipeline_->set_high_risk_edit_callback({});
            input_pipeline_->uninstall();
        }
    }

    std::vector<std::string> provided_capabilities() const override {
        std::vector<std::string> caps;
        if (input_pipeline_ && input_pipeline_->is_installed()) {
            caps.emplace_back("input_pipeline");
        }
        if (judge_ext_) {
            caps.emplace_back("input_judge_ext");
        }
        return caps;
    }

private:
    EventSubscriptionScope subs_;
    std::unique_ptr<AdvancedInputService> input_pipeline_;
    std::unique_ptr<InputJudgeExtService> judge_ext_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_input_pipeline_module() {
    return std::make_unique<InputPipelineModule>();
}

} // namespace ark::runtime
