#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark_chart_pipeline_api.h"
#include "sc_chart_timeline.hpp"
#include "../importer/arccreate_chart_ir.hpp"

namespace ark_scenecontrol_ext {

/**
 * Exact ArcCreate ArcTap visual scale & touch hitbox constants (Cocos & Unity).
 * Verified against ArcCreate:
 *   - Values.cs:11,64-66 (LaneWidth=4.25, ArcTapHitboxX=3.02, YDown=3.1, YUp=2.5)
 *   - ArcTap.cs:119-135 (scl.x *= Width)
 *   - TouchInputHandler.cs:358-378 (hitboxX = ArcTapHitboxX + LaneWidth/2 * (width - 1))
 *   - Arcaea RenderArcTapNote stock model scale_x = 446.25f (1.05 * 425.0f Cocos units)
 */
struct AcArcTapConstants {
    static constexpr float kStockModelWidthPx   = 446.25f;
    static constexpr float kBaseHitboxHalfPx    = 302.0f;
    static constexpr float kLaneHalfWidthPx     = 212.5f;
    static constexpr float kHitboxYUpPx         = 250.0f;
    static constexpr float kHitboxYDownPx       = 310.0f;
    static constexpr float kUnityToCocos        = 100.0f;
    static constexpr float kBaseHitboxHalfUnity = 3.02f;
    static constexpr float kLaneHalfWidthUnity  = 2.125f;
    static constexpr float kHitboxYUpUnity      = 2.5f;
    static constexpr float kHitboxYDownUnity    = 3.1f;
};

struct AcArcTapMetrics {
    float raw_width = 1.0f;
    float visual_scale_x_px = AcArcTapConstants::kStockModelWidthPx;
    float hitbox_half_width_px = AcArcTapConstants::kBaseHitboxHalfPx;
    float hitbox_half_width_unity = AcArcTapConstants::kBaseHitboxHalfUnity;
    bool visual_flipped = false;
    bool untappable = false;

    [[nodiscard]] static AcArcTapMetrics compute(float raw_width) noexcept;
};

struct AcArcTapHitInput {
    AcVec2 touch_screen_px{};
    AcVec3 touch_vertical_unity{};
    AcVec2 arctap_screen_px{};
    AcVec3 arctap_world_unity{};
    float width = 1.0f;
    AcVec2 judgement_size{1.0f, 1.0f};
    float sky_input_y_unity = 5.5f;
    float lane_screen_hitbox_horiz = 0.0f;
    float lane_screen_hitbox_vert = 0.0f;
};

[[nodiscard]] bool eval_arctap_collide_arccreate(const AcArcTapHitInput& in) noexcept;

struct AcBoundArcTap {
    AcEventId event_id = kInvalidEventId;
    AcEventId parent_arc_id = kInvalidEventId;
    uint32_t child_index = 0;
    int32_t timing_group = 0;
    int32_t time_ms = 0;

    void* logic_chart = nullptr;
    void* logic_arctap = nullptr;
    void* parent_logic_arc = nullptr;
    uint64_t session_generation = 0;

    float authored_width = 1.0f;
    bool has_non_unit_width = false;
    AcArcTapMetrics metrics{};
    float world_x = 0.0f;
    float world_y = 0.0f;
};

struct AcIdentityDiagnostic {
    std::string song_id;
    int32_t timing_group = 0;
    AcEventId event_id = kInvalidEventId;
    AcEventId parent_arc_id = kInvalidEventId;
    uint32_t child_index = 0;
    int32_t time_ms = 0;
    size_t candidate_count = 0;
    std::string reason;
};

struct AcIdentityBindSummary {
    size_t total_ir_arctaps = 0;
    size_t total_native_arctaps = 0;
    size_t bound_count = 0;
    size_t bound_non_unit_width_count = 0;
    size_t unmatched_count = 0;
    size_t ambiguous_rejected_count = 0;
    uint64_t session_generation = 0;
    void* logic_chart = nullptr;
    std::vector<AcIdentityDiagnostic> diagnostics;
};

/**
 * Session-scoped bidirectional identity registry:
 *   IR AcEventId <-> parent AcEventId <-> native LogicArcTapNote* <-> parent LogicArcNote*
 *
 * Guarantees:
 *   - Deterministic structural binding keyed on (timing_group, parent arc geometry,
 *     child_index, arctap time_ms), handling global mirror and per-group ignoremirror.
 *   - ZERO cross-group fallback: unmatched or conflicting ambiguous candidates are
 *     explicitly rejected with full diagnostics rather than silently bound to wrong notes.
 *   - Tagged with (session_generation, logic_chart) and invalidated cleanly on destroy/retry/reload.
 */
class AcNoteIdentityTable {
public:
    AcIdentityBindSummary bind_logic_arctaps(
        const AcChartDocument& doc,
        uint64_t session_generation,
        void* logic_chart,
        std::span<const ArkLogicArcTapDetail> native_details,
        std::span<const uint32_t> ignore_mirror_groups = {},
        std::string_view song_id = {});

    void clear() noexcept;
    bool clear_for_chart(void* logic_chart) noexcept;

    [[nodiscard]] const AcBoundArcTap* find_by_event_id(
        AcEventId id, uint64_t expected_session_gen = 0) const noexcept;
    [[nodiscard]] const AcBoundArcTap* find_by_logic_ptr(
        const void* logic_arctap, uint64_t expected_session_gen = 0) const noexcept;
    [[nodiscard]] const std::vector<AcBoundArcTap>& bound_arctaps() const noexcept {
        return bound_;
    }
    [[nodiscard]] const AcIdentityBindSummary& last_summary() const noexcept {
        return last_summary_;
    }
    [[nodiscard]] size_t size() const noexcept { return bound_.size(); }
    [[nodiscard]] bool empty() const noexcept { return bound_.empty(); }

private:
    std::vector<AcBoundArcTap> bound_;
    std::unordered_map<AcEventId, size_t> by_event_id_;
    std::unordered_map<const void*, size_t> by_logic_ptr_;
    AcIdentityBindSummary last_summary_{};
};

} // namespace ark_scenecontrol_ext
