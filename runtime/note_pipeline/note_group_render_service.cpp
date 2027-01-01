#include "note_pipeline/note_group_render_service.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "game/targets.hpp"
#include "game/views/gameplay_views.hpp"
#include "host/generated/ark_note_group_render_api.generated.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

namespace {

constexpr std::string_view kVisitHookOwner = "ark:note_group_render";
constexpr float kMatrixEpsilon = 1e-6f;
constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
constexpr float kRadToDeg = 180.0f / 3.14159265358979323846f;
constexpr int kMaxArcVisitNest = 8;

struct ParentArcVisitContext {
    void* logic_arc = nullptr;
    int32_t group_id = -1;
    float pre_skew_parent[16]{};
    float arc_pos_x = 0.0f;
    float arc_pos_z = 0.0f;
    float skew[16]{};
    bool has_skew = false;
    bool has_individual = false;
    bool cascaded_color_to_segments = false;
    bool cascaded_opacity_to_segments = false;
};

thread_local int t_group_matrix_depth = 0;
thread_local ParentArcVisitContext t_arc_ctx_stack[kMaxArcVisitNest]{};
thread_local int t_arc_ctx_depth = 0;

struct VisitHookGlobals {
    std::atomic<NoteGroupRenderService*> owner{nullptr};
    std::atomic<NoteGroupRenderService*> c_abi_owner{nullptr};
    std::atomic<void* const*> next[6]{};
};

VisitHookGlobals& visit_hooks() {
    static VisitHookGlobals g;
    return g;
}

template <size_t Index>
void hooked_note_visit(void* self, void* renderer, const float* parent_transform, uint32_t parent_flags, uint16_t camera_mask) {
    auto& g = visit_hooks();
    auto orig = core::load_chained_next<NoteGroupRenderService::VisitFn>(g.next[Index]);
    auto* svc = g.owner.load(std::memory_order_acquire);
    if (!svc) {
        if (orig) orig(self, renderer, parent_transform, parent_flags, camera_mask);
        return;
    }
    if constexpr (Index == 5) {
        svc->handle_arc_segment_visit(self, renderer, parent_transform, parent_flags, camera_mask, orig);
    } else {
        svc->handle_render_note_visit(static_cast<StockNoteKind>(Index),
                                      self, renderer, parent_transform, parent_flags, camera_mask, orig);
    }
}

void mat4_identity(float out[16]) noexcept {
    std::memset(out, 0, 16 * sizeof(float));
    out[0] = out[5] = out[10] = out[15] = 1.0f;
}

bool is_mat4_identity(const float m[16]) noexcept {
    for (int i = 0; i < 16; ++i) {
        const float expected = (i == 0 || i == 5 || i == 10 || i == 15) ? 1.0f : 0.0f;
        if (std::fabs(m[i] - expected) > kMatrixEpsilon) return false;
    }
    return true;
}

bool is_mat4_finite(const float m[16]) noexcept {
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(m[i])) return false;
    }
    return true;
}

// Column-major 4x4 matrix product: out = a * b
void mat4_mul(const float a[16], const float b[16], float out[16]) noexcept {
    float tmp[16];
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            tmp[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
    std::memcpy(out, tmp, sizeof(tmp));
}

// Compose pivot-centered individual transform: out = parent * T(+pivot) * individual * T(-pivot)
void mat4_apply_individual_pivot(const float parent[16],
                                 const float individual[16],
                                 float px,
                                 float py,
                                 float pz,
                                 float out[16]) noexcept {
    float t_pos[16];
    float t_neg[16];
    mat4_identity(t_pos);
    mat4_identity(t_neg);
    t_pos[12] = px;
    t_pos[13] = py;
    t_pos[14] = pz;
    t_neg[12] = -px;
    t_neg[13] = -py;
    t_neg[14] = -pz;

    float step1[16];
    float step2[16];
    mat4_mul(t_pos, individual, step1);
    mat4_mul(step1, t_neg, step2);
    mat4_mul(parent, step2, out);
}

// Build travel-vector skew matrix for dynamic angle_x / angle_y / drop_rate.
void mat4_build_travel_skew(float angle_x_deg,
                            float angle_y_deg,
                            float drop_rate_scale,
                            float out[16]) noexcept {
    mat4_identity(out);
    const float rx = angle_x_deg * kDegToRad;
    const float ry = angle_y_deg * kDegToRad;
    const float sx = std::sin(rx), cx = std::cos(rx);
    const float sy = std::sin(ry), cy = std::cos(ry);
    // FallDirection is authored in Unity space. Cocos reflects X, independently of mirror.
    out[8]  = -sy * cx * drop_rate_scale;
    out[9]  = -sx * drop_rate_scale;
    out[10] = cy * cx * drop_rate_scale;
}

void mat4_transform_point(const float m[16], float x, float y, float z, float out[3]) noexcept {
    out[0] = m[0] * x + m[4] * y + m[8] * z + m[12];
    out[1] = m[1] * x + m[5] * y + m[9] * z + m[13];
    out[2] = m[2] * x + m[6] * y + m[10] * z + m[14];
}

// Decompose a column-major 4x4 transform's upper 3x3 into Cocos2d-x 3.12 scale + Euler degrees
// matching Node::updateRotationQuat() = Ry(ry) * Rx(rx) * Rz(-rz).
void mat4_extract_cocos_scale_rot(const float m[16],
                                  float out_scale[3],
                                  bindings::RawVec3& out_rot_deg) noexcept {
    const float c0x = m[0], c0y = m[1], c0z = m[2];
    const float c1x = m[4], c1y = m[5], c1z = m[6];
    const float c2x = m[8], c2y = m[9], c2z = m[10];

    float sx = std::sqrt(c0x * c0x + c0y * c0y + c0z * c0z);
    float sy = std::sqrt(c1x * c1x + c1y * c1y + c1z * c1z);
    float sz = std::sqrt(c2x * c2x + c2y * c2y + c2z * c2z);
    const float det = c0x * (c1y * c2z - c1z * c2y) -
                      c1x * (c0y * c2z - c0z * c2y) +
                      c2x * (c0y * c1z - c0z * c1y);
    if (det < 0.0f) sx = -sx;
    out_scale[0] = sx;
    out_scale[1] = sy;
    out_scale[2] = sz;

    if (std::fabs(sx) <= 1e-5f || std::fabs(sy) <= 1e-5f || std::fabs(sz) <= 1e-5f) {
        out_rot_deg = {0.0f, 0.0f, 0.0f};
        return;
    }

    const float r0 = c0x / sx, r1 = c0y / sx, r2 = c0z / sx;
    const float r4 = c1y / sy;
    const float r6 = c2x / sz, r7 = c2y / sz, r8 = c2z / sz;

    const float rx_rad = std::asin(std::clamp(-r7, -1.0f, 1.0f));
    float ry_rad = 0.0f;
    float rz_rad = 0.0f;
    if (std::fabs(std::cos(rx_rad)) > 1e-4f) {
        ry_rad = std::atan2(r6, r8);
        rz_rad = std::atan2(-r1, r4);
    } else {
        ry_rad = std::atan2(-r2, r0);
        rz_rad = 0.0f;
    }
    out_rot_deg = {rx_rad * kRadToDeg, ry_rad * kRadToDeg, rz_rad * kRadToDeg};
}

using bindings::RawQuadVert;

// TrianglesCommand copies the descriptor, but reads the vertex data after visit
// has restored the node's real and displayed colors. Lend it a pass-local copy.
struct ScopedQueuedQuad {
    bindings::CocosSpriteView sprite;

    void capture(const bindings::CocosSpriteView& source,
                 std::deque<bindings::RawSpriteQuad>& pool, size_t& used,
                 const bindings::RawColor3B* trace_color = nullptr) noexcept {
        if (!source || !source.visible_field() || !source.uses_inline_quad()) return;
        if (used == pool.size()) pool.emplace_back();
        auto& copy = pool[used++];
        std::memcpy(copy.data(), source.quad_ptr(), sizeof(copy));
        if (trace_color) {
            const bool premultiply = source.opacity_modify_rgb_field();
            for (auto& v : copy) {
                const unsigned scale = premultiply ? v.a : 255u;
                v.r = static_cast<uint8_t>(trace_color->r * scale / 255u);
                v.g = static_cast<uint8_t>(trace_color->g * scale / 255u);
                v.b = static_cast<uint8_t>(trace_color->b * scale / 255u);
            }
        }
        sprite = source;
        sprite.set_triangle_vertices(copy.data());
    }
    ~ScopedQueuedQuad() {
        if (sprite) sprite.set_triangle_vertices(sprite.quad_ptr());
    }
};

// Sprite3D has no Sprite::setTexture slot. Borrow the entire material set
// (including the core of an SFX note), retaining the stock node's transform.
struct ScopedArcTapSkin {
    bindings::CocosSprite3DView target;
    bindings::CocosSprite3DView::MeshVector original{};
    void apply(bindings::CocosSprite3DView model, bindings::CocosSprite3DView skin) noexcept {
        if (!model || !skin || !model.vtable_ptr() || model.vtable_ptr() != skin.vtable_ptr()) return;
        const auto replacement = skin.meshes();
        original = model.meshes();
        if (!replacement.valid() || !original.valid()) return;
        target = model;
        target.set_meshes(replacement);
    }
    ~ScopedArcTapSkin() {
        if (target) target.set_meshes(original);
    }
};

// Temporarily compensates Z-shear on ArcHead quad vertices so the head tip (z1 + half_w)
// stays rigidly attached at z1 without diagonal blade shearing or bowtie inversion.
struct ScopedSpriteQuadRestore {
    void* quad_ptr = nullptr;
    RawQuadVert orig[4]{};
    bool active = false;

    void unshear_head_temporarily(const bindings::CocosSpriteView& sprite,
                                  float base_z,
                                  float kx,
                                  float ky,
                                  float kz) noexcept {
        if (!sprite || sprite.bindings().gameplay.sprite_quad_offset == 0) return;
        void* qp = sprite.quad_ptr();
        if (!qp) return;
        std::memcpy(orig, qp, sizeof(orig));
        RawQuadVert mod[4];
        std::memcpy(mod, orig, sizeof(mod));
        const float inv_kz = 1.0f / kz;
        const float rx = kx * inv_kz;
        const float ry = ky * inv_kz;
        bool modified = false;
        for (int i = 0; i < 4; ++i) {
            if (!std::isfinite(mod[i].x) || !std::isfinite(mod[i].y) || !std::isfinite(mod[i].z)) {
                continue;
            }
            const float dz = mod[i].z - base_z;
            if (std::fabs(dz) > 1e-4f) {
                mod[i].x -= rx * dz;
                mod[i].y -= ry * dz;
                mod[i].z = base_z + dz * inv_kz;
                modified = true;
            }
        }
        if (!modified) return;
        std::memcpy(qp, mod, sizeof(mod));
        quad_ptr = qp;
        active = true;
    }

    ~ScopedSpriteQuadRestore() noexcept {
        if (active && quad_ptr) {
            std::memcpy(quad_ptr, orig, sizeof(orig));
        }
    }
};

uint8_t clamp_u8_color(float v) noexcept {
    const float c = std::clamp(v, 0.0f, 255.0f);
    return static_cast<uint8_t>(std::lround(c));
}

bindings::RawColor3B scale_color3b(const bindings::RawColor3B& base,
                                   float r,
                                   float g,
                                   float b,
                                   float gain) noexcept {
    const float mult = std::max(gain, 1.0f);
    return bindings::RawColor3B{
        clamp_u8_color(static_cast<float>(base.r) * r * mult),
        clamp_u8_color(static_cast<float>(base.g) * g * mult),
        clamp_u8_color(static_cast<float>(base.b) * b * mult),
    };
}

uint8_t scale_opacity_u8(uint8_t base, float alpha) noexcept {
    const float clamped = std::clamp(alpha, 0.0f, 1.0f);
    return clamp_u8_color(static_cast<float>(base) * clamped);
}

struct ScopedNodeVisualRestore {
    bindings::CocosNodeView node;
    bool active = false;
    bool restore_vis = false;
    bool orig_vis = true;
    bool restore_color = false;
    bindings::RawColor3B orig_real_color{255, 255, 255};
    uint8_t orig_real_opacity = 255;
    bindings::RawColor3B orig_disp_color{255, 255, 255};
    uint8_t orig_disp_opacity = 255;
    bool restore_shader = false;
    void* orig_shader = nullptr;
    void* orig_texture = nullptr;

    ScopedNodeVisualRestore(void* ptr, const bindings::ResolvedBindings& b) noexcept : node(ptr, b) {}

    void hide_temporarily() noexcept {
        if (!node) return;
        if (!restore_vis) {
            orig_vis = node.visible_field();
            restore_vis = true;
        }
        node.set_visible_field(false);
        active = true;
    }

    void save_color_once() noexcept {
        if (!restore_color) {
            orig_real_color = node.real_color_field();
            orig_real_opacity = node.real_opacity_field();
            orig_disp_color = node.displayed_color_field();
            orig_disp_opacity = node.displayed_opacity_field();
            restore_color = true;
        }
    }

    void apply_displayed_color_opacity(const bindings::RawColor3B& target_c, uint8_t target_a) noexcept {
        // Drive virtual updateDisplayedColor/Opacity with white/255 parent so GPU quad colors
        // and cascade-enabled descendants reflect target_c/target_a without double-multiplying
        // by an ancestor's opacity or permanently baking cascaded opacity into _realOpacity.
        node.set_real_color_field(target_c);
        node.update_displayed_color({255, 255, 255});
        node.set_real_opacity_field(target_a);
        node.update_displayed_opacity(255);
        node.set_displayed_color_field(target_c);
        node.set_displayed_opacity_field(target_a);
    }

    void tint_temporarily(float r, float g, float b, float a, float gain) noexcept {
        if (!node) return;
        save_color_once();
        const auto scaled_c = scale_color3b(orig_disp_color, r, g, b, gain);
        const uint8_t scaled_a = scale_opacity_u8(orig_disp_opacity, a);
        apply_displayed_color_opacity(scaled_c, scaled_a);
        active = true;
    }

    void tint_temporarily_override_opacity(float r, float g, float b, uint8_t target_a, float gain) noexcept {
        if (!node) return;
        save_color_once();
        const auto scaled_c = scale_color3b(orig_disp_color, r, g, b, gain);
        apply_displayed_color_opacity(scaled_c, target_a);
        active = true;
    }

    void swap_shader_temporarily(void* prog_state) noexcept {
        if (!node || !prog_state) return;
        if (!restore_shader) {
            orig_shader = node.gl_program_state();
            restore_shader = true;
        }
        node.set_gl_program_state(prog_state);
        active = true;
    }

    void swap_texture_temporarily(const bindings::CocosSpriteView& sprite, void* texture) noexcept {
        if (!sprite || !texture || !sprite.texture() || sprite.texture() == texture) return;
        // Both textures stay retained throughout visit. Do not reset the
        // native hold's UVs, size, blend mode or clipping geometry.
        orig_texture = sprite.texture();
        sprite.set_texture(texture);
        active = true;
    }

    ~ScopedNodeVisualRestore() noexcept {
        if (!active || !node) return;
        if (orig_texture) bindings::CocosSpriteView(node.raw(), node.bindings()).set_texture(orig_texture);
        if (restore_shader) node.set_gl_program_state(orig_shader);
        if (restore_color) {
            // Refresh GPU quad vertices & cascaded descendants to pre-visit displayed values first,
            // then restore _realColor/_realOpacity so parent cascade never decays _realOpacity.
            apply_displayed_color_opacity(orig_disp_color, orig_disp_opacity);
            node.set_real_color_field(orig_real_color);
            node.set_real_opacity_field(orig_real_opacity);
            node.set_displayed_color_field(orig_disp_color);
            node.set_displayed_opacity_field(orig_disp_opacity);
        }
        if (restore_vis) node.set_visible_field(orig_vis);
    }
};

} // namespace

void hooked_arc_caps_container_visit_dispatch(void* container,
                                              void* renderer,
                                              const float* parent_transform,
                                              uint32_t parent_flags,
                                              uint16_t camera_mask) noexcept {
    if (auto* svc = visit_hooks().c_abi_owner.load(std::memory_order_acquire)) {
        svc->handle_arc_caps_container_visit(container, renderer, parent_transform, parent_flags, camera_mask);
    }
}

NoteGroupRenderService::NoteGroupRenderService(NoteGroupRenderServiceConfig config)
    : cfg_(std::move(config)) {
    prev_active_instance_ = visit_hooks().c_abi_owner.exchange(this, std::memory_order_acq_rel);
    init_api_table();
}

NoteGroupRenderService::~NoteGroupRenderService() {
    uninstall_visit_hooks();
    unexport();
    auto* expected = this;
    visit_hooks().c_abi_owner.compare_exchange_strong(expected, prev_active_instance_, std::memory_order_acq_rel);
}

NoteGroupRenderService* NoteGroupRenderService::active_instance() noexcept {
    return visit_hooks().c_abi_owner.load(std::memory_order_acquire);
}

void NoteGroupRenderService::init_api_table() {
    auto fn_get_caps = +[]() -> uint32_t {
        auto* self = active_instance();
        return self ? self->get_capabilities() : 0u;
    };
    auto fn_begin = +[](const ArkModContext* ctx, uint32_t group_count, uint64_t* out_session_id) -> ArkNoteGroupRenderStatus {
        auto* self = active_instance();
        return self ? self->begin_group_session(ctx, group_count, out_session_id) : ARK_NOTE_GROUP_UNAVAILABLE;
    };
    auto fn_end = +[](const ArkModContext* ctx, uint64_t session_id) -> ArkNoteGroupRenderStatus {
        auto* self = active_instance();
        return self ? self->end_group_session(ctx, session_id) : ARK_NOTE_GROUP_UNAVAILABLE;
    };
    auto fn_set_state = +[](const ArkModContext* ctx, uint64_t session_id, uint32_t group_id,
                            const ArkNoteGroupRenderState* state) -> ArkNoteGroupRenderStatus {
        auto* self = active_instance();
        return self ? self->set_group_render_state(ctx, session_id, group_id, state) : ARK_NOTE_GROUP_UNAVAILABLE;
    };
    auto fn_set_palette = +[](const ArkModContext* ctx, uint64_t session_id,
                              const ArkArcColorEntry* entries, size_t count) -> ArkNoteGroupRenderStatus {
        auto* self = active_instance();
        return self ? self->set_arc_palette(ctx, session_id, entries, count) : ARK_NOTE_GROUP_UNAVAILABLE;
    };
    auto fn_set_clip = +[](const ArkModContext* ctx, uint64_t session_id,
                           uint32_t clip_mask, const float entrance_plane[4]) -> ArkNoteGroupRenderStatus {
        auto* self = active_instance();
        return self ? self->set_note_depth_clip(ctx, session_id, clip_mask, entrance_plane) : ARK_NOTE_GROUP_UNAVAILABLE;
    };
    auto fn_reproject = +[](const ArkModContext* ctx, uint64_t session_id) -> ArkNoteGroupRenderStatus {
        auto* self = active_instance();
        return self ? self->reproject_groups(ctx, session_id) : ARK_NOTE_GROUP_UNAVAILABLE;
    };
    auto fn_unregister = +[](const char* mod_id) {
        if (auto* self = active_instance()) self->unregister_mod(mod_id);
    };
    auto fn_stage_palette = +[](const ArkModContext* ctx,
                                const ArkChartBuildPaletteDesc* desc,
                                const ArkArcColorEntry* entries,
                                size_t count) -> ArkNoteGroupRenderStatus {
        auto* self = active_instance();
        return self ? self->stage_chart_build_palette(ctx, desc, entries, count) : ARK_NOTE_GROUP_UNAVAILABLE;
    };

    api_ = idl::make_ArkNoteGroupRenderAPI(
        fn_get_caps,
        fn_begin,
        fn_end,
        fn_set_state,
        fn_set_palette,
        fn_set_clip,
        fn_reproject,
        fn_unregister,
        fn_stage_palette);
}

bool NoteGroupRenderService::export_to_mod_bus(core::ModBus& bus) {
    if (exported_ && bus_ == &bus) return true;
    bus_ = &bus;
    exported_ = idl::export_api(*bus_, api_);
    return exported_;
}

void NoteGroupRenderService::unexport() {
    if (exported_ && bus_) {
        idl::unexport_api(*bus_, api_);
    }
    exported_ = false;
    bus_ = nullptr;
}

bool NoteGroupRenderService::install_visit_hooks(const core::RttiResolver& resolver,
                                                 core::NativeHookRegistry& hook_registry,
                                                 core::ILogger* logger) {
    if (visit_hooks_installed_) return true;
    if (!hook_registry.is_vtable_hooking_available()) return false;

    const size_t visit_slot = bindings_.get().gameplay.track_layer_visit_slot;
    if (visit_slot == 0) return false;

    using T = bindings::CoreTargetNames;
    static constexpr std::string_view kClassNames[6] = {
        T::kRenderTapNote,
        T::kRenderHoldNote,
        T::kRenderArcNote,
        T::kRenderArcTapNote,
        "RenderFlickNote",
        T::kArcSegment,
    };
    static constexpr VisitFn kDetours[6] = {
        &hooked_note_visit<0>,
        &hooked_note_visit<1>,
        &hooked_note_visit<2>,
        &hooked_note_visit<3>,
        &hooked_note_visit<4>,
        &hooked_note_visit<5>,
    };

    hook_registry_ = &hook_registry;
    auto& g = visit_hooks();
    g.owner.store(this, std::memory_order_release);

    size_t hooked = 0;
    for (size_t i = 0; i < visit_hook_handles_.size(); ++i) {
        const auto* cls = resolver.find_class(kClassNames[i]);
        if (!cls || cls->vtable_vaddr == 0 || visit_slot >= cls->vfunc_count()) continue;
        auto** vt = reinterpret_cast<void**>(cls->vtable_vaddr);
        ArkHookResult res{};
        if (hook_registry.hook_vtable_slot(
                kVisitHookOwner,
                &vt[visit_slot],
                reinterpret_cast<void*>(kDetours[i]),
                10,
                &res)) {
            visit_hook_handles_[i] = res.handle;
            g.next[i].store(res.next_fn_slot, std::memory_order_release);
            ++hooked;
        }
    }

    if (hooked == 0) {
        g.owner.store(nullptr, std::memory_order_release);
        hook_registry_ = nullptr;
        return false;
    }

    visit_hooks_installed_ = true;
    if (logger) {
        logger->log(ARK_LOG_INFO, "NoteGroupRender",
                    "Hooked note/segment visit vtable slots across " + std::to_string(hooked) + " classes");
    }
    return true;
}

void NoteGroupRenderService::uninstall_visit_hooks() {
    remove_arc_caps_container_hook();
    auto& g = visit_hooks();
    if (hook_registry_) {
        for (size_t i = 0; i < visit_hook_handles_.size(); ++i) {
            if (visit_hook_handles_[i] != 0) {
                hook_registry_->unhook(visit_hook_handles_[i], kVisitHookOwner);
                visit_hook_handles_[i] = 0;
            }
            g.next[i].store(nullptr, std::memory_order_release);
        }
        hook_registry_ = nullptr;
    }
    if (g.owner.load(std::memory_order_acquire) == this) {
        g.owner.store(nullptr, std::memory_order_release);
    }
    visit_hooks_installed_ = false;
}

uint32_t NoteGroupRenderService::get_capabilities() const noexcept {
    const auto& b = bindings_.get();
    uint32_t caps = ARK_NOTE_GROUP_CAP_MATRIX |
                    ARK_NOTE_GROUP_CAP_COLOR |
                    ARK_NOTE_GROUP_CAP_VISIBILITY |
                    ARK_NOTE_GROUP_CAP_INDIVIDUAL |
                    ARK_NOTE_GROUP_CAP_ANGLE |
                    ARK_NOTE_GROUP_CAP_DROPRATE |
                    ARK_NOTE_GROUP_CAP_REPROJECT;
    if (b.gameplay.arc_segment_left_head_offset != 0 && b.gameplay.arc_segment_shadow_offset != 0) {
        caps |= ARK_NOTE_GROUP_CAP_STATIC_FLAGS;
    }
    if (b.gameplay.arc_color_state_id_offset != 0) {
        caps |= ARK_NOTE_GROUP_CAP_ARC_PALETTE;
    }
    const bool depth_clip_backend_ready =
        depth_clip_program_state_ != nullptr ||
        (depth_clip_backend_.ensure_program_state &&
         (!depth_clip_backend_.is_ready || depth_clip_backend_.is_ready()));
    if (b.cocos_node.gl_program_state_offset != 0 && depth_clip_backend_ready) {
        caps |= ARK_NOTE_GROUP_CAP_DEPTH_CLIP;
    }
    return caps;
}

void NoteGroupRenderService::bind_depth_clip_backend(NoteDepthClipBackend backend) {
    std::lock_guard lock(control_mutex_);
    arctap_models_ = {};
    queued_quads_.clear();
    used_quads_ = 0;
    note_textures_ = {};
    note_textures_loaded_ = false;
    depth_clip_backend_ = std::move(backend);
    if (!depth_clip_test_override_) {
        depth_clip_program_state_ = nullptr;
    }
}

void NoteGroupRenderService::notify_depth_clip_renderer_recreated() noexcept {
    std::lock_guard lock(control_mutex_);
    if (depth_clip_test_override_) return;
    depth_clip_program_state_ = nullptr;
    if (session_active_.load(std::memory_order_acquire) && depth_clip_mask_ != ARK_NOTE_DEPTH_CLIP_NONE &&
        depth_clip_backend_.ensure_program_state) {
        depth_clip_program_state_ =
            depth_clip_backend_.ensure_program_state(depth_clip_mask_, entrance_plane_.data());
    }
}

ArkNoteGroupRenderStatus NoteGroupRenderService::authenticate(const ArkModContext* ctx,
                                                              std::string_view& out_mod_id,
                                                              core::OwnerToken& out_owner) const noexcept {
    if (!ctx) return ARK_NOTE_GROUP_INVALID_ARG;
    if (cfg_.mod_bus_facet) {
        out_owner = cfg_.mod_bus_facet->authenticate_context(ctx);
        if (!out_owner || !out_owner->active()) return ARK_NOTE_GROUP_INVALID_ARG;
        out_mod_id = out_owner->mod_id;
        return ARK_NOTE_GROUP_OK;
    }
    out_owner = core::current_owner();
    if (out_owner && !out_owner->active()) return ARK_NOTE_GROUP_INVALID_ARG;
    out_mod_id = out_owner ? std::string_view(out_owner->mod_id) : std::string_view("test.caller");
    return ARK_NOTE_GROUP_OK;
}

ArkNoteGroupRenderStatus NoteGroupRenderService::enforce_offline_write(std::string_view reason,
                                                                       bool hot_path,
                                                                       const core::OwnerToken& owner) noexcept {
    if (!cfg_.isolator) return ARK_NOTE_GROUP_OFFLINE_REQUIRED;
    if (cfg_.isolator->sandbox_mode() != ARK_SANDBOX_OFFLINE) {
        write_latched_ = false;
        write_latched_owner_.reset();
        return ARK_NOTE_GROUP_OFFLINE_REQUIRED;
    }
    const core::OwnerToken& eff_owner = owner ? owner : core::current_owner();
    if (hot_path && write_latched_ && write_latched_run_id_ == active_run_id_ &&
        write_latched_owner_ == eff_owner) {
        return ARK_NOTE_GROUP_OK;
    }
    core::OwnerScope owner_scope(eff_owner);
    if (!cfg_.isolator->protect_write(active_scene_, active_run_id_, reason)) {
        write_latched_ = false;
        write_latched_owner_.reset();
        return ARK_NOTE_GROUP_OFFLINE_REQUIRED;
    }
    write_latched_ = true;
    write_latched_run_id_ = active_run_id_;
    write_latched_owner_ = eff_owner;
    return ARK_NOTE_GROUP_OK;
}

void NoteGroupRenderService::set_active_run_context(void* scene, uint64_t run_id) noexcept {
    std::lock_guard lock(control_mutex_);
    if (active_scene_ != scene || active_run_id_ != run_id) {
        active_scene_ = scene;
        active_run_id_ = run_id;
        write_latched_ = false;
        write_latched_run_id_ = 0;
        write_latched_owner_.reset();
    }
}

void NoteGroupRenderService::on_sandbox_mode_changed(ArkSandboxMode mode) noexcept {
    if (mode != ARK_SANDBOX_OFFLINE) {
        std::lock_guard lock(control_mutex_);
        write_latched_ = false;
        clear_session_state_locked();
        clear_staged_palette_locked();
    }
}

void NoteGroupRenderService::clear_staged_palette_locked() noexcept {
    staged_palette_active_.store(false, std::memory_order_release);
    staged_palette_pending_ = false;
    staged_palette_owner_mod_.clear();
    staged_song_id_.clear();
    staged_difficulty_ = -1;
    staged_scene_generation_ = 0;
    staged_arc_palette_.clear();
    staged_arc_color_states_.clear();
}

void NoteGroupRenderService::clear_session_state_locked() noexcept {
    restore_arc_caps_end();
    remove_arc_caps_container_hook();
    session_active_.store(false, std::memory_order_release);
    active_session_id_ = 0;
    session_owner_mod_.clear();
    session_owner_token_.reset();
    groups_.clear();
    cap_chart_begin_ = nullptr;
    cap_chart_count_ = 0;
    arc_indices_.clear();
    displaced_chart_begin_ = nullptr;
    displaced_chart_count_ = 0;
    displaced_group_notes_.clear();
    arctap_models_ = {};
    queued_quads_.clear();
    used_quads_ = 0;
    note_textures_ = {};
    note_textures_loaded_ = false;
    visited_notes_.clear();
    saved_arc_caps_.clear();
    collect_visits_ = false;
    arc_palette_.clear();
    arc_color_states_.clear();
    depth_clip_mask_ = 0;
    entrance_plane_ = {0.0f, 0.0f, 0.0f, 0.0f};
    if (!depth_clip_test_override_) {
        depth_clip_program_state_ = nullptr;
    }
    in_track_layer_pass_ = false;
    active_track_layer_ = nullptr;
    has_last_held_arc_x_.store(false, std::memory_order_release);
    last_held_arc_x_.store(0.0f, std::memory_order_release);
}

void NoteGroupRenderService::on_scene_exit(void* scene) noexcept {
    std::lock_guard lock(control_mutex_);
    if (scene && active_scene_ && scene != active_scene_) return;
    clear_session_state_locked();
    active_scene_ = nullptr;
    active_run_id_ = 0;
    write_latched_ = false;
    write_latched_run_id_ = 0;
}

ArkNoteGroupRenderStatus NoteGroupRenderService::begin_group_session(const ArkModContext* ctx,
                                                                     uint32_t group_count,
                                                                     uint64_t* out_session_id) {
    if (!out_session_id) return ARK_NOTE_GROUP_INVALID_ARG;
    *out_session_id = 0;
    if (group_count == 0 || group_count > ARK_NOTE_GROUP_MAX_GROUPS) return ARK_NOTE_GROUP_INVALID_ARG;

    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_NOTE_GROUP_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (const auto st = enforce_offline_write("note_group_render.begin_session", /*hot_path=*/false, owner);
        st != ARK_NOTE_GROUP_OK) {
        return st;
    }

    if (session_active_.load(std::memory_order_acquire)) {
        if (session_owner_mod_ != mod_id) return ARK_NOTE_GROUP_SESSION_CONFLICT;
    }

    if (owner && !ownership_.track(mod_id, [this](std::string_view id) {
            std::string copy(id);
            unregister_mod(copy.c_str());
        }, 620, core::ResourceThread::Any)) {
        return ARK_NOTE_GROUP_UNAVAILABLE;
    }

    // One-time contiguous allocation for all TimingGroups in this session
    groups_.assign(group_count, TimingGroupRenderState{});
    visited_notes_.reserve(4096);
    saved_arc_caps_.reserve(256);
    if (staged_palette_active_.load(std::memory_order_acquire) && staged_palette_owner_mod_ == mod_id) {
        // Adopt build-stage palette and LogicChart color-state mappings recorded before scene enter.
        arc_palette_ = std::move(staged_arc_palette_);
        arc_color_states_ = std::move(staged_arc_color_states_);
        clear_staged_palette_locked();
    } else {
        arc_palette_.clear();
        arc_color_states_.clear();
    }
    if (arc_palette_.capacity() < 64u) arc_palette_.reserve(64u);
    if (arc_color_states_.capacity() < 64u) arc_color_states_.reserve(64u);
    depth_clip_mask_ = 0;
    entrance_plane_ = {0.0f, 0.0f, 0.0f, 0.0f};
    if (!depth_clip_test_override_) {
        depth_clip_program_state_ = nullptr;
    }
    ++reproject_epoch_;

    active_session_id_ = next_session_id_++;
    session_owner_mod_.assign(mod_id.data(), mod_id.size());
    session_owner_token_ = std::move(owner);
    session_active_.store(true, std::memory_order_release);
    *out_session_id = active_session_id_;
    return ARK_NOTE_GROUP_OK;
}

ArkNoteGroupRenderStatus NoteGroupRenderService::end_group_session(const ArkModContext* ctx,
                                                                   uint64_t session_id) {
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_NOTE_GROUP_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (!session_active_.load(std::memory_order_acquire) || session_id == 0 || session_id != active_session_id_) {
        return ARK_NOTE_GROUP_INVALID_SESSION;
    }
    if (session_owner_mod_ != mod_id) return ARK_NOTE_GROUP_INVALID_SESSION;
    clear_session_state_locked();
    return ARK_NOTE_GROUP_OK;
}

ArkNoteGroupRenderStatus NoteGroupRenderService::set_group_render_state(
    const ArkModContext* ctx,
    uint64_t session_id,
    uint32_t group_id,
    const ArkNoteGroupRenderState* state) noexcept {
    if (!state || (state->struct_size != 0 && state->struct_size < sizeof(ArkNoteGroupRenderState))) {
        return ARK_NOTE_GROUP_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_NOTE_GROUP_OK) return st;

    if (const auto st = enforce_offline_write("note_group.state", /*hot_path=*/true, owner);
        st != ARK_NOTE_GROUP_OK) {
        return st;
    }

    if (!session_active_.load(std::memory_order_acquire) || session_id == 0 || session_id != active_session_id_) {
        return ARK_NOTE_GROUP_INVALID_SESSION;
    }
    if (session_owner_mod_ != mod_id) return ARK_NOTE_GROUP_INVALID_SESSION;
    if (group_id >= groups_.size()) return ARK_NOTE_GROUP_OUT_OF_RANGE;

    const uint32_t f = state->flags;
    if ((f & ARK_NOTE_GROUP_STATE_MATRIX) && !is_mat4_finite(state->matrix)) {
        return ARK_NOTE_GROUP_INVALID_ARG;
    }
    if ((f & ARK_NOTE_GROUP_STATE_INDIVIDUAL) && !is_mat4_finite(state->individual)) {
        return ARK_NOTE_GROUP_INVALID_ARG;
    }
    if (f & ARK_NOTE_GROUP_STATE_COLOR) {
        for (int i = 0; i < 4; ++i) {
            if (!std::isfinite(state->color[i])) return ARK_NOTE_GROUP_INVALID_ARG;
        }
    }
    if ((f & ARK_NOTE_GROUP_STATE_ANGLE) &&
        (!std::isfinite(state->angle_x) || !std::isfinite(state->angle_y))) {
        return ARK_NOTE_GROUP_INVALID_ARG;
    }
    if ((f & ARK_NOTE_GROUP_STATE_DROPRATE) && !std::isfinite(state->drop_rate)) {
        return ARK_NOTE_GROUP_INVALID_ARG;
    }
    if ((f & ARK_NOTE_GROUP_STATE_ARC_GAIN) && !std::isfinite(state->arc_gain)) {
        return ARK_NOTE_GROUP_INVALID_ARG;
    }

    // Direct zero-alloc, lock-free write into contiguous group state slot
    TimingGroupRenderState& dst = groups_[group_id];
    dst.active_flags = f;
    if (f & ARK_NOTE_GROUP_STATE_MATRIX) {
        std::memcpy(dst.matrix.data(), state->matrix, sizeof(state->matrix));
        dst.matrix_is_identity = is_mat4_identity(dst.matrix.data());
    } else {
        mat4_identity(dst.matrix.data());
        dst.matrix_is_identity = true;
    }
    if (f & ARK_NOTE_GROUP_STATE_INDIVIDUAL) {
        std::memcpy(dst.individual.data(), state->individual, sizeof(state->individual));
        // Enforce zero translation for individual note local transform
        dst.individual[12] = 0.0f;
        dst.individual[13] = 0.0f;
        dst.individual[14] = 0.0f;
        dst.individual_is_identity = is_mat4_identity(dst.individual.data());
    } else {
        mat4_identity(dst.individual.data());
        dst.individual_is_identity = true;
    }
    if (f & ARK_NOTE_GROUP_STATE_COLOR) {
        dst.color[0] = std::clamp(state->color[0], 0.0f, 1.0f);
        dst.color[1] = std::clamp(state->color[1], 0.0f, 1.0f);
        dst.color[2] = std::clamp(state->color[2], 0.0f, 1.0f);
        dst.color[3] = std::max(state->color[3], 0.0f);
        dst.color_is_white =
            std::fabs(dst.color[0] - 1.0f) <= kMatrixEpsilon &&
            std::fabs(dst.color[1] - 1.0f) <= kMatrixEpsilon &&
            std::fabs(dst.color[2] - 1.0f) <= kMatrixEpsilon &&
            std::fabs(dst.color[3] - 1.0f) <= kMatrixEpsilon;
    } else {
        dst.color = {1.0f, 1.0f, 1.0f, 1.0f};
        dst.color_is_white = true;
    }
    if (f & ARK_NOTE_GROUP_STATE_VISIBILITY) {
        dst.visible = (state->visible != 0);
    } else {
        dst.visible = true;
    }
    if (f & ARK_NOTE_GROUP_STATE_ANGLE) {
        dst.angle_x = state->angle_x;
        dst.angle_y = state->angle_y;
    } else {
        dst.angle_x = 0.0f;
        dst.angle_y = 0.0f;
    }
    if (f & ARK_NOTE_GROUP_STATE_DROPRATE) {
        dst.drop_rate = state->drop_rate;
    } else {
        dst.drop_rate = 0.0f;
    }
    if (f & ARK_NOTE_GROUP_STATE_ARC_GAIN) {
        dst.arc_gain = std::max(state->arc_gain, 1.0f);
    } else {
        dst.arc_gain = (dst.color[3] > 1.0f) ? dst.color[3] : 1.0f;
    }
    if (f & ARK_NOTE_GROUP_STATE_STATIC_FLAGS) {
        dst.static_flags = state->static_flags;
    } else {
        dst.static_flags = 0;
    }
    if ((dst.static_flags & (ARK_NOTE_GROUP_STATIC_LIGHT | ARK_NOTE_GROUP_STATIC_CONFLICT)) &&
        !note_textures_loaded_ && depth_clip_backend_.retain_note_texture) {
        const auto& load = depth_clip_backend_.retain_note_texture;
        note_textures_[0] = {load("img/note.png"), load("img/note_hold.png"), load("img/note_hold_hi.png")};
        note_textures_[1] = {load("img/note_dark.png"), load("img/note_hold_dark.png"), load("img/note_hold_dark_hi.png")};
        note_textures_loaded_ = true;
    }
    // Match ArcCreate's ArcFormula/LongNoteGroup: range culling and fade recovery depend
    // ONLY on DropRate / FallDirection.z (`travel[10]`), never on GroupMatrix `scaleZ` or
    // `translationZ` (which are purely post-cull visual transforms; e.g. scaleZ = 0.0001).
    float travel[16];
    mat4_build_travel_skew(dst.angle_x, dst.angle_y,
                           (f & ARK_NOTE_GROUP_STATE_DROPRATE) ? dst.drop_rate : 1.0f, travel);
    dst.depth_multiplier = travel[10];
    dst.depth_offset = 0.0f;
    const bool has_skew =
        ((dst.active_flags & ARK_NOTE_GROUP_STATE_ANGLE) != 0 &&
         (std::fabs(dst.angle_x) > kMatrixEpsilon || std::fabs(dst.angle_y) > kMatrixEpsilon)) ||
        ((dst.active_flags & ARK_NOTE_GROUP_STATE_DROPRATE) != 0 &&
         std::fabs(dst.drop_rate - 1.0f) > kMatrixEpsilon);
    dst.is_noop =
        dst.visible &&
        dst.matrix_is_identity &&
        dst.individual_is_identity &&
        dst.color_is_white &&
        dst.arc_gain <= 1.0f &&
        !has_skew &&
        dst.static_flags == 0 &&
        std::fabs(dst.depth_multiplier - 1.0f) <= kMatrixEpsilon &&
        std::fabs(dst.depth_offset) <= kMatrixEpsilon;
    ++dst.revision;
    return ARK_NOTE_GROUP_OK;
}

ArkNoteGroupRenderStatus NoteGroupRenderService::set_arc_palette(const ArkModContext* ctx,
                                                                 uint64_t session_id,
                                                                 const ArkArcColorEntry* entries,
                                                                 size_t count) {
    if (count > ARK_ARC_PALETTE_MAX_ENTRIES || (count > 0 && !entries)) {
        return ARK_NOTE_GROUP_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_NOTE_GROUP_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (const auto st = enforce_offline_write("note_group_render.arc_palette", /*hot_path=*/false, owner);
        st != ARK_NOTE_GROUP_OK) {
        return st;
    }
    if (!session_active_.load(std::memory_order_acquire) || session_id == 0 || session_id != active_session_id_) {
        return ARK_NOTE_GROUP_INVALID_SESSION;
    }
    if (session_owner_mod_ != mod_id) return ARK_NOTE_GROUP_INVALID_SESSION;

    arc_palette_.clear();
    for (size_t i = 0; i < count; ++i) {
        arc_palette_.push_back(entries[i]);
    }
    return ARK_NOTE_GROUP_OK;
}

ArkNoteGroupRenderStatus NoteGroupRenderService::set_note_depth_clip(const ArkModContext* ctx,
                                                                     uint64_t session_id,
                                                                     uint32_t clip_mask,
                                                                     const float entrance_plane[4]) {
    if ((clip_mask & ARK_NOTE_DEPTH_CLIP_ENTRANCE_PLANE) != 0) {
        if (!entrance_plane) return ARK_NOTE_GROUP_INVALID_ARG;
        for (int i = 0; i < 4; ++i) {
            if (!std::isfinite(entrance_plane[i])) return ARK_NOTE_GROUP_INVALID_ARG;
        }
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_NOTE_GROUP_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (const auto st = enforce_offline_write("note_group_render.depth_clip", /*hot_path=*/false, owner);
        st != ARK_NOTE_GROUP_OK) {
        return st;
    }
    if (!session_active_.load(std::memory_order_acquire) || session_id == 0 || session_id != active_session_id_) {
        return ARK_NOTE_GROUP_INVALID_SESSION;
    }
    if (session_owner_mod_ != mod_id) return ARK_NOTE_GROUP_INVALID_SESSION;

    if (clip_mask == ARK_NOTE_DEPTH_CLIP_NONE) {
        depth_clip_mask_ = 0u;
        entrance_plane_ = {0.0f, 0.0f, 0.0f, 0.0f};
        if (!depth_clip_test_override_) {
            depth_clip_program_state_ = nullptr;
        }
        return ARK_NOTE_GROUP_OK;
    }

    float plane[4]{0.0f, 0.0f, 0.0f, 0.0f};
    if (entrance_plane) {
        std::memcpy(plane, entrance_plane, sizeof(plane));
    }

    if (!depth_clip_test_override_) {
        if (!depth_clip_backend_.ensure_program_state ||
            (depth_clip_backend_.is_ready && !depth_clip_backend_.is_ready())) {
            depth_clip_program_state_ = nullptr;
            return ARK_NOTE_GROUP_UNAVAILABLE;
        }
        void* state = depth_clip_backend_.ensure_program_state(clip_mask, plane);
        if (!state) {
            depth_clip_program_state_ = nullptr;
            return ARK_NOTE_GROUP_UNAVAILABLE;
        }
        depth_clip_program_state_ = state;
    } else if (!depth_clip_program_state_) {
        return ARK_NOTE_GROUP_UNAVAILABLE;
    }

    depth_clip_mask_ = clip_mask;
    std::memcpy(entrance_plane_.data(), plane, sizeof(plane));
    return ARK_NOTE_GROUP_OK;
}

ArkNoteGroupRenderStatus NoteGroupRenderService::reproject_groups(const ArkModContext* ctx,
                                                                  uint64_t session_id) {
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_NOTE_GROUP_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (const auto st = enforce_offline_write("note_group_render.reproject", /*hot_path=*/false, owner);
        st != ARK_NOTE_GROUP_OK) {
        return st;
    }
    if (!session_active_.load(std::memory_order_acquire) || session_id == 0 || session_id != active_session_id_) {
        return ARK_NOTE_GROUP_INVALID_SESSION;
    }
    if (session_owner_mod_ != mod_id) return ARK_NOTE_GROUP_INVALID_SESSION;

    ++reproject_epoch_;
    for (auto& g : groups_) {
        ++g.revision;
    }
    return ARK_NOTE_GROUP_OK;
}

ArkNoteGroupRenderStatus NoteGroupRenderService::stage_chart_build_palette(
    const ArkModContext* ctx,
    const ArkChartBuildPaletteDesc* desc,
    const ArkArcColorEntry* entries,
    size_t count) {
    if (count > ARK_ARC_PALETTE_MAX_ENTRIES || (count > 0 && !entries)) {
        return ARK_NOTE_GROUP_INVALID_ARG;
    }
    if (desc && desc->struct_size != 0 && desc->struct_size < sizeof(ArkChartBuildPaletteDesc)) {
        return ARK_NOTE_GROUP_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_NOTE_GROUP_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (!cfg_.isolator || cfg_.isolator->sandbox_mode() != ARK_SANDBOX_OFFLINE) {
        return ARK_NOTE_GROUP_OFFLINE_REQUIRED;
    }
    if (count == 0) {
        if (staged_palette_owner_mod_.empty() || staged_palette_owner_mod_ == mod_id) {
            clear_staged_palette_locked();
        }
        if (session_active_.load(std::memory_order_acquire) && session_owner_mod_ == mod_id) {
            arc_palette_.clear();
            arc_color_states_.clear();
        }
        return ARK_NOTE_GROUP_OK;
    }

    const bool iso_ready = cfg_.isolator->result_isolation_ready(cfg_.isolator->runtime_status());
    {
        core::OwnerScope owner_scope(owner);
        if (iso_ready) {
            if (!cfg_.isolator->protect_build("note_group_render.arc_palette") &&
                !cfg_.isolator->protect_write(active_scene_, active_run_id_, "note_group_render.arc_palette")) {
                cfg_.isolator->latch_chart_not_saved("note_group_render.arc_palette");
            }
        } else {
            if (visit_hooks_installed_ || active_scene_ != nullptr || cfg_.isolator->has_result_session()) {
                return ARK_NOTE_GROUP_OFFLINE_REQUIRED;
            }
            cfg_.isolator->latch_chart_not_saved("note_group_render.arc_palette");
        }
    }

    if (owner && !ownership_.track(mod_id, [this](std::string_view id) {
            std::string copy(id);
            unregister_mod(copy.c_str());
        }, 620, core::ResourceThread::Any)) {
        return ARK_NOTE_GROUP_UNAVAILABLE;
    }

    staged_arc_palette_.assign(entries, entries + count);
    if (staged_arc_palette_.capacity() < 64u) staged_arc_palette_.reserve(64u);
    staged_arc_color_states_.clear();
    if (staged_arc_color_states_.capacity() < 64u) staged_arc_color_states_.reserve(64u);
    staged_palette_owner_mod_.assign(mod_id.data(), mod_id.size());
    staged_song_id_ = (desc && desc->song_id) ? std::string(desc->song_id) : std::string{};
    staged_difficulty_ = desc ? desc->difficulty : -1;
    staged_scene_generation_ = desc ? desc->scene_generation : 0u;
    staged_palette_pending_ = true;
    staged_palette_active_.store(true, std::memory_order_release);
    return ARK_NOTE_GROUP_OK;
}

void NoteGroupRenderService::unregister_mod(const char* mod_id) {
    if (!mod_id || !*mod_id) return;
    std::lock_guard lock(control_mutex_);
    if (session_active_.load(std::memory_order_acquire) && session_owner_mod_ == mod_id) {
        clear_session_state_locked();
    }
    if (staged_palette_owner_mod_ == mod_id) {
        clear_staged_palette_locked();
    }
}

bool NoteGroupRenderService::has_active_angle_for_group(int32_t group_id) const noexcept {
    if (!session_active_.load(std::memory_order_acquire) || group_id < 0) return false;
    const size_t gid = static_cast<size_t>(group_id);
    if (gid >= groups_.size()) return false;
    return (groups_[gid].active_flags & ARK_NOTE_GROUP_STATE_ANGLE) != 0;
}

void NoteGroupRenderService::on_track_layer_visit_begin(void* track_layer, uint32_t camera_mask) noexcept {
    restore_arc_caps_end();
    used_quads_ = 0;
    for (auto& pool : arctap_models_) pool.used = 0;
    in_track_layer_pass_ = true;
    current_camera_mask_ = camera_mask;
    active_track_layer_ = track_layer;
    visited_notes_.clear();
    collect_visits_ = false;
    if (has_active_session()) {
        for (auto& group : groups_) {
            group.sampled_floor = false;
            if (group.visible && (std::fabs(group.depth_multiplier - 1.0f) > kMatrixEpsilon ||
                                  std::fabs(group.depth_offset) > kMatrixEpsilon)) collect_visits_ = true;
        }
    }
    held_arc_x_sum_ = 0.0f;
    held_arc_count_ = 0;
}

std::optional<int32_t> NoteGroupRenderService::point_depth_for_render(void* logic_note) const noexcept {
    if (!in_track_layer_pass_ || !has_active_session() || !logic_note) return std::nullopt;
    const bindings::LogicNoteView note(logic_note, bindings_.get());
    const auto gid = static_cast<size_t>(note.timing_group_idx());
    if (gid >= groups_.size() || note.group_hidden() || note.judged_flag() || note.missed_flag()) return std::nullopt;
    const auto& group = groups_[gid];
    if (!group.visible || (group.depth_multiplier == 1.0f && group.depth_offset == 0.0f)) return std::nullopt;
    const float z = static_cast<float>(note.progress_z()) * group.depth_multiplier + group.depth_offset;
    if (!std::isfinite(z)) return std::nullopt;
    // Leave the original positive-Z lifetime gate to the game. Farther than -9000 is already transparent.
    return static_cast<int32_t>(std::clamp(z, -10000.0f, 5350.0f));
}

std::optional<std::array<int32_t, 2>> NoteGroupRenderService::hold_depths_for_render(void* logic_note) const noexcept {
    if (!has_active_session() || !logic_note) return std::nullopt;
    const auto& b = bindings_.get();
    if (!b.gameplay.logic_note_end_progress_z_offset) return std::nullopt;
    const bindings::LogicNoteView note(logic_note, b);
    const auto gid = static_cast<size_t>(note.timing_group_idx());
    if (gid >= groups_.size()) return std::nullopt;
    const auto& st = groups_[gid];
    if ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_CLIP) || !st.visible ||
        std::fabs(st.depth_multiplier) < kMatrixEpsilon) return std::nullopt;
    // Clip in visual space. Undo the group transform because visit applies
    // it to the rendered geometry after the native update has run.
    const auto endpoint = [&](int32_t z) {
        const double depth = static_cast<double>(z) * st.depth_multiplier + st.depth_offset;
        if (!std::isfinite(depth) || (depth >= -10000.0 && depth <= 5350.0)) return z;
        const double bounded = (std::clamp(depth, -10000.0, 5350.0) - st.depth_offset) / st.depth_multiplier;
        return static_cast<int32_t>(std::clamp(bounded, -2147483648.0, 2147483647.0));
    };
    const int32_t start = note.progress_z(), end = note.end_progress_z();
    const std::array<int32_t, 2> clipped{endpoint(start), endpoint(end)};
    if (clipped[0] == start && clipped[1] == end) return std::nullopt;
    return clipped;
}

void NoteGroupRenderService::ensure_arc_caps_container_hook(void* track_layer) noexcept {
    const auto& b = bindings_.get();
    if (!track_layer || !b.verified_layout ||
        b.gameplay.track_layer_arc_caps_container_offset == 0 ||
        b.cocos_node.visit_slot == 0) {
        return;
    }
    void* container = bindings::TrackLayerView(track_layer, b).arc_caps_container().raw();
    if (!container) return;
    if (container == hooked_caps_container_) return;
    remove_arc_caps_container_hook();
    void** orig_vt = *reinterpret_cast<void***>(container);
    const size_t slot_count = std::max<size_t>(b.cocos_node.expected_slot_count, 161u);
    const size_t visit_slot = b.cocos_node.visit_slot;
    if (!orig_vt || visit_slot >= slot_count || !orig_vt[visit_slot]) return;
    // TrackLayer::arc_caps_container is a plain cocos2d::Node (161 slots). Preserve the 2
    // Itanium ABI prefix words (offset-to-top, RTTI) at [-2], [-1].
    caps_container_shadow_vt_.resize(slot_count + 2u, nullptr);
    std::memcpy(caps_container_shadow_vt_.data(), orig_vt - 2, (slot_count + 2u) * sizeof(void*));
    caps_container_orig_vt_ = orig_vt;
    caps_container_orig_visit_ = reinterpret_cast<VisitFn>(orig_vt[visit_slot]);
    caps_container_shadow_vt_[2u + visit_slot] =
        reinterpret_cast<void*>(&hooked_arc_caps_container_visit_dispatch);
    *reinterpret_cast<void***>(container) = caps_container_shadow_vt_.data() + 2;
    hooked_caps_container_ = container;
}

void NoteGroupRenderService::remove_arc_caps_container_hook() noexcept {
    if (hooked_caps_container_ && caps_container_orig_vt_) {
        if (*reinterpret_cast<void***>(hooked_caps_container_) == caps_container_shadow_vt_.data() + 2) {
            *reinterpret_cast<void***>(hooked_caps_container_) = caps_container_orig_vt_;
        }
    }
    hooked_caps_container_ = nullptr;
    caps_container_orig_vt_ = nullptr;
    caps_container_orig_visit_ = nullptr;
    caps_container_shadow_vt_.clear();
    caps_synced_via_hook_ = false;
}

void NoteGroupRenderService::handle_arc_caps_container_visit(void* container,
                                                             void* renderer,
                                                             const float* parent_transform,
                                                             uint32_t parent_flags,
                                                             uint16_t camera_mask) noexcept {
    const VisitFn orig = caps_container_orig_visit_;
    const bool should_sync = in_track_layer_pass_ && active_track_layer_ != nullptr;
    if (should_sync) {
        // TrackLayer::prepare_render() has just populated every RenderArcCap's visibility,
        // transform, and opacity; synchronize group visibility/transform/color/clip now,
        // immediately before arc_caps_container draws them.
        sync_arc_caps_now(active_track_layer_, cached_pipeline_vtables_);
        caps_synced_via_hook_ = true;
    }
    if (orig) {
        orig(container, renderer, parent_transform, parent_flags, camera_mask);
    }
    if (should_sync) {
        restore_arc_caps_end();
    }
}

void NoteGroupRenderService::restore_arc_caps_end() noexcept {
    if (saved_arc_caps_.empty()) return;
    const auto& b = bindings_.get();
    for (size_t i = saved_arc_caps_.size(); i > 0; --i) {
        const auto& s = saved_arc_caps_[i - 1];
        if (!s.cap) continue;
        const bindings::CocosNodeView cap(s.cap, b);
        if (s.shader_saved) cap.set_gl_program_state(s.gl_program_state);
        if (s.color_saved) {
            cap.set_real_color_field(s.disp_color);
            cap.update_displayed_color({255, 255, 255});
            cap.set_real_opacity_field(s.disp_opacity);
            cap.update_displayed_opacity(255);
            cap.set_real_color_field(s.real_color);
            cap.set_real_opacity_field(s.real_opacity);
            cap.set_displayed_color_field(s.disp_color);
            cap.set_displayed_opacity_field(s.disp_opacity);
        }
        if (s.transform_saved) {
            cap.set_position_3d_or_field({s.pos2.x, s.pos2.y, s.pos_z});
            cap.set_rotation_3d_or_field(s.rot3d);
            cap.set_scale_x_or_field(s.scale_x);
            cap.set_scale_y_or_field(s.scale_y);
            cap.set_scale_z_or_field(s.scale_z);
        }
        if (s.vis_saved) {
            cap.set_visible_field(s.orig_vis);
        }
    }
    saved_arc_caps_.clear();
}

void NoteGroupRenderService::expire_arc_caps(void* track_layer, const NotePipelineVTables& types) noexcept {
    sync_arc_caps_begin(track_layer, types);
}

void NoteGroupRenderService::sync_arc_caps_begin(void* track_layer, const NotePipelineVTables& types) noexcept {
    cached_pipeline_vtables_ = types;
    caps_synced_via_hook_ = false;
    if (!has_active_session() || !active_scene_ || !track_layer || !types.logic_arc || !types.render_arc) return;
    ensure_arc_caps_container_hook(track_layer);
    if (hooked_caps_container_ && in_track_layer_pass_) {
        // Deferred until hooked arc_caps_container::visit runs right after TrackLayer::prepare_render().
        return;
    }
    sync_arc_caps_now(track_layer, types);
}

void NoteGroupRenderService::sync_arc_caps_now(void* track_layer, const NotePipelineVTables& types) noexcept {
    if (!has_active_session() || !active_scene_ || !track_layer || !types.logic_arc || !types.render_arc) return;
    const auto& b = bindings_.get();
    if (!b.verified_layout || !b.gameplay.render_arc_cap_sprite_offset) return;
    const bindings::GameSceneView scene(active_scene_, b);
    if (scene.track_layer().raw() != track_layer) return;
    const auto game = scene.game_model();
    if (!game || !game.timeline() || !game.logic_chart()) return;
    const auto chart = game.logic_chart();
    auto** begin = chart.all_notes_begin();
    auto** end = chart.all_notes_end();
    if (!begin || !end || end <= begin || end - begin > 65536) return;
    // Detached caps are children of TrackLayer::arc_caps_container, NOT RenderArcNote.
    // Cache only indices, never keep a borrowed rendering node alive.
    const auto count = static_cast<size_t>(end - begin);
    if (cap_chart_begin_ != begin || cap_chart_count_ != count) {
        arc_indices_.clear();
        for (size_t i = 0; i < count; ++i) {
            if (!begin[i]) continue;
            const bindings::LogicNoteView nv(begin[i], b);
            if (nv.vtable_ptr() != types.logic_arc) continue;
            // RenderArcNote::update may re-enable a trace cap on any frame.
            arc_indices_.push_back(static_cast<uint32_t>(i));
        }
        cap_chart_begin_ = begin;
        cap_chart_count_ = count;
    }
    const int64_t now = game.timeline().effective_time_ms();
    for (const auto i : arc_indices_) {
        const bindings::LogicNoteView note(begin[i], b);
        if (!note || note.vtable_ptr() != types.logic_arc) continue;
        const auto gid = static_cast<size_t>(note.timing_group_idx());
        if (gid >= groups_.size()) continue;
        const auto& st = groups_[gid];
        const auto render = note.render_note();
        if (!render || render.vtable_ptr() != types.render_arc || render.logic_note() != begin[i]) continue;
        const auto cap = render.arc_cap_sprite();
        if (!cap || !cap.visible_field()) continue;

        const bool arc_expired =
            now >= static_cast<int64_t>(note.end_time_ms()) + 120 ||
            note.group_hidden() != 0 ||
            bindings::LogicArcNoteView(begin[i], b).void_type() != 0;
        if (arc_expired) {
            // Permanently retire stale/void caps that should not render on the judgment plane.
            cap.set_visible_field(false);
            continue;
        }

        const bool hide_by_group =
            !st.visible ||
            ((st.active_flags & ARK_NOTE_GROUP_STATE_COLOR) != 0 && st.color[3] <= 0.001f) ||
            ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_ARC_CAP) != 0);

        const bool has_group_mat =
            (st.active_flags & ARK_NOTE_GROUP_STATE_MATRIX) != 0 && !st.matrix_is_identity;
        const bool has_indiv =
            (st.active_flags & ARK_NOTE_GROUP_STATE_INDIVIDUAL) != 0 && !st.individual_is_identity;
        const bool has_skew =
            ((st.active_flags & ARK_NOTE_GROUP_STATE_ANGLE) != 0 &&
             (std::fabs(st.angle_x) > kMatrixEpsilon || std::fabs(st.angle_y) > kMatrixEpsilon)) ||
            ((st.active_flags & ARK_NOTE_GROUP_STATE_DROPRATE) != 0 &&
             std::fabs(st.drop_rate - 1.0f) > kMatrixEpsilon);
        const bool apply_color =
            ((st.active_flags & ARK_NOTE_GROUP_STATE_COLOR) != 0 && !st.color_is_white) ||
            ((st.active_flags & ARK_NOTE_GROUP_STATE_ARC_GAIN) != 0 && st.arc_gain > 1.0f);
        const bool apply_clip =
            (st.static_flags & ARK_NOTE_GROUP_STATIC_NO_CLIP) == 0 &&
            (depth_clip_mask_ & ARK_NOTE_DEPTH_CLIP_ARC_CAP) != 0 &&
            depth_clip_program_state_ != nullptr;

        if (!hide_by_group && !has_group_mat && !has_indiv && !has_skew && !apply_color && !apply_clip) {
            continue;
        }
        if (saved_arc_caps_.size() == saved_arc_caps_.capacity()) {
            // Zero-alloc steady-state cap: stop mutating if preallocated cap table is full.
            continue;
        }

        SavedArcCapState saved{};
        saved.cap = cap.raw();

        if (hide_by_group) {
            saved.orig_vis = true;
            saved.vis_saved = true;
            cap.set_visible_field(false);
            saved_arc_caps_.push_back(saved);
            continue;
        }

        if (has_group_mat || has_indiv || has_skew) {
            const auto pos2 = cap.position();
            const float pz = cap.position_z_field();
            const auto rot3d = cap.rotation_3d();
            const float sx0 = cap.scale_x();
            const float sy0 = cap.scale_y();
            const float sz0 = cap.scale_z();
            saved.pos2 = pos2;
            saved.pos_z = pz;
            saved.rot3d = rot3d;
            saved.scale_x = sx0;
            saved.scale_y = sy0;
            saved.scale_z = sz0;
            saved.transform_saved = true;

            float px = pos2.x;
            float py = pos2.y;
            float zc = pz;
            if (has_skew && std::fabs(zc) > kMatrixEpsilon) {
                float skew[16];
                const float dr = (st.active_flags & ARK_NOTE_GROUP_STATE_DROPRATE) ? st.drop_rate : 1.0f;
                mat4_build_travel_skew(st.angle_x, st.angle_y, dr, skew);
                px += skew[8] * zc;
                py += skew[9] * zc;
                zc *= skew[10];
            }
            if (has_group_mat) {
                float dst_p[3];
                mat4_transform_point(st.matrix.data(), px, py, zc, dst_p);
                px = dst_p[0];
                py = dst_p[1];
                zc = dst_p[2];
            }
            if (std::isfinite(px) && std::isfinite(py) && std::isfinite(zc)) {
                cap.set_position_3d_or_field({px, py, zc});
            }

            if (has_group_mat || has_indiv) {
                float rot_scale_mat[16];
                if (has_group_mat && has_indiv) {
                    mat4_mul(st.matrix.data(), st.individual.data(), rot_scale_mat);
                } else if (has_group_mat) {
                    std::memcpy(rot_scale_mat, st.matrix.data(), sizeof(rot_scale_mat));
                } else {
                    std::memcpy(rot_scale_mat, st.individual.data(), sizeof(rot_scale_mat));
                }
                float m_scale[3]{1.0f, 1.0f, 1.0f};
                bindings::RawVec3 m_rot{0.0f, 0.0f, 0.0f};
                mat4_extract_cocos_scale_rot(rot_scale_mat, m_scale, m_rot);
                cap.set_rotation_3d_or_field({rot3d.x + m_rot.x, rot3d.y + m_rot.y, rot3d.z + m_rot.z});
                cap.set_scale_x_or_field(sx0 * m_scale[0]);
                cap.set_scale_y_or_field(sy0 * m_scale[1]);
                cap.set_scale_z_or_field(sz0 * m_scale[2]);
            }
        }

        if (apply_color) {
            saved.real_color = cap.real_color_field();
            saved.real_opacity = cap.real_opacity_field();
            saved.disp_color = cap.displayed_color_field();
            saved.disp_opacity = cap.displayed_opacity_field();
            saved.color_saved = true;
            const auto scaled_c = scale_color3b(saved.disp_color, st.color[0], st.color[1], st.color[2], st.arc_gain);
            const uint8_t scaled_a = scale_opacity_u8(saved.disp_opacity, st.color[3]);
            cap.set_real_color_field(scaled_c);
            cap.update_displayed_color({255, 255, 255});
            cap.set_real_opacity_field(scaled_a);
            cap.update_displayed_opacity(255);
            cap.set_displayed_color_field(scaled_c);
            cap.set_displayed_opacity_field(scaled_a);
        }

        if (apply_clip) {
            saved.gl_program_state = cap.gl_program_state();
            saved.shader_saved = true;
            cap.set_gl_program_state(depth_clip_program_state_);
        }

        saved_arc_caps_.push_back(saved);
    }
}

void NoteGroupRenderService::visit_displaced_notes(void* track_layer, void* renderer, const float* parent_transform,
                                                   uint32_t parent_flags, uint16_t camera_mask,
                                                   const NotePipelineVTables& types, FloorPositionFn floor_position) noexcept {
    if (!collect_visits_ || !in_track_layer_pass_ || !has_active_session() || !active_scene_ ||
        active_track_layer_ != track_layer || !renderer || !parent_transform || !floor_position ||
        !cfg_.isolator || cfg_.isolator->sandbox_mode() != ARK_SANDBOX_OFFLINE) return;
    collect_visits_ = false;
    const auto& b = bindings_.get();
    if (!b.verified_layout || b.gameplay.logic_note_initial_z_offset == 0) return;
    const bindings::GameSceneView scene(active_scene_, b);
    if (scene.track_layer().raw() != track_layer) return;
    const auto game = scene.game_model();
    if (!game || !game.timeline() || !game.logic_chart()) return;
    const auto chart = game.logic_chart();
    auto** begin = chart.all_notes_begin();
    auto** end = chart.all_notes_end();
    auto** timings = chart.timing_vecs_begin();
    auto** timing_end = chart.timing_vecs_end();
    if (!begin || !end || end <= begin || end - begin > 65536 ||
        !timings || !timing_end || timing_end <= timings || timing_end - timings > ARK_NOTE_GROUP_MAX_GROUPS) return;
    const size_t note_count = static_cast<size_t>(end - begin);
    const size_t timing_count = static_cast<size_t>(timing_end - timings);
    const size_t group_cap = std::min(groups_.size(), timing_count);
    if (displaced_chart_begin_ != begin || displaced_chart_count_ != note_count ||
        displaced_group_notes_.size() < group_cap) {
        displaced_group_notes_.assign(group_cap, {});
        for (size_t i = 0; i < note_count; ++i) {
            const bindings::LogicNoteView note(begin[i], b);
            if (!note) continue;
            const auto vt = note.vtable_ptr();
            if ((types.logic_tap == 0 || vt != types.logic_tap) &&
                (types.logic_hold == 0 || vt != types.logic_hold) &&
                (types.logic_arc == 0 || vt != types.logic_arc)) {
                continue;
            }
            const auto gid = static_cast<size_t>(note.timing_group_idx());
            if (gid < group_cap) {
                displaced_group_notes_[gid].push_back(static_cast<uint32_t>(i));
            }
        }
        displaced_chart_begin_ = begin;
        displaced_chart_count_ = note_count;
    }

    const auto now = game.timeline().effective_time_ms();
    std::sort(visited_notes_.begin(), visited_notes_.end());

    // Keep the gameplay model's active set untouched. Replay only notes belonging to
    // timing groups with displaced depth (avoids scanning tens of thousands of normal notes).
    for (size_t gid = 0; gid < group_cap; ++gid) {
        if (!timings[gid]) continue;
        auto& group = groups_[gid];
        if (!group.visible || (group.depth_multiplier == 1.0f && group.depth_offset == 0.0f)) continue;
        const auto& gnotes = displaced_group_notes_[gid];
        if (gnotes.empty()) continue;
        for (const uint32_t idx : gnotes) {
            void* raw_note = begin[idx];
            const bindings::LogicNoteView note(raw_note, b);
            if (!note) continue;
            const auto vt = note.vtable_ptr();
            const bool is_tap = (types.logic_tap != 0 && vt == types.logic_tap);
            const bool is_hold = (types.logic_hold != 0 && vt == types.logic_hold);
            const bool is_arc = (types.logic_arc != 0 && vt == types.logic_arc);
            if (!is_tap && !is_hold && !is_arc) continue;
            if (note.judged_flag() || note.missed_flag() || note.group_hidden() ||
                std::max(note.start_time_ms(), note.end_time_ms()) < now) continue;
            if (std::binary_search(visited_notes_.begin(), visited_notes_.end(),
                                   reinterpret_cast<uintptr_t>(raw_note))) continue;
            if (!group.sampled_floor) {
                group.frame_floor = floor_position(chart.raw(), now, static_cast<int32_t>(gid));
                group.sampled_floor = true;
            }
            // LogicTap/Hold/Arc::update reads int32[2] at logic_note_initial_z_offset (+0x38),
            // adds -floor and truncates to progress_z (+0x30).
            // Calling the logic update itself would also reset Hold/Arc hit flags.
            const auto initial = bindings::detail::read_mem<std::array<int32_t, 2>>(
                raw_note, b.gameplay.logic_note_initial_z_offset);
            const float z0 = static_cast<float>(initial[0]) - group.frame_floor;
            const float z1 = static_cast<float>(initial[1]) - group.frame_floor;
            if (!(std::fabs(z0) < 1.0e9f && std::fabs(z1) < 1.0e9f)) continue;
            const float a = z0 * group.depth_multiplier + group.depth_offset;
            const float c = z1 * group.depth_multiplier + group.depth_offset;
            if (!std::isfinite(a) || !std::isfinite(c) || std::max(a, c) < -10000.0f || std::min(a, c) > 5350.0f) continue;
            const auto render = note.render_note();
            const uintptr_t expected = is_tap ? types.render_tap : (is_hold ? types.render_hold : types.render_arc);
            if (!render || !expected || render.vtable_ptr() != expected || render.logic_note() != raw_note ||
                !render.visible_field() || !note.start_pos() || !note.timing_event()) continue;
            const auto visit = bindings::detail::vslot_fn<VisitFn>(render.raw(), b.gameplay.track_layer_visit_slot);
            if (!visit) continue;
            const int32_t saved_start = note.progress_z();
            const int32_t saved_end = note.end_progress_z();
            note.set_progress_z(static_cast<int32_t>(z0));
            note.set_end_progress_z(static_cast<int32_t>(z1));
            render.update_vcall(now);
            visit(render.raw(), renderer, parent_transform, parent_flags | 1u, camera_mask);
            note.set_progress_z(saved_start);
            note.set_end_progress_z(saved_end);
        }
    }
}

void NoteGroupRenderService::on_track_layer_visit_end(void* track_layer) noexcept {
    if (active_track_layer_ != track_layer) return;
    restore_arc_caps_end();
    in_track_layer_pass_ = false;
    active_track_layer_ = nullptr;
    if (held_arc_count_ > 0) {
        last_held_arc_x_.store(held_arc_x_sum_ / static_cast<float>(held_arc_count_),
                               std::memory_order_release);
        has_last_held_arc_x_.store(true, std::memory_order_release);
    } else {
        has_last_held_arc_x_.store(false, std::memory_order_release);
    }
}

std::optional<float> NoteGroupRenderService::held_arc_x_snapshot() const noexcept {
    if (!has_last_held_arc_x_.load(std::memory_order_acquire)) return std::nullopt;
    return last_held_arc_x_.load(std::memory_order_acquire);
}

const ArkArcColorEntry* NoteGroupRenderService::find_palette_entry(int32_t authored_id) const noexcept {
    const auto& palette = staged_palette_active_.load(std::memory_order_acquire) ? staged_arc_palette_ : arc_palette_;
    for (const auto& entry : palette) {
        if (entry.color_id == authored_id) return &entry;
    }
    return nullptr;
}

const ArkArcColorEntry* NoteGroupRenderService::palette_for_arc(const void* logic_arc) const noexcept {
    const bool use_staged = staged_palette_active_.load(std::memory_order_acquire);
    if (!use_staged && !session_active_.load(std::memory_order_acquire)) return nullptr;
    const auto& palette = use_staged ? staged_arc_palette_ : arc_palette_;
    const auto& states = use_staged ? staged_arc_color_states_ : arc_color_states_;
    if (palette.empty()) return nullptr;
    const auto find_in = [&](int32_t authored_id) noexcept -> const ArkArcColorEntry* {
        for (const auto& entry : palette) {
            if (entry.color_id == authored_id) return &entry;
        }
        return nullptr;
    };
    const auto& b = bindings_.get();
    const bindings::LogicArcNoteView arc(const_cast<void*>(logic_arc), b);
    // Void traces (void_type != 0) stay neutral gray unless explicitly tinted by `tracecol`
    // or a NoteGroup color channel; never apply solid-arc `ark_arc_palette` color/alpha to them.
    if (arc.void_type() != 0) return nullptr;
    const void* state = arc.color_state();
    if (!state) return nullptr;
    const int32_t state_color_id = bindings::LogicColorView(const_cast<void*>(state), b).color_id();
    for (const auto& mapping : states) {
        if (mapping.color_state != state) continue;
        // Mirror and modulo remapping can share one native state across several
        // authored colours: native 0/1 follow the mirrored state color_id while
        // custom IDs (>= 2 or < 0) stay pinned to their authored palette entry.
        if (mapping.shared) {
            const int32_t note_color = arc.color();
            const int32_t eff_id = (note_color >= 2 || note_color < 0) ? note_color : state_color_id;
            return find_in(eff_id);
        }
        const int32_t eff_id = (mapping.authored_id >= 2 || mapping.authored_id < 0)
                                   ? mapping.authored_id
                                   : state_color_id;
        return find_in(eff_id);
    }
    return find_in(state_color_id);
}

bool NoteGroupRenderService::map_authored_arc_color(int32_t authored_id,
                                                    int32_t& out_safe_id) const noexcept {
    const bool use_staged = staged_palette_active_.load(std::memory_order_acquire);
    if (!use_staged && !session_active_.load(std::memory_order_acquire)) return false;
    const auto& palette = use_staged ? staged_arc_palette_ : arc_palette_;
    if (palette.empty()) return false;
    if (!find_palette_entry(authored_id)) return false;
    // Remap arbitrary author color IDs (>= 2 or negative) onto safe native slots [0, 1]
    // so native fixed-size arc color lookup arrays never index out of bounds.
    out_safe_id = (authored_id >= 0 && authored_id <= 1) ? authored_id : (authored_id & 1);
    return true;
}

void NoteGroupRenderService::record_arc_color_state(void* color_state, int32_t authored_id) noexcept {
    if (!color_state) return;
    const bool use_staged = staged_palette_active_.load(std::memory_order_acquire);
    if (!use_staged && !session_active_.load(std::memory_order_acquire)) return;
    auto& states = use_staged ? staged_arc_color_states_ : arc_color_states_;
    for (auto& m : states) {
        if (m.color_state == color_state) {
            m.shared |= (m.authored_id != authored_id);
            return;
        }
    }
    if (states.size() < ARK_ARC_PALETTE_MAX_ENTRIES) {
        states.push_back(ArcColorStateMapping{color_state, authored_id});
    }
}

bool NoteGroupRenderService::resolve_arc_palette_rgb(const void* logic_arc,
                                                     uint32_t& out_high_rgb,
                                                     uint32_t& out_low_rgb,
                                                     bool& out_has_high,
                                                     bool& out_has_low) const noexcept {
    out_has_high = false;
    out_has_low = false;
    if (!logic_arc) return false;
    const ArkArcColorEntry* entry = palette_for_arc(logic_arc);
    if (!entry) return false;

    // Convert 0xRRGGBBAA into Cocos ArcMaterial packed RGB (R | (G << 8) | (B << 16))
    auto unpack_rgb = [](uint32_t rgba) noexcept -> uint32_t {
        const uint32_t r = (rgba >> 24) & 0xFFu;
        const uint32_t g = (rgba >> 16) & 0xFFu;
        const uint32_t bl = (rgba >> 8) & 0xFFu;
        return r | (g << 8) | (bl << 16);
    };
    if (entry->flags & ARK_ARC_COLOR_FLAG_HAS_HIGH) {
        out_high_rgb = unpack_rgb(entry->high_rgba);
        out_has_high = true;
    }
    if (entry->flags & ARK_ARC_COLOR_FLAG_HAS_LOW) {
        out_low_rgb = unpack_rgb(entry->low_rgba);
        out_has_low = true;
    }
    return out_has_high || out_has_low;
}

void NoteGroupRenderService::handle_render_note_visit(StockNoteKind kind,
                                                      void* render_note,
                                                      void* renderer,
                                                      const float* parent_transform,
                                                      uint32_t parent_flags,
                                                      uint16_t camera_mask,
                                                      VisitFn orig) noexcept {
    if (!orig) return;
    if (!in_track_layer_pass_ || !session_active_.load(std::memory_order_acquire) ||
        !render_note || !parent_transform) {
        orig(render_note, renderer, parent_transform, parent_flags, camera_mask);
        return;
    }

    const auto& b = bindings_.get();
    const bindings::RenderNoteView rview(render_note, b);
    void* logic_note = rview.logic_note();
    if (!logic_note) {
        orig(render_note, renderer, parent_transform, parent_flags, camera_mask);
        return;
    }

    const bindings::LogicNoteView lview(logic_note, b);
    int32_t raw_group = lview.timing_group_idx();
    if (kind == StockNoteKind::ArcTap && raw_group == 0 && t_arc_ctx_depth > 0) {
        raw_group = t_arc_ctx_stack[t_arc_ctx_depth - 1].group_id;
    }
    if (raw_group < 0 || static_cast<size_t>(raw_group) >= groups_.size()) {
        orig(render_note, renderer, parent_transform, parent_flags, camera_mask);
        return;
    }

    // Track held non-void arcs for camera follow-tilt snapshot
    if (kind == StockNoteKind::Arc) {
        const bindings::LogicArcNoteView aview(logic_note, b);
        if (aview.void_type() == 0 && (aview.held_flag0() != 0 || aview.held_flag1() != 0)) {
            held_arc_x_sum_ += aview.touch_point().x;
            ++held_arc_count_;
        }
    }

    TimingGroupRenderState& st = groups_[static_cast<size_t>(raw_group)];
    if (!st.visible) {
        return;
    }
    if ((st.active_flags & ARK_NOTE_GROUP_STATE_COLOR) != 0 && st.color[3] <= 0.001f) {
        // Fully transparent groups never draw (custom mesh batches may ignore node alpha).
        return;
    }
    if (collect_visits_ && (kind == StockNoteKind::Tap || kind == StockNoteKind::Hold || kind == StockNoteKind::Arc)) {
        if (visited_notes_.size() == visited_notes_.capacity()) {
            // Never risk double drawing if the entire visit set could not be recorded.
            collect_visits_ = false;
        } else {
            visited_notes_.push_back(reinterpret_cast<uintptr_t>(logic_note));
        }
    }

    // Zero-overhead fast path for unmodified timing groups (critical on 28k+ void trace charts).
    if (st.is_noop && depth_clip_mask_ == 0u && t_group_matrix_depth == 0) {
        orig(render_note, renderer, parent_transform, parent_flags, camera_mask);
        return;
    }

    if (kind == StockNoteKind::Hold && !(st.static_flags & ARK_NOTE_GROUP_STATIC_NO_CLIP)) {
        const auto z0 = lview.progress_z() * st.depth_multiplier + st.depth_offset;
        const auto z1 = lview.end_progress_z() * st.depth_multiplier + st.depth_offset;
        if (std::max(z0, z1) < -10000.0f || std::min(z0, z1) > 5350.0f) return;
    }

    // 1. Compose parent transform: group matrix -> travel angle/drop_rate -> individual pivot
    float composed[16];
    float pre_skew_buf[16];
    float skew_buf[16];
    mat4_identity(skew_buf);
    const float* eff_parent = parent_transform;
    const float* pre_skew_parent = parent_transform;
    uint32_t eff_flags = parent_flags;

    const bool group_root_visit = (t_group_matrix_depth == 0);
    if (group_root_visit && (st.active_flags & ARK_NOTE_GROUP_STATE_MATRIX) != 0 && !st.matrix_is_identity) {
        // Siblings in a timing group can have different parents, even in one camera pass.
        mat4_mul(parent_transform, st.matrix.data(), composed);
        eff_parent = composed;
        std::memcpy(pre_skew_buf, composed, sizeof(pre_skew_buf));
        pre_skew_parent = pre_skew_buf;
        eff_flags |= 1u;
    } else if (group_root_visit) {
        std::memcpy(pre_skew_buf, parent_transform, sizeof(pre_skew_buf));
        pre_skew_parent = pre_skew_buf;
    }

    const bool has_travel_skew = group_root_visit && (
        ((st.active_flags & ARK_NOTE_GROUP_STATE_ANGLE) != 0 &&
         (std::fabs(st.angle_x) > kMatrixEpsilon || std::fabs(st.angle_y) > kMatrixEpsilon)) ||
        ((st.active_flags & ARK_NOTE_GROUP_STATE_DROPRATE) != 0 &&
         std::fabs(st.drop_rate - 1.0f) > kMatrixEpsilon));

    // Nested child RenderArcTapNote inside RenderArcNote::visit:
    // Strip the parent Arc's Z-shear (and parent Arc's Individual pivot) so the 3D ArcTap
    // Sprite3D mesh is NEVER Z-sheared/squashed/inverted, while placing its center along
    // the exact skewed FallDirection * DropRate centerline.
    const bool nested_arctap_from_arc =
        !group_root_visit && kind == StockNoteKind::ArcTap &&
        t_arc_ctx_depth > 0 &&
        t_arc_ctx_stack[t_arc_ctx_depth - 1].group_id == raw_group &&
        (t_arc_ctx_stack[t_arc_ctx_depth - 1].has_skew ||
         t_arc_ctx_stack[t_arc_ctx_depth - 1].has_individual);

    if (nested_arctap_from_arc) {
        const auto& top = t_arc_ctx_stack[t_arc_ctx_depth - 1];
        float rigid_local[16];
        mat4_identity(rigid_local);
        rigid_local[12] = top.arc_pos_x;
        rigid_local[14] = top.arc_pos_z;
        if (top.has_skew) {
            const float z_tap = static_cast<float>(lview.progress_z());
            rigid_local[12] += z_tap * top.skew[8];
            rigid_local[13] += z_tap * top.skew[9];
            rigid_local[14] += z_tap * (top.skew[10] - 1.0f);
        }
        mat4_mul(top.pre_skew_parent, rigid_local, composed);
        eff_parent = composed;
        eff_flags |= 1u;
    } else if (has_travel_skew) {
        const float dr = (st.active_flags & ARK_NOTE_GROUP_STATE_DROPRATE) ? st.drop_rate : 1.0f;
        mat4_build_travel_skew(st.angle_x, st.angle_y, dr, skew_buf);
        float skew_applied[16];
        std::memcpy(skew_applied, skew_buf, sizeof(skew_applied));
        if (kind == StockNoteKind::Tap || kind == StockNoteKind::ArcTap || kind == StockNoteKind::Flick) {
            // A point note's travel moves its centre. Scaling its mesh by DropRate collapses it at zero.
            const float z = static_cast<float>(lview.progress_z());
            skew_applied[12] = z * skew_applied[8];
            skew_applied[13] = z * skew_applied[9];
            skew_applied[14] = z * (skew_applied[10] - 1.0f);
            skew_applied[8] = skew_applied[9] = 0.0f;
            skew_applied[10] = 1.0f;
        }
        float skewed[16];
        mat4_mul(eff_parent, skew_applied, skewed);
        std::memcpy(composed, skewed, sizeof(composed));
        eff_parent = composed;
        eff_flags |= 1u;
    }

    const bool has_individual =
        (st.active_flags & ARK_NOTE_GROUP_STATE_INDIVIDUAL) != 0 && !st.individual_is_identity;
    if (has_individual) {
        const auto pos2 = rview.position();
        const float pz = rview.position_z_field();
        float piv_x = pos2.x;
        float piv_y = pos2.y;
        float piv_z = pz;
        if (kind == StockNoteKind::Arc) {
            // RenderArcNote's Cocos node Y is 0.0f; the actual 3D arc start Y is 100 + 450 * start_y_factor.
            const bindings::LogicArcNoteView aview(logic_note, b);
            piv_y = 100.0f + 450.0f * aview.start_y_factor();
        }
        if (kind == StockNoteKind::Arc && has_travel_skew) {
            // Apply Individual around the post-skew arc start point so Individual rotation/scale
            // is never distorted by travel skew: pre_skew_parent * T(p_skew) * Ind * T(-p_skew) * skew.
            float p_skew[3];
            mat4_transform_point(skew_buf, piv_x, piv_y, piv_z, p_skew);
            float indiv_world[16];
            mat4_apply_individual_pivot(pre_skew_parent, st.individual.data(), p_skew[0], p_skew[1], p_skew[2], indiv_world);
            mat4_mul(indiv_world, skew_buf, composed);
            eff_parent = composed;
            eff_flags |= 1u;
        } else {
            float indiv[16];
            mat4_apply_individual_pivot(eff_parent, st.individual.data(), piv_x, piv_y, piv_z, indiv);
            std::memcpy(composed, indiv, sizeof(composed));
            eff_parent = composed;
            eff_flags |= 1u;
        }
        rview.set_transform_dirty_bits(2u);
    }

    // ArcCreate's individual TRS pivots on the logical note center. Cocos
    // splits that center between the carrier, a translated node and a
    // Sprite3D child. A zero-duration carrier may omit the node translation.
    if (kind == StockNoteKind::ArcTap && (has_individual || has_travel_skew ||
        nested_arctap_from_arc || ((st.active_flags & ARK_NOTE_GROUP_STATE_MATRIX) && !st.matrix_is_identity))) {
        const auto model = rview.arctap_model();
        const auto center = bindings::LogicArcTapNoteView(logic_note, b).local_center();
        if (model && center) {
            const auto pos = rview.position_field();
            const auto local = model.position_field();
            const float z = model.position_z_field();
            const float dx = center->x - pos.x;
            const float dy = center->y - pos.y;
            // Move to the carrier-relative center in group space, then
            // cancel the mesh offset in the rotated/scaled child space.
            if (std::isfinite(dx) && std::isfinite(dy) && std::isfinite(local.x) &&
                std::isfinite(local.y) && std::isfinite(z)) {
                const auto* axes = nested_arctap_from_arc
                    ? t_arc_ctx_stack[t_arc_ctx_depth - 1].pre_skew_parent : pre_skew_parent;
                if (eff_parent != composed) std::memcpy(composed, eff_parent, sizeof(composed));
                for (int row = 0; row < 3; ++row) {
                    composed[12 + row] += axes[row] * dx + axes[4 + row] * dy
                        - (composed[row] * local.x + composed[4 + row] * local.y + composed[8 + row] * z);
                }
                eff_parent = composed;
                eff_flags |= 1u;
            }
        }
    }

    // 2. Apply scoped RGBA tint, static AFF flags, and depth-clip shader (stack-restored after orig)
    const bool apply_color = ((st.active_flags & ARK_NOTE_GROUP_STATE_COLOR) != 0 && !st.color_is_white) ||
                             ((st.active_flags & ARK_NOTE_GROUP_STATE_ARC_GAIN) != 0 && st.arc_gain > 1.0f);
    const float gain = (kind == StockNoteKind::Arc) ? st.arc_gain : 1.0f;
    const bool allow_clip = (st.static_flags & ARK_NOTE_GROUP_STATIC_NO_CLIP) == 0;
    const bool parent_cascades_color = rview.cascade_color_field();
    const bool parent_cascades_opacity = rview.cascade_opacity_field();
    const bool need_child_color = apply_color && !parent_cascades_color;
    const bool need_child_opacity = apply_color && !parent_cascades_opacity;
    const bool need_child_tint = need_child_color || need_child_opacity;

    ScopedNodeVisualRestore self_restore(render_note, b);
    ScopedNodeVisualRestore sub0(nullptr, b);
    ScopedNodeVisualRestore sub1(nullptr, b);
    ScopedNodeVisualRestore sub2(nullptr, b);

    // Inline stack buffer for hiding Tap-to-ArcTap connection nodes without heap allocation
    constexpr size_t kMaxInlineConnections = 16;
    struct ConnRestore {
        void* node = nullptr;
        bool orig_vis = true;
    };
    ConnRestore conn_restores[kMaxInlineConnections]{};
    size_t conn_restore_count = 0;

    if (apply_color) {
        self_restore.tint_temporarily(st.color[0], st.color[1], st.color[2], st.color[3], gain);
    }

    auto tint_child_if_needed = [&](ScopedNodeVisualRestore& sub, float child_gain) noexcept {
        if (!need_child_tint && !(child_gain > 1.0f)) return;
        const float cr = need_child_color ? st.color[0] : 1.0f;
        const float cg = need_child_color ? st.color[1] : 1.0f;
        const float cb = need_child_color ? st.color[2] : 1.0f;
        const float ca = need_child_opacity ? st.color[3] : 1.0f;
        sub.tint_temporarily(cr, cg, cb, ca, child_gain);
    };

    const auto side = st.static_flags & (ARK_NOTE_GROUP_STATIC_LIGHT | ARK_NOTE_GROUP_STATIC_CONFLICT);
    const auto& skin = note_textures_[(side & ARK_NOTE_GROUP_STATIC_CONFLICT) ? 1 : 0];
    ScopedArcTapSkin arctap_skin;
    ScopedQueuedQuad queued_body;
    bool arc_body_cascades_color = false;
    bool arc_body_cascades_opacity = false;
    if (kind == StockNoteKind::Tap) {
        if (auto body = rview.tap_body_sprite()) {
            sub0.node = body;
            if (side) sub0.swap_texture_temporarily(body, skin[0].get());
            tint_child_if_needed(sub0, 1.0f);
            if (apply_color) queued_body.capture(body, queued_quads_, used_quads_);
        }
        if ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_CONNECTION) != 0) {
            auto* cb = lview.tap_connections_begin();
            auto* ce = lview.tap_connections_end();
            if (cb && ce && ce > cb) {
                const size_t n = std::min<size_t>(static_cast<size_t>(ce - cb), kMaxInlineConnections);
                for (size_t i = 0; i < n; ++i) {
                    if (cb[i]) {
                        const bindings::CocosNodeView cv(cb[i], b);
                        conn_restores[conn_restore_count++] = ConnRestore{cb[i], cv.visible_field()};
                        cv.set_visible_field(false);
                    }
                }
            }
        }
    } else if (kind == StockNoteKind::Hold) {
        if (auto body = rview.hold_body_sprite()) {
            sub0.node = body;
            if (side && note_textures_loaded_) {
                const bool bright = body.texture() && (body.texture() == note_textures_[0][2].get() ||
                                                        body.texture() == note_textures_[1][2].get());
                sub0.swap_texture_temporarily(body, skin[bright ? 2 : 1].get());
            }
            tint_child_if_needed(sub0, 1.0f);
            if (apply_color) queued_body.capture(body, queued_quads_, used_quads_);
            if (allow_clip && (depth_clip_mask_ & ARK_NOTE_DEPTH_CLIP_HOLD) != 0 && depth_clip_program_state_) {
                sub0.swap_shader_temporarily(depth_clip_program_state_);
            }
        }
    } else if (kind == StockNoteKind::Arc) {
        if (auto head = rview.arc_head_node()) {
            sub0.node = head;
            if ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_HEAD) != 0) {
                sub0.hide_temporarily();
            } else {
                tint_child_if_needed(sub0, gain);
            }
        }
        // Detached ArcCap lives under TrackLayer::arc_caps_container and is synchronized
        // in hooked arc_caps_container::visit right after TrackLayer::prepare_render().
        if (auto body = rview.arc_body_node()) {
            sub2.node = body;
            tint_child_if_needed(sub2, 1.0f);
            arc_body_cascades_color = apply_color && body.cascade_color_field();
            arc_body_cascades_opacity = apply_color && body.cascade_opacity_field();
        }
    } else if (kind == StockNoteKind::ArcTap) {
        if (auto model = rview.arctap_model()) {
            sub0.node = model;
            tint_child_if_needed(sub0, 1.0f);
            if (side && rview.visible_field() && model.visible_field() &&
                rview.arctap_supports_side() && depth_clip_backend_.retain_note_model) {
                static constexpr std::string_view paths[] = {
                    "models/tap_l.obj", "models/tap_d.obj", "models/sfx_l.obj", "models/sfx_d.obj"};
                const size_t idx = (rview.arctap_sfx() ? 2u : 0u) +
                                   ((side & ARK_NOTE_GROUP_STATIC_CONFLICT) ? 1u : 0u);
                auto& pool = arctap_models_[idx];
                if (pool.used == pool.models.size() && !pool.unavailable) {
                    auto instance = depth_clip_backend_.retain_note_model(paths[idx]);
                    if (instance) pool.models.push_back(std::move(instance));
                    else pool.unavailable = true;
                }
                if (pool.used < pool.models.size()) {
                    arctap_skin.apply(model, {pool.models[pool.used++].get(), b});
                }
            }
        }
        if (auto shadow = rview.arctap_ground_shadow()) {
            sub1.node = shadow;
            if ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_SHADOW) != 0) {
                sub1.hide_temporarily();
            } else {
                tint_child_if_needed(sub1, 1.0f);
            }
        }
    }

    const bool restore_maya = (kind == StockNoteKind::ArcTap) &&
                              ((st.static_flags & ARK_NOTE_GROUP_STATIC_MAYA) != 0);
    const bool orig_maya = restore_maya ? rview.arctap_maya_hidden() : false;
    if (restore_maya) rview.set_arctap_maya_hidden(true);

    struct ArcCtxScope {
        bool pushed = false;
        ArcCtxScope(bool enable,
                    void* logic_arc,
                    int32_t gid,
                    const float* pre_skew,
                    float arc_x,
                    float arc_z,
                    const float* skew_m,
                    bool skewed,
                    bool indiv,
                    bool casc_color,
                    bool casc_opacity) noexcept {
            if (enable && t_arc_ctx_depth < kMaxArcVisitNest) {
                auto& ctx = t_arc_ctx_stack[t_arc_ctx_depth++];
                ctx.logic_arc = logic_arc;
                ctx.group_id = gid;
                std::memcpy(ctx.pre_skew_parent, pre_skew, sizeof(ctx.pre_skew_parent));
                ctx.arc_pos_x = arc_x;
                ctx.arc_pos_z = arc_z;
                std::memcpy(ctx.skew, skew_m, sizeof(ctx.skew));
                ctx.has_skew = skewed;
                ctx.has_individual = indiv;
                ctx.cascaded_color_to_segments = casc_color;
                ctx.cascaded_opacity_to_segments = casc_opacity;
                pushed = true;
            }
        }
        ~ArcCtxScope() noexcept {
            if (pushed) --t_arc_ctx_depth;
        }
    } arc_ctx_scope(kind == StockNoteKind::Arc &&
                        ((group_root_visit && (has_travel_skew || has_individual)) || apply_color || side),
                    logic_note,
                    raw_group,
                    pre_skew_parent,
                    rview.position().x,
                    rview.position_z_field(),
                    skew_buf,
                    has_travel_skew,
                    has_individual,
                    arc_body_cascades_color,
                    arc_body_cascades_opacity);

    struct GroupDepthScope {
        bool active;
        explicit GroupDepthScope(bool a) : active(a) { if (active) ++t_group_matrix_depth; }
        ~GroupDepthScope() { if (active) --t_group_matrix_depth; }
    } depth_scope(group_root_visit && eff_parent != parent_transform);
    orig(render_note, renderer, eff_parent, eff_flags, camera_mask);

    if (restore_maya) rview.set_arctap_maya_hidden(orig_maya);
    for (size_t i = 0; i < conn_restore_count; ++i) {
        bindings::CocosNodeView(conn_restores[i].node, b).set_visible_field(conn_restores[i].orig_vis);
    }
}

void NoteGroupRenderService::handle_arc_segment_visit(void* arc_segment,
                                                      void* renderer,
                                                      const float* parent_transform,
                                                      uint32_t parent_flags,
                                                      uint16_t camera_mask,
                                                      VisitFn orig) noexcept {
    if (!orig) return;
    if (!in_track_layer_pass_ || !session_active_.load(std::memory_order_acquire) ||
        !arc_segment || !parent_transform) {
        orig(arc_segment, renderer, parent_transform, parent_flags, camera_mask);
        return;
    }

    const auto& b = bindings_.get();
    const bindings::ArcMeshSegmentView seg(arc_segment, b);
    void* logic_arc = seg.logic_arc_note();
    if (!logic_arc) {
        orig(arc_segment, renderer, parent_transform, parent_flags, camera_mask);
        return;
    }

    const int32_t raw_group = bindings::LogicNoteView(logic_arc, b).timing_group_idx();
    if (raw_group < 0 || static_cast<size_t>(raw_group) >= groups_.size()) {
        orig(arc_segment, renderer, parent_transform, parent_flags, camera_mask);
        return;
    }

    const TimingGroupRenderState& st = groups_[static_cast<size_t>(raw_group)];
    if (!st.visible) return;
    if ((st.active_flags & ARK_NOTE_GROUP_STATE_COLOR) != 0 && st.color[3] <= 0.001f) return;

    // Zero-overhead fast path for unmodified timing groups with no depth-clip / palette alpha work.
    if (st.is_noop && depth_clip_mask_ == 0u && t_arc_ctx_depth == 0 &&
        (arc_palette_.empty() || bindings::LogicArcNoteView(logic_arc, b).void_type() != 0)) {
        orig(arc_segment, renderer, parent_transform, parent_flags, camera_mask);
        return;
    }

    const auto seg_start = seg.start_position();
    const auto seg_end = seg.end_position();
    const bool displaced_depth =
        std::fabs(st.depth_multiplier - 1.0f) > kMatrixEpsilon ||
        std::fabs(st.depth_offset) > kMatrixEpsilon;

    // Visual-space depth culling & fade recovery for slowed/accelerated/Z-shifted arcs.
    float visual_fade_override = -1.0f;
    if (displaced_depth && seg_start && seg_end) {
        const bindings::LogicArcNoteView aview(logic_arc, b);
        const float arc_pz = static_cast<float>(aview.progress_z());
        const float raw_z0 = seg_start->z + arc_pz;
        const float raw_z1 = seg_end->z + arc_pz;
        const float vis_z0 = raw_z0 * st.depth_multiplier + st.depth_offset;
        const float vis_z1 = raw_z1 * st.depth_multiplier + st.depth_offset;
        if (std::isfinite(vis_z0) && std::isfinite(vis_z1)) {
            if ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_CLIP) == 0) {
                if (std::max(vis_z0, vis_z1) < -10000.0f || std::min(vis_z0, vis_z1) > 5350.0f) {
                    return;
                }
            }
            // Native RenderArcNote::update fades segments using raw -(seg_end_z + progress_z) vs 9500.
            // Recover visual-space opacity when raw Z exceeded -9000 but visual Z is still well in view.
            if (std::min(raw_z0, raw_z1) < -9000.0f && std::max(vis_z0, vis_z1) > -10000.0f) {
                const float vis_fade = std::clamp((10000.0f + std::max(vis_z0, vis_z1)) / 1000.0f, 0.0f, 1.0f);
                const float base_max = (aview.void_type() != 0) ? 0.4779405f : 0.8823592f;
                visual_fade_override = base_max * vis_fade;
            }
        }
    }

    const bool apply_color = ((st.active_flags & ARK_NOTE_GROUP_STATE_COLOR) != 0 && !st.color_is_white) ||
                             ((st.active_flags & ARK_NOTE_GROUP_STATE_ARC_GAIN) != 0 && st.arc_gain > 1.0f);
    const bool allow_clip = (st.static_flags & ARK_NOTE_GROUP_STATIC_NO_CLIP) == 0;
    const bool in_parent_arc_ctx =
        t_arc_ctx_depth > 0 && t_arc_ctx_stack[t_arc_ctx_depth - 1].logic_arc == logic_arc;
    const bool parent_cascaded_color =
        in_parent_arc_ctx &&
        t_arc_ctx_stack[t_arc_ctx_depth - 1].cascaded_color_to_segments &&
        seg.cascade_color_field();
    const bool parent_cascaded_opacity =
        in_parent_arc_ctx &&
        t_arc_ctx_stack[t_arc_ctx_depth - 1].cascaded_opacity_to_segments &&
        seg.cascade_opacity_field();

    const float eff_r = parent_cascaded_color ? 1.0f : st.color[0];
    const float eff_g = parent_cascaded_color ? 1.0f : st.color[1];
    const float eff_b = parent_cascaded_color ? 1.0f : st.color[2];
    const float eff_group_a = parent_cascaded_opacity ? 1.0f : st.color[3];
    const bool need_aux_tint = apply_color && (!parent_cascaded_color || !parent_cascaded_opacity);

    // Optional ArcPalette alpha override on faces
    float palette_alpha = 1.0f;
    if (!arc_palette_.empty()) {
        if (const auto* entry = palette_for_arc(logic_arc);
            entry && (entry->flags & ARK_ARC_COLOR_FLAG_HAS_ALPHA) != 0) {
            palette_alpha = static_cast<float>(entry->high_rgba & 0xFFu) / 255.0f;
        }
    }
    const float face_alpha_mult = eff_group_a * palette_alpha;
    const bool tint_faces =
        need_aux_tint ||
        st.arc_gain > 1.0f ||
        std::fabs(face_alpha_mult - 1.0f) > kMatrixEpsilon;

    const bool apply_arc_depth_clip =
        allow_clip && (depth_clip_mask_ & ARK_NOTE_DEPTH_CLIP_ARC) != 0 && depth_clip_program_state_ != nullptr;
    const bool need_head_unshear =
        (st.static_flags & ARK_NOTE_GROUP_STATIC_NO_HEAD) == 0 &&
        t_arc_ctx_depth > 0 &&
        t_arc_ctx_stack[t_arc_ctx_depth - 1].group_id == raw_group &&
        t_arc_ctx_stack[t_arc_ctx_depth - 1].has_skew &&
        seg_start;
    const bool need_static_hide =
        (st.static_flags & (ARK_NOTE_GROUP_STATIC_NO_SHADOW |
                            ARK_NOTE_GROUP_STATIC_NO_HEIGHT_INDICATOR |
                            ARK_NOTE_GROUP_STATIC_NO_HEAD)) != 0;
    if (!apply_color && !tint_faces && !apply_arc_depth_clip &&
        visual_fade_override < 0.0f && !need_head_unshear && !need_static_hide) {
        orig(arc_segment, renderer, parent_transform, parent_flags, camera_mask);
        return;
    }

    ScopedNodeVisualRestore left_face(seg.left_face().raw(), b);
    ScopedNodeVisualRestore right_face(seg.right_face().raw(), b);
    ScopedNodeVisualRestore shadow(seg.shadow_sprite().raw(), b);
    ScopedNodeVisualRestore height_ind(seg.height_indicator().raw(), b);
    ScopedNodeVisualRestore left_head(seg.left_head().raw(), b);
    ScopedNodeVisualRestore right_head(seg.right_head().raw(), b);
    ScopedSpriteQuadRestore left_head_quad;
    ScopedSpriteQuadRestore right_head_quad;

    auto apply_face_tint = [&](ScopedNodeVisualRestore& face) noexcept {
        if (!face.node) return;
        if (visual_fade_override >= 0.0f) {
            const float total_alpha = std::clamp(st.color[3] * palette_alpha, 0.0f, 1.0f);
            const uint8_t target_a = clamp_u8_color(255.0f * visual_fade_override * total_alpha);
            if (face.node.displayed_opacity_field() < target_a) {
                face.tint_temporarily_override_opacity(eff_r, eff_g, eff_b, target_a, st.arc_gain);
                return;
            }
        }
        if (tint_faces) {
            face.tint_temporarily(eff_r, eff_g, eff_b, face_alpha_mult, st.arc_gain);
        }
    };

    apply_face_tint(left_face);
    apply_face_tint(right_face);
    if (apply_arc_depth_clip) {
        left_face.swap_shader_temporarily(depth_clip_program_state_);
        right_face.swap_shader_temporarily(depth_clip_program_state_);
    }

    if ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_SHADOW) != 0) {
        shadow.hide_temporarily();
    } else if (need_aux_tint) {
        shadow.tint_temporarily(eff_r, eff_g, eff_b, eff_group_a, 1.0f);
    }

    if ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_HEIGHT_INDICATOR) != 0) {
        height_ind.hide_temporarily();
    } else if (need_aux_tint) {
        height_ind.tint_temporarily(eff_r, eff_g, eff_b, eff_group_a, 1.0f);
    }

    // Compensate ArcHead Z-shear (or hide at singular kz ~= 0) so the +half_w head tip
    // never shears diagonally or inverts backward into a bowtie under angle/DropRate skew.
    bool singular_skew_head = false;
    if (need_head_unshear) {
        const auto& top = t_arc_ctx_stack[t_arc_ctx_depth - 1];
        const float kx = top.skew[8];
        const float ky = top.skew[9];
        const float kz = top.skew[10];
        if (std::fabs(kz) <= 1e-3f) {
            singular_skew_head = true;
        } else {
            left_head_quad.unshear_head_temporarily(seg.left_head(), seg_start->z, kx, ky, kz);
            right_head_quad.unshear_head_temporarily(seg.right_head(), seg_start->z, kx, ky, kz);
        }
    }

    if ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_HEAD) != 0 || singular_skew_head) {
        left_head.hide_temporarily();
        right_head.hide_temporarily();
    } else {
        apply_face_tint(left_head);
        apply_face_tint(right_head);
        if (apply_arc_depth_clip) {
            left_head.swap_shader_temporarily(depth_clip_program_state_);
            right_head.swap_shader_temporarily(depth_clip_program_state_);
        }
    }

    ScopedQueuedQuad queued[6];
    if (apply_color || tint_faces || visual_fade_override >= 0.0f || need_head_unshear) {
        const bool color_trace = bindings::LogicArcNoteView(logic_arc, b).void_type() != 0 &&
            (st.active_flags & ARK_NOTE_GROUP_STATE_COLOR) &&
            (st.color[0] != 1.0f || st.color[1] != 1.0f || st.color[2] != 1.0f);
        const auto trace_rgb = scale_color3b({255, 255, 255}, st.color[0], st.color[1], st.color[2], st.arc_gain);
        auto capture_face = [&](size_t index, const ScopedNodeVisualRestore& face) {
            if (!face.node) return;
            const auto base = face.restore_color ? face.orig_real_color : face.node.real_color_field();
            // ACE traces have a neutral base. Replace only the stock violet tint,
            // preserving an explicit tracecol and the native fade/vertex alpha.
            const bool stock = base.r == 145 && base.g == 120 && base.b == 170;
            queued[index].capture({face.node.raw(), b}, queued_quads_, used_quads_,
                                  color_trace && stock ? &trace_rgb : nullptr);
        };
        capture_face(0, left_face);
        capture_face(1, right_face);
        capture_face(2, left_head);
        capture_face(3, right_head);
        if (apply_color) {
            queued[4].capture(seg.shadow_sprite(), queued_quads_, used_quads_);
            queued[5].capture(seg.height_indicator(), queued_quads_, used_quads_);
        }
    }
    orig(arc_segment, renderer, parent_transform, parent_flags, camera_mask);
}

} // namespace ark::runtime
