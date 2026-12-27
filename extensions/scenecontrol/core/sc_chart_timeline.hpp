#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "../importer/arccreate_chart_ir.hpp"

namespace ark_scenecontrol_ext {

// -----------------------------------------------------------------------------
// ArcCreate Playfield Constants (Values.cs / ArcFormula.cs @ a00f94ca)
// -----------------------------------------------------------------------------
// Context.dropRate is expressed in ArcCreate units, unlike the game's speed setting.
inline constexpr float kDropRateScalar = 30.0f;
inline constexpr float kDefaultDropRate = 150.0f;
inline constexpr float kAceUnityToCocosScale   = 100.0f;
inline constexpr float kAceUnityLaneWidth      = 4.25f;
inline constexpr float kAceCocosLaneWidth      = 425.0f;
inline constexpr float kAceUnityArcY0          = 1.0f;
inline constexpr float kAceUnityArcY1          = 5.5f;
inline constexpr float kAceCocosArcY0          = 100.0f;
inline constexpr float kAceCocosArcY1          = 550.0f;
inline constexpr float kAceTrackLengthForward  = 100.0f;
inline constexpr float kAceTrackLengthBackward = 53.5f;
inline constexpr float kAceUnityArcTapHitboxX  = 3.02f;
inline constexpr float kAceUnityArcTapYDown    = 3.1f;
inline constexpr float kAceUnityArcTapYUp      = 2.5f;
inline constexpr float kAceUnityArcHitboxX     = 1.9f;
inline constexpr float kAceUnityArcHitboxY     = 2.5f;

// -----------------------------------------------------------------------------
// Part A: Segmented Timing Index (ArcCreate TimingGroup.Timing.cs 1:1)
// -----------------------------------------------------------------------------

struct AcTimelineSegment {
    int32_t time_ms = 0;
    float bpm = 120.0f;
    float divisor = 4.0f;
    double floor_position = 0.0;
    AcEventId event_id = kInvalidEventId;
    uint32_t source_order = 0;
};

struct AcFloorTimingSolution {
    size_t segment_index = 0;
    int32_t timing_ms = 0;
    double exact_timing_ms = 0.0;
};

struct AcTimingSample {
    float bpm = 120.0f;
    float divisor = 4.0f;
    double floor_position = 0.0;
    size_t active_segment_index = 0;
    AcEventId event_id = kInvalidEventId;
};

class AcGroupTimeline {
public:
    AcGroupTimeline() = default;

    void build(int32_t group_id, std::vector<AcTimelineSegment> points);
    void clear() noexcept;

    [[nodiscard]] int32_t group_id() const noexcept { return group_id_; }
    [[nodiscard]] bool empty() const noexcept { return segments_.empty(); }
    [[nodiscard]] size_t size() const noexcept { return segments_.size(); }
    [[nodiscard]] const std::vector<AcTimelineSegment>& segments() const noexcept { return segments_; }

    /* O(log N) zero-alloc queries matching ArcCreate TimingGroup.Timing.cs (BisectRight - 1) */
    [[nodiscard]] size_t active_index_at(double time_ms) const noexcept;
    [[nodiscard]] AcTimingSample sample_at(double time_ms) const noexcept;
    [[nodiscard]] float bpm_at(double time_ms) const noexcept;
    [[nodiscard]] float divisor_at(double time_ms) const noexcept;
    [[nodiscard]] double floor_position_at(double time_ms) const noexcept;
    [[nodiscard]] double floor_position_relative(double target_time_ms,
                                                 double reference_time_ms) const noexcept;

    /* Non-monotonic reverse lookup: returns ALL exact interval solutions for floor_position */
    [[nodiscard]] std::vector<AcFloorTimingSolution> find_timings_from_floor_position(
        double floor_pos,
        bool include_before_first = false) const;

    /* Matches TimingGroup.GetTimingFromFloorPosition: picks closest solution to current_timing_ms */
    [[nodiscard]] int32_t closest_timing_from_floor_position(double floor_pos,
                                                             int32_t current_timing_ms,
                                                             int32_t audio_length_ms) const noexcept;

    [[nodiscard]] static double z_to_floor_position(float z_unity,
                                                    float drop_rate,
                                                    float base_bpm) noexcept;
    [[nodiscard]] static float floor_position_to_z(double rel_floor_pos,
                                                   float drop_rate,
                                                   float base_bpm) noexcept;

private:
    int32_t group_id_ = 0;
    std::vector<AcTimelineSegment> segments_;
};

class AcChartTimeline {
public:
    AcChartTimeline() = default;

    void build(const AcChartDocument& doc);
    void clear() noexcept;

    [[nodiscard]] bool empty() const noexcept { return groups_.empty(); }
    [[nodiscard]] size_t group_count() const noexcept { return groups_.size(); }
    [[nodiscard]] const AcGroupTimeline* group(int32_t group_id) const noexcept;
    [[nodiscard]] int32_t audio_offset_ms() const noexcept { return audio_offset_ms_; }
    [[nodiscard]] float timing_point_density() const noexcept { return density_factor_; }
    [[nodiscard]] uint64_t source_fingerprint() const noexcept { return source_fingerprint_; }

    /* Zero-alloc hot-path queries (fall back to group 0 if group_id out of range, matching ArcCreate) */
    [[nodiscard]] AcTimingSample sample_at(int32_t group_id, double time_ms) const noexcept;
    [[nodiscard]] float bpm_at(int32_t group_id, double time_ms) const noexcept;
    [[nodiscard]] float divisor_at(int32_t group_id, double time_ms) const noexcept;
    [[nodiscard]] double floor_position_at(int32_t group_id, double time_ms) const noexcept;

private:
    int32_t audio_offset_ms_ = 0;
    float density_factor_ = 1.0f;
    uint64_t source_fingerprint_ = 0;
    std::vector<AcGroupTimeline> groups_;
};

// -----------------------------------------------------------------------------
// Part B: Immutable Per-Frame Time Snapshot (ArcCreate GameplayManager / AudioService)
// -----------------------------------------------------------------------------

struct AcFrameTimeInput {
    double host_source_ms = 0.0;          /* Host chart timeline ms (already chart-offset adjusted) */
    int32_t chart_audio_offset_ms = 0;    /* AFF AudioOffset */
    int32_t global_offset_ms = 0;         /* Device/player global audio offset */
    float playback_rate = 1.0f;           /* Active BGM playback rate (> 0) */
    bool has_dsp_ms = false;
    double dsp_stream_ms = 0.0;           /* Optional BGM DSP timestamp in source audio ms */
    double dsp_max_correction_ms = 15.0;  /* Max accepted DSP smoothing delta when playing continuously */
    bool paused = false;
    bool discontinuity = false;           /* Seek, pause-resume jump, retry, or scene switch */
    bool mirrored = false;
};

/**
 * Single read-only time snapshot built ONCE per frame.
 *
 * Per ArcCreate GameplayManager.Update() & AudioService.cs:
 *  - Scenecontrol, Judgement, Camera, and NoteRender ALL consume the exact same
 *    canonical `chart_timing_ms()` (zero per-module DSP skew or double-offsetting).
 *  - Background video tracks the audio stream shifted by GlobalOffset only:
 *    `video_timing_ms() = max(0, chart_timing_ms() + chart_audio_offset_ms)`.
 */
struct AcFrameTimeSnapshot {
    double host_source_ms = 0.0;
    double canonical_chart_ms = 0.0;
    double audio_track_ms = 0.0;          /* canonical_chart_ms + chart_audio_offset_ms */
    int32_t chart_audio_offset_ms = 0;
    int32_t global_offset_ms = 0;
    float playback_rate = 1.0f;
    bool dsp_applied = false;
    double dsp_delta_ms = 0.0;
    bool paused = false;
    bool discontinuity = false;
    bool mirrored = false;

    [[nodiscard]] static AcFrameTimeSnapshot build(const AcFrameTimeInput& in) noexcept;

    [[nodiscard]] double chart_timing_ms() const noexcept { return canonical_chart_ms; }
    [[nodiscard]] int32_t chart_timing_i32() const noexcept;
    [[nodiscard]] double scenecontrol_timing_ms() const noexcept { return canonical_chart_ms; }
    [[nodiscard]] double judgement_timing_ms() const noexcept { return canonical_chart_ms; }
    [[nodiscard]] double camera_timing_ms() const noexcept { return canonical_chart_ms; }
    [[nodiscard]] double note_render_timing_ms() const noexcept { return canonical_chart_ms; }
    [[nodiscard]] double video_timing_ms() const noexcept {
        return audio_track_ms > 0.0 ? audio_track_ms : 0.0;
    }
};

// -----------------------------------------------------------------------------
// Part C: Unified Spatial Coordinates, Arc Curves, Group Transforms & Projection
// -----------------------------------------------------------------------------

enum class AcArcLineType : uint8_t {
    S = 0,
    B,
    Si,
    So,
    SiSi,
    SiSo,
    SoSi,
    SoSo,
};

struct AcVec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct AcVec2 {
    float x = 0.0f;
    float y = 0.0f;
};

/**
 * Judgement-only group transform (ArcCreate GroupProperties.CurrentJudgementOffset/Size).
 * Intentionally separated from render GroupMatrix because ArcCreate applies
 * JudgeOffset/JudgeSize only to hitboxes and feedback particles, never to note meshes.
 */
struct AcGroupJudgeTransform {
    AcVec3 offset_unity{0.0f, 0.0f, 0.0f};
    AcVec2 size{1.0f, 1.0f};

    [[nodiscard]] AcVec3 offset_cocos() const noexcept {
        return AcVec3{
            -offset_unity.x * kAceUnityToCocosScale,
            offset_unity.y * kAceUnityToCocosScale,
            offset_unity.z * kAceUnityToCocosScale,
        };
    }
};

/**
 * Shared per-group spatial state consumed identically by note rendering and input/judgement.
 */
struct AcGroupSpaceState {
    int32_t group_id = 0;
    bool visible = true;
    bool mirror_active = false;
    bool ignore_mirror = false;
    float effective_drop_rate = kDefaultDropRate;
    float base_bpm = 100.0f;
    float angle_x_deg = 0.0f;       /* AFF AngleX + SC AngleX */
    float angle_y_deg = 0.0f;       /* AFF AngleY + SC AngleY */
    AcVec3 scale_individual{1.0f, 1.0f, 1.0f};
    std::array<float, 16> group_matrix_unity{
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };
    AcGroupJudgeTransform judge{};

    [[nodiscard]] bool effective_mirror() const noexcept {
        return mirror_active && !ignore_mirror;
    }
    [[nodiscard]] AcVec3 fall_direction_unity() const noexcept;
    [[nodiscard]] AcVec3 transform_point_unity(const AcVec3& local_unity) const noexcept;
};

[[nodiscard]] AcArcLineType parse_arc_line_type(std::string_view easing) noexcept;

/* Exact ArcCreate ArcFormula coordinate conversions */
[[nodiscard]] float arc_x_to_unity_world(float arc_x) noexcept;
[[nodiscard]] float arc_y_to_unity_world(float arc_y) noexcept;
[[nodiscard]] float unity_world_to_arc_x(float world_x) noexcept;
[[nodiscard]] float unity_world_to_arc_y(float world_y) noexcept;
[[nodiscard]] float lane_to_unity_world_x(float lane) noexcept;
[[nodiscard]] float unity_world_x_to_lane_f(float world_x) noexcept;

[[nodiscard]] float arc_x_to_cocos_world(float arc_x) noexcept;
[[nodiscard]] float arc_y_to_cocos_world(float arc_y) noexcept;
[[nodiscard]] float lane_to_cocos_world_x(float lane) noexcept;
[[nodiscard]] AcVec3 unity_to_cocos_point(const AcVec3& u) noexcept;
[[nodiscard]] AcVec3 cocos_to_unity_point(const AcVec3& c) noexcept;

/* Exact ArcCreate ArcFormula curve interpolation (S/B/Si/So/SiSi/SiSo/SoSi/SoSo) */
[[nodiscard]] float eval_arc_curve_x(float start, float end, float t, AcArcLineType type) noexcept;
[[nodiscard]] float eval_arc_curve_y(float start, float end, float t, AcArcLineType type) noexcept;
[[nodiscard]] AcVec2 eval_arc_xy_at(const AcEvent& arc, int32_t time_ms, bool mirrored) noexcept;
[[nodiscard]] AcVec2 eval_arc_world_xy_unity(const AcEvent& arc, int32_t time_ms, bool mirrored) noexcept;
[[nodiscard]] AcVec2 eval_arc_world_xy_cocos(const AcEvent& arc, int32_t time_ms, bool mirrored) noexcept;

/* Note 3D world position evaluation using unified timeline + shared group space */
[[nodiscard]] AcVec3 eval_tap_world_pos_unity(const AcEvent& tap,
                                              double current_timing_ms,
                                              const AcGroupTimeline& timeline,
                                              const AcGroupSpaceState& space) noexcept;
[[nodiscard]] AcVec3 eval_arctap_world_pos_unity(const AcEvent& parent_arc,
                                                 const AcArcTapItem& arctap,
                                                 double current_timing_ms,
                                                 const AcGroupTimeline& timeline,
                                                 const AcGroupSpaceState& space) noexcept;

/* Column-major 4x4 view-projection -> screen pixel projection (returns false if behind near/w<=0) */
[[nodiscard]] bool project_world_to_screen(const float view_proj_col_major[16],
                                           const AcVec3& world_pos,
                                           float viewport_w,
                                           float viewport_h,
                                           AcVec2& out_screen_px) noexcept;

} // namespace ark_scenecontrol_ext
