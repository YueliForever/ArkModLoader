#pragma once

#include "host/game_run.hpp"
#include "song_select_service/song_select_service.hpp"

namespace ark::runtime {

// A value join. Confirmed history survives exit for retry, never for a new run.
struct RunSnapshot {
    GameRun game;
    std::optional<LaunchEntry> pending;
    std::optional<LaunchEntry> confirmed;
    [[nodiscard]] bool attributed() const noexcept {
        return game.entered() && confirmed && confirmed->run_id == game.run_id;
    }
};

} // namespace ark::runtime
