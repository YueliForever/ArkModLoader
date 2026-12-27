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
    bindings::RawColor3B orig_disp_color{255, 255, 255};
    uint8_t orig_disp_opacity = 255;
    bool restore_shader = false;
    void* orig_shader = nullptr;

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

    void tint_temporarily(float r, float g, float b, float a, float gain) noexcept {
        if (!node) return;
        if (!restore_color) {
            orig_disp_color = node.displayed_color_field();
            orig_disp_opacity = node.displayed_opacity_field();
            restore_color = true;
        }
        node.set_displayed_color_field(scale_color3b(orig_disp_color, r, g, b, gain));
        node.set_displayed_opacity_field(scale_opacity_u8(orig_disp_opacity, a));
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

    ~ScopedNodeVisualRestore() noexcept {
        if (!active || !node) return;
        if (restore_shader) node.set_gl_program_state(orig_shader);
        if (restore_color) {
            node.set_displayed_color_field(orig_disp_color);
            node.set_displayed_opacity_field(orig_disp_opacity);
        }
        if (restore_vis) node.set_visible_field(orig_vis);
    }
};

} // namespace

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
                                                                       bool hot_path) noexcept {
    if (!cfg_.isolator) return ARK_NOTE_GROUP_OFFLINE_REQUIRED;
    if (cfg_.isolator->sandbox_mode() != ARK_SANDBOX_OFFLINE) {
        write_latched_ = false;
        return ARK_NOTE_GROUP_OFFLINE_REQUIRED;
    }
    if (hot_path && write_latched_ && write_latched_run_id_ == active_run_id_) {
        return ARK_NOTE_GROUP_OK;
    }
    if (!cfg_.isolator->protect_write(active_scene_, active_run_id_, reason)) {
        write_latched_ = false;
        return ARK_NOTE_GROUP_OFFLINE_REQUIRED;
    }
    write_latched_ = true;
    write_latched_run_id_ = active_run_id_;
    return ARK_NOTE_GROUP_OK;
}

void NoteGroupRenderService::set_active_run_context(void* scene, uint64_t run_id) noexcept {
    std::lock_guard lock(control_mutex_);
    if (active_scene_ != scene || active_run_id_ != run_id) {
        active_scene_ = scene;
        active_run_id_ = run_id;
        write_latched_ = false;
        write_latched_run_id_ = 0;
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
    session_active_.store(false, std::memory_order_release);
    active_session_id_ = 0;
    session_owner_mod_.clear();
    session_owner_token_.reset();
    groups_.clear();
    visited_notes_.clear();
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
    if (const auto st = enforce_offline_write("note_group_render.begin_session", /*hot_path=*/false);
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

    if (const auto st = enforce_offline_write("note_group.state", /*hot_path=*/true);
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
    // Z component of GroupMatrix * (base + travel * z). The constant term tracks
    // group translation. X/Y-to-Z rotation of each lane is left to the visit matrix.
    float travel[16];
    mat4_build_travel_skew(dst.angle_x, dst.angle_y,
                           (f & ARK_NOTE_GROUP_STATE_DROPRATE) ? dst.drop_rate : 1.0f, travel);
    dst.depth_multiplier = dst.matrix[2] * travel[8] + dst.matrix[6] * travel[9] + dst.matrix[10] * travel[10];
    dst.depth_offset = dst.matrix[14];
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
    if (const auto st = enforce_offline_write("note_group_render.arc_palette", /*hot_path=*/false);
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
    if (const auto st = enforce_offline_write("note_group_render.depth_clip", /*hot_path=*/false);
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
    if (const auto st = enforce_offline_write("note_group_render.reproject", /*hot_path=*/false);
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

void NoteGroupRenderService::on_track_layer_visit_begin(void* track_layer, uint32_t camera_mask) noexcept {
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

void NoteGroupRenderService::visit_displaced_notes(void* track_layer, void* renderer, const float* parent_transform,
                                                   uint32_t parent_flags, uint16_t camera_mask,
                                                   const NotePipelineVTables& types, FloorPositionFn floor_position) noexcept {
    if (!collect_visits_ || !in_track_layer_pass_ || !has_active_session() || !active_scene_ ||
        active_track_layer_ != track_layer || !renderer || !parent_transform || !floor_position ||
        !cfg_.isolator || cfg_.isolator->sandbox_mode() != ARK_SANDBOX_OFFLINE) return;
    collect_visits_ = false;
    const auto& b = bindings_.get();
    // The paired absolute Z values after progress_z were checked in these builds only.
    if (!b.verified_layout || (b.profile_id != "android-arm64-831159a0" &&
        b.profile_id != "android-arm64-bddf7389" && b.profile_id != "ios-arm64-e0598f23")) return;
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
    const auto now = game.timeline().effective_time_ms();
    std::sort(visited_notes_.begin(), visited_notes_.end());

    // Keep the gameplay model's active set untouched. Use only existing, correctly paired
    // ground renderers. ArcTap placement needs its parent arc mesh and cannot be replayed alone.
    for (auto** it = begin; it != end; ++it) {
        const bindings::LogicNoteView note(*it, b);
        if (!note) continue;
        const auto vt = note.vtable_ptr();
        if (!vt || (vt != types.logic_tap && vt != types.logic_hold)) continue;
        const auto gid = static_cast<size_t>(note.timing_group_idx());
        if (gid >= groups_.size() || gid >= static_cast<size_t>(timing_end - timings) || !timings[gid]) continue;
        auto& group = groups_[gid];
        if (!group.visible || (group.depth_multiplier == 1.0f && group.depth_offset == 0.0f) ||
            note.judged_flag() || note.missed_flag() || note.group_hidden() ||
            std::max(note.start_time_ms(), note.end_time_ms()) < now) continue;
        if (std::binary_search(visited_notes_.begin(), visited_notes_.end(), reinterpret_cast<uintptr_t>(*it))) continue;
        if (!group.sampled_floor) {
            group.frame_floor = floor_position(chart.raw(), now, static_cast<int32_t>(gid));
            group.sampled_floor = true;
        }
        // LogicTap/Hold::update reads int32[2] at +0x38, adds -floor and truncates to +0x30.
        // Calling the logic update itself would also reset Hold's hit flags.
        const auto initial = bindings::detail::read_mem<std::array<int32_t, 2>>(
            *it, b.gameplay.logic_note_progress_z_offset + 2 * sizeof(int32_t));
        const float z0 = static_cast<float>(initial[0]) - group.frame_floor;
        const float z1 = static_cast<float>(initial[1]) - group.frame_floor;
        if (!(std::fabs(z0) < 1.0e9f && std::fabs(z1) < 1.0e9f)) continue;
        const float a = z0 * group.depth_multiplier + group.depth_offset;
        const float c = z1 * group.depth_multiplier + group.depth_offset;
        if (!std::isfinite(a) || !std::isfinite(c) || std::max(a, c) < -10000.0f || std::min(a, c) > 5350.0f) continue;
        const auto render = note.render_note();
        const auto expected = (vt == types.logic_tap) ? types.render_tap : types.render_hold;
        if (!render || !expected || render.vtable_ptr() != expected || render.logic_note() != *it ||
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

void NoteGroupRenderService::on_track_layer_visit_end(void* track_layer) noexcept {
    if (active_track_layer_ != track_layer) return;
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
    const int32_t raw_group = lview.timing_group_idx();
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
    if (collect_visits_ && (kind == StockNoteKind::Tap || kind == StockNoteKind::Hold)) {
        if (visited_notes_.size() == visited_notes_.capacity()) {
            // Never risk double drawing if the entire visit set could not be recorded.
            collect_visits_ = false;
        } else {
            visited_notes_.push_back(reinterpret_cast<uintptr_t>(logic_note));
        }
    }

    // 1. Compose parent transform: group matrix -> travel angle/drop_rate -> individual pivot
    float composed[16];
    const float* eff_parent = parent_transform;
    uint32_t eff_flags = parent_flags;

    if ((st.active_flags & ARK_NOTE_GROUP_STATE_MATRIX) != 0 && !st.matrix_is_identity) {
        // Siblings in a timing group can have different parents, even in one camera pass.
        mat4_mul(parent_transform, st.matrix.data(), composed);
        eff_parent = composed;
        eff_flags |= 1u;
    }

    const bool has_travel_skew =
        ((st.active_flags & ARK_NOTE_GROUP_STATE_ANGLE) != 0 &&
         (std::fabs(st.angle_x) > kMatrixEpsilon || std::fabs(st.angle_y) > kMatrixEpsilon)) ||
        ((st.active_flags & ARK_NOTE_GROUP_STATE_DROPRATE) != 0 &&
         std::fabs(st.drop_rate - 1.0f) > kMatrixEpsilon);
    if (has_travel_skew) {
        float skew[16];
        const float dr = (st.active_flags & ARK_NOTE_GROUP_STATE_DROPRATE) ? st.drop_rate : 1.0f;
        mat4_build_travel_skew(st.angle_x, st.angle_y, dr, skew);
        if (kind == StockNoteKind::Tap || kind == StockNoteKind::ArcTap || kind == StockNoteKind::Flick) {
            // A point note's travel moves its centre. Scaling its mesh by DropRate collapses it at zero.
            const float z = static_cast<float>(lview.progress_z());
            skew[12] = z * skew[8];
            skew[13] = z * skew[9];
            skew[14] = z * (skew[10] - 1.0f);
            skew[8] = skew[9] = 0.0f;
            skew[10] = 1.0f;
        }
        float skewed[16];
        mat4_mul(eff_parent, skew, skewed);
        std::memcpy(composed, skewed, sizeof(composed));
        eff_parent = composed;
        eff_flags |= 1u;
    }

    if ((st.active_flags & ARK_NOTE_GROUP_STATE_INDIVIDUAL) != 0 && !st.individual_is_identity) {
        const auto pos2 = rview.position();
        const float pz = rview.position_z_field();
        float indiv[16];
        mat4_apply_individual_pivot(eff_parent, st.individual.data(), pos2.x, pos2.y, pz, indiv);
        std::memcpy(composed, indiv, sizeof(composed));
        eff_parent = composed;
        eff_flags |= 1u;
        rview.set_transform_dirty_bits(2u);
    }

    // 2. Apply scoped RGBA tint, static AFF flags, and depth-clip shader (stack-restored after orig)
    const bool apply_color = ((st.active_flags & ARK_NOTE_GROUP_STATE_COLOR) != 0 && !st.color_is_white) ||
                             ((st.active_flags & ARK_NOTE_GROUP_STATE_ARC_GAIN) != 0 && st.arc_gain > 1.0f);
    const float gain = (kind == StockNoteKind::Arc) ? st.arc_gain : 1.0f;
    const bool allow_clip = (st.static_flags & ARK_NOTE_GROUP_STATIC_NO_CLIP) == 0;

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

    if (kind == StockNoteKind::Tap) {
        if (auto body = rview.tap_body_sprite()) {
            sub0.node = body;
            if (apply_color) sub0.tint_temporarily(st.color[0], st.color[1], st.color[2], st.color[3], 1.0f);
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
            if (apply_color) sub0.tint_temporarily(st.color[0], st.color[1], st.color[2], st.color[3], 1.0f);
            if (allow_clip && (depth_clip_mask_ & ARK_NOTE_DEPTH_CLIP_HOLD) != 0 && depth_clip_program_state_) {
                sub0.swap_shader_temporarily(depth_clip_program_state_);
            }
        }
    } else if (kind == StockNoteKind::Arc) {
        if (auto head = rview.arc_head_node()) {
            sub0.node = head;
            if ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_HEAD) != 0) {
                sub0.hide_temporarily();
            } else if (apply_color) {
                sub0.tint_temporarily(st.color[0], st.color[1], st.color[2], st.color[3], gain);
            }
        }
        if (auto cap = rview.arc_cap_sprite()) {
            sub1.node = cap;
            if ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_ARC_CAP) != 0) {
                sub1.hide_temporarily();
            } else {
                if (apply_color) sub1.tint_temporarily(st.color[0], st.color[1], st.color[2], st.color[3], gain);
                if (allow_clip && (depth_clip_mask_ & ARK_NOTE_DEPTH_CLIP_ARC_CAP) != 0 && depth_clip_program_state_) {
                    sub1.swap_shader_temporarily(depth_clip_program_state_);
                }
            }
        }
        if (auto body = rview.arc_body_node()) {
            sub2.node = body;
            if (apply_color) sub2.tint_temporarily(st.color[0], st.color[1], st.color[2], st.color[3], gain);
        }
    } else if (kind == StockNoteKind::ArcTap) {
        if (auto model = rview.arctap_model()) {
            sub0.node = model;
            if (apply_color) sub0.tint_temporarily(st.color[0], st.color[1], st.color[2], st.color[3], 1.0f);
        }
        if (auto shadow = rview.arctap_ground_shadow()) {
            sub1.node = shadow;
            if ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_SHADOW) != 0) {
                sub1.hide_temporarily();
            } else if (apply_color) {
                sub1.tint_temporarily(st.color[0], st.color[1], st.color[2], st.color[3], 1.0f);
            }
        }
    }

    const bool restore_maya = (kind == StockNoteKind::ArcTap) &&
                              ((st.static_flags & ARK_NOTE_GROUP_STATIC_MAYA) != 0);
    const bool orig_maya = restore_maya ? rview.arctap_maya_hidden() : false;
    if (restore_maya) rview.set_arctap_maya_hidden(true);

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

    const bool apply_color = ((st.active_flags & ARK_NOTE_GROUP_STATE_COLOR) != 0 && !st.color_is_white) ||
                             ((st.active_flags & ARK_NOTE_GROUP_STATE_ARC_GAIN) != 0 && st.arc_gain > 1.0f);
    const bool allow_clip = (st.static_flags & ARK_NOTE_GROUP_STATIC_NO_CLIP) == 0;

    // Optional ArcPalette alpha override on faces
    float alpha_mult = st.color[3];
    if (!arc_palette_.empty()) {
        if (const auto* entry = palette_for_arc(logic_arc);
            entry && (entry->flags & ARK_ARC_COLOR_FLAG_HAS_ALPHA) != 0) {
            alpha_mult *= static_cast<float>(entry->high_rgba & 0xFFu) / 255.0f;
        }
    }
    const bool tint_faces = apply_color || std::fabs(alpha_mult - 1.0f) > kMatrixEpsilon;

    ScopedNodeVisualRestore left_face(seg.left_face().raw(), b);
    ScopedNodeVisualRestore right_face(seg.right_face().raw(), b);
    ScopedNodeVisualRestore shadow(seg.shadow_sprite().raw(), b);
    ScopedNodeVisualRestore height_ind(seg.height_indicator().raw(), b);
    ScopedNodeVisualRestore left_head(seg.left_head().raw(), b);
    ScopedNodeVisualRestore right_head(seg.right_head().raw(), b);

    if (tint_faces) {
        left_face.tint_temporarily(st.color[0], st.color[1], st.color[2], alpha_mult, st.arc_gain);
        right_face.tint_temporarily(st.color[0], st.color[1], st.color[2], alpha_mult, st.arc_gain);
    }
    if (allow_clip && (depth_clip_mask_ & ARK_NOTE_DEPTH_CLIP_ARC) != 0 && depth_clip_program_state_) {
        left_face.swap_shader_temporarily(depth_clip_program_state_);
        right_face.swap_shader_temporarily(depth_clip_program_state_);
    }

    if ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_SHADOW) != 0) {
        shadow.hide_temporarily();
    } else if (apply_color) {
        shadow.tint_temporarily(st.color[0], st.color[1], st.color[2], st.color[3], 1.0f);
    }

    if ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_HEIGHT_INDICATOR) != 0) {
        height_ind.hide_temporarily();
    } else if (apply_color) {
        height_ind.tint_temporarily(st.color[0], st.color[1], st.color[2], st.color[3], 1.0f);
    }

    if ((st.static_flags & ARK_NOTE_GROUP_STATIC_NO_HEAD) != 0) {
        left_head.hide_temporarily();
        right_head.hide_temporarily();
    } else if (tint_faces) {
        left_head.tint_temporarily(st.color[0], st.color[1], st.color[2], alpha_mult, st.arc_gain);
        right_head.tint_temporarily(st.color[0], st.color[1], st.color[2], alpha_mult, st.arc_gain);
    }

    orig(arc_segment, renderer, parent_transform, parent_flags, camera_mask);
}

} // namespace ark::runtime
