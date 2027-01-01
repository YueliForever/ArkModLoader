#include "ark/core/trampoline_slot_pool.hpp"
#include "host/generated/ark_graphics_media_api.generated.hpp"
#include "graphics_service/graphics_media_service.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#include "ark/core/shadow_vtable_manager.hpp"
#include "ark/core/signature_resolver.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

static_assert(sizeof(ArkQuadVertex3D) == 24, "ArkQuadVertex3D must match Cocos2d-x V3F_C4B_T2F (24B)");

namespace {

using ShaderCreateFn     = void* (*)(const char* vsh_src, const char* fsh_src, bool with_vsh, bool flag);
constexpr const char* kDefaultSpriteVertexShader =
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
using ShaderCacheInstFn  = void* (*)();
using ShaderCacheFindFn  = void* (*)(void* cache, const bindings::GameStdString* key);
using NodeShaderStateFn  = void* (*)(void* node);
using ShaderSetFloatFn   = void (*)(void* state, const bindings::GameStdString* name, float val);
using ShaderSetVec2Fn    = void (*)(void* state, const bindings::GameStdString* name, const float* v2);
using ShaderSetVec4Fn    = void (*)(void* state, const bindings::GameStdString* name, const float* v4);
using ShaderSetTexFn     = void (*)(void* state, const bindings::GameStdString* name, void* tex);
using ShaderRefreshFn    = void (*)(void* program);
using DirectorInstFn     = void* (*)();
using TexCacheGetFn      = void* (*)(void* director);
using TexCacheLoadFn     = void* (*)(void* cache, const bindings::GameStdString* path);
using ScreenFxCreateFn   = void* (*)(uint32_t kind, uint32_t flags);
using RefRetainFn        = void (*)(void* ref);
using RefReleaseFn       = void (*)(void* ref);
using TrackDisplayHideFn = void (*)(void* track_layer);
using TrackDisplayShowFn = void (*)(void* track_layer, int32_t mode);
using TrackInfoMaskFn    = void (*)(void* ui_layer, bool masked);
using UiGroupOpacityFn   = void (*)(void* node, uint8_t opacity);
using GameplayFxRootFn   = void* (*)(void* game_scene);

struct StackGameString {
    std::string owned;
    bindings::GameStdString gs{};
    explicit StackGameString(std::string_view sv)
        : owned(sv), gs(bindings::GameStdString::make_borrowed(owned)) {}
    const bindings::GameStdString* ptr() const noexcept { return &gs; }
};

} // namespace

GraphicsMediaService::GraphicsMediaService(IUiBridgePort* ui,
                                           IGameplayPort* gameplay,
                                           core::ILogger* logger)
    : ui_(ui), gameplay_(gameplay), logger_(logger) {
    init_exported_api_table();
}

GraphicsMediaService::~GraphicsMediaService() {
    unbind();
}

void GraphicsMediaService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "GraphicsMedia", msg);
}

GraphicsMediaSignatureStatus GraphicsMediaService::verify_host_signatures(
    const core::IBinaryImage& image) const {
    using S = bindings::GraphicsMediaSignatures;
    using R = bindings::GameplayRewindSignatures;
    core::SignatureResolver sig(image);

    GraphicsMediaSignatureStatus st{};
    st.shader_core_ok = sig.verify_entry(S::kGLProgramCreate).has_value() &&
                        sig.verify_entry(S::kShaderCacheInstance).has_value() &&
                        sig.verify_entry(S::kShaderCacheFind).has_value() &&
                        sig.verify_entry(S::kNodeShaderState).has_value() &&
                        sig.verify_entry(S::kShaderRefresh).has_value();
    st.shader_uniforms_ok = sig.verify_entry(S::kShaderSetFloat).has_value() &&
                            sig.verify_entry(S::kShaderSetVec2).has_value() &&
                            sig.verify_entry(S::kShaderSetVec4).has_value() &&
                            sig.verify_entry(S::kShaderSetTexture).has_value();
    st.texture_cache_ok = sig.verify_entry(R::kDirectorGetInstance).has_value() &&
                          sig.verify_entry(S::kTextureCacheGet).has_value() &&
                          sig.verify_entry(S::kTextureCacheLoad).has_value();
    st.screen_fx_host_ok = sig.verify_entry(S::kScreenFxHostCreate).has_value();
    // A matching SpecialSceneVideoChallenge prologue says nothing about CCVideoLayer.
    core::RttiResolver rtti(image);
    if (rtti.build_index()) {
        const auto resolved = bindings::ResolvedBindings::from_image(image);
        st.video_factory_ok = bindings::VideoLayer::resolve(
            image, sig, &rtti, *resolved,
            sig.verify_entry(bindings::GameplayHotRebuildSignatures::kRefAutorelease).value_or(0)).ctor != 0;
    }
    st.presentation_controls_ok = sig.verify_entry(S::kTrackDisplayHide).has_value() &&
                                  sig.verify_entry(S::kTrackDisplayShow).has_value() &&
                                  sig.verify_entry(S::kTrackInfoMask).has_value() &&
                                  sig.verify_entry(S::kUiGroupOpacity).has_value() &&
                                  sig.verify_entry(S::kGameplayEffectRoot).has_value();
    return st;
}

void GraphicsMediaService::init_exported_api_table() {
    const auto graphics_media_is_ready = []() -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && svc->is_ready();
    };
    const auto graphics_media_compile_shader_source = [](const char* key, const char* src) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && key && src && svc->compile_shader_source(key, src);
    };
    const auto graphics_media_apply_shader_to_node = [](void* node, const char* key) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && node && key && svc->apply_shader_to_raw_node(node, key);
    };
    const auto graphics_media_apply_screen_shader = [](const char* key) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && key && svc->apply_screen_shader(key);
    };
    const auto graphics_media_clear_screen_shader = []() -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && svc->clear_screen_shader();
    };
    const auto graphics_media_set_node_uniform_float = [](void* node, const char* u, float v) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && node && u && svc->set_node_uniform_float(node, u, v);
    };
    const auto graphics_media_set_node_uniform_vec2 = [](void* node, const char* u, float x, float y) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && node && u && svc->set_node_uniform_vec2(node, u, x, y);
    };
    const auto graphics_media_set_node_uniform_vec4 = [](void* node, const char* u,
                                             float x, float y, float z, float w) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && node && u && svc->set_node_uniform_vec4(node, u, x, y, z, w);
    };
    const auto graphics_media_set_node_uniform_texture = [](void* node, const char* u, const char* path) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && node && u && path && svc->set_node_uniform_texture(node, u, path);
    };
    const auto graphics_media_set_screen_uniform_float = [](const char* u, float v) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && u && svc->set_screen_uniform_float(u, v);
    };
    const auto graphics_media_set_screen_uniform_vec2 = [](const char* u, float x, float y) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && u && svc->set_screen_uniform_vec2(u, x, y);
    };
    const auto graphics_media_set_screen_uniform_vec4 = [](const char* u, float x, float y, float z, float w) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && u && svc->set_screen_uniform_vec4(u, x, y, z, w);
    };
    const auto graphics_media_set_screen_uniform_texture = [](const char* u, const char* path) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && u && path && svc->set_screen_uniform_texture(u, path);
    };
    const auto graphics_media_set_sprite_quad_vertices = [](void* sp, const ArkQuadVertex3D verts[4]) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && sp && verts && svc->set_sprite_quad_vertices(sp, verts);
    };
    const auto graphics_media_get_sprite_quad_vertices = [](void* sp, ArkQuadVertex3D out[4]) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && sp && out && svc->get_sprite_quad_vertices(sp, out);
    };
    const auto graphics_media_play_video = [](const char* res_id, int32_t offset_ms) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && res_id && svc->play_video(res_id, offset_ms);
    };
    const auto graphics_media_set_track_display = [](bool vis) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && svc->set_track_display(vis);
    };
    const auto graphics_media_mask_song_info = [](bool masked) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && svc->mask_song_info(masked);
    };
    const auto graphics_media_set_ui_group_opacity = [](void* node, uint8_t op) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && node && svc->set_ui_group_opacity_raw(node, op);
    };
    const auto graphics_media_register_render_pass = [](const char* mod, ArkRenderPassStage st,
                                            int32_t prio, ArkRenderPassFn fn, void* ud) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return (svc && mod) ? svc->register_render_pass(mod, st, prio, fn, ud) : 0;
    };
    const auto graphics_media_unregister_render_pass = [](const char* mod, uint64_t h) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && mod && svc->unregister_render_pass(mod, h);
    };
    const auto graphics_media_unregister_mod = [](const char* mod) {
        if (auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get(); svc && mod) {
            svc->unregister_mod(mod);
        }
    };
    const auto graphics_media_play_video_on_node = [](const char* mod_id, uint64_t parent_handle,
                                          const char* resource_id, int32_t offset_ms,
                                          int32_t z_order) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        if (!svc || !mod_id || !mod_id[0] || !resource_id || !resource_id[0]) return kInvalidNodeHandle;
        return svc->play_video_on_node(mod_id, parent_handle, resource_id, offset_ms, z_order);
    };
    const auto graphics_media_apply_shader_to_handle = [](uint64_t node_handle, const char* key) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        return svc && key && node_handle != kInvalidNodeHandle && svc->apply_shader_to_handle(node_handle, key);
    };
    const auto graphics_media_get_capabilities_status = [](bool* out_video_ready, bool* out_shader_ready) -> bool {
        auto* svc = core::ServiceInstanceSlot<GraphicsMediaService>::get();
        if (!svc) return false;
        const auto st = svc->status();
        if (out_video_ready) *out_video_ready = st.video_ready;
        if (out_shader_ready) *out_shader_ready = st.shader_ready;
        return true;
    };

    exported_api_ = idl::make_ArkGraphicsMediaAPI(
        graphics_media_is_ready,
        graphics_media_compile_shader_source,
        graphics_media_apply_shader_to_node,
        graphics_media_apply_screen_shader,
        graphics_media_clear_screen_shader,
        graphics_media_set_node_uniform_float,
        graphics_media_set_node_uniform_vec2,
        graphics_media_set_node_uniform_vec4,
        graphics_media_set_node_uniform_texture,
        graphics_media_set_screen_uniform_float,
        graphics_media_set_screen_uniform_vec2,
        graphics_media_set_screen_uniform_vec4,
        graphics_media_set_screen_uniform_texture,
        graphics_media_set_sprite_quad_vertices,
        graphics_media_get_sprite_quad_vertices,
        graphics_media_play_video,
        graphics_media_set_track_display,
        graphics_media_mask_song_info,
        graphics_media_set_ui_group_opacity,
        graphics_media_register_render_pass,
        graphics_media_unregister_render_pass,
        graphics_media_unregister_mod,
        graphics_media_play_video_on_node,
        graphics_media_apply_shader_to_handle,
        graphics_media_get_capabilities_status);
}

bool GraphicsMediaService::bind_host(const core::IBinaryImage& image,
                                     core::ModBus* mod_bus,
                                     const core::RttiResolver* rtti) {
    bindings_.set_from_image(image);
    using S = bindings::GraphicsMediaSignatures;
    using R = bindings::GameplayRewindSignatures;
    using H = bindings::GameplayHotRebuildSignatures;
    core::SignatureResolver sig(image);
    auto v = [&](const core::VerifiedEntry& e) -> uintptr_t {
        auto hit = sig.verify_entry(e);
        return hit ? *hit : 0;
    };

    shader_create_addr_        = v(S::kGLProgramCreate);
    shader_cache_inst_addr_    = v(S::kShaderCacheInstance);
    shader_cache_find_addr_    = v(S::kShaderCacheFind);
    node_shader_state_addr_    = v(S::kNodeShaderState);
    shader_set_float_addr_     = v(S::kShaderSetFloat);
    shader_set_vec2_addr_      = v(S::kShaderSetVec2);
    shader_set_vec4_addr_      = v(S::kShaderSetVec4);
    shader_set_tex_addr_       = v(S::kShaderSetTexture);
    shader_refresh_addr_       = v(S::kShaderRefresh);
    director_inst_addr_        = v(R::kDirectorGetInstance);
    tex_cache_get_addr_        = v(S::kTextureCacheGet);
    sprite3d_create_file_addr_ = v(bindings::CocosFactorySignatures::kSprite3DCreateFile);
    tex_cache_load_addr_       = v(S::kTextureCacheLoad);
    screen_fx_host_create_addr_= v(S::kScreenFxHostCreate);
    ref_retain_addr_           = v(H::kRefRetain);
    ref_release_addr_          = v(H::kRefRelease);
    video_layer_ = image.supports_native_game_abi()
                       ? bindings::VideoLayer::resolve(image, sig, rtti, bindings_.get(), v(H::kRefAutorelease))
                       : bindings::VideoLayer{};
    file_utils_addr_ = v(bindings::CocosFactorySignatures::kFileUtilsGetInstance);
    track_display_hide_addr_   = v(S::kTrackDisplayHide);
    track_display_show_addr_   = v(S::kTrackDisplayShow);
    track_info_mask_addr_      = v(S::kTrackInfoMask);
    ui_group_opacity_addr_     = v(S::kUiGroupOpacity);
    gameplay_effect_root_addr_ = v(S::kGameplayEffectRoot);
    if (rtti) {
        if (const auto* sp = rtti->find_class("N7cocos2d6SpriteE")) sprite_vt_ = sp->vtable_vaddr;
        if (const auto* ds = rtti->find_class("DeformableSprite")) deformable_sprite_vt_ = ds->vtable_vaddr;
    }

    bound_ = (shader_create_addr_ != 0 && node_shader_state_addr_ != 0) ||
             (video_layer_.ctor != 0) || (ui_group_opacity_addr_ != 0);

    active_guard_.bind(this);
    mod_bus_ = mod_bus;
    if (mod_bus_) {
        idl::export_api(*mod_bus_, exported_api_);
    }

    log(ARK_LOG_INFO,
        "Bound GraphicsMediaService: shaders=" +
            std::string(shader_create_addr_ ? "1" : "0") +
            " screen_fx=" + (screen_fx_host_create_addr_ ? "1" : "0") +
            " video=" + (video_layer_.ctor ? "1" : "0") +
            " presentation=" + (ui_group_opacity_addr_ ? "1" : "0"));
    return bound_;
}

void GraphicsMediaService::unexport_from_mod_bus() {
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, exported_api_);
        mod_bus_ = nullptr;
    }
    active_guard_.reset();
}

void GraphicsMediaService::unbind() {
    unexport_from_mod_bus();
    (void)release_video_background(kInvalidNodeHandle);
    video_layer_ = {};
    file_utils_addr_ = 0;
    bound_ = false;
    std::vector<void*> to_release;
    {
        std::lock_guard lock(mutex_);
        if (ref_release_addr_) {
            for (const auto& [_, prog] : compiled_programs_) {
                if (prog) to_release.push_back(prog);
            }
        }
        compiled_programs_.clear();
        active_screen_shader_key_.clear();
        render_passes_.clear();
    }
    if (ref_release_addr_) {
        for (void* prog : to_release) {
            reinterpret_cast<RefReleaseFn>(ref_release_addr_)(prog);
        }
    }
}

GraphicsMediaStatus GraphicsMediaService::status() const {
    std::lock_guard lock(mutex_);
    GraphicsMediaStatus st{};
    st.bound = bound_;
    st.shader_ready = (shader_create_addr_ != 0 && shader_cache_inst_addr_ != 0 && node_shader_state_addr_ != 0);
    st.screen_fx_ready = st.shader_ready && screen_fx_host_create_addr_ != 0;
    st.video_ready = (video_layer_.ctor != 0);
    st.presentation_ready = (ui_group_opacity_addr_ != 0 && track_info_mask_addr_ != 0);
    st.compiled_shader_count = compiled_programs_.size();
    st.render_pass_count = render_passes_.size();
    return st;
}

void GraphicsMediaService::set_asset_reader(AssetReader reader) {
    std::lock_guard lock(mutex_);
    asset_reader_ = std::move(reader);
}

bool GraphicsMediaService::compile_shader_source(std::string_view key, std::string_view fragment_source) {
    if (key.empty() || fragment_source.empty()) return false;
    if (!shader_create_addr_ || !ref_retain_addr_ || !ref_release_addr_) return false;
    std::string src_owned(fragment_source);
    void* program = reinterpret_cast<ShaderCreateFn>(shader_create_addr_)(
        kDefaultSpriteVertexShader, src_owned.c_str(), true, false);
    if (!program) {
        log(ARK_LOG_WARN, "Dynamic GLSL shader compile failed for key '" + std::string(key) + "'");
        return false;
    }
    if (ref_retain_addr_) {
        reinterpret_cast<RefRetainFn>(ref_retain_addr_)(program);
    }
    void* prev_program = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto it = compiled_programs_.find(std::string(key));
        if (it != compiled_programs_.end()) prev_program = it->second;
        compiled_programs_[std::string(key)] = program;
    }
    if (prev_program && ref_release_addr_) {
        reinterpret_cast<RefReleaseFn>(ref_release_addr_)(prev_program);
    }
    return true;
}

bool GraphicsMediaService::compile_shader_file(std::string_view key, std::string_view vfs_path) {
    if (key.empty() || vfs_path.empty()) return false;
    AssetReader reader;
    {
        std::lock_guard lock(mutex_);
        const std::string key_str(key);
        if (compiled_programs_.contains(key_str)) {
            return true;
        }
        reader = asset_reader_;
    }
    if (!reader) return false;
    auto src = reader(vfs_path);
    if (!src || src->empty()) return false;
    return compile_shader_source(key, *src);
}

void* GraphicsMediaService::resolve_shader_program(std::string_view key) {
    if (key.empty()) return nullptr;
    {
        std::lock_guard lock(mutex_);
        if (auto it = compiled_programs_.find(std::string(key)); it != compiled_programs_.end()) {
            return it->second;
        }
    }
    if (shader_cache_inst_addr_ && shader_cache_find_addr_) {
        void* cache = reinterpret_cast<ShaderCacheInstFn>(shader_cache_inst_addr_)();
        if (cache) {
            StackGameString gs(key);
            return reinterpret_cast<ShaderCacheFindFn>(shader_cache_find_addr_)(cache, gs.ptr());
        }
    }
    return nullptr;
}

std::shared_ptr<void> GraphicsMediaService::retain_note_model(std::string_view path) {
    if (path.empty() || !sprite3d_create_file_addr_ || !ref_retain_addr_ || !ref_release_addr_) return {};
    using CreateFn = void* (*)(const bindings::GameStdString*);
    StackGameString file(path);
    void* model = reinterpret_cast<CreateFn>(sprite3d_create_file_addr_)(file.ptr());
    if (!model) return {};
    reinterpret_cast<RefRetainFn>(ref_retain_addr_)(model);
    return {model, reinterpret_cast<RefReleaseFn>(ref_release_addr_)};
}

std::shared_ptr<void> GraphicsMediaService::retain_note_texture(std::string_view path) {
    if (!ref_retain_addr_ || !ref_release_addr_) return {};
    void* texture = load_texture_2d(path);
    if (!texture) return {};
    reinterpret_cast<RefRetainFn>(ref_retain_addr_)(texture);
    return {texture, reinterpret_cast<RefReleaseFn>(ref_release_addr_)};
}

void* GraphicsMediaService::load_texture_2d(std::string_view vfs_path) {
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

bool GraphicsMediaService::apply_shader_to_raw_node(void* cocos_node, std::string_view key) {
    if (!cocos_node || key.empty()) return false;
    void* program = resolve_shader_program(key);
    if (!program) return false;
    if (!bindings::CocosNodeView(cocos_node, bindings_.get()).try_set_gl_program(program)) return false;
    if (shader_refresh_addr_) {
        reinterpret_cast<ShaderRefreshFn>(shader_refresh_addr_)(program);
    }
    return true;
}

bool GraphicsMediaService::apply_shader_to_handle(ArkNodeHandle handle, std::string_view key) {
    if (!ui_ || handle == kInvalidNodeHandle) return false;
    void* raw = ui_->raw_node_of(handle);
    return raw ? apply_shader_to_raw_node(raw, key) : false;
}

void* GraphicsMediaService::ensure_active_screen_fx_host() {
    if (!gameplay_ || !gameplay_->is_active()) return nullptr;
    void* scene = gameplay_->active_scene();
    if (!scene) return nullptr;
    const bindings::GameSceneView sv(scene, bindings_.get());
    void* host = sv.screen_fx_host().raw();
    if (!host && screen_fx_host_create_addr_) {
        host = reinterpret_cast<ScreenFxCreateFn>(screen_fx_host_create_addr_)(3u, 35056u);
        if (host) {
            sv.set_screen_fx_host(host);
            if (ref_retain_addr_) {
                reinterpret_cast<RefRetainFn>(ref_retain_addr_)(host);
            }
        }
    }
    return host;
}

bool GraphicsMediaService::apply_screen_shader(std::string_view key) {
    if (key.empty()) return false;
    void* host = ensure_active_screen_fx_host();
    if (!host) return false;
    if (!apply_shader_to_raw_node(host, key)) return false;
    std::lock_guard lock(mutex_);
    active_screen_shader_key_ = std::string(key);
    return true;
}

bool GraphicsMediaService::clear_screen_shader() {
    {
        std::lock_guard lock(mutex_);
        active_screen_shader_key_.clear();
    }
    if (!gameplay_ || !gameplay_->is_active()) return true;
    void* scene = gameplay_->active_scene();
    if (!scene) return true;
    const auto& b = bindings_.get();
    const auto host = bindings::GameSceneView(scene, b).screen_fx_host();
    if (!host) return true;
    // Restore Cocos2d-x default position-texture-color shader if cached
    if (void* def = resolve_shader_program("ShaderPositionTextureColor_noMVP")) {
        host.set_gl_program(def);
    }
    return true;
}

bool GraphicsMediaService::set_node_uniform_float(void* cocos_node, std::string_view uniform_name, float value) {
    if (!cocos_node || uniform_name.empty() || !std::isfinite(value) ||
        !node_shader_state_addr_ || !shader_set_float_addr_) {
        return false;
    }
    void* state = reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(cocos_node);
    if (!state) return false;
    StackGameString gs(uniform_name);
    reinterpret_cast<ShaderSetFloatFn>(shader_set_float_addr_)(state, gs.ptr(), value);
    return true;
}

bool GraphicsMediaService::set_node_uniform_vec2(void* cocos_node, std::string_view uniform_name, float x, float y) {
    if (!cocos_node || uniform_name.empty() || !std::isfinite(x) || !std::isfinite(y) ||
        !node_shader_state_addr_ || !shader_set_vec2_addr_) {
        return false;
    }
    void* state = reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(cocos_node);
    if (!state) return false;
    StackGameString gs(uniform_name);
    const float v[2]{x, y};
    reinterpret_cast<ShaderSetVec2Fn>(shader_set_vec2_addr_)(state, gs.ptr(), v);
    return true;
}

bool GraphicsMediaService::set_node_uniform_vec4(void* cocos_node, std::string_view uniform_name,
                                                 float x, float y, float z, float w) {
    if (!cocos_node || uniform_name.empty() || !std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(z) || !std::isfinite(w) ||
        !node_shader_state_addr_ || !shader_set_vec4_addr_) {
        return false;
    }
    void* state = reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(cocos_node);
    if (!state) return false;
    StackGameString gs(uniform_name);
    const float v[4]{x, y, z, w};
    reinterpret_cast<ShaderSetVec4Fn>(shader_set_vec4_addr_)(state, gs.ptr(), v);
    return true;
}

bool GraphicsMediaService::set_node_uniform_texture(void* cocos_node, std::string_view uniform_name,
                                                    std::string_view vfs_path) {
    if (!cocos_node || uniform_name.empty() || vfs_path.empty() ||
        !node_shader_state_addr_ || !shader_set_tex_addr_) {
        return false;
    }
    void* tex = load_texture_2d(vfs_path);
    if (!tex) return false;
    void* state = reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(cocos_node);
    if (!state) return false;
    StackGameString gs(uniform_name);
    reinterpret_cast<ShaderSetTexFn>(shader_set_tex_addr_)(state, gs.ptr(), tex);
    return true;
}

bool GraphicsMediaService::set_handle_uniform_float(ArkNodeHandle h, std::string_view u, float v) {
    void* raw = (ui_ && h != kInvalidNodeHandle) ? ui_->raw_node_of(h) : nullptr;
    return raw && set_node_uniform_float(raw, u, v);
}
bool GraphicsMediaService::set_handle_uniform_vec2(ArkNodeHandle h, std::string_view u, float x, float y) {
    void* raw = (ui_ && h != kInvalidNodeHandle) ? ui_->raw_node_of(h) : nullptr;
    return raw && set_node_uniform_vec2(raw, u, x, y);
}
bool GraphicsMediaService::set_handle_uniform_vec4(ArkNodeHandle h, std::string_view u,
                                                   float x, float y, float z, float w) {
    void* raw = (ui_ && h != kInvalidNodeHandle) ? ui_->raw_node_of(h) : nullptr;
    return raw && set_node_uniform_vec4(raw, u, x, y, z, w);
}
bool GraphicsMediaService::set_handle_uniform_texture(ArkNodeHandle h, std::string_view u, std::string_view p) {
    void* raw = (ui_ && h != kInvalidNodeHandle) ? ui_->raw_node_of(h) : nullptr;
    return raw && set_node_uniform_texture(raw, u, p);
}

bool GraphicsMediaService::set_screen_uniform_float(std::string_view u, float v) {
    void* host = ensure_active_screen_fx_host();
    return host && set_node_uniform_float(host, u, v);
}
bool GraphicsMediaService::set_screen_uniform_vec2(std::string_view u, float x, float y) {
    void* host = ensure_active_screen_fx_host();
    return host && set_node_uniform_vec2(host, u, x, y);
}
bool GraphicsMediaService::set_screen_uniform_vec4(std::string_view u, float x, float y, float z, float w) {
    void* host = ensure_active_screen_fx_host();
    return host && set_node_uniform_vec4(host, u, x, y, z, w);
}
bool GraphicsMediaService::set_screen_uniform_texture(std::string_view u, std::string_view p) {
    void* host = ensure_active_screen_fx_host();
    return host && set_node_uniform_texture(host, u, p);
}

bool GraphicsMediaService::set_sprite_quad_vertices(void* cocos_sprite, const ArkQuadVertex3D verts[4]) const {
    if (!cocos_sprite || !verts || (sprite_vt_ == 0 && deformable_sprite_vt_ == 0)) return false;
    const uintptr_t vt = reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(cocos_sprite));
    if ((sprite_vt_ == 0 || vt != sprite_vt_) &&
        (deformable_sprite_vt_ == 0 || vt != deformable_sprite_vt_)) {
        return false;
    }
    for (int i = 0; i < 4; ++i) {
        if (!std::isfinite(verts[i].x) || !std::isfinite(verts[i].y) || !std::isfinite(verts[i].z) ||
            !std::isfinite(verts[i].u) || !std::isfinite(verts[i].v)) {
            return false;
        }
    }
    std::memcpy(bindings::CocosSpriteView(cocos_sprite, bindings_.get()).quad_ptr(),
                verts, sizeof(ArkQuadVertex3D) * 4u);
    return true;
}

bool GraphicsMediaService::get_sprite_quad_vertices(void* cocos_sprite, ArkQuadVertex3D out_verts[4]) const {
    if (!cocos_sprite || !out_verts || (sprite_vt_ == 0 && deformable_sprite_vt_ == 0)) return false;
    const uintptr_t vt = reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(cocos_sprite));
    if ((sprite_vt_ == 0 || vt != sprite_vt_) &&
        (deformable_sprite_vt_ == 0 || vt != deformable_sprite_vt_)) {
        return false;
    }
    std::memcpy(out_verts,
                bindings::CocosSpriteView(cocos_sprite, bindings_.get()).quad_ptr(),
                sizeof(ArkQuadVertex3D) * 4u);
    return true;
}

bool GraphicsMediaService::set_handle_quad_vertices(ArkNodeHandle sprite_handle,
                                                    const ArkQuadVertex3D verts[4]) const {
    void* raw = (ui_ && sprite_handle != kInvalidNodeHandle) ? ui_->raw_node_of(sprite_handle) : nullptr;
    return raw && set_sprite_quad_vertices(raw, verts);
}

bool GraphicsMediaService::get_handle_quad_vertices(ArkNodeHandle sprite_handle,
                                                    ArkQuadVertex3D out_verts[4]) const {
    void* raw = (ui_ && sprite_handle != kInvalidNodeHandle) ? ui_->raw_node_of(sprite_handle) : nullptr;
    return raw && get_sprite_quad_vertices(raw, out_verts);
}

void* GraphicsMediaService::create_video_layer(std::string_view resource_id, int32_t offset_ms) {
    std::string path(resource_id);
    if (!video_layer_.ctor || path.empty()) return nullptr;
    if (path.front() != '/' && file_utils_addr_ && bindings::GameStdStringBridge::bound_delete_fn()) {
        void* files = reinterpret_cast<void* (*)()>(file_utils_addr_)();
        if (!files) return nullptr;
        using Resolve = bindings::GameStdString (*)(void*, const bindings::GameStdString*, bool);
        const auto resolve = bindings::CocosFileUtilsView(files, bindings_.get()).full_path_for_filename_fn<Resolve>();
        if (!resolve) return nullptr;
        StackGameString source(resource_id);
        auto full = resolve(files, source.ptr(), false);
        path.assign(full.view());
        bindings::GameStdStringBridge::destroy(&full);
    }
    try {
        void* node = video_layer_.create(path);
        if (!node) return nullptr;
        if (offset_ms > 0) video_layer_.seek(node, static_cast<float>(offset_ms) / 1000.0f);
        return node;
    } catch (...) {
        log(ARK_LOG_WARN, "Native video initialization failed");
        return nullptr;
    }
}

bool GraphicsMediaService::play_video(std::string_view resource_id, int32_t offset_ms) {
    if (resource_id.empty() || !video_layer_.ctor || !gameplay_ || !gameplay_->is_active()) {
        return false;
    }
    void* scene = gameplay_->active_scene();
    if (!scene) return false;
    void* video_node = create_video_layer(resource_id, offset_ms);
    if (!video_node) return false;

    const auto& b = bindings_.get();
    void* fx_root = gameplay_effect_root_addr_
        ? reinterpret_cast<GameplayFxRootFn>(gameplay_effect_root_addr_)(scene)
        : bindings::GameSceneView(scene, b).background_layer().raw();
    void* parent = fx_root ? fx_root : scene;
    auto** pvt = *reinterpret_cast<void***>(parent);
    if (!pvt) return false;
    bindings::CocosNodeView(parent, b).add_child(video_node, 1);
    if (bindings::CocosNodeView(video_node, b).get_parent() != parent) return false;
    video_layer_.play(video_node);
    return true;
}

ArkNodeHandle GraphicsMediaService::play_video_on_node(std::string_view mod_id, ArkNodeHandle parent,
                                                        std::string_view resource_id, int32_t offset_ms,
                                                        int z_order) {
    const auto handle = mount_video_node(mod_id, parent, resource_id, offset_ms, z_order);
    if (handle != kInvalidNodeHandle) {
        auto* video = ui_->raw_node_of(handle);
        if (!video_layer_.owns(video)) {
            (void)ui_->remove_node(handle);
            return kInvalidNodeHandle;
        }
        video_layer_.play(video);
    }
    return handle;
}

ArkNodeHandle GraphicsMediaService::mount_video_node(std::string_view mod_id, ArkNodeHandle parent,
                                                     std::string_view resource_id, int32_t offset_ms,
                                                     int z_order) {
    if (resource_id.empty() || !video_layer_.ctor || !ui_) return kInvalidNodeHandle;
    void* node = ui_->raw_node_of(parent);
    void* scene = ui_->owner_scene_of(parent);
    if (!node || !scene) return kInvalidNodeHandle;
    const auto& b = bindings_.get();
    auto** vtable = *reinterpret_cast<void***>(node);
    const size_t add_child_slot = b.cocos_node.add_child_z_order_slot;
    if (!vtable || !vtable[add_child_slot]) return kInvalidNodeHandle;

    void* video = create_video_layer(resource_id, offset_ms);
    if (!video) return kInvalidNodeHandle;
    const auto handle = ui_->wrap_mod_node(mod_id, video, scene, parent);
    if (handle == kInvalidNodeHandle) return handle;
    bindings::CocosNodeView(node, b).add_child(video, z_order);
    if (bindings::CocosNodeView(video, b).get_parent() != node) {
        (void)ui_->remove_node(handle);
        return kInvalidNodeHandle;
    }
    if (const auto mask = ui_->get_camera_mask(parent); mask && *mask) {
        (void)ui_->set_camera_mask(handle, *mask, true);
    }
    return handle;
}

bool GraphicsMediaService::is_video_background_ready() const noexcept {
    return ui_ && ui_->has_native_cocos_nodes() && video_layer_.ctor != 0;
}

bool GraphicsMediaService::compute_video_fit(ArkNodeHandle vh, ArkNodeHandle parent,
                                              float& out_x, float& out_y, float& out_scale) {
    if (!ui_ || !gameplay_ || parent == kInvalidNodeHandle || vh == kInvalidNodeHandle) return false;
    void* parent_raw = ui_->raw_node_of(parent);
    void* scene = gameplay_->active_scene();
    if (!parent_raw || !scene) return false;
    const auto& b = bindings_.get();
    const uint16_t mask = ui_->get_camera_mask(vh).value_or(0x0008u);
    if (mask == 0) return false;

    // Find the Cocos camera whose camera_flag matches the node's mask using BFS so direct
    // children of GameScene (where Cocos cameras live) are inspected first instead of burning
    // traversal budget inside TrackLayer's note subtree.
    void* cam_raw = nullptr;
    std::vector<ArkNodeHandle> queue;
    queue.reserve(64);
    const auto root_h = ui_->wrap_borrowed_node(scene, scene);
    if (root_h != kInvalidNodeHandle) queue.push_back(root_h);
    size_t head = 0;
    int budget = 2048;
    while (head < queue.size() && budget-- > 0 && !cam_raw) {
        const auto h = queue[head++];
        void* raw = ui_->raw_node_of(h);
        if (!raw) continue;
        void** vt = *reinterpret_cast<void***>(raw);
        if (vt) {
            auto ti = reinterpret_cast<const uintptr_t*>(vt[-1]);
            if (reinterpret_cast<uintptr_t>(ti) > 0x10000) {
                auto np = reinterpret_cast<const uintptr_t*>(ti[1]);
                if (reinterpret_cast<uintptr_t>(np) > 0x10000) {
                    const char* tn = reinterpret_cast<const char*>(np);
                    if (std::strcmp(tn, "N7cocos2d6CameraE") == 0 &&
                        bindings::CocosCameraView(raw, b).camera_flag() == mask) {
                        cam_raw = raw;
                        break;
                    }
                }
            }
        }
        for (auto ch : ui_->get_children(h)) queue.push_back(ch);
    }
    if (!cam_raw) return false;

    const auto size = ui_->get_content_size(vh);
    if (!size || !(size->x > 0.0f && size->y > 0.0f)) return false;
    const bindings::CocosCameraView cv(cam_raw, b);
    std::array<float, 16> vp{};
    if (cv.view_projection_dirty() == 0) {
        vp = cv.view_projection_mat4().values;
    } else {
        const auto p = cv.projection_mat4().values;
        const auto v = cv.view_mat4().values;
        for (int col = 0; col < 4; ++col) {
            for (int row = 0; row < 4; ++row) {
                vp[static_cast<size_t>(col * 4 + row)] =
                    p[0 * 4 + row] * v[static_cast<size_t>(col * 4 + 0)] +
                    p[1 * 4 + row] * v[static_cast<size_t>(col * 4 + 1)] +
                    p[2 * 4 + row] * v[static_cast<size_t>(col * 4 + 2)] +
                    p[3 * 4 + row] * v[static_cast<size_t>(col * 4 + 3)];
            }
        }
    }
    const auto m = bindings::CocosNodeView(parent_raw, b).get_node_to_world_transform().values;
    // Column-major C = VP * M on the local z = 0 plane.
    float c[16]{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) sum += vp[row + k * 4] * m[k + col * 4];
            c[row + col * 4] = sum;
        }
    }
    auto ndc = [&](float x, float y, float& ox, float& oy) {
        const float cx = c[0] * x + c[4] * y + c[12];
        const float cy = c[1] * x + c[5] * y + c[13];
        const float cw = c[3] * x + c[7] * y + c[15];
        if (!std::isfinite(cw) || std::fabs(cw) < 1e-6f) return false;
        ox = cx / cw;
        oy = cy / cw;
        return std::isfinite(ox) && std::isfinite(oy);
    };
    float x0 = 0, y0 = 0, xx = 0, xy = 0, yx = 0, yy = 0;
    if (!ndc(0, 0, x0, y0) || !ndc(1, 0, xx, xy) || !ndc(0, 1, yx, yy)) return false;
    const float a11 = xx - x0, a21 = xy - y0;
    const float a12 = yx - x0, a22 = yy - y0;
    const float det = a11 * a22 - a12 * a21;
    if (std::fabs(det) < 1e-12f) return false;
    const float px = (-x0 * a22 + y0 * a12) / det;
    const float py = (-a11 * y0 + a21 * x0) / det;
    const float sx_unit = std::hypot(a11, a21);
    const float sy_unit = std::hypot(a12, a22);
    if (!(sx_unit > 1e-9f && sy_unit > 1e-9f)) return false;
    const float s = std::max(2.0f / (size->x * sx_unit), 2.0f / (size->y * sy_unit));
    if (!std::isfinite(s) || !(s > 0.0f)) return false;
    out_x = px;
    out_y = py;
    out_scale = s;
    return true;
}

ArkNodeHandle GraphicsMediaService::attach_video_background(std::string_view mod_id,
                                                            std::string_view resource_id,
                                                            int32_t offset_ms,
                                                            bool hide_static_bg) {
    if (resource_id.empty() || !ui_) return kInvalidNodeHandle;
    // Release any previous video background cleanly before creating a replacement.
    (void)release_video_background(kInvalidNodeHandle);

    if (!gameplay_ || !gameplay_->is_active()) return kInvalidNodeHandle;
    // A missing background is transient. Never parent a video above the HUD.
    const auto bg_layer = gameplay_->background_layer_handle();
    const auto parent = bg_layer;
    if (parent == kInvalidNodeHandle || !ui_->is_valid(parent)) return kInvalidNodeHandle;

    if (!is_video_background_ready()) return kInvalidNodeHandle;
    // The first sync applies the source time including the offset exactly once.
    const ArkNodeHandle vh = mount_video_node(mod_id, parent, resource_id, 0, 0);
    if (vh == kInvalidNodeHandle) return vh;
    // Default to the background camera pass and sit just above the stock background
    // sprite (globalZ == 0). SceneControl Layer writes may adjust mask and global Z.
    (void)ui_->set_camera_mask(vh, 0x0008u, false);
    (void)ui_->set_global_z_order(vh, 1.0f);
    float fit_x = 0.0f, fit_y = 0.0f, fit_scale = 1.0f;
    const auto size = ui_->get_content_size(vh);
    if (!size || !(size->x > 0.0f && size->y > 0.0f)) {
        (void)ui_->remove_node(vh);
        return kInvalidNodeHandle;
    }
    const bool fitted = compute_video_fit(vh, parent, fit_x, fit_y, fit_scale);
    if (!fitted) {
        // Camera VP may still be uninitialized on frame 0; fall back to viewport cover sizing
        // and let sync_video_background refine via compute_video_fit once ready.
        Vec2f vp = ui_->get_content_size(parent).value_or(Vec2f{});
        if (!(vp.x > 0.0f && vp.y > 0.0f)) vp = gameplay_->win_size();
        if (!(vp.x > 0.0f && vp.y > 0.0f)) vp = Vec2f{1280.0f, 720.0f};
        fit_x = vp.x * 0.5f;
        fit_y = vp.y * 0.5f;
        fit_scale = std::max(vp.x / size->x, vp.y / size->y);
        if (!std::isfinite(fit_scale) || !(fit_scale > 0.0f)) fit_scale = 1.0f;
    }
    if (!ui_->set_anchor(vh, 0.5f, 0.5f) || !ui_->set_scale(vh, fit_scale, fit_scale) ||
        !ui_->set_position(vh, fit_x, fit_y)) {
        (void)ui_->remove_node(vh);
        return kInvalidNodeHandle;
    }
    video_fit_cs_w_ = size->x;
    video_fit_cs_h_ = size->y;
    video_fit_pos_x_ = fit_x;
    video_fit_pos_y_ = fit_y;
    video_fit_scale_ = fit_scale;
    video_fit_mask_ = fitted ? ui_->get_camera_mask(vh).value_or(0x0008u) : 0u;

    ArkNodeHandle hidden_bg = kInvalidNodeHandle;
    bool hidden_bg_orig_vis = true;
    bool hid_static = false;
    if (hide_static_bg && gameplay_ && gameplay_->active_scene()) {
        void* bimg_sp = bindings::GameSceneView(gameplay_->active_scene(), bindings_.get())
                            .background_layer().background_image().primary_sprite().raw();
        if (bimg_sp) {
            const ArkNodeHandle candidate = ui_->wrap_borrowed_node(bimg_sp, gameplay_->active_scene());
            if (candidate != kInvalidNodeHandle && candidate != vh && ui_->is_valid(candidate)) {
                hidden_bg_orig_vis = ui_->is_visible(candidate).value_or(true);
                if (ui_->set_visible(candidate, false)) {
                    hidden_bg = candidate;
                    hid_static = true;
                }
            }
        }
    }

    VideoBackgroundSessionState snap{};
    {
        std::lock_guard lock(mutex_);
        video_bg_ = {};
        video_bg_.active = true;
        video_bg_.video_handle = vh;
        video_bg_.resource_id = std::string(resource_id);
        video_bg_.owner_mod_id = std::string(mod_id);
        video_bg_.offset_ms = offset_ms;
        video_bg_.last_target_ms = std::max(0.0, static_cast<double>(offset_ms));
        video_bg_.playback_rate = 1.0f;
        video_bg_.paused = false;
        video_bg_.visible = true;
        video_bg_.color_rgba = 0xFFFFFFFFu;
        video_bg_.static_bg_hidden = hid_static;
        video_bg_.hidden_static_bg_handle = hidden_bg;
        video_bg_.hidden_static_bg_orig_vis = hidden_bg_orig_vis;
        snap = video_bg_;
    }
    if (gameplay_) {
        gameplay_->notify_video_background_ready(vh);
    }
    VideoSyncObserverFn obs;
    {
        std::lock_guard lock(mutex_);
        obs = test_video_sync_observer_;
    }
    if (obs) obs(snap);
    return vh;
}

bool GraphicsMediaService::sync_video_background(ArkNodeHandle video_handle,
                                                 double source_ms,
                                                 float rate,
                                                 int32_t offset_ms,
                                                 bool paused,
                                                 bool force_seek,
                                                 bool visible,
                                                 uint32_t color_rgba) {
    if (!ui_ || !std::isfinite(source_ms)) return false;
    const float clamped_rate = (std::isfinite(rate) && rate > 0.0f) ? std::clamp(rate, 0.05f, 4.0f) : 1.0f;
    const double target_ms = std::max(0.0, source_ms + static_cast<double>(offset_ms));

    if (!std::isfinite(rate) || rate <= 0.0f) return false;
    // Do not copy resource names or allocate on the frame path.
    VideoBackgroundSessionState previous{};
    {
        std::lock_guard lock(mutex_);
        previous.active = video_bg_.active;
        previous.video_handle = video_bg_.video_handle;
        previous.sync_count = video_bg_.sync_count;
        previous.last_target_ms = video_bg_.last_target_ms;
        previous.next_drift_check_ms = video_bg_.next_drift_check_ms;
        previous.paused = video_bg_.paused;
        previous.playback_rate = video_bg_.playback_rate;
    }
    const auto h = previous.video_handle;
    if (!previous.active || h == kInvalidNodeHandle ||
        (video_handle != kInvalidNodeHandle && video_handle != h) || !ui_->is_valid(h)) return false;
    const bool first = previous.sync_count == 0;
    // Small negative jitter from BGM DSP smoothing must not force hard decoder seeks;
    // explicit discontinuities set force_seek and sustained drift is corrected periodically.
    // A clamped preroll is one paused frame. Rewinding into it still seeks once.
    paused = paused || target_ms == 0.0;
    const bool jumped = target_ms == 0.0 ? !first && previous.last_target_ms > 0.0
                                        : force_seek || (!first && std::fabs(target_ms - previous.last_target_ms) > 120.0);
    const bool check_drift = !paused && !first && !previous.paused &&
                             target_ms >= previous.next_drift_check_ms;
    bool sought = false;
    if (!video_layer_.sync(ui_->raw_node_of(h), target_ms, clamped_rate, paused, jumped,
                           first, previous.paused, clamped_rate != previous.playback_rate,
                           check_drift, sought)) return false;
    if (auto parent = ui_->get_parent(h); parent != kInvalidNodeHandle) {
        const auto sz = ui_->get_content_size(h).value_or(Vec2f{});
        const uint16_t mask = ui_->get_camera_mask(h).value_or(video_fit_mask_);
        const bool pending_initial_fit = (video_fit_mask_ == 0u);
        const bool geom_changed = std::fabs(sz.x - video_fit_cs_w_) > 0.5f ||
                                  std::fabs(sz.y - video_fit_cs_h_) > 0.5f;
        if (sz.x > 0.0f && sz.y > 0.0f && (geom_changed || mask != video_fit_mask_)) {
            float fx = 0, fy = 0, fs = 0;
            if (compute_video_fit(h, parent, fx, fy, fs)) {
                const auto cur_sc = ui_->get_scale(h).value_or(Vec2f{1.0f, 1.0f});
                const auto cur_ps = ui_->get_position(h).value_or(Vec2f{video_fit_pos_x_, video_fit_pos_y_});
                const float base_fit = video_fit_scale_ > 1e-6f ? video_fit_scale_ : 1.0f;
                const float mul_x = cur_sc.x / base_fit;
                const float mul_y = cur_sc.y / base_fit;
                const float ok_mx = std::isfinite(mul_x) && mul_x > 0.0f ? mul_x : 1.0f;
                const float ok_my = std::isfinite(mul_y) && mul_y > 0.0f ? mul_y : 1.0f;
                const bool rescale = geom_changed || pending_initial_fit;
                const float new_sx = rescale ? fs * ok_mx : (cur_sc.x > 0 ? cur_sc.x : fs);
                const float new_sy = rescale ? fs * ok_my : (cur_sc.y > 0 ? cur_sc.y : fs);
                const float new_x = pending_initial_fit ? fx : (fx + (cur_ps.x - video_fit_pos_x_) * (fs / base_fit));
                const float new_y = pending_initial_fit ? fy : (fy + (cur_ps.y - video_fit_pos_y_) * (fs / base_fit));
                (void)ui_->set_scale(h, new_sx, new_sy);
                (void)ui_->set_position(h, new_x, new_y);
                video_fit_cs_w_ = sz.x;
                video_fit_cs_h_ = sz.y;
                video_fit_pos_x_ = new_x;
                video_fit_pos_y_ = new_y;
                video_fit_scale_ = new_sx;
                video_fit_mask_ = mask;
            }
        }
    }
    const auto r = static_cast<uint8_t>(color_rgba >> 24);
    const auto g = static_cast<uint8_t>(color_rgba >> 16);
    const auto b = static_cast<uint8_t>(color_rgba >> 8);
    const auto a = static_cast<uint8_t>(color_rgba);
    // CCVideoLayerAndroid draws its surface independently of Node opacity.
    // Keep the decoder clock running while the surface is transparent.
    visible = visible && a != 0;
    if (!ui_->set_visible(h, visible) || !ui_->set_color(h, {r, g, b}) || !ui_->set_opacity(h, a)) return false;

    VideoBackgroundSessionState snap{};
    VideoSyncObserverFn obs;
    {
        std::lock_guard lock(mutex_);
        if (!video_bg_.active || video_bg_.video_handle != h) return false;
        if (sought) ++video_bg_.seek_count;
        if (first || sought || check_drift || previous.paused) {
            const double interval = video_layer_.set_rate ? 100.0 : (sought ? 1500.0 : 500.0);
            video_bg_.next_drift_check_ms = target_ms + interval;
        }
        video_bg_.offset_ms = offset_ms;
        video_bg_.last_target_ms = target_ms;
        video_bg_.playback_rate = clamped_rate;
        video_bg_.paused = paused;
        video_bg_.visible = visible;
        video_bg_.color_rgba = color_rgba;
        ++video_bg_.sync_count;
        obs = test_video_sync_observer_;
        if (obs) snap = video_bg_;
    }
    if (obs) obs(snap);
    return true;
}

bool GraphicsMediaService::release_video_background(ArkNodeHandle video_handle) {
    ArkNodeHandle to_remove = kInvalidNodeHandle;
    ArkNodeHandle bg_to_restore = kInvalidNodeHandle;
    bool bg_orig_vis = true;
    {
        std::lock_guard lock(mutex_);
        if (!video_bg_.active) return false;
        if (video_handle != kInvalidNodeHandle && video_handle != video_bg_.video_handle) return false;
        to_remove = video_bg_.video_handle;
        if (video_bg_.static_bg_hidden) {
            bg_to_restore = video_bg_.hidden_static_bg_handle;
            bg_orig_vis = video_bg_.hidden_static_bg_orig_vis;
        }
        video_bg_ = {};
    }
    if (ui_) {
        if (to_remove != kInvalidNodeHandle && ui_->is_valid(to_remove)) {
            if (auto* node = ui_->raw_node_of(to_remove); video_layer_.owns(node)) video_layer_.pause(node);
            (void)ui_->remove_node(to_remove);
        }
        if (bg_to_restore != kInvalidNodeHandle && ui_->is_valid(bg_to_restore)) {
            (void)ui_->set_visible(bg_to_restore, bg_orig_vis);
        }
    }
    return true;
}

VideoBackgroundSessionState GraphicsMediaService::inspect_video_background() const {
    std::lock_guard lock(mutex_);
    return video_bg_;
}

void GraphicsMediaService::set_video_sync_observer_for_test(VideoSyncObserverFn fn) {
    std::lock_guard lock(mutex_);
    test_video_sync_observer_ = std::move(fn);
}

bool GraphicsMediaService::set_hud_visible(bool visible) {
    if (!ui_ || !gameplay_ || !gameplay_->is_active()) return false;
    const ArkNodeHandle hud = gameplay_->ui_layer_handle();
    return hud != kInvalidNodeHandle && ui_->set_visible(hud, visible);
}

bool GraphicsMediaService::set_health_visible(bool visible) {
    if (!ui_ || !gameplay_ || !gameplay_->is_active()) return false;
    const ArkNodeHandle hp = gameplay_->hp_bar_handle();
    return hp != kInvalidNodeHandle && ui_->set_visible(hp, visible);
}

bool GraphicsMediaService::set_track_visible(bool visible) {
    if (!ui_ || !gameplay_ || !gameplay_->is_active()) return false;
    const ArkNodeHandle track = gameplay_->track_layer_handle();
    return track != kInvalidNodeHandle && ui_->set_visible(track, visible);
}

bool GraphicsMediaService::set_track_display(bool visible) {
    if (!gameplay_ || !gameplay_->is_active()) return false;
    void* scene = gameplay_->active_scene();
    void* track = scene ? bindings::GameSceneView(scene, bindings_.get()).track_layer().raw() : nullptr;
    if (!track) return false;
    if (!visible && track_display_hide_addr_) {
        reinterpret_cast<TrackDisplayHideFn>(track_display_hide_addr_)(track);
        return true;
    }
    if (visible && track_display_show_addr_) {
        reinterpret_cast<TrackDisplayShowFn>(track_display_show_addr_)(track, 0);
        return true;
    }
    return set_track_visible(visible);
}

bool GraphicsMediaService::set_jacket_visible(bool visible) {
    if (!ui_ || !gameplay_ || !gameplay_->is_active()) return false;
    const ArkNodeHandle hud = gameplay_->ui_layer_handle();
    if (hud == kInvalidNodeHandle) return false;
    ArkNodeHandle jacket = ui_->find_child_recursive(hud, "jacketImage");
    if (jacket == kInvalidNodeHandle) {
        jacket = ui_->find_child_recursive(hud, "jacket");
    }
    return jacket != kInvalidNodeHandle && ui_->set_visible(jacket, visible);
}

bool GraphicsMediaService::mask_song_info(bool masked) {
    if (!track_info_mask_addr_ || !gameplay_ || !gameplay_->is_active()) return false;
    void* scene = gameplay_->active_scene();
    void* ui_layer = scene ? bindings::GameSceneView(scene, bindings_.get()).ui_layer().raw() : nullptr;
    if (!ui_layer) return false;
    reinterpret_cast<TrackInfoMaskFn>(track_info_mask_addr_)(ui_layer, masked);
    return true;
}

bool GraphicsMediaService::set_ui_group_opacity_raw(void* cocos_node, uint8_t opacity) {
    if (!cocos_node || !ui_group_opacity_addr_) return false;
    reinterpret_cast<UiGroupOpacityFn>(ui_group_opacity_addr_)(cocos_node, opacity);
    return true;
}

bool GraphicsMediaService::set_ui_group_opacity(ArkNodeHandle handle, uint8_t opacity) {
    void* raw = (ui_ && handle != kInvalidNodeHandle) ? ui_->raw_node_of(handle) : nullptr;
    return raw && set_ui_group_opacity_raw(raw, opacity);
}

uint64_t GraphicsMediaService::register_render_pass(std::string_view mod_id,
                                                    ArkRenderPassStage stage,
                                                    int32_t priority,
                                                    ArkRenderPassFn fn,
                                                    void* user_data) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_pass_handle_++;
    render_passes_.push_back({h, std::string(mod_id), stage, priority, fn, user_data});
    std::stable_sort(render_passes_.begin(), render_passes_.end(),
                     [](const RenderPassEntry& a, const RenderPassEntry& b) { return a.priority > b.priority; });
    return h;
}

bool GraphicsMediaService::unregister_render_pass(std::string_view mod_id, uint64_t handle) {
    if (handle == 0) return false;
    std::lock_guard lock(mutex_);
    const size_t before = render_passes_.size();
    std::erase_if(render_passes_, [&](const RenderPassEntry& e) {
        return core::same_owner(e.activation) && e.handle == handle && (mod_id.empty() || e.owner_mod_id == mod_id);
    });
    return render_passes_.size() != before;
}

size_t GraphicsMediaService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    bool release_vbg = false;
    size_t removed = 0;
    {
        std::lock_guard lock(mutex_);
        const size_t before = render_passes_.size();
        std::erase_if(render_passes_, [&](const RenderPassEntry& e) {
            return e.activation == core::current_owner() && e.owner_mod_id == mod_id;
        });
        removed = before - render_passes_.size();
        if (video_bg_.active && video_bg_.owner_mod_id == mod_id) {
            release_vbg = true;
        }
    }
    if (release_vbg) (void)release_video_background(kInvalidNodeHandle);
    return removed;
}

void GraphicsMediaService::dispatch_render_passes(ArkRenderPassStage stage, float dt) {
    std::vector<RenderPassEntry> snap;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : render_passes_) {
            if (e.stage == stage) snap.push_back(e);
        }
    }
    for (const auto& e : snap) {
        if (e.activation && !e.activation->active()) continue;
        core::OwnerScope scope(e.activation);
        if (e.fn) e.fn(stage, dt, e.user_data);
    }
}

void GraphicsMediaService::on_gameplay_exit() {
    (void)release_video_background(kInvalidNodeHandle);
    bool had_screen_shader = false;
    {
        std::lock_guard lock(mutex_);
        had_screen_shader = !active_screen_shader_key_.empty();
        active_screen_shader_key_.clear();
    }
    if (had_screen_shader) {
        (void)clear_screen_shader();
    }
}

} // namespace ark::runtime
