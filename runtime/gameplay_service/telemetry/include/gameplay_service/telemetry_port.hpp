#pragma once

#include <cstdint>
#include <functional>
#include <string_view>

namespace ark::runtime {

enum class NoteKind : uint8_t {
    Unknown = 0,
    Tap     = 1,
    Hold    = 2,
    Arc     = 3,
    ArcTap  = 4,
    Flick   = 5,
};

inline constexpr std::string_view note_kind_name(NoteKind kind) noexcept {
    switch (kind) {
        case NoteKind::Tap:    return "tap";
        case NoteKind::Hold:   return "hold";
        case NoteKind::Arc:    return "arc";
        case NoteKind::ArcTap: return "arctap";
        case NoteKind::Flick:  return "flick";
        default:               return "unknown";
    }
}

struct NoteJudgedEvent {
    int32_t judge_type = 0;
    int32_t early_late = 0;
    NoteKind note_kind = NoteKind::Unknown;
    int32_t note_id = 0;
    int32_t timing_group = 0;
    int32_t note_time_ms = 0;
    int32_t note_end_ms = 0;
    int32_t hit_time_ms = 0;
    int32_t delta_ms = 0;
    bool has_timing_delta = false;
    float lane = -100.0f;
    float x = 0.0f;
    float y = 0.0f;
};

enum class JudgementSource : uint8_t { Unavailable, Scene, Delegate };

struct GameplayTelemetry {
    uint64_t ticks = 0;
    double elapsed_ms = 0.0;
    uint32_t max_pure_count = 0;
    uint32_t pure_count = 0;
    uint32_t far_count = 0;
    uint32_t lost_count = 0;
    uint32_t early_count = 0;
    uint32_t late_count = 0;
    uint32_t current_combo = 0;
    uint32_t max_combo = 0;
    uint32_t timed_hit_count = 0;
    int32_t last_delta_ms = 0;
    double mean_delta_ms = 0.0;
    double unstable_rate = 0.0;
    bool paused = false;
    bool available = false;
    JudgementSource source = JudgementSource::Unavailable;
    uint64_t run_id = 0;
    uint64_t sequence = 0;
};

/* TypedEventBus payload dispatched by TelemetryModule on each settled judgement. */
struct NoteJudgedBusEvent {
    const NoteJudgedEvent* note = nullptr;
    const GameplayTelemetry* telemetry = nullptr;
};

/* Domain-owned payload passed through LuaEventDispatcher::dispatch_payload for NoteJudged. */
struct NoteJudgedLuaPayload {
    int judge_type = 0;
    int early_late = 0;
    const GameplayTelemetry* stats = nullptr;
    const NoteJudgedEvent* detail = nullptr;
};

/**
 * Narrow Pure-Virtual Service Port for Live Gameplay Telemetry & Pause/Finish Controls (`telemetry`).
 */
class ITelemetryPort {
public:
    static constexpr std::string_view kPortName = "ITelemetryPort";

    virtual ~ITelemetryPort() = default;

    virtual void begin_run(void*, uint64_t) { reset_telemetry(); }
    virtual void reset_telemetry(bool paused = false) = 0;
    virtual void clear_active_scene(void* scene = nullptr) noexcept = 0;
    [[nodiscard]] virtual GameplayTelemetry telemetry() const = 0;

    virtual bool request_pause(bool paused, bool show_overlay = true) = 0;
    virtual bool request_pause_for_scene(void* scene, bool paused, bool show_overlay) = 0;
    virtual bool set_finish_suppressed(void* scene, bool suppressed) noexcept = 0;
    [[nodiscard]] virtual bool is_finish_suppressed(const void* scene) const noexcept = 0;
    virtual void set_finish_listener(std::function<void(void* game_scene, bool is_early_or_lost)>) {}
};

} // namespace ark::runtime
