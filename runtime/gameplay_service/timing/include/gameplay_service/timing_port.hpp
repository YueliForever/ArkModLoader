#pragma once

#include <climits>
#include <cstdint>
#include <optional>
#include <string_view>

namespace ark::runtime {

struct TimingPolicy {
    bool scale_device_offset = true;
    bool smooth_audio_sync = true;
};

struct TimingPolicyPatch {
    std::optional<bool> scale_device_offset;
    std::optional<bool> smooth_audio_sync;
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
    virtual void detach_scene(void* scene) = 0;
    virtual void claim_control(std::string_view mod_id) = 0;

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
        return set_timing_policy(p);
    }
    [[nodiscard]] virtual TimingPolicy timing_policy() const noexcept { return TimingPolicy{}; }
};

} // namespace ark::runtime
