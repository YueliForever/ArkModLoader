/**
 * Standalone First-Party Live-Art & Multi-Backend Animation Extension (`ark.live_art`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY with zero links to any internal
 * ArkModLoader library. Exports ONLY the three frozen plugin entry symbols:
 * `ark_mod_min_api_version`, `ark_mod_init`, `ark_mod_shutdown`.
 */

#include "live_art_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace ark_live_art_ext {
namespace {

constexpr float kTwoPi = 6.28318530717958647692f;
constexpr uint32_t kTransformRotation3D = 1u;

constexpr const char* kAlphaVideoSbsFsh = R"GLSL(
#ifdef GL_ES
precision mediump float;
#endif
varying vec4 v_fragmentColor;
varying vec2 v_texCoord;
void main() {
    vec2 rgbUv = vec2(v_texCoord.x * 0.5, v_texCoord.y);
    vec2 aUv   = vec2(0.5 + v_texCoord.x * 0.5, v_texCoord.y);
    vec3 rgb   = texture2D(CC_Texture0, rgbUv).rgb;
    float a    = texture2D(CC_Texture0, aUv).r;
    gl_FragColor = vec4(rgb * v_fragmentColor.rgb, a * v_fragmentColor.a);
}
)GLSL";

constexpr const char* kAlphaVideoTbFsh = R"GLSL(
#ifdef GL_ES
precision mediump float;
#endif
varying vec4 v_fragmentColor;
varying vec2 v_texCoord;
void main() {
    vec2 rgbUv = vec2(v_texCoord.x, v_texCoord.y * 0.5);
    vec2 aUv   = vec2(v_texCoord.x, 0.5 + v_texCoord.y * 0.5);
    vec3 rgb   = texture2D(CC_Texture0, rgbUv).rgb;
    float a    = texture2D(CC_Texture0, aUv).r;
    gl_FragColor = vec4(rgb * v_fragmentColor.rgb, a * v_fragmentColor.a);
}
)GLSL";

using Sprite3DCreateFileFn = void* (*)(const void*);
using AccelOnSensorFn = void (*)(void*, void*, float, float, float, int64_t);

std::atomic<StandaloneLiveArtExtension*> g_ext{nullptr};
std::unique_ptr<StandaloneLiveArtExtension> g_owned_ext;

// ============================================================================
// C-ABI ModBus Trampolines ("ark:live_art" v1.1)
// ============================================================================

bool capi_is_ready(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && svc->is_ready();
}

void capi_get_tilt(ArkLiveArtTilt* out) {
    if (!out) return;
    auto* svc = g_ext.load(std::memory_order_acquire);
    *out = svc ? svc->current_tilt() : ArkLiveArtTilt{0.0f, 0.0f, 0.0f};
}

void capi_set_synthetic_tilt(float x, float y, float z, bool en) {
    if (auto* svc = g_ext.load(std::memory_order_acquire)) {
        svc->set_synthetic_tilt(x, y, z, en);
    }
}

void* capi_create_sprite_3d(const char* path) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return (svc && path) ? svc->create_sprite_3d_raw(path) : nullptr;
}

bool capi_register_backend(const char* mod, const ArkLiveArtBackendDriver* drv) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && mod && drv && svc->register_external_backend(mod, *drv);
}

bool capi_unregister_backend(const char* mod, const char* name) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && mod && name && svc->unregister_external_backend(mod, name);
}

void capi_unregister_mod(const char* mod) {
    if (auto* svc = g_ext.load(std::memory_order_acquire); svc && mod) {
        (void)svc->unregister_mod(mod);
    }
}

uint64_t capi_spawn_layered(const char* owner_mod_id, uint64_t parent_handle,
                            const ArkLiveArtSimpleSpawnSpec* spec) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !owner_mod_id || !spec) return 0;
    return svc->spawn_simple_layered(owner_mod_id, parent_handle, *spec);
}

bool capi_destroy_instance(const char* owner_mod_id, uint64_t art_handle) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && svc->destroy(owner_mod_id ? owner_mod_id : "", art_handle);
}

bool capi_set_expression(uint64_t art_handle, const char* expression_name) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && expression_name && svc->set_expression(art_handle, expression_name);
}

bool capi_trigger_motion(uint64_t art_handle, const char* motion_name, float intensity) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && motion_name && svc->trigger_motion(art_handle, motion_name, intensity);
}

const ArkLiveArtAPI kLiveArtApi = {
    ARK_LIVE_ART_API_VERSION,
    static_cast<uint32_t>(sizeof(ArkLiveArtAPI)),
    &capi_is_ready,
    &capi_get_tilt,
    &capi_set_synthetic_tilt,
    &capi_create_sprite_3d,
    &capi_register_backend,
    &capi_unregister_backend,
    &capi_unregister_mod,
    &capi_spawn_layered,
    &capi_destroy_instance,
    &capi_set_expression,
    &capi_trigger_motion,
};

constexpr ArkModMetadata kMetadata{
    "ark.live_art",
    "Ark Live-Art & Multi-Backend Animation Extension",
    "1.0.0",
    ARK_CAP_HUD_OVERLAY | ARK_CAP_NATIVE_HOOK | ARK_CAP_SONG_SELECT,
    0,
};

} // namespace

StandaloneLiveArtExtension* active_extension() noexcept {
    return g_ext.load(std::memory_order_acquire);
}

void StandaloneLiveArtExtension::log(ArkLogLevel level, std::string_view msg) const {
    sdk_.log(level, "LiveArt", msg);
}

bool StandaloneLiveArtExtension::init(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!sdk_.bind(ctx, host) || !sdk_.lifecycle() || !sdk_.lua()) return false;

    gameplay_ = sdk_.import_api<ArkGameplayAPI>(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                                ARK_GAMEPLAY_API_VERSION);
    ui_tree_ = sdk_.import_api<ArkUiTreeAPI>(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                             ARK_UI_TREE_API_VERSION);
    gfx_ = sdk_.import_api<ArkGraphicsMediaAPI>(ARK_GRAPHICS_MEDIA_API_MOD_ID, ARK_GRAPHICS_MEDIA_API_NAME,
                                                ARK_GRAPHICS_MEDIA_API_VERSION);
    services_ = sdk_.import_api<ArkRuntimeServicesAPI>(ARK_RUNTIME_SERVICES_API_MOD_ID,
                                                       ARK_RUNTIME_SERVICES_API_NAME,
                                                       ARK_RUNTIME_SERVICES_API_VERSION);

    if (sdk_.binding() && sdk_.binding()->query_symbol) {
        ArkVerifiedSymbolInfo sym{};
        if (sdk_.binding()->query_symbol(sdk_.ctx(), "Sprite3D::create()", &sym) && sym.verified) {
            sprite3d_create_addr_ = sym.resolved_addr;
        }
        sym = {};
        if (sdk_.binding()->query_symbol(sdk_.ctx(), "Sprite3D::create(modelPath)", &sym) && sym.verified) {
            sprite3d_create_file_addr_ = sym.resolved_addr;
        }
    }

    bound_ = true;

    const bool safe_mode = sdk_.is_safe_mode();
    const bool has_rtti = sdk_.hook() && sdk_.hook()->get_rtti_class_count &&
                          sdk_.hook()->get_rtti_class_count(sdk_.ctx()) > 0;
    const bool inline_ok = sdk_.hook() && sdk_.hook()->is_inline_hooking_available &&
                           sdk_.hook()->is_inline_hooking_available();
    if (!safe_mode && has_rtti && inline_ok && sdk_.binding() && sdk_.binding()->query_symbol) {
        ArkVerifiedSymbolInfo sym{};
        if (sdk_.binding()->query_symbol(sdk_.ctx(), "Cocos2dxAccelerometer::onSensorChanged", &sym) &&
            sym.verified && sym.has_prologue) {
            gyro_hook_ = sdk_.hook_inline(
                sym.rva, true, sym.expected_prologue,
                reinterpret_cast<void*>(&StandaloneLiveArtExtension::hook_accelerometer_on_sensor_changed),
                100);
            if (gyro_hook_) {
                next_accel_fn_.store(gyro_hook_.next_fn_slot(), std::memory_order_release);
                gyro_hook_installed_ = true;
                log(ARK_LOG_INFO, "Installed hardware tilt/gyroscope sensor hook");
            }
        }
    }

    if (services_ && services_->registry_add_host_capabilities) {
        std::vector<const char*> caps;
        if (sprite3d_create_file_addr_ != 0) caps.push_back("sprite3d");
        if (gyro_hook_installed_) caps.push_back("live_art_gyro");
        if (!caps.empty()) {
            (void)services_->registry_add_host_capabilities(caps.data(), caps.size());
        }
    }

    api_export_ = sdk_.export_api(ARK_LIVE_ART_API_NAME, ARK_LIVE_ART_API_VERSION,
                                  &kLiveArtApi, static_cast<uint32_t>(sizeof(ArkLiveArtAPI)));

    subs_.add(sdk_.on_scene_enter(&StandaloneLiveArtExtension::on_scene_enter_cb, this));
    subs_.add(sdk_.on_scene_exit(&StandaloneLiveArtExtension::on_scene_exit_cb, this));
    subs_.add(sdk_.on_frame_tick(&StandaloneLiveArtExtension::on_frame_tick_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_MOD_UNLOADED,
                                   &StandaloneLiveArtExtension::on_mod_unloaded_cb, this));

    (void)register_live_art_lua_bridge(sdk_.ctx(), sdk_.lua());
    log(ARK_LOG_INFO,
        "Bound standalone LiveArtExtension: sprite3d=" + std::string(sprite3d_create_file_addr_ ? "1" : "0"));
    return true;
}

void StandaloneLiveArtExtension::shutdown() {
    if (sdk_.bound()) {
        unregister_live_art_lua_bridge(sdk_.ctx(), sdk_.lua());
    }
    subs_.clear();
    gyro_hook_.reset();
    gyro_hook_installed_ = false;
    next_accel_fn_.store(nullptr, std::memory_order_release);
    api_export_.reset();

    std::vector<LiveArtInstance> old;
    {
        std::lock_guard lock(mutex_);
        old = std::move(instances_);
        instances_.clear();
        partner_bindings_.clear();
        external_backends_.clear();
        bound_ = false;
    }
    for (auto& inst : old) destroy_instance_internal(inst);

    gameplay_ = nullptr;
    ui_tree_ = nullptr;
    gfx_ = nullptr;
    services_ = nullptr;
    sdk_.reset();
}

void StandaloneLiveArtExtension::on_scene_enter_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandaloneLiveArtExtension*>(ud);
    if (!self || !ev || !ev->scene_name) return;
    const int32_t partner_id = (self->gameplay_ && self->gameplay_->get_selected_partner)
        ? self->gameplay_->get_selected_partner()
        : -1;
    self->on_scene_enter(ev->scene_name, ev->root_node_handle, partner_id);
}

void StandaloneLiveArtExtension::on_scene_exit_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandaloneLiveArtExtension*>(ud);
    if (!self || !ev) return;
    void* raw = (self->ui_tree_ && self->ui_tree_->raw_node_of) ? self->ui_tree_->raw_node_of(ev->root_node_handle) : nullptr;
    if (raw) self->on_scene_exit(raw);
}

void StandaloneLiveArtExtension::on_frame_tick_cb(float dt, void* ud) {
    if (auto* self = static_cast<StandaloneLiveArtExtension*>(ud)) {
        self->tick(dt);
    }
}

void StandaloneLiveArtExtension::on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneLiveArtExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_EVENT_TAG_MOD_UNLOADED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkModUnloadedEvent)) return;
    const auto* payload = static_cast<const ArkModUnloadedEvent*>(ev->payload_data);
    (void)self->unregister_mod(std::string_view(payload->mod_id, strnlen(payload->mod_id, sizeof(payload->mod_id))));
}

LiveArtStatus StandaloneLiveArtExtension::status() const {
    bool video_ready = false;
    bool shader_ready = false;
    if (gfx_ && gfx_->get_capabilities_status) {
        (void)gfx_->get_capabilities_status(&video_ready, &shader_ready);
    }
    std::lock_guard lock(mutex_);
    LiveArtStatus st{};
    st.bound = bound_;
    st.sprite3d_ready = (sprite3d_create_file_addr_ != 0);
    st.gyro_hook_installed = gyro_hook_installed_;
    st.alpha_video_ready = video_ready && shader_ready;
    st.active_instances = instances_.size();
    st.registered_external_backends = external_backends_.size();
    st.partner_bindings = partner_bindings_.size();
    st.tilt = use_synthetic_tilt_ ? synth_tilt_ : smooth_tilt_;
    return st;
}

void StandaloneLiveArtExtension::feed_sensor_accel(float ax, float ay, float az) {
    if (!std::isfinite(ax) || !std::isfinite(ay) || !std::isfinite(az)) return;
    constexpr float kInvG = 1.0f / 9.81f;
    std::lock_guard lock(mutex_);
    raw_tilt_.x = std::clamp(ay * kInvG, -1.0f, 1.0f);
    raw_tilt_.y = std::clamp(-ax * kInvG, -1.0f, 1.0f);
    raw_tilt_.z = std::clamp(az * kInvG, -1.0f, 1.0f);
}

void StandaloneLiveArtExtension::set_synthetic_tilt(float x, float y, float z, bool enabled) {
    std::lock_guard lock(mutex_);
    use_synthetic_tilt_ = enabled;
    synth_tilt_.x = std::isfinite(x) ? std::clamp(x, -1.0f, 1.0f) : 0.0f;
    synth_tilt_.y = std::isfinite(y) ? std::clamp(y, -1.0f, 1.0f) : 0.0f;
    synth_tilt_.z = std::isfinite(z) ? std::clamp(z, -1.0f, 1.0f) : 0.0f;
}

ArkLiveArtTilt StandaloneLiveArtExtension::current_tilt() const {
    std::lock_guard lock(mutex_);
    return use_synthetic_tilt_ ? synth_tilt_ : smooth_tilt_;
}

void* StandaloneLiveArtExtension::create_sprite_3d_raw(std::string_view model_vfs_path) const {
    if (model_vfs_path.empty() || !sprite3d_create_file_addr_ ||
        !services_ || !services_->init_game_std_string || !services_->destroy_game_std_string) {
        return nullptr;
    }
    alignas(8) uint8_t raw_str[24]{};
    if (!services_->init_game_std_string(raw_str, model_vfs_path.data(), model_vfs_path.size())) {
        return nullptr;
    }
    void* res = reinterpret_cast<Sprite3DCreateFileFn>(sprite3d_create_file_addr_)(raw_str);
    (void)services_->destroy_game_std_string(raw_str);
    return res;
}

void StandaloneLiveArtExtension::ensure_alpha_video_shaders() {
    if (alpha_shaders_compiled_ || !gfx_ || !gfx_->compile_shader_source) return;
    (void)gfx_->compile_shader_source("ark:alpha_video_sbs", kAlphaVideoSbsFsh);
    (void)gfx_->compile_shader_source("ark:alpha_video_tb", kAlphaVideoTbFsh);
    alpha_shaders_compiled_ = true;
}

void StandaloneLiveArtExtension::destroy_instance_internal(LiveArtInstance& inst) {
    if (inst.external_instance && inst.external_driver.destroy) {
        inst.external_driver.destroy(inst.external_instance, inst.external_driver.user_data);
        inst.external_instance = nullptr;
    }
    if (ui_tree_ && inst.root != kInvalidNodeHandle &&
        ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(inst.root)) {
        if (ui_tree_->remove_handle_node) (void)ui_tree_->remove_handle_node(inst.root);
    }
    inst.root = kInvalidNodeHandle;
}

uint64_t StandaloneLiveArtExtension::spawn_simple_layered(std::string_view mod_id, uint64_t parent,
                                                          const ArkLiveArtSimpleSpawnSpec& simple) {
    LiveArtSpec spec{};
    spec.backend = LiveArtBackendKind::LayeredRig;
    spec.x = simple.x;
    spec.y = simple.y;
    spec.scale_x = simple.scale_x;
    spec.scale_y = simple.scale_y;
    spec.z_order = simple.z_order;
    if (simple.parts && simple.part_count > 0) {
        spec.parts.reserve(simple.part_count);
        for (size_t i = 0; i < simple.part_count; ++i) {
            LiveArtPartSpec p{};
            if (simple.parts[i].id) p.id = simple.parts[i].id;
            if (simple.parts[i].texture) p.texture = simple.parts[i].texture;
            p.breath_amp_y = simple.parts[i].breath_amp_y;
            spec.parts.push_back(std::move(p));
        }
    }
    if (simple.expressions && simple.expression_count > 0) {
        for (size_t i = 0; i < simple.expression_count; ++i) {
            if (!simple.expressions[i].name || !simple.expressions[i].name[0]) continue;
            LiveArtExpressionOverride ov{};
            if (simple.expressions[i].part_id) ov.part_id = simple.expressions[i].part_id;
            if (simple.expressions[i].texture) ov.texture = simple.expressions[i].texture;
            spec.expressions[simple.expressions[i].name].push_back(std::move(ov));
        }
    }
    return spawn(mod_id, parent, spec);
}

uint64_t StandaloneLiveArtExtension::spawn(std::string_view mod_id, uint64_t parent, const LiveArtSpec& spec) {
    if (!ui_tree_ || parent == kInvalidNodeHandle ||
        !ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(parent)) {
        return 0;
    }

    const std::string mod_str(mod_id);
    uint64_t root = kInvalidNodeHandle;
    if (ui_tree_->is_ready && ui_tree_->is_ready() && ui_tree_->create_container_handle) {
        root = ui_tree_->create_container_handle(mod_str.c_str(), parent, spec.z_order);
    }
    if (root == kInvalidNodeHandle) {
        if (!spec.parts.empty() && !spec.parts[0].texture.empty() && ui_tree_->create_sprite_handle) {
            root = ui_tree_->create_sprite_handle(mod_str.c_str(), parent, spec.parts[0].texture.c_str(), spec.z_order);
        } else if (!spec.frames.empty() && ui_tree_->create_sprite_handle) {
            root = ui_tree_->create_sprite_handle(mod_str.c_str(), parent, spec.frames[0].c_str(), spec.z_order);
        } else if (ui_tree_->create_draw_node) {
            root = ui_tree_->create_draw_node(mod_str.c_str(), parent, spec.z_order);
        }
    }
    if (root == kInvalidNodeHandle) return 0;

    if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(root, spec.x, spec.y);
    if (ui_tree_->set_handle_scale) (void)ui_tree_->set_handle_scale(root, spec.scale_x, spec.scale_y);
    if (ui_tree_->set_handle_rotation) (void)ui_tree_->set_handle_rotation(root, spec.rotation);

    LiveArtInstance inst{};
    inst.owner_mod_id = mod_str;
    inst.owner_scene = ui_tree_->owner_scene_of ? ui_tree_->owner_scene_of(parent) : nullptr;
    inst.root = root;
    inst.spec = spec;

    if (spec.backend == LiveArtBackendKind::LayeredRig) {
        std::unordered_map<std::string, uint64_t> id_to_handle;
        for (const auto& p : spec.parts) {
            uint64_t part_parent = root;
            if (!p.parent_part.empty()) {
                if (auto it = id_to_handle.find(p.parent_part); it != id_to_handle.end()) {
                    part_parent = it->second;
                }
            }
            uint64_t ph = kInvalidNodeHandle;
            if (p.texture.empty()) {
                if (ui_tree_->create_container_handle) {
                    ph = ui_tree_->create_container_handle(mod_str.c_str(), part_parent, p.z_order);
                }
            } else if (ui_tree_->create_sprite_handle) {
                ph = ui_tree_->create_sprite_handle(mod_str.c_str(), part_parent, p.texture.c_str(), p.z_order);
            }
            if (ph == kInvalidNodeHandle) continue;
            if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(ph, p.x, p.y);
            if (ui_tree_->set_handle_anchor) (void)ui_tree_->set_handle_anchor(ph, p.anchor_x, p.anchor_y);
            if (ui_tree_->set_handle_scale) (void)ui_tree_->set_handle_scale(ph, p.scale_x, p.scale_y);
            if (ui_tree_->set_handle_rotation) (void)ui_tree_->set_handle_rotation(ph, p.rotation);
            if (ui_tree_->set_handle_opacity) (void)ui_tree_->set_handle_opacity(ph, p.opacity);

            LivePartState ps{};
            ps.spec = p;
            ps.handle = ph;
            ps.current_texture = p.texture;
            ps.blink_timer = p.blink_interval_s > 0.1f ? (p.blink_interval_s * 0.5f) : 0.0f;
            if (!p.id.empty()) id_to_handle[p.id] = ph;
            inst.parts.push_back(std::move(ps));
        }
    } else if (spec.backend == LiveArtBackendKind::FrameSequence) {
        if (!spec.frames.empty() && ui_tree_->create_sprite_handle) {
            inst.flipbook_sprite = ui_tree_->create_sprite_handle(mod_str.c_str(), root, spec.frames[0].c_str(), 0);
        }
    } else if (spec.backend == LiveArtBackendKind::Sprite3D) {
        void* raw_root = ui_tree_->raw_node_of ? ui_tree_->raw_node_of(root) : nullptr;
        void* s3d = create_sprite_3d_raw(spec.model_path);
        if (s3d && raw_root && inst.owner_scene && ui_tree_->add_child_raw && ui_tree_->wrap_mod_node) {
            (void)ui_tree_->add_child_raw(raw_root, s3d, 0);
            inst.sprite3d_handle = ui_tree_->wrap_mod_node(mod_str.c_str(), s3d, inst.owner_scene, root);
        }
    } else if (spec.backend == LiveArtBackendKind::AlphaVideo) {
        ensure_alpha_video_shaders();
        if (gfx_ && !spec.model_path.empty() && gfx_->play_video_on_node && gfx_->apply_shader_to_handle) {
            const uint64_t vid = gfx_->play_video_on_node(mod_str.c_str(), root, spec.model_path.c_str(), 0, 0);
            const char* shader_key = spec.alpha_video_top_bottom ? "ark:alpha_video_tb" : "ark:alpha_video_sbs";
            if (vid != kInvalidNodeHandle) {
                (void)gfx_->apply_shader_to_handle(vid, shader_key);
            } else {
                (void)gfx_->apply_shader_to_handle(root, shader_key);
            }
        }
    } else if (spec.backend == LiveArtBackendKind::ExternalPlugin) {
        ExternalBackendEntry drv_entry{};
        bool found = false;
        {
            std::lock_guard lock(mutex_);
            if (auto it = external_backends_.find(spec.external_backend_name); it != external_backends_.end()) {
                drv_entry = it->second;
                found = true;
            }
        }
        if (found && drv_entry.driver.create) {
            void* raw_root = ui_tree_->raw_node_of ? ui_tree_->raw_node_of(root) : nullptr;
            inst.external_instance = drv_entry.driver.create(
                raw_root, spec.model_path.c_str(), spec.config_json.c_str(), drv_entry.driver.user_data);
            inst.external_driver = drv_entry.driver;
        }
    }

    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    inst.handle = h;
    instances_.push_back(std::move(inst));
    return h;
}

bool StandaloneLiveArtExtension::destroy(std::string_view mod_id, uint64_t art_handle) {
    if (art_handle == 0) return false;
    std::optional<LiveArtInstance> removed;
    {
        std::lock_guard lock(mutex_);
        for (auto it = instances_.begin(); it != instances_.end(); ++it) {
            if (it->handle == art_handle && (mod_id.empty() || it->owner_mod_id == mod_id)) {
                removed = std::move(*it);
                instances_.erase(it);
                break;
            }
        }
    }
    if (!removed) return false;
    destroy_instance_internal(*removed);
    return true;
}

uint64_t StandaloneLiveArtExtension::root_node_of(uint64_t art_handle) const {
    std::lock_guard lock(mutex_);
    for (const auto& inst : instances_) {
        if (inst.handle == art_handle) return inst.root;
    }
    return kInvalidNodeHandle;
}

bool StandaloneLiveArtExtension::set_expression(uint64_t art_handle, std::string_view expression_name) {
    struct PartUpdate {
        uint64_t handle = kInvalidNodeHandle;
        std::string texture;
        bool has_visible = false;
        bool visible = true;
        bool has_opacity = false;
        uint8_t opacity = 255;
    };
    bool found = false;
    bool is_external = false;
    void* ext_inst = nullptr;
    ArkLiveArtBackendDriver ext_drv{};
    std::string expr_owned(expression_name);
    std::vector<PartUpdate> updates;

    {
        std::lock_guard lock(mutex_);
        for (auto& inst : instances_) {
            if (inst.handle != art_handle) continue;
            found = true;
            inst.active_expression = expr_owned;

            if (inst.spec.backend == LiveArtBackendKind::ExternalPlugin &&
                inst.external_instance && inst.external_driver.set_expression) {
                is_external = true;
                ext_inst = inst.external_instance;
                ext_drv = inst.external_driver;
                break;
            }

            for (auto& ps : inst.parts) {
                PartUpdate u;
                u.handle = ps.handle;
                if (!ps.spec.texture.empty() && ps.current_texture != ps.spec.texture) {
                    u.texture = ps.spec.texture;
                    ps.current_texture = ps.spec.texture;
                }
                u.has_visible = true;
                u.visible = true;
                u.has_opacity = true;
                u.opacity = ps.spec.opacity;
                updates.push_back(std::move(u));
            }
            auto eit = inst.spec.expressions.find(inst.active_expression);
            if (eit != inst.spec.expressions.end()) {
                for (const auto& ov : eit->second) {
                    for (size_t i = 0; i < inst.parts.size(); ++i) {
                        auto& ps = inst.parts[i];
                        if (ps.spec.id != ov.part_id) continue;
                        if (!ov.texture.empty()) {
                            updates[i].texture = ov.texture;
                            ps.current_texture = ov.texture;
                        }
                        if (ov.visible.has_value()) {
                            updates[i].has_visible = true;
                            updates[i].visible = *ov.visible;
                        }
                        if (ov.opacity.has_value()) {
                            updates[i].has_opacity = true;
                            updates[i].opacity = *ov.opacity;
                        }
                    }
                }
            }
            break;
        }
    }

    if (!found) return false;
    if (is_external) {
        return ext_drv.set_expression(ext_inst, expr_owned.c_str(), ext_drv.user_data);
    }
    if (ui_tree_ && ui_tree_->is_handle_valid) {
        for (const auto& u : updates) {
            if (!ui_tree_->is_handle_valid(u.handle)) continue;
            if (!u.texture.empty() && ui_tree_->set_handle_sprite_texture) {
                (void)ui_tree_->set_handle_sprite_texture(u.handle, u.texture.c_str());
            }
            if (u.has_visible && ui_tree_->set_handle_visible) {
                (void)ui_tree_->set_handle_visible(u.handle, u.visible);
            }
            if (u.has_opacity && ui_tree_->set_handle_opacity) {
                (void)ui_tree_->set_handle_opacity(u.handle, u.opacity);
            }
        }
    }
    return true;
}

bool StandaloneLiveArtExtension::trigger_motion(uint64_t art_handle, std::string_view motion_name, float intensity) {
    bool found = false;
    bool is_external = false;
    void* ext_inst = nullptr;
    ArkLiveArtBackendDriver ext_drv{};
    std::string motion_owned(motion_name);
    float clamped_intensity = 1.0f;

    {
        std::lock_guard lock(mutex_);
        for (auto& inst : instances_) {
            if (inst.handle != art_handle) continue;
            found = true;
            inst.active_motion = motion_owned;
            inst.motion_timer = 0.65f;
            clamped_intensity = std::clamp(std::isfinite(intensity) ? intensity : 1.0f, 0.1f, 3.0f);
            inst.motion_intensity = clamped_intensity;
            if (inst.spec.backend == LiveArtBackendKind::ExternalPlugin &&
                inst.external_instance && inst.external_driver.trigger_motion) {
                is_external = true;
                ext_inst = inst.external_instance;
                ext_drv = inst.external_driver;
            }
            break;
        }
    }
    if (!found) return false;
    if (is_external) {
        return ext_drv.trigger_motion(ext_inst, motion_owned.c_str(), clamped_intensity, ext_drv.user_data);
    }
    return true;
}

bool StandaloneLiveArtExtension::set_paused(uint64_t art_handle, bool paused) {
    std::lock_guard lock(mutex_);
    for (auto& inst : instances_) {
        if (inst.handle == art_handle) {
            inst.spec.paused = paused;
            return true;
        }
    }
    return false;
}

bool StandaloneLiveArtExtension::set_speed(uint64_t art_handle, float speed) {
    if (!std::isfinite(speed) || speed < 0.0f) return false;
    std::lock_guard lock(mutex_);
    for (auto& inst : instances_) {
        if (inst.handle == art_handle) {
            inst.spec.speed = std::clamp(speed, 0.0f, 10.0f);
            return true;
        }
    }
    return false;
}

bool StandaloneLiveArtExtension::set_transform(uint64_t art_handle, float x, float y,
                                               float scale_x, float scale_y, float rotation) {
    std::lock_guard lock(mutex_);
    for (auto& inst : instances_) {
        if (inst.handle != art_handle) continue;
        if (std::isfinite(x)) inst.spec.x = x;
        if (std::isfinite(y)) inst.spec.y = y;
        if (std::isfinite(scale_x)) inst.spec.scale_x = scale_x;
        if (std::isfinite(scale_y)) inst.spec.scale_y = scale_y;
        if (std::isfinite(rotation)) inst.spec.rotation = rotation;
        if (ui_tree_ && ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(inst.root)) {
            if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(inst.root, inst.spec.x, inst.spec.y);
            if (ui_tree_->set_handle_scale) (void)ui_tree_->set_handle_scale(inst.root, inst.spec.scale_x, inst.spec.scale_y);
            if (ui_tree_->set_handle_rotation) (void)ui_tree_->set_handle_rotation(inst.root, inst.spec.rotation);
        }
        return true;
    }
    return false;
}

uint64_t StandaloneLiveArtExtension::bind_background_character(std::string_view mod_id, int32_t partner_id,
                                                               bool hide_static_art, const LiveArtSpec& spec) {
    if (mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_handle_++;
    partner_bindings_.push_back({id, std::string(mod_id), partner_id, hide_static_art, spec});
    return id;
}

bool StandaloneLiveArtExtension::unbind_background_character(std::string_view mod_id, uint64_t binding_id) {
    if (binding_id == 0) return false;
    std::lock_guard lock(mutex_);
    const size_t before = partner_bindings_.size();
    std::erase_if(partner_bindings_, [&](const PartnerArtBinding& b) {
        return b.binding_id == binding_id && (mod_id.empty() || b.owner_mod_id == mod_id);
    });
    return partner_bindings_.size() != before;
}

void StandaloneLiveArtExtension::on_scene_enter(std::string_view scene_name, uint64_t scene_root,
                                                int32_t current_partner_id) {
    if (!ui_tree_ || scene_root == kInvalidNodeHandle) return;
    if (scene_name != "MainMenuScene" && scene_name != "SongSelectScene" &&
        scene_name != "PartnerSelectDialog") {
        return;
    }

    std::optional<PartnerArtBinding> matched;
    {
        std::lock_guard lock(mutex_);
        for (const auto& b : partner_bindings_) {
            if (b.partner_id == current_partner_id) {
                matched = b;
                break;
            }
        }
        if (!matched) {
            for (const auto& b : partner_bindings_) {
                if (b.partner_id < 0) {
                    matched = b;
                    break;
                }
            }
        }
    }
    if (!matched) return;

    void* raw_scene = ui_tree_->raw_node_of ? ui_tree_->raw_node_of(scene_root) : nullptr;
    if (!raw_scene || !ui_tree_->find_by_rtti || !ui_tree_->wrap_borrowed_node) return;
    void* bg_char = ui_tree_->find_by_rtti(raw_scene, "BackgroundCharacter", 6);
    if (!bg_char) return;

    const uint64_t bg_h = ui_tree_->wrap_borrowed_node(bg_char, raw_scene);
    if (matched->hide_static_art && ui_tree_->get_handle_children && ui_tree_->set_handle_visible) {
        const size_t n = ui_tree_->get_handle_children(bg_h, nullptr, 0);
        if (n > 0) {
            std::vector<uint64_t> children(n);
            const size_t got = ui_tree_->get_handle_children(bg_h, children.data(), children.size());
            for (size_t i = 0; i < std::min(got, children.size()); ++i) {
                (void)ui_tree_->set_handle_visible(children[i], false);
            }
        }
    }
    (void)spawn(matched->owner_mod_id, bg_h, matched->spec);
}

void StandaloneLiveArtExtension::on_scene_exit(void* scene_ptr) {
    if (!scene_ptr) return;
    std::vector<LiveArtInstance> dead;
    {
        std::lock_guard lock(mutex_);
        for (auto it = instances_.begin(); it != instances_.end();) {
            if (it->owner_scene == scene_ptr) {
                dead.push_back(std::move(*it));
                it = instances_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& d : dead) destroy_instance_internal(d);
}

bool StandaloneLiveArtExtension::register_external_backend(std::string_view mod_id,
                                                           const ArkLiveArtBackendDriver& driver) {
    if (mod_id.empty() || !driver.backend_name || !driver.backend_name[0] || !driver.create) {
        return false;
    }
    std::lock_guard lock(mutex_);
    ExternalBackendEntry entry{};
    entry.owner_mod_id = std::string(mod_id);
    entry.name = driver.backend_name;
    entry.driver = driver;
    external_backends_[entry.name] = std::move(entry);
    log(ARK_LOG_INFO, "Registered external live-art backend '" + std::string(driver.backend_name) +
                          "' from mod '" + std::string(mod_id) + "'");
    return true;
}

bool StandaloneLiveArtExtension::unregister_external_backend(std::string_view mod_id,
                                                             std::string_view backend_name) {
    if (backend_name.empty()) return false;
    std::vector<LiveArtInstance> orphaned;
    {
        std::lock_guard lock(mutex_);
        auto it = external_backends_.find(std::string(backend_name));
        if (it == external_backends_.end()) return false;
        if (!mod_id.empty() && it->second.owner_mod_id != mod_id) return false;
        external_backends_.erase(it);
        for (auto iit = instances_.begin(); iit != instances_.end();) {
            if (iit->spec.backend == LiveArtBackendKind::ExternalPlugin &&
                iit->spec.external_backend_name == backend_name) {
                orphaned.push_back(std::move(*iit));
                iit = instances_.erase(iit);
            } else {
                ++iit;
            }
        }
    }
    for (auto& inst : orphaned) destroy_instance_internal(inst);
    return true;
}

std::vector<std::string> StandaloneLiveArtExtension::list_external_backends() const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    out.reserve(external_backends_.size());
    for (const auto& [name, _] : external_backends_) out.push_back(name);
    std::sort(out.begin(), out.end());
    return out;
}

void StandaloneLiveArtExtension::tick(float dt) {
    if (!std::isfinite(dt) || dt <= 0.0f) return;
    const float clamped_dt = std::min(dt, 0.1f);

    struct PendingTextureSwap {
        uint64_t handle = kInvalidNodeHandle;
        std::string texture;
    };
    struct PendingExternalUpdate {
        void* instance = nullptr;
        ArkLiveArtBackendDriver driver{};
        float step = 0.0f;
    };
    std::vector<LiveArtInstance> dead_instances;
    std::vector<PendingTextureSwap> tex_swaps;
    std::vector<PendingExternalUpdate> ext_updates;
    ArkLiveArtTilt tilt{};

    {
        std::lock_guard lock(mutex_);
        const float alpha = 1.0f - std::exp(-clamped_dt * 8.0f);
        smooth_tilt_.x += (raw_tilt_.x - smooth_tilt_.x) * alpha;
        smooth_tilt_.y += (raw_tilt_.y - smooth_tilt_.y) * alpha;
        smooth_tilt_.z += (raw_tilt_.z - smooth_tilt_.z) * alpha;
        tilt = use_synthetic_tilt_ ? synth_tilt_ : smooth_tilt_;

        for (auto it = instances_.begin(); it != instances_.end();) {
            auto& inst = *it;
            if (!ui_tree_ || !ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(inst.root)) {
                dead_instances.push_back(std::move(inst));
                it = instances_.erase(it);
                continue;
            }
            ++it;

            if (inst.spec.paused) continue;
            const float step = clamped_dt * inst.spec.speed;
            inst.elapsed += step;

            float spring_scale = 0.0f;
            float spring_rot = 0.0f;
            if (inst.motion_timer > 0.0f) {
                inst.motion_timer = std::max(0.0f, inst.motion_timer - clamped_dt);
                const float p = 1.0f - (inst.motion_timer / 0.65f);
                const float env = std::exp(-p * 5.0f) * std::sin(p * kTwoPi * 2.2f);
                spring_scale = env * 0.045f * inst.motion_intensity;
                spring_rot = env * 4.5f * inst.motion_intensity;
            }

            const float root_px = inst.spec.x + tilt.x * inst.spec.parallax_x;
            const float root_py = inst.spec.y + tilt.y * inst.spec.parallax_y;
            if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(inst.root, root_px, root_py);
            if (ui_tree_->set_handle_scale) {
                (void)ui_tree_->set_handle_scale(inst.root,
                                                 inst.spec.scale_x * (1.0f + spring_scale),
                                                 inst.spec.scale_y * (1.0f - spring_scale * 0.7f));
            }
            if (ui_tree_->set_handle_rotation) {
                (void)ui_tree_->set_handle_rotation(inst.root, inst.spec.rotation + spring_rot);
            }

            if (inst.spec.backend == LiveArtBackendKind::LayeredRig) {
                for (auto& ps : inst.parts) {
                    if (!ui_tree_->is_handle_valid(ps.handle)) continue;
                    const auto& sp = ps.spec;
                    const float breath = std::sin(inst.elapsed * kTwoPi * sp.breath_freq_hz + sp.phase);
                    const float flt_x = std::cos(inst.elapsed * kTwoPi * sp.float_freq_hz + sp.phase);
                    const float flt_y = std::sin(inst.elapsed * kTwoPi * sp.float_freq_hz + sp.phase);
                    const float sway = std::sin(inst.elapsed * kTwoPi * sp.sway_freq_hz + sp.phase);

                    const float px = sp.x + flt_x * sp.float_amp_x + tilt.x * sp.parallax_x;
                    const float py = sp.y + breath * sp.breath_amp_y + flt_y * sp.float_amp_y + tilt.y * sp.parallax_y;
                    const float sy = sp.scale_y * (1.0f + breath * sp.breath_scale_y);
                    const float rot = sp.rotation + sway * sp.sway_rot_deg;

                    if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(ps.handle, px, py);
                    if (ui_tree_->set_handle_scale) (void)ui_tree_->set_handle_scale(ps.handle, sp.scale_x, sy);
                    if (ui_tree_->set_handle_rotation) (void)ui_tree_->set_handle_rotation(ps.handle, rot);
                    if (ui_tree_->set_handle_skew && std::fabs(sp.sway_skew_x) > 0.001f) {
                        (void)ui_tree_->set_handle_skew(ps.handle, sway * sp.sway_skew_x, 0.0f);
                    }

                    if (sp.blink_interval_s > 0.1f && !sp.blink_texture.empty()) {
                        ps.blink_timer += step;
                        if (!ps.blinking && ps.blink_timer >= sp.blink_interval_s) {
                            ps.blinking = true;
                            ps.blink_timer = 0.0f;
                            tex_swaps.push_back({ps.handle, sp.blink_texture});
                        } else if (ps.blinking && ps.blink_timer >= sp.blink_duration_s) {
                            ps.blinking = false;
                            ps.blink_timer = 0.0f;
                            tex_swaps.push_back({ps.handle, ps.current_texture});
                        }
                    }
                }
            } else if (inst.spec.backend == LiveArtBackendKind::FrameSequence) {
                if (inst.spec.frames.size() > 1 && inst.spec.fps > 0.01f &&
                    ui_tree_->is_handle_valid(inst.flipbook_sprite)) {
                    inst.flipbook_accum += step * inst.spec.fps;
                    if (inst.flipbook_accum >= 1.0f) {
                        const size_t adv = static_cast<size_t>(inst.flipbook_accum);
                        inst.flipbook_accum -= static_cast<float>(adv);
                        const size_t n = inst.spec.frames.size();
                        if (inst.spec.ping_pong && n > 2) {
                            const size_t cycle = (n - 1) * 2;
                            const size_t pos = (inst.flipbook_frame + adv) % cycle;
                            inst.flipbook_frame = pos;
                            const size_t idx = (pos < n) ? pos : (cycle - pos);
                            tex_swaps.push_back({inst.flipbook_sprite, inst.spec.frames[idx]});
                        } else {
                            size_t next = inst.flipbook_frame + adv;
                            if (inst.spec.loop) next %= n;
                            else next = std::min(next, n - 1);
                            if (next != inst.flipbook_frame) {
                                inst.flipbook_frame = next;
                                tex_swaps.push_back({inst.flipbook_sprite, inst.spec.frames[next]});
                            }
                        }
                    }
                }
            } else if (inst.spec.backend == LiveArtBackendKind::Sprite3D) {
                if (inst.sprite3d_handle != kInvalidNodeHandle &&
                    ui_tree_->is_handle_valid(inst.sprite3d_handle) &&
                    ui_tree_->set_handle_transform_3d) {
                    (void)ui_tree_->set_handle_transform_3d(
                        inst.sprite3d_handle, kTransformRotation3D,
                        tilt.y * inst.spec.gyro_rot_x_deg,
                        inst.elapsed * inst.spec.spin_y_deg_per_sec + tilt.x * inst.spec.gyro_rot_y_deg,
                        spring_rot);
                }
            } else if (inst.spec.backend == LiveArtBackendKind::ExternalPlugin) {
                if (inst.external_instance && inst.external_driver.update) {
                    ext_updates.push_back({inst.external_instance, inst.external_driver, step});
                }
            }
        }
    }

    for (auto& dead : dead_instances) {
        if (dead.external_instance && dead.external_driver.destroy) {
            dead.external_driver.destroy(dead.external_instance, dead.external_driver.user_data);
        }
    }
    if (ui_tree_ && ui_tree_->is_handle_valid && ui_tree_->set_handle_sprite_texture) {
        for (const auto& sw : tex_swaps) {
            if (!sw.texture.empty() && ui_tree_->is_handle_valid(sw.handle)) {
                (void)ui_tree_->set_handle_sprite_texture(sw.handle, sw.texture.c_str());
            }
        }
    }
    for (const auto& eu : ext_updates) {
        eu.driver.update(eu.instance, eu.step, &tilt, eu.driver.user_data);
    }
}

size_t StandaloneLiveArtExtension::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    std::vector<LiveArtInstance> removed;
    size_t count = 0;
    {
        std::lock_guard lock(mutex_);
        std::vector<std::string> removed_backends;
        for (auto it = external_backends_.begin(); it != external_backends_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                removed_backends.push_back(it->first);
                it = external_backends_.erase(it);
                ++count;
            } else {
                ++it;
            }
        }
        for (auto it = instances_.begin(); it != instances_.end();) {
            const bool uses_dead_backend =
                it->spec.backend == LiveArtBackendKind::ExternalPlugin &&
                std::find(removed_backends.begin(), removed_backends.end(),
                          it->spec.external_backend_name) != removed_backends.end();
            if (it->owner_mod_id == mod_id || uses_dead_backend) {
                removed.push_back(std::move(*it));
                it = instances_.erase(it);
                ++count;
            } else {
                ++it;
            }
        }
        count += std::erase_if(partner_bindings_, [&](const PartnerArtBinding& b) {
            return b.owner_mod_id == mod_id;
        });
    }
    for (auto& inst : removed) destroy_instance_internal(inst);
    return count;
}

void StandaloneLiveArtExtension::hook_accelerometer_on_sensor_changed(void* env, void* thiz,
                                                                      float x, float y, float z,
                                                                      int64_t timestamp) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (svc) svc->feed_sensor_accel(x, y, z);
    void* const* next_slot = svc ? svc->next_accel_fn_.load(std::memory_order_acquire) : nullptr;
    void* next_fn = next_slot ? *next_slot : nullptr;
    if (next_fn) {
        reinterpret_cast<AccelOnSensorFn>(next_fn)(env, thiz, x, y, z, timestamp);
    }
}

} // namespace ark_live_art_ext

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version(void) {
    return ARK_API_VERSION_PACKED;
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx,
                                        const ArkHostAPI* host,
                                        const ArkModMetadata** out_meta) {
    if (!ctx || !host || !out_meta ||
        !ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) ||
        !host->import_mod_api || !host->export_mod_api) {
        return false;
    }

    auto inst = std::make_unique<ark_live_art_ext::StandaloneLiveArtExtension>();
    ark_live_art_ext::g_ext.store(inst.get(), std::memory_order_release);
    if (!inst->init(ctx, host)) {
        ark_live_art_ext::g_ext.store(nullptr, std::memory_order_release);
        return false;
    }
    ark_live_art_ext::g_owned_ext = std::move(inst);
    *out_meta = &ark_live_art_ext::kMetadata;
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown(void) {
    auto inst = std::move(ark_live_art_ext::g_owned_ext);
    ark_live_art_ext::g_ext.store(nullptr, std::memory_order_release);
    if (inst) {
        inst->shutdown();
    }
}
