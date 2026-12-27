#include "sc_chart_timeline.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>

namespace ark_scenecontrol_ext {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr float kHalfPiF = 1.5707963f; // Matches ArcFormula.cs literal 1.5707963f

bool eq_ci(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

float arc_s(float start, float end, float t) noexcept {
    return ((1.0f - t) * start) + (end * t);
}

float arc_o(float start, float end, float t) noexcept {
    return start + ((end - start) * (1.0f - std::cos(kHalfPiF * t)));
}

float arc_i(float start, float end, float t) noexcept {
    return start + ((end - start) * std::sin(kHalfPiF * t));
}

float arc_b(float start, float end, float t) noexcept {
    const float o = 1.0f - t;
    return (o * o * o * start) +
           (3.0f * o * o * t * start) +
           (3.0f * o * t * t * end) +
           (t * t * t * end);
}

} // namespace

// -----------------------------------------------------------------------------
// AcGroupTimeline
// -----------------------------------------------------------------------------

void AcGroupTimeline::build(int32_t group_id, std::vector<AcTimelineSegment> points) {
    group_id_ = group_id;
    segments_ = std::move(points);
    if (segments_.empty()) {
        segments_.push_back(AcTimelineSegment{0, 120.0f, 4.0f, 0.0, kInvalidEventId, 0u});
    }
    std::stable_sort(segments_.begin(), segments_.end(),
                     [](const AcTimelineSegment& a, const AcTimelineSegment& b) noexcept {
                         if (a.time_ms != b.time_ms) return a.time_ms < b.time_ms;
                         return a.source_order < b.source_order;
                     });
    double fp = 0.0;
    for (size_t i = 0; i + 1u < segments_.size(); ++i) {
        segments_[i].floor_position = fp;
        const double dt = static_cast<double>(segments_[i + 1u].time_ms) -
                          static_cast<double>(segments_[i].time_ms);
        fp += static_cast<double>(segments_[i].bpm) * dt;
    }
    segments_.back().floor_position = fp;
}

void AcGroupTimeline::clear() noexcept {
    group_id_ = 0;
    segments_.clear();
}

size_t AcGroupTimeline::active_index_at(double time_ms) const noexcept {
    if (segments_.empty()) return 0u;
    // Matches ArcCreate TimingGroup.Timing.cs: BisectRight(timing, ev => ev.Timing) - 1, clamped >= 0.
    auto it = std::upper_bound(segments_.begin(), segments_.end(), time_ms,
                               [](double t, const AcTimelineSegment& seg) noexcept {
                                   return t < static_cast<double>(seg.time_ms);
                               });
    if (it == segments_.begin()) return 0u;
    return static_cast<size_t>((it - segments_.begin()) - 1);
}

AcTimingSample AcGroupTimeline::sample_at(double time_ms) const noexcept {
    AcTimingSample s{};
    if (segments_.empty()) return s;
    const size_t idx = active_index_at(time_ms);
    const AcTimelineSegment& seg = segments_[idx];
    s.bpm = seg.bpm;
    s.divisor = seg.divisor;
    s.floor_position = seg.floor_position +
                       static_cast<double>(seg.bpm) * (time_ms - static_cast<double>(seg.time_ms));
    s.active_segment_index = idx;
    s.event_id = seg.event_id;
    return s;
}

float AcGroupTimeline::bpm_at(double time_ms) const noexcept {
    return sample_at(time_ms).bpm;
}

float AcGroupTimeline::divisor_at(double time_ms) const noexcept {
    return sample_at(time_ms).divisor;
}

double AcGroupTimeline::floor_position_at(double time_ms) const noexcept {
    return sample_at(time_ms).floor_position;
}

double AcGroupTimeline::floor_position_relative(double target_time_ms,
                                                double reference_time_ms) const noexcept {
    return floor_position_at(target_time_ms) - floor_position_at(reference_time_ms);
}

std::vector<AcFloorTimingSolution> AcGroupTimeline::find_timings_from_floor_position(
    double floor_pos,
    bool include_before_first) const {
    std::vector<AcFloorTimingSolution> solutions;
    if (segments_.empty() || !std::isfinite(floor_pos)) return solutions;

    if (include_before_first) {
        const AcTimelineSegment& first = segments_.front();
        if ((first.bpm > 0.0f && floor_pos < first.floor_position) ||
            (first.bpm < 0.0f && floor_pos > first.floor_position)) {
            const double exact = (floor_pos - first.floor_position) / static_cast<double>(first.bpm) +
                                 static_cast<double>(first.time_ms);
            if (std::isfinite(exact)) {
                solutions.push_back(AcFloorTimingSolution{
                    0u, static_cast<int32_t>(std::llround(exact)), exact});
            }
        }
    }

    for (size_t i = 0; i + 1u < segments_.size(); ++i) {
        const AcTimelineSegment& curr = segments_[i];
        const AcTimelineSegment& next = segments_[i + 1u];
        if (curr.bpm == 0.0f) continue;
        // Matches TimingGroup.Timing.cs:76-87 strictly (both forward & reverse BPM intervals)
        if ((curr.floor_position <= floor_pos && next.floor_position > floor_pos) ||
            (curr.floor_position >= floor_pos && next.floor_position < floor_pos)) {
            const double exact = (floor_pos - curr.floor_position) / static_cast<double>(curr.bpm) +
                                 static_cast<double>(curr.time_ms);
            if (std::isfinite(exact)) {
                solutions.push_back(AcFloorTimingSolution{
                    i, static_cast<int32_t>(std::llround(exact)), exact});
            }
        }
    }

    const AcTimelineSegment& last = segments_.back();
    if ((last.floor_position <= floor_pos && last.bpm > 0.0f) ||
        (last.floor_position >= floor_pos && last.bpm < 0.0f)) {
        const double exact = (floor_pos - last.floor_position) / static_cast<double>(last.bpm) +
                             static_cast<double>(last.time_ms);
        if (std::isfinite(exact)) {
            solutions.push_back(AcFloorTimingSolution{
                segments_.size() - 1u, static_cast<int32_t>(std::llround(exact)), exact});
        }
    }

    return solutions;
}

int32_t AcGroupTimeline::closest_timing_from_floor_position(double floor_pos,
                                                            int32_t current_timing_ms,
                                                            int32_t audio_length_ms) const noexcept {
    if (segments_.empty() || !std::isfinite(floor_pos)) return 0;

    int32_t closest_match = 0;
    int64_t closest_diff = std::numeric_limits<int64_t>::max();

    auto consider = [&](int32_t val) noexcept {
        const int64_t diff = std::llabs(static_cast<int64_t>(val) - static_cast<int64_t>(current_timing_ms));
        if (diff < closest_diff) {
            closest_diff = diff;
            closest_match = val;
        }
    };

    for (size_t i = 0; i + 1u < segments_.size(); ++i) {
        const AcTimelineSegment& curr = segments_[i];
        const AcTimelineSegment& next = segments_[i + 1u];
        if (curr.bpm == 0.0f) continue;
        if ((curr.floor_position <= floor_pos && next.floor_position > floor_pos) ||
            (curr.floor_position >= floor_pos && next.floor_position < floor_pos)) {
            const double exact = std::round((floor_pos - curr.floor_position) / static_cast<double>(curr.bpm)) +
                                 static_cast<double>(curr.time_ms);
            if (std::isfinite(exact)) {
                consider(static_cast<int32_t>(std::clamp(
                    exact,
                    static_cast<double>(std::numeric_limits<int32_t>::min()),
                    static_cast<double>(std::numeric_limits<int32_t>::max()))));
            }
        }
    }

    const AcTimelineSegment& last = segments_.back();
    if ((last.floor_position <= floor_pos && last.bpm > 0.0f) ||
        (last.floor_position >= floor_pos && last.bpm < 0.0f)) {
        const double exact = std::round(((floor_pos - last.floor_position) / static_cast<double>(last.bpm)) +
                                        static_cast<double>(last.time_ms));
        if (std::isfinite(exact)) {
            consider(static_cast<int32_t>(std::clamp(
                exact,
                static_cast<double>(std::numeric_limits<int32_t>::min()),
                static_cast<double>(std::numeric_limits<int32_t>::max()))));
        }
    }

    const int32_t upper = std::max<int32_t>(0, audio_length_ms);
    return std::clamp<int32_t>(closest_match, 0, upper);
}

double AcGroupTimeline::z_to_floor_position(float z_unity,
                                            float drop_rate,
                                            float base_bpm) noexcept {
    if (!std::isfinite(z_unity) || !std::isfinite(drop_rate) || !std::isfinite(base_bpm) ||
        std::fabs(drop_rate) <= 1e-7f) {
        return 0.0;
    }
    return static_cast<double>(z_unity) / static_cast<double>(drop_rate) *
           static_cast<double>(base_bpm) * -1000.0;
}

float AcGroupTimeline::floor_position_to_z(double rel_floor_pos,
                                           float drop_rate,
                                           float base_bpm) noexcept {
    if (!std::isfinite(rel_floor_pos) || !std::isfinite(drop_rate) || !std::isfinite(base_bpm) ||
        std::fabs(base_bpm) <= 1e-7f) {
        return 0.0f;
    }
    return static_cast<float>(rel_floor_pos / static_cast<double>(base_bpm) *
                              static_cast<double>(drop_rate) / -1000.0);
}

// -----------------------------------------------------------------------------
// AcChartTimeline
// -----------------------------------------------------------------------------

void AcChartTimeline::build(const AcChartDocument& doc) {
    clear();
    audio_offset_ms_ = doc.audio_offset;
    density_factor_ = doc.has_density_factor ? doc.density_factor : 1.0f;
    source_fingerprint_ = doc.content_fingerprint;

    int32_t max_gid = 0;
    for (const auto& tg : doc.timing_groups) {
        if (tg.id > max_gid) max_gid = tg.id;
    }
    for (const auto& ev : doc.events) {
        if (ev.kind == AcEventKind::Timing && ev.timing_group > max_gid) {
            max_gid = ev.timing_group;
        }
    }

    const size_t count = static_cast<size_t>(std::max<int32_t>(0, max_gid)) + 1u;
    std::vector<std::vector<AcTimelineSegment>> per_group(count);
    for (const auto& ev : doc.events) {
        if (ev.kind != AcEventKind::Timing) continue;
        if (ev.timing_group < 0 || static_cast<size_t>(ev.timing_group) >= count) continue;
        per_group[static_cast<size_t>(ev.timing_group)].push_back(AcTimelineSegment{
            ev.time_ms,
            ev.bpm,
            ev.beats,
            0.0,
            ev.id,
            ev.origin.source_order,
        });
    }

    groups_.resize(count);
    for (size_t g = 0; g < count; ++g) {
        groups_[g].build(static_cast<int32_t>(g), std::move(per_group[g]));
    }
}

void AcChartTimeline::clear() noexcept {
    audio_offset_ms_ = 0;
    density_factor_ = 1.0f;
    source_fingerprint_ = 0;
    groups_.clear();
}

const AcGroupTimeline* AcChartTimeline::group(int32_t group_id) const noexcept {
    if (groups_.empty()) return nullptr;
    if (group_id < 0 || static_cast<size_t>(group_id) >= groups_.size()) {
        return &groups_[0];
    }
    return &groups_[static_cast<size_t>(group_id)];
}

AcTimingSample AcChartTimeline::sample_at(int32_t group_id, double time_ms) const noexcept {
    if (const auto* g = group(group_id)) return g->sample_at(time_ms);
    return AcTimingSample{};
}

float AcChartTimeline::bpm_at(int32_t group_id, double time_ms) const noexcept {
    return sample_at(group_id, time_ms).bpm;
}

float AcChartTimeline::divisor_at(int32_t group_id, double time_ms) const noexcept {
    return sample_at(group_id, time_ms).divisor;
}

double AcChartTimeline::floor_position_at(int32_t group_id, double time_ms) const noexcept {
    return sample_at(group_id, time_ms).floor_position;
}

// -----------------------------------------------------------------------------
// AcFrameTimeSnapshot
// -----------------------------------------------------------------------------

AcFrameTimeSnapshot AcFrameTimeSnapshot::build(const AcFrameTimeInput& in) noexcept {
    AcFrameTimeSnapshot snap{};
    snap.host_source_ms = std::isfinite(in.host_source_ms) ? in.host_source_ms : 0.0;
    snap.chart_audio_offset_ms = in.chart_audio_offset_ms;
    snap.global_offset_ms = in.global_offset_ms;
    snap.playback_rate = (std::isfinite(in.playback_rate) && in.playback_rate > 0.0f)
                             ? in.playback_rate
                             : 1.0f;
    snap.paused = in.paused;
    snap.discontinuity = in.discontinuity;
    snap.mirrored = in.mirrored;

    double canonical = snap.host_source_ms;
    // The timing service may scale the device offset at non-unity rates.
    // Its policy is not in the frame snapshot. Keep host time if ambiguous.
    const bool known_origin = in.global_offset_ms == 0 || std::fabs(snap.playback_rate - 1.0f) < 1e-4f;
    if (known_origin && !in.paused && !in.discontinuity && in.has_dsp_ms && std::isfinite(in.dsp_stream_ms)) {
        const double dsp_chart_ms = in.dsp_stream_ms - in.chart_audio_offset_ms - in.global_offset_ms;
        const double delta = dsp_chart_ms - snap.host_source_ms;
        const double max_corr = (std::isfinite(in.dsp_max_correction_ms) && in.dsp_max_correction_ms > 0.0)
                                    ? in.dsp_max_correction_ms
                                    : 15.0;
        if (std::fabs(delta) <= max_corr) {
            canonical = dsp_chart_ms;
            snap.dsp_applied = true;
            snap.dsp_delta_ms = delta;
        }
    }

    snap.canonical_chart_ms = canonical;
    snap.audio_track_ms = canonical + static_cast<double>(in.chart_audio_offset_ms);
    return snap;
}

int32_t AcFrameTimeSnapshot::chart_timing_i32() const noexcept {
    const double rounded = std::round(canonical_chart_ms);
    if (rounded <= static_cast<double>(std::numeric_limits<int32_t>::min())) {
        return std::numeric_limits<int32_t>::min();
    }
    if (rounded >= static_cast<double>(std::numeric_limits<int32_t>::max())) {
        return std::numeric_limits<int32_t>::max();
    }
    return static_cast<int32_t>(rounded);
}

// -----------------------------------------------------------------------------
// Unified Spatial Coordinates, Curves, Group Space & Projection
// -----------------------------------------------------------------------------

AcArcLineType parse_arc_line_type(std::string_view easing) noexcept {
    if (eq_ci(easing, "b")) return AcArcLineType::B;
    if (eq_ci(easing, "si")) return AcArcLineType::Si;
    if (eq_ci(easing, "so")) return AcArcLineType::So;
    if (eq_ci(easing, "sisi")) return AcArcLineType::SiSi;
    if (eq_ci(easing, "siso")) return AcArcLineType::SiSo;
    if (eq_ci(easing, "sosi")) return AcArcLineType::SoSi;
    if (eq_ci(easing, "soso")) return AcArcLineType::SoSo;
    return AcArcLineType::S;
}

float arc_x_to_unity_world(float arc_x) noexcept {
    return (-kAceUnityLaneWidth * 2.0f * arc_x) + kAceUnityLaneWidth;
}

float arc_y_to_unity_world(float arc_y) noexcept {
    return kAceUnityArcY0 + ((kAceUnityArcY1 - kAceUnityArcY0) * arc_y);
}

float unity_world_to_arc_x(float world_x) noexcept {
    return (world_x - kAceUnityLaneWidth) / (-kAceUnityLaneWidth * 2.0f);
}

float unity_world_to_arc_y(float world_y) noexcept {
    return (world_y - kAceUnityArcY0) / (kAceUnityArcY1 - kAceUnityArcY0);
}

float lane_to_unity_world_x(float lane) noexcept {
    return (-kAceUnityLaneWidth * lane) + (kAceUnityLaneWidth * 2.5f);
}

float unity_world_x_to_lane_f(float world_x) noexcept {
    return (world_x - (kAceUnityLaneWidth * 2.5f)) / -kAceUnityLaneWidth;
}

float arc_x_to_cocos_world(float arc_x) noexcept {
    return -arc_x_to_unity_world(arc_x) * kAceUnityToCocosScale;
}

float arc_y_to_cocos_world(float arc_y) noexcept {
    return arc_y_to_unity_world(arc_y) * kAceUnityToCocosScale;
}

float lane_to_cocos_world_x(float lane) noexcept {
    return -lane_to_unity_world_x(lane) * kAceUnityToCocosScale;
}

AcVec3 unity_to_cocos_point(const AcVec3& u) noexcept {
    return AcVec3{
        -u.x * kAceUnityToCocosScale,
        u.y * kAceUnityToCocosScale,
        -u.z * kAceUnityToCocosScale,
    };
}

AcVec3 cocos_to_unity_point(const AcVec3& c) noexcept {
    const float inv = 1.0f / kAceUnityToCocosScale;
    return AcVec3{-c.x * inv, c.y * inv, -c.z * inv};
}

float eval_arc_curve_x(float start, float end, float t, AcArcLineType type) noexcept {
    switch (type) {
        case AcArcLineType::B:
            return arc_b(start, end, t);
        case AcArcLineType::Si:
        case AcArcLineType::SiSi:
        case AcArcLineType::SiSo:
            return arc_i(start, end, t);
        case AcArcLineType::So:
        case AcArcLineType::SoSi:
        case AcArcLineType::SoSo:
            return arc_o(start, end, t);
        case AcArcLineType::S:
        default:
            return arc_s(start, end, t);
    }
}

float eval_arc_curve_y(float start, float end, float t, AcArcLineType type) noexcept {
    switch (type) {
        case AcArcLineType::B:
            return arc_b(start, end, t);
        case AcArcLineType::SiSi:
        case AcArcLineType::SoSi:
            return arc_i(start, end, t);
        case AcArcLineType::SiSo:
        case AcArcLineType::SoSo:
            return arc_o(start, end, t);
        case AcArcLineType::S:
        case AcArcLineType::Si:
        case AcArcLineType::So:
        default:
            return arc_s(start, end, t);
    }
}

AcVec2 eval_arc_xy_at(const AcEvent& arc, int32_t time_ms, bool mirrored) noexcept {
    const float x1 = mirrored ? (1.0f - arc.x1) : arc.x1;
    const float x2 = mirrored ? (1.0f - arc.x2) : arc.x2;
    if (arc.end_time_ms == arc.time_ms) {
        return (time_ms <= arc.time_ms) ? AcVec2{x1, arc.y1} : AcVec2{x2, arc.y2};
    }
    const float denom = static_cast<float>(arc.end_time_ms - arc.time_ms);
    const float p = std::clamp(static_cast<float>(time_ms - arc.time_ms) / denom, 0.0f, 1.0f);
    const AcArcLineType type = parse_arc_line_type(arc.easing);
    return AcVec2{
        eval_arc_curve_x(x1, x2, p, type),
        eval_arc_curve_y(arc.y1, arc.y2, p, type),
    };
}

AcVec2 eval_arc_world_xy_unity(const AcEvent& arc, int32_t time_ms, bool mirrored) noexcept {
    const AcVec2 xy = eval_arc_xy_at(arc, time_ms, mirrored);
    return AcVec2{arc_x_to_unity_world(xy.x), arc_y_to_unity_world(xy.y)};
}

AcVec2 eval_arc_world_xy_cocos(const AcEvent& arc, int32_t time_ms, bool mirrored) noexcept {
    const AcVec2 xy = eval_arc_xy_at(arc, time_ms, mirrored);
    return AcVec2{arc_x_to_cocos_world(xy.x), arc_y_to_cocos_world(xy.y)};
}

AcVec3 AcGroupSpaceState::fall_direction_unity() const noexcept {
    // Matches ArcCreate GroupProperties.cs:139-151 exactly
    const double angle_xf = (90.0 - static_cast<double>(angle_x_deg)) * kDegToRad;
    const double angle_yf = static_cast<double>(angle_y_deg) * (mirror_active ? -1.0 : 1.0) * kDegToRad;
    const double sin_x = std::sin(angle_xf);
    const double cos_x = std::cos(angle_xf);
    const double sin_y = std::sin(angle_yf);
    const double cos_y = std::cos(angle_yf);
    return AcVec3{
        static_cast<float>(sin_x * sin_y),
        static_cast<float>(-cos_x),
        static_cast<float>(sin_x * cos_y),
    };
}

AcVec3 AcGroupSpaceState::transform_point_unity(const AcVec3& local_unity) const noexcept {
    const auto& m = group_matrix_unity;
    return AcVec3{
        m[0] * local_unity.x + m[4] * local_unity.y + m[8]  * local_unity.z + m[12],
        m[1] * local_unity.x + m[5] * local_unity.y + m[9]  * local_unity.z + m[13],
        m[2] * local_unity.x + m[6] * local_unity.y + m[10] * local_unity.z + m[14],
    };
}

AcVec3 eval_tap_world_pos_unity(const AcEvent& tap,
                                double current_timing_ms,
                                const AcGroupTimeline& timeline,
                                const AcGroupSpaceState& space) noexcept {
    const double rel_fp = timeline.floor_position_relative(
        static_cast<double>(tap.time_ms), current_timing_ms);
    const float z = AcGroupTimeline::floor_position_to_z(rel_fp, space.effective_drop_rate, space.base_bpm);
    const float lane = space.effective_mirror() ? (5.0f - tap.lane) : tap.lane;
    const AcVec3 fall = space.fall_direction_unity();
    const AcVec3 local{
        fall.x * z + lane_to_unity_world_x(lane),
        fall.y * z,
        fall.z * z,
    };
    return space.transform_point_unity(local);
}

AcVec3 eval_arctap_world_pos_unity(const AcEvent& parent_arc,
                                   const AcArcTapItem& arctap,
                                   double current_timing_ms,
                                   const AcGroupTimeline& timeline,
                                   const AcGroupSpaceState& space) noexcept {
    const double rel_fp = timeline.floor_position_relative(
        static_cast<double>(arctap.time_ms), current_timing_ms);
    const float z = AcGroupTimeline::floor_position_to_z(rel_fp, space.effective_drop_rate, space.base_bpm);
    const AcVec2 xy = eval_arc_world_xy_unity(parent_arc, arctap.time_ms, space.effective_mirror());
    const AcVec3 fall = space.fall_direction_unity();
    const AcVec3 local{
        fall.x * z + xy.x,
        fall.y * z + xy.y,
        fall.z * z,
    };
    return space.transform_point_unity(local);
}

bool project_world_to_screen(const float vp[16],
                             const AcVec3& world_pos,
                             float viewport_w,
                             float viewport_h,
                             AcVec2& out_screen_px) noexcept {
    if (!vp || viewport_w <= 0.0f || viewport_h <= 0.0f) return false;
    const float cx = vp[0] * world_pos.x + vp[4] * world_pos.y + vp[8]  * world_pos.z + vp[12];
    const float cy = vp[1] * world_pos.x + vp[5] * world_pos.y + vp[9]  * world_pos.z + vp[13];
    const float cw = vp[3] * world_pos.x + vp[7] * world_pos.y + vp[11] * world_pos.z + vp[15];
    if (!std::isfinite(cw) || cw <= 1e-6f) return false;
    const float ndc_x = cx / cw;
    const float ndc_y = cy / cw;
    if (!std::isfinite(ndc_x) || !std::isfinite(ndc_y)) return false;
    out_screen_px.x = (ndc_x * 0.5f + 0.5f) * viewport_w;
    out_screen_px.y = (ndc_y * 0.5f + 0.5f) * viewport_h;
    return true;
}

} // namespace ark_scenecontrol_ext
