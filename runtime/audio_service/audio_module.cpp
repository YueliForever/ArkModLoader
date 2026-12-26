#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/native_hook_registry.hpp"
#include "ark/core/vfs.hpp"
#include "audio_service/audio_c_abi.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "generated/audio_deps.generated.hpp"
#include "host/scene_events.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {
namespace {

class AudioModule final : public AudioModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        const auto* vfs = deps().vfs_facet ? &deps().vfs_facet->vfs() : nullptr;
        fmod_audio_ = std::make_shared<FmodAudioService>(ctx.logger, ctx.main_thread, vfs);
        fmod_audio_->bind_isolation(deps().sandbox_isolation);
        if (ctx.effective_sandbox_mode) fmod_audio_->set_sandbox_mode(ctx.effective_sandbox_mode());
        fmod_ok_ = fmod_audio_->bind_game_image(*ctx.image);
        if (const auto* binder = ctx.platform_adapters.get<AudioLibraryBinder>(kAudioLibraryBinderKey);
            binder && *binder) {
            fmod_ok_ = (*binder)(*fmod_audio_);
        }
        if (ctx.summary) ctx.summary->set_health("fmod", fmod_ok_);
        ctx.publish->provide_service(fmod_audio_.get());
        ctx.publish->provide_port<IAudioPort>(fmod_audio_.get());
        if (deps().mod_bus_facet) {
            AudioCAbiBridgeConfig c_cfg{};
            c_cfg.audio = fmod_audio_.get();
            c_cfg.isolation = deps().sandbox_isolation;
            auto* mod_bus_facet = deps().mod_bus_facet;
            c_cfg.authenticate_context = [mod_bus_facet](const ArkModContext* mod_ctx) {
                return mod_bus_facet ? mod_bus_facet->authenticate_context(mod_ctx) : core::OwnerToken{};
            };
            if (vfs) {
                c_cfg.vfs_resolver = [vfs](std::string_view p) -> std::optional<std::string> {
                    if (auto r = vfs->resolve(p); r && !r->is_virtual_alias) return r->host_path;
                    return std::nullopt;
                };
            }
            if (auto* mt = ctx.main_thread) {
                c_cfg.is_main_thread = [mt]() { return !mt->has_main_thread() || mt->is_main_thread(); };
            }
            if (auto* ui = deps().ui_bridge) {
                c_cfg.play_ui_sfx = [ui](int32_t sfx_id) { return ui->play_ui_sfx(sfx_id); };
            }
            c_abi_ = std::make_unique<AudioCAbiBridge>(std::move(c_cfg));
            if (!c_abi_->export_to_mod_bus(deps().mod_bus_facet->mod_bus())) {
                if (ctx.logger) {
                    ctx.logger->log(ARK_LOG_WARN, "AudioModule",
                                    "Failed to export ArkAudioAPI v1.0 to ModBus; rolling back audio C-ABI bridge");
                }
                c_abi_.reset();
            }
        }
        if (ctx.events) {
            subs_.subscribe<InputFocusEvent>(*ctx.events, [this](const InputFocusEvent& ev) {
                if (ev.window >= 0) fmod_audio_->set_interrupted(ev.window == 0);
            });
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                fmod_audio_->set_sandbox_mode(ev.mode);
            }, event_priority::kSandboxModule);
            subs_.subscribe<SceneEnterEvent>(*ctx.events, [this](const SceneEnterEvent& ev) {
                if (ev.scene.active_game && fmod_audio_) {
                    // Always release mod BGM takeover when entering GameScene so gameplay music plays cleanly
                    // (or stays muted cleanly if entering blank calibration sandbox).
                    fmod_audio_->clear_sdk_bgm_ownership();
                    fmod_audio_->release_all_bgm_control();
                }
            }, event_priority::kSceneEnterModule);
            subs_.subscribe<FrameTickEvent>(*ctx.events, [this](const FrameTickEvent&) {
                if (fmod_audio_) {
                    fmod_audio_->advance_fft_frame();
                    fmod_audio_->tick_mixer_resume_retry();
                }
            });
            subs_.subscribe<CatalogChangedEvent>(*ctx.events, [this](const CatalogChangedEvent& ev) {
                if (fmod_audio_ && (ev.assets || ev.metadata)) {
                    (void)fmod_audio_->invalidate_song_caches(
                        ev.song_ids, ev.revision, ev.song_asset_revisions);
                }
            });
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!fmod_audio_ || !deps().hook_facet) return true;
        auto& registry = deps().hook_facet->hook_registry();
        if (ctx.has_rtti() && ctx.inline_hooks_available) {
            (void)fmod_audio_->install_provider_hooks(registry);
        } else if (ctx.safe_mode && registry.is_safe_mode_essential_inline_hooking_available()) {
            (void)fmod_audio_->install_essential_vfs_redirect_hooks(registry);
        }
        return true;
    }

    void on_runtime_ready(RuntimeContext&) override {
        if (c_abi_ && deps().ui_bridge) {
            auto* ui = deps().ui_bridge;
            c_abi_->set_play_ui_sfx([ui](int32_t sfx_id) { return ui->play_ui_sfx(sfx_id); });
        }
        if (auto* rs = deps().runtime_services_registry) {
            RuntimeServicesAudioOps ops{};
            ops.ctx = fmod_audio_.get();
            ops.play_sfx_file = [](void* ud, const char* path, bool loop, float volume) -> bool {
                auto* audio = static_cast<FmodAudioService*>(ud);
                return audio && path && audio->play_sfx_file(path, loop, volume);
            };
            ops.stop_sfx_file = [](void* ud, const char* path) -> bool {
                auto* audio = static_cast<FmodAudioService*>(ud);
                return audio && path && audio->stop_sfx_file(path);
            };
            ops.set_bgm_source_override = [](void* ud, const char* owner, const char* song, int32_t difficulty,
                                             float rate, const char* path) {
                auto* audio = static_cast<FmodAudioService*>(ud);
                return audio && owner && song &&
                       audio->register_bgm_source_override(owner, song, difficulty, rate, path ? path : "");
            };
            ops.unload_sfx_file = [](void* ud, const char* path) -> bool {
                auto* audio = static_cast<FmodAudioService*>(ud);
                return audio && path && audio->unload_sfx_file(path);
            };
            rs->register_audio_ops(ops);
        }
    }

    void on_gl_ready(RuntimeContext& ctx) override {
        if (!fmod_audio_ || !deps().hook_facet) return;
        auto& registry = deps().hook_facet->hook_registry();
        if (registry.is_inline_hooking_available()) {
            (void)fmod_audio_->install_provider_hooks(registry);
        } else if (ctx.safe_mode && registry.is_safe_mode_essential_inline_hooking_available()) {
            (void)fmod_audio_->install_essential_vfs_redirect_hooks(registry);
        }
    }

    void shutdown() override {
        if (c_abi_) {
            c_abi_->unexport();
            c_abi_.reset();
        }
        if (auto* rs = deps().runtime_services_registry) rs->withdraw(fmod_audio_.get());
        subs_.clear();
        if (fmod_audio_) fmod_audio_->uninstall_provider_hooks();
    }

    std::vector<std::string> provided_capabilities() const override {
        std::vector<std::string> out;
        if (fmod_ok_) out.emplace_back("audio_control");
        if (fmod_audio_ && fmod_audio_->sfx_hook_installed()) {
            out.emplace_back("sfx_path_resolver");
        }
        if (fmod_audio_ && fmod_audio_->scheduled_sfx_hook_installed()) {
            out.emplace_back("scheduled_chart_sfx");
        }
        return out;
    }

private:
    EventSubscriptionScope subs_;
    std::shared_ptr<FmodAudioService> fmod_audio_;
    std::unique_ptr<AudioCAbiBridge> c_abi_;
    bool fmod_ok_ = false;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_audio_module() {
    return std::make_unique<AudioModule>();
}

} // namespace ark::runtime
