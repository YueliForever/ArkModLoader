#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "anomaly_service/anomaly_service.hpp"
#include "anomaly_service/specialscene_manifest.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "generated/anomaly_deps.generated.hpp"

namespace ark::runtime {
namespace {

class AnomalyModule final : public AnomalyModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        events_ = ctx.events;
        gameplay_ctx_ = deps().gameplay;
        specialscene_timeline_ = std::make_unique<SpecialSceneTimelineEngine>();
        specialscene_timeline_->set_action_dispatcher(
            [this](std::string_view song_id, const SpecialSceneAction& act) {
                if (events_) {
                    events_->publish(SpecialSceneActionBusEvent{song_id, &act});
                }
            });

        if (ctx.has_rtti() && deps().rtti_facet && deps().hook_facet) {
            anomaly_service_ = std::make_unique<AnomalyHookService>(
                deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(), ctx.logger);
            anomaly_service_->set_bindings(ctx.bindings);
            anomaly_service_->set_isolator(deps().sandbox_isolation);
        }

        if (gameplay_ctx_ && anomaly_service_) {
            IGameplayPort::AnomalyControlBackend ab{};
            ab.set_policy = [svc = anomaly_service_.get()](std::string_view mod_id,
                                                           std::string_view pattern,
                                                           ArkAnomalyControlPolicy policy) -> bool {
                AnomalyPolicy mapped = AnomalyPolicy::Passthrough;
                if (policy == ARK_ANOMALY_POLICY_SUPPRESS) mapped = AnomalyPolicy::Suppress;
                else if (policy == ARK_ANOMALY_POLICY_CUSTOM_HOOK) mapped = AnomalyPolicy::CustomHook;
                svc->set_policy(std::string(pattern), mapped, std::string(mod_id));
                return true;
            };
            ab.unregister_mod = [svc = anomaly_service_.get()](std::string_view mod_id) {
                (void)svc->unregister_mod(mod_id);
            };
            ab.inspect_active = [svc = anomaly_service_.get()](const void* game_scene) -> std::string {
                return svc->inspect_active_modifier(game_scene);
            };
            ab.is_ready = [svc = anomaly_service_.get()]() -> bool {
                return svc != nullptr;
            };
            gameplay_ctx_->bind_anomaly_control_backend(std::move(ab));
        }

        ctx.publish->provide_service(anomaly_service_.get());
        ctx.publish->provide_service(specialscene_timeline_.get());
        ctx.publish->provide_port<ISpecialSceneTimelinePort>(specialscene_timeline_.get());
        if (ctx.events) {
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                if (anomaly_service_) anomaly_service_->set_sandbox_mode(ev.mode);
            }, event_priority::kSandboxModule);
            subs_.subscribe<ChartReadyEvent>(*ctx.events, [this](const ChartReadyEvent& ev) {
                if (specialscene_timeline_) (void)specialscene_timeline_->begin_song(ev.chart.song_id);
            });
            subs_.subscribe<GameplayFrameEvent>(*ctx.events, [this](const GameplayFrameEvent& ev) {
                if (specialscene_timeline_ && ev.state) (void)specialscene_timeline_->tick_song(ev.state->time_ms);
            });
            subs_.subscribe<GameplayExitEvent>(*ctx.events, [this](const GameplayExitEvent& ev) {
                if (!ev.exit || !ev.exit->scene.active_game) return;
                if (specialscene_timeline_) specialscene_timeline_->end_song();
            });
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!anomaly_service_) return true;
        const size_t count = anomaly_service_->install_all(ARK_SANDBOX_STANDARD);
        if (ctx.summary) ctx.summary->set_counter("anomaly_hooks", count);
        return count > 0;
    }

    void on_runtime_ready(RuntimeContext&) override {
        if (!anomaly_service_) return;
        anomaly_service_->set_custom_callback(
            [this](std::string_view cname, size_t slot, void* /*mod*/, float dt) -> bool {
                bool allow_original = true;
                if (events_) {
                    events_->publish(AnomalyCustomDispatchEvent{cname, slot, dt, &allow_original});
                }
                return allow_original;
            });
    }

    void shutdown() override {
        events_ = nullptr;
        subs_.clear();
        if (gameplay_ctx_) {
            gameplay_ctx_->bind_anomaly_control_backend({});
        }
        if (specialscene_timeline_) {
            specialscene_timeline_->set_action_dispatcher({});
            specialscene_timeline_->end_song();
        }
        if (anomaly_service_) anomaly_service_->uninstall();
    }

    std::vector<std::string> provided_capabilities() const override {
        std::vector<std::string> out;
        if (specialscene_timeline_) out.emplace_back("specialscene_runtime");
        return out;
    }

private:
    EventSubscriptionScope subs_;
    TypedEventBus* events_ = nullptr;
    IGameplayPort* gameplay_ctx_ = nullptr;
    std::unique_ptr<SpecialSceneTimelineEngine> specialscene_timeline_;
    std::unique_ptr<AnomalyHookService> anomaly_service_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_anomaly_module() {
    return std::make_unique<AnomalyModule>();
}

} // namespace ark::runtime
