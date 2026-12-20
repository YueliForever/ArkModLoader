#pragma once

#include <climits>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ark::runtime {

struct TimingPolicy {
    bool scale_device_offset = true;
    bool smooth_audio_sync = true;
    int32_t sample_interval_ms = -1;
    int32_t deadband_ms = 12;
    int32_t max_step_ms = 24;
    int32_t hard_sync_ms = 180;
    int32_t reject_drift_ms = 0;
    bool sample_at_unity = false;

    [[nodiscard]] int32_t poll_interval_ms() const noexcept {
        return sample_interval_ms >= 0 ? sample_interval_ms : (smooth_audio_sync ? 32 : 0);
    }

    [[nodiscard]] bool valid() const noexcept {
        return sample_interval_ms >= -1 && deadband_ms >= 0 && max_step_ms > 0 &&
               hard_sync_ms > deadband_ms && reject_drift_ms >= 0;
    }
};

struct TimingPolicyPatch {
    std::optional<bool> scale_device_offset;
    std::optional<bool> smooth_audio_sync;
    std::optional<int32_t> sample_interval_ms;
    std::optional<int32_t> deadband_ms;
    std::optional<int32_t> max_step_ms;
    std::optional<int32_t> hard_sync_ms;
    std::optional<int32_t> reject_drift_ms;
    std::optional<bool> sample_at_unity;
};

enum class ClockStatus : uint8_t { Never, Reset, Missing, Interrupted, SourceChanged, Rejected, Valid };

struct ClockSample {
    uint64_t sequence = 0;
    int64_t monotonic_ms = 0;
    int32_t chart_ms = 0;
    int32_t audio_ms = 0;
    int32_t audio_origin_ms = 0;
    int64_t drift_ms = 0;
    int32_t correction_ms = 0;
    bool rejected = false;
    uint64_t source_generation = 0;
    uint64_t run_id = 0;
    ClockStatus status = ClockStatus::Never;
};

enum class PlaybackFieldOp : uint8_t {
    Unchanged = 0,
    Set = 1,
    Clear = 2,
};

enum class PlaybackAction : uint8_t {
    ApplyOnly = 0,
    Seek = 1,
    PrepareSegment = 2,
    Restart = 3,
};

enum class PlaybackPlanState : uint8_t {
    None = 0,
    Rejected = 1,
    Accepted = 2,
    Applying = 3,
    Active = 4,
    Degraded = 5,
    Failed = 6,
    Cancelled = 7,
    TimedOut = 8,
    Unconfirmed = 9,
    HeldFailure = 10,
};

struct PlaybackPlanSpec {
    PlaybackAction action = PlaybackAction::ApplyOnly;
    uint32_t timeout_ms = 5000;
    uint64_t expected_scene_generation = 0;
    uint64_t expected_run_id = 0;
    uint64_t expected_chart_revision = 0;
    uint64_t expected_source_generation = 0;
    PlaybackFieldOp rate_op = PlaybackFieldOp::Unchanged;
    float rate_value = 1.0f;
    PlaybackFieldOp preserve_scroll_op = PlaybackFieldOp::Unchanged;
    bool preserve_scroll_value = false;
    PlaybackFieldOp pitch_preserve_op = PlaybackFieldOp::Unchanged;
    bool pitch_preserve_value = false;
    PlaybackFieldOp range_op = PlaybackFieldOp::Unchanged;
    int32_t range_a_ms = INT32_MIN;
    int32_t range_b_ms = INT32_MAX;
    int32_t preroll_real_ms = 0;
    int32_t target_ms = 0;
    bool allow_degrade = false;
    bool pause_after = false;
    bool keep_combo = false;
    bool suppress_until_start = true;
    bool freeze_enwiden = false;
    bool with_audio = true;
};

struct PlaybackPlanReceipt {
    uint64_t plan_id = 0;
    uint64_t request_id = 0;
    PlaybackPlanState state = PlaybackPlanState::None;
    int32_t status_code = 0;
    int32_t settled_ms = 0;
    uint64_t scene_generation = 0;
    uint64_t run_id = 0;
    uint64_t chart_revision = 0;
    uint64_t source_generation = 0;
    uint64_t write_version = 0;
    float requested_rate = 1.0f;
    float applied_rate = 0.0f;
    std::optional<float> measured_rate;
    bool ok = false;
    bool terminal = false;
    bool degraded = false;
    bool rolled_back = false;
    bool held_failure = false;
    bool not_saved_latched = false;
    std::string error_code;
    std::string diagnostic_code;
};

struct TimelineStatusSnapshot {
    bool active = false;
    bool clock_hooked = false;
    bool scroll_speed_hooked = false;
    bool preserve_scroll_speed = false;
    bool has_range_a = false;
    bool has_range_b = false;
    bool relaunching = false;
    bool restart_pending = false;
    bool held_failure = false;
    bool control_busy = false;
    bool control_owned_by_caller = false;
    uint64_t scene_generation = 0;
    uint64_t run_id = 0;
    uint64_t chart_revision = 0;
    uint64_t source_generation = 0;
    uint64_t write_version = 0;
    uint64_t active_plan_id = 0;
    PlaybackPlanState active_plan_state = PlaybackPlanState::None;
    uint64_t control_lease_id = 0;
    float clock_rate = 1.0f;
    int32_t chart_time_ms = -3000;
    int32_t range_a_ms = INT32_MIN;
    int32_t range_b_ms = INT32_MAX;
    std::string held_failure_reason;
};

struct TimingControlReceipt {
    bool ok = false;
    int32_t status_code = 0;
    uint64_t lease_id = 0;
    uint64_t scene_generation = 0;
    uint64_t run_id = 0;
    bool owns_timeline = false;
    bool owns_audio = false;
};

struct TimingSeekRequest {
    int32_t target_ms = 0;
    uint64_t expected_scene_generation = 0;
    uint64_t expected_chart_revision = 0;
    bool with_audio = true;
    bool reset_notes = true;
    bool reset_score = true;
};

struct TimingSeekReceipt {
    bool ok = false;
    int32_t status_code = 0;
    uint64_t scene_generation = 0;
    uint64_t run_id = 0;
    uint64_t chart_revision = 0;
    int32_t settled_ms = 0;
    bool not_saved_latched = false;
    std::string error_code;
};

// Timing can identify an entered chart and invalidate its sample after
// native writes without retaining a gameplay model or a scene pointer.
struct RestartScene {
    uint64_t generation = 0;
    std::string song_id;
    int32_t difficulty = -1;
    bool launch_busy = false;
    uint64_t run_id = 0;
};

struct ITimingScenePort {
    virtual ~ITimingScenePort() = default;
    virtual RestartScene entered_chart(void* scene) const = 0;
    virtual void interrupt_launch() = 0;
    virtual void timeline_changed() = 0;
    [[nodiscard]] virtual uint64_t active_chart_revision() const { return 0; }
    [[nodiscard]] virtual int32_t active_chart_duration_ms() const { return 0; }
    [[nodiscard]] virtual bool scene_supports_practice() const { return true; }
    [[nodiscard]] virtual std::string scene_deny_code() const { return {}; }
    virtual bool seek_scene(int32_t target_ms, bool reset_notes, bool reset_score) {
        (void)target_ms;
        (void)reset_notes;
        (void)reset_score;
        return false;
    }
    virtual bool prepare_segment_scene(int32_t start_ms,
                                       int32_t lead_real_ms,
                                       bool freeze_enwiden,
                                       bool suppress_until_start,
                                       bool pause_after,
                                       bool keep_combo,
                                       std::optional<int32_t> strict_end_ms) {
        (void)start_ms;
        (void)lead_real_ms;
        (void)freeze_enwiden;
        (void)suppress_until_start;
        (void)pause_after;
        (void)keep_combo;
        (void)strict_end_ms;
        return false;
    }
    virtual bool pause_safe_fallback(uint64_t expected_scene_generation, uint64_t expected_run_id) {
        (void)expected_scene_generation;
        (void)expected_run_id;
        return false;
    }
};

/**
 * Narrow Pure-Virtual Service Port for Chart Clock, BGM Rate & Relaunch Control (`timing`).
 */
class IGameplayTimingPort {
public:
    static constexpr std::string_view kPortName = "IGameplayTimingPort";

    virtual ~IGameplayTimingPort() = default;

    [[nodiscard]] virtual bool clock_hooked() const noexcept = 0;
    [[nodiscard]] virtual bool scroll_speed_hooked() const noexcept = 0;

    virtual void attach_scene(void* scene) = 0;
    virtual void bind_run(void*, uint64_t) {}
    virtual void detach_scene(void* scene) = 0;
    virtual void bind_timing_scene(ITimingScenePort* source) = 0;
    virtual bool restart_pending() const = 0;

    [[nodiscard]] virtual bool control_busy(bool) const { return false; }
    virtual bool reserve_control(std::string_view, bool = false) { return false; }
    virtual bool set_clock_rate(float rate) = 0;
    [[nodiscard]] virtual float clock_rate() const noexcept = 0;
    virtual bool set_preserve_scroll_speed(bool enabled) = 0;
    [[nodiscard]] virtual bool preserve_scroll_speed() const noexcept = 0;
    virtual bool set_note_hide_before_ms(int32_t cutoff_ms) = 0;
    [[nodiscard]] virtual int32_t note_hide_before_ms() const noexcept = 0;
    virtual bool set_note_hide_after_ms(int32_t cutoff_ms) {
        (void)cutoff_ms;
        return false;
    }
    [[nodiscard]] virtual int32_t note_hide_after_ms() const noexcept { return INT32_MAX; }
    virtual bool set_ab_range(int32_t a_ms, int32_t b_ms) {
        (void)a_ms;
        (void)b_ms;
        return false;
    }
    virtual bool clear_ab_range() { return set_ab_range(INT32_MIN, INT32_MAX); }
    [[nodiscard]] virtual uint64_t write_version() const noexcept { return 0; }
    virtual void set_previewing_notes(bool) {}
    virtual void apply_note_cutoff_to_logic_chart(void* logic_chart) const { (void)logic_chart; }
    virtual void apply_note_visibility_cutoff(void*, void*, uint8_t = 255) const {}
    virtual void note_timeline_seeked(int32_t) {}
    [[nodiscard]] virtual int32_t chart_time_ms() const noexcept = 0;
    virtual bool seek_to(int32_t target_ms, bool with_audio = true) = 0;
    virtual bool initialize_music_origin() { return false; }
    virtual bool restart_at(int32_t start_ms) = 0;
    [[nodiscard]] virtual bool is_relaunching() const noexcept = 0;

    virtual bool set_timing_policy(TimingPolicy policy) {
        (void)policy;
        return false;
    }
    virtual bool apply_timing_policy_patch(TimingPolicyPatch patch) {
        TimingPolicy p = timing_policy();
        if (patch.scale_device_offset) p.scale_device_offset = *patch.scale_device_offset;
        if (patch.smooth_audio_sync) p.smooth_audio_sync = *patch.smooth_audio_sync;
        if (patch.sample_interval_ms) p.sample_interval_ms = *patch.sample_interval_ms;
        if (patch.deadband_ms) p.deadband_ms = *patch.deadband_ms;
        if (patch.max_step_ms) p.max_step_ms = *patch.max_step_ms;
        if (patch.hard_sync_ms) p.hard_sync_ms = *patch.hard_sync_ms;
        if (patch.reject_drift_ms) p.reject_drift_ms = *patch.reject_drift_ms;
        if (patch.sample_at_unity) p.sample_at_unity = *patch.sample_at_unity;
        return set_timing_policy(p);
    }
    [[nodiscard]] virtual std::optional<ClockSample> clock_sample() const { return std::nullopt; }
    [[nodiscard]] virtual TimingPolicy timing_policy() const noexcept { return TimingPolicy{}; }

    /* Unified recoverable playback control & status (A11 / M1) */
    [[nodiscard]] virtual TimelineStatusSnapshot timeline_status() const { return TimelineStatusSnapshot{}; }
    virtual TimingControlReceipt acquire_control_lease(bool with_audio) {
        (void)with_audio;
        return TimingControlReceipt{};
    }
    virtual bool release_control_lease(uint64_t lease_id) {
        (void)lease_id;
        return false;
    }
    virtual PlaybackPlanReceipt apply_playback_plan(const PlaybackPlanSpec& spec) {
        (void)spec;
        return PlaybackPlanReceipt{};
    }
    [[nodiscard]] virtual std::optional<PlaybackPlanReceipt> playback_plan_status(uint64_t plan_id = 0) const {
        (void)plan_id;
        return std::nullopt;
    }
    virtual PlaybackPlanReceipt cancel_playback_plan(uint64_t plan_id = 0) {
        (void)plan_id;
        return PlaybackPlanReceipt{};
    }
    virtual PlaybackPlanReceipt recover_playback(bool force_clear = false) {
        (void)force_clear;
        return PlaybackPlanReceipt{};
    }
    virtual PlaybackPlanReceipt request_restart(int32_t start_ms,
                                                uint64_t expected_scene_generation = 0,
                                                uint32_t timeout_ms = 5000) {
        (void)start_ms;
        (void)expected_scene_generation;
        (void)timeout_ms;
        return PlaybackPlanReceipt{};
    }
    virtual TimingSeekReceipt seek_structured(const TimingSeekRequest& req) {
        (void)req;
        return TimingSeekReceipt{};
    }
};

} // namespace ark::runtime
