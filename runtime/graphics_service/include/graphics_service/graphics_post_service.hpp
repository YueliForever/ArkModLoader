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
    float global_z = 0.0f;
    bool cascade_color = true;
    bool flip_x = false;
    bool flip_y = false;
    std::array<float, 4> uv_transform{0.0f, 0.0f, 1.0f, 1.0f}; // off_x, off_y, scale_x, scale_y
    std::string program_key;
    bool has_text_revision = false;
    uint64_t last_text_revision = 0;
    uint32_t last_text_pixel_w = 0;
    uint32_t last_text_pixel_h = 0;
    uint64_t text_rasterize_count = 0;
    void* owned_texture = nullptr;
    core::OwnerToken activation = core::current_owner();
};

/**
 * Managed scene-node, custom shader, blend-state, rich-text rasterization, and
 * renderer-recreation C-ABI service (`ark:graphics_post` v1.0).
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
    void set_gpu_feature_flags(bool framebuffer_fetch, bool blend_equation_minmax) noexcept {
        fb_fetch_supported_.store(framebuffer_fetch, std::memory_order_release);
        blend_eq_supported_.store(blend_equation_minmax, std::memory_order_release);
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
    void unregister_mod(std::string_view mod_id);

    void notify_renderer_recreated();
    void on_gameplay_exit();

    // Host test & diagnostics inspection
    [[nodiscard]] std::optional<GraphicsPostHandleRecord> inspect_handle(uint64_t handle) const;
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

    [[nodiscard]] ArkGraphicsPostStatus check_write_gate(const ArkModContext* ctx,
                                                         std::string_view op,
                                                         std::string_view* out_mod_id = nullptr,
                                                         bool hot_path = false) const;
    [[nodiscard]] ArkGraphicsPostStatus authenticate_ctx(const ArkModContext* ctx,
                                                         std::string_view& out_mod_id,
                                                         core::OwnerToken& out_owner) const noexcept;
    void init_exported_api_table();
    void* compile_native_program(std::string_view vert_src, std::string_view frag_src) const;
    void* upload_rgba_texture(const RichTextBitmap& bitmap, uint32_t wrap_mode) const;
    void apply_texture_wrap_mode(void* raw_sprite, uint32_t wrap_mode) const;
    void* load_texture_2d(std::string_view vfs_path) const;
    void install_native_renderer_listener();
    void remove_native_renderer_listener();
    void release_native_ref(void* ref) const;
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
    uintptr_t shader_set_float_addr_ = 0;
    uintptr_t shader_set_vec2_addr_ = 0;
    uintptr_t shader_set_vec4_addr_ = 0;
    uintptr_t shader_set_int_addr_ = 0;
    uintptr_t shader_set_tex_addr_ = 0;
    uintptr_t shader_refresh_addr_ = 0;
    uintptr_t director_inst_addr_ = 0;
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
    uintptr_t sprite_vt_ = 0;
    uintptr_t deformable_sprite_vt_ = 0;
    void* native_renderer_listener_ = nullptr;

    std::atomic<bool> fb_fetch_supported_{false};
    std::atomic<bool> blend_eq_supported_{true};
    std::atomic<uint64_t> total_text_rasterizations_{0};
    std::atomic<uint64_t> renderer_generation_{1};

    ArkGraphicsPostAPI exported_api_{};

    mutable std::mutex mutex_;
    mutable bool write_latched_ = false;
    mutable uint64_t write_latched_run_id_ = 0;
    std::shared_ptr<IRichTextRasterizer> rasterizer_;
    std::unordered_map<uint64_t, GraphicsPostHandleRecord> handles_;
    std::unordered_map<uint64_t, RichTextBitmap> last_bitmaps_;
    std::unordered_map<std::string, CustomProgramRecord> programs_;
    std::vector<RendererCallbackRecord> renderer_callbacks_;
    uint64_t next_callback_token_ = 1;
};

} // namespace ark::runtime
