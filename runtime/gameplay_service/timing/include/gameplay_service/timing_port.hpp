#pragma once

#include <cstdint>
#include <string_view>

namespace ark::runtime {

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
    [[nodiscard]] virtual int32_t chart_time_ms() const noexcept = 0;
    virtual bool seek_to(int32_t target_ms, bool with_audio = true) = 0;
    virtual bool restart_at(int32_t start_ms) = 0;
    [[nodiscard]] virtual bool is_relaunching() const noexcept = 0;
};

} // namespace ark::runtime
