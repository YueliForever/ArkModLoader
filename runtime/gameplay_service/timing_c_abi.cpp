#include "gameplay_service/timing_c_abi.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>

#include "gameplay_service/gameplay_timing_service.hpp"
#include "host/generated/ark_timing_api.generated.hpp"

namespace ark::runtime {
namespace {

void copy_fixed_str(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

uint32_t map_clock_status(ClockStatus s) noexcept {
    switch (s) {
        case ClockStatus::Reset: return ARK_CLOCK_STATUS_RESET;
        case ClockStatus::Missing: return ARK_CLOCK_STATUS_MISSING;
        case ClockStatus::Interrupted: return ARK_CLOCK_STATUS_INTERRUPTED;
        case ClockStatus::SourceChanged: return ARK_CLOCK_STATUS_SOURCE_CHANGED;
        case ClockStatus::Rejected: return ARK_CLOCK_STATUS_REJECTED;
        case ClockStatus::Valid: return ARK_CLOCK_STATUS_VALID;
        default: return ARK_CLOCK_STATUS_NEVER;
    }
}

uint32_t map_plan_state(PlaybackPlanState s) noexcept {
    switch (s) {
        case PlaybackPlanState::Rejected: return ARK_PLAYBACK_PLAN_REJECTED;
        case PlaybackPlanState::Accepted: return ARK_PLAYBACK_PLAN_ACCEPTED;
        case PlaybackPlanState::Applying: return ARK_PLAYBACK_PLAN_APPLYING;
        case PlaybackPlanState::Active: return ARK_PLAYBACK_PLAN_ACTIVE;
        case PlaybackPlanState::Degraded: return ARK_PLAYBACK_PLAN_DEGRADED;
        case PlaybackPlanState::Failed: return ARK_PLAYBACK_PLAN_FAILED;
        case PlaybackPlanState::Cancelled: return ARK_PLAYBACK_PLAN_CANCELLED;
        case PlaybackPlanState::TimedOut: return ARK_PLAYBACK_PLAN_TIMED_OUT;
        case PlaybackPlanState::Unconfirmed: return ARK_PLAYBACK_PLAN_UNCONFIRMED;
        case PlaybackPlanState::HeldFailure: return ARK_PLAYBACK_PLAN_HELD_FAILURE;
        default: return ARK_PLAYBACK_PLAN_NONE;
    }
}

bool decode_field_op(uint8_t raw, PlaybackFieldOp& out) noexcept {
    switch (raw) {
        case ARK_TIMING_FIELD_UNCHANGED: out = PlaybackFieldOp::Unchanged; return true;
        case ARK_TIMING_FIELD_SET: out = PlaybackFieldOp::Set; return true;
        case ARK_TIMING_FIELD_CLEAR: out = PlaybackFieldOp::Clear; return true;
        default: return false;
    }
}

bool decode_action(uint32_t raw, PlaybackAction& out) noexcept {
    switch (raw) {
        case ARK_PLAYBACK_ACTION_APPLY_ONLY: out = PlaybackAction::ApplyOnly; return true;
        case ARK_PLAYBACK_ACTION_SEEK: out = PlaybackAction::Seek; return true;
        case ARK_PLAYBACK_ACTION_PREPARE_SEGMENT: out = PlaybackAction::PrepareSegment; return true;
        case ARK_PLAYBACK_ACTION_RESTART: out = PlaybackAction::Restart; return true;
        default: return false;
    }
}

void fill_plan_receipt(const PlaybackPlanReceipt& src, ArkPlaybackPlanReceipt& dst) noexcept {
    const uint32_t sz = dst.struct_size;
    std::memset(&dst, 0, sizeof(dst));
    dst.struct_size = sz;
    dst.state = map_plan_state(src.state);
    dst.status_code = src.status_code;
    dst.settled_ms = src.settled_ms;
    dst.plan_id = src.plan_id;
    dst.request_id = src.request_id;
    dst.scene_generation = src.scene_generation;
    dst.run_id = src.run_id;
    dst.chart_revision = src.chart_revision;
    dst.source_generation = src.source_generation;
    dst.write_version = src.write_version;
    dst.requested_rate = src.requested_rate;
    dst.applied_rate = src.applied_rate;
    dst.measured_rate = src.measured_rate.value_or(0.0f);
    dst.ok = src.ok ? 1 : 0;
    dst.terminal = src.terminal ? 1 : 0;
    dst.degraded = src.degraded ? 1 : 0;
    dst.rolled_back = src.rolled_back ? 1 : 0;
    dst.held_failure = src.held_failure ? 1 : 0;
    dst.not_saved_latched = src.not_saved_latched ? 1 : 0;
    dst.has_measured_rate = src.measured_rate.has_value() ? 1 : 0;
    copy_fixed_str(dst.error_code, sizeof(dst.error_code), src.error_code);
    copy_fixed_str(dst.diagnostic_code, sizeof(dst.diagnostic_code), src.diagnostic_code);
}

} // namespace

TimingCAbiBridge* TimingCAbiBridge::active_instance() noexcept {
    return core::ServiceInstanceSlot<TimingCAbiBridge>::get();
}

core::OwnerToken TimingCAbiBridge::resolve_caller(const ArkModContext* ctx, int32_t& out_err) const noexcept {
    out_err = ARK_TIMING_OK;
    if (!ctx) {
        out_err = ARK_TIMING_ERR_UNAUTHORIZED;
        return {};
    }
    if (!cfg_.authenticate_context) {
        out_err = ARK_TIMING_ERR_UNAVAILABLE;
        return {};
    }
    auto owner = cfg_.authenticate_context(ctx);
    if (!owner || !owner->active()) {
        out_err = ARK_TIMING_ERR_UNAUTHORIZED;
        return {};
    }
    return owner;
}

bool TimingCAbiBridge::check_main_thread() const noexcept {
    return !cfg_.is_main_thread || cfg_.is_main_thread();
}

TimingCAbiBridge::TimingCAbiBridge(TimingCAbiBridgeConfig cfg) : cfg_(std::move(cfg)) {
    auto fn_get_clock_sample = +[](const ArkModContext* ctx, ArkTimingClockSample* out) -> int32_t {
        auto* self = TimingCAbiBridge::active_instance();
        if (!self || !self->cfg_.timing) return ARK_TIMING_ERR_UNAVAILABLE;
        if (!out || out->struct_size < sizeof(ArkTimingClockSample)) return ARK_TIMING_ERR_INVALID_ARG;
        if (ctx && self->cfg_.authenticate_context) {
            auto caller = self->cfg_.authenticate_context(ctx);
            if (!caller || !caller->active()) return ARK_TIMING_ERR_UNAUTHORIZED;
        }
        const ClockSample obs = self->cfg_.timing->observation();
        const uint32_t sz = out->struct_size;
        std::memset(out, 0, sizeof(*out));
        out->struct_size = sz;
        out->status = map_clock_status(obs.status);
        out->sequence = obs.sequence;
        out->monotonic_ms = obs.monotonic_ms;
        out->drift_ms = obs.drift_ms;
        out->source_generation = obs.source_generation;
        out->run_id = obs.run_id;
        out->chart_ms = obs.chart_ms;
        out->audio_ms = obs.audio_ms;
        out->audio_origin_ms = obs.audio_origin_ms;
        out->correction_ms = obs.correction_ms;
        out->rejected = obs.rejected ? 1 : 0;
        out->valid = (obs.status == ClockStatus::Valid) ? 1 : 0;
        return ARK_TIMING_OK;
    };

    auto fn_get_timeline_status = +[](const ArkModContext* ctx, ArkTimelineStatus* out) -> int32_t {
        auto* self = TimingCAbiBridge::active_instance();
        if (!self || !self->cfg_.timing) return ARK_TIMING_ERR_UNAVAILABLE;
        if (!out || out->struct_size < sizeof(ArkTimelineStatus)) return ARK_TIMING_ERR_INVALID_ARG;
        core::OwnerToken caller;
        if (ctx && self->cfg_.authenticate_context) {
            caller = self->cfg_.authenticate_context(ctx);
            if (!caller || !caller->active()) return ARK_TIMING_ERR_UNAUTHORIZED;
        }
        core::OwnerScope scope(caller);
        const auto snap = self->cfg_.timing->timeline_status();
        const uint32_t sz = out->struct_size;
        std::memset(out, 0, sizeof(*out));
        out->struct_size = sz;
        out->active_plan_state = map_plan_state(snap.active_plan_state);
        out->scene_generation = snap.scene_generation;
        out->run_id = snap.run_id;
        out->chart_revision = snap.chart_revision;
        out->source_generation = snap.source_generation;
        out->write_version = snap.write_version;
        out->active_plan_id = snap.active_plan_id;
        out->control_lease_id = snap.control_lease_id;
        out->clock_rate = snap.clock_rate;
        out->chart_time_ms = snap.chart_time_ms;
        out->range_a_ms = snap.range_a_ms;
        out->range_b_ms = snap.range_b_ms;
        out->active = snap.active ? 1 : 0;
        out->clock_hooked = snap.clock_hooked ? 1 : 0;
        out->scroll_speed_hooked = snap.scroll_speed_hooked ? 1 : 0;
        out->preserve_scroll_speed = snap.preserve_scroll_speed ? 1 : 0;
        out->has_range_a = snap.has_range_a ? 1 : 0;
        out->has_range_b = snap.has_range_b ? 1 : 0;
        out->relaunching = snap.relaunching ? 1 : 0;
        out->restart_pending = snap.restart_pending ? 1 : 0;
        out->held_failure = snap.held_failure ? 1 : 0;
        out->control_busy = snap.control_busy ? 1 : 0;
        out->control_owned_by_caller = snap.control_owned_by_caller ? 1 : 0;
        copy_fixed_str(out->held_failure_reason, sizeof(out->held_failure_reason), snap.held_failure_reason);
        return ARK_TIMING_OK;
    };

    auto fn_get_timing_policy = +[](const ArkModContext* ctx, ArkTimingPolicy* out) -> int32_t {
        auto* self = TimingCAbiBridge::active_instance();
        if (!self || !self->cfg_.timing) return ARK_TIMING_ERR_UNAVAILABLE;
        if (!out || out->struct_size < sizeof(ArkTimingPolicy)) return ARK_TIMING_ERR_INVALID_ARG;
        if (ctx && self->cfg_.authenticate_context) {
            auto caller = self->cfg_.authenticate_context(ctx);
            if (!caller || !caller->active()) return ARK_TIMING_ERR_UNAUTHORIZED;
        }
        const TimingPolicy p = self->cfg_.timing->timing_policy();
        const uint32_t sz = out->struct_size;
        std::memset(out, 0, sizeof(*out));
        out->struct_size = sz;
        out->sample_interval_ms = p.sample_interval_ms;
        out->deadband_ms = p.deadband_ms;
        out->max_step_ms = p.max_step_ms;
        out->hard_sync_ms = p.hard_sync_ms;
        out->reject_drift_ms = p.reject_drift_ms;
        out->scale_device_offset = p.scale_device_offset ? 1 : 0;
        out->smooth_audio_sync = p.smooth_audio_sync ? 1 : 0;
        out->sample_at_unity = p.sample_at_unity ? 1 : 0;
        return ARK_TIMING_OK;
    };

    auto fn_set_timing_policy = +[](const ArkModContext* ctx, const ArkTimingPolicyPatch* patch) -> int32_t {
        auto* self = TimingCAbiBridge::active_instance();
        if (!self || !self->cfg_.timing) return ARK_TIMING_ERR_UNAVAILABLE;
        if (!patch || patch->struct_size < sizeof(ArkTimingPolicyPatch)) return ARK_TIMING_ERR_INVALID_ARG;
        if (!self->check_main_thread()) return ARK_TIMING_ERR_WRONG_THREAD;
        int32_t err = ARK_TIMING_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        if (!owner->permits(ARK_CAP_TIMELINE_CONTROL)) return ARK_TIMING_ERR_PERMISSION_DENIED;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_TIMING_ERR_UNAUTHORIZED;
        if (self->cfg_.timing->sandbox_mode() != ARK_SANDBOX_OFFLINE) return ARK_TIMING_ERR_NOT_OFFLINE;

        TimingPolicy p = self->cfg_.timing->timing_policy();
        if (patch->field_mask & ARK_TIMING_POLICY_MASK_SCALE_DEVICE_OFFSET)
            p.scale_device_offset = (patch->scale_device_offset != 0);
        if (patch->field_mask & ARK_TIMING_POLICY_MASK_SMOOTH_AUDIO_SYNC)
            p.smooth_audio_sync = (patch->smooth_audio_sync != 0);
        if (patch->field_mask & ARK_TIMING_POLICY_MASK_SAMPLE_INTERVAL_MS)
            p.sample_interval_ms = patch->sample_interval_ms;
        if (patch->field_mask & ARK_TIMING_POLICY_MASK_DEADBAND_MS)
            p.deadband_ms = patch->deadband_ms;
        if (patch->field_mask & ARK_TIMING_POLICY_MASK_MAX_STEP_MS)
            p.max_step_ms = patch->max_step_ms;
        if (patch->field_mask & ARK_TIMING_POLICY_MASK_HARD_SYNC_MS)
            p.hard_sync_ms = patch->hard_sync_ms;
        if (patch->field_mask & ARK_TIMING_POLICY_MASK_REJECT_DRIFT_MS)
            p.reject_drift_ms = patch->reject_drift_ms;
        if (patch->field_mask & ARK_TIMING_POLICY_MASK_SAMPLE_AT_UNITY)
            p.sample_at_unity = (patch->sample_at_unity != 0);
        if (!p.valid()) return ARK_TIMING_ERR_INVALID_ARG;
        if (self->cfg_.timing->control_busy(false)) return ARK_TIMING_ERR_CONFLICT;
        return self->cfg_.timing->set_timing_policy(p) ? ARK_TIMING_OK : ARK_TIMING_ERR_FAILED;
    };

    auto fn_acquire_control = +[](const ArkModContext* ctx, uint32_t flags,
                                  ArkTimingControlReceipt* out) -> int32_t {
        auto* self = TimingCAbiBridge::active_instance();
        if (!self || !self->cfg_.timing) return ARK_TIMING_ERR_UNAVAILABLE;
        if (out && out->struct_size < sizeof(ArkTimingControlReceipt)) return ARK_TIMING_ERR_INVALID_ARG;
        if (!self->check_main_thread()) return ARK_TIMING_ERR_WRONG_THREAD;
        int32_t err = ARK_TIMING_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        if (!owner->permits(ARK_CAP_TIMELINE_CONTROL)) return ARK_TIMING_ERR_PERMISSION_DENIED;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_TIMING_ERR_UNAUTHORIZED;
        const auto rec = self->cfg_.timing->acquire_control_lease((flags & ARK_TIMING_CTRL_FLAG_WITH_AUDIO) != 0);
        if (out) {
            const uint32_t sz = out->struct_size;
            std::memset(out, 0, sizeof(*out));
            out->struct_size = sz;
            out->status_code = rec.status_code;
            out->lease_id = rec.lease_id;
            out->scene_generation = rec.scene_generation;
            out->run_id = rec.run_id;
            out->owns_timeline = rec.owns_timeline ? 1 : 0;
            out->owns_audio = rec.owns_audio ? 1 : 0;
        }
        return rec.status_code;
    };

    auto fn_release_control = +[](const ArkModContext* ctx, uint64_t lease_id) -> int32_t {
        auto* self = TimingCAbiBridge::active_instance();
        if (!self || !self->cfg_.timing) return ARK_TIMING_ERR_UNAVAILABLE;
        if (!self->check_main_thread()) return ARK_TIMING_ERR_WRONG_THREAD;
        int32_t err = ARK_TIMING_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_TIMING_ERR_UNAUTHORIZED;
        return self->cfg_.timing->release_control_lease(lease_id) ? ARK_TIMING_OK : ARK_TIMING_ERR_NOT_FOUND;
    };

    auto fn_apply_plan = +[](const ArkModContext* ctx, const ArkPlaybackPlanSpec* cspec,
                             ArkPlaybackPlanReceipt* out) -> int32_t {
        auto* self = TimingCAbiBridge::active_instance();
        if (!self || !self->cfg_.timing) return ARK_TIMING_ERR_UNAVAILABLE;
        if (!cspec || cspec->struct_size < sizeof(ArkPlaybackPlanSpec)) return ARK_TIMING_ERR_INVALID_ARG;
        if (out && out->struct_size < sizeof(ArkPlaybackPlanReceipt)) return ARK_TIMING_ERR_INVALID_ARG;
        if (!self->check_main_thread()) return ARK_TIMING_ERR_WRONG_THREAD;
        int32_t err = ARK_TIMING_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        if (!owner->permits(ARK_CAP_TIMELINE_CONTROL)) return ARK_TIMING_ERR_PERMISSION_DENIED;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_TIMING_ERR_UNAUTHORIZED;

        PlaybackPlanSpec spec{};
        if (!decode_action(cspec->action, spec.action) ||
            !decode_field_op(cspec->rate_op, spec.rate_op) ||
            !decode_field_op(cspec->preserve_scroll_op, spec.preserve_scroll_op) ||
            !decode_field_op(cspec->pitch_preserve_op, spec.pitch_preserve_op) ||
            !decode_field_op(cspec->range_op, spec.range_op)) {
            return ARK_TIMING_ERR_INVALID_ARG;
        }
        spec.timeout_ms = cspec->timeout_ms;
        spec.expected_scene_generation = cspec->expected_scene_generation;
        spec.expected_run_id = cspec->expected_run_id;
        spec.expected_chart_revision = cspec->expected_chart_revision;
        spec.expected_source_generation = cspec->expected_source_generation;
        spec.rate_value = cspec->rate_value;
        spec.preserve_scroll_value = (cspec->preserve_scroll_value != 0);
        spec.pitch_preserve_value = (cspec->pitch_preserve_value != 0);
        spec.range_a_ms = cspec->range_a_ms;
        spec.range_b_ms = cspec->range_b_ms;
        spec.preroll_real_ms = cspec->preroll_real_ms;
        spec.target_ms = cspec->target_ms;
        spec.allow_degrade = (cspec->flags & ARK_PLAYBACK_PLAN_FLAG_ALLOW_DEGRADE) != 0;
        spec.pause_after = (cspec->flags & ARK_PLAYBACK_PLAN_FLAG_PAUSE_AFTER) != 0;
        spec.keep_combo = (cspec->flags & ARK_PLAYBACK_PLAN_FLAG_KEEP_COMBO) != 0;
        spec.suppress_until_start = (cspec->flags & ARK_PLAYBACK_PLAN_FLAG_SUPPRESS_UNTIL_START) != 0;
        spec.freeze_enwiden = (cspec->flags & ARK_PLAYBACK_PLAN_FLAG_FREEZE_ENWIDEN) != 0;
        spec.with_audio = (cspec->flags & ARK_PLAYBACK_PLAN_FLAG_WITH_AUDIO) != 0;

        const auto rec = self->cfg_.timing->apply_playback_plan(spec);
        if (out) fill_plan_receipt(rec, *out);
        return rec.status_code;
    };

    auto fn_get_plan_status = +[](const ArkModContext* ctx, uint64_t plan_id,
                                  ArkPlaybackPlanReceipt* out) -> int32_t {
        auto* self = TimingCAbiBridge::active_instance();
        if (!self || !self->cfg_.timing) return ARK_TIMING_ERR_UNAVAILABLE;
        if (!out || out->struct_size < sizeof(ArkPlaybackPlanReceipt)) return ARK_TIMING_ERR_INVALID_ARG;
        core::OwnerToken caller;
        if (ctx && self->cfg_.authenticate_context) {
            caller = self->cfg_.authenticate_context(ctx);
            if (!caller || !caller->active()) return ARK_TIMING_ERR_UNAUTHORIZED;
        }
        core::OwnerScope scope(caller);
        const auto rec = self->cfg_.timing->playback_plan_status(plan_id);
        if (!rec) return ARK_TIMING_ERR_NOT_FOUND;
        fill_plan_receipt(*rec, *out);
        return ARK_TIMING_OK;
    };

    auto fn_cancel_plan = +[](const ArkModContext* ctx, uint64_t plan_id,
                              ArkPlaybackPlanReceipt* out) -> int32_t {
        auto* self = TimingCAbiBridge::active_instance();
        if (!self || !self->cfg_.timing) return ARK_TIMING_ERR_UNAVAILABLE;
        if (out && out->struct_size < sizeof(ArkPlaybackPlanReceipt)) return ARK_TIMING_ERR_INVALID_ARG;
        if (!self->check_main_thread()) return ARK_TIMING_ERR_WRONG_THREAD;
        int32_t err = ARK_TIMING_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_TIMING_ERR_UNAUTHORIZED;
        const auto rec = self->cfg_.timing->cancel_playback_plan(plan_id);
        if (out) fill_plan_receipt(rec, *out);
        return rec.status_code;
    };

    auto fn_recover = +[](const ArkModContext* ctx, uint32_t flags,
                          ArkPlaybackPlanReceipt* out) -> int32_t {
        auto* self = TimingCAbiBridge::active_instance();
        if (!self || !self->cfg_.timing) return ARK_TIMING_ERR_UNAVAILABLE;
        if (out && out->struct_size < sizeof(ArkPlaybackPlanReceipt)) return ARK_TIMING_ERR_INVALID_ARG;
        if (!self->check_main_thread()) return ARK_TIMING_ERR_WRONG_THREAD;
        int32_t err = ARK_TIMING_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        if (!owner->permits(ARK_CAP_TIMELINE_CONTROL)) return ARK_TIMING_ERR_PERMISSION_DENIED;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_TIMING_ERR_UNAUTHORIZED;
        const auto rec = self->cfg_.timing->recover_playback((flags & ARK_PLAYBACK_RECOVER_FLAG_FORCE_CLEAR) != 0);
        if (out) fill_plan_receipt(rec, *out);
        return rec.status_code;
    };

    auto fn_request_restart = +[](const ArkModContext* ctx, int32_t start_ms,
                                  uint64_t expected_scene_generation, uint32_t timeout_ms,
                                  ArkPlaybackPlanReceipt* out) -> int32_t {
        auto* self = TimingCAbiBridge::active_instance();
        if (!self || !self->cfg_.timing) return ARK_TIMING_ERR_UNAVAILABLE;
        if (out && out->struct_size < sizeof(ArkPlaybackPlanReceipt)) return ARK_TIMING_ERR_INVALID_ARG;
        if (!self->check_main_thread()) return ARK_TIMING_ERR_WRONG_THREAD;
        int32_t err = ARK_TIMING_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        if (!owner->permits(ARK_CAP_TIMELINE_CONTROL)) return ARK_TIMING_ERR_PERMISSION_DENIED;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_TIMING_ERR_UNAUTHORIZED;
        const auto rec = self->cfg_.timing->request_restart(start_ms, expected_scene_generation, timeout_ms);
        if (out) fill_plan_receipt(rec, *out);
        return rec.status_code;
    };

    auto fn_seek = +[](const ArkModContext* ctx, const ArkTimingSeekRequest* creq,
                       ArkTimingSeekReceipt* out) -> int32_t {
        auto* self = TimingCAbiBridge::active_instance();
        if (!self || !self->cfg_.timing) return ARK_TIMING_ERR_UNAVAILABLE;
        if (!creq || creq->struct_size < sizeof(ArkTimingSeekRequest)) return ARK_TIMING_ERR_INVALID_ARG;
        if (out && out->struct_size < sizeof(ArkTimingSeekReceipt)) return ARK_TIMING_ERR_INVALID_ARG;
        if (!self->check_main_thread()) return ARK_TIMING_ERR_WRONG_THREAD;
        int32_t err = ARK_TIMING_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        if (!owner->permits(ARK_CAP_TIMELINE_CONTROL)) return ARK_TIMING_ERR_PERMISSION_DENIED;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_TIMING_ERR_UNAUTHORIZED;
        TimingSeekRequest req{};
        req.target_ms = creq->target_ms;
        req.expected_scene_generation = creq->expected_scene_generation;
        req.expected_chart_revision = creq->expected_chart_revision;
        req.with_audio = (creq->with_audio != 0);
        req.reset_notes = (creq->reset_notes != 0);
        req.reset_score = (creq->reset_score != 0);
        const auto rec = self->cfg_.timing->seek_structured(req);
        if (out) {
            const uint32_t sz = out->struct_size;
            std::memset(out, 0, sizeof(*out));
            out->struct_size = sz;
            out->status_code = rec.status_code;
            out->scene_generation = rec.scene_generation;
            out->run_id = rec.run_id;
            out->chart_revision = rec.chart_revision;
            out->settled_ms = rec.settled_ms;
            out->ok = rec.ok ? 1 : 0;
            out->not_saved_latched = rec.not_saved_latched ? 1 : 0;
            copy_fixed_str(out->error_code, sizeof(out->error_code), rec.error_code);
        }
        return rec.status_code;
    };

    api_ = idl::make_ArkTimingAPI(
        fn_get_clock_sample,
        fn_get_timeline_status,
        fn_get_timing_policy,
        fn_set_timing_policy,
        fn_acquire_control,
        fn_release_control,
        fn_apply_plan,
        fn_get_plan_status,
        fn_cancel_plan,
        fn_recover,
        fn_request_restart,
        fn_seek);
}

TimingCAbiBridge::~TimingCAbiBridge() {
    unexport();
}

bool TimingCAbiBridge::export_to_mod_bus(core::ModBus& bus) {
    if (exported_) return bus_ == &bus;
    bus_ = &bus;
    active_guard_.bind(this);
    exported_ = idl::export_api(bus, api_);
    if (!exported_) {
        active_guard_.reset();
        bus_ = nullptr;
    }
    return exported_;
}

void TimingCAbiBridge::unexport() {
    if (bus_) {
        if (exported_) {
            idl::unexport_api(*bus_, api_);
            exported_ = false;
        }
        bus_ = nullptr;
    }
    active_guard_.reset();
}

} // namespace ark::runtime
