#pragma once

#include <algorithm>
#include <cstring>
#include <string_view>

#include "cocos312/game_string.hpp"
#include "game/targets.hpp"

namespace ark::tests {

inline float g_last_received_dt = 0.0f;
inline bool g_last_pause_arg = false;
inline int g_orig_judge_calls = 0;

inline void mock_gs_update(void*, float dt) { g_last_received_dt = dt; }
inline void mock_gs_set_paused(void*, bool paused, bool) { g_last_pause_arg = paused; }
inline void mock_gs_note_judged(void*, void*, int, int) { ++g_orig_judge_calls; }
inline void mock_gs_note_missed(void*, void*) { ++g_orig_judge_calls; }

inline ark::bindings::GameStdString make_test_game_string(std::string_view s) {
    ark::bindings::GameStdString gs{};
    std::memset(&gs, 0, sizeof(gs));
    gs.s.size_shifted = static_cast<uint8_t>(s.size() << 1);
    std::memcpy(gs.s.chars, s.data(), s.size());
    gs.s.chars[s.size()] = '\0';
    return gs;
}

inline int g_mock_finish_calls = 0;
inline bool g_mock_finish_lost = false;
inline void mock_gs_finish(void* scene, bool track_lost) {
    ++g_mock_finish_calls;
    g_mock_finish_lost = track_lost;
    // Mirror real GameScene::finish (`strb #1, [x0, #0x49a]`)!
    uint8_t one = 1;
    std::memcpy(static_cast<uint8_t*>(scene) + ark::bindings::GameplaySeams::kGameSceneIsFinishedOffset,
                &one, sizeof(one));
}

} // namespace ark::tests
