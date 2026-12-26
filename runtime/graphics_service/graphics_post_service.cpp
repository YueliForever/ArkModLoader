#include "graphics_service/graphics_post_service.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "ark/core/shadow_vtable_manager.hpp"
#include "ark/core/signature_resolver.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "host/generated/ark_graphics_post_api.generated.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

namespace {

struct GraphicsPostGlobals {
    std::atomic<GraphicsPostService*> c_abi_owner{nullptr};
};

GraphicsPostGlobals& graphics_post_globals() {
    static GraphicsPostGlobals g;
    return g;
}

constexpr uint32_t kGlNearest = 0x2600u;
constexpr uint32_t kGlLinear = 0x2601u;
constexpr uint32_t kGlRepeat = 0x2901u;
constexpr uint32_t kGlClampToEdge = 0x812Fu;
constexpr int32_t kCocosPixelFormatRgba8888 = 2;
constexpr size_t kMaxManagedNodesPerService = 4096u;
constexpr size_t kMaxCustomPrograms = 512u;
constexpr uint32_t kMaxRasterBitmapDim = 2048u;

using ShaderCreateByteArraysFn = void* (*)(const char* vsh_src, const char* fsh_src, bool with_vsh, bool flag);
using NodeShaderStateFn = void* (*)(void* node);
using ShaderSetFloatFn = void (*)(void* state, const bindings::GameStdString* name, float val);
using ShaderSetVec2Fn = void (*)(void* state, const bindings::GameStdString* name, const float* v2);
using ShaderSetVec4Fn = void (*)(void* state, const bindings::GameStdString* name, const float* v4);
using ShaderSetIntFn = void (*)(void* state, const bindings::GameStdString* name, int32_t val);
using ShaderSetTexFn = void (*)(void* state, const bindings::GameStdString* name, void* tex);
using ShaderRefreshFn = void (*)(void* program);
using DirectorInstFn = void* (*)();
using TexCacheGetFn = void* (*)(void* director);
using TexCacheLoadFn = void* (*)(void* cache, const bindings::GameStdString* path);
using Texture2DCtorFn = void (*)(void* tex);
using Texture2DInitWithDataFn = bool (*)(void* tex, const void* data, ptrdiff_t data_len,
                                         int32_t pixel_format, int32_t pixels_wide, int32_t pixels_high,
                                         const bindings::RawVec2* content_size);
using Texture2DSetTexParamsFn = void (*)(void* tex, const bindings::RawTexParams* params);
using RefRetainFn = void (*)(void* ref);
using RefReleaseFn = void (*)(void* ref);
using EventDispatcherRemoveFn = void (*)(void* dispatcher, void* listener);

constexpr const char* kDefaultSpriteVertSrc =
    "attribute vec4 a_position;\n"
    "attribute vec2 a_texCoord;\n"
    "attribute vec4 a_color;\n"
    "#ifdef GL_ES\n"
    "varying lowp vec4 v_fragmentColor;\n"
    "varying mediump vec2 v_texCoord;\n"
    "#else\n"
    "varying vec4 v_fragmentColor;\n"
    "varying vec2 v_texCoord;\n"
    "#endif\n"
    "void main() {\n"
    "    gl_Position = CC_PMatrix * a_position;\n"
    "    v_fragmentColor = a_color;\n"
    "    v_texCoord = a_texCoord;\n"
    "}\n";

constexpr const char* kUvTransformProgramKey = "__ark_internal_uv_transform__";
constexpr const char* kUvTransformVertSrc =
    "attribute vec4 a_position;\n"
    "attribute vec2 a_texCoord;\n"
    "attribute vec4 a_color;\n"
    "uniform vec4 u_arkUvTransform;\n"
    "#ifdef GL_ES\n"
    "varying lowp vec4 v_fragmentColor;\n"
    "varying mediump vec2 v_texCoord;\n"
    "#else\n"
    "varying vec4 v_fragmentColor;\n"
    "varying vec2 v_texCoord;\n"
    "#endif\n"
    "void main() {\n"
    "    gl_Position = CC_PMatrix * a_position;\n"
    "    v_fragmentColor = a_color;\n"
    "    v_texCoord = a_texCoord * u_arkUvTransform.zw + u_arkUvTransform.xy;\n"
    "}\n";
constexpr const char* kUvTransformFragSrc =
    "#ifdef GL_ES\n"
    "precision mediump float;\n"
    "#endif\n"
    "varying vec4 v_fragmentColor;\n"
    "varying vec2 v_texCoord;\n"
    "void main() {\n"
    "    gl_FragColor = v_fragmentColor * texture2D(CC_Texture0, v_texCoord);\n"
    "}\n";

struct StackGameString {
    std::string owned;
    bindings::GameStdString gs{};
    explicit StackGameString(std::string_view sv)
        : owned(sv), gs(bindings::GameStdString::make_borrowed(owned)) {}
    const bindings::GameStdString* ptr() const noexcept { return &gs; }
};

struct NativeEventFuncObj {
    void* const* vtable;
    GraphicsPostService* service;
};

#if defined(__APPLE__) && defined(__MACH__)
struct NativeEventStdFunc {
    alignas(8) uint8_t storage[0x18];
    void* f_ptr;
};
#else
struct NativeEventStdFunc {
    alignas(16) uint8_t storage[0x20];
    void* f_ptr;
};
#endif

void ev_fn_dtor(NativeEventFuncObj*) {}
void ev_fn_dtor_del(NativeEventFuncObj* self) { delete self; }
NativeEventFuncObj* ev_fn_clone_heap(const NativeEventFuncObj* self) { return new NativeEventFuncObj(*self); }
void ev_fn_clone_inplace(const NativeEventFuncObj* self, void* dst) { std::memcpy(dst, self, sizeof(*self)); }
void ev_fn_destroy(NativeEventFuncObj*) {}
void ev_fn_destroy_dealloc(NativeEventFuncObj* self) { delete self; }
void ev_fn_invoke(NativeEventFuncObj* self, void* /*event_custom_ptr_ref*/) {
    if (self && self->service) {
        self->service->notify_renderer_recreated();
    }
}
const void* ev_fn_target(const NativeEventFuncObj*, const void*) { return nullptr; }
const void* ev_fn_target_type(const NativeEventFuncObj*) { return nullptr; }

void* const kNativeEventFuncVtable[9] = {
    reinterpret_cast<void*>(&ev_fn_dtor),
    reinterpret_cast<void*>(&ev_fn_dtor_del),
    reinterpret_cast<void*>(&ev_fn_clone_heap),
    reinterpret_cast<void*>(&ev_fn_clone_inplace),
    reinterpret_cast<void*>(&ev_fn_destroy),
    reinterpret_cast<void*>(&ev_fn_destroy_dealloc),
    reinterpret_cast<void*>(&ev_fn_invoke),
    reinterpret_cast<void*>(&ev_fn_target),
    reinterpret_cast<void*>(&ev_fn_target_type),
};

using EventDispatcherAddCustomFn = void* (*)(void* dispatcher,
                                             const bindings::GameStdString* event_name,
                                             const NativeEventStdFunc* callback);

// Deterministic host/fallback software RGBA glyph rasterizer.
// Produces valid premultiplied RGBA8 bitmaps so rich-text layout, bounds, color spans,
// line wrapping, and zero-rebuild revision caching are thoroughly verifiable on host
// and gracefully available even when a platform native font bridge is not registered.
class SoftwareRichTextRasterizer final : public IRichTextRasterizer {
public:
    bool rasterize(const ArkRichTextDesc& desc, RichTextBitmap& out_bitmap) const override {
        out_bitmap = {};
        if (!desc.text_utf8 && desc.text_len > 0) return false;
        const size_t raw_len = desc.text_utf8
            ? (desc.text_len > 0 ? desc.text_len : std::strlen(desc.text_utf8))
            : 0u;
        const std::string_view raw_text(desc.text_utf8 ? desc.text_utf8 : "", raw_len);
        const uint32_t max_chars = desc.max_chars > 0 ? std::min(desc.max_chars, 16384u) : 4096u;
        const float font_px = std::clamp(desc.font_size > 1.0f ? desc.font_size : 24.0f, 6.0f, 256.0f);
        const float line_mult = std::clamp(desc.line_spacing > 0.25f ? desc.line_spacing : 1.2f, 0.5f, 4.0f);

        struct GlyphCell {
            uint32_t cp = 0;
            uint32_t rgba = 0xFFFFFFFFu;
            bool bold = false;
            bool italic = false;
        };

        std::vector<std::vector<GlyphCell>> lines(1);
        std::vector<uint32_t> color_stack{desc.base_rgba != 0u ? desc.base_rgba : 0xFFFFFFFFu};
        int bold_depth = (desc.flags & ARK_RICH_TEXT_FLAG_BOLD) ? 1 : 0;
        int italic_depth = (desc.flags & ARK_RICH_TEXT_FLAG_ITALIC) ? 1 : 0;
        const bool parse_tmp = (desc.flags & ARK_RICH_TEXT_FLAG_PARSE_TMP) != 0u;
        bool noparse = false;
        uint32_t emitted_chars = 0;

        auto push_cp = [&](uint32_t cp) {
            if (emitted_chars >= max_chars) return;
            if (cp == '\n') {
                lines.emplace_back();
                ++emitted_chars;
                return;
            }
            if (cp == 0x200Bu) { // ZWSP: zero-width, does not consume visible width
                return;
            }
            lines.back().push_back({cp, color_stack.back(), bold_depth > 0, italic_depth > 0});
            ++emitted_chars;
        };

        auto parse_hex_color = [](std::string_view tok, uint32_t base) -> std::optional<uint32_t> {
            if (tok.empty() || tok.front() != '#') return std::nullopt;
            tok.remove_prefix(1);
            auto hex_val = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                return -1;
            };
            if (tok.size() == 6 || tok.size() == 8) {
                uint32_t v = 0;
                for (char c : tok) {
                    const int d = hex_val(c);
                    if (d < 0) return std::nullopt;
                    v = (v << 4) | static_cast<uint32_t>(d);
                }
                if (tok.size() == 6) {
                    return (v << 8) | (base & 0xFFu);
                }
                return v;
            }
            if (tok.size() == 3 || tok.size() == 4) {
                uint32_t nib[4]{0, 0, 0, base & 0xFFu};
                for (size_t i = 0; i < tok.size(); ++i) {
                    const int d = hex_val(tok[i]);
                    if (d < 0) return std::nullopt;
                    nib[i] = static_cast<uint32_t>(d * 17);
                }
                return (nib[0] << 24) | (nib[1] << 16) | (nib[2] << 8) | nib[3];
            }
            return std::nullopt;
        };

        size_t i = 0;
        while (i < raw_text.size() && emitted_chars < max_chars) {
            if (parse_tmp && raw_text[i] == '<') {
                const size_t close = raw_text.find('>', i + 1);
                if (close != std::string_view::npos && close - i <= 48) {
                    const std::string_view tag = raw_text.substr(i + 1, close - i - 1);
                    if (noparse) {
                        if (tag == "/noparse") {
                            noparse = false;
                            i = close + 1;
                            continue;
                        }
                    } else {
                        if (tag == "noparse") { noparse = true; i = close + 1; continue; }
                        if (tag == "b") { ++bold_depth; i = close + 1; continue; }
                        if (tag == "/b") { if (bold_depth > 0) --bold_depth; i = close + 1; continue; }
                        if (tag == "i") { ++italic_depth; i = close + 1; continue; }
                        if (tag == "/i") { if (italic_depth > 0) --italic_depth; i = close + 1; continue; }
                        if (tag == "br") { push_cp('\n'); i = close + 1; continue; }
                        if (tag == "nbsp") { push_cp(0x00A0u); i = close + 1; continue; }
                        if (tag == "zwsp") { push_cp(0x200Bu); i = close + 1; continue; }
                        if (tag == "/color") {
                            if (color_stack.size() > 1) color_stack.pop_back();
                            i = close + 1;
                            continue;
                        }
                        if (tag.starts_with("color=")) {
                            if (auto col = parse_hex_color(tag.substr(6), color_stack.back())) {
                                color_stack.push_back(*col);
                                i = close + 1;
                                continue;
                            }
                        }
                        if (tag.starts_with("size=") || tag == "/size" ||
                            tag.starts_with("alpha=") || tag == "/alpha" ||
                            tag == "u" || tag == "/u" || tag == "s" || tag == "/s") {
                            i = close + 1;
                            continue;
                        }
                    }
                }
            }
            // Decode next UTF-8 codepoint safely without splitting multi-byte sequences
            const uint8_t b0 = static_cast<uint8_t>(raw_text[i]);
            uint32_t cp = b0;
            size_t step = 1;
            if ((b0 & 0x80u) == 0u) {
                cp = b0;
                step = 1;
            } else if ((b0 & 0xE0u) == 0xC0u && i + 1 < raw_text.size()) {
                cp = ((b0 & 0x1Fu) << 6) | (static_cast<uint8_t>(raw_text[i + 1]) & 0x3Fu);
                step = 2;
            } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < raw_text.size()) {
                cp = ((b0 & 0x0Fu) << 12) |
                     ((static_cast<uint8_t>(raw_text[i + 1]) & 0x3Fu) << 6) |
                     (static_cast<uint8_t>(raw_text[i + 2]) & 0x3Fu);
                step = 3;
            } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < raw_text.size()) {
                cp = ((b0 & 0x07u) << 18) |
                     ((static_cast<uint8_t>(raw_text[i + 1]) & 0x3Fu) << 12) |
                     ((static_cast<uint8_t>(raw_text[i + 2]) & 0x3Fu) << 6) |
                     (static_cast<uint8_t>(raw_text[i + 3]) & 0x3Fu);
                step = 4;
            }
            i += step;
            if (cp == '\r') continue;
            push_cp(cp);
        }

        const uint32_t cell_w = std::max<uint32_t>(4u, static_cast<uint32_t>(std::lround(font_px * 0.6f)));
        const uint32_t cell_h = std::max<uint32_t>(6u, static_cast<uint32_t>(std::lround(font_px)));
        const uint32_t line_h = std::max<uint32_t>(cell_h, static_cast<uint32_t>(std::lround(font_px * line_mult)));

        // Optional simple word/character wrapping when max_width > 0
        if ((desc.flags & ARK_RICH_TEXT_FLAG_WORD_WRAP) != 0u && desc.max_width > static_cast<float>(cell_w)) {
            const uint32_t max_cols = std::max<uint32_t>(1u, static_cast<uint32_t>(desc.max_width) / cell_w);
            std::vector<std::vector<GlyphCell>> wrapped;
            for (auto& ln : lines) {
                if (ln.size() <= max_cols) {
                    wrapped.push_back(std::move(ln));
                    continue;
                }
                size_t pos = 0;
                while (pos < ln.size()) {
                    const size_t take = std::min<size_t>(max_cols, ln.size() - pos);
                    wrapped.emplace_back(ln.begin() + static_cast<ptrdiff_t>(pos),
                                         ln.begin() + static_cast<ptrdiff_t>(pos + take));
                    pos += take;
                }
            }
            lines = std::move(wrapped);
        }

        size_t max_line_cols = 0;
        for (const auto& ln : lines) max_line_cols = std::max(max_line_cols, ln.size());
        const uint32_t pad = 2u;
        uint32_t w = std::max<uint32_t>(4u, static_cast<uint32_t>(max_line_cols) * cell_w + pad * 2u);
        uint32_t h = std::max<uint32_t>(4u, static_cast<uint32_t>(lines.size()) * line_h + pad * 2u);
        if (desc.max_width > 0.0f) w = std::min<uint32_t>(w, static_cast<uint32_t>(std::ceil(desc.max_width)));
        if (desc.max_height > 0.0f) h = std::min<uint32_t>(h, static_cast<uint32_t>(std::ceil(desc.max_height)));
        w = std::clamp<uint32_t>(w, 4u, kMaxRasterBitmapDim);
        h = std::clamp<uint32_t>(h, 4u, kMaxRasterBitmapDim);

        out_bitmap.width = w;
        out_bitmap.height = h;
        out_bitmap.premultiplied = true;
        out_bitmap.rgba.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0u);

        for (size_t row = 0; row < lines.size(); ++row) {
            const auto& ln = lines[row];
            const uint32_t line_px_w = static_cast<uint32_t>(ln.size()) * cell_w;
            uint32_t start_x = pad;
            if (desc.h_align == ARK_RICH_TEXT_ALIGN_CENTER && w > line_px_w) {
                start_x = (w - line_px_w) / 2u;
            } else if (desc.h_align == ARK_RICH_TEXT_ALIGN_RIGHT && w > line_px_w + pad) {
                start_x = w - line_px_w - pad;
            }
            const uint32_t start_y = pad + static_cast<uint32_t>(row) * line_h;
            if (start_y >= h) break;

            for (size_t col = 0; col < ln.size(); ++col) {
                const auto& g = ln[col];
                if (g.cp == ' ' || g.cp == 0x00A0u || g.cp == '\t') continue;
                const uint32_t gx = start_x + static_cast<uint32_t>(col) * cell_w;
                if (gx >= w) break;

                const uint8_t a = static_cast<uint8_t>(g.rgba & 0xFFu);
                const uint8_t r = static_cast<uint8_t>((((g.rgba >> 24) & 0xFFu) * a) / 255u);
                const uint8_t gr = static_cast<uint8_t>((((g.rgba >> 16) & 0xFFu) * a) / 255u);
                const uint8_t b = static_cast<uint8_t>((((g.rgba >> 8) & 0xFFu) * a) / 255u);

                // Deterministic glyph stroke pattern inside [gx+1, gx+cell_w-1) x [start_y+1, start_y+cell_h-1)
                const uint32_t gw = std::max<uint32_t>(1u, cell_w > 2u ? cell_w - 2u : 1u);
                const uint32_t gh = std::max<uint32_t>(1u, cell_h > 2u ? cell_h - 2u : 1u);
                const uint32_t hash = (g.cp * 2654435761u) ^ (g.bold ? 0xA5A5u : 0u);
                for (uint32_t dy = 0; dy < gh && (start_y + 1u + dy) < h; ++dy) {
                    const uint32_t slant = g.italic ? ((gh - 1u - dy) / 4u) : 0u;
                    for (uint32_t dx = 0; dx < gw && (gx + 1u + dx + slant) < w; ++dx) {
                        const bool border = (dx == 0 || dy == 0 || dx + 1u == gw || dy + 1u == gh);
                        const bool bit = ((hash >> ((dx + dy * 3u) & 31u)) & 1u) != 0u;
                        if (border || bit || g.bold) {
                            const size_t idx =
                                (static_cast<size_t>(start_y + 1u + dy) * w + (gx + 1u + dx + slant)) * 4u;
                            out_bitmap.rgba[idx + 0] = r;
                            out_bitmap.rgba[idx + 1] = gr;
                            out_bitmap.rgba[idx + 2] = b;
                            out_bitmap.rgba[idx + 3] = a;
                        }
                    }
                }
            }
        }
        return true;
    }
};

} // namespace

GraphicsPostService::GraphicsPostService(IUiBridgePort* ui,
                                         IGameplayPort* gameplay,
                                         ISandboxIsolationPort* isolation,
                                         core::IModBusFacet* mod_bus_facet,
                                         core::ILogger* logger)
    : ui_(ui),
      gameplay_(gameplay),
      isolation_(isolation),
      mod_bus_facet_(mod_bus_facet),
      logger_(logger),
      rasterizer_(std::make_shared<SoftwareRichTextRasterizer>()) {
    prev_c_abi_owner_ = graphics_post_globals().c_abi_owner.exchange(this, std::memory_order_acq_rel);
    init_exported_api_table();
}

GraphicsPostService::~GraphicsPostService() {
    unbind();
    GraphicsPostService* expected = this;
    graphics_post_globals().c_abi_owner.compare_exchange_strong(
        expected, prev_c_abi_owner_, std::memory_order_acq_rel);
}

void GraphicsPostService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "GraphicsPost", msg);
}

void GraphicsPostService::set_platform_rasterizer(std::shared_ptr<IRichTextRasterizer> rasterizer) {
    std::lock_guard lock(mutex_);
    rasterizer_ = rasterizer ? std::move(rasterizer) : std::make_shared<SoftwareRichTextRasterizer>();
}

ArkGraphicsPostStatus GraphicsPostService::authenticate_ctx(const ArkModContext* ctx,
                                                            std::string_view& out_mod_id,
                                                            core::OwnerToken& out_owner) const noexcept {
    if (!ctx) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (mod_bus_facet_) {
        out_owner = mod_bus_facet_->authenticate_context(ctx);
        if (!out_owner || !out_owner->active()) return ARK_GRAPHICS_POST_INVALID_ARG;
        out_mod_id = out_owner->mod_id;
        return ARK_GRAPHICS_POST_OK;
    }
    out_owner = core::current_owner();
    if (out_owner && !out_owner->active()) return ARK_GRAPHICS_POST_INVALID_ARG;
    out_mod_id = out_owner ? std::string_view(out_owner->mod_id) : std::string_view("test.caller");
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::check_write_gate(const ArkModContext* ctx,
                                                            std::string_view op,
                                                            std::string_view* out_mod_id,
                                                            bool hot_path) const {
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate_ctx(ctx, mod_id, owner); st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (!isolation_ || isolation_->sandbox_mode() != ARK_SANDBOX_OFFLINE) {
        write_latched_ = false;
        return ARK_GRAPHICS_POST_OFFLINE_REQUIRED;
    }
    const uint64_t run_id = (gameplay_ && gameplay_->is_active()) ? gameplay_->run_snapshot().run_id : 0u;
    if (hot_path && write_latched_ && write_latched_run_id_ == run_id) {
        if (out_mod_id) *out_mod_id = mod_id;
        return ARK_GRAPHICS_POST_OK;
    }
    void* scene_ptr = gameplay_ ? gameplay_->active_scene() : nullptr;
    if (!isolation_->protect_write(scene_ptr, run_id, op)) {
        write_latched_ = false;
        return ARK_GRAPHICS_POST_OFFLINE_REQUIRED;
    }
    write_latched_ = true;
    write_latched_run_id_ = run_id;
    if (out_mod_id) *out_mod_id = mod_id;
    return ARK_GRAPHICS_POST_OK;
}

void GraphicsPostService::init_exported_api_table() {
    const auto get_capabilities_fn = []() -> uint32_t {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->get_capabilities() : 0u;
    };
    const auto create_textured_sprite_fn = [](const ArkModContext* ctx, uint64_t parent_handle,
                                              const char* asset_vfs_path, const ArkSpriteCreateDesc* desc,
                                              uint64_t* out_handle) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->create_textured_sprite(ctx, parent_handle, asset_vfs_path, desc, out_handle)
                   : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto destroy_node_fn = [](const ArkModContext* ctx, uint64_t handle) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->destroy_node(ctx, handle) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_node_blend_func_fn = [](const ArkModContext* ctx, uint64_t handle,
                                           uint32_t src, uint32_t dst) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_node_blend_func(ctx, handle, src, dst) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_node_blend_eq_fn = [](const ArkModContext* ctx, uint64_t handle,
                                         uint32_t eq) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_node_blend_equation(ctx, handle, eq) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_node_global_z_fn = [](const ArkModContext* ctx, uint64_t handle,
                                         float z) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_node_global_z(ctx, handle, z) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_node_cascade_color_fn = [](const ArkModContext* ctx, uint64_t handle,
                                              bool en) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_node_cascade_color(ctx, handle, en) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_sprite_flipped_fn = [](const ArkModContext* ctx, uint64_t handle,
                                          bool fx, bool fy) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_sprite_flipped(ctx, handle, fx, fy) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_sprite_texture_rect_fn = [](const ArkModContext* ctx, uint64_t handle,
                                               float x, float y, float w, float h) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_sprite_texture_rect(ctx, handle, x, y, w, h) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_sprite_uv_transform_fn = [](const ArkModContext* ctx, uint64_t handle,
                                               float ox, float oy, float sx, float sy) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_sprite_uv_transform(ctx, handle, ox, oy, sx, sy) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_clipping_params_fn = [](const ArkModContext* ctx, uint64_t handle,
                                           bool inv, float thr) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_clipping_params(ctx, handle, inv, thr) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto compile_custom_program_fn = [](const ArkModContext* ctx, const char* key,
                                              const char* vert, const char* frag) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->compile_custom_program(ctx, key, vert, frag) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto apply_program_to_handle_fn = [](const ArkModContext* ctx, uint64_t handle,
                                               const char* key) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->apply_program_to_handle(ctx, handle, key) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_uniform_float_fn = [](const ArkModContext* ctx, uint64_t handle,
                                         const char* u, float v) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_handle_uniform_float(ctx, handle, u, v) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_uniform_vec2_fn = [](const ArkModContext* ctx, uint64_t handle,
                                        const char* u, float x, float y) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_handle_uniform_vec2(ctx, handle, u, x, y) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_uniform_vec4_fn = [](const ArkModContext* ctx, uint64_t handle,
                                        const char* u, float x, float y, float z, float w) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_handle_uniform_vec4(ctx, handle, u, x, y, z, w) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_uniform_int_fn = [](const ArkModContext* ctx, uint64_t handle,
                                       const char* u, int32_t v) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_handle_uniform_int(ctx, handle, u, v) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_uniform_tex_fn = [](const ArkModContext* ctx, uint64_t handle,
                                       const char* u, const char* path) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_handle_uniform_texture(ctx, handle, u, path) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto rasterize_rich_text_fn = [](const ArkModContext* ctx, uint64_t handle,
                                           const ArkRichTextDesc* desc,
                                           uint32_t* out_w, uint32_t* out_h) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->rasterize_rich_text_to_sprite(ctx, handle, desc, out_w, out_h)
                   : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto reg_rr_cb_fn = [](const ArkModContext* ctx, ArkRendererRecreatedFn cb,
                                 void* ud, uint64_t* out_token) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->register_renderer_recreated_callback(ctx, cb, ud, out_token)
                   : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto unreg_rr_cb_fn = [](const ArkModContext* ctx, uint64_t token) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->unregister_renderer_recreated_callback(ctx, token)
                   : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto unregister_mod_fn = [](const char* mod_id) {
        if (auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire); svc && mod_id) {
            svc->unregister_mod(mod_id);
        }
    };

    exported_api_ = idl::make_ArkGraphicsPostAPI(
        get_capabilities_fn,
        create_textured_sprite_fn,
        destroy_node_fn,
        set_node_blend_func_fn,
        set_node_blend_eq_fn,
        set_node_global_z_fn,
        set_node_cascade_color_fn,
        set_sprite_flipped_fn,
        set_sprite_texture_rect_fn,
        set_sprite_uv_transform_fn,
        set_clipping_params_fn,
        compile_custom_program_fn,
        apply_program_to_handle_fn,
        set_uniform_float_fn,
        set_uniform_vec2_fn,
        set_uniform_vec4_fn,
        set_uniform_int_fn,
        set_uniform_tex_fn,
        rasterize_rich_text_fn,
        reg_rr_cb_fn,
        unreg_rr_cb_fn,
        unregister_mod_fn);
}

bool GraphicsPostService::bind_host(const core::IBinaryImage& image,
                                    core::ModBus* mod_bus,
                                    const core::RttiResolver* rtti) {
    bindings_.set_from_image(image);
    using G = bindings::GraphicsMediaSignatures;
    using F = bindings::CocosFactorySignatures;
    core::SignatureResolver sig(image);
    auto v = [&](const core::VerifiedEntry& e) -> uintptr_t {
        auto hit = sig.verify_entry(e);
        return hit ? *hit : 0;
    };

    shader_create_addr_     = v(G::kGLProgramCreate);
    node_shader_state_addr_ = v(G::kNodeShaderState);
    shader_set_float_addr_  = v(G::kShaderSetFloat);
    shader_set_vec2_addr_   = v(G::kShaderSetVec2);
    shader_set_vec4_addr_   = v(G::kShaderSetVec4);
    shader_set_int_addr_    = v(G::kShaderSetInt);
    shader_set_tex_addr_    = v(G::kShaderSetTexture);
    shader_refresh_addr_    = v(G::kShaderRefresh);
    director_inst_addr_     = v(F::kDirectorGetInstance);
    tex_cache_get_addr_     = v(G::kTextureCacheGet);
    tex_cache_load_addr_    = v(G::kTextureCacheLoad);
    tex_ctor_addr_          = v(F::kTexture2DCtor);
    tex_init_data_addr_     = v(F::kTexture2DInitWithData);
    tex_set_params_addr_    = v(F::kTexture2DSetTexParameters);
    sprite_create_tex_addr_ = v(F::kSpriteCreateWithTexture);
    label_create_addr_      = v(F::kLabelCreate);
    ed_add_custom_addr_     = v(F::kEventDispatcherAddCustomListener);
    ed_remove_listener_addr_= v(F::kEventDispatcherRemoveListener);
    ref_retain_addr_        = v(F::kRefRetain);
    ref_release_addr_       = v(F::kRefRelease);

    if (rtti) {
        if (const auto* sp = rtti->find_class("N7cocos2d6SpriteE")) sprite_vt_ = sp->vtable_vaddr;
        if (const auto* ds = rtti->find_class("DeformableSprite")) deformable_sprite_vt_ = ds->vtable_vaddr;
    }

#if defined(__APPLE__) && defined(__MACH__)
    fb_fetch_supported_.store(true, std::memory_order_release);
#endif

    graphics_post_globals().c_abi_owner.store(this, std::memory_order_release);
    mod_bus_ = mod_bus;
    if (mod_bus_) {
        idl::export_api(*mod_bus_, exported_api_);
    }
    return true;
}

void GraphicsPostService::unexport_from_mod_bus() {
    remove_native_renderer_listener();
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, exported_api_);
        mod_bus_ = nullptr;
    }
    GraphicsPostService* expected = this;
    graphics_post_globals().c_abi_owner.compare_exchange_strong(
        expected, prev_c_abi_owner_, std::memory_order_acq_rel);
}

void GraphicsPostService::unbind() {
    unexport_from_mod_bus();
    std::vector<void*> refs_to_release;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [_, rec] : handles_) {
            if (rec.owned_texture) refs_to_release.push_back(rec.owned_texture);
        }
        for (const auto& [_, prog] : programs_) {
            if (prog.native_program) refs_to_release.push_back(prog.native_program);
        }
        handles_.clear();
        last_bitmaps_.clear();
        programs_.clear();
        renderer_callbacks_.clear();
    }
    for (void* r : refs_to_release) release_native_ref(r);
}

uint32_t GraphicsPostService::get_capabilities() const noexcept {
    uint32_t caps = ARK_GRAPHICS_POST_CAP_TEXT_RASTER |
                    ARK_GRAPHICS_POST_CAP_BLEND_FUNC |
                    ARK_GRAPHICS_POST_CAP_GLOBAL_Z |
                    ARK_GRAPHICS_POST_CAP_RENDERER_RECREATED;
    if (shader_create_addr_ != 0 || ui_ != nullptr) {
        caps |= ARK_GRAPHICS_POST_CAP_CUSTOM_SHADER;
    }
    if (blend_eq_supported_.load(std::memory_order_acquire)) {
        caps |= ARK_GRAPHICS_POST_CAP_BLEND_EQUATION;
    }
    if (fb_fetch_supported_.load(std::memory_order_acquire)) {
        caps |= ARK_GRAPHICS_POST_CAP_FB_FETCH;
    }
    if (tex_set_params_addr_ != 0 || ui_ != nullptr) {
        caps |= ARK_GRAPHICS_POST_CAP_UV_REPEAT;
    }
    if (label_create_addr_ != 0) {
        caps |= ARK_GRAPHICS_POST_CAP_NATIVE_LABEL;
    }
    return caps;
}

void GraphicsPostService::release_native_ref(void* ref) const {
    if (ref && ref_release_addr_) {
        reinterpret_cast<RefReleaseFn>(ref_release_addr_)(ref);
    }
}

void* GraphicsPostService::compile_native_program(std::string_view vert_src, std::string_view frag_src) const {
    if (!ui_ || !ui_->has_native_cocos_nodes() || !shader_create_addr_ || frag_src.empty()) return nullptr;
    const std::string v_owned(vert_src.empty() ? std::string_view(kDefaultSpriteVertSrc) : vert_src);
    const std::string f_owned(frag_src);
    void* prog = reinterpret_cast<ShaderCreateByteArraysFn>(shader_create_addr_)(
        v_owned.c_str(), f_owned.c_str(), true, false);
    if (prog && ref_retain_addr_) {
        reinterpret_cast<RefRetainFn>(ref_retain_addr_)(prog);
    }
    return prog;
}

void* GraphicsPostService::load_texture_2d(std::string_view vfs_path) const {
    if (vfs_path.empty() || !director_inst_addr_ || !tex_cache_get_addr_ || !tex_cache_load_addr_) {
        return nullptr;
    }
    void* director = reinterpret_cast<DirectorInstFn>(director_inst_addr_)();
    if (!director) return nullptr;
    void* tex_cache = reinterpret_cast<TexCacheGetFn>(tex_cache_get_addr_)(director);
    if (!tex_cache) return nullptr;
    StackGameString gs(vfs_path);
    return reinterpret_cast<TexCacheLoadFn>(tex_cache_load_addr_)(tex_cache, gs.ptr());
}

void* GraphicsPostService::upload_rgba_texture(const RichTextBitmap& bitmap, uint32_t wrap_mode) const {
    if (!ui_ || !ui_->has_native_cocos_nodes() || !tex_ctor_addr_ || !tex_init_data_addr_ ||
        bitmap.width == 0 || bitmap.height == 0 || bitmap.rgba.empty()) {
        return nullptr;
    }
    // Allocate Texture2D safely with generous headroom (Cocos2d-x 3.12 Texture2D <= 0xB0 bytes).
    void* tex = std::calloc(1u, 0x100u);
    if (!tex) return nullptr;
    reinterpret_cast<Texture2DCtorFn>(tex_ctor_addr_)(tex);
    const bindings::RawVec2 content_sz{static_cast<float>(bitmap.width), static_cast<float>(bitmap.height)};
    const bool ok = reinterpret_cast<Texture2DInitWithDataFn>(tex_init_data_addr_)(
        tex,
        bitmap.rgba.data(),
        static_cast<ptrdiff_t>(bitmap.rgba.size()),
        kCocosPixelFormatRgba8888,
        static_cast<int32_t>(bitmap.width),
        static_cast<int32_t>(bitmap.height),
        &content_sz);
    if (!ok) {
        release_native_ref(tex);
        return nullptr;
    }
    if (tex_set_params_addr_) {
        const uint32_t wrap = (wrap_mode == ARK_TEX_WRAP_REPEAT) ? kGlRepeat : kGlClampToEdge;
        const bindings::RawTexParams params{kGlLinear, kGlLinear, wrap, wrap};
        reinterpret_cast<Texture2DSetTexParamsFn>(tex_set_params_addr_)(tex, &params);
    }
    return tex;
}

void GraphicsPostService::apply_texture_wrap_mode(void* raw_sprite, uint32_t wrap_mode) const {
    if (!ui_ || !ui_->has_native_cocos_nodes() || !raw_sprite || !tex_set_params_addr_) return;
    const uintptr_t vt = reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(raw_sprite));
    if (sprite_vt_ != 0 && vt != sprite_vt_ && (deformable_sprite_vt_ == 0 || vt != deformable_sprite_vt_)) {
        return;
    }
    void* tex = bindings::CocosSpriteView(raw_sprite, bindings_.get()).get_texture_vcall();
    if (!tex) return;
    const uint32_t wrap = (wrap_mode == ARK_TEX_WRAP_REPEAT) ? kGlRepeat : kGlClampToEdge;
    const bindings::RawTexParams params{kGlLinear, kGlLinear, wrap, wrap};
    reinterpret_cast<Texture2DSetTexParamsFn>(tex_set_params_addr_)(tex, &params);
}

void GraphicsPostService::install_native_renderer_listener() {
    if (!ui_ || !ui_->has_native_cocos_nodes() || !director_inst_addr_ || !ed_add_custom_addr_ ||
        native_renderer_listener_) {
        return;
    }
    void* director = reinterpret_cast<DirectorInstFn>(director_inst_addr_)();
    if (!director) return;
    void* dispatcher = bindings::DirectorView(director, bindings_.get()).event_dispatcher();
    if (!dispatcher) return;

    NativeEventStdFunc fn_buf{};
    auto* obj = reinterpret_cast<NativeEventFuncObj*>(fn_buf.storage);
    obj->vtable = kNativeEventFuncVtable;
    obj->service = this;
    fn_buf.f_ptr = fn_buf.storage;

    StackGameString ev_name("event_renderer_recreated");
    native_renderer_listener_ = reinterpret_cast<EventDispatcherAddCustomFn>(ed_add_custom_addr_)(
        dispatcher, ev_name.ptr(), &fn_buf);
}

void GraphicsPostService::remove_native_renderer_listener() {
    if (!ui_ || !ui_->has_native_cocos_nodes() || !native_renderer_listener_ ||
        !director_inst_addr_ || !ed_remove_listener_addr_) {
        native_renderer_listener_ = nullptr;
        return;
    }
    void* director = reinterpret_cast<DirectorInstFn>(director_inst_addr_)();
    if (director) {
        void* dispatcher = bindings::DirectorView(director, bindings_.get()).event_dispatcher();
        if (dispatcher) {
            reinterpret_cast<EventDispatcherRemoveFn>(ed_remove_listener_addr_)(
                dispatcher, native_renderer_listener_);
        }
    }
    native_renderer_listener_ = nullptr;
}

ArkGraphicsPostStatus GraphicsPostService::create_textured_sprite(const ArkModContext* ctx,
                                                                  uint64_t parent_handle,
                                                                  const char* asset_vfs_path,
                                                                  const ArkSpriteCreateDesc* desc,
                                                                  uint64_t* out_handle) {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "create_textured_sprite", &mod_id); st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (!out_handle || parent_handle == kInvalidNodeHandle) return ARK_GRAPHICS_POST_INVALID_ARG;
    *out_handle = kInvalidNodeHandle;
    if (desc && desc->struct_size != sizeof(ArkSpriteCreateDesc)) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(parent_handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (!track_owner(mod_id)) return ARK_GRAPHICS_POST_UNAVAILABLE;

    {
        std::lock_guard lock(mutex_);
        if (handles_.size() >= kMaxManagedNodesPerService) return ARK_GRAPHICS_POST_LIMIT_EXCEEDED;
    }

    const ArkSpriteCreateDesc d = desc ? *desc : ArkSpriteCreateDesc{
        static_cast<uint32_t>(sizeof(ArkSpriteCreateDesc)),
        ARK_SPRITE_CREATE_CASCADE_COLOR | ARK_SPRITE_CREATE_CASCADE_OPACITY,
        0.5f, 0.5f, ARK_TEX_WRAP_CLAMP, 0u, 0, 0.0f, 0x0302u, 0x0303u, ARK_BLEND_EQ_ADD, 0xFFFFFFFFu,
        0.0f, 0.0f, 0u, 0u
    };

    const std::string_view tex_path =
        (asset_vfs_path && asset_vfs_path[0]) ? std::string_view(asset_vfs_path) : std::string_view("img/white.png");
    const ArkNodeHandle h = ui_->create_sprite(mod_id, parent_handle, tex_path, d.local_z);
    if (h == kInvalidNodeHandle) return ARK_GRAPHICS_POST_UNAVAILABLE;

    (void)ui_->set_anchor(h, std::isfinite(d.pivot_x) ? d.pivot_x : 0.5f,
                          std::isfinite(d.pivot_y) ? d.pivot_y : 0.5f);
    if (d.width > 0.0f && d.height > 0.0f) {
        (void)ui_->set_content_size(h, d.width, d.height);
    }
    if (d.camera_mask > 0u && d.camera_mask <= 0xFFFFu) {
        (void)ui_->set_camera_mask(h, static_cast<uint16_t>(d.camera_mask), true);
    }
    if (std::isfinite(d.global_z) && d.global_z != 0.0f) {
        (void)ui_->set_global_z_order(h, d.global_z);
    }
    const bool cascade_color = (d.flags & ARK_SPRITE_CREATE_CASCADE_COLOR) != 0u;
    const bool cascade_opacity = (d.flags & ARK_SPRITE_CREATE_CASCADE_OPACITY) != 0u;
    (void)ui_->set_cascade_color(h, cascade_color);
    (void)ui_->set_cascade_opacity(h, cascade_opacity);

    const bool flip_x = (d.flags & ARK_SPRITE_CREATE_FLIP_X) != 0u;
    const bool flip_y = (d.flags & ARK_SPRITE_CREATE_FLIP_Y) != 0u;
    if (flip_x || flip_y) {
        (void)ui_->set_sprite_flipped(h, flip_x, flip_y);
    }

    const uint32_t bsrc = d.blend_src != 0u ? d.blend_src : 0x0302u;
    const uint32_t bdst = d.blend_dst != 0u ? d.blend_dst : 0x0303u;
    (void)ui_->set_sprite_blend_func(h, bsrc, bdst);

    if (d.flags & ARK_SPRITE_CREATE_SOLID_COLOR) {
        const uint8_t r = static_cast<uint8_t>((d.solid_rgba >> 24) & 0xFFu);
        const uint8_t g = static_cast<uint8_t>((d.solid_rgba >> 16) & 0xFFu);
        const uint8_t b = static_cast<uint8_t>((d.solid_rgba >> 8) & 0xFFu);
        const uint8_t a = static_cast<uint8_t>(d.solid_rgba & 0xFFu);
        (void)ui_->set_color(h, {r, g, b});
        (void)ui_->set_opacity(h, a);
    }

    if (void* raw = ui_->raw_node_of(h)) {
        apply_texture_wrap_mode(raw, d.wrap_mode);
    }

    GraphicsPostHandleRecord rec{};
    rec.handle = h;
    rec.owner_mod_id = std::string(mod_id);
    rec.asset_vfs_path = std::string(tex_path);
    rec.wrap_mode = d.wrap_mode;
    rec.blend_src = bsrc;
    rec.blend_dst = bdst;
    rec.blend_equation = d.blend_equation != 0u ? d.blend_equation : ARK_BLEND_EQ_ADD;
    rec.global_z = std::isfinite(d.global_z) ? d.global_z : 0.0f;
    rec.cascade_color = cascade_color;
    rec.flip_x = flip_x;
    rec.flip_y = flip_y;

    {
        std::lock_guard lock(mutex_);
        handles_.insert_or_assign(h, std::move(rec));
    }
    *out_handle = h;
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::destroy_node(const ArkModContext* ctx, uint64_t handle) {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "destroy_node", &mod_id); st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (handle == kInvalidNodeHandle) return ARK_GRAPHICS_POST_INVALID_ARG;

    void* tex_to_release = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto it = handles_.find(handle);
        if (it != handles_.end()) {
            if (it->second.owner_mod_id != mod_id) return ARK_GRAPHICS_POST_INVALID_ARG;
            tex_to_release = it->second.owned_texture;
            handles_.erase(it);
        }
        last_bitmaps_.erase(handle);
    }
    release_native_ref(tex_to_release);
    if (!ui_ || !ui_->remove_node(handle)) {
        return ARK_GRAPHICS_POST_NOT_FOUND;
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_node_blend_func(const ArkModContext* ctx,
                                                               uint64_t handle,
                                                               uint32_t src,
                                                               uint32_t dst) {
    if (const auto st = check_write_gate(ctx, "set_node_blend_func"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    (void)ui_->set_sprite_blend_func(handle, src, dst);
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        it->second.blend_src = src;
        it->second.blend_dst = dst;
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_node_blend_equation(const ArkModContext* ctx,
                                                                   uint64_t handle,
                                                                   uint32_t equation) {
    if (const auto st = check_write_gate(ctx, "set_node_blend_equation"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (equation != ARK_BLEND_EQ_ADD && !blend_eq_supported_.load(std::memory_order_acquire)) {
        return ARK_GRAPHICS_POST_UNSUPPORTED;
    }
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        it->second.blend_equation = equation;
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_node_global_z(const ArkModContext* ctx,
                                                             uint64_t handle,
                                                             float global_z) {
    if (const auto st = check_write_gate(ctx, "set_node_global_z"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !std::isfinite(global_z)) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    (void)ui_->set_global_z_order(handle, global_z);
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        it->second.global_z = global_z;
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_node_cascade_color(const ArkModContext* ctx,
                                                                  uint64_t handle,
                                                                  bool enabled) {
    if (const auto st = check_write_gate(ctx, "set_node_cascade_color"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    (void)ui_->set_cascade_color(handle, enabled);
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        it->second.cascade_color = enabled;
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_sprite_flipped(const ArkModContext* ctx,
                                                              uint64_t handle,
                                                              bool flip_x,
                                                              bool flip_y) {
    if (const auto st = check_write_gate(ctx, "set_sprite_flipped"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    (void)ui_->set_sprite_flipped(handle, flip_x, flip_y);
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        it->second.flip_x = flip_x;
        it->second.flip_y = flip_y;
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_sprite_texture_rect(const ArkModContext* ctx,
                                                                   uint64_t handle,
                                                                   float x,
                                                                   float y,
                                                                   float w,
                                                                   float h) {
    if (const auto st = check_write_gate(ctx, "set_sprite_texture_rect"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(w) || !std::isfinite(h) || w < 0.0f || h < 0.0f) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    return ui_->set_sprite_texture_rect(handle, x, y, w, h) ? ARK_GRAPHICS_POST_OK
                                                            : ARK_GRAPHICS_POST_UNSUPPORTED;
}

ArkGraphicsPostStatus GraphicsPostService::set_sprite_uv_transform(const ArkModContext* ctx,
                                                                   uint64_t handle,
                                                                   float off_x,
                                                                   float off_y,
                                                                   float scale_x,
                                                                   float scale_y) {
    if (const auto st = check_write_gate(ctx, "set_sprite_uv_transform", nullptr, /*hot_path=*/true);
        st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !std::isfinite(off_x) || !std::isfinite(off_y) ||
        !std::isfinite(scale_x) || !std::isfinite(scale_y)) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;

    bool needs_uv_program = false;
    {
        std::lock_guard lock(mutex_);
        if (auto it = handles_.find(handle); it != handles_.end()) {
            it->second.uv_transform = {off_x, off_y, scale_x, scale_y};
            if (it->second.program_key.empty() &&
                (off_x != 0.0f || off_y != 0.0f || scale_x != 1.0f || scale_y != 1.0f)) {
                needs_uv_program = true;
            }
        }
    }
    if (ui_->has_native_cocos_nodes()) {
        if (void* raw = ui_->raw_node_of(handle)) {
            if (off_x != 0.0f || off_y != 0.0f || scale_x != 1.0f || scale_y != 1.0f) {
                apply_texture_wrap_mode(raw, ARK_TEX_WRAP_REPEAT);
            }
            if (needs_uv_program && shader_create_addr_) {
                if (!has_compiled_program(kUvTransformProgramKey)) {
                    (void)compile_custom_program(ctx, kUvTransformProgramKey, kUvTransformVertSrc, kUvTransformFragSrc);
                }
                (void)apply_program_to_handle(ctx, handle, kUvTransformProgramKey);
            }
            if (node_shader_state_addr_ && shader_set_vec4_addr_) {
                if (void* state = reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(raw)) {
                    StackGameString u("u_arkUvTransform");
                    const float v[4]{off_x, off_y, scale_x, scale_y};
                    reinterpret_cast<ShaderSetVec4Fn>(shader_set_vec4_addr_)(state, u.ptr(), v);
                }
            }
        }
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_clipping_params(const ArkModContext* ctx,
                                                               uint64_t handle,
                                                               bool inverted,
                                                               float alpha_threshold) {
    if (const auto st = check_write_gate(ctx, "set_clipping_params"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !std::isfinite(alpha_threshold) ||
        alpha_threshold < 0.0f || alpha_threshold > 1.0f) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    return ui_->set_clipping_params(handle, inverted, alpha_threshold) ? ARK_GRAPHICS_POST_OK
                                                                       : ARK_GRAPHICS_POST_UNSUPPORTED;
}

ArkGraphicsPostStatus GraphicsPostService::compile_custom_program(const ArkModContext* ctx,
                                                                  const char* key,
                                                                  const char* vert_src,
                                                                  const char* frag_src) {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "compile_custom_program", &mod_id); st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (!key || !key[0] || !frag_src || !frag_src[0]) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!track_owner(mod_id)) return ARK_GRAPHICS_POST_UNAVAILABLE;

    const std::string_view v_sv(vert_src ? vert_src : "");
    const std::string_view f_sv(frag_src);
    void* compiled = nullptr;
    if (ui_ && ui_->has_native_cocos_nodes() && shader_create_addr_) {
        compiled = compile_native_program(v_sv, f_sv);
        if (!compiled) return ARK_GRAPHICS_POST_COMPILE_FAILED;
    }

    void* prev_prog = nullptr;
    {
        std::lock_guard lock(mutex_);
        const std::string key_str(key);
        auto it = programs_.find(key_str);
        if (it == programs_.end() && programs_.size() >= kMaxCustomPrograms) {
            release_native_ref(compiled);
            return ARK_GRAPHICS_POST_LIMIT_EXCEEDED;
        }
        if (it != programs_.end() && it->second.native_program != compiled) {
            prev_prog = it->second.native_program;
        }
        programs_.insert_or_assign(key_str, CustomProgramRecord{
            std::string(mod_id),
            std::string(v_sv),
            std::string(f_sv),
            compiled,
        });
    }
    release_native_ref(prev_prog);
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::apply_program_to_handle(const ArkModContext* ctx,
                                                                   uint64_t handle,
                                                                   const char* key) {
    if (const auto st = check_write_gate(ctx, "apply_program_to_handle"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !key || !key[0]) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;

    void* native_prog = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto pit = programs_.find(key);
        if (pit == programs_.end()) return ARK_GRAPHICS_POST_NOT_FOUND;
        native_prog = pit->second.native_program;
        if (auto hit = handles_.find(handle); hit != handles_.end()) {
            hit->second.program_key = key;
        }
    }
    if (native_prog) {
        if (void* raw = ui_->raw_node_of(handle)) {
            if (!bindings::CocosNodeView(raw, bindings_.get()).try_set_gl_program(native_prog)) {
                return ARK_GRAPHICS_POST_UNAVAILABLE;
            }
            if (shader_refresh_addr_) {
                reinterpret_cast<ShaderRefreshFn>(shader_refresh_addr_)(native_prog);
            }
        }
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_handle_uniform_float(const ArkModContext* ctx,
                                                                    uint64_t handle,
                                                                    const char* uniform_name,
                                                                    float value) {
    if (const auto st = check_write_gate(ctx, "set_handle_uniform_float"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !uniform_name || !uniform_name[0] || !std::isfinite(value)) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (ui_->has_native_cocos_nodes() && node_shader_state_addr_ && shader_set_float_addr_) {
        void* raw = ui_->raw_node_of(handle);
        void* state = raw ? reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(raw) : nullptr;
        if (!state) return ARK_GRAPHICS_POST_UNAVAILABLE;
        StackGameString u(uniform_name);
        reinterpret_cast<ShaderSetFloatFn>(shader_set_float_addr_)(state, u.ptr(), value);
        return ARK_GRAPHICS_POST_OK;
    }
    (void)ui_->set_shader_float(handle, uniform_name, value);
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_handle_uniform_vec2(const ArkModContext* ctx,
                                                                   uint64_t handle,
                                                                   const char* uniform_name,
                                                                   float x,
                                                                   float y) {
    if (const auto st = check_write_gate(ctx, "set_handle_uniform_vec2"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !uniform_name || !uniform_name[0] ||
        !std::isfinite(x) || !std::isfinite(y)) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (ui_->has_native_cocos_nodes() && node_shader_state_addr_ && shader_set_vec2_addr_) {
        void* raw = ui_->raw_node_of(handle);
        void* state = raw ? reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(raw) : nullptr;
        if (!state) return ARK_GRAPHICS_POST_UNAVAILABLE;
        StackGameString u(uniform_name);
        const float v[2]{x, y};
        reinterpret_cast<ShaderSetVec2Fn>(shader_set_vec2_addr_)(state, u.ptr(), v);
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_handle_uniform_vec4(const ArkModContext* ctx,
                                                                   uint64_t handle,
                                                                   const char* uniform_name,
                                                                   float x,
                                                                   float y,
                                                                   float z,
                                                                   float w) {
    if (const auto st = check_write_gate(ctx, "set_handle_uniform_vec4"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !uniform_name || !uniform_name[0] ||
        !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(w)) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (ui_->has_native_cocos_nodes() && node_shader_state_addr_ && shader_set_vec4_addr_) {
        void* raw = ui_->raw_node_of(handle);
        void* state = raw ? reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(raw) : nullptr;
        if (!state) return ARK_GRAPHICS_POST_UNAVAILABLE;
        StackGameString u(uniform_name);
        const float v[4]{x, y, z, w};
        reinterpret_cast<ShaderSetVec4Fn>(shader_set_vec4_addr_)(state, u.ptr(), v);
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_handle_uniform_int(const ArkModContext* ctx,
                                                                  uint64_t handle,
                                                                  const char* uniform_name,
                                                                  int32_t value) {
    if (const auto st = check_write_gate(ctx, "set_handle_uniform_int"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !uniform_name || !uniform_name[0]) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (ui_->has_native_cocos_nodes() && node_shader_state_addr_ && shader_set_int_addr_) {
        void* raw = ui_->raw_node_of(handle);
        void* state = raw ? reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(raw) : nullptr;
        if (!state) return ARK_GRAPHICS_POST_UNAVAILABLE;
        StackGameString u(uniform_name);
        reinterpret_cast<ShaderSetIntFn>(shader_set_int_addr_)(state, u.ptr(), value);
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_handle_uniform_texture(const ArkModContext* ctx,
                                                                      uint64_t handle,
                                                                      const char* uniform_name,
                                                                      const char* vfs_path) {
    if (const auto st = check_write_gate(ctx, "set_handle_uniform_texture"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !uniform_name || !uniform_name[0] || !vfs_path || !vfs_path[0]) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (ui_->has_native_cocos_nodes() && node_shader_state_addr_ && shader_set_tex_addr_) {
        void* tex = load_texture_2d(vfs_path);
        if (!tex) return ARK_GRAPHICS_POST_NOT_FOUND;
        void* raw = ui_->raw_node_of(handle);
        void* state = raw ? reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(raw) : nullptr;
        if (!state) return ARK_GRAPHICS_POST_UNAVAILABLE;
        StackGameString u(uniform_name);
        reinterpret_cast<ShaderSetTexFn>(shader_set_tex_addr_)(state, u.ptr(), tex);
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::rasterize_rich_text_to_sprite(const ArkModContext* ctx,
                                                                         uint64_t handle,
                                                                         const ArkRichTextDesc* desc,
                                                                         uint32_t* out_pixel_w,
                                                                         uint32_t* out_pixel_h) {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "rasterize_rich_text_to_sprite", &mod_id, /*hot_path=*/true);
        st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (handle == kInvalidNodeHandle || !desc || desc->struct_size != sizeof(ArkRichTextDesc)) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;

    // Fast path: unchanged text_revision => zero heap allocations, zero rasterization work!
    std::shared_ptr<IRichTextRasterizer> raster;
    uint32_t wrap_mode = ARK_TEX_WRAP_CLAMP;
    {
        std::lock_guard lock(mutex_);
        if (auto it = handles_.find(handle); it != handles_.end()) {
            if (it->second.has_text_revision && it->second.last_text_revision == desc->text_revision) {
                if (out_pixel_w) *out_pixel_w = it->second.last_text_pixel_w;
                if (out_pixel_h) *out_pixel_h = it->second.last_text_pixel_h;
                return ARK_GRAPHICS_POST_OK;
            }
            wrap_mode = it->second.wrap_mode;
        }
        raster = rasterizer_;
    }
    if (!raster) return ARK_GRAPHICS_POST_UNAVAILABLE;

    RichTextBitmap bmp;
    if (!raster->rasterize(*desc, bmp) || bmp.width == 0 || bmp.height == 0) {
        return ARK_GRAPHICS_POST_UNAVAILABLE;
    }

    void* new_tex = upload_rgba_texture(bmp, wrap_mode);
    if (new_tex) {
        if (void* raw = ui_->raw_node_of(handle)) {
            const bindings::CocosSpriteView sv(raw, bindings_.get());
            sv.set_texture_vcall(new_tex);
            sv.set_texture_rect_vcall({0.0f, 0.0f, static_cast<float>(bmp.width), static_cast<float>(bmp.height)});
        }
    }
    (void)ui_->set_content_size(handle, static_cast<float>(bmp.width), static_cast<float>(bmp.height));

    const uint32_t out_w = bmp.width;
    const uint32_t out_h = bmp.height;
    void* old_tex = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto& rec = handles_[handle];
        if (rec.handle == kInvalidNodeHandle) {
            rec.handle = handle;
            rec.owner_mod_id = std::string(mod_id);
        }
        old_tex = rec.owned_texture;
        rec.owned_texture = new_tex;
        rec.has_text_revision = true;
        rec.last_text_revision = desc->text_revision;
        rec.last_text_pixel_w = out_w;
        rec.last_text_pixel_h = out_h;
        ++rec.text_rasterize_count;
        last_bitmaps_.insert_or_assign(handle, std::move(bmp));
    }
    release_native_ref(old_tex);
    total_text_rasterizations_.fetch_add(1u, std::memory_order_release);

    if (out_pixel_w) *out_pixel_w = out_w;
    if (out_pixel_h) *out_pixel_h = out_h;
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::register_renderer_recreated_callback(const ArkModContext* ctx,
                                                                                ArkRendererRecreatedFn cb,
                                                                                void* user_data,
                                                                                uint64_t* out_token) {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "register_renderer_recreated_callback", &mod_id);
        st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (!cb || !out_token) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!track_owner(mod_id)) return ARK_GRAPHICS_POST_UNAVAILABLE;

    {
        std::lock_guard lock(mutex_);
        const uint64_t tok = next_callback_token_++;
        renderer_callbacks_.push_back({tok, std::string(mod_id), cb, user_data, core::current_owner()});
        *out_token = tok;
    }
    install_native_renderer_listener();
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::unregister_renderer_recreated_callback(const ArkModContext* ctx,
                                                                                  uint64_t token) {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "unregister_renderer_recreated_callback", &mod_id);
        st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (token == 0) return ARK_GRAPHICS_POST_INVALID_ARG;
    std::lock_guard lock(mutex_);
    const size_t before = renderer_callbacks_.size();
    std::erase_if(renderer_callbacks_, [&](const RendererCallbackRecord& r) {
        return r.token == token && r.owner_mod_id == mod_id;
    });
    return renderer_callbacks_.size() != before ? ARK_GRAPHICS_POST_OK : ARK_GRAPHICS_POST_NOT_FOUND;
}

void GraphicsPostService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    std::vector<uint64_t> nodes_to_remove;
    std::vector<void*> refs_to_release;
    {
        std::lock_guard lock(mutex_);
        for (auto it = handles_.begin(); it != handles_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                nodes_to_remove.push_back(it->first);
                if (it->second.owned_texture) refs_to_release.push_back(it->second.owned_texture);
                last_bitmaps_.erase(it->first);
                it = handles_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = programs_.begin(); it != programs_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                if (it->second.native_program) refs_to_release.push_back(it->second.native_program);
                it = programs_.erase(it);
            } else {
                ++it;
            }
        }
        std::erase_if(renderer_callbacks_, [&](const RendererCallbackRecord& r) {
            return r.owner_mod_id == mod_id;
        });
    }
    // Reverse order removal preserves child-before-parent teardown invariants.
    std::sort(nodes_to_remove.begin(), nodes_to_remove.end(), std::greater<uint64_t>());
    if (ui_) {
        for (uint64_t h : nodes_to_remove) (void)ui_->remove_node(h);
    }
    for (void* r : refs_to_release) release_native_ref(r);
}

void GraphicsPostService::notify_renderer_recreated() {
    const uint64_t gen = renderer_generation_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    std::vector<RendererCallbackRecord> cbs;
    std::vector<void*> old_refs;
    {
        std::lock_guard lock(mutex_);
        if (ui_ && ui_->has_native_cocos_nodes() && shader_create_addr_) {
            for (auto& [_, prog] : programs_) {
                void* rebuilt = compile_native_program(prog.vert_src, prog.frag_src);
                if (rebuilt) {
                    if (prog.native_program) old_refs.push_back(prog.native_program);
                    prog.native_program = rebuilt;
                }
            }
            for (const auto& [h, rec] : handles_) {
                if (!rec.program_key.empty() && ui_) {
                    if (auto pit = programs_.find(rec.program_key); pit != programs_.end() && pit->second.native_program) {
                        if (void* raw = ui_->raw_node_of(h)) {
                            (void)bindings::CocosNodeView(raw, bindings_.get())
                                .try_set_gl_program(pit->second.native_program);
                        }
                    }
                }
            }
        }
        cbs = renderer_callbacks_;
    }
    for (void* r : old_refs) release_native_ref(r);
    for (const auto& r : cbs) {
        if (r.activation && !r.activation->active()) continue;
        core::OwnerScope scope(r.activation);
        if (r.cb) r.cb(gen, r.user_data);
    }
}

void GraphicsPostService::on_gameplay_exit() {
    std::vector<uint64_t> stale_handles;
    std::vector<void*> refs_to_release;
    {
        std::lock_guard lock(mutex_);
        write_latched_ = false;
        write_latched_run_id_ = 0;
        for (auto it = handles_.begin(); it != handles_.end();) {
            if (!ui_ || !ui_->is_valid(it->first)) {
                if (it->second.owned_texture) refs_to_release.push_back(it->second.owned_texture);
                last_bitmaps_.erase(it->first);
                stale_handles.push_back(it->first);
                it = handles_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (void* r : refs_to_release) release_native_ref(r);
}

std::optional<GraphicsPostHandleRecord> GraphicsPostService::inspect_handle(uint64_t handle) const {
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        return it->second;
    }
    return std::nullopt;
}

bool GraphicsPostService::has_compiled_program(std::string_view key) const {
    std::lock_guard lock(mutex_);
    return programs_.contains(std::string(key));
}

std::optional<RichTextBitmap> GraphicsPostService::last_rasterized_bitmap(uint64_t handle) const {
    std::lock_guard lock(mutex_);
    if (auto it = last_bitmaps_.find(handle); it != last_bitmaps_.end()) {
        return it->second;
    }
    return std::nullopt;
}

} // namespace ark::runtime
