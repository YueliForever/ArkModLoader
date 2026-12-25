#include "gameplay_service/gameplay_timing_service.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

#include "ark_timing_api.h"
#include "audio_service/audio_port.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

namespace {

bool is_terminal_plan_state(PlaybackPlanState s) noexcept {
    switch (s) {
        case PlaybackPlanState::Rejected:
        case PlaybackPlanState::Active:
        case PlaybackPlanState::Degraded:
        case PlaybackPlanState::Failed:
        case PlaybackPlanState::Cancelled:
        case PlaybackPlanState::TimedOut:
        case PlaybackPlanState::Unconfirmed:
        case PlaybackPlanState::HeldFailure:
            return true;
        default:
            return false;
    }
}

} // namespace

void GameplayTimingService::set_fault_hook_for_test(PlaybackFaultHook hook) {
    std::lock_guard lock(mutex_);
    fault_hook_ = std::move(hook);
}

bool GameplayTimingService::check_fault_for_test(PlaybackFaultStage stage) const {
    PlaybackFaultHook hook;
    {
        std::lock_guard lock(mutex_);
        hook = fault_hook_;
    }
    return hook ? hook(stage) : false;
}

uint64_t GameplayTimingService::current_scene_generation() const {
    void* scene = active_scene_.load(std::memory_order_acquire);
    if (!scene || !timing_scene_) return 0;
    return timing_scene_->entered_chart(scene).generation;
}

uint64_t GameplayTimingService::current_chart_revision() const {
    return timing_scene_ ? timing_scene_->active_chart_revision() : 0;
}

void GameplayTimingService::clear_held_failure_if_stale_locked(uint64_t scene_gen, uint64_t run_id) {
    if (!held_failure_) return;
    if ((held_failure_scene_gen_ != 0 && scene_gen != held_failure_scene_gen_) ||
        (held_failure_run_id_ != 0 && run_id != held_failure_run_id_)) {
        held_failure_ = false;
        held_failure_reason_.clear();
        held_failure_scene_gen_ = 0;
        held_failure_run_id_ = 0;
    }
}

void GameplayTimingService::enter_held_failure_locked(uint64_t scene_gen,
                                                      uint64_t run_id,
                                                      std::string reason) {
    held_failure_ = true;
    held_failure_scene_gen_ = scene_gen;
    held_failure_run_id_ = run_id;
    held_failure_reason_ = std::move(reason);
}

void GameplayTimingService::record_plan_locked(PlanRecord rec) {
    const uint64_t pid = rec.receipt.plan_id;
    active_plan_id_ = pid;
    if (rec.awaiting_restart) pending_restart_plan_id_ = pid;
    plan_records_[pid] = std::move(rec);
    plan_records_order_.push_back(pid);
    while (plan_records_order_.size() > kRetainedPlanRecords) {
        // Keep the outstanding restart in the retention queue until it settles.
        const auto evict = std::find_if(plan_records_order_.begin(), plan_records_order_.end(),
            [this](uint64_t id) { return id != pending_restart_plan_id_ && id != active_plan_id_; });
        if (evict == plan_records_order_.end()) break;
        plan_records_.erase(*evict);
        plan_records_order_.erase(evict);
    }
}

void GameplayTimingService::tick_active_plan_timeout() {
    uint64_t pause_gen = 0;
    uint64_t pause_run = 0;
    AsyncRequest timed_out_req;
    {
        std::lock_guard lock(mutex_);
        auto it = plan_records_.find(pending_restart_plan_id_);
        if (it == plan_records_.end()) return;
        auto& rec = it->second;
        if (!rec.awaiting_restart || rec.receipt.terminal || rec.deadline_ms <= 0) return;
        if (monotonic_ms() < rec.deadline_ms) return;
        rec.awaiting_restart = false;
        rec.receipt.state = PlaybackPlanState::TimedOut;
        rec.receipt.status_code = ARK_TIMING_ERR_TIMED_OUT;
        rec.receipt.ok = false;
        rec.receipt.terminal = true;
        rec.receipt.error_code = "restart_timed_out";
        rec.receipt.settled_ms = chart_time_ms_.load(std::memory_order_acquire);
        pending_restart_plan_id_ = 0;
        pause_gen = rec.origin_scene_gen;
        pause_run = rec.origin_run_id;
        timed_out_req = rec.request;
    }
    if (timed_out_req && !timed_out_req.terminal()) {
        // A dispatched restart has committed. Its effect is unknown after the observation deadline.
        (void)timed_out_req.finish(RequestPhase::Unconfirmed, "restart_timed_out");
    }
    if (timing_scene_ && pause_gen != 0) {
        // Safely pause only if still on the exact originating run; never pause a newer run.
        (void)timing_scene_->pause_safe_fallback(pause_gen, pause_run);
    }
}

void GameplayTimingService::on_restart_request_terminal(RequestPhase phase,
                                                        std::string_view error,
                                                        const RestartScene* confirmed_scene) {
    std::lock_guard lock(mutex_);
    auto it = plan_records_.find(pending_restart_plan_id_);
    if (it == plan_records_.end()) return;
    auto& rec = it->second;
    if (!rec.awaiting_restart || rec.receipt.terminal || rec.request.id() != restart_.id()) return;
    pending_restart_plan_id_ = 0;
    rec.awaiting_restart = false;
    rec.receipt.terminal = true;
    rec.receipt.settled_ms = chart_time_ms_.load(std::memory_order_acquire);
    rec.receipt.source_generation = audio_ ? audio_->source_generation() : 0;
    rec.receipt.write_version = write_version_.load(std::memory_order_acquire);
    if (confirmed_scene) {
        rec.receipt.scene_generation = confirmed_scene->generation;
        rec.receipt.run_id = confirmed_scene->run_id;
    } else {
        rec.receipt.scene_generation = current_scene_generation();
        rec.receipt.run_id = run_id_.load(std::memory_order_acquire);
    }
    rec.receipt.chart_revision = current_chart_revision();
    rec.receipt.applied_rate = clock_rate_.load(std::memory_order_acquire);
    if (audio_) {
        const auto rst = audio_->rate_status();
        if (rst.has_applied_rate) rec.receipt.applied_rate = rst.applied_rate;
        rec.receipt.measured_rate = rst.measured_rate;
        if (rst.fallback_active) {
            rec.degraded = true;
            if (rec.receipt.diagnostic_code.empty()) rec.receipt.diagnostic_code = rst.diagnostic_code;
        }
    }
    if (phase == RequestPhase::Succeeded) {
        rec.receipt.ok = true;
        rec.receipt.degraded = rec.degraded;
        rec.receipt.state = rec.degraded ? PlaybackPlanState::Degraded : PlaybackPlanState::Active;
        rec.receipt.status_code = rec.degraded ? ARK_TIMING_DEGRADED : ARK_TIMING_OK;
        rec.receipt.error_code.clear();
    } else if (phase == RequestPhase::Cancelled) {
        rec.receipt.ok = false;
        rec.receipt.state = PlaybackPlanState::Cancelled;
        rec.receipt.status_code = ARK_TIMING_ERR_CANCELLED;
        rec.receipt.error_code = error.empty() ? "cancelled" : std::string(error);
    } else if (phase == RequestPhase::TimedOut) {
        rec.receipt.ok = false;
        rec.receipt.state = PlaybackPlanState::TimedOut;
        rec.receipt.status_code = ARK_TIMING_ERR_TIMED_OUT;
        rec.receipt.error_code = error.empty() ? "timed_out" : std::string(error);
    } else if (phase == RequestPhase::Unconfirmed) {
        rec.receipt.ok = false;
        rec.receipt.state = PlaybackPlanState::Unconfirmed;
        rec.receipt.status_code = ARK_TIMING_ERR_UNCONFIRMED;
        rec.receipt.error_code = error.empty() ? "unconfirmed" : std::string(error);
    } else {
        rec.receipt.ok = false;
        rec.receipt.state = PlaybackPlanState::Failed;
        rec.receipt.status_code = ARK_TIMING_ERR_FAILED;
        rec.receipt.error_code = error.empty() ? "restart_failed" : std::string(error);
    }
    rec.receipt.not_saved_latched = isolator_ && isolator_->should_force_result_not_saved();
}

TimelineStatusSnapshot GameplayTimingService::timeline_status() const {
    const_cast<GameplayTimingService*>(this)->tick_active_plan_timeout();
    TimelineStatusSnapshot snap{};
    snap.active = has_scene();
    snap.clock_hooked = clock_hooked();
    snap.scroll_speed_hooked = scroll_speed_hooked();
    snap.clock_rate = clock_rate();
    snap.preserve_scroll_speed = preserve_scroll_speed();
    snap.chart_time_ms = chart_time_ms();
    snap.range_a_ms = note_hide_before_ms();
    snap.range_b_ms = note_hide_after_ms();
    snap.has_range_a = (snap.range_a_ms != INT32_MIN);
    snap.has_range_b = (snap.range_b_ms != INT32_MAX);
    snap.relaunching = is_relaunching();
    snap.restart_pending = restart_pending();
    snap.scene_generation = current_scene_generation();
    snap.run_id = run_id_.load(std::memory_order_acquire);
    snap.chart_revision = current_chart_revision();
    snap.source_generation = audio_ ? audio_->source_generation() : 0;
    snap.write_version = write_version_.load(std::memory_order_acquire);

    const auto& caller = core::current_owner();
    std::lock_guard lock(mutex_);
    const bool stale_held = held_failure_ &&
        ((held_failure_scene_gen_ != 0 && snap.scene_generation != held_failure_scene_gen_) ||
         (held_failure_run_id_ != 0 && snap.run_id != held_failure_run_id_));
    snap.held_failure = held_failure_ && !stale_held;
    if (snap.held_failure) {
        snap.held_failure_reason = held_failure_reason_;
    }
    snap.control_busy = static_cast<bool>(controller_);
    snap.control_owned_by_caller = controller_ && (controller_ == caller);
    snap.control_lease_id = snap.control_owned_by_caller ? active_lease_id_ : 0;
    snap.active_plan_id = active_plan_id_;
    if (auto it = plan_records_.find(active_plan_id_); it != plan_records_.end()) {
        snap.active_plan_state = it->second.receipt.state;
    }
    return snap;
}

TimingControlReceipt GameplayTimingService::acquire_control_lease(bool with_audio) {
    TimingControlReceipt rec{};
    rec.scene_generation = current_scene_generation();
    rec.run_id = run_id_.load(std::memory_order_acquire);
    if (!is_main_thread_now()) {
        rec.status_code = ARK_TIMING_ERR_WRONG_THREAD;
        return rec;
    }
    const auto owner = core::current_owner();
    if (owner && (!owner->active() || !owner->permits(ARK_CAP_TIMELINE_CONTROL))) {
        rec.status_code = ARK_TIMING_ERR_PERMISSION_DENIED;
        return rec;
    }
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        rec.status_code = ARK_TIMING_ERR_NOT_OFFLINE;
        return rec;
    }
    if (!reserve_control("timing_control_lease", with_audio)) {
        rec.status_code = control_busy(with_audio) ? ARK_TIMING_ERR_CONFLICT : ARK_TIMING_ERR_NOT_OFFLINE;
        return rec;
    }
    std::lock_guard lock(mutex_);
    if (active_lease_id_ == 0) {
        active_lease_id_ = next_lease_id_++;
    }
    rec.ok = true;
    rec.status_code = ARK_TIMING_OK;
    rec.lease_id = active_lease_id_;
    rec.owns_timeline = true;
    rec.owns_audio = owns_song_;
    return rec;
}

bool GameplayTimingService::release_control_lease(uint64_t lease_id) {
    if (!is_main_thread_now()) return false;
    const auto owner = core::current_owner();
    {
        std::lock_guard lock(mutex_);
        if (!controller_) return false;
        if (owner && controller_ != owner) return false;
        if (lease_id != 0 && active_lease_id_ != lease_id) return false;
    }
    reset_controls();
    return true;
}

PlaybackPlanReceipt GameplayTimingService::apply_playback_plan(const PlaybackPlanSpec& spec) {
    tick_active_plan_timeout();

    const uint64_t cur_gen = current_scene_generation();
    const uint64_t cur_run = run_id_.load(std::memory_order_acquire);
    const uint64_t cur_rev = current_chart_revision();
    const uint64_t cur_src = audio_ ? audio_->source_generation() : 0;

    auto make_base_receipt = [&](uint64_t pid) {
        PlaybackPlanReceipt r{};
        r.plan_id = pid;
        r.scene_generation = cur_gen;
        r.run_id = cur_run;
        r.chart_revision = cur_rev;
        r.source_generation = audio_ ? audio_->source_generation() : 0;
        r.write_version = write_version_.load(std::memory_order_acquire);
        r.settled_ms = chart_time_ms_.load(std::memory_order_acquire);
        r.requested_rate = (spec.rate_op == PlaybackFieldOp::Set) ? spec.rate_value
                           : (spec.rate_op == PlaybackFieldOp::Clear ? 1.0f : clock_rate());
        r.not_saved_latched = isolator_ && isolator_->should_force_result_not_saved();
        return r;
    };

    auto finish_reject = [&](int32_t code, std::string err_code, PlaybackPlanState state = PlaybackPlanState::Rejected) {
        uint64_t pid = 0;
        {
            std::lock_guard lock(mutex_);
            pid = next_plan_id_++;
        }
        auto r = make_base_receipt(pid);
        r.state = state;
        r.status_code = code;
        r.ok = false;
        r.terminal = true;
        r.held_failure = (state == PlaybackPlanState::HeldFailure);
        r.error_code = std::move(err_code);
        return r;
    };

    // -------------------------------------------------------------------------
    // Phase 1: Check and prepare (pure validation, ZERO state side effects!)
    // -------------------------------------------------------------------------
    if (!is_main_thread_now()) {
        return finish_reject(ARK_TIMING_ERR_WRONG_THREAD, "wrong_thread");
    }

    const auto owner = core::current_owner();
    if (owner && !owner->active()) {
        return finish_reject(ARK_TIMING_ERR_UNAUTHORIZED, "unauthorized");
    }
    if (owner && !owner->permits(ARK_CAP_TIMELINE_CONTROL)) {
        return finish_reject(ARK_TIMING_ERR_PERMISSION_DENIED, "permission_denied");
    }

    bool is_held = false;
    {
        std::lock_guard lock(mutex_);
        clear_held_failure_if_stale_locked(cur_gen, cur_run);
        is_held = held_failure_;
    }
    if (is_held) {
        return finish_reject(ARK_TIMING_ERR_HELD_FAILURE, "held_failure_active", PlaybackPlanState::HeldFailure);
    }

    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        return finish_reject(ARK_TIMING_ERR_NOT_OFFLINE, "not_offline");
    }
    if (clock_hooked() && (!isolator_ || !isolator_->result_isolation_ready(isolator_->runtime_status()))) {
        return finish_reject(ARK_TIMING_ERR_NOT_OFFLINE, "isolation_not_ready");
    }

    // Validate all numeric bounds strictly before acquiring anything.
    if (spec.rate_op == PlaybackFieldOp::Set) {
        if (!std::isfinite(spec.rate_value) ||
            spec.rate_value < kMinClockRate || spec.rate_value > kMaxClockRate) {
            return finish_reject(ARK_TIMING_ERR_INVALID_ARG, "invalid_rate");
        }
    }
    if (spec.preroll_real_ms < 0 || spec.preroll_real_ms > 15000) {
        return finish_reject(ARK_TIMING_ERR_INVALID_ARG, "invalid_preroll");
    }
    if (spec.timeout_ms > 60000u) {
        return finish_reject(ARK_TIMING_ERR_INVALID_ARG, "invalid_timeout");
    }
    if (spec.range_op == PlaybackFieldOp::Set) {
        const int32_t a = spec.range_a_ms;
        const int32_t b = spec.range_b_ms;
        if (a != INT32_MIN && a < 0) {
            return finish_reject(ARK_TIMING_ERR_INVALID_ARG, "invalid_range_a");
        }
        if (b != INT32_MAX && b <= 0) {
            return finish_reject(ARK_TIMING_ERR_INVALID_ARG, "invalid_range_b");
        }
        if (a != INT32_MIN && b != INT32_MAX && a >= b) {
            return finish_reject(ARK_TIMING_ERR_INVALID_ARG, "invalid_ab_range");
        }
        if (timing_scene_) {
            const int32_t dur = timing_scene_->active_chart_duration_ms();
            if (dur > 0 && a != INT32_MIN && a > dur) {
                return finish_reject(ARK_TIMING_ERR_INVALID_ARG, "range_exceeds_duration");
            }
        }
    }
    if (spec.action == PlaybackAction::Seek && spec.target_ms < -15000) {
        return finish_reject(ARK_TIMING_ERR_INVALID_ARG, "invalid_target_ms");
    }
    if (spec.action == PlaybackAction::PrepareSegment) {
        const int32_t seg_start = (spec.range_op == PlaybackFieldOp::Set && spec.range_a_ms != INT32_MIN)
                                      ? spec.range_a_ms
                                      : spec.target_ms;
        if (seg_start < 0) {
            return finish_reject(ARK_TIMING_ERR_INVALID_ARG, "invalid_segment_start");
        }
        if (spec.range_op == PlaybackFieldOp::Set && spec.range_b_ms != INT32_MAX &&
            spec.range_b_ms <= seg_start) {
            return finish_reject(ARK_TIMING_ERR_INVALID_ARG, "invalid_ab_range");
        }
    }

    // Generation / revision checks.
    if (spec.expected_scene_generation != 0 && cur_gen != spec.expected_scene_generation) {
        return finish_reject(ARK_TIMING_ERR_STALE_GENERATION, "stale_scene_generation");
    }
    if (spec.expected_run_id != 0 && cur_run != spec.expected_run_id) {
        return finish_reject(ARK_TIMING_ERR_STALE_GENERATION, "stale_run_id");
    }
    if (spec.expected_chart_revision != 0 && cur_rev != spec.expected_chart_revision) {
        return finish_reject(ARK_TIMING_ERR_STALE_GENERATION, "stale_chart_revision");
    }
    if (spec.expected_source_generation != 0 && cur_src != spec.expected_source_generation) {
        return finish_reject(ARK_TIMING_ERR_STALE_GENERATION, "stale_source_generation");
    }

    if (isolator_ && isolator_->is_playfield_controlled()) {
        return finish_reject(ARK_TIMING_ERR_CONFLICT, "playfield_controlled");
    }

    const bool touches_scene_action = (spec.action != PlaybackAction::ApplyOnly);
    if (touches_scene_action && has_scene() && timing_scene_ && !timing_scene_->scene_supports_practice()) {
        const std::string deny = timing_scene_->scene_deny_code();
        return finish_reject(ARK_TIMING_ERR_NOT_ELIGIBLE, deny.empty() ? "not_eligible" : deny);
    }
    if (spec.action == PlaybackAction::Restart) {
        if (restart_pending()) {
            return finish_reject(ARK_TIMING_ERR_CONFLICT, "restart_already_pending");
        }
        if (!has_scene() || !relaunch_) {
            return finish_reject(ARK_TIMING_ERR_UNAVAILABLE, "restart_unavailable");
        }
    }

    const bool needs_audio = (spec.rate_op != PlaybackFieldOp::Unchanged) ||
                             (spec.pitch_preserve_op != PlaybackFieldOp::Unchanged) ||
                             (spec.action == PlaybackAction::Restart) ||
                             (spec.action == PlaybackAction::PrepareSegment) ||
                             (spec.action == PlaybackAction::Seek && spec.with_audio);

    if (control_busy(needs_audio)) {
        return finish_reject(ARK_TIMING_ERR_CONFLICT, "control_busy");
    }

    // -------------------------------------------------------------------------
    // Phase 2: Acquire control in fixed order (timeline -> gameplay_audio) + pre-write protection
    // -------------------------------------------------------------------------
    if (check_fault_for_test(PlaybackFaultStage::ControlAcquire)) {
        return finish_reject(ARK_TIMING_ERR_CONFLICT, "control_acquire_failed", PlaybackPlanState::Failed);
    }

    bool had_timeline = false;
    bool had_audio = false;
    {
        std::lock_guard lock(mutex_);
        had_timeline = (controller_ && controller_ == owner);
        had_audio = had_timeline && owns_song_;
    }

    if (!reserve_control("playback_plan", needs_audio)) {
        return finish_reject(control_busy(needs_audio) ? ARK_TIMING_ERR_CONFLICT : ARK_TIMING_ERR_NOT_OFFLINE,
                             control_busy(needs_audio) ? "control_busy" : "isolation_protect_failed");
    }

    uint64_t plan_id = 0;
    {
        std::lock_guard lock(mutex_);
        plan_id = next_plan_id_++;
    }

    // Snapshot pre-write state BEFORE any mutation!
    const float prior_rate = clock_rate_.load(std::memory_order_acquire);
    const bool prior_scroll = preserve_scroll_speed_.load(std::memory_order_acquire);
    const int32_t prior_a = note_hide_before_ms_.load(std::memory_order_acquire);
    const int32_t prior_b = note_hide_after_ms_.load(std::memory_order_acquire);
    const AudioRateStatus prior_audio_st = audio_ ? audio_->rate_status() : AudioRateStatus{};
    const float prior_audio_rate = prior_audio_st.requested_rate;
    const bool prior_pitch = audio_ ? audio_->is_pitch_preserve() : false;
    const bool prior_audio_applied = prior_audio_st.has_applied_rate;

    bool wrote_logic = false;
    bool wrote_audio = false;
    uint64_t my_logic_version = 0;
    uint64_t my_audio_version = 0;
    uint64_t written_audio_source_gen = 0;
    bool degraded = false;
    std::string diag_code;

    auto release_newly_acquired_control = [&]() {
        core::OwnerToken song_to_release;
        {
            std::lock_guard lock(mutex_);
            if (!had_timeline && owner && controller_ == owner) {
                if (owns_song_) {
                    song_to_release = controller_;
                    owns_song_ = false;
                }
                active_lease_id_ = 0;
                controller_.reset();
            } else if (!had_audio && owns_song_ && owner && controller_ == owner) {
                song_to_release = controller_;
                owns_song_ = false;
            }
        }
        if (song_to_release && audio_) {
            audio_->release_song(song_to_release);
        }
    };

    auto compensate_and_fail = [&](std::string err_code, int32_t status_code, std::string diag) -> PlaybackPlanReceipt {
        bool all_restored = true;
        bool need_held_failure = false;
        std::string held_reason;

        // 1. Reverse compensate Audio (only if we wrote audio, and still matching owner/gen/version)
        if (wrote_audio && audio_) {
            if (check_fault_for_test(PlaybackFaultStage::ChannelRebuildMidWrite)) {
                audio_->forget_song();
            }
            const uint64_t now_gen = current_scene_generation();
            const uint64_t now_run = run_id_.load(std::memory_order_acquire);
            if (now_gen != cur_gen || now_run != cur_run) {
                // Target run has already changed — NEVER touch the newer run!
                all_restored = false;
                err_code = "generation_changed_during_rollback";
            } else {
                const bool inject_restore_fail = check_fault_for_test(PlaybackFaultStage::CompensationRestore);
                const bool inject_unreadable = check_fault_for_test(PlaybackFaultStage::ReadbackUnreadable);
                if (inject_restore_fail ||
                    audio_->source_generation() != written_audio_source_gen ||
                    audio_->rate_write_version() != my_audio_version ||
                    !audio_->restore_song_rate_if_matching(owner,
                                                           written_audio_source_gen,
                                                           my_audio_version,
                                                           prior_audio_rate,
                                                           prior_pitch,
                                                           prior_audio_applied)) {
                    all_restored = false;
                    need_held_failure = true;
                    held_reason = "audio_compensation_failed";
                } else if (inject_unreadable) {
                    all_restored = false;
                    need_held_failure = true;
                    held_reason = "audio_readback_unreadable";
                } else {
                    const auto verify = audio_->rate_status();
                    if (std::fabs(verify.requested_rate - prior_audio_rate) > 1e-3f ||
                        verify.pitch_preserve != prior_pitch) {
                        all_restored = false;
                        need_held_failure = true;
                        held_reason = "audio_readback_mismatch";
                    }
                }
            }
        }

        // 2. Reverse compensate Logic Timeline (only if we wrote logic, and still matching owner/gen/version)
        if (wrote_logic) {
            if (check_fault_for_test(PlaybackFaultStage::ExternalInterferenceSameValue)) {
                // Simulate an external writer bumping version even with identical values:
                // value equality MUST NOT bypass version check!
                write_version_.fetch_add(1, std::memory_order_acq_rel);
            }
            const uint64_t now_gen = current_scene_generation();
            const uint64_t now_run = run_id_.load(std::memory_order_acquire);
            if (now_gen != cur_gen || now_run != cur_run) {
                all_restored = false;
                if (err_code.empty()) err_code = "generation_changed_during_rollback";
            } else {
                const bool inject_restore_fail = check_fault_for_test(PlaybackFaultStage::CompensationRestore);
                const bool inject_unreadable = check_fault_for_test(PlaybackFaultStage::ReadbackUnreadable);
                std::lock_guard lock(mutex_);
                const bool version_matches = (write_version_.load(std::memory_order_acquire) == my_logic_version);
                const bool owner_matches = (!owner || controller_ == owner);
                if (inject_restore_fail || !version_matches || !owner_matches) {
                    all_restored = false;
                    need_held_failure = true;
                    if (held_reason.empty()) {
                        held_reason = !version_matches ? "logic_version_conflict" : "logic_compensation_failed";
                    }
                } else {
                    if (clock_rate_.exchange(prior_rate, std::memory_order_acq_rel) != prior_rate) {
                        reset_clock_history(false);
                    }
                    preserve_scroll_speed_.store(prior_scroll, std::memory_order_release);
                    note_hide_before_ms_.store(prior_a, std::memory_order_release);
                    note_hide_after_ms_.store(prior_b, std::memory_order_release);
                    write_version_.fetch_add(1, std::memory_order_acq_rel);
                    if (inject_unreadable) {
                        all_restored = false;
                        need_held_failure = true;
                        if (held_reason.empty()) held_reason = "logic_readback_unreadable";
                    }
                }
            }
        }

        if (need_held_failure) {
            {
                std::lock_guard lock(mutex_);
                enter_held_failure_locked(cur_gen, cur_run, held_reason);
            }
            if (timing_scene_) {
                // Pause ONLY if the current run still matches (cur_gen, cur_run); never pause a newer run!
                (void)timing_scene_->pause_safe_fallback(cur_gen, cur_run);
            }
        } else {
            release_newly_acquired_control();
        }

        PlaybackPlanReceipt r = make_base_receipt(plan_id);
        r.state = need_held_failure ? PlaybackPlanState::HeldFailure : PlaybackPlanState::Failed;
        r.status_code = need_held_failure ? ARK_TIMING_ERR_HELD_FAILURE : status_code;
        r.ok = false;
        r.terminal = true;
        r.degraded = false;
        r.rolled_back = (wrote_logic || wrote_audio) && all_restored && !need_held_failure;
        r.held_failure = need_held_failure;
        r.error_code = need_held_failure ? held_reason : std::move(err_code);
        r.diagnostic_code = std::move(diag);
        r.not_saved_latched = isolator_ && isolator_->should_force_result_not_saved();
        r.applied_rate = clock_rate();
        if (audio_) {
            const auto rst = audio_->rate_status();
            if (rst.has_applied_rate) r.applied_rate = rst.applied_rate;
            r.measured_rate = rst.measured_rate;
        }
        {
            std::lock_guard lock(mutex_);
            record_plan_locked(PlanRecord{r, {}, owner, 0, false, cur_gen, cur_run, false});
        }
        return r;
    };

    // -------------------------------------------------------------------------
    // Phase 3: Single commit (Logic Timeline -> Audio -> Scene Action)
    // -------------------------------------------------------------------------
    const float new_rate = (spec.rate_op == PlaybackFieldOp::Set) ? spec.rate_value
                           : (spec.rate_op == PlaybackFieldOp::Clear ? 1.0f : prior_rate);
    const bool new_scroll = (spec.preserve_scroll_op == PlaybackFieldOp::Set) ? spec.preserve_scroll_value
                            : (spec.preserve_scroll_op == PlaybackFieldOp::Clear ? false : prior_scroll);
    const bool preparing_segment = spec.action == PlaybackAction::PrepareSegment;
    const int32_t segment_start = spec.range_op == PlaybackFieldOp::Set && spec.range_a_ms != INT32_MIN
                                      ? spec.range_a_ms : spec.target_ms;
    const int32_t new_a = preparing_segment ? (spec.suppress_until_start ? segment_start : INT32_MIN)
                          : (spec.range_op == PlaybackFieldOp::Set) ? spec.range_a_ms
                          : (spec.range_op == PlaybackFieldOp::Clear ? INT32_MIN : prior_a);
    const int32_t new_b = (spec.range_op == PlaybackFieldOp::Set) ? spec.range_b_ms
                          : (spec.range_op == PlaybackFieldOp::Clear ? INT32_MAX : prior_b);

    // Final invariant check after merging unchanged fields with newly requested range fields.
    if (new_a != INT32_MIN && new_b != INT32_MAX && new_a >= new_b) {
        release_newly_acquired_control();
        return finish_reject(ARK_TIMING_ERR_INVALID_ARG, "invalid_ab_range");
    }

    const bool any_logic_op = preparing_segment || (spec.rate_op != PlaybackFieldOp::Unchanged) ||
                              (spec.preserve_scroll_op != PlaybackFieldOp::Unchanged) ||
                              (spec.range_op != PlaybackFieldOp::Unchanged);
    if (any_logic_op) {
        if (check_fault_for_test(PlaybackFaultStage::LogicWrite)) {
            return compensate_and_fail("logic_write_failed", ARK_TIMING_ERR_FAILED, "");
        }
        {
            std::lock_guard lock(mutex_);
            if (clock_rate_.exchange(new_rate, std::memory_order_acq_rel) != new_rate) {
                reset_clock_history(false);
            }
            preserve_scroll_speed_.store(new_scroll, std::memory_order_release);
            note_hide_before_ms_.store(new_a, std::memory_order_release);
            note_hide_after_ms_.store(new_b, std::memory_order_release);
            my_logic_version = write_version_.fetch_add(1, std::memory_order_acq_rel) + 1;
            wrote_logic = true;
        }
    }

    const bool any_audio_op = (spec.rate_op != PlaybackFieldOp::Unchanged) ||
                              (spec.pitch_preserve_op != PlaybackFieldOp::Unchanged);
    if (any_audio_op && audio_) {
        const bool target_pitch = (spec.pitch_preserve_op == PlaybackFieldOp::Set) ? spec.pitch_preserve_value
                                  : (spec.pitch_preserve_op == PlaybackFieldOp::Clear ? false : prior_pitch);
        const auto pre_status = audio_->audio_status();
        const bool sync_now = pre_status.channel_resolved || pre_status.interrupted;

        if (check_fault_for_test(PlaybackFaultStage::AudioWrite)) {
            // Simulate backend partially writing rate before returning failure!
            (void)audio_->apply_song_rate_and_pitch(new_rate, target_pitch, true, false, nullptr);
            wrote_audio = true;
            my_audio_version = audio_->rate_write_version();
            written_audio_source_gen = audio_->source_generation();
            return compensate_and_fail("audio_write_failed", ARK_TIMING_ERR_FAILED, "injected_audio_write_fault");
        }

        AudioRateStatus rst{};
        const bool audio_ok = audio_->apply_song_rate_and_pitch(
            new_rate, target_pitch, spec.allow_degrade, sync_now, &rst);
        wrote_audio = true;
        my_audio_version = audio_->rate_write_version();
        written_audio_source_gen = audio_->source_generation();

        if (!audio_ok) {
            if (rst.fallback_active && spec.allow_degrade && rst.applied_rate > 0.0f) {
                // Caller explicitly permitted graceful fallback (e.g. 2.50x -> 2.00x).
                std::lock_guard lock(mutex_);
                clock_rate_.store(rst.applied_rate, std::memory_order_release);
                my_logic_version = write_version_.fetch_add(1, std::memory_order_acq_rel) + 1;
                wrote_logic = true;
                degraded = true;
                diag_code = rst.diagnostic_code;
            } else {
                const std::string err = rst.interrupted
                                            ? "audio_interrupted"
                                            : (!rst.diagnostic_code.empty() ? rst.diagnostic_code : "audio_apply_failed");
                return compensate_and_fail(err, ARK_TIMING_ERR_FAILED, rst.diagnostic_code);
            }
        } else if (rst.fallback_active) {
            if (rst.has_applied_rate && rst.applied_rate > 0.0f &&
                std::fabs(clock_rate() - rst.applied_rate) > 1e-4f) {
                std::lock_guard lock(mutex_);
                clock_rate_.store(rst.applied_rate, std::memory_order_release);
                reset_clock_history(false);
                my_logic_version = write_version_.fetch_add(1, std::memory_order_acq_rel) + 1;
                wrote_logic = true;
            }
            degraded = true;
            diag_code = rst.diagnostic_code;
        }
        {
            std::lock_guard lock(mutex_);
            timing_wrote_audio_rate_ = true;
            last_timing_audio_source_gen_ = written_audio_source_gen;
            last_timing_audio_write_version_ = my_audio_version;
        }
    }

    // -------------------------------------------------------------------------
    // Phase 4: Action execution & confirmation
    // -------------------------------------------------------------------------
    if (spec.action == PlaybackAction::ApplyOnly) {
        if (check_fault_for_test(PlaybackFaultStage::RenderConfirm)) {
            return compensate_and_fail("render_confirm_failed", ARK_TIMING_ERR_FAILED, diag_code);
        }
        PlaybackPlanReceipt r = make_base_receipt(plan_id);
        r.state = degraded ? PlaybackPlanState::Degraded : PlaybackPlanState::Active;
        r.status_code = degraded ? ARK_TIMING_DEGRADED : ARK_TIMING_OK;
        r.ok = true;
        r.terminal = true;
        r.degraded = degraded;
        r.diagnostic_code = diag_code;
        r.applied_rate = clock_rate();
        if (audio_) {
            const auto rst = audio_->rate_status();
            if (rst.has_applied_rate) r.applied_rate = rst.applied_rate;
            r.measured_rate = rst.measured_rate;
            r.source_generation = rst.source_generation;
        }
        {
            std::lock_guard lock(mutex_);
            record_plan_locked(PlanRecord{r, {}, owner, 0, false, cur_gen, cur_run, degraded});
        }
        return r;
    }

    if (spec.action == PlaybackAction::Seek) {
        if (check_fault_for_test(PlaybackFaultStage::RenderConfirm)) {
            return compensate_and_fail("seek_confirm_failed", ARK_TIMING_ERR_FAILED, diag_code);
        }
        bool ok = false;
        if (timing_scene_ && spec.with_audio) {
            ok = timing_scene_->seek_scene(spec.target_ms, true, !spec.keep_combo);
        } else {
            ok = seek_to(spec.target_ms, spec.with_audio);
        }
        if (!ok) {
            return compensate_and_fail("seek_failed", ARK_TIMING_ERR_FAILED, diag_code);
        }
        PlaybackPlanReceipt r = make_base_receipt(plan_id);
        r.state = degraded ? PlaybackPlanState::Degraded : PlaybackPlanState::Active;
        r.status_code = degraded ? ARK_TIMING_DEGRADED : ARK_TIMING_OK;
        r.ok = true;
        r.terminal = true;
        r.degraded = degraded;
        r.diagnostic_code = diag_code;
        r.settled_ms = chart_time_ms_.load(std::memory_order_acquire);
        r.applied_rate = clock_rate();
        if (audio_) {
            const auto rst = audio_->rate_status();
            if (rst.has_applied_rate) r.applied_rate = rst.applied_rate;
            r.measured_rate = rst.measured_rate;
            r.source_generation = rst.source_generation;
        }
        {
            std::lock_guard lock(mutex_);
            record_plan_locked(PlanRecord{r, {}, owner, 0, false, cur_gen, cur_run, degraded});
        }
        return r;
    }

    if (spec.action == PlaybackAction::PrepareSegment) {
        if (check_fault_for_test(PlaybackFaultStage::RenderConfirm)) {
            return compensate_and_fail("prepare_segment_confirm_failed", ARK_TIMING_ERR_FAILED, diag_code);
        }
        const std::optional<int32_t> strict_end =
            (new_b != INT32_MAX) ? std::optional<int32_t>(new_b) : std::nullopt;
        if (!timing_scene_ ||
            !timing_scene_->prepare_segment_scene(segment_start,
                                                  spec.preroll_real_ms,
                                                  spec.freeze_enwiden,
                                                  spec.suppress_until_start,
                                                  spec.pause_after,
                                                  spec.keep_combo,
                                                  strict_end)) {
            return compensate_and_fail("prepare_segment_failed", ARK_TIMING_ERR_FAILED, diag_code);
        }
        PlaybackPlanReceipt r = make_base_receipt(plan_id);
        r.state = degraded ? PlaybackPlanState::Degraded : PlaybackPlanState::Active;
        r.status_code = degraded ? ARK_TIMING_DEGRADED : ARK_TIMING_OK;
        r.ok = true;
        r.terminal = true;
        r.degraded = degraded;
        r.diagnostic_code = diag_code;
        r.settled_ms = chart_time_ms_.load(std::memory_order_acquire);
        r.applied_rate = clock_rate();
        if (audio_) {
            const auto rst = audio_->rate_status();
            if (rst.has_applied_rate) r.applied_rate = rst.applied_rate;
            r.measured_rate = rst.measured_rate;
            r.source_generation = rst.source_generation;
        }
        {
            std::lock_guard lock(mutex_);
            record_plan_locked(PlanRecord{r, {}, owner, 0, false, cur_gen, cur_run, degraded});
        }
        return r;
    }

    // PlaybackAction::Restart (asynchronous confirmation via next generation + valid clock + audio evidence)
    if (check_fault_for_test(PlaybackFaultStage::RestartDispatch) || !restart_at(spec.target_ms)) {
        return compensate_and_fail("restart_dispatch_failed", ARK_TIMING_ERR_FAILED, diag_code);
    }

    PlaybackPlanReceipt r = make_base_receipt(plan_id);
    r.request_id = restart_.id();
    r.state = PlaybackPlanState::Accepted;
    r.status_code = ARK_TIMING_PENDING;
    r.ok = true;
    r.terminal = false;
    r.degraded = degraded;
    r.diagnostic_code = diag_code;
    r.applied_rate = clock_rate();
    if (audio_) {
        const auto rst = audio_->rate_status();
        if (rst.has_applied_rate) r.applied_rate = rst.applied_rate;
        r.measured_rate = rst.measured_rate;
        r.source_generation = rst.source_generation;
    }
    const int64_t deadline = monotonic_ms() + static_cast<int64_t>(spec.timeout_ms ? spec.timeout_ms : 5000u);
    {
        std::lock_guard lock(mutex_);
        record_plan_locked(PlanRecord{r, restart_, owner, deadline, true, cur_gen, cur_run, degraded});
    }
    return r;
}

std::optional<PlaybackPlanReceipt> GameplayTimingService::playback_plan_status(uint64_t plan_id) const {
    const_cast<GameplayTimingService*>(this)->tick_active_plan_timeout();
    std::lock_guard lock(mutex_);
    const uint64_t id = (plan_id != 0) ? plan_id : active_plan_id_;
    if (id == 0) return std::nullopt;
    auto it = plan_records_.find(id);
    if (it == plan_records_.end()) return std::nullopt;
    const auto caller = core::current_owner();
    if (caller && it->second.owner && it->second.owner != caller) return std::nullopt;
    return it->second.receipt;
}

PlaybackPlanReceipt GameplayTimingService::cancel_playback_plan(uint64_t plan_id) {
    tick_active_plan_timeout();
    PlaybackPlanReceipt out{};
    if (!is_main_thread_now()) {
        out.state = PlaybackPlanState::Rejected;
        out.status_code = ARK_TIMING_ERR_WRONG_THREAD;
        out.terminal = true;
        out.error_code = "wrong_thread";
        return out;
    }
    const auto caller = core::current_owner();
    AsyncRequest to_finish;
    {
        std::lock_guard lock(mutex_);
        const uint64_t id = (plan_id != 0) ? plan_id : active_plan_id_;
        auto it = plan_records_.find(id);
        if (it == plan_records_.end()) {
            out.state = PlaybackPlanState::None;
            out.status_code = ARK_TIMING_ERR_NOT_FOUND;
            out.terminal = true;
            out.error_code = "not_found";
            return out;
        }
        auto& rec = it->second;
        if (caller && rec.owner && rec.owner != caller) {
            out.state = PlaybackPlanState::Rejected;
            out.status_code = ARK_TIMING_ERR_CONFLICT;
            out.terminal = true;
            out.error_code = "not_owner";
            return out;
        }
        if (rec.receipt.terminal || is_terminal_plan_state(rec.receipt.state)) {
            // Single terminal state: late cancel returns the existing terminal receipt without overwriting it!
            return rec.receipt;
        }
        if (pending_restart_plan_id_ == id) pending_restart_plan_id_ = 0;
        rec.awaiting_restart = false;
        rec.receipt.state = PlaybackPlanState::Cancelled;
        rec.receipt.status_code = ARK_TIMING_ERR_CANCELLED;
        rec.receipt.ok = false;
        rec.receipt.terminal = true;
        rec.receipt.error_code = "cancelled";
        to_finish = rec.request;
        out = rec.receipt;
    }
    if (to_finish && !to_finish.terminal()) {
        if (to_finish.cancel() != RequestCancel::Cancelled) {
            (void)to_finish.finish(RequestPhase::Unconfirmed, "restart_observation_cancelled");
        }
    }
    return out;
}

PlaybackPlanReceipt GameplayTimingService::recover_playback(bool force_clear) {
    PlaybackPlanReceipt out{};
    out.scene_generation = current_scene_generation();
    out.run_id = run_id_.load(std::memory_order_acquire);
    out.chart_revision = current_chart_revision();
    out.source_generation = audio_ ? audio_->source_generation() : 0;
    out.write_version = write_version_.load(std::memory_order_acquire);
    out.settled_ms = chart_time_ms_.load(std::memory_order_acquire);
    out.not_saved_latched = isolator_ && isolator_->should_force_result_not_saved();

    if (!is_main_thread_now()) {
        out.state = PlaybackPlanState::Rejected;
        out.status_code = ARK_TIMING_ERR_WRONG_THREAD;
        out.terminal = true;
        out.error_code = "wrong_thread";
        return out;
    }
    const auto owner = core::current_owner();
    if (owner && (!owner->active() || !owner->permits(ARK_CAP_TIMELINE_CONTROL))) {
        out.state = PlaybackPlanState::Rejected;
        out.status_code = ARK_TIMING_ERR_PERMISSION_DENIED;
        out.terminal = true;
        out.error_code = "permission_denied";
        return out;
    }

    {
        std::lock_guard lock(mutex_);
        const bool another_owner_active = (controller_ && owner && controller_ != owner);
        if (another_owner_active) {
            out.state = PlaybackPlanState::Rejected;
            out.status_code = ARK_TIMING_ERR_CONFLICT;
            out.terminal = true;
            out.error_code = "control_busy";
            return out;
        }
        held_failure_ = false;
        held_failure_reason_.clear();
        held_failure_scene_gen_ = 0;
        held_failure_run_id_ = 0;
    }

    if (force_clear) {
        reset_controls();
        if (audio_ && !audio_->song_busy(owner)) {
            audio_->set_pitch_preserve(false);
            audio_->set_desired_song_rate(1.0f);
        }
    }

    out.state = PlaybackPlanState::Active;
    out.status_code = ARK_TIMING_OK;
    out.ok = true;
    out.terminal = true;
    out.held_failure = false;
    out.write_version = write_version_.load(std::memory_order_acquire);
    out.source_generation = audio_ ? audio_->source_generation() : 0;
    out.applied_rate = clock_rate();
    if (audio_) {
        const auto rst = audio_->rate_status();
        out.requested_rate = rst.requested_rate;
        if (rst.has_applied_rate) out.applied_rate = rst.applied_rate;
        out.measured_rate = rst.measured_rate;
    }
    return out;
}

PlaybackPlanReceipt GameplayTimingService::request_restart(int32_t start_ms,
                                                           uint64_t expected_scene_generation,
                                                           uint32_t timeout_ms) {
    PlaybackPlanSpec spec{};
    spec.action = PlaybackAction::Restart;
    spec.target_ms = start_ms;
    spec.expected_scene_generation = expected_scene_generation;
    spec.timeout_ms = timeout_ms ? timeout_ms : 5000u;
    return apply_playback_plan(spec);
}

TimingSeekReceipt GameplayTimingService::seek_structured(const TimingSeekRequest& req) {
    TimingSeekReceipt out{};
    out.scene_generation = current_scene_generation();
    out.run_id = run_id_.load(std::memory_order_acquire);
    out.chart_revision = current_chart_revision();
    out.settled_ms = chart_time_ms_.load(std::memory_order_acquire);
    out.not_saved_latched = isolator_ && isolator_->should_force_result_not_saved();

    if (!is_main_thread_now()) {
        out.status_code = ARK_TIMING_ERR_WRONG_THREAD;
        out.error_code = "wrong_thread";
        return out;
    }
    const auto owner = core::current_owner();
    if (owner && (!owner->active() || !owner->permits(ARK_CAP_TIMELINE_CONTROL))) {
        out.status_code = ARK_TIMING_ERR_PERMISSION_DENIED;
        out.error_code = "permission_denied";
        return out;
    }
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        out.status_code = ARK_TIMING_ERR_NOT_OFFLINE;
        out.error_code = "not_offline";
        return out;
    }
    if (req.target_ms < -15000) {
        out.status_code = ARK_TIMING_ERR_INVALID_ARG;
        out.error_code = "invalid_target_ms";
        return out;
    }
    if (req.expected_scene_generation != 0 && out.scene_generation != req.expected_scene_generation) {
        out.status_code = ARK_TIMING_ERR_STALE_GENERATION;
        out.error_code = "stale_scene_generation";
        return out;
    }
    if (req.expected_chart_revision != 0 && out.chart_revision != req.expected_chart_revision) {
        out.status_code = ARK_TIMING_ERR_STALE_GENERATION;
        out.error_code = "stale_chart_revision";
        return out;
    }
    if (control_busy(req.with_audio)) {
        out.status_code = ARK_TIMING_ERR_CONFLICT;
        out.error_code = "control_busy";
        return out;
    }

    bool ok = false;
    if (timing_scene_ && (req.reset_notes || req.reset_score)) {
        ok = timing_scene_->seek_scene(req.target_ms, req.reset_notes, req.reset_score);
    } else {
        ok = seek_to(req.target_ms, req.with_audio);
    }
    out.ok = ok;
    out.status_code = ok ? ARK_TIMING_OK : ARK_TIMING_ERR_FAILED;
    out.settled_ms = chart_time_ms_.load(std::memory_order_acquire);
    out.not_saved_latched = isolator_ && isolator_->should_force_result_not_saved();
    if (!ok) out.error_code = "seek_failed";
    return out;
}

} // namespace ark::runtime
