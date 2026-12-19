#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "ark_geometry_api.h"
#include "host/node_handle.hpp"
#include "host/scene_events.hpp"

namespace ark::runtime {

struct GameplayTelemetry;
struct LiveGameplayState;

struct PlayResultInfo {
    std::string song_id;
    int32_t difficulty = 2;
    int32_t score = 0;
    float hp = 0.0f;
    int32_t combo = 0;
    int32_t max_pure = 0;
    int32_t pure = 0;
    int32_t far = 0;
    int32_t lost = 0;
    int32_t gauge_type = 0;   /* Native Arcaea enum: 0=Normal, 1=Easy, 2=Hard, 5=Cond, 6..13=Survival */
    bool cleared = false;
    bool track_lost = false;
    int32_t partner_id = -1;  // Live gauge snapshot, negative when unavailable.
    int32_t game_mode = -1;
};

struct RuntimeChartEvent {
    void* scene = nullptr;
    ArkNodeHandle root = kInvalidNodeHandle;
    std::string_view song_id;
    int32_t difficulty = 2;
    uint64_t revision = 0;
    uint64_t game_generation = 0;
};

struct RuntimeGameExitEvent {
    const RuntimeSceneEvent& scene;
    const LiveGameplayState* state = nullptr;
    const GameplayTelemetry* telemetry = nullptr;
    const PlayResultInfo* result = nullptr;
    std::string_view chart_song_id;
    int32_t chart_difficulty = 2;
    uint64_t run_id = 0;
    bool not_saved = false;
};

/* Distinct typed bus events for gameplay lifecycle stages */
struct ChartReadyEvent {
    RuntimeChartEvent chart;
};

struct GameplayFrameEvent {
    const LiveGameplayState* state = nullptr;
};

struct GameplayExitEvent {
    const RuntimeGameExitEvent* exit = nullptr;
};

struct SettleGameplayEvent {
    const RuntimeGameExitEvent* exit = nullptr;
};

struct TouchSampleEvent {
    ArkTrackTouchPhase phase = ARK_TRACK_TOUCH_BEGIN;
    int64_t touch_id = 0;
    float x = 0.0f;
    float y = 0.0f;
};

} // namespace ark::runtime
