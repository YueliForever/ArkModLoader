#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "game/targets.hpp"

namespace ark::tests {

// The 7.3.1 ScoreState points to a vector of LifeBarState pointers.
// Keep both the entry and the bar at fixed addresses for the whole scene.
class TestLifeBar {
    using G = bindings::GameplaySeams;

public:
    TestLifeBar(std::vector<uint8_t>& score, float hp, float initial_hp = 0.0f) {
        const int32_t active = 0;
        void** begin = entries_;
        void** end = entries_ + 1;
        std::memcpy(score.data() + G::kGameStateLifeBarActiveIdxOffset, &active, sizeof(active));
        std::memcpy(score.data() + G::kGameStateLifeBarVecBeginOffset, &begin, sizeof(begin));
        std::memcpy(score.data() + G::kGameStateLifeBarVecEndOffset, &end, sizeof(end));
        std::memcpy(state_.data() + G::kLifeBarStateHpOffset, &hp, sizeof(hp));
        std::memcpy(state_.data() + G::kLifeBarStateInitialHpOffset, &initial_hp, sizeof(initial_hp));
    }
    TestLifeBar(const TestLifeBar&) = delete;
    TestLifeBar& operator=(const TestLifeBar&) = delete;

    [[nodiscard]] float hp() const {
        float value{};
        std::memcpy(&value, state_.data() + G::kLifeBarStateHpOffset, sizeof(value));
        return value;
    }

private:
    alignas(void*) std::array<uint8_t, 0x80> state_{};
    void* entries_[1]{state_.data()};
};

} // namespace ark::tests
