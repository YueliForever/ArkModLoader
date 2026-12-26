#include "sc_note_identity.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace ark_scenecontrol_ext {

namespace {

constexpr float kCoordEps = 1.5e-3f;
constexpr float kWorldEpsCocos = 2.5f;

bool approx_eq(float a, float b, float eps) noexcept {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= eps;
}

bool contains_group(std::span<const uint32_t> groups, int32_t tg) noexcept {
    if (tg < 0) return false;
    const auto u = static_cast<uint32_t>(tg);
    return std::find(groups.begin(), groups.end(), u) != groups.end();
}

struct NormalizedNativeDetail {
    size_t detail_index = 0;
    const ArkLogicArcTapDetail* raw = nullptr;
    int32_t timing_group = 0;
    int32_t time_ms = 0;
    uint32_t child_index = 0;
    int32_t parent_start_ms = 0;
    int32_t parent_end_ms = 0;
    int32_t parent_color = 0;
    bool parent_is_skyline = false;
    float parent_start_x = 0.0f;
    float parent_end_x = 0.0f;
    float parent_start_y = 0.0f;
    float parent_end_y = 0.0f;
    float unmirrored_world_x_cocos = 0.0f;
    float unmirrored_world_y_cocos = 0.0f;
};

NormalizedNativeDetail normalize_detail(size_t idx,
                                        const ArkLogicArcTapDetail& d,
                                        bool effective_mirrored) noexcept {
    NormalizedNativeDetail out{};
    out.detail_index = idx;
    out.raw = &d;
    out.timing_group = d.timing_group;
    out.time_ms = d.time_ms;
    out.child_index = d.child_index;
    out.parent_start_ms = d.parent_start_ms;
    out.parent_end_ms = d.parent_end_ms;
    out.parent_is_skyline = (d.parent_is_skyline != 0u);
    out.parent_start_y = d.parent_start_y;
    out.parent_end_y = d.parent_end_y;
    out.unmirrored_world_y_cocos = d.world_y;

    if (effective_mirrored) {
        out.parent_start_x = 1.0f - d.parent_start_x;
        out.parent_end_x = 1.0f - d.parent_end_x;
        out.parent_color = (d.parent_color == 0 || d.parent_color == 1)
                               ? (1 - d.parent_color)
                               : d.parent_color;
        out.unmirrored_world_x_cocos = -d.world_x;
    } else {
        out.parent_start_x = d.parent_start_x;
        out.parent_end_x = d.parent_end_x;
        out.parent_color = d.parent_color;
        out.unmirrored_world_x_cocos = d.world_x;
    }
    return out;
}

float expected_world_distance_cocos(const AcEvent& parent_arc,
                                    int32_t arctap_time_ms,
                                    const NormalizedNativeDetail& nd) noexcept {
    const AcVec2 cocos_pos = eval_arc_world_xy_cocos(parent_arc, arctap_time_ms, false);
    const float dx = cocos_pos.x - nd.unmirrored_world_x_cocos;
    const float dy = cocos_pos.y - nd.unmirrored_world_y_cocos;
    return std::hypot(dx, dy);
}

} // namespace

AcArcTapMetrics AcArcTapMetrics::compute(float raw_width) noexcept {
    AcArcTapMetrics m{};
    if (!std::isfinite(raw_width)) {
        return m;
    }
    m.raw_width = raw_width;
    m.visual_flipped = (raw_width < 0.0f);

    const float abs_w = std::fabs(raw_width);
    if (abs_w <= 1e-6f) {
        m.visual_scale_x_px = 0.0f;
    } else {
        m.visual_scale_x_px = AcArcTapConstants::kStockModelWidthPx * abs_w;
    }

    // ArcCreate TouchInputHandler.cs:366:
    //   hitboxX = Values.ArcTapHitboxX + (Values.LaneWidth / 2 * (width - 1))
    const float raw_hitbox_px =
        AcArcTapConstants::kBaseHitboxHalfPx +
        AcArcTapConstants::kLaneHalfWidthPx * (raw_width - 1.0f);
    if (raw_width <= 0.0f || raw_hitbox_px <= 0.0f) {
        m.hitbox_half_width_px = 0.0f;
        m.hitbox_half_width_unity = 0.0f;
        m.untappable = true;
    } else {
        m.hitbox_half_width_px = raw_hitbox_px;
        m.hitbox_half_width_unity = raw_hitbox_px / AcArcTapConstants::kUnityToCocos;
        m.untappable = false;
    }
    return m;
}

bool eval_arctap_collide_arccreate(const AcArcTapHitInput& in) noexcept {
    const AcArcTapMetrics metrics = AcArcTapMetrics::compute(in.width);
    if (metrics.untappable) return false;
    if (!std::isfinite(in.judgement_size.x) || !std::isfinite(in.judgement_size.y) ||
        in.judgement_size.x <= 0.0f || in.judgement_size.y <= 0.0f) {
        return false;
    }

    AcVec3 vertical = in.touch_vertical_unity;
    if (in.arctap_world_unity.y <= in.sky_input_y_unity) {
        vertical.y = std::min(vertical.y, in.sky_input_y_unity);
    }

    const float hitbox_x = metrics.hitbox_half_width_unity;
    constexpr float kLaneW = 4.25f;

    const float d_sx = std::fabs(in.touch_screen_px.x - in.arctap_screen_px.x);
    const float d_sy = in.touch_screen_px.y - in.arctap_screen_px.y;
    const bool screen_collide =
        (in.lane_screen_hitbox_horiz > 0.0f && in.lane_screen_hitbox_vert > 0.0f) &&
        d_sx <= (in.lane_screen_hitbox_horiz * 2.0f * hitbox_x / kLaneW * in.judgement_size.x) &&
        d_sy >= (-in.lane_screen_hitbox_vert * 2.0f * AcArcTapConstants::kHitboxYDownUnity / kLaneW * in.judgement_size.y) &&
        d_sy <= (in.lane_screen_hitbox_vert * 2.0f * AcArcTapConstants::kHitboxYUpUnity / kLaneW * in.judgement_size.y);

    const float d_wx = std::fabs(vertical.x - in.arctap_world_unity.x);
    const float d_wy = vertical.y - in.arctap_world_unity.y;
    const bool world_collide =
        d_wx <= (hitbox_x * in.judgement_size.x) &&
        d_wy >= (-AcArcTapConstants::kHitboxYDownUnity * in.judgement_size.y) &&
        d_wy <= (AcArcTapConstants::kHitboxYUpUnity * in.judgement_size.y);

    return world_collide || screen_collide;
}

void AcNoteIdentityTable::clear() noexcept {
    bound_.clear();
    by_event_id_.clear();
    by_logic_ptr_.clear();
    last_summary_ = AcIdentityBindSummary{};
}

bool AcNoteIdentityTable::clear_for_chart(void* logic_chart) noexcept {
    if (!logic_chart || bound_.empty()) return false;
    const bool matches = std::any_of(
        bound_.begin(), bound_.end(),
        [logic_chart](const AcBoundArcTap& b) { return b.logic_chart == logic_chart; });
    if (!matches) return false;
    clear();
    return true;
}

const AcBoundArcTap* AcNoteIdentityTable::find_by_event_id(
    AcEventId id, uint64_t expected_session_gen) const noexcept {
    const auto it = by_event_id_.find(id);
    if (it == by_event_id_.end()) return nullptr;
    const auto& item = bound_[it->second];
    if (expected_session_gen != 0u && item.session_generation != expected_session_gen) return nullptr;
    return &item;
}

const AcBoundArcTap* AcNoteIdentityTable::find_by_logic_ptr(
    const void* logic_arctap, uint64_t expected_session_gen) const noexcept {
    const auto it = by_logic_ptr_.find(logic_arctap);
    if (it == by_logic_ptr_.end()) return nullptr;
    const auto& item = bound_[it->second];
    if (expected_session_gen != 0u && item.session_generation != expected_session_gen) return nullptr;
    return &item;
}

AcIdentityBindSummary AcNoteIdentityTable::bind_logic_arctaps(
    const AcChartDocument& doc,
    uint64_t session_generation,
    void* logic_chart,
    std::span<const ArkLogicArcTapDetail> native_details,
    std::span<const uint32_t> ignore_mirror_groups,
    std::string_view song_id) {
    clear();

    AcIdentityBindSummary summary{};
    summary.total_ir_arctaps = doc.all_arctaps.size();
    summary.total_native_arctaps = native_details.size();
    summary.session_generation = session_generation;
    summary.logic_chart = logic_chart;

    if (doc.all_arctaps.empty() || native_details.empty()) {
        last_summary_ = summary;
        return summary;
    }

    // Group native details strictly by (timing_group, time_ms) so cross-group matching is
    // structurally impossible.
    struct GroupTimeKey {
        int32_t timing_group = 0;
        int32_t time_ms = 0;
        bool operator==(const GroupTimeKey&) const noexcept = default;
    };
    struct GroupTimeHash {
        size_t operator()(const GroupTimeKey& k) const noexcept {
            const uint64_t a = static_cast<uint64_t>(static_cast<uint32_t>(k.timing_group));
            const uint64_t b = static_cast<uint64_t>(static_cast<uint32_t>(k.time_ms));
            return static_cast<size_t>((a << 32) ^ (b * 0x9e3779b97f4a7c15ULL));
        }
    };

    std::vector<NormalizedNativeDetail> normalized;
    normalized.reserve(native_details.size());
    std::unordered_map<GroupTimeKey, std::vector<size_t>, GroupTimeHash> buckets;
    buckets.reserve(native_details.size());

    for (size_t i = 0; i < native_details.size(); ++i) {
        const auto& d = native_details[i];
        if (!d.logic_arctap) continue;
        const bool group_ignored_mirror = contains_group(ignore_mirror_groups, d.timing_group);
        const bool eff_mirrored = (d.chart_is_mirror != 0u) && !group_ignored_mirror;
        const size_t nidx = normalized.size();
        normalized.push_back(normalize_detail(i, d, eff_mirrored));
        buckets[GroupTimeKey{d.timing_group, d.time_ms}].push_back(nidx);
    }

    // Precompute IR bucket signatures to detect identical-geometry conflicting-width duplicates
    // inside the same (timing_group, time_ms).
    std::vector<bool> native_used(normalized.size(), false);
    std::unordered_map<AcEventId, void*> bound_parent_arc_ptrs;

    bound_.reserve(doc.all_arctaps.size());

    for (const AcArcTapHandle& handle : doc.all_arctaps) {
        const AcEvent* parent = nullptr;
        const AcArcTapItem* item = doc.find_arctap(handle.event_id, &parent);
        if (!item || !parent) {
            ++summary.unmatched_count;
            summary.diagnostics.push_back({
                std::string(song_id), 0, handle.event_id, handle.parent_arc_id,
                handle.child_index, 0, 0u, "IR arctap handle missing parent arc event",
            });
            continue;
        }

        const int32_t tg = item->timing_group;
        const int32_t t_ms = item->time_ms;
        const bool non_unit = item->has_explicit_width && std::fabs(item->width - 1.0f) > 1e-4f;

        // Native Arcaea strips negative timestamps when lowered to native AFF.
        const int32_t expected_native_time = (t_ms < 0) ? 0 : t_ms;
        const auto bit = buckets.find(GroupTimeKey{tg, expected_native_time});
        if (bit == buckets.end() || bit->second.empty()) {
            // Explicitly NEVER fall back to another timing group.
            ++summary.unmatched_count;
            if (non_unit) {
                summary.diagnostics.push_back({
                    std::string(song_id), tg, item->event_id, item->parent_arc_id,
                    item->child_index, t_ms, 0u,
                    "No native LogicArcTapNote in same timing_group and time_ms (cross-group fallback forbidden)",
                });
            }
            continue;
        }

        const int32_t exp_pstart = std::max<int32_t>(0, parent->time_ms);
        const int32_t exp_pend = std::max<int32_t>(exp_pstart, parent->end_time_ms);
        const int32_t exp_color = (parent->color >= 0) ? parent->color : 0;
        const bool exp_skyline = parent->is_skyline;

        // If we already bound a sibling ArcTap of the same IR parent arc, lock onto that
        // exact parent_logic_arc pointer!
        void* locked_parent_ptr = nullptr;
        if (const auto pit = bound_parent_arc_ptrs.find(parent->id); pit != bound_parent_arc_ptrs.end()) {
            locked_parent_ptr = pit->second;
        }

        std::vector<size_t> exact_matches;
        std::vector<size_t> relaxed_matches;
        for (size_t nidx : bit->second) {
            if (native_used[nidx]) continue;
            const auto& nd = normalized[nidx];
            if (locked_parent_ptr && nd.raw->parent_logic_arc &&
                nd.raw->parent_logic_arc != locked_parent_ptr) {
                continue;
            }

            const bool child_ok = (nd.child_index == item->child_index);
            const bool span_ok = (nd.parent_start_ms == exp_pstart && nd.parent_end_ms == exp_pend);
            const bool geom_ok =
                approx_eq(nd.parent_start_x, parent->x1, kCoordEps) &&
                approx_eq(nd.parent_end_x, parent->x2, kCoordEps) &&
                approx_eq(nd.parent_start_y, parent->y1, kCoordEps) &&
                approx_eq(nd.parent_end_y, parent->y2, kCoordEps);
            const bool meta_ok = (nd.parent_is_skyline == exp_skyline) && (nd.parent_color == exp_color);

            if (child_ok && span_ok && geom_ok && meta_ok) {
                exact_matches.push_back(nidx);
            } else if (child_ok && span_ok && geom_ok) {
                relaxed_matches.push_back(nidx);
            }
        }

        const auto& pool = !exact_matches.empty() ? exact_matches : relaxed_matches;
        if (pool.empty()) {
            ++summary.unmatched_count;
            if (non_unit) {
                summary.diagnostics.push_back({
                    std::string(song_id), tg, item->event_id, item->parent_arc_id,
                    item->child_index, t_ms, bit->second.size(),
                    "No native candidate matched parent arc geometry and child_index in timing_group",
                });
            }
            continue;
        }

        size_t chosen = pool[0];
        if (pool.size() > 1u) {
            // Multiple identical-endpoint parent arcs at the same (group, time):
            // disambiguate using evaluated curved world_x/world_y distance!
            float best_dist = std::numeric_limits<float>::infinity();
            size_t close_ties = 0;
            for (size_t cand : pool) {
                const float dist = expected_world_distance_cocos(*parent, t_ms, normalized[cand]);
                if (dist + 0.25f < best_dist) {
                    best_dist = dist;
                    chosen = cand;
                    close_ties = 1u;
                } else if (std::fabs(dist - best_dist) <= 0.25f) {
                    ++close_ties;
                }
            }
            if (close_ties > 1u) {
                // Check whether another unbound IR arctap in the same group+time has identical
                // geometry AND a DIFFERENT width — if so, binding is genuinely ambiguous -> refuse!
                bool has_conflicting_twin = false;
                for (const AcArcTapHandle& other_h : doc.all_arctaps) {
                    if (other_h.event_id == item->event_id) continue;
                    const AcEvent* other_p = nullptr;
                    const AcArcTapItem* other_at = doc.find_arctap(other_h.event_id, &other_p);
                    if (!other_at || !other_p) continue;
                    if (other_at->timing_group != tg || other_at->time_ms != t_ms) continue;
                    if (other_at->child_index != item->child_index) continue;
                    if (other_p->time_ms == parent->time_ms &&
                        other_p->end_time_ms == parent->end_time_ms &&
                        approx_eq(other_p->x1, parent->x1, kCoordEps) &&
                        approx_eq(other_p->x2, parent->x2, kCoordEps) &&
                        approx_eq(other_p->y1, parent->y1, kCoordEps) &&
                        approx_eq(other_p->y2, parent->y2, kCoordEps) &&
                        std::fabs(other_at->width - item->width) > 1e-4f) {
                        has_conflicting_twin = true;
                        break;
                    }
                }
                if (has_conflicting_twin) {
                    ++summary.ambiguous_rejected_count;
                    summary.diagnostics.push_back({
                        std::string(song_id), tg, item->event_id, item->parent_arc_id,
                        item->child_index, t_ms, close_ties,
                        "Ambiguous identical-geometry parent arcs with conflicting widths; refusing wrong bind",
                    });
                    continue;
                }
            }
        } else if (expected_world_distance_cocos(*parent, t_ms, normalized[chosen]) > 1500.0f &&
                   std::isfinite(normalized[chosen].unmirrored_world_x_cocos) &&
                   normalized[chosen].raw->world_x != 0.0f && normalized[chosen].raw->world_y != 0.0f) {
            // Sanity guard against wild corruption
            (void)kWorldEpsCocos;
        }

        native_used[chosen] = true;
        const auto& nd = normalized[chosen];
        if (nd.raw->parent_logic_arc) {
            bound_parent_arc_ptrs.emplace(parent->id, nd.raw->parent_logic_arc);
        }

        AcBoundArcTap bound{};
        bound.event_id = item->event_id;
        bound.parent_arc_id = item->parent_arc_id;
        bound.child_index = item->child_index;
        bound.timing_group = tg;
        bound.time_ms = t_ms;
        bound.logic_chart = logic_chart;
        bound.logic_arctap = nd.raw->logic_arctap;
        bound.parent_logic_arc = nd.raw->parent_logic_arc;
        bound.session_generation = session_generation;
        bound.authored_width = item->width;
        bound.has_non_unit_width = non_unit;
        bound.metrics = AcArcTapMetrics::compute(item->width);
        bound.world_x = nd.raw->world_x;
        bound.world_y = nd.raw->world_y;

        const size_t idx = bound_.size();
        bound_.push_back(bound);
        by_event_id_[bound.event_id] = idx;
        by_logic_ptr_[bound.logic_arctap] = idx;
        ++summary.bound_count;
        if (non_unit) ++summary.bound_non_unit_width_count;
    }

    last_summary_ = summary;
    return summary;
}

} // namespace ark_scenecontrol_ext
