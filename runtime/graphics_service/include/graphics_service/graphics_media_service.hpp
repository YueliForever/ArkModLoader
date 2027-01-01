#pragma once

#include "ark/core/activation.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark_graphics_media_api.h"
#include "game/views/gameplay_views.hpp"
#include "game/views/video_layer.hpp"
#include "host/node_handle.hpp"

namespace ark::runtime {

class IGameplayPort;
class IUiBridgePort;

struct GraphicsMediaSignatureStatus {
    bool shader_core_ok = false;
    bool shader_uniforms_ok = false;
    bool texture_cache_ok = false;
    bool screen_fx_host_ok = false;
    bool video_factory_ok = false;
    bool presentation_controls_ok = false;

    [[nodiscard]] bool all_ok() const noexcept {
        return shader_core_ok && shader_uniforms_ok && texture_cache_ok &&
               screen_fx_host_ok && video_factory_ok && presentation_controls_ok;
    }
};

struct VideoBackgroundSessionState {
    bool active = false;
    ArkNodeHandle video_handle = kInvalidNodeHandle;
    std::string resource_id;
    std::string owner_mod_id;
    int32_t offset_ms = 0;
    double last_target_ms = 0.0;
    double next_drift_check_ms = 0.0;
    float playback_rate = 1.0f;
    bool paused = false;
    bool visible = true;
    uint32_t color_rgba = 0xFFFFFFFFu;
    uint64_t sync_count = 0;
    uint64_t seek_count = 0;
    bool static_bg_hidden = false;
    ArkNodeHandle hidden_static_bg_handle = kInvalidNodeHandle;
    bool hidden_static_bg_orig_vis = true;
};

struct GraphicsMediaStatus {
    bool bound = false;
    bool shader_ready = false;
    bool screen_fx_ready = false;
    bool video_ready = false;
    bool presentation_ready = false;
    size_t compiled_shader_count = 0;
    size_t render_pass_count = 0;
};

/**
 * Rich Graphics, Dynamic GLSL Shaders, Full-Screen Post-Processing, Textured 3D Quads,
 * Native Video Playback & GL Render-Pass Host.
 *
 * Uses 100% signature-verified direct calls (zero inline code patches) so every shader,
 * post-processing filter, textured 3D quad, video layer, and presentation control works on
 * BOTH ARM64 real devices and x86_64 Houdini emulators.
 */
class GraphicsMediaService {
    core::ResourceDomain ownership_;
    bool track_owner(std::string_view owner) {
        return ownership_.track(owner, [this](std::string_view id) { unregister_mod(id); }, 800);
    }

public:
    GraphicsMediaService(IUiBridgePort* ui = nullptr,
                         IGameplayPort* gameplay = nullptr,
                         core::ILogger* logger = nullptr);
    ~GraphicsMediaService();

    GraphicsMediaService(const GraphicsMediaService&) = delete;
    GraphicsMediaService& operator=(const GraphicsMediaService&) = delete;

    [[nodiscard]] GraphicsMediaSignatureStatus verify_host_signatures(const core::IBinaryImage& image) const;

    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }
    bool bind_host(const core::IBinaryImage& image,
                   core::ModBus* mod_bus = nullptr,
                   const core::RttiResolver* rtti = nullptr);
    void unexport_from_mod_bus();
    void unbind();

    [[nodiscard]] GraphicsMediaStatus status() const;
    [[nodiscard]] bool is_ready() const noexcept { return bound_; }

    using AssetReader = std::function<std::optional<std::string>(std::string_view vfs_path)>;
    void set_asset_reader(AssetReader reader);

    /* Dynamic GLSL shader compile, cache & bind */
    bool compile_shader_source(std::string_view key, std::string_view fragment_source);
    bool compile_shader_file(std::string_view key, std::string_view vfs_path);
    bool apply_shader_to_raw_node(void* cocos_node, std::string_view key);
    bool apply_shader_to_handle(ArkNodeHandle handle, std::string_view key);
    bool apply_screen_shader(std::string_view key);
    bool clear_screen_shader();

    /* Uniforms (float / vec2 / vec4 / Texture2D) on raw nodes, managed handles, or active screen host */
    bool set_node_uniform_float(void* cocos_node, std::string_view uniform_name, float value);
    bool set_node_uniform_vec2(void* cocos_node, std::string_view uniform_name, float x, float y);
    bool set_node_uniform_vec4(void* cocos_node, std::string_view uniform_name,
                               float x, float y, float z, float w);
    bool set_node_uniform_texture(void* cocos_node, std::string_view uniform_name, std::string_view vfs_path);

    bool set_handle_uniform_float(ArkNodeHandle handle, std::string_view uniform_name, float value);
    bool set_handle_uniform_vec2(ArkNodeHandle handle, std::string_view uniform_name, float x, float y);
    bool set_handle_uniform_vec4(ArkNodeHandle handle, std::string_view uniform_name,
                                 float x, float y, float z, float w);
    bool set_handle_uniform_texture(ArkNodeHandle handle, std::string_view uniform_name, std::string_view vfs_path);

    bool set_screen_uniform_float(std::string_view uniform_name, float value);
    bool set_screen_uniform_vec2(std::string_view uniform_name, float x, float y);
    bool set_screen_uniform_vec4(std::string_view uniform_name, float x, float y, float z, float w);
    bool set_screen_uniform_texture(std::string_view uniform_name, std::string_view vfs_path);

    /* Textured 3D quad vertex manipulation on Cocos Sprite::_quad (+0x3DC) */
    bool set_sprite_quad_vertices(void* cocos_sprite, const ArkQuadVertex3D verts[4]) const;
    bool get_sprite_quad_vertices(void* cocos_sprite, ArkQuadVertex3D out_verts[4]) const;
    bool set_handle_quad_vertices(ArkNodeHandle sprite_handle, const ArkQuadVertex3D verts[4]) const;
    bool get_handle_quad_vertices(ArkNodeHandle sprite_handle, ArkQuadVertex3D out_verts[4]) const;

    /* Native video playback & gameplay presentation controls */
    bool play_video(std::string_view resource_id, int32_t offset_ms = 0);
    ArkNodeHandle play_video_on_node(std::string_view mod_id, ArkNodeHandle parent,
                                     std::string_view resource_id, int32_t offset_ms, int z_order);
    ArkNodeHandle attach_video_background(std::string_view mod_id,
                                          std::string_view resource_id,
                                          int32_t offset_ms,
                                          bool hide_static_bg = true);
    bool sync_video_background(ArkNodeHandle video_handle,
                               double source_ms,
                               float rate,
                               int32_t offset_ms,
                               bool paused,
                               bool force_seek,
                               bool visible,
                               uint32_t color_rgba);
    bool release_video_background(ArkNodeHandle video_handle = kInvalidNodeHandle);
    [[nodiscard]] bool is_video_background_ready() const noexcept;
    [[nodiscard]] VideoBackgroundSessionState inspect_video_background() const;
    using VideoSyncObserverFn = std::function<void(const VideoBackgroundSessionState&)>;
    void set_video_sync_observer_for_test(VideoSyncObserverFn fn);
    bool compute_video_fit_for_test(ArkNodeHandle vh, ArkNodeHandle parent,
                                    float& out_x, float& out_y, float& out_scale) {
        return compute_video_fit(vh, parent, out_x, out_y, out_scale);
    }
    bool set_hud_visible(bool visible);
    bool set_health_visible(bool visible);
    bool set_track_visible(bool visible);
    bool set_track_display(bool visible);
    bool set_jacket_visible(bool visible);
    bool mask_song_info(bool masked);
    bool set_ui_group_opacity_raw(void* cocos_node, uint8_t opacity);
    bool set_ui_group_opacity(ArkNodeHandle handle, uint8_t opacity);

    /* GL-thread render pass hooks (for Live2D / Spine / custom GPU passes) */
    uint64_t register_render_pass(std::string_view mod_id,
                                  ArkRenderPassStage stage,
                                  int32_t priority,
                                  ArkRenderPassFn fn,
                                  void* user_data);
    bool unregister_render_pass(std::string_view mod_id, uint64_t handle);
    size_t unregister_mod(std::string_view mod_id);
    void dispatch_render_passes(ArkRenderPassStage stage, float dt);

    void on_gameplay_exit();
    std::shared_ptr<void> retain_note_model(std::string_view path);
    std::shared_ptr<void> retain_note_texture(std::string_view path);

private:
    struct RenderPassEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        ArkRenderPassStage stage = ARK_RENDER_PASS_POST_FRAME;
        int32_t priority = 0;
        ArkRenderPassFn fn = nullptr;
        void* user_data = nullptr;
        core::OwnerToken activation = core::current_owner();
    };

    void init_exported_api_table();
    void* ensure_active_screen_fx_host();
    void* resolve_shader_program(std::string_view key);
    void* load_texture_2d(std::string_view vfs_path);
    void log(ArkLogLevel level, std::string_view msg) const;

    IUiBridgePort* ui_ = nullptr;
    IGameplayPort* gameplay_ = nullptr;
    core::ILogger* logger_ = nullptr;
    core::ModBus* mod_bus_ = nullptr;
    bindings::BindingsHolder bindings_{};

    bool bound_ = false;
    uintptr_t shader_create_addr_ = 0;
    uintptr_t shader_cache_inst_addr_ = 0;
    uintptr_t shader_cache_find_addr_ = 0;
    uintptr_t node_shader_state_addr_ = 0;
    uintptr_t shader_set_float_addr_ = 0;
    uintptr_t shader_set_vec2_addr_ = 0;
    uintptr_t shader_set_vec4_addr_ = 0;
    uintptr_t shader_set_tex_addr_ = 0;
    uintptr_t shader_refresh_addr_ = 0;
    uintptr_t director_inst_addr_ = 0;
    uintptr_t tex_cache_get_addr_ = 0;
    uintptr_t sprite3d_create_file_addr_ = 0;
    uintptr_t tex_cache_load_addr_ = 0;
    uintptr_t screen_fx_host_create_addr_ = 0;
    uintptr_t ref_retain_addr_ = 0;
    uintptr_t ref_release_addr_ = 0;
    uintptr_t sprite_vt_ = 0;
    uintptr_t deformable_sprite_vt_ = 0;
    bindings::VideoLayer video_layer_{};
    uintptr_t file_utils_addr_ = 0;
    void* create_video_layer(std::string_view resource_id, int32_t offset_ms);
    ArkNodeHandle mount_video_node(std::string_view mod_id, ArkNodeHandle parent,
                                   std::string_view resource_id, int32_t offset_ms, int z_order);
    bool compute_video_fit(ArkNodeHandle vh, ArkNodeHandle parent, float& out_x, float& out_y, float& out_scale);
    uintptr_t track_display_hide_addr_ = 0;
    uintptr_t track_display_show_addr_ = 0;
    uintptr_t track_info_mask_addr_ = 0;
    uintptr_t ui_group_opacity_addr_ = 0;
    uintptr_t gameplay_effect_root_addr_ = 0;

    ArkGraphicsMediaAPI exported_api_{};

    mutable std::mutex mutex_;
    AssetReader asset_reader_;
    std::unordered_map<std::string, void*> compiled_programs_;
    std::string active_screen_shader_key_;
    std::vector<RenderPassEntry> render_passes_;
    uint64_t next_pass_handle_ = 1;
    VideoBackgroundSessionState video_bg_{};
    float video_fit_cs_w_ = 0.0f;
    float video_fit_cs_h_ = 0.0f;
    float video_fit_pos_x_ = 0.0f;
    float video_fit_pos_y_ = 0.0f;
    float video_fit_scale_ = 1.0f;
    uint16_t video_fit_mask_ = 0;
    VideoSyncObserverFn test_video_sync_observer_;
    core::ServiceInstanceSlot<GraphicsMediaService>::Guard active_guard_;
};

} // namespace ark::runtime
