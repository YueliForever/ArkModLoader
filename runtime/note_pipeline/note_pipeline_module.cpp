#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "game/resolved_bindings.hpp"
#include "generated/note_pipeline_deps.generated.hpp"
#include "note_pipeline/note_group_render_service.hpp"
#include "note_pipeline/note_pipeline_service.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {
namespace {

class NotePipelineModule final : public NotePipelineModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        gameplay_preview_baseline_ = ctx.bindings && ctx.bindings->verified_layout;
        group_render_bindings_ready_ = ctx.is_capability_binding_ready("note_pipeline", "note_group_render");
        note_pipeline_ = std::make_unique<NotePipelineService>();
        if (ctx.has_rtti() && deps().rtti_facet) {
            const bool note_vt_ok = note_pipeline_->bind_vtables(deps().rtti_facet->rtti_resolver());
            if (ctx.summary) ctx.summary->set_health("note_vt", note_vt_ok);
        }
        note_pipeline_->set_bindings(ctx.bindings);

        NoteGroupRenderServiceConfig gr_cfg{};
        gr_cfg.isolator = deps().sandbox_isolation;
        gr_cfg.mod_bus_facet = deps().mod_bus_facet;
        gr_cfg.logger = ctx.logger;
        group_render_ = std::make_unique<NoteGroupRenderService>(gr_cfg);
        group_render_->set_bindings(ctx.bindings);
        note_pipeline_->bind_group_render_service(group_render_.get());

        ctx.publish->provide_service(note_pipeline_.get());
        ctx.publish->provide_service(group_render_.get());
        ctx.publish->provide_port<INotePipelinePort>(note_pipeline_.get());
        if (ctx.events) {
            subs_.subscribe<PreFrameEvent>(*ctx.events, [this](const PreFrameEvent&) {
                if (note_pipeline_) note_pipeline_->begin_frame_snapshot();
            });
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                if (group_render_) group_render_->on_sandbox_mode_changed(ev.mode);
            }, event_priority::kSandboxModule);
            subs_.subscribe<SceneExitEvent>(*ctx.events, [this](const SceneExitEvent& ev) {
                if (ev.scene.active_game && group_render_) {
                    group_render_->on_scene_exit(ev.scene.scene);
                }
            });
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!ctx.has_rtti() || !deps().rtti_facet || !deps().hook_facet) return true;
        if (gameplay_preview_baseline_ && note_pipeline_) {
            (void)note_pipeline_->install_render_hooks(
                deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(), ctx.logger);
        }
        if (gameplay_preview_baseline_ && group_render_bindings_ready_ && group_render_) {
            (void)group_render_->install_visit_hooks(
                deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(), ctx.logger);
        }
        return true;
    }

    void on_runtime_ready(RuntimeContext&) override {
        if (deps().mod_bus_facet && group_render_) {
            (void)group_render_->export_to_mod_bus(deps().mod_bus_facet->mod_bus());
        }
    }

    void shutdown() override {
        subs_.clear();
        if (note_pipeline_) {
            note_pipeline_->bind_group_render_service(nullptr);
            note_pipeline_->uninstall_render_hooks();
            note_pipeline_->uninstall_long_note_hooks();
        }
        if (group_render_) {
            group_render_->on_scene_exit(nullptr);
            group_render_->uninstall_visit_hooks();
            group_render_->unexport();
        }
    }

    std::vector<std::string> provided_capabilities() const override {
        std::vector<std::string> caps;
        if (note_pipeline_ && note_pipeline_->render_hooks_installed()) {
            caps.emplace_back("note_render_transforms");
        }
        if (group_render_ && (group_render_->visit_hooks_installed() || group_render_bindings_ready_)) {
            caps.emplace_back("note_group_render");
        }
        return caps;
    }

private:
    EventSubscriptionScope subs_;
    bool gameplay_preview_baseline_ = false;
    bool group_render_bindings_ready_ = false;
    std::unique_ptr<NotePipelineService> note_pipeline_;
    std::unique_ptr<NoteGroupRenderService> group_render_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_note_pipeline_module() {
    return std::make_unique<NotePipelineModule>();
}

} // namespace ark::runtime
