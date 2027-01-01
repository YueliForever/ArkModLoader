#include "ark/core/owned_callback.hpp"
#include "note_pipeline/note_pipeline_service.hpp"
#include "note_pipeline/note_group_render_service.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#include "ark/core/signature_resolver.hpp"
#include "cocos312/node_abi.hpp"
#include "game/targets.hpp"

namespace ark::runtime {

namespace {

constexpr std::string_view kHookOwner = "ark:note_pipeline";
using RenderUpdateFn = void (*)(void* self, int32_t time_ms);
using RenderUpdatePosFn = void (*)(void* self);
using LogicUpdateFn = void (*)(void* self, int32_t time_ms, float floor_pos);

struct RenderHookGlobals {
    std::atomic<NotePipelineService*> owner{nullptr};
    std::atomic<void* const*> next[5]{};
    std::atomic<void* const*> next_arctap_pos{nullptr};
};

RenderHookGlobals& render_hooks() {
    static RenderHookGlobals g;
    return g;
}

struct LongNoteHookGlobals {
    std::atomic<NotePipelineService*> owner{nullptr};
    std::atomic<void* const*> next[2]{}; /* 0=Hold, 1=Arc */
};

LongNoteHookGlobals& long_note_hooks() {
    static LongNoteHookGlobals g;
    return g;
}

thread_local void* t_active_render_note = nullptr;
thread_local int32_t t_active_render_time_ms = 0;
thread_local int t_render_hook_depth = 0;

void call_arctap_pos_as_update(void* self, int32_t /*time_ms*/) {
    if (auto orig = core::load_chained_next<RenderUpdatePosFn>(render_hooks().next_arctap_pos)) {
        orig(self);
    }
}

void hooked_arctap_update_pos(void* self) {
    auto& g = render_hooks();
    auto orig = core::load_chained_next<RenderUpdatePosFn>(g.next_arctap_pos);
    auto* svc = g.owner.load(std::memory_order_acquire);
    if (!svc) {
        if (orig) orig(self);
        return;
    }
    svc->handle_native_render_update(
        StockNoteKind::ArcTap, self, t_active_render_time_ms, &call_arctap_pos_as_update);
}

template <size_t KindIndex>
void hooked_render_update(void* self, int32_t time_ms) {
    auto& g = render_hooks();
    auto orig = core::load_chained_next<RenderUpdateFn>(g.next[KindIndex]);
    auto* svc = g.owner.load(std::memory_order_acquire);
    if (!svc) {
        if (orig) orig(self, time_ms);
        return;
    }
    svc->handle_native_render_update(static_cast<StockNoteKind>(KindIndex), self, time_ms, orig);
}

template <size_t SlotIndex, StockNoteKind Kind>
void hooked_long_note_update(void* self, int32_t time_ms, float floor_pos) {
    auto& g = long_note_hooks();
    auto orig = core::load_chained_next<LogicUpdateFn>(g.next[SlotIndex]);
    auto* svc = g.owner.load(std::memory_order_acquire);
    if (!svc) {
        if (orig) orig(self, time_ms, floor_pos);
        return;
    }
    svc->handle_native_long_note_update(Kind, self, time_ms, floor_pos, orig);
}

} // namespace

NotePipelineService::NotePipelineService(const core::RttiResolver* resolver) {
    if (resolver) {
        bind_vtables(*resolver);
    }
}

NotePipelineService::~NotePipelineService() {
    uninstall_long_note_hooks();
    uninstall_render_hooks();
}

bool NoteHitbox::valid() const noexcept {
    return (plane == NoteHitboxPlane::GroundXZ || plane == NoteHitboxPlane::SkyXY) &&
           std::isfinite(min_x) && std::isfinite(max_x) && min_x < max_x &&
           std::isfinite(min_v) && std::isfinite(max_v) && min_v < max_v && std::isfinite(depth);
}

bool NoteHitbox::contains(float x, float v) const noexcept {
    return valid() && x >= min_x && x < max_x && v > min_v && v < max_v;
}

bool NotePipelineService::bind_vtables(const core::RttiResolver& resolver) {
    bindings_.set_from_image(resolver.image());
    auto lookup = [&](std::string_view name) -> uintptr_t {
        const auto* rc = resolver.find_class(name);
        return rc ? rc->vtable_vaddr : 0;
    };

    NotePipelineVTables vt{};
    vt.logic_tap       = lookup("LogicTapNote");
    vt.logic_hold      = lookup("LogicHoldNote");
    vt.logic_arc       = lookup("LogicArcNote");
    vt.logic_arctap    = lookup("LogicArcTapNote");
    vt.ast_simple_note = lookup("SimpleNote");
    vt.ast_hold_note   = lookup("HoldNote");
    vt.ast_arc_note    = lookup("ArcNote");
    vt.render_tap      = lookup("RenderTapNote");
    vt.render_hold     = lookup("RenderHoldNote");
    vt.render_arc      = lookup("RenderArcNote");
    vt.render_arctap   = lookup("RenderArcTapNote");
    vt.render_flick    = lookup("RenderFlickNote");

    std::lock_guard lock(mutex_);
    vtables_ = vt;
    core::SignatureResolver sig(resolver.image());
    const auto floor = sig.verify_entry(bindings::GameplayHotRebuildSignatures::kLogicChartGetFloorPosition);
    native_floor_position_ = floor ? reinterpret_cast<decltype(native_floor_position_)>(*floor) : nullptr;
    return vtables_.complete();
}

bool NotePipelineService::install_render_hooks(const core::RttiResolver& resolver,
                                               core::NativeHookRegistry& hook_registry,
                                               core::ILogger* logger) {
    if (render_hooks_installed_) return true;
    if (!hook_registry.is_vtable_hooking_available()) return false;

    const auto& gl = bindings_.get().gameplay;
    static constexpr std::string_view kClassNames[5] = {
        "RenderTapNote", "RenderHoldNote", "RenderArcNote", "RenderArcTapNote", "RenderFlickNote"
    };
    static constexpr RenderUpdateFn kDetours[5] = {
        &hooked_render_update<0>,
        &hooked_render_update<1>,
        &hooked_render_update<2>,
        &hooked_render_update<3>,
        &hooked_render_update<4>,
    };

    render_hook_registry_ = &hook_registry;
    logger_ = logger;
    auto& g = render_hooks();
    g.owner.store(this, std::memory_order_release);

    size_t hooked = 0;
    for (size_t i = 0; i < 5; ++i) {
        const auto* cls = resolver.find_class(kClassNames[i]);
        if (!cls || cls->vfunc_count() < gl.render_note_expected_slots) continue;
        auto** vt = reinterpret_cast<void**>(cls->vtable_vaddr);
        ArkHookResult res{};
        if (i == static_cast<size_t>(StockNoteKind::ArcTap)) {
            // RenderArcNote::update invokes child RenderArcTapNote::slot[162] directly
            // (and RenderArcTapNote::slot[163] is a tail-call to slot[162]).
            if (hook_registry.hook_vtable_slot(
                    kHookOwner,
                    &vt[gl.render_note_update_pos_slot],
                    reinterpret_cast<void*>(&hooked_arctap_update_pos),
                    0,
                    &res)) {
                render_hook_handles_[i] = res.handle;
                g.next_arctap_pos.store(res.next_fn_slot, std::memory_order_release);
                ++hooked;
            }
        } else {
            if (hook_registry.hook_vtable_slot(
                    kHookOwner,
                    &vt[gl.render_note_update_slot],
                    reinterpret_cast<void*>(kDetours[i]),
                    0,
                    &res)) {
                render_hook_handles_[i] = res.handle;
                g.next[i].store(res.next_fn_slot, std::memory_order_release);
                ++hooked;
            }
        }
    }

    if (hooked == 0) {
        g.owner.store(nullptr, std::memory_order_release);
        render_hook_registry_ = nullptr;
        return false;
    }

    render_hooks_installed_ = true;
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "NotePipeline",
                     "Hooked Render*Note update VTable slots (slot[163], RenderArcTapNote slot[162]) across " +
                         std::to_string(hooked) + " note classes via NativeHookRegistry");
    }
    return true;
}

void NotePipelineService::uninstall_render_hooks() {
    auto& g = render_hooks();
    if (render_hook_registry_) {
        for (size_t i = 0; i < 5; ++i) {
            if (render_hook_handles_[i] != 0) {
                render_hook_registry_->unhook(render_hook_handles_[i], kHookOwner);
                render_hook_handles_[i] = 0;
            }
            g.next[i].store(nullptr, std::memory_order_release);
        }
        g.next_arctap_pos.store(nullptr, std::memory_order_release);
    }
    if (g.owner.load(std::memory_order_acquire) == this) {
        g.owner.store(nullptr, std::memory_order_release);
    }
    render_hooks_installed_ = false;
    render_hook_registry_ = nullptr;
    std::lock_guard lock(mutex_);
    pending_rebases_.clear();
    has_pending_rebases_.store(false, std::memory_order_release);
    baseline_epoch_.fetch_add(1, std::memory_order_release);
}

void NotePipelineService::set_post_render_note_hook(PostRenderNoteHook cb) {
    std::lock_guard lock(mutex_);
    post_render_note_hook_ = std::move(cb);
    bump_render_config_version_locked();
}

void NotePipelineService::set_pre_render_arc_hook(PreRenderArcHook cb) {
    std::lock_guard lock(mutex_);
    pre_render_arc_hook_ = std::move(cb);
    bump_render_config_version_locked();
}

void NotePipelineService::rebase_render_state(void* render_note, bool visible, std::optional<uint8_t> opacity) {
    if (!render_note) return;
    std::lock_guard lock(mutex_);
    pending_rebases_.push_back(PendingRenderRebase{render_note, visible, opacity});
    has_pending_rebases_.store(true, std::memory_order_release);
}

void NotePipelineService::begin_frame_snapshot() {
    ++frame_snap_.frame_seq;
    sync_frame_snapshot_if_needed();
    // Bounded cleanup of stale inactive baseline slots on long sessions.
    if (frame_snap_.baselines.size() > 8192u) {
        for (auto it = frame_snap_.baselines.begin(); it != frame_snap_.baselines.end();) {
            if (!it->second.active) it = frame_snap_.baselines.erase(it);
            else ++it;
        }
    }
}

void NotePipelineService::sync_frame_snapshot_if_needed() {
    const uint64_t cfg_ver = render_config_version_.load(std::memory_order_acquire);
    const uint64_t base_ep = baseline_epoch_.load(std::memory_order_acquire);
    const bool need_rebase = has_pending_rebases_.load(std::memory_order_acquire);
    if (cfg_ver == frame_snap_.synced_config_version &&
        base_ep == frame_snap_.synced_baseline_epoch &&
        !need_rebase) {
        return;
    }

    if (base_ep != frame_snap_.synced_baseline_epoch) {
        frame_snap_.baselines.clear();
        frame_snap_.synced_baseline_epoch = base_ep;
    }

    std::lock_guard lock(mutex_);
    const uint64_t locked_cfg_ver = render_config_version_.load(std::memory_order_relaxed);
    if (locked_cfg_ver != frame_snap_.synced_config_version) {
        frame_snap_.pre_render_arc_hook = pre_render_arc_hook_;
        frame_snap_.post_render_note_hook = post_render_note_hook_;
        frame_snap_.transforms.clear();
        if (frame_snap_.transforms.capacity() < transforms_.size()) {
            frame_snap_.transforms.reserve(transforms_.size());
        }
        for (const auto& t : transforms_) {
            frame_snap_.transforms.push_back(t.handler);
        }

        frame_snap_.custom_render_notes.clear();
        if (!side_table_.empty()) {
            for (const auto& [ptr, meta] : side_table_) {
                const auto* type = type_for_note_locked(meta);
                RenderTransformHandler render_fn = type ? type->definition.render : RenderTransformHandler{};
                frame_snap_.custom_render_notes.emplace(ptr, CustomRenderEntry{meta, std::move(render_fn)});
            }
        }
        frame_snap_.has_custom_render_notes = !frame_snap_.custom_render_notes.empty();

        frame_snap_.synthetic_arcs.clear();
        for (const auto& [ptr, _] : synthetic_carrier_arcs_) {
            frame_snap_.synthetic_arcs.insert(ptr);
        }
        frame_snap_.has_synthetic_arcs = !frame_snap_.synthetic_arcs.empty();
        frame_snap_.synced_config_version = locked_cfg_ver;
    }

    if (!pending_rebases_.empty()) {
        for (const auto& rb : pending_rebases_) {
            if (auto it = frame_snap_.baselines.find(rb.render_note);
                it != frame_snap_.baselines.end() && it->second.active) {
                it->second.baseline.visible = rb.visible;
                if (rb.opacity) it->second.baseline.opacity = *rb.opacity;
            }
        }
        pending_rebases_.clear();
    }
    has_pending_rebases_.store(false, std::memory_order_release);
}

void NotePipelineService::handle_native_render_update(StockNoteKind kind,
                                                      void* render_note,
                                                      int32_t time_ms,
                                                      void (*orig)(void*, int32_t)) {
    if (!render_note) {
        if (orig) orig(render_note, time_ms);
        return;
    }

    const auto& b = bindings_.get();
    const bindings::RenderNoteView rview(render_note, b);

    // Allow nested child updates (e.g., RenderArcNote::update -> child RenderArcTapNote::updatePosition)
    // while still guarding against same-node re-entrancy or runaway recursion.
    if (t_active_render_note == render_note || t_render_hook_depth >= 4) {
        if (orig) orig(render_note, time_ms);
        return;
    }
    if (t_render_hook_depth == 0) {
        sync_frame_snapshot_if_needed();
    }

    void* const prev_active_note = t_active_render_note;
    const int32_t prev_active_time = t_active_render_time_ms;
    t_active_render_note = render_note;
    t_active_render_time_ms = time_ms;
    ++t_render_hook_depth;
    struct ResetGuard {
        void* prev_note;
        int32_t prev_time;
        ~ResetGuard() {
            t_active_render_note = prev_note;
            t_active_render_time_ms = prev_time;
            --t_render_hook_depth;
        }
    } guard{prev_active_note, prev_active_time};

    // 1. Restore any previous-frame overrides lock-free from GL-thread-private baseline slot
    BaselineSlot* baseline_slot = nullptr;
    if (!frame_snap_.baselines.empty()) {
        if (auto it = frame_snap_.baselines.find(render_note); it != frame_snap_.baselines.end()) {
            baseline_slot = &it->second;
            if (baseline_slot->active) {
                const auto& prev = baseline_slot->baseline;
                rview.set_scale_x(prev.scale_x);
                rview.set_scale_y(prev.scale_y);
                rview.set_scale_z(prev.scale_z);
                rview.set_rotation_3d(bindings::RawVec3{prev.rot_x, prev.rot_y, prev.rot_z});
                rview.set_opacity(prev.opacity);
                rview.set_visible(prev.visible);
                if (kind == StockNoteKind::Arc) {
                    for (uint8_t ci = 0; ci < prev.inline_mesh_child_count; ++ci) {
                        const auto& cb = prev.inline_mesh_children[ci];
                        if (cb.node) bindings::CocosNodeView(cb.node, b).set_opacity(cb.opacity);
                    }
                    for (const auto& cb : prev.overflow_mesh_children) {
                        if (cb.node) bindings::CocosNodeView(cb.node, b).set_opacity(cb.opacity);
                    }
                    if (prev.arc_head_opacity) {
                        if (const auto head = rview.arc_head_node()) head.set_opacity(*prev.arc_head_opacity);
                    }
                    if (prev.arc_cap_opacity) {
                        if (const auto cap = rview.arc_cap_sprite()) cap.set_opacity(*prev.arc_cap_opacity);
                    }
                } else if (kind == StockNoteKind::ArcTap) {
                    if (prev.arc_tap_model_opacity) {
                        if (const auto model = rview.arctap_model()) model.set_opacity(*prev.arc_tap_model_opacity);
                    }
                    if (prev.arc_tap_shadow_visible) {
                        if (const auto shadow = rview.arctap_ground_shadow()) shadow.set_visible(true);
                    }
                }
                baseline_slot->active = false;
                baseline_slot->baseline.inline_mesh_child_count = 0;
                baseline_slot->baseline.overflow_mesh_children.clear();
            }
        }
    }

    // 2. Run native RenderNote::update(timeMs)
    if (kind == StockNoteKind::Arc && frame_snap_.pre_render_arc_hook) {
        frame_snap_.pre_render_arc_hook(render_note);
    }
    // Point-note fade/size are evaluated inside the native update, before Node::visit.
    // Give those calculations the visual depth, then put logic and local Z back. The visit
    // hook displaces the centre exactly once, without scaling the sprite's geometry.
    if (orig && group_render_ && group_render_->has_active_session() && group_render_->has_visit_hook(kind) &&
        (kind == StockNoteKind::Tap || kind == StockNoteKind::ArcTap || kind == StockNoteKind::Flick)) {
        const bindings::LogicNoteView note(rview.logic_note(), b);
        const auto visual_z = note ? group_render_->point_depth_for_render(note.raw()) : std::nullopt;
        if (visual_z) {
            const int32_t saved_z = note.progress_z();
            note.set_progress_z(*visual_z);
            orig(render_note, time_ms);
            note.set_progress_z(saved_z);
            if (kind != StockNoteKind::ArcTap) {
                const auto xy = rview.position_field();
                rview.set_position_3d_or_field({xy.x, xy.y, static_cast<float>(saved_z)});
            }
        } else {
            orig(render_note, time_ms);
        }
    } else if (orig && group_render_ && kind == StockNoteKind::Hold && group_render_->has_active_session()) {
        const bindings::LogicNoteView note(rview.logic_note(), b);
        if (const auto clipped = group_render_->hold_depths_for_render(note.raw())) {
            const int32_t start = note.progress_z(), end = note.end_progress_z();
            note.set_progress_z((*clipped)[0]);
            note.set_end_progress_z((*clipped)[1]);
            orig(render_note, time_ms);
            note.set_progress_z(start);
            note.set_end_progress_z(end);
        } else {
            orig(render_note, time_ms);
        }
    } else if (orig) {
        orig(render_note, time_ms);
    }

    // 3. Fast path: lock-free check against frame snapshot
    void* logic_note = rview.logic_note();
    // Keep the parent active so native positioning and judgement for its ArcTap still run.
    if (kind == StockNoteKind::Arc && frame_snap_.has_synthetic_arcs && logic_note &&
        frame_snap_.synthetic_arcs.contains(logic_note)) {
        if (const auto body = rview.arc_body_node()) body.set_visible(false);
        if (const auto head = rview.arc_head_node()) head.set_visible(false);
        if (const auto cap = rview.arc_cap_sprite()) cap.set_visible(false);
    }

    const CustomRenderEntry* custom_entry = nullptr;
    if (frame_snap_.has_custom_render_notes && logic_note) {
        if (auto it = frame_snap_.custom_render_notes.find(logic_note);
            it != frame_snap_.custom_render_notes.end()) {
            custom_entry = &it->second;
        }
    }

    const bool has_work = !frame_snap_.transforms.empty() ||
                          (custom_entry && static_cast<bool>(custom_entry->render_fn));
    if (!has_work) {
        if (frame_snap_.post_render_note_hook && logic_note) {
            frame_snap_.post_render_note_hook(render_note, logic_note, kind);
        }
        return;
    }

    // 4. Snapshot post-native baseline & invoke transform chain (zero heap allocations)
    const float base_sx = rview.scale_x();
    const float base_sy = rview.scale_y();
    const float base_sz = rview.scale_z();
    const auto base_rot = rview.rotation_3d();
    const uint8_t base_op = rview.opacity();
    const bool base_vis = rview.visible();

    const auto base_pos = rview.position();
    const float base_px = base_pos.x;
    const float base_py = base_pos.y;
    const float base_pz = rview.position_z_field();

    RenderTransformContext ctx{};
    ctx.render_note = render_note;
    ctx.logic_note = logic_note;
    ctx.kind = kind;
    ctx.time_ms = time_ms;
    ctx.custom_meta = custom_entry ? &custom_entry->meta : nullptr;
    ctx.pos_x = base_px;
    ctx.pos_y = base_py;
    ctx.pos_z = base_pz;
    ctx.rot_x = base_rot.x;
    ctx.rot_y = base_rot.y;
    ctx.rot_z = base_rot.z;
    ctx.scale_x = 1.0f;
    ctx.scale_y = 1.0f;
    ctx.scale_z = 1.0f;
    ctx.alpha = static_cast<float>(base_op) / 255.0f;
    ctx.flipped_sky = false;
    ctx.hidden = !base_vis;

    if (custom_entry && custom_entry->render_fn) {
        custom_entry->render_fn(ctx);
    }
    for (const auto& fn : frame_snap_.transforms) {
        fn(ctx);
    }
    ctx.custom_meta = nullptr;

    float final_px = (std::isfinite(ctx.pos_x) ? ctx.pos_x : base_px) +
                     (std::isfinite(ctx.offset_x) ? ctx.offset_x : 0.0f);
    float final_py = (std::isfinite(ctx.pos_y) ? ctx.pos_y : base_py) +
                     (std::isfinite(ctx.offset_y) ? ctx.offset_y : 0.0f);
    float final_pz = (std::isfinite(ctx.pos_z) ? ctx.pos_z : base_pz) +
                     (std::isfinite(ctx.offset_z) ? ctx.offset_z : 0.0f);
    if (ctx.flipped_sky) {
        final_py = 550.0f - final_py;
    }

    const float final_rx = std::isfinite(ctx.rot_x) ? ctx.rot_x : base_rot.x;
    const float final_ry = std::isfinite(ctx.rot_y) ? ctx.rot_y : base_rot.y;
    const float final_rz = std::isfinite(ctx.rot_z) ? ctx.rot_z : base_rot.z;
    const float final_sx = base_sx * (std::isfinite(ctx.scale_x) ? ctx.scale_x : 1.0f);
    const float final_sy = base_sy * (std::isfinite(ctx.scale_y) ? ctx.scale_y : 1.0f);
    const float final_sz = base_sz * (std::isfinite(ctx.scale_z) ? ctx.scale_z : 1.0f);
    const float clamped_alpha = std::clamp(std::isfinite(ctx.alpha) ? ctx.alpha : 1.0f, 0.0f, 1.0f);
    const auto final_opacity = static_cast<uint8_t>(std::lround(clamped_alpha * 255.0f));
    const bool final_visible = !ctx.hidden;

    const bool pos_changed = (final_px != base_px || final_py != base_py || final_pz != base_pz);
    const bool rot_changed = (final_rx != base_rot.x || final_ry != base_rot.y || final_rz != base_rot.z);
    const bool scale_changed = (final_sx != base_sx || final_sy != base_sy || final_sz != base_sz);
    const bool opacity_changed = (final_opacity != base_op);
    const bool vis_changed = (final_visible != base_vis);

    if (pos_changed) {
        rview.set_position_3d(bindings::RawVec3{final_px, final_py, final_pz});
    }
    if (rot_changed) {
        rview.set_rotation_3d(bindings::RawVec3{final_rx, final_ry, final_rz});
    }
    if (scale_changed) {
        rview.set_scale_x(final_sx);
        rview.set_scale_y(final_sy);
        rview.set_scale_z(final_sz);
    }
    if (opacity_changed) {
        rview.set_opacity(final_opacity);
    }
    if (vis_changed) {
        rview.set_visible(final_visible);
    }

    const bool need_baseline_save =
        rot_changed || scale_changed || opacity_changed || vis_changed ||
        (kind == StockNoteKind::ArcTap && !final_visible);

    if (need_baseline_save) {
        if (!baseline_slot) {
            baseline_slot = &frame_snap_.baselines[render_note];
        }
        auto& base = baseline_slot->baseline;
        base.scale_x = base_sx;
        base.scale_y = base_sy;
        base.scale_z = base_sz;
        base.rot_x = base_rot.x;
        base.rot_y = base_rot.y;
        base.rot_z = base_rot.z;
        base.opacity = base_op;
        base.visible = base_vis;
        base.arc_tap_model_opacity.reset();
        base.arc_tap_shadow_visible = false;
        base.arc_head_opacity.reset();
        base.arc_cap_opacity.reset();
        base.inline_mesh_child_count = 0;
        base.overflow_mesh_children.clear();

        const float op_scale = (base_op > 0)
            ? (static_cast<float>(final_opacity) / static_cast<float>(base_op))
            : clamped_alpha;

        // Propagate Arc opacity changes to arc_mesh_child(), arc_head_node(), and arc_cap_sprite()
        if (kind == StockNoteKind::Arc && opacity_changed) {
            struct RawPtrVec { void** begin; void** end; void** cap; };
            if (const auto mesh = rview.arc_mesh_child()) {
                const auto* children = static_cast<const RawPtrVec*>(mesh.get_children_vector());
                if (children && children->begin && children->end >= children->begin) {
                    const size_t n = static_cast<size_t>(children->end - children->begin);
                    if (n <= 4096u) {
                        for (size_t i = 0; i < n; ++i) {
                            void* child = children->begin[i];
                            if (!child) continue;
                            const bindings::CocosNodeView cview(child, b);
                            const uint8_t orig_c = cview.opacity();
                            if (base.inline_mesh_child_count < base.inline_mesh_children.size()) {
                                base.inline_mesh_children[base.inline_mesh_child_count++] = {child, orig_c};
                            } else {
                                base.overflow_mesh_children.push_back({child, orig_c});
                            }
                            const auto scaled_c = static_cast<uint8_t>(
                                std::clamp(std::lround(static_cast<float>(orig_c) * op_scale), 0l, 255l));
                            cview.set_opacity(scaled_c);
                        }
                    }
                }
            }
            if (const auto head = rview.arc_head_node()) {
                const uint8_t orig_h = head.opacity();
                base.arc_head_opacity = orig_h;
                const auto scaled_h = static_cast<uint8_t>(
                    std::clamp(std::lround(static_cast<float>(orig_h) * op_scale), 0l, 255l));
                head.set_opacity(scaled_h);
            }
            if (const auto cap = rview.arc_cap_sprite()) {
                const uint8_t orig_cap = cap.opacity();
                base.arc_cap_opacity = orig_cap;
                const auto scaled_cap = static_cast<uint8_t>(
                    std::clamp(std::lround(static_cast<float>(orig_cap) * op_scale), 0l, 255l));
                cap.set_opacity(scaled_cap);
            }
        }

        // Mirror ArcTap opacity and hide path onto its 3D model and floor shadow.
        // Simultaneous ground-note links are stored separately on LogicTapNote.
        if (kind == StockNoteKind::ArcTap && (!final_visible || opacity_changed)) {
            if (const auto model = rview.arctap_model()) {
                const uint8_t orig_m = model.opacity();
                base.arc_tap_model_opacity = orig_m;
                const uint8_t target_m = !final_visible
                    ? uint8_t{0}
                    : static_cast<uint8_t>(
                          std::clamp(std::lround(static_cast<float>(orig_m) * op_scale), 0l, 255l));
                model.set_opacity(target_m);
            }
            if (!final_visible) {
                if (const auto shadow = rview.arctap_ground_shadow()) {
                    base.arc_tap_shadow_visible = shadow.visible();
                    shadow.set_visible(false);
                }
            }
        }

        baseline_slot->active = true;
        baseline_slot->last_frame = frame_snap_.frame_seq;
    }

    if (ctx.judge_x && std::isfinite(*ctx.judge_x)) {
        rview.set_judge_x(static_cast<int32_t>(std::lround(*ctx.judge_x)));
    }
    if (ctx.judge_y && std::isfinite(*ctx.judge_y)) {
        rview.set_judge_y(static_cast<int32_t>(std::lround(*ctx.judge_y)));
    }

    if (frame_snap_.post_render_note_hook && logic_note) {
        frame_snap_.post_render_note_hook(render_note, logic_note, kind);
    }
}

bool NotePipelineService::install_long_note_hooks(const core::RttiResolver& resolver,
                                                  core::NativeHookRegistry& hook_registry,
                                                  LongNoteContinuationHandler continuation_cb,
                                                  core::ILogger* logger) {
    if (long_note_hooks_installed_) return true;
    if (!continuation_cb || !hook_registry.is_vtable_hooking_available()) return false;

    const auto& gl = bindings_.get().gameplay;
    static constexpr std::string_view kClassNames[2] = {"LogicHoldNote", "LogicArcNote"};
    static constexpr LogicUpdateFn kDetours[2] = {
        &hooked_long_note_update<0, StockNoteKind::Hold>,
        &hooked_long_note_update<1, StockNoteKind::Arc>,
    };

    long_note_hook_registry_ = &hook_registry;
    long_note_continuation_ = std::move(continuation_cb);
    auto& g = long_note_hooks();
    g.owner.store(this, std::memory_order_release);

    size_t hooked = 0;
    for (size_t i = 0; i < 2; ++i) {
        const auto* cls = resolver.find_class(kClassNames[i]);
        if (!cls || cls->vfunc_count() < gl.logic_long_note_expected_slots) continue;
        auto** vt = reinterpret_cast<void**>(cls->vtable_vaddr);
        ArkHookResult res{};
        if (hook_registry.hook_vtable_slot(
                kHookOwner,
                &vt[gl.logic_note_update_slot],
                reinterpret_cast<void*>(kDetours[i]),
                0,
                &res)) {
            long_note_hook_handles_[i] = res.handle;
            g.next[i].store(res.next_fn_slot, std::memory_order_release);
            ++hooked;
        }
    }

    if (hooked == 0) {
        g.owner.store(nullptr, std::memory_order_release);
        long_note_hook_registry_ = nullptr;
        clear_long_note_continuation();
        return false;
    }

    long_note_hooks_installed_ = true;
    if (logger) {
        logger->log(ARK_LOG_INFO, "NotePipeline",
                    "Hooked LogicHoldNote/LogicArcNote::update VTable slot[3] via NativeHookRegistry");
    }
    return true;
}

void NotePipelineService::uninstall_long_note_hooks() {
    auto& g = long_note_hooks();
    if (long_note_hook_registry_) {
        for (size_t i = 0; i < 2; ++i) {
            if (long_note_hook_handles_[i] != 0) {
                long_note_hook_registry_->unhook(long_note_hook_handles_[i], kHookOwner);
                long_note_hook_handles_[i] = 0;
            }
            g.next[i].store(nullptr, std::memory_order_release);
        }
    }
    if (g.owner.load(std::memory_order_acquire) == this) {
        g.owner.store(nullptr, std::memory_order_release);
    }
    long_note_hooks_installed_ = false;
    long_note_hook_registry_ = nullptr;
    clear_long_note_continuation();
}

void NotePipelineService::handle_native_long_note_update(StockNoteKind kind,
                                                         void* logic_note,
                                                         int32_t time_ms,
                                                         float floor_pos,
                                                         void (*orig)(void*, int32_t, float)) {
    if (orig) orig(logic_note, time_ms, floor_pos);
    if (!logic_note || !long_note_continuation_) return;
    bool is_custom = false;
    {
        std::lock_guard lock(mutex_);
        is_custom = side_table_.contains(logic_note);
    }
    if (is_custom) {
        long_note_continuation_(kind, logic_note, time_ms);
    }
}

bool NotePipelineService::has_custom_judgement_notes() const {
    std::lock_guard lock(mutex_);
    return !side_table_.empty();
}

std::optional<NoteJudgementWindow> NotePipelineService::judgement_window_for_note(const void* logic_note) const {
    if (!logic_note) return std::nullopt;
    std::lock_guard lock(mutex_);
    const auto it = side_table_.find(logic_note);
    if (it == side_table_.end()) return std::nullopt;
    const auto* type = type_for_note_locked(it->second);
    if (!type) return std::nullopt;
    return type->definition.judgement;
}

std::optional<NoteJudgementDecision> NotePipelineService::evaluate_custom_judgement(
    const void* logic_note,
    StockNoteKind kind,
    int32_t hit_time_ms,
    uint64_t track_lane_handle,
    float hit_x,
    float hit_y,
    float hit_z) const {
    if (!logic_note) return std::nullopt;
    CustomNoteMetadata meta_copy;
    NoteJudgementWindow win{};
    CustomJudgementHandler custom_judge;
    {
        std::lock_guard lock(mutex_);
        const auto it = side_table_.find(logic_note);
        if (it == side_table_.end()) return std::nullopt;
        const auto* type = type_for_note_locked(it->second);
        if (!type) return std::nullopt;
        meta_copy = it->second;
        win = type->definition.judgement;
        custom_judge = type->definition.judge;
    }

    const int32_t note_time = meta_copy.timing_ms;
    const int32_t note_end = std::max(meta_copy.timing_ms, meta_copy.end_timing_ms);
    const int32_t delta = hit_time_ms - note_time;

    const int32_t early_limit = (win.early_ms == 0 && win.late_ms == 0) ? 120 : win.early_ms;
    const int32_t late_limit = (win.early_ms == 0 && win.late_ms == 0) ? 120 : win.late_ms;
    if (delta < -early_limit || delta > late_limit) {
        return std::nullopt;
    }

    if (custom_judge) {
        CustomJudgementContext ctx{};
        ctx.logic_note = logic_note;
        ctx.kind = kind;
        ctx.custom_meta = &meta_copy;
        ctx.note_time_ms = note_time;
        ctx.note_end_ms = note_end;
        ctx.hit_time_ms = hit_time_ms;
        ctx.delta_ms = delta;
        ctx.track_lane_handle = track_lane_handle;
        ctx.hit_x = hit_x;
        ctx.hit_y = hit_y;
        ctx.hit_z = hit_z;
        auto decision = custom_judge(ctx);
        if (!decision) return std::nullopt;
        if (decision->judge_type < 0 || decision->judge_type > 3) return std::nullopt;
        if (decision->early_late < 0 || decision->early_late > 2) {
            decision->early_late = (delta < 0) ? 1 : (delta > 0 ? 2 : 0);
        }
        return decision;
    }

    const int32_t abs_delta = std::abs(delta);
    const int32_t side_limit = (delta < 0) ? early_limit : late_limit;
    const int32_t max_pure_cut = std::min<int32_t>(25, std::max<int32_t>(1, side_limit / 4));
    const int32_t pure_cut = std::min<int32_t>(50, std::max<int32_t>(max_pure_cut, side_limit / 2));
    const int32_t far_cut = std::min<int32_t>(100, std::max<int32_t>(pure_cut, (side_limit * 85) / 100));

    NoteJudgementDecision decision{};
    decision.consume_touch = true;
    const int32_t el = (delta < 0) ? 1 : (delta > 0 ? 2 : 0);
    if (abs_delta <= max_pure_cut) {
        decision.judge_type = 0; /* MAX_PURE */
        decision.early_late = 0;
    } else if (abs_delta <= pure_cut) {
        decision.judge_type = 1; /* PURE */
        decision.early_late = el;
    } else if (abs_delta <= far_cut) {
        decision.judge_type = 2; /* FAR */
        decision.early_late = el;
    } else {
        decision.judge_type = 3; /* LOST */
        decision.early_late = 0;
    }
    return decision;
}

std::vector<void*> NotePipelineService::custom_controlled_notes() const {
    std::vector<void*> out;
    std::lock_guard lock(mutex_);
    out.reserve(side_table_.size());
    for (const auto& [ptr, meta] : side_table_) {
        if (type_for_note_locked(meta) != nullptr) {
            out.push_back(const_cast<void*>(ptr));
        }
    }
    return out;
}

NotePipelineSignatureStatus NotePipelineService::verify_host_signatures(
    const core::IBinaryImage& image) const {
    using S = bindings::NotePipelineSignatures;
    core::SignatureResolver sig(image);
    NotePipelineSignatureStatus st{};
    st.parse_note_dispatch_ok = sig.verify_entry(S::kParseNoteDispatch).has_value();
    st.logic_factory_ok       = sig.verify_entry(S::kLogicFactory).has_value();
    st.render_factory_ok      = sig.verify_entry(S::kRenderFactory).has_value();
    st.track_render_prepare_ok = sig.verify_entry(S::kTrackRenderPrepare).has_value();
    st.touch_start_ok         = sig.verify_entry(S::kTouchStart).has_value();
    st.register_judge_ok      = sig.verify_entry(S::kScoreStateRegisterJudge).has_value();
    st.register_miss_ok       = sig.verify_entry(S::kScoreStateRegisterMiss).has_value();
    return st;
}

bool NotePipelineService::register_aff_keyword(std::string mod_id,
                                               std::string keyword,
                                               AffKeywordHandler handler) {
    if (!track_owner(mod_id)) return false;
    if (mod_id.empty() || keyword.empty() || !handler) return false;
    NoteTypeDefinition definition;
    definition.aff_keyword = keyword;
    definition.parse = core::owned_callback(std::move(handler));
    std::lock_guard lock(mutex_);
    const bool ok = aff_handlers_.emplace(std::move(keyword), TypeEntry{std::move(mod_id), std::move(definition), false}).second;
    if (ok) bump_render_config_version_locked();
    return ok;
}

bool NotePipelineService::register_type(std::string mod_id, NoteTypeDefinition definition) {
    if (!track_owner(mod_id)) return false;
    if (mod_id.empty() || definition.id.empty() || definition.aff_keyword.empty() || !definition.parse ||
        !definition.render || definition.judgement.early_ms < 0 || definition.judgement.late_ms < 0 ||
        definition.carrier > StockNoteKind::ArcTap) return false;
    std::lock_guard lock(mutex_);
    for (const auto& [_, entry] : aff_handlers_) {
        if (entry.owner == mod_id && entry.definition.id == definition.id) return false;
    }
    definition.parse = core::owned_callback(std::move(definition.parse));
    definition.render = core::owned_callback(std::move(definition.render));
    definition.judge = core::owned_callback(std::move(definition.judge));
    std::string keyword = definition.aff_keyword;
    const bool ok = aff_handlers_.emplace(std::move(keyword), TypeEntry{std::move(mod_id), std::move(definition), true}).second;
    if (ok) bump_render_config_version_locked();
    return ok;
}

bool NotePipelineService::has_aff_keyword(std::string_view keyword) const {
    std::lock_guard lock(mutex_);
    return aff_handlers_.count(std::string(keyword)) > 0;
}

bool NotePipelineService::has_registered_aff_carriers() const {
    std::lock_guard lock(mutex_);
    return std::any_of(aff_handlers_.begin(), aff_handlers_.end(), [](const auto& entry) {
        return entry.second.requires_hitbox;
    });
}

std::optional<StockNoteKind> NotePipelineService::registered_aff_carrier(std::string_view keyword) const {
    std::lock_guard lock(mutex_);
    const auto it = aff_handlers_.find(std::string(keyword));
    if (it == aff_handlers_.end() || !it->second.requires_hitbox) return std::nullopt;
    return it->second.definition.carrier;
}

std::optional<CustomNoteMetadata> NotePipelineService::dispatch_aff_event(const AffParsedEvent& ev) const {
    AffKeywordHandler fn;
    CustomNoteMetadata meta;
    bool requires_hitbox = false;
    {
        std::lock_guard lock(mutex_);
        auto it = aff_handlers_.find(ev.keyword);
        if (it == aff_handlers_.end()) return std::nullopt;
        meta.owner_mod_id = it->second.owner;
        meta.activation = it->second.activation;
        meta.custom_type = it->second.requires_hitbox ? it->second.definition.id : ev.keyword;
        fn = it->second.definition.parse;
        requires_hitbox = it->second.requires_hitbox;
    }

    meta.type_keyword = ev.keyword;
    meta.timing_ms = ev.timing_ms;
    meta.end_timing_ms = ev.timing_ms;
    if (!fn(ev, meta)) {
        return std::nullopt;
    }
    const bool has_valid_hitbox = meta.hitbox && meta.hitbox->valid();
    if (meta.hitbox && !meta.hitbox->valid()) return std::nullopt;
    if (requires_hitbox && !has_valid_hitbox && meta.track_lane_id.empty()) return std::nullopt;
    return meta;
}

void NotePipelineService::attach_logic_note(void* logic_note_ptr, CustomNoteMetadata meta) {
    if (!logic_note_ptr) return;
    std::lock_guard lock(mutex_);
    side_table_.insert_or_assign(logic_note_ptr, std::move(meta));
    bump_render_config_version_locked();
}

void NotePipelineService::mark_synthetic_carrier_arc(void* logic_arc_ptr, const void* owner_chart) {
    if (!logic_arc_ptr) return;
    std::lock_guard lock(mutex_);
    synthetic_carrier_arcs_.insert_or_assign(logic_arc_ptr, owner_chart);
    bump_render_config_version_locked();
}

bool NotePipelineService::is_synthetic_carrier_arc(const void* logic_arc_ptr) const {
    if (!logic_arc_ptr) return false;
    std::lock_guard lock(mutex_);
    return synthetic_carrier_arcs_.contains(logic_arc_ptr);
}

std::optional<CustomNoteMetadata> NotePipelineService::find_logic_note(const void* logic_note_ptr) const {
    if (!logic_note_ptr) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto it = side_table_.find(logic_note_ptr);
    if (it == side_table_.end()) return std::nullopt;
    return it->second;
}

void NotePipelineService::forget_logic_note(const void* logic_note_ptr) {
    std::lock_guard lock(mutex_);
    const bool erased_side = side_table_.erase(logic_note_ptr) > 0;
    const bool erased_synth = synthetic_carrier_arcs_.erase(logic_note_ptr) > 0;
    if (erased_side || erased_synth) bump_render_config_version_locked();
    auto live = live_notes_.find(logic_note_ptr);
    if (live != live_notes_.end()) {
        note_handles_.erase(live->second.handle);
        live_notes_.erase(live);
    }
}

size_t NotePipelineService::forget_chart(const void* logic_chart_ptr) {
    std::lock_guard lock(mutex_);
    size_t removed = 0;
    for (auto it = side_table_.begin(); it != side_table_.end();) {
        if (it->second.owner_chart == logic_chart_ptr) {
            auto live = live_notes_.find(it->first);
            if (live != live_notes_.end()) {
                note_handles_.erase(live->second.handle);
                live_notes_.erase(live);
            }
            it = side_table_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    const size_t removed_synth = std::erase_if(synthetic_carrier_arcs_, [logic_chart_ptr](const auto& kv) {
        return kv.second == logic_chart_ptr;
    });
    if (removed > 0 || removed_synth > 0) bump_render_config_version_locked();
    pending_rebases_.clear();
    has_pending_rebases_.store(false, std::memory_order_release);
    baseline_epoch_.fetch_add(1, std::memory_order_release);
    return removed;
}

bool NotePipelineService::has_chart_notes(const void* logic_chart_ptr) const {
    if (!logic_chart_ptr) return false;
    std::lock_guard lock(mutex_);
    for (const auto& [_, meta] : side_table_) {
        if (meta.owner_chart == logic_chart_ptr) return true;
    }
    return false;
}

size_t NotePipelineService::active_side_table_count() const {
    std::lock_guard lock(mutex_);
    return side_table_.size();
}

NotePipelineService::LiveNoteEntry& NotePipelineService::track_note_locked(const void* scene,
                                                                          const void* note) {
    auto& live = live_notes_[note];
    if (live.scene == scene) return live;
    if (live.handle != 0) {
        note_handles_.erase(live.handle);
        if (side_table_.erase(note) > 0) bump_render_config_version_locked();
    }
    live = {scene, next_note_handle_++, std::nullopt};
    note_handles_.emplace(live.handle, note);
    return live;
}

void NotePipelineService::track_chart_notes(const void* scene, std::span<void* const> notes) {
    if (!scene) return;
    std::lock_guard lock(mutex_);
    for (const auto* note : notes) {
        if (note) track_note_locked(scene, note);
    }
}

bool NotePipelineService::is_live_note(uint64_t handle) const {
    std::lock_guard lock(mutex_);
    return note_handles_.contains(handle);
}

void* NotePipelineService::resolve_live_note(uint64_t handle) const {
    std::lock_guard lock(mutex_);
    const auto it = note_handles_.find(handle);
    if (it == note_handles_.end()) return nullptr;
    return const_cast<void*>(it->second);
}

void* NotePipelineService::resolve_owned_note(uint64_t handle, std::string_view owner_mod_id) const {
    std::lock_guard lock(mutex_);
    const auto it = note_handles_.find(handle);
    if (it == note_handles_.end()) return nullptr;
    const auto custom = side_table_.find(it->second);
    if (custom == side_table_.end() || custom->second.owner_mod_id != owner_mod_id || !core::same_owner(custom->second.activation)) return nullptr;
    return const_cast<void*>(it->second);
}

NoteComponents NotePipelineService::resolve_components(
    const void* note, const void* scene, std::optional<NoteHitbox> stock) {
    if (!note || !scene) return {};
    std::lock_guard lock(mutex_);
    auto& live = track_note_locked(scene, note);
    if (stock && !stock->valid()) stock.reset();
    live.stock_hitbox = stock;
    const auto custom = side_table_.find(note);
    if (custom == side_table_.end()) return {stock, {}, {}, live.handle, {}};
    const auto& meta = custom->second;
    if (meta.hitbox && meta.hitbox->valid()) stock = meta.hitbox;
    return {stock, meta.custom_type, meta.owner_mod_id, live.handle, meta.track_lane_id};
}

std::optional<NoteHitbox> NotePipelineService::logic_hitbox(const void* note) const {
    std::lock_guard lock(mutex_);
    const auto custom = side_table_.find(note);
    if (custom != side_table_.end() && custom->second.hitbox && custom->second.hitbox->valid()) {
        return custom->second.hitbox;
    }
    const auto live = live_notes_.find(note);
    return live != live_notes_.end() ? live->second.stock_hitbox : std::nullopt;
}

const NotePipelineService::TypeEntry* NotePipelineService::type_for_note_locked(
    const CustomNoteMetadata& note) const {
    const auto it = aff_handlers_.find(note.type_keyword);
    if (it == aff_handlers_.end() || it->second.owner != note.owner_mod_id || !it->second.requires_hitbox) {
        return nullptr;
    }
    return &it->second;
}

bool NotePipelineService::matches_custom_input(const void* note, NoteHitboxPlane plane,
                                               float x, float v, int32_t time_ms) const {
    std::lock_guard lock(mutex_);
    const auto it = side_table_.find(note);
    if (it == side_table_.end()) return false;
    const auto& meta = it->second;
    const auto* type = type_for_note_locked(meta);
    if (!type || !meta.hitbox || meta.hitbox->plane != plane || !meta.hitbox->contains(x, v)) return false;
    const int64_t delta = static_cast<int64_t>(time_ms) - meta.timing_ms;
    const int64_t end_delta = static_cast<int64_t>(std::max(meta.timing_ms, meta.end_timing_ms)) - meta.timing_ms;
    return delta >= -static_cast<int64_t>(type->definition.judgement.early_ms) &&
           delta <= end_delta + type->definition.judgement.late_ms;
}

bool NotePipelineService::set_custom_hitbox(const void* note, std::string_view owner_mod_id, NoteHitbox hitbox) {
    if (owner_mod_id.empty() || !hitbox.valid()) return false;
    std::lock_guard lock(mutex_);
    const auto custom = side_table_.find(note);
    if (custom == side_table_.end() || custom->second.owner_mod_id != owner_mod_id || !core::same_owner(custom->second.activation)) return false;
    custom->second.hitbox = hitbox;
    return true;
}

void NotePipelineService::forget_scene_notes(const void* scene) {
    std::lock_guard lock(mutex_);
    bool side_changed = false;
    std::erase_if(live_notes_, [this, scene, &side_changed](const auto& entry) {
        if (entry.second.scene != scene) return false;
        note_handles_.erase(entry.second.handle);
        if (side_table_.erase(entry.first) > 0) side_changed = true;
        return true;
    });
    if (side_changed) bump_render_config_version_locked();
    pending_rebases_.clear();
    has_pending_rebases_.store(false, std::memory_order_release);
    baseline_epoch_.fetch_add(1, std::memory_order_release);
}

uint64_t NotePipelineService::add_render_transform(std::string mod_id,
                                                   int32_t priority,
                                                   RenderTransformHandler handler) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || !handler) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_transform_id_++;
    transforms_.push_back(TransformEntry{id, std::move(mod_id), priority, core::owned_callback(std::move(handler))});
    std::stable_sort(transforms_.begin(), transforms_.end(),
                     [](const TransformEntry& a, const TransformEntry& b) {
                         return a.priority < b.priority;
                     });
    bump_render_config_version_locked();
    return id;
}

bool NotePipelineService::remove_render_transform(std::string_view mod_id, uint64_t transform_id) {
    if (mod_id.empty() || transform_id == 0) return false;
    RenderTransformHandler removed;
    {
        std::lock_guard lock(mutex_);
        for (auto it = transforms_.begin(); it != transforms_.end(); ++it) {
            if (it->id == transform_id && core::same_owner(it->activation) && it->mod_id == mod_id) {
                removed = std::move(it->handler);
                transforms_.erase(it);
                bump_render_config_version_locked();
                return true;
            }
        }
    }
    return false;
}

bool NotePipelineService::has_render_work(const void* logic_note) const {
    std::lock_guard lock(mutex_);
    if (!transforms_.empty()) return true;
    if (!logic_note) return false;
    const auto it = side_table_.find(logic_note);
    if (it == side_table_.end()) return false;
    const auto* type = type_for_note_locked(it->second);
    return type && static_cast<bool>(type->definition.render);
}

void NotePipelineService::remove_render_transforms_for_mod(std::string_view mod_id) {
    std::vector<RenderTransformHandler> removed;
    {
        std::lock_guard lock(mutex_);
        for (auto it = transforms_.begin(); it != transforms_.end();) {
            if (it->activation == core::current_owner() && it->mod_id == mod_id) {
                removed.push_back(std::move(it->handler));
                it = transforms_.erase(it);
            } else {
                ++it;
            }
        }
        if (!removed.empty()) bump_render_config_version_locked();
    }
}

void NotePipelineService::remove_types_for_mod(std::string_view mod_id) {
    std::vector<NoteTypeDefinition> removed;
    {
        std::lock_guard lock(mutex_);
        for (auto it = aff_handlers_.begin(); it != aff_handlers_.end();) {
            if (it->second.activation == core::current_owner() && it->second.owner == mod_id) {
                removed.push_back(std::move(it->second.definition));
                it = aff_handlers_.erase(it);
            } else {
                ++it;
            }
        }
        const size_t removed_side = std::erase_if(side_table_, [mod_id](const auto& entry) { return entry.second.activation == core::current_owner() && entry.second.owner_mod_id == mod_id; });
        if (!removed.empty() || removed_side > 0) bump_render_config_version_locked();
    }
}

void NotePipelineService::dispatch_render_updated(RenderTransformContext& ctx) const {
    std::vector<RenderTransformHandler> chain;
    std::optional<CustomNoteMetadata> meta_copy;
    {
        std::lock_guard lock(mutex_);
        if (ctx.logic_note) {
            if (auto it = side_table_.find(ctx.logic_note); it != side_table_.end()) {
                meta_copy = it->second;
                if (const auto* type = type_for_note_locked(*meta_copy); type && type->definition.render) {
                    chain.push_back(type->definition.render);
                }
            }
        }
        chain.reserve(transforms_.size());
        for (const auto& t : transforms_) {
            chain.push_back(t.handler);
        }
    }

    ctx.custom_meta = meta_copy ? &(*meta_copy) : nullptr;
    for (const auto& fn : chain) {
        fn(ctx);
    }
    ctx.custom_meta = nullptr;
}

void NotePipelineService::set_active_run_context(void* scene, uint64_t run_id) noexcept {
    if (group_render_) group_render_->set_active_run_context(scene, run_id);
}

void NotePipelineService::on_scene_exit_visuals(void* scene) noexcept {
    if (group_render_) group_render_->on_scene_exit(scene);
}

void NotePipelineService::on_track_layer_visit_begin(void* track_layer, uint32_t camera_mask) noexcept {
    if (group_render_) {
        group_render_->on_track_layer_visit_begin(track_layer, camera_mask);
        group_render_->expire_arc_caps(track_layer, vtables_);
    }
}

void NotePipelineService::visit_displaced_notes(void* track_layer, void* renderer, const float* parent_transform,
                                                uint32_t parent_flags, uint16_t camera_mask) noexcept {
    if (!group_render_ || !group_render_->visit_hooks_installed() || !native_floor_position_) return;
    auto types = vtables_;
    // Each supplemental visit needs both the native position update and our group transform.
    if (!render_hook_handles_[0] || !group_render_->has_visit_hook(StockNoteKind::Tap)) types.logic_tap = 0;
    if (!render_hook_handles_[1] || !group_render_->has_visit_hook(StockNoteKind::Hold)) types.logic_hold = 0;
    if (!render_hook_handles_[2] || !group_render_->has_visit_hook(StockNoteKind::Arc)) types.logic_arc = 0;
    group_render_->visit_displaced_notes(track_layer, renderer, parent_transform, parent_flags, camera_mask,
                                         types, native_floor_position_);
}

void NotePipelineService::on_track_layer_visit_end(void* track_layer) noexcept {
    if (group_render_) group_render_->on_track_layer_visit_end(track_layer);
}

std::optional<float> NotePipelineService::held_arc_x_snapshot() const noexcept {
    return group_render_ ? group_render_->held_arc_x_snapshot() : std::nullopt;
}

bool NotePipelineService::map_authored_arc_color(int32_t authored_id,
                                                 int32_t& out_safe_id) const noexcept {
    return group_render_ && group_render_->map_authored_arc_color(authored_id, out_safe_id);
}

void NotePipelineService::record_arc_color_state(void* color_state, int32_t authored_id) noexcept {
    if (group_render_) group_render_->record_arc_color_state(color_state, authored_id);
}

bool NotePipelineService::resolve_arc_palette_rgb(const void* logic_arc,
                                                  uint32_t& out_high_rgb,
                                                  uint32_t& out_low_rgb,
                                                  bool& out_has_high,
                                                  bool& out_has_low) const noexcept {
    return group_render_ && group_render_->resolve_arc_palette_rgb(
        logic_arc, out_high_rgb, out_low_rgb, out_has_high, out_has_low);
}

bool NotePipelineService::owns_group_angle(int32_t timing_group_idx) const noexcept {
    return group_render_ && group_render_->has_active_angle_for_group(timing_group_idx);
}

void NotePipelineService::bind_depth_clip_backend(NoteDepthClipBackend backend) {
    if (group_render_) group_render_->bind_depth_clip_backend(std::move(backend));
}

void NotePipelineService::notify_depth_clip_renderer_recreated() noexcept {
    if (group_render_) group_render_->notify_depth_clip_renderer_recreated();
}

} // namespace ark::runtime
