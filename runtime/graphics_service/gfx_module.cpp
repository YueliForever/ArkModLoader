#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "gameplay_service/gameplay_events.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "generated/gfx_deps.generated.hpp"
#include "graphics_service/graphics_media_service.hpp"
#include "graphics_service/graphics_post_service.hpp"
#include "host/specialscene_events.hpp"
#include "note_pipeline/note_pipeline_port.hpp"

namespace ark::runtime {
namespace {

class GfxModule final : public GfxModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        events_ = ctx.events;
        cocos_bridge_ = deps().ui_bridge;
        gameplay_ctx_ = deps().gameplay;
        fmod_audio_ = deps().audio;
        vfs_hooks_ = deps().vfs;
        note_pipeline_ = deps().note_pipeline;

        gfx_service_ = std::make_unique<GraphicsMediaService>(cocos_bridge_, gameplay_ctx_, ctx.logger);
        gfx_service_->set_bindings(ctx.bindings);
        gfx_service_->set_asset_reader([this](std::string_view vpath) -> std::optional<std::string> {
            return vfs_hooks_ ? vfs_hooks_->read_effective_string(vpath) : std::nullopt;
        });
        auto* bus = deps().mod_bus_facet ? &deps().mod_bus_facet->mod_bus() : nullptr;
        const auto* rtti = deps().rtti_facet ? &deps().rtti_facet->rtti_resolver() : nullptr;
        (void)gfx_service_->bind_host(*ctx.image, bus, rtti);

        gfx_post_service_ = std::make_unique<GraphicsPostService>(
            cocos_bridge_, gameplay_ctx_, deps().sandbox_isolation, deps().mod_bus_facet, ctx.logger);
        gfx_post_service_->set_bindings(ctx.bindings);
        if (const auto* gl_loader = ctx.platform_adapters.get<GlProcLoaderFn>(kGraphicsGlProcLoaderKey);
            gl_loader && *gl_loader) {
            gfx_post_service_->set_gl_proc_loader(*gl_loader);
        }
        (void)gfx_post_service_->bind_host(*ctx.image, bus, rtti);

        if (gameplay_ctx_ && gfx_service_) {
            IGameplayPort::VideoBackgroundBackend vb{};
            vb.attach = [media = gfx_service_.get()](std::string_view mod_id,
                                                     std::string_view resource_id,
                                                     int32_t offset_ms) -> ArkNodeHandle {
                return media->attach_video_background(mod_id, resource_id, offset_ms, /*hide_static_bg=*/true);
            };
            vb.sync = [media = gfx_service_.get()](ArkNodeHandle vh, const ArkVideoBgState& st) -> bool {
                const bool paused = (st.flags & ARK_VIDEO_BG_FLAG_PAUSED) != 0u;
                const bool force_seek = (st.flags & ARK_VIDEO_BG_FLAG_SEEK) != 0u;
                const bool visible = (st.flags & ARK_VIDEO_BG_FLAG_VISIBLE) != 0u ||
                                     (st.flags & (ARK_VIDEO_BG_FLAG_PLAYING | ARK_VIDEO_BG_FLAG_PAUSED)) == 0u;
                return media->sync_video_background(
                    vh, st.source_ms, st.rate, st.offset_ms, paused, force_seek, visible, st.color_rgba);
            };
            vb.release = [media = gfx_service_.get()](ArkNodeHandle vh) -> bool {
                return media->release_video_background(vh);
            };
            vb.is_ready = [media = gfx_service_.get()]() -> bool {
                return media->is_video_background_ready();
            };
            gameplay_ctx_->bind_video_background_backend(std::move(vb));
        }

        if (note_pipeline_ && gfx_post_service_) {
            NoteDepthClipBackend dc{};
            dc.retain_note_model = [media = gfx_service_.get()](std::string_view path) {
                return media->retain_note_model(path);
            };
            dc.retain_note_texture = [media = gfx_service_.get()](std::string_view path) {
                return media->retain_note_texture(path);
            };
            dc.ensure_program_state = [post = gfx_post_service_.get()](
                                          uint32_t mask, const float plane[4]) -> void* {
                return post->acquire_note_depth_clip_program_state(mask, plane);
            };
            dc.is_ready = [post = gfx_post_service_.get()]() -> bool {
                return post->is_note_depth_clip_ready();
            };
            note_pipeline_->bind_depth_clip_backend(std::move(dc));
            gfx_post_service_->set_depth_clip_renderer_recreated_callback([np = note_pipeline_]() {
                if (np) np->notify_depth_clip_renderer_recreated();
            });
        }

        ctx.publish->provide_service(gfx_service_.get());
        ctx.publish->provide_service(gfx_post_service_.get());
        if (ctx.events) {
            subs_.subscribe<PreFrameEvent>(*ctx.events, [this](const PreFrameEvent& ev) {
                if (gfx_service_) gfx_service_->dispatch_render_passes(ARK_RENDER_PASS_PRE_FRAME, ev.dt);
            });
            subs_.subscribe<PostFrameEvent>(*ctx.events, [this](const PostFrameEvent& ev) {
                if (gfx_service_) gfx_service_->dispatch_render_passes(ARK_RENDER_PASS_POST_FRAME, ev.dt);
            });
            subs_.subscribe<SpecialSceneActionBusEvent>(*ctx.events, [this](const SpecialSceneActionBusEvent& ev) {
                if (ev.action) dispatch_specialscene_action(ev.song_id, *ev.action);
            });
            subs_.subscribe<GameplayExitEvent>(*ctx.events, [this](const GameplayExitEvent& ev) {
                if (!ev.exit || !ev.exit->scene.active_game) return;
                if (gfx_service_) gfx_service_->on_gameplay_exit();
                if (gfx_post_service_) gfx_post_service_->on_gameplay_exit();
            });
        }
        return true;
    }

    void shutdown() override {
        events_ = nullptr;
        subs_.clear();
        if (gameplay_ctx_) {
            gameplay_ctx_->bind_video_background_backend({});
        }
        if (note_pipeline_) {
            note_pipeline_->bind_depth_clip_backend({});
        }
        if (gfx_post_service_) {
            gfx_post_service_->set_depth_clip_renderer_recreated_callback({});
            gfx_post_service_->unexport_from_mod_bus();
        }
        if (gfx_service_) {
            gfx_service_->unexport_from_mod_bus();
            gfx_service_->set_asset_reader({});
        }
    }

    std::vector<std::string> provided_capabilities() const override {
        std::vector<std::string> out;
        if (gfx_service_ && gfx_service_->is_ready()) out.emplace_back("graphics_media");
        if (gfx_post_service_ && gfx_post_service_->get_capabilities() != 0u) out.emplace_back("graphics_post");
        return out;
    }

private:
    void dispatch_specialscene_action(std::string_view /*song_id*/, const SpecialSceneAction& act) {
        if (gameplay_ctx_) {
            if (act.op == "set_background" && !act.file.empty()) {
                (void)gameplay_ctx_->set_background_texture(act.file);
            } else if (act.op == "set_side" && act.side >= 0) {
                (void)gameplay_ctx_->set_side(act.side, {}, act.file);
            } else if (act.op == "set_metadata") {
                auto sget = [&](const char* k) -> std::string_view {
                    auto it = act.strings.find(k);
                    return it != act.strings.end() ? std::string_view(it->second) : std::string_view{};
                };
                (void)gameplay_ctx_->set_song_metadata(
                    sget("title"), sget("artist"), sget("difficulty_text"),
                    !act.file.empty() ? std::string_view(act.file) : sget("jacket"));
            }
        }
        if (gfx_service_) {
            if (act.op == "show_hud") {
                (void)gfx_service_->set_hud_visible(act.enabled);
            } else if (act.op == "show_health") {
                (void)gfx_service_->set_health_visible(act.enabled);
            } else if (act.op == "show_track") {
                (void)gfx_service_->set_track_visible(act.enabled);
            } else if (act.op == "set_track_display") {
                (void)gfx_service_->set_track_display(act.enabled);
            } else if (act.op == "set_jacket_visibility") {
                (void)gfx_service_->set_jacket_visible(act.enabled);
            } else if (act.op == "mask_song_info") {
                (void)gfx_service_->mask_song_info(act.enabled);
            } else if (act.op == "ui_group_opacity") {
                if (gameplay_ctx_ && cocos_bridge_) {
                    const auto hud = gameplay_ctx_->ui_layer_handle();
                    auto target = hud;
                    if (!act.target.empty() && hud != kInvalidNodeHandle) {
                        const auto child = cocos_bridge_->find_child_recursive(hud, act.target);
                        if (child != kInvalidNodeHandle) target = child;
                    }
                    if (target != kInvalidNodeHandle) {
                        (void)gfx_service_->set_ui_group_opacity(target, act.opacity);
                    }
                }
            } else if (act.op == "shader_filter" || act.op == "screen_shader") {
                const std::string key = !act.key.empty() ? act.key : act.shader;
                if (!act.shader.empty()) {
                    (void)gfx_service_->compile_shader_file(key, act.shader);
                }
                if (!key.empty()) {
                    if (act.target.empty() || act.target == "screen") {
                        (void)gfx_service_->apply_screen_shader(key);
                        for (const auto& [u, v] : act.floats)   (void)gfx_service_->set_screen_uniform_float(u, v);
                        for (const auto& [u, v] : act.vec2s)    (void)gfx_service_->set_screen_uniform_vec2(u, v[0], v[1]);
                        for (const auto& [u, v] : act.vec4s)    (void)gfx_service_->set_screen_uniform_vec4(u, v[0], v[1], v[2], v[3]);
                        for (const auto& [u, p] : act.textures) (void)gfx_service_->set_screen_uniform_texture(u, p);
                    } else if (gameplay_ctx_ && cocos_bridge_) {
                        ArkNodeHandle tgt = kInvalidNodeHandle;
                        if (act.target == "background") tgt = gameplay_ctx_->background_layer_handle();
                        else if (act.target == "hud")   tgt = gameplay_ctx_->ui_layer_handle();
                        else if (act.target == "track") tgt = gameplay_ctx_->track_layer_handle();
                        else tgt = cocos_bridge_->find_child_recursive(gameplay_ctx_->scene_handle(), act.target);
                        if (tgt != kInvalidNodeHandle) {
                            (void)gfx_service_->apply_shader_to_handle(tgt, key);
                            for (const auto& [u, v] : act.floats)   (void)gfx_service_->set_handle_uniform_float(tgt, u, v);
                            for (const auto& [u, v] : act.vec2s)    (void)gfx_service_->set_handle_uniform_vec2(tgt, u, v[0], v[1]);
                            for (const auto& [u, v] : act.vec4s)    (void)gfx_service_->set_handle_uniform_vec4(tgt, u, v[0], v[1], v[2], v[3]);
                            for (const auto& [u, p] : act.textures) (void)gfx_service_->set_handle_uniform_texture(tgt, u, p);
                        }
                    }
                }
            } else if (act.op == "clear_screen_shader") {
                (void)gfx_service_->clear_screen_shader();
            } else if (act.op == "set_shader_uniform") {
                const auto apply_uniforms = [&](ArkNodeHandle tgt) {
                    const auto uit = act.strings.find("uniform");
                    const bool has_shortcut = (uit != act.strings.end() && !uit->second.empty());
                    const auto vit = has_shortcut ? act.floats.find("value") : act.floats.end();
                    auto set_f = [&](std::string_view u, float v) {
                        if (tgt == kInvalidNodeHandle) (void)gfx_service_->set_screen_uniform_float(u, v);
                        else (void)gfx_service_->set_handle_uniform_float(tgt, u, v);
                    };
                    auto set_v2 = [&](std::string_view u, float x, float y) {
                        if (tgt == kInvalidNodeHandle) (void)gfx_service_->set_screen_uniform_vec2(u, x, y);
                        else (void)gfx_service_->set_handle_uniform_vec2(tgt, u, x, y);
                    };
                    auto set_v4 = [&](std::string_view u, float x, float y, float z, float w) {
                        if (tgt == kInvalidNodeHandle) (void)gfx_service_->set_screen_uniform_vec4(u, x, y, z, w);
                        else (void)gfx_service_->set_handle_uniform_vec4(tgt, u, x, y, z, w);
                    };
                    auto set_t = [&](std::string_view u, std::string_view p) {
                        if (tgt == kInvalidNodeHandle) (void)gfx_service_->set_screen_uniform_texture(u, p);
                        else (void)gfx_service_->set_handle_uniform_texture(tgt, u, p);
                    };
                    if (vit != act.floats.end()) {
                        set_f(uit->second, vit->second);
                    }
                    for (const auto& [u, v] : act.floats) {
                        if (has_shortcut && u == "value") continue;
                        set_f(u, v);
                    }
                    for (const auto& [u, v] : act.vec2s)    set_v2(u, v[0], v[1]);
                    for (const auto& [u, v] : act.vec4s)    set_v4(u, v[0], v[1], v[2], v[3]);
                    for (const auto& [u, p] : act.textures) set_t(u, p);
                };
                if (act.target.empty() || act.target == "screen") {
                    apply_uniforms(kInvalidNodeHandle);
                } else if (gameplay_ctx_ && cocos_bridge_) {
                    ArkNodeHandle tgt = kInvalidNodeHandle;
                    if (act.target == "background") tgt = gameplay_ctx_->background_layer_handle();
                    else if (act.target == "hud")   tgt = gameplay_ctx_->ui_layer_handle();
                    else if (act.target == "track") tgt = gameplay_ctx_->track_layer_handle();
                    else tgt = cocos_bridge_->find_child_recursive(gameplay_ctx_->scene_handle(), act.target);
                    if (tgt != kInvalidNodeHandle) {
                        apply_uniforms(tgt);
                    }
                }
            } else if (act.op == "play_video" && !act.file.empty()) {
                (void)gfx_service_->play_video(act.file, act.offset_ms);
            }
        }
        if (act.op == "play_audio" && fmod_audio_ && !act.file.empty()) {
            (void)fmod_audio_->play_sfx_file(act.file, false, 1.0f);
        }
    }

    EventSubscriptionScope subs_;
    TypedEventBus* events_ = nullptr;
    IUiBridgePort* cocos_bridge_ = nullptr;
    IGameplayPort* gameplay_ctx_ = nullptr;
    IAudioPort* fmod_audio_ = nullptr;
    IVfsPort* vfs_hooks_ = nullptr;
    INotePipelinePort* note_pipeline_ = nullptr;
    std::unique_ptr<GraphicsMediaService> gfx_service_;
    std::unique_ptr<GraphicsPostService> gfx_post_service_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_gfx_module() {
    return std::make_unique<GfxModule>();
}

} // namespace ark::runtime
