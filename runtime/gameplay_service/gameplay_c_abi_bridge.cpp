#include "gameplay_service/gameplay_c_abi_bridge.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "ark/core/trampoline_slot_pool.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "gameplay_service/gameplay_capabilities.hpp"
#include "gameplay_service/telemetry_port.hpp"
#include "gameplay_service/timing_port.hpp"
#include "host/generated/ark_gameplay_api.generated.hpp"
#include "host/generated/ark_geometry_api.generated.hpp"
#include "note_pipeline/note_pipeline_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

namespace {

// A C callback lives in the native provider, including when it is
// registered on behalf of a Lua caller. The callback must retire with it.
core::OwnerToken native_callback_owner() {
    const auto& executor = core::native_lua_executor();
    return executor ? core::native_resource_owner(executor->mod_id) : core::current_owner();
}

void copy_cstr_out(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

void fill_frame_geometry_c(const FrameGeometrySnapshot& src, ArkFrameGeometry* out) noexcept {
    if (!out) return;
    const uint32_t sz = out->struct_size;
    std::memset(out, 0, sizeof(*out));
    out->struct_size = sz >= sizeof(ArkFrameGeometry) ? sizeof(ArkFrameGeometry) : sz;
    uint32_t flags = 0;
    if (src.camera_valid) flags |= ARK_FRAME_GEOMETRY_FLAG_CAMERA_VALID;
    if (src.inv_vp_valid) flags |= ARK_FRAME_GEOMETRY_FLAG_INV_VP_VALID;
    if (src.mirrored) flags |= ARK_FRAME_GEOMETRY_FLAG_MIRRORED;
    if (src.custom_mirror) flags |= ARK_FRAME_GEOMETRY_FLAG_CUSTOM_MIRROR;
    if (src.flipped_sky_plane) flags |= ARK_FRAME_GEOMETRY_FLAG_FLIPPED_SKY_PLANE;
    out->flags = flags;
    out->frame_id = src.frame_id;
    out->run_id = src.run_id;
    out->scene_generation = src.scene_generation;
    out->viewport_generation = src.viewport_generation;
    out->geometry_revision = src.geometry_revision;
    out->timing_group_transform_version = src.timing_group_transform_version;
    out->design_width = src.design_width;
    out->design_height = src.design_height;
    out->surface_width = src.surface_width;
    out->surface_height = src.surface_height;
    out->viewport = {src.viewport_x, src.viewport_y, src.viewport_width, src.viewport_height};
    out->visible_rect = {src.visible_origin_x, src.visible_origin_y, src.visible_width, src.visible_height};
    out->safe_area_insets = {src.safe_top, src.safe_bottom, src.safe_left, src.safe_right};
    out->safe_area_norm = {src.safe_norm_top, src.safe_norm_bottom, src.safe_norm_left, src.safe_norm_right};
    out->glview_scale_x = src.glview_scale_x;
    out->glview_scale_y = src.glview_scale_y;
    out->pixel_ratio = src.pixel_ratio;
    out->resolution_policy = src.resolution_policy;
    out->coord_origin = static_cast<uint8_t>(src.coord_origin);
    out->coord_units = static_cast<uint8_t>(src.coord_units);
    out->handedness = static_cast<uint8_t>(src.handedness);
    out->matrix_order = static_cast<uint8_t>(src.matrix_order);
    out->clip_space = static_cast<uint8_t>(src.clip_space);
    out->transform_direction = static_cast<uint8_t>(src.transform_direction);
    out->track_camera_mask = src.track_camera_mask;
    out->cam_z = src.cam_z;
    out->cam_scale = src.cam_scale;
    out->z_reference = src.z_reference;
    std::memcpy(out->view_proj, src.view_proj.data(), sizeof(out->view_proj));
    std::memcpy(out->inv_view_proj, src.inv_view_proj.data(), sizeof(out->inv_view_proj));
}

void fill_preview_result(const PreviewSeekResult& r, ArkGameplayPreviewResult* out) noexcept {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    out->ok = r.ok ? 1 : 0;
    out->stale_rejected = r.stale_rejected ? 1 : 0;
    out->rolled_back = r.rolled_back ? 1 : 0;
    out->audio_paused = r.audio_paused ? 1 : 0;
    out->not_saved_latched = r.not_saved_latched ? 1 : 0;
    out->preview_id = r.preview_id;
    out->scene_generation = r.scene_generation;
    out->chart_revision = r.chart_revision;
    out->settled_ms = r.settled_ms;
    copy_cstr_out(out->error_code, sizeof(out->error_code), r.error_code);
    copy_cstr_out(out->error, sizeof(out->error), r.error);
}

} // namespace

GameplayCAbiBridge::GameplayCAbiBridge(GameplayCAbiBridgeConfig config)
    : cfg_(std::move(config)) {
    init_tables();
}

GameplayCAbiBridge::~GameplayCAbiBridge() {
    unexport();
}

GameplayCAbiBridge* GameplayCAbiBridge::active_instance() noexcept {
    return core::ServiceInstanceSlot<GameplayCAbiBridge>::get();
}

IGameplayLaunchSourcePort* GameplayCAbiBridge::launch_source() const noexcept {
    return cfg_.gameplay ? cfg_.gameplay->launch_binding().source() : nullptr;
}

void GameplayCAbiBridge::init_tables() {
    const auto gameplay_get_gameplay_snapshot = [](ArkGameplaySnapshot* out) -> bool {
        auto* self = active_instance();
        if (!self || !out) return false;
        if (self->cfg_.custom_get_snapshot) {
            return self->cfg_.custom_get_snapshot(out);
        }
        if (!self->cfg_.gameplay || !self->cfg_.gameplay->is_active()) return false;
        const auto st = self->cfg_.gameplay->read_state();
        if (!st.active) return false;
        out->active = 1;
        out->paused = st.paused ? 1 : 0;
        out->finished = st.finished ? 1 : 0;
        out->_pad0 = 0;
        out->time_ms = st.time_ms;
        out->hp = st.hp;
        out->score = st.score;
        out->combo = st.combo;
        out->max_pure = st.max_pure;
        out->pure = st.pure;
        out->far = st.far;
        out->lost = st.lost;
        return true;
    };

    const auto gameplay_subscribe_note_judged = [](ArkNoteJudgedCallback cb, void* user_data) -> uint64_t {
        core::OwnerScope executor(native_callback_owner());
        auto* self = active_instance();
        if (!self || !cb) return 0;
        std::lock_guard lock(self->sub_mutex_);
        const auto& owner = core::current_owner();
        if (owner && !self->ownership_.track(owner->mod_id, [self](std::string_view) {
                std::lock_guard sub_lock(self->sub_mutex_);
                std::erase_if(self->note_subs_, [](const NoteSubscription& sub) {
                    return sub.owner == core::current_owner();
                });
            }, 1000, core::ResourceThread::Any)) return 0;
        const uint64_t handle = self->next_sub_handle_++;
        self->note_subs_.push_back(NoteSubscription{handle, cb, user_data, owner});
        return handle;
    };

    const auto gameplay_unsubscribe_note_judged = [](uint64_t handle) {
        core::OwnerScope executor(native_callback_owner());
        auto* self = active_instance();
        if (!self || handle == 0) return;
        std::lock_guard lock(self->sub_mutex_);
        std::erase_if(self->note_subs_, [handle](const NoteSubscription& sub) {
            if (sub.handle != handle || !core::same_owner(sub.owner)) return false;
            sub.subscribed->store(false, std::memory_order_release);
            return true;
        });
    };

    const auto gameplay_play_sfx = [](int32_t sfx_id) -> bool {
        auto* self = active_instance();
        if (!self) return false;
        if (self->cfg_.custom_play_sfx) {
            return self->cfg_.custom_play_sfx(sfx_id);
        }
        return self->cfg_.cocos_bridge && self->cfg_.cocos_bridge->play_ui_sfx(sfx_id);
    };

    const auto gameplay_launch_song = [](const char* song_id, int32_t diff, int32_t game_mode) -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_SONG_SELECT)) return false;
        auto* self = active_instance();
        if (!self || !song_id) return false;
        if (self->cfg_.custom_launch_song) {
            return self->cfg_.custom_launch_song(song_id, diff, game_mode);
        }
        auto* source = self->launch_source();
        return source && source->launch_song(song_id, diff, game_mode);
    };

    const auto gameplay_apply_chart_aff = [](const char* aff_text) -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_TIMELINE_CONTROL)) return false;
        auto* self = active_instance();
        if (!self || !self->cfg_.gameplay || !aff_text) return false;
        return self->cfg_.gameplay->apply_chart_aff(aff_text).ok;
    };

    const auto gameplay_seek_to_ms = [](int32_t target_ms, bool pause_after, bool keep_combo) -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_TIMELINE_CONTROL)) return false;
        auto* self = active_instance();
        if (!self) return false;
        if (self->cfg_.custom_seek_to_ms) {
            return self->cfg_.custom_seek_to_ms(target_ms, pause_after, keep_combo);
        }
        if (!self->cfg_.gameplay || !self->cfg_.gameplay->is_active()) return false;
        return self->cfg_.gameplay->seek_to_ms(target_ms, pause_after, keep_combo);
    };

    const auto gameplay_latch_chart_not_saved = [](const char* reason) -> bool {
        core::OwnerScope caller(native_callback_owner());
        const auto& owner = core::current_owner();
        auto* self = active_instance();
        if (!owner || !owner->active() || !self || !self->cfg_.isolator ||
            self->cfg_.isolator->sandbox_mode() != ARK_SANDBOX_OFFLINE) return false;
        const auto action = reason ? reason : "c_abi";
        if (self->cfg_.gameplay && self->cfg_.gameplay->is_active())
            return self->cfg_.isolator->protect_write(nullptr, self->cfg_.gameplay->run_snapshot().run_id, action);
        self->cfg_.isolator->latch_chart_not_saved(action);
        return true;
    };

    const auto gameplay_set_hp = [](float new_hp) -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_TIMELINE_CONTROL)) return false;
        auto* self = active_instance();
        return self && self->cfg_.gameplay && self->cfg_.gameplay->set_hp(new_hp);
    };

    const auto gameplay_end_game = [](bool track_lost) -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_TIMELINE_CONTROL)) return false;
        auto* self = active_instance();
        return self && self->cfg_.gameplay && self->cfg_.gameplay->end_game(track_lost);
    };

    const auto gameplay_get_hp_bar_handle = []() -> uint64_t {
        auto* self = active_instance();
        return (self && self->cfg_.gameplay) ? self->cfg_.gameplay->hp_bar_handle() : kInvalidNodeHandle;
    };

    const auto gameplay_get_ui_layer_handle = []() -> uint64_t {
        auto* self = active_instance();
        return (self && self->cfg_.gameplay) ? self->cfg_.gameplay->ui_layer_handle() : kInvalidNodeHandle;
    };

    const auto gameplay_get_scene_handle = []() -> uint64_t {
        auto* self = active_instance();
        return (self && self->cfg_.gameplay) ? self->cfg_.gameplay->scene_handle() : kInvalidNodeHandle;
    };

    const auto gameplay_get_telemetry_elapsed_ms = []() -> double {
        auto* self = active_instance();
        if (!self || !self->cfg_.telemetry) return 0.0;
        return self->cfg_.telemetry->telemetry().elapsed_ms;
    };

    const auto gameplay_is_isolation_inline_hooks_installed = []() -> bool {
        auto* self = active_instance();
        return self && self->cfg_.isolator && self->cfg_.isolator->inline_hooks_installed();
    };

    const auto gameplay_launch_song_ex = [](const char* song_id, int32_t difficulty,
                                            const ArkPlayLaunchOptions* options,
                                            char* out_err, size_t out_err_cap) -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_SONG_SELECT)) {
            copy_cstr_out(out_err, out_err_cap, "denied");
            return false;
        }
        auto* self = active_instance();
        if (!self || !song_id) {
            copy_cstr_out(out_err, out_err_cap, "SongSelectService unavailable");
            return false;
        }
        if (self->cfg_.custom_launch_song) {
            const int32_t mode = options ? options->game_mode : 0;
            const bool ok = self->cfg_.custom_launch_song(song_id, difficulty, mode);
            if (!ok) copy_cstr_out(out_err, out_err_cap, "launch_song failed");
            return ok;
        }
        auto* source = self->launch_source();
        if (!source) {
            copy_cstr_out(out_err, out_err_cap, "SongSelectService unavailable");
            return false;
        }
        std::string err;
        bool ok = false;
        if (options && (options->has_scroll_speed ||
                        (options->aff_override && options->aff_override[0]) ||
                        (options->title_override && options->title_override[0]))) {
            GameplayLaunchRequest req{};
            req.game_mode = options->game_mode;
            if (options->has_scroll_speed) req.scroll_speed = options->scroll_speed;
            if (options->aff_override && options->aff_override[0]) req.aff_override = options->aff_override;
            if (options->title_override && options->title_override[0]) req.title_override = options->title_override;
            ok = source->launch_song_with_options(song_id, difficulty, req, &err);
        } else {
            const int32_t mode = options ? options->game_mode : 0;
            ok = source->launch_song(song_id, difficulty, mode, &err);
        }
        if (!ok) copy_cstr_out(out_err, out_err_cap, err);
        return ok;
    };

    const auto gameplay_get_selected_partner = []() -> int32_t {
        auto* self = active_instance();
        if (self && self->cfg_.gameplay) {
            const auto gc = self->cfg_.gameplay->read_gauge_context();
            if (gc.valid && gc.partner_id >= 0) return gc.partner_id;
        }
        auto* source = self ? self->launch_source() : nullptr;
        return source ? source->selected_partner() : 0;
    };

    const auto gameplay_add_note_render_transform = [](const char* owner_mod_id, int32_t priority,
                                                       ArkGlobalNoteRenderTransformFn fn, void* user_data) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(owner_mod_id ? owner_mod_id : ""));
        auto* self = active_instance();
        if (!self || !self->cfg_.note_pipeline || !owner_mod_id || !owner_mod_id[0] || !fn) return 0;
        return self->cfg_.note_pipeline->add_render_transform(
            owner_mod_id, priority,
            [fn, user_data](RenderTransformContext& ctx) {
                ArkNoteRenderTransformCtx c{};
                c.time_ms = ctx.time_ms;
                c.kind = static_cast<uint8_t>(ctx.kind);
                c.flipped_sky = ctx.flipped_sky ? 1 : 0;
                c.hidden = ctx.hidden ? 1 : 0;
                c.pos_x = ctx.pos_x; c.pos_y = ctx.pos_y; c.pos_z = ctx.pos_z;
                c.offset_x = ctx.offset_x; c.offset_y = ctx.offset_y; c.offset_z = ctx.offset_z;
                c.rot_x = ctx.rot_x; c.rot_y = ctx.rot_y; c.rot_z = ctx.rot_z;
                c.scale_x = ctx.scale_x; c.scale_y = ctx.scale_y; c.scale_z = ctx.scale_z;
                c.alpha = ctx.alpha;
                fn(&c, user_data);
                ctx.pos_x = c.pos_x; ctx.pos_y = c.pos_y; ctx.pos_z = c.pos_z;
                ctx.offset_x = c.offset_x; ctx.offset_y = c.offset_y; ctx.offset_z = c.offset_z;
                ctx.rot_x = c.rot_x; ctx.rot_y = c.rot_y; ctx.rot_z = c.rot_z;
                ctx.scale_x = c.scale_x; ctx.scale_y = c.scale_y; ctx.scale_z = c.scale_z;
                ctx.alpha = c.alpha;
                ctx.flipped_sky = (c.flipped_sky != 0);
                ctx.hidden = (c.hidden != 0);
            });
    };

    const auto gameplay_remove_note_render_transform = [](const char* owner_mod_id, uint64_t transform_id) -> bool {
        core::OwnerScope executor(core::native_resource_owner(owner_mod_id ? owner_mod_id : ""));
        auto* self = active_instance();
        return self && self->cfg_.note_pipeline && owner_mod_id && transform_id != 0 &&
               self->cfg_.note_pipeline->remove_render_transform(owner_mod_id, transform_id);
    };

    const auto gameplay_prepare_segment = [](int32_t start_ms, int32_t lead_real_ms,
                                             bool freeze_enwiden, bool suppress_until_start,
                                             bool pause_after, bool keep_combo) -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_TIMELINE_CONTROL)) return false;
        auto* self = active_instance();
        if (!self || !self->cfg_.gameplay || !self->cfg_.gameplay->is_active()) return false;
        PrepareSegmentOptions opts{};
        opts.lead_real_ms = lead_real_ms;
        opts.freeze_enwiden = freeze_enwiden;
        opts.suppress_until_start = suppress_until_start;
        opts.pause_after = pause_after;
        opts.keep_combo = keep_combo;
        return self->cfg_.gameplay->prepare_segment(start_ms, opts);
    };

    const auto gameplay_set_timing_policy = [](bool scale_device_offset, bool smooth_audio_sync) -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_TIMELINE_CONTROL)) return false;
        auto* self = active_instance();
        if (!self || !self->cfg_.timing) return false;
        TimingPolicyPatch patch{};
        patch.scale_device_offset = scale_device_offset;
        patch.smooth_audio_sync = smooth_audio_sync;
        return self->cfg_.timing->apply_timing_policy_patch(patch);
    };

    const auto gameplay_set_no_fail = [](bool enabled) -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_TIMELINE_CONTROL)) return false;
        auto* self = active_instance();
        return self && self->cfg_.gameplay && self->cfg_.gameplay->set_no_fail(enabled);
    };
    const auto gameplay_is_no_fail = []() -> bool {
        auto* self = active_instance();
        return self && self->cfg_.gameplay && self->cfg_.gameplay->is_no_fail();
    };
    const auto gameplay_quit_to_song_select = []() -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_TIMELINE_CONTROL)) return false;
        auto* self = active_instance();
        return self && self->cfg_.gameplay && self->cfg_.gameplay->quit_to_song_select();
    };
    const auto gameplay_set_judgement_suppressed = [](bool judge, bool burst, bool hit_sfx) -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_TIMELINE_CONTROL)) return false;
        auto* self = active_instance();
        return self && self->cfg_.gameplay && self->cfg_.gameplay->set_judgement_suppressed(judge, burst, hit_sfx);
    };
    const auto gameplay_get_gauge_context = [](ArkGameplayGaugeContext* out_ctx) -> bool {
        auto* self = active_instance();
        if (!self || !out_ctx || !self->cfg_.gameplay) return false;
        *out_ctx = self->cfg_.gameplay->read_gauge_context();
        if (auto* source = self->launch_source(); !out_ctx->valid && source) {
            const int32_t fallback_pid = source->selected_partner();
            if (fallback_pid >= 0) out_ctx->partner_id = fallback_pid;
        }
        return out_ctx->valid != 0 || out_ctx->partner_id >= 0;
    };
    const auto gameplay_set_next_launch_gauge_override = [](const ArkGameplayGaugeContext* override_ctx) -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_TIMELINE_CONTROL)) return false;
        auto* self = active_instance();
        return self && override_ctx && self->cfg_.gameplay &&
               self->cfg_.gameplay->set_next_launch_gauge_override(*override_ctx);
    };
    const auto gameplay_clear_gauge_override = []() {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner()) return;
        auto* self = active_instance();
        if (self && self->cfg_.gameplay) {
            self->cfg_.gameplay->clear_gauge_override();
        }
    };
    const auto gameplay_get_eligibility = [](ArkGameplayEligibilitySnapshot* out_snap) -> bool {
        auto* self = active_instance();
        if (!self || !out_snap || !self->cfg_.gameplay) return false;
        std::memset(out_snap, 0, sizeof(*out_snap));
        const auto s = self->cfg_.gameplay->get_eligibility();
        out_snap->active = s.active ? 1 : 0;
        out_snap->offline_sandbox = s.offline_sandbox ? 1 : 0;
        out_snap->isolation_ready = s.isolation_ready ? 1 : 0;
        out_snap->timeline_ready = s.timeline_ready ? 1 : 0;
        out_snap->practice_eligible = s.practice_eligible ? 1 : 0;
        out_snap->preview_eligible = s.preview_eligible ? 1 : 0;
        out_snap->mode = static_cast<int32_t>(s.mode);
        out_snap->scene_generation = s.scene_generation;
        out_snap->chart_revision = s.chart_revision;
        copy_cstr_out(out_snap->mode_name, sizeof(out_snap->mode_name), s.mode_name);
        copy_cstr_out(out_snap->deny_code, sizeof(out_snap->deny_code), s.deny_code);
        copy_cstr_out(out_snap->deny_reason, sizeof(out_snap->deny_reason), s.deny_reason);
        return true;
    };
    const auto gameplay_execute_preview_transaction = [](const ArkGameplayPreviewRequest* req,
                                                         ArkGameplayPreviewResult* out_result) -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_TIMELINE_CONTROL)) {
            PreviewSeekResult denied{};
            denied.error_code = "denied";
            fill_preview_result(denied, out_result);
            return false;
        }
        auto* self = active_instance();
        if (!self || !req || !self->cfg_.gameplay) return false;
        PreviewSeekRequest r{};
        r.preview_id = req->preview_id;
        r.target_ms = req->target_ms;
        r.expected_scene_generation = req->expected_scene_generation;
        r.expected_chart_revision = req->expected_chart_revision;
        r.keep_audio_paused = req->keep_audio_paused != 0;
        r.reset_notes = req->reset_notes != 0;
        const auto res = self->cfg_.gameplay->execute_preview_transaction(r);
        fill_preview_result(res, out_result);
        return res.ok;
    };
    const auto gameplay_cancel_preview = [](bool has_restore_ms,
                                            int32_t restore_ms,
                                            ArkGameplayPreviewResult* out_result) -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_TIMELINE_CONTROL)) {
            PreviewSeekResult denied{};
            denied.error_code = "denied";
            fill_preview_result(denied, out_result);
            return false;
        }
        auto* self = active_instance();
        if (!self || !self->cfg_.gameplay) return false;
        const auto res = self->cfg_.gameplay->cancel_preview(
            has_restore_ms ? std::optional<int32_t>(restore_ms) : std::nullopt);
        fill_preview_result(res, out_result);
        return res.ok;
    };
    const auto gameplay_prepare_segment_strict = [](int32_t start_ms,
                                                    bool has_strict_end_ms,
                                                    int32_t strict_end_ms,
                                                    int32_t lead_real_ms,
                                                    bool freeze_enwiden,
                                                    bool suppress_until_start,
                                                    bool pause_after,
                                                    bool keep_combo) -> bool {
        core::OwnerScope caller(native_callback_owner());
        if (!core::current_owner() || !core::current_owner()->permits(ARK_CAP_TIMELINE_CONTROL)) return false;
        auto* self = active_instance();
        if (!self || !self->cfg_.gameplay || !self->cfg_.gameplay->is_active()) return false;
        PrepareSegmentOptions opts{};
        opts.lead_real_ms = lead_real_ms;
        opts.freeze_enwiden = freeze_enwiden;
        opts.suppress_until_start = suppress_until_start;
        opts.pause_after = pause_after;
        opts.keep_combo = keep_combo;
        if (has_strict_end_ms) opts.strict_end_ms = strict_end_ms;
        return self->cfg_.gameplay->prepare_segment(start_ms, opts);
    };

    gameplay_api_ = idl::make_ArkGameplayAPI(
        gameplay_get_gameplay_snapshot,
        gameplay_subscribe_note_judged,
        gameplay_unsubscribe_note_judged,
        gameplay_play_sfx,
        gameplay_launch_song,
        gameplay_apply_chart_aff,
        gameplay_seek_to_ms,
        gameplay_latch_chart_not_saved,
        gameplay_set_hp,
        gameplay_end_game,
        gameplay_get_hp_bar_handle,
        gameplay_get_ui_layer_handle,
        gameplay_get_scene_handle,
        gameplay_get_telemetry_elapsed_ms,
        gameplay_is_isolation_inline_hooks_installed,
        gameplay_launch_song_ex,
        gameplay_get_selected_partner,
        gameplay_add_note_render_transform,
        gameplay_remove_note_render_transform,
        gameplay_prepare_segment,
        gameplay_set_timing_policy,
        gameplay_set_no_fail,
        gameplay_is_no_fail,
        gameplay_quit_to_song_select,
        gameplay_set_judgement_suppressed,
        gameplay_get_gauge_context,
        gameplay_set_next_launch_gauge_override,
        gameplay_clear_gauge_override,
        gameplay_get_eligibility,
        gameplay_execute_preview_transaction,
        gameplay_cancel_preview,
        gameplay_prepare_segment_strict);

    const auto geometry_project_world_to_screen = [](const ArkVec3* world, ArkProjectedPoint* out) -> bool {
        auto* self = active_instance();
        if (!self || !gameplay_capability_ready(self->cfg_.capabilities, "gameplay_camera") || !world || !out || !self->cfg_.gameplay ||
            !self->cfg_.gameplay->is_gameplay_thread() ||
            !std::isfinite(world->x) || !std::isfinite(world->y) || !std::isfinite(world->z)) {
            return false;
        }
        const auto point = self->cfg_.gameplay->project_world_to_screen(world->x, world->y, world->z);
        if (!point) return false;
        *out = {point->x, point->y, point->ndc_z, point->clip_w,
                static_cast<uint8_t>(point->visible), {}};
        return true;
    };

    const auto geometry_unproject_screen_ray = [](float x, float y, ArkWorldRay* out) -> bool {
        auto* self = active_instance();
        if (!self || !gameplay_capability_ready(self->cfg_.capabilities, "gameplay_camera") || !out || !self->cfg_.gameplay) return false;
        const auto ray = self->cfg_.gameplay->unproject_screen_ray(x, y);
        if (!ray) return false;
        *out = {{ray->origin.x, ray->origin.y, ray->origin.z},
                {ray->direction.x, ray->direction.y, ray->direction.z}};
        return true;
    };

    const auto geometry_get_gameplay_track_node = []() -> uint64_t {
        auto* self = active_instance();
        if (!self || !self->cfg_.gameplay || !self->cfg_.gameplay->is_gameplay_thread()) return 0;
        return self->cfg_.gameplay->track_layer_handle();
    };

    const auto geometry_set_node_transform_3d = [](uint64_t node, ArkNodeTransform3D transform,
                                                   const ArkVec3* value) -> bool {
        auto* self = active_instance();
        if (!self || !node || !value || !self->cfg_.gameplay ||
            !self->cfg_.gameplay->is_gameplay_thread() || !self->cfg_.cocos_bridge ||
            node != self->cfg_.gameplay->track_layer_handle()) {
            return false;
        }
        return self->cfg_.cocos_bridge->set_transform_3d(node, transform, *value);
    };

    const auto geometry_register_track_lane = [](uint64_t track, const char* mod, const char* id,
                                                 const ArkTrackLaneSpec* spec) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* self = active_instance();
        if (!self || !gameplay_capability_ready(self->cfg_.capabilities, "track_lanes") || !track || !mod || !id || !spec || !self->cfg_.gameplay) {
            return 0;
        }
        return self->cfg_.gameplay->register_track_lane(track, mod, id, *spec);
    };

    const auto geometry_unregister_track_lane = [](const char* mod, uint64_t lane) -> bool {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* self = active_instance();
        return self && gameplay_capability_ready(self->cfg_.capabilities, "track_lanes") && mod && lane && self->cfg_.gameplay &&
               self->cfg_.gameplay->unregister_track_lane(mod, lane);
    };

    const auto geometry_pick_track_lane = [](float x, float y, ArkTrackLaneHit* out) -> bool {
        auto* self = active_instance();
        if (!self || !gameplay_capability_ready(self->cfg_.capabilities, "track_lanes") || !out || !self->cfg_.gameplay) return false;
        const auto hit = self->cfg_.gameplay->pick_track_lane(x, y);
        if (!hit) return false;
        *out = *hit;
        return true;
    };

    const auto geometry_get_track_lane_quad = [](uint64_t lane, ArkVec3* out) -> bool {
        auto* self = active_instance();
        if (!self || !gameplay_capability_ready(self->cfg_.capabilities, "track_lanes") || !lane || !out || !self->cfg_.gameplay) return false;
        const auto corners = self->cfg_.gameplay->track_lane_quad(lane);
        if (!corners) return false;
        std::copy(corners->begin(), corners->end(), out);
        return true;
    };

    const auto geometry_set_track_lane_mesh = [](const char* mod, uint64_t lane,
                                                 const ArkTrackMeshVertex* vertices, size_t count) -> bool {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* self = active_instance();
        if (!self || !gameplay_capability_ready(self->cfg_.capabilities, "track_lanes") || !mod || !lane || (count && !vertices) ||
            count > ARK_TRACK_MESH_MAX_VERTICES || !self->cfg_.gameplay) {
            return false;
        }
        return self->cfg_.gameplay->set_track_lane_mesh(mod, lane, {vertices, count});
    };

    const auto geometry_register_custom_note_type = [](const char* mod,
                                                       const ArkCustomNoteTypeDesc* desc) -> bool {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* self = active_instance();
        if (!self || !self->cfg_.note_pipeline || !mod || !mod[0] || !desc || !desc->id || !desc->id[0] ||
            !desc->aff_keyword || !desc->aff_keyword[0] || !desc->parse) {
            return false;
        }
        NoteTypeDefinition def;
        def.id = desc->id;
        def.aff_keyword = desc->aff_keyword;
        switch (desc->carrier) {
            case ARK_NOTE_CARRIER_TAP:    def.carrier = StockNoteKind::Tap; break;
            case ARK_NOTE_CARRIER_HOLD:   def.carrier = StockNoteKind::Hold; break;
            case ARK_NOTE_CARRIER_ARC:    def.carrier = StockNoteKind::Arc; break;
            case ARK_NOTE_CARRIER_ARCTAP: def.carrier = StockNoteKind::ArcTap; break;
            default: return false;
        }
        def.judgement = {desc->early_ms, desc->late_ms};
        auto parse_fn = desc->parse;
        auto render_fn = desc->render;
        auto judge_fn = desc->judge;
        void* ud = desc->user_data;

        def.parse = [parse_fn, ud](const AffParsedEvent& ev,
                                   CustomNoteMetadata& out_meta) -> bool {
            std::vector<const char*> c_args;
            c_args.reserve(ev.args.size());
            for (const auto& a : ev.args) c_args.push_back(a.c_str());
            ArkCustomAffParseInput in{};
            in.keyword = ev.keyword.c_str();
            in.args = c_args.empty() ? nullptr : c_args.data();
            in.arg_count = c_args.size();
            in.line_number = ev.line_number;
            in.default_time_ms = ev.timing_ms;

            ArkCustomAffParseOutput out{};
            out.time_ms = ev.timing_ms;
            out.end_ms = ev.timing_ms;
            out.carrier_lane = -1;
            if (!parse_fn(&in, &out, ud)) return false;

            out_meta.timing_ms = out.time_ms;
            out_meta.end_timing_ms = out.end_ms;
            if (out.carrier_lane >= 0 && out.carrier_lane <= 5) {
                out_meta.carrier_lane = out.carrier_lane;
            }
            out_meta.x_start = out.x;
            out_meta.y_coord = out.y;
            out_meta.x_end = out.has_x_end ? out.x_end : out.x;
            if (out.has_y_end) out_meta.y_end = out.y_end;
            if (out.hitbox.valid) {
                NoteHitbox hb{};
                hb.plane = (out.hitbox.plane == 1) ? NoteHitboxPlane::SkyXY
                                                   : NoteHitboxPlane::GroundXZ;
                hb.min_x = out.hitbox.min_x;
                hb.max_x = out.hitbox.max_x;
                hb.min_v = out.hitbox.min_v;
                hb.max_v = out.hitbox.max_v;
                hb.depth = out.hitbox.depth;
                out_meta.hitbox = hb;
            }
            out.track_lane_id[sizeof(out.track_lane_id) - 1] = '\0';
            if (out.track_lane_id[0] != '\0') {
                out_meta.track_lane_id = out.track_lane_id;
            }
            return true;
        };

        if (render_fn) {
            def.render = [render_fn, ud](RenderTransformContext& ctx) {
                ArkNoteRenderContext c{};
                c.time_ms = ctx.time_ms;
                c.kind = static_cast<uint8_t>(ctx.kind);
                c.flipped_sky = ctx.flipped_sky ? 1 : 0;
                c.hidden = ctx.hidden ? 1 : 0;
                c.custom_type = ctx.custom_meta ? ctx.custom_meta->custom_type.c_str() : "";
                c.track_lane_id = ctx.custom_meta ? ctx.custom_meta->track_lane_id.c_str() : "";
                c.note_time_ms = ctx.custom_meta ? ctx.custom_meta->timing_ms : 0;
                c.note_end_ms = ctx.custom_meta ? ctx.custom_meta->end_timing_ms : 0;
                c.pos_x = ctx.pos_x; c.pos_y = ctx.pos_y; c.pos_z = ctx.pos_z;
                c.offset_x = ctx.offset_x; c.offset_y = ctx.offset_y; c.offset_z = ctx.offset_z;
                c.rot_x = ctx.rot_x; c.rot_y = ctx.rot_y; c.rot_z = ctx.rot_z;
                c.scale_x = ctx.scale_x; c.scale_y = ctx.scale_y; c.scale_z = ctx.scale_z;
                c.alpha = ctx.alpha;
                render_fn(&c, ud);
                ctx.pos_x = c.pos_x; ctx.pos_y = c.pos_y; ctx.pos_z = c.pos_z;
                ctx.offset_x = c.offset_x; ctx.offset_y = c.offset_y; ctx.offset_z = c.offset_z;
                ctx.rot_x = c.rot_x; ctx.rot_y = c.rot_y; ctx.rot_z = c.rot_z;
                ctx.scale_x = c.scale_x; ctx.scale_y = c.scale_y; ctx.scale_z = c.scale_z;
                ctx.alpha = c.alpha;
                ctx.flipped_sky = (c.flipped_sky != 0);
                ctx.hidden = (c.hidden != 0);
            };
        } else {
            def.render = [](RenderTransformContext&) {};
        }

        if (judge_fn) {
            def.judge = [judge_fn, ud](const CustomJudgementContext& ctx)
                -> std::optional<NoteJudgementDecision> {
                ArkNoteJudgeContext c{};
                c.note_time_ms = ctx.note_time_ms;
                c.note_end_ms = ctx.note_end_ms;
                c.hit_time_ms = ctx.hit_time_ms;
                c.delta_ms = ctx.delta_ms;
                c.kind = static_cast<uint8_t>(ctx.kind);
                c.track_lane_handle = ctx.track_lane_handle;
                c.custom_type = ctx.custom_meta ? ctx.custom_meta->custom_type.c_str() : "";
                c.track_lane_id = ctx.custom_meta ? ctx.custom_meta->track_lane_id.c_str() : "";
                c.hit_world = {ctx.hit_x, ctx.hit_y, ctx.hit_z};
                ArkNoteJudgeDecision dec{};
                dec.consume_touch = 1;
                if (!judge_fn(&c, &dec, ud)) return std::nullopt;
                return NoteJudgementDecision{
                    dec.judge_type, dec.early_late, dec.consume_touch != 0};
            };
        }

        return self->cfg_.note_pipeline->register_type(mod, std::move(def));
    };

    const auto geometry_unregister_mod_note_types = [](const char* mod) {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* self = active_instance();
        if (self && self->cfg_.note_pipeline && mod) {
            self->cfg_.note_pipeline->remove_types_for_mod(mod);
        }
    };

    const auto geometry_apply_chart_aff = [](const char* aff_text) -> bool {
        auto* self = active_instance();
        if (!self || !self->cfg_.gameplay || !aff_text) return false;
        if (const auto& owner = core::current_owner(); owner && !owner->permits(ARK_CAP_TIMELINE_CONTROL)) {
            return false;
        }
        return self->cfg_.gameplay->apply_chart_aff(aff_text).ok;
    };

    const auto geometry_register_track_mesh_3d = [](uint64_t track, const char* mod, const char* id) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* self = active_instance();
        if (!self || !gameplay_capability_ready(self->cfg_.capabilities, "track_mesh_3d") || !track || !mod || !id || !self->cfg_.gameplay) return 0;
        return self->cfg_.gameplay->register_track_mesh_3d(track, mod, id);
    };

    const auto geometry_set_track_mesh_3d = [](const char* mod, uint64_t mesh,
                                               const ArkTrackMesh3DVertex* vertices, size_t count) -> bool {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* self = active_instance();
        if (!self || !gameplay_capability_ready(self->cfg_.capabilities, "track_mesh_3d") || !mod || !mesh || (count && !vertices) ||
            count > ARK_TRACK_MESH_3D_MAX_VERTICES || !self->cfg_.gameplay) {
            return false;
        }
        return self->cfg_.gameplay->set_track_mesh_3d(mod, mesh, {vertices, count});
    };

    const auto geometry_unregister_track_mesh_3d = [](const char* mod, uint64_t mesh) -> bool {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* self = active_instance();
        return self && gameplay_capability_ready(self->cfg_.capabilities, "track_mesh_3d") && mod && mesh && self->cfg_.gameplay &&
               self->cfg_.gameplay->unregister_track_mesh_3d(mod, mesh);
    };

    struct GeometryAuth {
        static int32_t check(const ArkModContext* ctx, GameplayCAbiBridge*& out_self,
                             core::OwnerToken& out_owner) {
            out_self = active_instance();
            if (!out_self || !out_self->cfg_.gameplay) return ARK_GEOMETRY_UNAVAILABLE;
            if (out_self->cfg_.dispatcher && !out_self->cfg_.dispatcher->is_event_thread()) {
                return ARK_GEOMETRY_WRONG_THREAD;
            }
            if (out_self->cfg_.mod_bus_facet) {
                out_owner = ctx ? out_self->cfg_.mod_bus_facet->authenticate_context(ctx) : core::OwnerToken{};
                if (!out_owner || !out_owner->active()) return ARK_GEOMETRY_UNAUTHORIZED;
            } else {
                if (!ctx) return ARK_GEOMETRY_UNAUTHORIZED;
                out_owner = core::current_owner();
                if (out_owner && !out_owner->active()) return ARK_GEOMETRY_UNAUTHORIZED;
            }
            return ARK_GEOMETRY_OK;
        }
    };

    const auto geometry_get_frame_geometry = [](const ArkModContext* ctx,
                                                ArkFrameGeometry* out_geometry) -> int32_t {
        GameplayCAbiBridge* self = nullptr;
        core::OwnerToken owner;
        if (const int32_t st = GeometryAuth::check(ctx, self, owner); st != ARK_GEOMETRY_OK) return st;
        if (!out_geometry || out_geometry->struct_size < sizeof(ArkFrameGeometry)) {
            return ARK_GEOMETRY_INVALID_ARGUMENT;
        }
        core::OwnerScope scope(owner);
        if (owner && !scope.entered()) return ARK_GEOMETRY_UNAUTHORIZED;
        const FrameGeometrySnapshot snap = self->cfg_.gameplay->frame_geometry_snapshot();
        fill_frame_geometry_c(snap, out_geometry);
        return ARK_GEOMETRY_OK;
    };

    const auto geometry_project_batch = [](const ArkModContext* ctx,
                                           uint64_t expected_scene_generation,
                                           const ArkVec3* world_points,
                                           size_t count,
                                           ArkProjectedPoint* out_points,
                                           size_t* out_written) -> int32_t {
        if (out_written) *out_written = 0;
        GameplayCAbiBridge* self = nullptr;
        core::OwnerToken owner;
        if (const int32_t st = GeometryAuth::check(ctx, self, owner); st != ARK_GEOMETRY_OK) return st;
        if (count > ARK_GEOMETRY_BATCH_MAX_POINTS || (count > 0 && (!world_points || !out_points))) {
            return ARK_GEOMETRY_INVALID_ARGUMENT;
        }
        core::OwnerScope scope(owner);
        if (owner && !scope.entered()) return ARK_GEOMETRY_UNAUTHORIZED;
        size_t written = 0;
        const int32_t rc = self->cfg_.gameplay->project_points_batch(
            expected_scene_generation,
            count ? std::span<const ArkVec3>(world_points, count) : std::span<const ArkVec3>{},
            count ? std::span<ArkProjectedPoint>(out_points, count) : std::span<ArkProjectedPoint>{},
            written);
        if (out_written) *out_written = written;
        return rc;
    };

    const auto geometry_unproject_batch = [](const ArkModContext* ctx,
                                             uint64_t expected_scene_generation,
                                             const ArkScreenPoint* screen_points,
                                             size_t count,
                                             ArkWorldRay* out_rays,
                                             size_t* out_written) -> int32_t {
        if (out_written) *out_written = 0;
        GameplayCAbiBridge* self = nullptr;
        core::OwnerToken owner;
        if (const int32_t st = GeometryAuth::check(ctx, self, owner); st != ARK_GEOMETRY_OK) return st;
        if (count > ARK_GEOMETRY_BATCH_MAX_POINTS || (count > 0 && (!screen_points || !out_rays))) {
            return ARK_GEOMETRY_INVALID_ARGUMENT;
        }
        core::OwnerScope scope(owner);
        if (owner && !scope.entered()) return ARK_GEOMETRY_UNAUTHORIZED;
        size_t written = 0;
        const int32_t rc = self->cfg_.gameplay->unproject_points_batch(
            expected_scene_generation,
            count ? std::span<const ArkScreenPoint>(screen_points, count) : std::span<const ArkScreenPoint>{},
            count ? std::span<ArkWorldRay>(out_rays, count) : std::span<ArkWorldRay>{},
            written);
        if (out_written) *out_written = written;
        return rc;
    };

    const auto geometry_subscribe_viewport_changed = [](const ArkModContext* ctx,
                                                        ArkViewportChangedFn callback,
                                                        void* user_data,
                                                        uint64_t* out_token) -> int32_t {
        if (out_token) *out_token = 0;
        GameplayCAbiBridge* self = nullptr;
        core::OwnerToken owner;
        if (const int32_t st = GeometryAuth::check(ctx, self, owner); st != ARK_GEOMETRY_OK) return st;
        if (!callback || !out_token) return ARK_GEOMETRY_INVALID_ARGUMENT;
        core::OwnerScope scope(owner);
        if (owner && !scope.entered()) return ARK_GEOMETRY_UNAUTHORIZED;
        const uint64_t token = self->cfg_.gameplay->subscribe_viewport_changed(
            [callback, user_data](const FrameGeometrySnapshot& snap, uint64_t prev_gen) {
                ArkFrameGeometry c_snap{};
                c_snap.struct_size = sizeof(c_snap);
                fill_frame_geometry_c(snap, &c_snap);
                callback(&c_snap, prev_gen, user_data);
            });
        if (token == 0) {
            if (owner && owner->budget_if_allocated() &&
                owner->budget_if_allocated()->last_reject() != core::BudgetRejectCode::Ok) {
                return ARK_GEOMETRY_BUDGET_EXCEEDED;
            }
            return ARK_GEOMETRY_BUSY;
        }
        *out_token = token;
        return ARK_GEOMETRY_OK;
    };

    const auto geometry_unsubscribe_viewport_changed = [](const ArkModContext* ctx,
                                                          uint64_t token) -> int32_t {
        GameplayCAbiBridge* self = nullptr;
        core::OwnerToken owner;
        if (const int32_t st = GeometryAuth::check(ctx, self, owner); st != ARK_GEOMETRY_OK) return st;
        if (token == 0) return ARK_GEOMETRY_INVALID_ARGUMENT;
        core::OwnerScope scope(owner);
        if (owner && !scope.entered()) return ARK_GEOMETRY_UNAUTHORIZED;
        return self->cfg_.gameplay->unsubscribe_viewport_changed(token) ? ARK_GEOMETRY_OK : ARK_GEOMETRY_NOT_FOUND;
    };

    geometry_api_ = idl::make_ArkGeometryAPI(
        geometry_project_world_to_screen,
        geometry_unproject_screen_ray,
        geometry_get_gameplay_track_node,
        geometry_set_node_transform_3d,
        geometry_register_track_lane,
        geometry_unregister_track_lane,
        geometry_pick_track_lane,
        geometry_get_track_lane_quad,
        nullptr,
        geometry_set_track_lane_mesh,
        geometry_register_custom_note_type,
        geometry_unregister_mod_note_types,
        geometry_apply_chart_aff,
        geometry_register_track_mesh_3d,
        geometry_set_track_mesh_3d,
        geometry_unregister_track_mesh_3d,
        geometry_get_frame_geometry,
        geometry_project_batch,
        geometry_unproject_batch,
        geometry_subscribe_viewport_changed,
        geometry_unsubscribe_viewport_changed);
}

bool GameplayCAbiBridge::export_to_mod_bus(core::ModBus& bus) {
    if (gameplay_exported_) return bus_ == &bus;
    bus_ = &bus;
    active_guard_.bind(this);

    gameplay_exported_ = idl::export_api(bus, gameplay_api_);
    if (!gameplay_exported_) {
        active_guard_.reset();
        bus_ = nullptr;
    }
    return gameplay_exported_;
}

bool GameplayCAbiBridge::export_geometry(bool with_touch_reader) {
    if (!bus_ || !gameplay_exported_) return false;
    if (geometry_exported_) return true;
    if (with_touch_reader) {
        geometry_api_.read_track_touches = [](uint64_t after, ArkTrackTouch* out, size_t capacity) -> size_t {
            auto* self = active_instance();
            if (!self || !gameplay_capability_ready(self->cfg_.capabilities, "track_touches") ||
                !out || !capacity || !self->cfg_.gameplay) return 0;
            return self->cfg_.gameplay->read_track_touches(after, out, capacity);
        };
    } else {
        geometry_api_.read_track_touches = nullptr;
    }
    geometry_exported_ = idl::export_api(*bus_, geometry_api_);
    return geometry_exported_;
}

void GameplayCAbiBridge::unexport() {
    if (bus_) {
        if (geometry_exported_) {
            idl::unexport_api(*bus_, geometry_api_);
            geometry_exported_ = false;
        }
        if (gameplay_exported_) {
            idl::unexport_api(*bus_, gameplay_api_);
            gameplay_exported_ = false;
        }
        bus_ = nullptr;
    }
    {
        std::lock_guard lock(sub_mutex_);
        for (const auto& sub : note_subs_) sub.subscribed->store(false, std::memory_order_release);
        note_subs_.clear();
    }
    active_guard_.reset();
}

void GameplayCAbiBridge::dispatch_note_judged(const ArkNoteJudgedInfo& info) {
    std::vector<NoteSubscription> snap;
    {
        std::lock_guard lock(sub_mutex_);
        snap = note_subs_;
    }
    for (const auto& s : snap) {
        if (!s.cb || !s.subscribed->load(std::memory_order_acquire)) continue;
        core::OwnerScope scope(s.owner);
        if (!scope.entered()) continue;
        s.cb(&info, s.user_data);
    }
}

} // namespace ark::runtime
