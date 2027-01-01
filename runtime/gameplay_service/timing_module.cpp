#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "gameplay_service/gameplay_timing_service.hpp"
#include "gameplay_service/timing_c_abi.hpp"
#include "generated/timing_deps.generated.hpp"

namespace ark::runtime {
namespace {

class TimingModule final : public TimingModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        timing_ = std::make_unique<GameplayTimingService>(
            deps().audio,
            deps().sandbox_isolation, ctx.logger, ctx.main_thread);
        timing_->set_bindings(ctx.bindings);
        ctx.publish->provide_service(timing_.get());
        ctx.publish->provide_port<IGameplayTimingPort>(timing_.get());
        if (deps().mod_bus_facet) {
            TimingCAbiBridgeConfig c_cfg{};
            c_cfg.timing = timing_.get();
            auto* mod_bus_facet = deps().mod_bus_facet;
            c_cfg.authenticate_context = [mod_bus_facet](const ArkModContext* mod_ctx) {
                return mod_bus_facet ? mod_bus_facet->authenticate_context(mod_ctx) : core::OwnerToken{};
            };
            if (auto* mt = ctx.main_thread) {
                c_cfg.is_main_thread = [mt]() { return !mt->has_main_thread() || mt->is_main_thread(); };
            }
            c_abi_ = std::make_unique<TimingCAbiBridge>(std::move(c_cfg));
            if (!c_abi_->export_to_mod_bus(deps().mod_bus_facet->mod_bus())) {
                if (ctx.logger) {
                    ctx.logger->log(ARK_LOG_WARN, "TimingModule",
                                    "Failed to export ArkTimingAPI v1.0 to ModBus; rolling back timing C-ABI bridge");
                }
                c_abi_.reset();
            }
        }
        if (ctx.events) {
            subs_.subscribe<SceneInitEvent>(*ctx.events, [this](const SceneInitEvent& ev) {
                if (ev.scene.active_game && ev.scene.scene && timing_ && !timing_->has_scene()) {
                    timing_->attach_scene(ev.scene.scene);
                }
            });
            subs_.subscribe<SceneEnterEvent>(*ctx.events, [this](const SceneEnterEvent& ev) {
                if (ev.scene.active_game && ev.scene.scene && timing_) {
                    timing_->attach_scene(ev.scene.scene);
                }
            });
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                if (timing_) timing_->set_sandbox_mode(ev.mode);
            }, event_priority::kSandboxModule);
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!timing_ || !ctx.has_rtti() || !ctx.inline_hooks_available || !deps().hook_facet) return true;
        const bool ok = timing_->install(*ctx.image, deps().hook_facet->hook_registry());
        if (auto* charts = deps().chart_pipeline) {
            post_build_handle_ = charts->register_native_logic_post_build(
                kCallbackOwner, -1000,
                [](void* logic_chart, void*, uint32_t, void* ud) {
                    auto* self = static_cast<TimingModule*>(ud);
                    if (self && self->timing_) self->timing_->apply_note_cutoff_to_logic_chart(logic_chart);
                },
                this, [](void* ud) {
                    const auto* self = static_cast<TimingModule*>(ud);
                    return self && self->timing_ &&
                           (self->timing_->note_hide_before_ms() != INT32_MIN ||
                            self->timing_->note_hide_after_ms() != INT32_MAX);
                });
            if (post_build_handle_) post_build_owner_ = charts;
        }
        if (auto* notes = deps().note_pipeline) {
            notes->set_post_render_note_hook(
                [this, charts = deps().chart_pipeline](void* render_note, void* logic_note, StockNoteKind kind) {
                    if (charts) {
                        charts->apply_render_note_effects(
                            render_note, logic_note, static_cast<uint8_t>(kind));
                    }
                    if (timing_) {
                        timing_->apply_note_visibility_cutoff(
                            render_note, logic_note, static_cast<uint8_t>(kind));
                    }
                });
            post_render_owner_ = notes;
        }
        return ok;
    }

    void shutdown() override {
        if (c_abi_) {
            c_abi_->unexport();
            c_abi_.reset();
        }
        subs_.clear();
        if (post_render_owner_) {
            post_render_owner_->set_post_render_note_hook({});
            post_render_owner_ = nullptr;
        }
        if (post_build_owner_) {
            (void)post_build_owner_->unregister_callback(kCallbackOwner, post_build_handle_);
            post_build_owner_ = nullptr;
            post_build_handle_ = 0;
        }
        if (timing_) timing_->uninstall();
    }

    std::vector<std::string> provided_capabilities() const override {
        if (!timing_ || !timing_->clock_hooked()) return {};
        std::vector<std::string> out{"gameplay_timeline"};
        if (timing_->scroll_speed_hooked()) out.emplace_back("scroll_speed_hold");
        return out;
    }

private:
    EventSubscriptionScope subs_;
    static constexpr std::string_view kCallbackOwner = "ark:gameplay_timing";
    uint64_t post_build_handle_ = 0;
    IChartPipelinePort* post_build_owner_ = nullptr;
    INotePipelinePort* post_render_owner_ = nullptr;
    std::unique_ptr<GameplayTimingService> timing_;
    std::unique_ptr<TimingCAbiBridge> c_abi_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_timing_module() {
    return std::make_unique<TimingModule>();
}

} // namespace ark::runtime
