#pragma once

#include <mutex>
#include "gameplay_service/timing_port.hpp"

namespace ark::runtime {

class IAudioPort;

// One observation per interval. Reading a snapshot never polls the audio device.
class AudioClockSync {
public:
    void reset(std::optional<TimingPolicy> policy = std::nullopt);
    [[nodiscard]] TimingPolicy policy() const noexcept;
    [[nodiscard]] ClockSample observation(const IAudioPort* audio = nullptr) const;
    [[nodiscard]] std::optional<ClockSample> snapshot(const IAudioPort* audio = nullptr) const;
    [[nodiscard]] int32_t poll(IAudioPort& audio, int64_t now_ms, int32_t chart_ms,
                               int32_t origin_ms, bool adjust, uint64_t run = 0);
    [[nodiscard]] static int32_t correction(int32_t drift, int64_t elapsed_ms,
                                            const TimingPolicy& policy) noexcept;

private:
    mutable std::mutex mutex_;
    TimingPolicy policy_{};
    ClockSample sample_;
    std::optional<int64_t> last_poll_ms_;
    uint64_t sequence_ = 0;
    uint64_t epoch_ = 0;
};

} // namespace ark::runtime
