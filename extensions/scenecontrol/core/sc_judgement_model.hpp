#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "ark_input_judge_ext_api.h"
#include "sc_chart_timeline.hpp"
#include "sc_graph.hpp"
#include "../importer/arccreate_chart_ir.hpp"
#include "../runtime/sc_input_judge_adapter.hpp"

namespace ark_scenecontrol_ext {

// -----------------------------------------------------------------------------
// Part A: Explicit TimingGroup Property Read/Write Ownership & Synthesis
//         (ArcCreate Gameplay/Data/GroupProperties.cs)
// -----------------------------------------------------------------------------

enum class AcGroupPropWriteOwner : uint8_t {
    AffStaticOnly = 0,
    ScDynamicOnly = 1,
    AffPlusScAdditive = 2,
    AffTimesScMultiplicative = 3,
    AffOverridesSc = 4,
};

enum class AcGroupPropConsumerMask : uint8_t {
    None      = 0u,
    Render    = 1u << 0,
    Judgement = 1u << 1,
    Timeline  = 1u << 2,
    Build     = 1u << 3,
};

struct AcGroupPropertyOwnerEntry {
    const char* name = "";
    AcGroupPropWriteOwner write_owner = AcGroupPropWriteOwner::AffStaticOnly;
    uint8_t consumer_mask = 0;
    const char* adapter_owner = "";
};

[[nodiscard]] std::span<const AcGroupPropertyOwnerEntry> group_property_ownership_table() noexcept;

struct AcScDynamicGroupOverride {
    float sc_angle_x = 0.0f;
    float sc_angle_y = 0.0f;
    float sc_judge_offset[3]{0.0f, 0.0f, 0.0f};
    float sc_judge_size[2]{1.0f, 1.0f};
    float sc_drop_rate = 0.0f;
    bool has_sc_drop_rate = false;
    bool visible = true;
};

struct AcEffectiveGroupProps {
    int32_t group_id = 0;
    bool no_input = false;
    bool no_clip = false;
    bool no_height_indicator = false;
    bool no_head = false;
    bool no_shadow = false;
    bool no_arc_cap = false;
    bool no_connection = false;
    bool fading_holds = false;
    bool ignore_mirror = false;
    bool autoplay = false;
    bool early_judge = false;
    bool sloppy_judge = false;
    bool visible = true;
    float arc_resolution = 1.0f;
    float effective_drop_rate = kDefaultDropRate;
    float effective_angle_x_deg = 0.0f;
    float effective_angle_y_deg = 0.0f;
    AcVec3 judge_offset_unity{0.0f, 0.0f, 0.0f};
    AcVec2 judge_size{1.0f, 1.0f};
    std::array<uint8_t, 7> result_map{
        ARK_JUDGEMENT_MAP_IDENTITY, ARK_JUDGEMENT_MAP_IDENTITY, ARK_JUDGEMENT_MAP_IDENTITY,
        ARK_JUDGEMENT_MAP_IDENTITY, ARK_JUDGEMENT_MAP_IDENTITY, ARK_JUDGEMENT_MAP_IDENTITY,
        ARK_JUDGEMENT_MAP_IDENTITY,
    };

    [[nodiscard]] static AcEffectiveGroupProps synthesize(
        const AcTimingGroup& group,
        const AcScDynamicGroupOverride& dyn,
        float global_drop_rate) noexcept;

    [[nodiscard]] ArkJudgementKind map_judgement_result(ArkJudgementKind raw,
                                                        bool global_autoplay) const noexcept;
};

// -----------------------------------------------------------------------------
// Part B: Exact ArcCreate Hold & Arc LongNote Judge-Point Generator
//         (Hold.cs:54-83,293-332 & Arc.Judgement.cs:32-62,134-156)
// -----------------------------------------------------------------------------

struct AcJudgePointWindow {
    uint32_t combo_index = 0;
    int32_t start_at_ms = 0;
    int32_t expire_at_ms = 0;
    int32_t auto_at_ms = 0;
};

struct AcLongNoteJudgePlan {
    int32_t total_combo = 0;
    double first_judge_time = 0.0;
    double time_increment = 0.0;
    bool is_first_arc_of_group = false;
    std::vector<AcJudgePointWindow> windows;
};

/**
 * Identifies every solid Arc that starts a connected chain (`IsFirstArcOfGroup == true`).
 * Connected arcs share timing_group, color, and (prev.end_time == cur.time, prev.x2==cur.x1, prev.y2==cur.y1).
 */
[[nodiscard]] std::unordered_set<AcEventId> identify_first_arcs_of_groups(
    const AcChartDocument& doc);

[[nodiscard]] AcLongNoteJudgePlan compute_hold_judge_plan(
    const AcEvent& hold,
    double bpm_at_start,
    double timing_point_density = 1.0);

[[nodiscard]] AcLongNoteJudgePlan compute_arc_judge_plan(
    const AcEvent& arc,
    double bpm_at_start,
    bool is_first_arc_of_group,
    bool early_judge,
    double timing_point_density = 1.0);

// -----------------------------------------------------------------------------
// Part C: Single-Pass Deterministic Judgement Engine & Replay Verifier
//         (Input/Auto -> Settle Once -> Score/Combo -> Feedback -> JudgementTrigger)
// -----------------------------------------------------------------------------

enum class AcSimInputKind : uint8_t {
    TapLane = 0,
    ArcTapPoint = 1,
    HoldLaneState = 2,
    ArcPointState = 3,
};

struct AcSimInputEvent {
    int32_t time_ms = 0;
    AcSimInputKind kind = AcSimInputKind::TapLane;
    float lane_or_x = 0.0f;
    float y_unity = 0.0f;
    bool active = true;
};

struct AcJudgementFeedbackRecord {
    int32_t timing_ms = 0;
    AcEventId note_event_id = kInvalidEventId;
    uint32_t judge_point_index = 0;
    int32_t timing_group = 0;
    ArkJudgementKind raw_kind = ARK_JUDGEMENT_MAX;
    ArkJudgementKind mapped_kind = ARK_JUDGEMENT_MAX;
    int32_t offset_ms = 0;
    bool from_autoplay = false;
    AcVec3 feedback_world_unity{};
};

struct AcScoreSnapshot {
    int32_t total_note_count = 0;
    int32_t current_score = 0;
    double raw_score_total = 0.0;
    int32_t current_combo = 0;
    int32_t max_combo = 0;
    std::array<int32_t, 10> judge_counts{};
    uint64_t settled_events = 0;
    uint64_t duplicate_settlement_attempts = 0;
};

class AcJudgementEngine {
public:
    static constexpr int32_t kMaxJudgeWindowMs = 25;
    static constexpr int32_t kPerfectJudgeWindowMs = 50;
    static constexpr int32_t kGoodJudgeWindowMs = 100;
    static constexpr int32_t kMissJudgeWindowMs = 120;
    static constexpr int32_t kLongNoteMaxJudgeWindowMs = 250;
    static constexpr double kMaxScore = 10000000.0;
    static constexpr double kGoodPenaltyMultiplier = 0.5;

    [[nodiscard]] static ArkJudgementKind classify_offset(int32_t offset_ms) noexcept;

    void load_chart(const AcChartDocument& doc,
                    const AcChartTimeline& timeline,
                    bool global_autoplay = false,
                    bool mirror = false,
                    float global_drop_rate = kDefaultDropRate,
                    std::span<const AcScDynamicGroupOverride> dyn_overrides = {});

    void set_paused(bool paused) noexcept { paused_ = paused; }
    [[nodiscard]] bool is_paused() const noexcept { return paused_; }

    /**
     * Resets all judgement/score/trigger state cleanly for Retry or Seek to `target_ms`.
     * Events strictly before `target_ms` are treated as prior combo (or cleared at target_ms=0).
     */
    void reset_to(int32_t target_ms, JudgementHistoryBuffer* history = nullptr,
                  ark_scenecontrol::ScGraph* graph = nullptr);

    /**
     * Advances single-pass judgement at `current_ms` with frame inputs `inputs`.
     * Every settled judge point executes Input/Auto -> Settle Once -> Score/Combo ->
     * Feedback -> JudgementHistoryBuffer in a single canonical pass.
     */
    size_t step_frame(int32_t current_ms,
                      int32_t frame_dt_ms,
                      std::span<const AcSimInputEvent> inputs,
                      JudgementHistoryBuffer* history = nullptr);

    [[nodiscard]] const AcScoreSnapshot& score() const noexcept { return score_; }
    [[nodiscard]] const std::vector<AcJudgementFeedbackRecord>& feedbacks() const noexcept {
        return feedbacks_;
    }
    [[nodiscard]] const AcEffectiveGroupProps* group_props(int32_t group_id) const noexcept;
    [[nodiscard]] int32_t total_judge_points() const noexcept { return score_.total_note_count; }

private:
    enum class EntryKind : uint8_t {
        Tap = 0,
        ArcTap = 1,
        HoldPoint = 2,
        ArcPoint = 3,
    };

    struct JudgeEntry {
        EntryKind kind = EntryKind::Tap;
        AcEventId event_id = kInvalidEventId;
        uint32_t point_index = 0;
        int32_t timing_group = 0;
        int32_t start_at_ms = 0;
        int32_t expire_at_ms = 0;
        int32_t auto_at_ms = 0;
        int32_t note_end_ms = 0;
        float lane = 1.0f;
        float width = 1.0f;
        AcVec3 base_world_unity{};
        bool settled = false;
    };

    void settle_entry(JudgeEntry& e,
                      int32_t current_ms,
                      ArkJudgementKind raw_kind,
                      int32_t offset_ms,
                      bool from_autoplay,
                      JudgementHistoryBuffer* history);

    bool global_autoplay_ = false;
    bool mirror_ = false;
    bool paused_ = false;
    std::vector<AcEffectiveGroupProps> group_props_;
    std::vector<JudgeEntry> entries_;
    std::unordered_map<AcEventId, bool> hold_unlocked_;
    AcScoreSnapshot score_{};
    std::vector<AcJudgementFeedbackRecord> feedbacks_;
};

} // namespace ark_scenecontrol_ext
