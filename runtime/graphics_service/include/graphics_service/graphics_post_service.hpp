#pragma once

#include "ark/core/activation.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/core_facets.hpp"
#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark_graphics_post_api.h"
#include "game/views/cocos_views.hpp"
#include "host/node_handle.hpp"
#include "host/platform_adapters.hpp"

namespace ark::runtime {

class IGameplayPort;
class ISandboxIsolationPort;
class IUiBridgePort;

struct RichTextBitmap {
    uint32_t width = 0;
    uint32_t height = 0;
    bool premultiplied = true;
    std::vector<uint8_t> rgba;
};

/**
 * Platform-extensible offscreen RGBA glyph rasterizer boundary.
 * - Host / fallback: deterministic built-in software bitmap rasterizer.
 * - Android: JNI bridge to android.graphics.Canvas / StaticLayout / Typeface.
 * - iOS: CoreText CTFramesetter / CTFontManager RGBA bitmap context.
 */
class IRichTextRasterizer {
public:
    virtual ~IRichTextRasterizer() = default;
    [[nodiscard]] virtual bool rasterize(const ArkRichTextDesc& desc, RichTextBitmap& out_bitmap) const = 0;
};

struct GraphicsPostHandleRecord {
    uint64_t handle = kInvalidNodeHandle;
    std::string owner_mod_id;
    std::string asset_vfs_path;
    uint32_t wrap_mode = ARK_TEX_WRAP_CLAMP;
    uint32_t blend_src = 0x0302u; // GL_SRC_ALPHA
    uint32_t blend_dst = 0x0303u; // GL_ONE_MINUS_SRC_ALPHA
    uint32_t blend_equation = ARK_BLEND_EQ_ADD;
    uint8_t color_r = 255u;
    uint8_t color_g = 255u;
    uint8_t color_b = 255u;
    float global_z = 0.0f;
    bool cascade_color = true;
    bool flip_x = false;
    bool flip_y = false;
    bool grab_pass_enabled = false;
    std::array<float, 4> uv_transform{0.0f, 0.0f, 1.0f, 1.0f}; // off_x, off_y, scale_x, scale_y
    std::string program_key;
    uint64_t program_bind_generation = 0;
    uint64_t uniform_replay_count = 0;
    uint64_t grab_capture_count = 0;
    uint64_t blend_eq_apply_count = 0;
    uint64_t plain_label = kInvalidNodeHandle;
    float plain_raster_size = 0.0f;
    std::string plain_font;
    bool has_text_revision = false;
    uint64_t last_text_revision = 0;
    float text_max_width = 0, text_max_height = 0;
    uint64_t text_upload_generation = 0;
    uint64_t text_upload_count = 0;
    uint32_t last_text_pixel_w = 0;
    uint32_t last_text_pixel_h = 0;
    uint64_t text_rasterize_count = 0;
    void* owned_texture = nullptr;
    std::unordered_map<std::string, float> uniform_floats;
    std::unordered_map<std::string, std::array<float, 2>> uniform_vec2s;
    std::unordered_map<std::string, std::array<float, 4>> uniform_vec4s;
    std::unordered_map<std::string, int32_t> uniform_ints;
    std::unordered_map<std::string, std::string> uniform_textures;
    core::OwnerToken activation = core::current_owner();
};

struct DepthClipInspection {
    uint64_t compiled_generation = 0;
    uint64_t compile_count = 0;
    uint64_t uniform_update_count = 0;
    uint32_t last_clip_mask = 0;
    std::array<float, 4> last_plane{0.0f, 0.0f, 0.0f, 0.0f};
    bool ready = false;
};

struct PostPassInspection {
    uint64_t pass_id = 0;
    std::string owner_mod_id;
    uint64_t scene_handle = kInvalidNodeHandle;
    uint64_t marker_handle = kInvalidNodeHandle;
    int32_t z_order = 0;
    uint32_t requested_mask = 0;
    uint32_t supported_mask = 0;
    uint32_t active_mask = 0;
    uint64_t draw_count = 0;
    uint64_t bypass_count = 0;
    uint64_t flush_count = 0;
    uint64_t recreate_count = 0;
    uint32_t bloom_levels_last = 0;
    uint32_t grain_frame_counter = 0;
    bool gpu_initialized = false;
    bool gpu_context_lost = false;
    ArkPostProcessState state{};
};

/**
 * Managed scene-node, custom shader, blend-state, rich-text rasterization, full-screen
 * `hudZ - 1` post-processing, and renderer-recreation C-ABI service (`ark:graphics_post` v1.1).
 *
 * Every mutating C-ABI entry point enforces `ISandboxIsolationPort::protect_write()`
 * and returns `ARK_GRAPHICS_POST_OFFLINE_REQUIRED` whenever offline isolation is inactive.
 */
class GraphicsPostService {
    core::ResourceDomain ownership_;
    bool track_owner(std::string_view owner) {
        return ownership_.track(owner, [this](std::string_view id) { unregister_mod(id); }, 810);
    }

public:
    GraphicsPostService(IUiBridgePort* ui = nullptr,
                        IGameplayPort* gameplay = nullptr,
                        ISandboxIsolationPort* isolation = nullptr,
                        core::IModBusFacet* mod_bus_facet = nullptr,
                        core::ILogger* logger = nullptr);
    ~GraphicsPostService();

    GraphicsPostService(const GraphicsPostService&) = delete;
    GraphicsPostService& operator=(const GraphicsPostService&) = delete;

    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }
    void set_isolation(ISandboxIsolationPort* isolation) noexcept { isolation_ = isolation; }
    void set_mod_bus_facet(core::IModBusFacet* facet) noexcept { mod_bus_facet_ = facet; }
    void set_platform_rasterizer(std::shared_ptr<IRichTextRasterizer> rasterizer);
    void set_gl_proc_loader(GlProcLoaderFn loader);
    void set_renderer_flush_hook_for_test(std::function<void(void*)> fn);
    void set_text_upload_hook_for_test(std::function<bool(uint64_t, const RichTextBitmap&)> fn);
    void set_program_compile_hook_for_test(std::function<bool(std::string_view, std::string_view)> fn);
    void set_depth_clip_compile_fail_for_test(bool fail) noexcept {
        depth_clip_compile_fail_for_test_.store(fail, std::memory_order_release);
    }
    void set_depth_clip_renderer_recreated_callback(std::function<void()> cb);
    void set_gpu_feature_flags(bool framebuffer_fetch_ext,
                               bool blend_equation_minmax,
                               bool framebuffer_fetch_arm = false,
                               bool grab_pass = true) noexcept {
        gpu_feature_flags_overridden_.store(true, std::memory_order_release);
        fb_fetch_supported_.store(framebuffer_fetch_ext, std::memory_order_release);
        fb_fetch_arm_supported_.store(framebuffer_fetch_arm, std::memory_order_release);
        blend_eq_supported_.store(blend_equation_minmax, std::memory_order_release);
        grab_pass_supported_.store(grab_pass, std::memory_order_release);
    }

    bool bind_host(const core::IBinaryImage& image,
                   core::ModBus* mod_bus = nullptr,
                   const core::RttiResolver* rtti = nullptr);
    void unexport_from_mod_bus();
    void unbind();

    [[nodiscard]] const ArkGraphicsPostAPI& api_table() const noexcept { return exported_api_; }
    [[nodiscard]] uint32_t get_capabilities() const noexcept;

    ArkGraphicsPostStatus create_textured_sprite(const ArkModContext* ctx,
                                                 uint64_t parent_handle,
                                                 const char* asset_vfs_path,
                                                 const ArkSpriteCreateDesc* desc,
                                                 uint64_t* out_handle);
    ArkGraphicsPostStatus destroy_node(const ArkModContext* ctx, uint64_t handle);
    ArkGraphicsPostStatus set_node_blend_func(const ArkModContext* ctx,
                                              uint64_t handle,
                                              uint32_t src,
                                              uint32_t dst);
    ArkGraphicsPostStatus set_node_blend_equation(const ArkModContext* ctx,
                                                  uint64_t handle,
                                                  uint32_t equation);
    ArkGraphicsPostStatus set_node_order(const ArkModContext* ctx, uint64_t handle,
                                          int32_t local_z, float global_z, uint32_t camera_mask);
    ArkGraphicsPostStatus set_node_global_z(const ArkModContext* ctx,
                                            uint64_t handle,
                                            float global_z);
    ArkGraphicsPostStatus set_node_cascade_color(const ArkModContext* ctx,
                                                 uint64_t handle,
                                                 bool enabled);
    ArkGraphicsPostStatus set_sprite_flipped(const ArkModContext* ctx,
                                             uint64_t handle,
                                             bool flip_x,
                                             bool flip_y);
    ArkGraphicsPostStatus set_sprite_texture_rect(const ArkModContext* ctx,
                                                  uint64_t handle,
                                                  float x,
                                                  float y,
                                                  float w,
                                                  float h);
    ArkGraphicsPostStatus set_sprite_uv_transform(const ArkModContext* ctx,
                                                  uint64_t handle,
                                                  float off_x,
                                                  float off_y,
                                                  float scale_x,
                                                  float scale_y);
    ArkGraphicsPostStatus set_clipping_params(const ArkModContext* ctx,
                                              uint64_t handle,
                                              bool inverted,
                                              float alpha_threshold);
    ArkGraphicsPostStatus compile_custom_program(const ArkModContext* ctx,
                                                 const char* key,
                                                 const char* vert_src,
                                                 const char* frag_src);
    ArkGraphicsPostStatus apply_program_to_handle(const ArkModContext* ctx,
                                                  uint64_t handle,
                                                  const char* key);
    ArkGraphicsPostStatus set_handle_uniform_float(const ArkModContext* ctx,
                                                   uint64_t handle,
                                                   const char* uniform_name,
                                                   float value);
    ArkGraphicsPostStatus set_handle_uniform_vec2(const ArkModContext* ctx,
                                                  uint64_t handle,
                                                  const char* uniform_name,
                                                  float x,
                                                  float y);
    ArkGraphicsPostStatus set_handle_uniform_vec4(const ArkModContext* ctx,
                                                  uint64_t handle,
                                                  const char* uniform_name,
                                                  float x,
                                                  float y,
                                                  float z,
                                                  float w);
    ArkGraphicsPostStatus set_handle_uniform_int(const ArkModContext* ctx,
                                                 uint64_t handle,
                                                 const char* uniform_name,
                                                 int32_t value);
    ArkGraphicsPostStatus set_handle_uniform_texture(const ArkModContext* ctx,
                                                     uint64_t handle,
                                                     const char* uniform_name,
                                                     const char* vfs_path);
    ArkGraphicsPostStatus rasterize_rich_text_to_sprite(const ArkModContext* ctx,
                                                        uint64_t handle,
                                                        const ArkRichTextDesc* desc,
                                                        uint32_t* out_pixel_w,
                                                        uint32_t* out_pixel_h);
    ArkGraphicsPostStatus register_renderer_recreated_callback(const ArkModContext* ctx,
                                                               ArkRendererRecreatedFn cb,
                                                               void* user_data,
                                                               uint64_t* out_token);
    ArkGraphicsPostStatus unregister_renderer_recreated_callback(const ArkModContext* ctx,
                                                                 uint64_t token);
    ArkGraphicsPostStatus post_attach(const ArkModContext* ctx,
                                      uint64_t scene_h,
                                      int32_t z_order,
                                      uint32_t requested_mask,
                                      uint32_t* out_supported_mask,
                                      uint64_t* out_pass_id,
                                      const char* depth_fragment = nullptr,
                                      const char* flow_fragment = nullptr,
                                      const char* temporal_fragment = nullptr);
    ArkGraphicsPostStatus post_update(const ArkModContext* ctx,
                                      uint64_t pass_id,
                                      const ArkPostProcessState* state,
                                      bool discontinuity) noexcept;
    ArkGraphicsPostStatus post_release(const ArkModContext* ctx, uint64_t pass_id);
    ArkGraphicsPostStatus set_handle_color(const ArkModContext* ctx,
                                           uint64_t handle,
                                           uint8_t r,
                                           uint8_t g,
                                           uint8_t b);
    ArkGraphicsPostStatus set_node_grab_pass_enabled(const ArkModContext* ctx,
                                                     uint64_t handle,
                                                     bool enabled);
    [[nodiscard]] uint64_t get_renderer_generation() const noexcept {
        return renderer_generation_.load(std::memory_order_acquire);
    }
    void unregister_mod(std::string_view mod_id);

    /* Real NoteGroup depth-clip shader backend provided to NotePipelineModule */
    void* acquire_note_depth_clip_program_state(uint32_t clip_mask, const float entrance_plane[4]);
    [[nodiscard]] bool is_note_depth_clip_ready() const noexcept;
    [[nodiscard]] static std::string_view note_depth_clip_vertex_source() noexcept;
    [[nodiscard]] DepthClipInspection inspect_depth_clip_state() const;

    /* Executes a registered post-processing pass on the GL thread (invoked by the hudZ-1 marker node
     * or directly from host unit tests). Immediately returns with zero GL/flush cost when active_mask == 0. */
    bool execute_post_pass(uint64_t pass_id, void* renderer) noexcept;
    void on_post_marker_draw(void* raw_node, void* renderer) noexcept;

    /* Executes GrabPass capture & non-ADD glBlendEquation apply/restore around a managed sprite draw. */
    bool execute_managed_node_draw(uint64_t handle,
                                   void* renderer,
                                   const std::function<void()>& inner_draw) noexcept;
    void on_managed_node_draw(void* raw_node,
                              void* renderer,
                              const float* transform,
                              uint32_t flags, uint16_t camera_mask) noexcept;

    void notify_renderer_recreated();
    void on_gameplay_exit();

    // Host test & diagnostics inspection
    [[nodiscard]] std::optional<GraphicsPostHandleRecord> inspect_handle(uint64_t handle) const;
    [[nodiscard]] std::optional<PostPassInspection> inspect_post_pass(uint64_t pass_id) const;
    [[nodiscard]] size_t active_post_pass_count() const noexcept;
    [[nodiscard]] uint64_t total_text_rasterizations() const noexcept {
        return total_text_rasterizations_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint64_t renderer_generation() const noexcept {
        return renderer_generation_.load(std::memory_order_acquire);
    }
    [[nodiscard]] size_t managed_handle_count() const noexcept {
        std::lock_guard lock(mutex_);
        return handles_.size();
    }
    [[nodiscard]] bool has_compiled_program(std::string_view key) const;
    [[nodiscard]] std::optional<RichTextBitmap> last_rasterized_bitmap(uint64_t handle) const;

private:
    struct CustomProgramRecord {
        std::string owner_mod_id;
        std::string vert_src;
        std::string frag_src;
        void* native_program = nullptr;
    };

    struct RendererCallbackRecord {
        uint64_t token = 0;
        std::string owner_mod_id;
        ArkRendererRecreatedFn cb = nullptr;
        void* user_data = nullptr;
        core::OwnerToken activation = core::current_owner();
    };

    struct PostPassGpuState;
    struct PostPassSlot;
    struct ManagedDrawHook;

    static constexpr size_t kMaxPostPasses = 8u;

    [[nodiscard]] ArkGraphicsPostStatus check_write_gate(const ArkModContext* ctx,
                                                         std::string_view op,
                                                         std::string_view* out_mod_id = nullptr,
                                                         bool hot_path = false) const;
    [[nodiscard]] ArkGraphicsPostStatus authenticate_ctx(const ArkModContext* ctx,
                                                         std::string_view& out_mod_id,
                                                         core::OwnerToken& out_owner) const noexcept;
    void init_exported_api_table();
    void probe_gl_capabilities_locked() noexcept;
    void* compile_native_program(std::string_view vert_src, std::string_view frag_src) const;
    bool bind_native_program(void* node, void* program) const;
    void* upload_rgba_texture(const RichTextBitmap& bitmap, uint32_t wrap_mode) const;
    void apply_texture_wrap_mode(void* raw_sprite, uint32_t wrap_mode) const;
    void* load_texture_2d(std::string_view vfs_path) const;
    bool ensure_managed_draw_hook_locked(uint64_t handle);
    void remove_managed_draw_hook_locked(uint64_t handle);
    void replay_handle_uniforms_native(uint64_t handle, GraphicsPostHandleRecord& rec) const;
    void install_native_renderer_listener();
    void remove_native_renderer_listener();
    void release_native_ref(void* ref) const;
    void destroy_post_pass_slot_locked(PostPassSlot& slot, bool context_lost,
                                       std::vector<uint64_t>& out_nodes_to_remove);
    void release_gpu_resources_for_slot(PostPassGpuState& gpu, bool context_lost) const noexcept;
    void release_grab_gpu_locked(bool context_lost) noexcept;
    uint32_t copy_depth_attachment(PostPassGpuState& gpu, int32_t source, const int32_t* viewport) const noexcept;
    bool ensure_post_gpu_initialized(PostPassGpuState& gpu) const noexcept;
    bool run_post_gpu_pass(PostPassSlot& slot) noexcept;
    void log(ArkLogLevel level, std::string_view msg) const;

    IUiBridgePort* ui_ = nullptr;
    IGameplayPort* gameplay_ = nullptr;
    ISandboxIsolationPort* isolation_ = nullptr;
    core::IModBusFacet* mod_bus_facet_ = nullptr;
    core::ILogger* logger_ = nullptr;
    core::ModBus* mod_bus_ = nullptr;
    GraphicsPostService* prev_c_abi_owner_ = nullptr;
    bindings::BindingsHolder bindings_{};

    uintptr_t shader_create_addr_ = 0;
    uintptr_t node_shader_state_addr_ = 0;
    uintptr_t shader_state_create_addr_ = 0;
    uintptr_t shader_set_float_addr_ = 0;
    uintptr_t shader_set_vec2_addr_ = 0;
    uintptr_t shader_set_vec4_addr_ = 0;
    uintptr_t shader_set_int_addr_ = 0;
    uintptr_t shader_set_tex_addr_ = 0;
    uintptr_t shader_refresh_addr_ = 0;
    uintptr_t director_inst_addr_ = 0;
    uintptr_t renderer_render_addr_ = 0;
    uintptr_t renderer_add_cmd_addr_ = 0;
    uintptr_t node_create_addr_ = 0;
    uintptr_t tex_cache_get_addr_ = 0;
    uintptr_t tex_cache_load_addr_ = 0;
    uintptr_t tex_ctor_addr_ = 0;
    uintptr_t tex_init_data_addr_ = 0;
    uintptr_t tex_set_params_addr_ = 0;
    uintptr_t sprite_create_tex_addr_ = 0;
    uintptr_t label_create_addr_ = 0;
    uintptr_t ed_add_custom_addr_ = 0;
    uintptr_t ed_remove_listener_addr_ = 0;
    uintptr_t ref_retain_addr_ = 0;
    uintptr_t ref_release_addr_ = 0;
    struct DrawTable { size_t count, prefix; };
    std::unordered_map<uintptr_t, DrawTable> draw_tables_;
    uintptr_t sprite_vt_ = 0;
    uintptr_t deformable_sprite_vt_ = 0;
    void* native_renderer_listener_ = nullptr;

    std::atomic<bool> gpu_feature_flags_overridden_{false};
    std::atomic<bool> gl_caps_probed_{false};
    std::atomic<bool> fb_fetch_supported_{false};
    std::atomic<bool> fb_fetch_arm_supported_{false};
    std::atomic<bool> blend_eq_supported_{false};
    std::atomic<bool> grab_pass_supported_{false};
    std::atomic<bool> depth_clip_compile_fail_for_test_{false};
    std::atomic<uint64_t> total_text_rasterizations_{0};
    std::atomic<uint64_t> renderer_generation_{1};

    ArkGraphicsPostAPI exported_api_{};

    mutable std::mutex mutex_;
    mutable bool write_latched_ = false;
    mutable uint64_t write_latched_run_id_ = 0;
    mutable core::OwnerToken write_latched_owner_;
    std::shared_ptr<IRichTextRasterizer> rasterizer_;
    std::atomic<bool> platform_rasterizer_ready_{false};
    GlProcLoaderFn gl_proc_loader_;
    std::function<void(void*)> test_renderer_flush_hook_;
    std::function<bool(uint64_t, const RichTextBitmap&)> test_text_upload_hook_;
    std::function<bool(std::string_view, std::string_view)> test_program_compile_hook_;
    std::function<void()> depth_clip_recreated_cb_;
    std::unordered_map<uint64_t, GraphicsPostHandleRecord> handles_;
    std::unordered_map<uint64_t, std::unique_ptr<ManagedDrawHook>> managed_draw_hooks_;
    std::unordered_map<uint64_t, RichTextBitmap> last_bitmaps_;
    std::unordered_map<std::string, CustomProgramRecord> programs_;
    std::vector<RendererCallbackRecord> renderer_callbacks_;
    std::array<std::unique_ptr<PostPassSlot>, kMaxPostPasses> post_passes_;
    uint32_t grab_tex_ = 0;
    int32_t grab_tex_w_ = 0;
    int32_t grab_tex_h_ = 0;
    void* depth_clip_native_program_ = nullptr;
    void* depth_clip_native_state_ = nullptr;
    uint32_t depth_clip_host_token_ = 0xDC100001u;
    uint64_t depth_clip_compiled_gen_ = 0;
    uint64_t depth_clip_compile_count_ = 0;
    uint64_t depth_clip_uniform_updates_ = 0;
    uint32_t depth_clip_last_mask_ = 0;
    std::array<float, 4> depth_clip_last_plane_{0.0f, 0.0f, 0.0f, 0.0f};
    uint64_t next_callback_token_ = 1;
    uint64_t next_post_pass_id_ = 1;
};

} // namespace ark::runtime
