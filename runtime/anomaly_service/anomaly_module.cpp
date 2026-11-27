#include <memory>
#include <string_view>
#include <vector>

#include "anomaly_service/anomaly_service.hpp"
#include "generated/anomaly_deps.generated.hpp"

namespace ark::runtime {
namespace {

class AnomalyModule final : public AnomalyModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        events_ = ctx.events;
        if (ctx.has_rtti() && deps().rtti_facet && deps().hook_facet) {
            anomaly_service_ = std::make_unique<AnomalyHookService>(
                deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(), ctx.logger);
            anomaly_service_->set_bindings(ctx.bindings);
            anomaly_service_->set_isolator(deps().sandbox_isolation);
        }
        ctx.publish->provide_service(anomaly_service_.get());
        if (ctx.events) {
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                if (anomaly_service_) anomaly_service_->set_sandbox_mode(ev.mode);
            }, event_priority::kSandboxModule);
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (anomaly_service_) anomaly_service_->unregister_mod(ev.mod_id);
            }, ctx.mod_unload_priority());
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
        if (anomaly_service_) anomaly_service_->uninstall();
    }

private:
    EventSubscriptionScope subs_;
    TypedEventBus* events_ = nullptr;
    std::unique_ptr<AnomalyHookService> anomaly_service_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_anomaly_module() {
    return std::make_unique<AnomalyModule>();
}

} // namespace ark::runtime
