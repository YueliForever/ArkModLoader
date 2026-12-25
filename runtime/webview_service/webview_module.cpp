#include <memory>
#include <string>
#include <vector>

#include "generated/webview_deps.generated.hpp"
#include "host/scene_events.hpp"
#include "webview_service/webview_service.hpp"

namespace ark::runtime {
namespace {

class WebViewModule final : public WebviewModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        const std::string mods_root = ctx.base_files_dir.empty() ? std::string{} : (ctx.base_files_dir + "/mods");
        service_ = std::make_unique<WebViewService>(
            mods_root, ctx.safe_mode, ctx.logger, ctx.main_thread,
            ctx.publish->readiness_sink("webview_platform_backend"));
        if (!ctx.base_files_dir.empty()) {
            service_->set_mod_data_root_dir(ctx.base_files_dir + "/mod_data");
        }
        if (deps().vfs_facet) {
            service_->set_vfs_facet(deps().vfs_facet);
        }
        if (deps().mod_bus_facet) {
            (void)service_->export_to_mod_bus(deps().mod_bus_facet->mod_bus());
        }
        if (const auto* binder = ctx.platform_adapters.get<WebViewBinder>(kWebViewBinderKey);
            binder && *binder) {
            (*binder)(*service_, ctx.logger);
        }

        ctx.publish->provide_service(service_.get());
        ctx.publish->provide_port<IWebViewPort>(service_.get());

        if (ctx.events) {
            service_->set_focus_listener([this, events = ctx.events](const WebFocusEvent& next) {
                if (web_focus_ != next) {
                    web_focus_ = next;
                    events->publish(web_focus_);
                }
            });
            subs_.subscribe<RunChangedEvent>(*ctx.events, [this](const RunChangedEvent& ev) {
                if (service_ && ev.entered && ev.chart_ready) service_->on_gameplay_ready(ev.root, ev.generation);
            });
            subs_.subscribe<SceneEnterEvent>(
                *ctx.events,
                [this](const SceneEnterEvent& ev) {
                    if (service_ && ev.scene.is_main_scene()) {
                        service_->on_scene_enter(ev.scene.name, ev.scene.active_game, ev.scene.root,
                                                 false, ev.scene.generation);
                    }
                },
                event_priority::kSceneEnterModule);

            subs_.subscribe<SceneExitEvent>(
                *ctx.events,
                [this](const SceneExitEvent& ev) {
                    if (service_) {
                        service_->on_scene_exit(ev.scene.name, ev.scene.active_game, ev.scene.root, ev.scene.generation);
                    }
                },
                event_priority::kSceneExitModule);

            subs_.subscribe<ViewportChangedEvent>(
                *ctx.events,
                [this](const ViewportChangedEvent& ev) {
                    if (service_) {
                        service_->on_viewport_changed(ev.snapshot);
                    }
                });

            subs_.subscribe<FrameTickEvent>(
                *ctx.events,
                [this, events = ctx.events](const FrameTickEvent&) {
                    if (service_) {
                        (void)service_->on_frame();
                        const auto next = service_->focus_state();
                        if (web_focus_ != next) {
                            web_focus_ = next;
                            events->publish(web_focus_);
                        }
                    }
                });

        }
        return true;
    }

    void shutdown() override {
        subs_.clear();
        if (service_) {
            service_->set_focus_listener({});
            service_->shutdown();
        }
    }

    std::vector<std::string> provided_capabilities() const override {
        if (!service_) return {};
        std::vector<std::string> out{"webview_service"};
        if (service_->is_backend_available()) {
            out.emplace_back("webview_platform_backend");
        }
        return out;
    }

private:
    WebFocusEvent web_focus_;
    EventSubscriptionScope subs_;
    std::unique_ptr<WebViewService> service_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_webview_module() {
    return std::make_unique<WebViewModule>();
}

} // namespace ark::runtime
