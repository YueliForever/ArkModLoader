#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "generated/ui_bridge_deps.generated.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/layout_engine.hpp"
#include "ui_service/tween_engine.hpp"
#include "ui_service/ui_tree_service.hpp"

namespace ark::runtime {
namespace {

class UiBridgeModule final : public UiBridgeModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        events_ = ctx.events;
        const auto* rtti = deps().rtti_facet ? &deps().rtti_facet->rtti_resolver() : nullptr;
        auto* vfs = deps().vfs_facet ? &deps().vfs_facet->vfs() : nullptr;
        auto* bus = deps().mod_bus_facet ? &deps().mod_bus_facet->mod_bus() : nullptr;

        auto ops = ctx.create_node_ops
            ? ctx.create_node_ops(*ctx.image, ctx.logger, rtti)
            : create_native_cocos_node_ops(*ctx.image, ctx.logger, rtti, vfs);
        cocos_bridge_ = std::make_unique<CocosBridge>(std::move(ops), ctx.logger);
        cocos_bridge_->set_bindings(ctx.bindings);
        ui_tree_ = std::make_unique<UiTreeService>(cocos_bridge_.get(), ctx.logger);
        ui_tree_->set_bindings(ctx.bindings);
        if (deps().hook_facet && !ctx.safe_mode) {
            shadow_ = &deps().hook_facet->hook_registry().shadow_vtables();
            ui_tree_->set_shadow_vtables(shadow_);
            cocos_bridge_->set_node_wrapped_callback([this](void* node) {
                ui_tree_->track_class_node(node);
            });
            cocos_bridge_->set_touch_target_tracker([this](void* node) {
                (void)ui_tree_->track_node_lifetime(node);
            });
        }
        if (rtti) {
            (void)ui_tree_->bind_host(*ctx.image, *rtti, bus);
        }
        tween_engine_ = std::make_unique<TweenEngine>(*cocos_bridge_);
        layout_engine_ = std::make_unique<LayoutEngine>(*cocos_bridge_, ctx.logger);
        ui_tree_->set_tween_engine(tween_engine_.get());
        ui_tree_->set_layout_engine(layout_engine_.get());
        cocos_bridge_->set_children_changed_callback([this](ArkNodeHandle parent) {
            if (layout_engine_) layout_engine_->on_children_changed(parent);
        });
        cocos_bridge_->set_root_destroyed_callback([events = ctx.events](ArkNodeHandle h, void* raw) {
            if (events) events->publish(SceneRootLostEvent{h, raw});
        });
        cocos_bridge_->set_node_invalidated_callback([this](ArkNodeHandle h, void* raw) {
            if (layout_engine_) layout_engine_->on_node_invalidated(h);
            if (ui_tree_) ui_tree_->on_node_invalidated(h, raw);
        });
        ctx.publish->provide_service(cocos_bridge_.get());
        ctx.publish->provide_port<IUiBridgePort>(cocos_bridge_.get());
        ctx.publish->provide_service(ui_tree_.get());
        ctx.publish->provide_port<IUiTreePort>(ui_tree_.get());
        ctx.publish->provide_service(tween_engine_.get());
        ctx.publish->provide_port<ITweenPort>(tween_engine_.get());
        ctx.publish->provide_service(layout_engine_.get());
        if (ctx.events) {
            subs_.subscribe_raw<PreFrameEvent>(
                *ctx.events,
                [](void* raw, const PreFrameEvent& ev) {
                    auto* self = static_cast<UiBridgeModule*>(raw);
                    if (!self || !self->cocos_bridge_) return;
                    self->last_frame_id_ = ev.frame;
                    FrameGeometrySnapshot changed{};
                    uint64_t prev_vp_gen = 0;
                    if (self->cocos_bridge_->refresh_frame_geometry(ev.frame, self->scene_generation_,
                                                                    &changed, &prev_vp_gen)) {
                        if (self->layout_engine_) self->layout_engine_->on_viewport_changed();
                        if (self->events_) self->events_->publish(ViewportChangedEvent{changed, prev_vp_gen});
                    }
                },
                this,
                event_priority::kFrameModule);
            subs_.subscribe_raw<FrameTickEvent>(
                *ctx.events,
                [](void* raw, const FrameTickEvent& ev) {
                    auto* self = static_cast<UiBridgeModule*>(raw);
                    if (self && self->tween_engine_) self->tween_engine_->tick(ev.dt);
                    if (self && self->cocos_bridge_) self->cocos_bridge_->refresh_touch_regions();
                },
                this,
                event_priority::kFrameModule);
            const bool track_roots = shadow_ && rtti && !ctx.create_node_ops;
            subs_.subscribe<SceneInitEvent>(*ctx.events, [this, track_roots](const SceneInitEvent& ev) {
                if (track_roots && cocos_bridge_->is_valid(ev.scene.root)) (void)ui_tree_->track_node_lifetime(ev.scene.scene);
                if (ui_tree_) ui_tree_->inject_scene_node_ids(ev.scene.name, ev.scene.root);
            }, event_priority::kSceneInitModule);
            subs_.subscribe<SceneExitPreEvent>(*ctx.events, [this](const SceneExitPreEvent& ev) {
                if (layout_engine_) layout_engine_->on_scene_will_exit(ev.scene.scene);
                if (ui_tree_) ui_tree_->on_scene_will_exit(ev.scene.scene);
                if (cocos_bridge_ && !ev.scene.destroyed) cocos_bridge_->on_scene_will_exit(ev.scene.scene);
            }, event_priority::kSceneExitPreModule);
            subs_.subscribe<SceneEnterEvent>(*ctx.events, [this, track_roots](const SceneEnterEvent& ev) {
                if (track_roots && !ev.scene.initialized && cocos_bridge_->is_valid(ev.scene.root))
                    (void)ui_tree_->track_node_lifetime(ev.scene.scene);
                if (ev.scene.is_main_scene()) {
                    if (ev.scene.generation != 0) scene_generation_ = ev.scene.generation;
                    if (cocos_bridge_) {
                        cocos_bridge_->on_scene_entered(ev.scene.scene, ev.scene.root, ev.scene.name);
                        FrameGeometrySnapshot changed{};
                        uint64_t prev_vp_gen = 0;
                        if (cocos_bridge_->refresh_frame_geometry(last_frame_id_, scene_generation_, &changed, &prev_vp_gen)) {
                            if (layout_engine_) layout_engine_->on_viewport_changed();
                            if (events_) events_->publish(ViewportChangedEvent{changed, prev_vp_gen});
                        }
                    }
                }
                if (ui_tree_) ui_tree_->inject_scene_node_ids(ev.scene.name, ev.scene.root);
            }, event_priority::kSceneEnterModule);
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (ctx.has_rtti() && !ctx.safe_mode &&
            ctx.inline_hooks_available && ui_tree_ && deps().hook_facet) {
            (void)ui_tree_->install_csb_hook(*ctx.image, deps().hook_facet->hook_registry());
        }
        return true;
    }

    void shutdown() override {
        subs_.clear();
        events_ = nullptr;
        last_frame_id_ = 0;
        scene_generation_ = 0;
        if (ui_tree_) ui_tree_->unexport_from_mod_bus();
        if (cocos_bridge_) {
            cocos_bridge_->set_children_changed_callback({});
            cocos_bridge_->set_root_destroyed_callback({});
            cocos_bridge_->set_node_invalidated_callback({});
            cocos_bridge_->set_node_wrapped_callback({});
            cocos_bridge_->set_touch_target_tracker({});
        }
        if (layout_engine_) layout_engine_->clear_all();
        if (shadow_) shadow_->clear();
        if (ui_tree_) ui_tree_->clear_fields();
    }

    std::vector<std::string> provided_capabilities() const override {
        if (!cocos_bridge_ || !cocos_bridge_->has_node_ops()) return {};
        std::vector<std::string> out{"ui"};
        if (tween_engine_) out.emplace_back("fx");
        if (!ui_tree_ || !ui_tree_->is_ready()) return out;
        out.insert(out.end(), {"ui_tree", "node_ids", "ui_layout"});
        if (ui_tree_->is_csb_hook_installed()) out.emplace_back("csb_patcher");
        return out;
    }

private:
    TypedEventBus* events_ = nullptr;
    uint64_t last_frame_id_ = 0;
    uint64_t scene_generation_ = 0;
    EventSubscriptionScope subs_;
    core::ShadowVTableManager* shadow_ = nullptr;
    std::unique_ptr<CocosBridge> cocos_bridge_;
    std::unique_ptr<UiTreeService> ui_tree_;
    std::unique_ptr<TweenEngine> tween_engine_;
    std::unique_ptr<LayoutEngine> layout_engine_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_ui_bridge_module() {
    return std::make_unique<UiBridgeModule>();
}

} // namespace ark::runtime
