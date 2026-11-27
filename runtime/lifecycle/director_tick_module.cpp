#include <memory>
#include <string_view>
#include <vector>

#include "generated/director_tick_deps.generated.hpp"
#include "lifecycle/director_tick_service.hpp"

namespace ark::runtime {
namespace {

class DirectorTickModule final : public DirectorTickModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        if (ctx.has_rtti() && deps().rtti_facet && deps().hook_facet) {
            director_tick_ = std::make_unique<DirectorTickService>(
                deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(), ctx.logger);
        }
        ctx.publish->provide_service(director_tick_.get());
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!director_tick_) return true;
        const auto on_frame = ctx.on_director_frame;
        const bool ok = director_tick_->install([on_frame](float dt) {
            if (on_frame) on_frame(dt);
        });
        if (ctx.summary) ctx.summary->set_health("director_tick", ok);
        return ok;
    }

    void shutdown() override {
        if (director_tick_) director_tick_->uninstall();
    }

private:
    std::unique_ptr<DirectorTickService> director_tick_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_director_tick_module() {
    return std::make_unique<DirectorTickModule>();
}

} // namespace ark::runtime
