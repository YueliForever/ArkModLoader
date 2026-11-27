#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "game/resolved_bindings.hpp"
#include "generated/note_pipeline_deps.generated.hpp"
#include "note_pipeline/note_pipeline_service.hpp"

namespace ark::runtime {
namespace {

class NotePipelineModule final : public NotePipelineModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        gameplay_preview_baseline_ = ctx.bindings && ctx.bindings->verified_layout;
        note_pipeline_ = std::make_unique<NotePipelineService>();
        if (ctx.has_rtti() && deps().rtti_facet) {
            const bool note_vt_ok = note_pipeline_->bind_vtables(deps().rtti_facet->rtti_resolver());
            if (ctx.summary) ctx.summary->set_health("note_vt", note_vt_ok);
        }
        note_pipeline_->set_bindings(ctx.bindings);
        ctx.publish->provide_service(note_pipeline_.get());
        ctx.publish->provide_port<INotePipelinePort>(note_pipeline_.get());
        if (ctx.events) {
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (note_pipeline_) {
                    note_pipeline_->remove_types_for_mod(ev.mod_id);
                    note_pipeline_->remove_render_transforms_for_mod(ev.mod_id);
                }
            }, ctx.mod_unload_priority());
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!ctx.has_rtti() || !deps().rtti_facet || !deps().hook_facet) return true;
        if (gameplay_preview_baseline_ && note_pipeline_) {
            (void)note_pipeline_->install_render_hooks(
                deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(), ctx.logger);
        }
        return true;
    }

    void shutdown() override {
        subs_.clear();
        if (note_pipeline_) {
            note_pipeline_->uninstall_render_hooks();
            note_pipeline_->uninstall_long_note_hooks();
        }
    }

    std::vector<std::string> provided_capabilities() const override {
        if (note_pipeline_ && note_pipeline_->render_hooks_installed()) {
            return {"note_render_transforms"};
        }
        return {};
    }

private:
    EventSubscriptionScope subs_;
    bool gameplay_preview_baseline_ = false;
    std::unique_ptr<NotePipelineService> note_pipeline_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_note_pipeline_module() {
    return std::make_unique<NotePipelineModule>();
}

} // namespace ark::runtime
