#include "song_select_service/song_select_c_abi.hpp"
#include "host/generated/ark_song_select_api.generated.hpp"
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "game/resolved_bindings.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "generated/song_select_deps.generated.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "song_select_service/song_select_service.hpp"

namespace ark::runtime {
namespace {

using LaunchInterruption = SongSelectService::LaunchInterruption;

bool is_result_scene(std::string_view name) {
    return name == "NormalGameResultScene" ||
           name == "CourseGameResultScene" ||
           name == "WorldGameResultScene" ||
           name == "ParallelGameResultScene";
}

class SongSelectModule final : public SongSelectModuleBase, public IGameplayLaunchSourcePort {
public:
    std::pair<std::string, int32_t> last_launched_song() const override {
        if (!song_select_service_) return {{}, -1};
        return song_select_service_->confirmed_song_for_current_scene();
    }

    bool launch_song(std::string_view song_id,
                     int32_t difficulty,
                     int32_t game_mode,
                     std::string* out_error) override {
        if (!song_select_service_) {
            if (out_error) *out_error = "SongSelectService unavailable";
            return false;
        }
        return song_select_service_->launch_song(song_id, difficulty, game_mode, out_error);
    }

    bool launch_song_with_options(std::string_view song_id,
                                  int32_t difficulty,
                                  const GameplayLaunchRequest& request,
                                  std::string* out_error) override {
        if (!song_select_service_) {
            if (out_error) *out_error = "SongSelectService unavailable";
            return false;
        }
        PlayLaunchOptions opts{};
        opts.game_mode = request.game_mode;
        opts.scroll_speed = request.scroll_speed;
        opts.aff_override = request.aff_override;
        opts.title = request.title_override;
        return song_select_service_->launch_song_with_options(song_id, difficulty, opts, out_error);
    }

    int32_t selected_partner() const override {
        return song_select_service_ ? song_select_service_->get_partner() : 0;
    }

    bool launch_in_progress() const override {
        return song_select_service_ && song_select_service_->launch_in_progress();
    }

    void interrupt_for_restart() override {
        if (song_select_service_) song_select_service_->cancel_pending_launch(LaunchInterruption::Restart);
    }

    bool on_init(RuntimeContext& ctx) override {
        gameplay_ctx_ = deps().gameplay;
        if (deps().rtti_facet && deps().hook_facet) {
            song_select_service_ = std::make_unique<SongSelectService>(
                *ctx.image, deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(),
                deps().ui_bridge, deps().catalog, ctx.logger, ctx.main_thread);
            song_select_service_->bind_parser_extensions(deps().parser_extension);
            song_select_service_->bind_isolation(deps().sandbox_isolation);
            song_select_service_->bind_history(deps().history);
            song_select_service_->bind_gameplay(gameplay_ctx_);
            song_select_service_->bind_scenes(deps().scene_lifecycle);
            song_select_service_->bind_live_catalog(deps().live_catalog);
        }
        if (gameplay_ctx_ && !gameplay_ctx_->launch_binding().bind(*this)) {
            song_select_service_.reset();
            gameplay_ctx_ = nullptr;
            return false;
        }
        if (song_select_service_) song_select_service_->bind_hook_arbitration(deps().hook_arbitration);
        if (gameplay_ctx_ && ctx.bindings && ctx.bindings->verified_layout) {
            gameplay_ctx_->set_sandbox_launcher(
                [this](const SandboxLaunchOptions& sandbox, std::string* error) {
                    if (!song_select_service_) {
                        if (error) *error = "SongSelectService unavailable";
                        return false;
                    }
                    return song_select_service_->launch_sandbox(sandbox, error);
                });
            sandbox_bound_ = true;
        }
        domain_.publish(song_select_service_.get(), deps().mod_bus_facet, ctx.main_thread, song_select_api(),
            [](auto& bus, const auto& api) { return idl::export_api(bus, api); },
            [](auto& bus, const auto& api) { idl::unexport_api(bus, api); });
        ctx.publish->provide_service(song_select_service_.get());
        ctx.publish->provide_port<ISongSelectPort>(song_select_service_.get());
        ctx.publish->provide_port<IGameplayLaunchSourcePort>(this);
        if (ctx.events) {
            subs_.subscribe<SceneInitEvent>(*ctx.events, [this](const SceneInitEvent& ev) {
                if (!song_select_service_ || !ev.scene.scene) return;
                // init can precede presentation. Never replace a live root with an upcoming one.
                const auto current = deps().scene_lifecycle ? deps().scene_lifecycle->scene_snapshot() : SceneSnapshot{};
                if (current.main == ev.scene.root && current.scene_generation == ev.scene.generation &&
                    ev.scene.name == "SongSelectScene")
                    song_select_service_->attach_scene(ev.scene.scene, ev.scene.root, true, ev.scene.generation);
            });
            subs_.subscribe<SceneEnterEvent>(*ctx.events, [this](const SceneEnterEvent& ev) {
                if (!song_select_service_) return;
                const auto current = deps().scene_lifecycle ? deps().scene_lifecycle->scene_snapshot() : SceneSnapshot{};
                if ((ev.scene.name == "SongSelectScene" || is_result_scene(ev.scene.name)) &&
                    ev.scene.generation && (current.main != ev.scene.root ||
                    current.scene_generation != ev.scene.generation)) return;
                if (current.main == ev.scene.root) {
                    if (ev.scene.name != "SongSelectScene" && song_select_service_->is_scene_active())
                        song_select_service_->detach_scene(nullptr);
                    if (!is_result_scene(ev.scene.name) && song_select_service_->is_results_active())
                        song_select_service_->detach_results_scene(nullptr);
                }
                if (ev.scene.name == "SongSelectScene" || ev.scene.name == "MainMenuScene" ||
                    ev.scene.name == "StartScene") {
                    song_select_service_->cancel_pending_launch(LaunchInterruption::Navigation);
                }
                if (ev.scene.name == "SongSelectScene" && ev.scene.scene) {
                    song_select_service_->attach_scene(ev.scene.scene, ev.scene.root, ev.scene.initialized, ev.scene.generation);
                } else if (is_result_scene(ev.scene.name) && ev.scene.scene) {
                    song_select_service_->attach_results_scene(ev.scene.scene, ev.scene.root, ev.scene.generation);
                } else if (ev.scene.name == "HiddenSongIntroLayer" || ev.scene.name == "FinaleSongIntroLayer") {
                    (void)song_select_service_->notify_intro_cutscene(ev.scene.name, ev.scene.root);
                }
            });
            // init and enter may arrive in either order. Both paths sample
            // GameplayContext, which owns the entered scene and chart identity.
            subs_.subscribe<ChartReadyEvent>(*ctx.events, [this](const ChartReadyEvent& ev) {
                if (song_select_service_) song_select_service_->observe_gameplay_entry(ev.chart.scene);
            });
            subs_.subscribe<PostSceneEnterEvent>(*ctx.events, [this](const PostSceneEnterEvent& ev) {
                if (song_select_service_ && ev.scene.active_game) {
                    if (gameplay_ctx_ && ev.scene.scene == gameplay_ctx_->active_scene() &&
                        deps().sandbox_isolation && deps().history) {
                        const auto run = gameplay_ctx_->run_snapshot();
                        if (run.entered())
                            deps().sandbox_isolation->bind_result_profile(run.run_id, deps().history->profile_scope());
                    }
                    song_select_service_->observe_gameplay_entry(ev.scene.scene);
                }
            });
            subs_.subscribe<SettleGameplayEvent>(*ctx.events, [this](const SettleGameplayEvent& ev) {
                if (!ev.exit || !ev.exit->result || !song_select_service_ || !gameplay_ctx_) return;
                const auto run = gameplay_ctx_->run_snapshot();
                if (!run.entered() || !run.settled || run.run_id != ev.exit->run_id ||
                    run.root != ev.exit->scene.root ||
                    run.chart.song_id != ev.exit->result->song_id ||
                    run.chart.difficulty != ev.exit->result->difficulty) return;
                song_select_service_->notify_play_result(*ev.exit->result, ev.exit->result->gauge_type);
            });
            subs_.subscribe<SceneExitPreEvent>(*ctx.events, [this](const SceneExitPreEvent& ev) {
                if (!song_select_service_) return;
                if (ev.scene.name == "SongSelectScene") song_select_service_->detach_scene(ev.scene.scene, ev.scene.generation);
                if (is_result_scene(ev.scene.name)) song_select_service_->detach_results_scene(ev.scene.scene, ev.scene.generation);
            });
            subs_.subscribe<SceneExitEvent>(*ctx.events, [this](const SceneExitEvent& ev) {
                if (!song_select_service_) return;
                if (ev.scene.name == "SongSelectScene") {
                    song_select_service_->detach_scene(ev.scene.scene, ev.scene.generation);
                } else if (ev.scene.name == "GameScene" && ev.scene.active_game &&
                           (!gameplay_ctx_ || !gameplay_ctx_->is_active())) {
                    song_select_service_->cancel_pending_launch(LaunchInterruption::GameExit);
                } else if (is_result_scene(ev.scene.name)) {
                    song_select_service_->detach_results_scene(ev.scene.scene, ev.scene.generation);
                }
            });
            subs_.subscribe<FrameTickEvent>(*ctx.events, [this](const FrameTickEvent&) {
                if (song_select_service_ && gameplay_ctx_) {
                    song_select_service_->observe_gameplay_entry(gameplay_ctx_->active_scene());
                }
                if (song_select_service_ && song_select_service_->is_scene_active()) {
                    song_select_service_->poll_live_selection();
                }
            });
            subs_.subscribe<PostFrameEvent>(*ctx.events, [this](const PostFrameEvent&) {
                if (song_select_service_) song_select_service_->advance_launch();
            });
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                if (song_select_service_ && ev.mode != ARK_SANDBOX_OFFLINE) {
                    song_select_service_->cancel_pending_launch(LaunchInterruption::OfflineRevoked);
                }
            });
            subs_.subscribe<CatalogChangedEvent>(*ctx.events, [this](const CatalogChangedEvent& ev) {
                if (song_select_service_ && ev.song_select) {
                    song_select_service_->invalidate_song_cache(ev.song_ids);
                }
            });
            subs_.subscribe<NativePackSelectionEvent>(*ctx.events, [this](const NativePackSelectionEvent& ev) {
                if (song_select_service_) {
                    song_select_service_->observe_native_pack_change(ev.pack_id, ev.user_click);
                }
            });
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!ctx.has_rtti() || !song_select_service_) return true;
        const bool installed = song_select_service_->install();
        if (ctx.summary) ctx.summary->set_health("song_select", installed);
        return installed;
    }

    void shutdown() override {
        domain_.reset();
        subs_.clear();
        if (gameplay_ctx_ && gameplay_ctx_->launch_binding().unbind(*this) && sandbox_bound_) {
            gameplay_ctx_->set_sandbox_launcher({});
        }
        sandbox_bound_ = false;
        gameplay_ctx_ = nullptr;
        if (song_select_service_) {
            song_select_service_->bind_hook_arbitration(nullptr);
            song_select_service_->uninstall();
            song_select_service_->bind_gameplay(nullptr);
            song_select_service_->bind_scenes(nullptr);
            song_select_service_->bind_live_catalog(nullptr);
            song_select_service_->bind_history(nullptr);
            song_select_service_->bind_isolation(nullptr);
            song_select_service_->bind_parser_extensions(nullptr);
        }
    }

    std::vector<std::string> provided_capabilities() const override {
        std::vector<std::string> out;
        if (song_select_service_ && song_select_service_->installed()) out.emplace_back("song_select");
        if (song_select_service_ && gameplay_ctx_) out.emplace_back("results");
        return out;
    }

private:
    SongSelectDomain domain_;
    EventSubscriptionScope subs_;
    IGameplayPort* gameplay_ctx_ = nullptr;
    std::unique_ptr<SongSelectService> song_select_service_;
    bool sandbox_bound_ = false;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_song_select_module() {
    return std::make_unique<SongSelectModule>();
}

} // namespace ark::runtime
