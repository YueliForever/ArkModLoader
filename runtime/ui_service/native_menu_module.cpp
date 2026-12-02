#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "game/resolved_bindings.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "generated/native_menu_deps.generated.hpp"
#include "ui_service/native_menu_service.hpp"
#include "ui_service/settings_ui_injector.hpp"

namespace ark::runtime {
namespace {

class NativeMenuModule final : public NativeMenuModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        auto* settings = deps().settings;
        auto* cocos = deps().ui_bridge;
        if (ctx.has_rtti()) {
            auto* vfs = deps().vfs_facet ? &deps().vfs_facet->vfs() : nullptr;
            native_menu_ = std::make_unique<NativeMenuService>(settings, cocos, ctx.logger, vfs);
            native_menu_->set_bindings(ctx.bindings);
        }
        settings_ui_ = std::make_unique<SettingsUiInjector>(
            *settings, *cocos, deps().touch_router, ctx.logger);
        if (auto* gp = deps().gameplay) {
            gp->set_blank_sandbox_state_callback([this](bool active) {
                if (native_menu_) native_menu_->set_blank_sandbox_mode(active);
            });
        }
        ctx.publish->provide_service(settings_ui_.get());
        ctx.publish->provide_service(native_menu_.get());
        if (auto* rs = deps().runtime_services_registry) {
            RuntimeServicesSettingsUiOps ui_ops{};
            ui_ops.ctx = settings_ui_.get();
            ui_ops.refresh = [](void* ud) -> bool {
                auto* inj = static_cast<SettingsUiInjector*>(ud);
                if (!inj || !inj->is_modal_open()) return false;
                inj->refresh();
                return true;
            };
            ui_ops.go_back = [](void* ud) -> bool {
                auto* inj = static_cast<SettingsUiInjector*>(ud);
                return inj && inj->go_back();
            };
            ui_ops.close = [](void* ud) -> bool {
                auto* inj = static_cast<SettingsUiInjector*>(ud);
                if (!inj || !inj->is_modal_open()) return false;
                inj->close_modal(true);
                return true;
            };
            rs->register_settings_ui_ops(ui_ops);
        }
        if (ctx.events) {
            subs_.subscribe<PostSceneEnterEvent>(*ctx.events, [this](const PostSceneEnterEvent& ev) {
                if (settings_ui_) settings_ui_->on_scene_enter(ev.scene.name, ev.scene.root);
            });
            subs_.subscribe<SceneExitPreEvent>(*ctx.events, [this](const SceneExitPreEvent& ev) {
                if (settings_ui_) settings_ui_->on_scene_exit(ev.scene.name, ev.scene.root);
            });
            subs_.subscribe<GameplayExitEvent>(*ctx.events, [this](const GameplayExitEvent& ev) {
                if (ev.exit && ev.exit->scene.active_game && native_menu_) native_menu_->on_gameplay_exit();
            });
            subs_.subscribe<SceneExitEvent>(*ctx.events, [this](const SceneExitEvent& ev) {
                if (ev.scene.name == "PauseLayer" && native_menu_) {
                    native_menu_->on_pause_overlay_exit(ev.scene.scene);
                }
            });
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (settings_ui_) settings_ui_->unregister_mod(ev.mod_id);
                if (native_menu_) native_menu_->unregister_mod(ev.mod_id);
            }, ctx.mod_unload_priority());
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (native_menu_ && ctx.bindings && ctx.bindings->verified_layout &&
            !ctx.safe_mode && ctx.inline_hooks_available && deps().hook_facet) {
            (void)native_menu_->install(*ctx.image, deps().hook_facet->hook_registry());
            if (native_menu_->status().native_settings_hooked && settings_ui_) {
                native_menu_->enable_native_settings_pages(true);
                settings_ui_->set_native_settings_button_enabled(false);
            }
        }
        return true;
    }

    void shutdown() override {
        if (auto* rs = deps().runtime_services_registry) {
            rs->register_settings_ui_ops({});
        }
        subs_.clear();
        if (native_menu_) native_menu_->uninstall();
    }

    std::vector<std::string> provided_capabilities() const override {
        if (!native_menu_) return {};
        std::vector<std::string> out;
        const auto st = native_menu_->status();
        if (st.native_settings_hooked) out.emplace_back("native_settings_pages");
        if (st.pause_overlay_hooked) out.emplace_back("pause_overlay_hooks");
        return out;
    }

private:
    EventSubscriptionScope subs_;
    std::unique_ptr<NativeMenuService> native_menu_;
    std::unique_ptr<SettingsUiInjector> settings_ui_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_native_menu_module() {
    return std::make_unique<NativeMenuModule>();
}

} // namespace ark::runtime
