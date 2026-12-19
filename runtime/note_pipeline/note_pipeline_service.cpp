#include "ark/core/owned_callback.hpp"
#include "note_pipeline/note_pipeline_service.hpp"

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
    saved_render_baselines_.clear();
}

void NotePipelineService::set_post_render_note_hook(PostRenderNoteHook cb) {
    std::lock_guard lock(mutex_);
    post_render_note_hook_ = std::move(cb);
}

void NotePipelineService::set_pre_render_arc_hook(PreRenderArcHook cb) {
    std::lock_guard lock(mutex_);
    pre_render_arc_hook_ = std::move(cb);
}

void NotePipelineService::rebase_render_state(void* render_note, bool visible, std::optional<uint8_t> opacity) {
    std::lock_guard lock(mutex_);
    if (const auto it = saved_render_baselines_.find(render_note); it != saved_render_baselines_.end()) {
        it->second.visible = visible;
        if (opacity) it->second.opacity = *opacity;
    }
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

    // 1. Restore any previous-frame scale/rotation/visibility overrides before native update runs
    std::optional<SavedRenderBaseline> prev;
    PreRenderArcHook pre_arc;
    {
        std::lock_guard lock(mutex_);
        if (kind == StockNoteKind::Arc) pre_arc = pre_render_arc_hook_;
        if (auto it = saved_render_baselines_.find(render_note); it != saved_render_baselines_.end()) {
            prev = it->second;
            saved_render_baselines_.erase(it);
        }
    }
    if (prev) {
        rview.set_scale_x(prev->scale_x);
        rview.set_scale_y(prev->scale_y);
        rview.set_scale_z(prev->scale_z);
        rview.set_rotation_3d(bindings::RawVec3{prev->rot_x, prev->rot_y, prev->rot_z});
        rview.set_opacity(prev->opacity);
        rview.set_visible(prev->visible);
        if (kind == StockNoteKind::ArcTap) {
            if (prev->arc_tap_model_opacity) {
                if (const auto model = rview.arctap_model()) model.set_opacity(*prev->arc_tap_model_opacity);
            }
            if (prev->arc_tap_shadow_visible) {
                if (const auto shadow = rview.arctap_ground_shadow()) shadow.set_visible(true);
            }
        }
    }

    // 2. Run native RenderNote::update(timeMs)
    if (pre_arc) pre_arc(render_note);
    if (orig) orig(render_note, time_ms);

    // 3. Fast path: skip transform snapshot if no global transforms and note has no custom metadata
    void* logic_note = rview.logic_note();
    // Keep the parent active so native positioning and judgement for its ArcTap still run.
    if (kind == StockNoteKind::Arc && is_synthetic_carrier_arc(logic_note)) {
        if (const auto body = rview.arc_body_node()) body.set_visible(false);
        if (const auto head = rview.arc_head_node()) head.set_visible(false);
        if (const auto cap = rview.arc_cap_sprite()) cap.set_visible(false);
    }
    PostRenderNoteHook post_cb;
    {
        std::lock_guard lock(mutex_);
        post_cb = post_render_note_hook_;
    }
    if (!has_render_work(logic_note)) {
        if (post_cb && logic_note) post_cb(render_note, logic_note, kind);
        return;
    }

    // 4. Snapshot post-native baseline & invoke transform chain
    SavedRenderBaseline base{};
    base.scale_x = rview.scale_x();
    base.scale_y = rview.scale_y();
    base.scale_z = rview.scale_z();
    const auto base_rot = rview.rotation_3d();
    base.rot_x = base_rot.x;
    base.rot_y = base_rot.y;
    base.rot_z = base_rot.z;
    base.opacity = rview.opacity();
    base.visible = rview.visible();

    const auto base_pos = rview.position();
    const float base_px = base_pos.x;
    const float base_py = base_pos.y;
    const float base_pz = rview.position_z_field();

    RenderTransformContext ctx{};
    ctx.render_note = render_note;
    ctx.logic_note = logic_note;
    ctx.kind = kind;
    ctx.time_ms = time_ms;
    ctx.pos_x = base_px;
    ctx.pos_y = base_py;
    ctx.pos_z = base_pz;
    ctx.rot_x = base.rot_x;
    ctx.rot_y = base.rot_y;
    ctx.rot_z = base.rot_z;
    ctx.scale_x = 1.0f;
    ctx.scale_y = 1.0f;
    ctx.scale_z = 1.0f;
    ctx.alpha = static_cast<float>(base.opacity) / 255.0f;
    ctx.flipped_sky = false;
    ctx.hidden = !base.visible;

    dispatch_render_updated(ctx);

    float final_px = (std::isfinite(ctx.pos_x) ? ctx.pos_x : base_px) +
                     (std::isfinite(ctx.offset_x) ? ctx.offset_x : 0.0f);
    float final_py = (std::isfinite(ctx.pos_y) ? ctx.pos_y : base_py) +
                     (std::isfinite(ctx.offset_y) ? ctx.offset_y : 0.0f);
    float final_pz = (std::isfinite(ctx.pos_z) ? ctx.pos_z : base_pz) +
                     (std::isfinite(ctx.offset_z) ? ctx.offset_z : 0.0f);
    if (ctx.flipped_sky) {
        final_py = 550.0f - final_py;
    }

    const float final_rx = std::isfinite(ctx.rot_x) ? ctx.rot_x : base.rot_x;
    const float final_ry = std::isfinite(ctx.rot_y) ? ctx.rot_y : base.rot_y;
    const float final_rz = std::isfinite(ctx.rot_z) ? ctx.rot_z : base.rot_z;
    const float final_sx = base.scale_x * (std::isfinite(ctx.scale_x) ? ctx.scale_x : 1.0f);
    const float final_sy = base.scale_y * (std::isfinite(ctx.scale_y) ? ctx.scale_y : 1.0f);
    const float final_sz = base.scale_z * (std::isfinite(ctx.scale_z) ? ctx.scale_z : 1.0f);
    const float clamped_alpha = std::clamp(std::isfinite(ctx.alpha) ? ctx.alpha : 1.0f, 0.0f, 1.0f);
    const auto final_opacity = static_cast<uint8_t>(std::lround(clamped_alpha * 255.0f));
    const bool final_visible = !ctx.hidden;

    const bool pos_changed = (final_px != base_px || final_py != base_py || final_pz != base_pz);
    const bool rot_changed = (final_rx != base.rot_x || final_ry != base.rot_y || final_rz != base.rot_z);
    const bool scale_changed = (final_sx != base.scale_x || final_sy != base.scale_y || final_sz != base.scale_z);
    const bool opacity_changed = (final_opacity != base.opacity);
    const bool vis_changed = (final_visible != base.visible);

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

    // Mirror the native ArcTap hide path for its model and floor shadow.
    // Simultaneous ground-note links are stored separately on LogicTapNote.
    if (kind == StockNoteKind::ArcTap && !final_visible) {
        if (const auto model = rview.arctap_model()) {
            base.arc_tap_model_opacity = model.opacity();
            model.set_opacity(0);
        }
        if (const auto shadow = rview.arctap_ground_shadow()) {
            base.arc_tap_shadow_visible = shadow.visible();
            shadow.set_visible(false);
        }
    }

    if (ctx.judge_x && std::isfinite(*ctx.judge_x)) {
        rview.set_judge_x(static_cast<int32_t>(std::lround(*ctx.judge_x)));
    }
    if (ctx.judge_y && std::isfinite(*ctx.judge_y)) {
        rview.set_judge_y(static_cast<int32_t>(std::lround(*ctx.judge_y)));
    }

    if (rot_changed || scale_changed || opacity_changed || vis_changed ||
        base.arc_tap_model_opacity || base.arc_tap_shadow_visible) {
        std::lock_guard lock(mutex_);
        saved_render_baselines_[render_note] = base;
    }
    if (post_cb && logic_note) {
        post_cb(render_note, logic_note, kind);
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
    return aff_handlers_.emplace(std::move(keyword), TypeEntry{std::move(mod_id), std::move(definition), false}).second;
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
    return aff_handlers_.emplace(std::move(keyword), TypeEntry{std::move(mod_id), std::move(definition), true}).second;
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
}

void NotePipelineService::mark_synthetic_carrier_arc(void* logic_arc_ptr, const void* owner_chart) {
    if (!logic_arc_ptr) return;
    std::lock_guard lock(mutex_);
    synthetic_carrier_arcs_.insert_or_assign(logic_arc_ptr, owner_chart);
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
    side_table_.erase(logic_note_ptr);
    synthetic_carrier_arcs_.erase(logic_note_ptr);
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
    std::erase_if(synthetic_carrier_arcs_, [logic_chart_ptr](const auto& kv) {
        return kv.second == logic_chart_ptr;
    });
    saved_render_baselines_.clear();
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
        side_table_.erase(note);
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
    std::erase_if(live_notes_, [this, scene](const auto& entry) {
        if (entry.second.scene != scene) return false;
        note_handles_.erase(entry.second.handle);
        side_table_.erase(entry.first);
        return true;
    });
    saved_render_baselines_.clear();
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
        std::erase_if(side_table_, [mod_id](const auto& entry) { return entry.second.activation == core::current_owner() && entry.second.owner_mod_id == mod_id; });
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

} // namespace ark::runtime
