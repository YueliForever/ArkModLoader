#include <memory>
#include <string_view>
#include <vector>

#include "generated/lifecycle_hooks_deps.generated.hpp"
#include "lifecycle/lifecycle_hook_service.hpp"

namespace ark::runtime {
namespace {

class LifecycleHooksModule final : public LifecycleHooksModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        if (ctx.has_rtti() && deps().rtti_facet && deps().hook_facet) {
            lifecycle_hooks_ = std::make_unique<LifecycleHookService>(
                deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(), ctx.logger);
        }
        ctx.publish->provide_service(lifecycle_hooks_.get());
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!lifecycle_hooks_) return true;
        const auto on_gl_ready = ctx.on_gl_ready;
        const bool ok = lifecycle_hooks_->install([on_gl_ready]() {
            if (on_gl_ready) on_gl_ready();
        });
        if (ctx.summary) ctx.summary->set_health("launch", ok);
        return ok;
    }

    void shutdown() override {
        if (lifecycle_hooks_) lifecycle_hooks_->uninstall();
    }

private:
    std::unique_ptr<LifecycleHookService> lifecycle_hooks_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_lifecycle_hooks_module() {
    return std::make_unique<LifecycleHooksModule>();
}

} // namespace ark::runtime
