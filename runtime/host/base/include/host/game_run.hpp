#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "host/node_handle.hpp"

namespace ark::runtime {

struct GameplayChartIdentity {
    std::string song_id;
    int32_t difficulty = -1;
};

// Process-local value snapshot. A prepared GameScene has no run until enter.
// Neither a root handle nor an address is a substitute for run_id.
enum class RunPhase : uint8_t { None, Preparing, Entered, Playing, Settled, Exited };

struct GameRun {
    uint64_t run_id = 0;
    uint64_t game_generation = 0;
    uint64_t scene_generation = 0;
    ArkNodeHandle root = kInvalidNodeHandle;
    GameplayChartIdentity chart;
    uint64_t chart_revision = 0;
    uint64_t catalog_revision = 0;
    std::string asset_revision, provider_mod_id;
    uint64_t asset_epoch = 0;
    uint64_t snapshot_pin_handle = 0;
    RunPhase phase = RunPhase::None;
    bool settled = false;
    bool isolation_ready = false;
    bool not_saved_latched = false;
    bool offline = false;
    // The host latch does not prove a native persistence outcome.
    std::optional<bool> native_saved;
    [[nodiscard]] bool entered() const noexcept {
        return run_id && phase != RunPhase::Exited;
    }
};

} // namespace ark::runtime
