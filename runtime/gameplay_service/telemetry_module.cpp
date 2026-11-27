#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "gameplay_service/gameplay_telemetry.hpp"
#include "generated/telemetry_deps.generated.hpp"
#include "ui_service/tween_port.hpp"

namespace ark::runtime {
namespace {

class TelemetryModule final : public TelemetryModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        events_ = ctx.events;
        if (ctx.events) {
            frame_tick_ch_ = ctx.events->bind_channel<FrameTickEvent>();
        }
        if (deps().rtti_facet && deps().hook_facet) {
            telemetry_ = std::make_unique<GameplayTelemetryService>(
                deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(), ctx.logger);
            telemetry_->set_bindings(ctx.bindings);
        }
        ctx.publish->provide_service(telemetry_.get());
        ctx.publish->provide_port<ITelemetryPort>(telemetry_.get());
        if (ctx.events) {
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                if (telemetry_) telemetry_->set_sandbox_mode(ev.mode);
            }, event_priority::kSandboxModule);
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!telemetry_ || !ctx.has_rtti()) return true;
        telemetry_ok_ = telemetry_->install(ARK_SANDBOX_STANDARD, ctx.image);
        if (ctx.summary) ctx.summary->set_health("telemetry", telemetry_ok_);
        if (telemetry_ok_) {
            if (!ctx.summary || !ctx.summary->health("director_tick")) {
                telemetry_->set_frame_tick_listener([this](float dt) {
                    if (frame_tick_ch_.bound()) frame_tick_ch_.publish(FrameTickEvent{dt});
                });
            }
        }
        return telemetry_ok_;
    }

    void on_runtime_ready(RuntimeContext&) override {
        if (!telemetry_) return;
        telemetry_->add_note_judged_detail_listener(
            [this](const NoteJudgedEvent& ev, const GameplayTelemetry& stats) {
                if (events_) {
                    events_->publish(NoteJudgedBusEvent{&ev, &stats});
                }
            });
    }

    void shutdown() override {
        frame_tick_ch_ = {};
        events_ = nullptr;
        subs_.clear();
        if (telemetry_) telemetry_->uninstall();
    }

    std::vector<std::string> provided_capabilities() const override {
        return telemetry_ok_ ? std::vector<std::string>{"telemetry"} : std::vector<std::string>{};
    }

private:
    EventSubscriptionScope subs_;
    TypedEventBus* events_ = nullptr;
    TypedEventBus::FastChannel<FrameTickEvent> frame_tick_ch_;
    std::unique_ptr<GameplayTelemetryService> telemetry_;
    bool telemetry_ok_ = false;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_telemetry_module() {
    return std::make_unique<TelemetryModule>();
}

} // namespace ark::runtime
