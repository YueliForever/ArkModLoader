#include "sc_judgement_model.hpp"

#include "sc_note_identity.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace ark_scenecontrol_ext {

namespace {

constexpr float kArcChainEps = 1e-3f;

bool approx_f(float a, float b, float eps = kArcChainEps) noexcept {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= eps;
}

bool is_miss_kind(ArkJudgementKind k) noexcept {
    return k == ARK_JUDGEMENT_MISS_EARLY || k == ARK_JUDGEMENT_MISS_LATE ||
           k == ARK_JUDGEMENT_MISS_MAPPED;
}

bool is_good_kind(ArkJudgementKind k) noexcept {
    return k == ARK_JUDGEMENT_GOOD_EARLY || k == ARK_JUDGEMENT_GOOD_LATE ||
           k == ARK_JUDGEMENT_GOOD_MAPPED;
}

constexpr uint8_t kConsRender = static_cast<uint8_t>(AcGroupPropConsumerMask::Render);
constexpr uint8_t kConsJudge  = static_cast<uint8_t>(AcGroupPropConsumerMask::Judgement);
constexpr uint8_t kConsTime   = static_cast<uint8_t>(AcGroupPropConsumerMask::Timeline);
constexpr uint8_t kConsBuild  = static_cast<uint8_t>(AcGroupPropConsumerMask::Build);

constexpr std::array<AcGroupPropertyOwnerEntry, 26> kOwnershipTable{{
    {"name",              AcGroupPropWriteOwner::AffStaticOnly,            kConsBuild,                 "AcChartDocument"},
    {"file",              AcGroupPropWriteOwner::AffStaticOnly,            kConsBuild,                 "AcChartDocument"},
    {"editable",          AcGroupPropWriteOwner::AffStaticOnly,            kConsBuild,                 "AcChartDocument"},
    {"side",              AcGroupPropWriteOwner::AffStaticOnly,            kConsRender,                "ScNoteGroupAdapter"},
    {"noinput",           AcGroupPropWriteOwner::AffStaticOnly,            kConsJudge | kConsRender,   "ScInputJudgeAdapter"},
    {"noclip",            AcGroupPropWriteOwner::AffStaticOnly,            kConsJudge | kConsRender,   "ScInputJudgeAdapter"},
    {"noheightindicator", AcGroupPropWriteOwner::AffStaticOnly,            kConsRender,                "ScNoteGroupAdapter"},
    {"nohead",            AcGroupPropWriteOwner::AffStaticOnly,            kConsRender,                "ScNoteGroupAdapter"},
    {"noshadow",          AcGroupPropWriteOwner::AffStaticOnly,            kConsRender,                "ScNoteGroupAdapter"},
    {"noarccap",          AcGroupPropWriteOwner::AffStaticOnly,            kConsRender,                "ScNoteGroupAdapter"},
    {"noconnection",      AcGroupPropWriteOwner::AffStaticOnly,            kConsRender,                "ScNoteGroupAdapter"},
    {"fadingholds",       AcGroupPropWriteOwner::AffStaticOnly,            kConsRender,                "ScNoteGroupAdapter"},
    {"ignoremirror",      AcGroupPropWriteOwner::AffStaticOnly,            kConsBuild | kConsJudge,    "ScInputJudgeAdapter"},
    {"autoplay",          AcGroupPropWriteOwner::AffStaticOnly,            kConsJudge,                 "ScInputJudgeAdapter"},
    {"earlyjudge",        AcGroupPropWriteOwner::AffStaticOnly,            kConsJudge,                 "ScInputJudgeAdapter"},
    {"sloppyjudge",       AcGroupPropWriteOwner::AffStaticOnly,            kConsJudge,                 "ScInputJudgeAdapter"},
    {"arcresolution",     AcGroupPropWriteOwner::AffStaticOnly,            kConsBuild | kConsRender,   "AcChartDocument"},
    {"judgemap",          AcGroupPropWriteOwner::AffStaticOnly,            kConsJudge,                 "ScInputJudgeAdapter"},
    {"anglex",            AcGroupPropWriteOwner::AffPlusScAdditive,        kConsRender,                "ScNoteGroupAdapter"},
    {"angley",            AcGroupPropWriteOwner::AffPlusScAdditive,        kConsRender,                "ScNoteGroupAdapter"},
    {"judgeoffset",       AcGroupPropWriteOwner::AffPlusScAdditive,        kConsJudge,                 "ScInputJudgeAdapter"},
    {"judgesize",         AcGroupPropWriteOwner::AffTimesScMultiplicative, kConsJudge,                 "ScInputJudgeAdapter"},
    {"droprate",          AcGroupPropWriteOwner::AffOverridesSc,           kConsTime | kConsRender,    "ScNoteGroupAdapter"},
    {"color",             AcGroupPropWriteOwner::ScDynamicOnly,            kConsRender,                "ScNoteGroupAdapter"},
    {"group_matrix",      AcGroupPropWriteOwner::ScDynamicOnly,            kConsRender,                "ScNoteGroupAdapter"},
    {"visible",           AcGroupPropWriteOwner::ScDynamicOnly,            kConsRender,                "ScNoteGroupAdapter"},
}};

} // namespace

std::span<const AcGroupPropertyOwnerEntry> group_property_ownership_table() noexcept {
    return kOwnershipTable;
}

AcEffectiveGroupProps AcEffectiveGroupProps::synthesize(
    const AcTimingGroup& group,
    const AcScDynamicGroupOverride& dyn,
    float global_drop_rate) noexcept {
    AcEffectiveGroupProps out{};
    out.group_id = group.id;
    const auto& p = group.props;

    out.no_input = p.no_input;
    out.no_clip = p.no_clip;
    out.no_height_indicator = p.no_height_indicator;
    out.no_head = p.no_head;
    out.no_shadow = p.no_shadow;
    out.no_arc_cap = p.no_arc_cap;
    out.no_connection = p.no_connection;
    out.fading_holds = p.fading_holds;
    out.ignore_mirror = p.ignore_mirror;
    out.autoplay = p.autoplay;
    out.early_judge = p.early_judge;
    out.sloppy_judge = p.sloppy_judge;
    out.visible = dyn.visible;
    out.arc_resolution = (p.has_arc_resolution && std::isfinite(p.arc_resolution) && p.arc_resolution > 0.0f)
                             ? p.arc_resolution
                             : 1.0f;

    // ArcCreate GroupProperties.cs:104-114: AFF DropRate wins over DropRateSC.
    if (p.has_drop_rate && std::isfinite(p.drop_rate)) {
        out.effective_drop_rate = p.drop_rate;
    } else if (dyn.has_sc_drop_rate && std::isfinite(dyn.sc_drop_rate)) {
        out.effective_drop_rate = dyn.sc_drop_rate;
    } else {
        out.effective_drop_rate = std::isfinite(global_drop_rate) ? global_drop_rate : kDefaultDropRate;
    }

    out.effective_angle_x_deg =
        (p.has_angle_x ? p.angle_x : 0.0f) + (std::isfinite(dyn.sc_angle_x) ? dyn.sc_angle_x : 0.0f);
    out.effective_angle_y_deg =
        (p.has_angle_y ? p.angle_y : 0.0f) + (std::isfinite(dyn.sc_angle_y) ? dyn.sc_angle_y : 0.0f);

    out.judge_offset_unity = AcVec3{
        (p.has_judge_offset ? p.judge_offset_x : 0.0f) + dyn.sc_judge_offset[0],
        (p.has_judge_offset ? p.judge_offset_y : 0.0f) + dyn.sc_judge_offset[1],
        (p.has_judge_offset ? p.judge_offset_z : 0.0f) + dyn.sc_judge_offset[2],
    };
    const float sx = (p.has_judge_size ? p.judge_size_x : 1.0f) * dyn.sc_judge_size[0];
    const float sy = (p.has_judge_size ? p.judge_size_y : 1.0f) * dyn.sc_judge_size[1];
    out.judge_size = AcVec2{
        (std::isfinite(sx) && sx >= 0.0f) ? sx : 1.0f,
        (std::isfinite(sy) && sy >= 0.0f) ? sy : 1.0f,
    };

    for (const auto& [from_s, to_s] : p.judge_map) {
        (void)ScInputJudgeAdapter::apply_judge_map_entry(from_s, to_s, out.result_map.data());
    }
    return out;
}

ArkJudgementKind AcEffectiveGroupProps::map_judgement_result(
    ArkJudgementKind raw, bool global_autoplay) const noexcept {
    // ArcCreate GroupProperties.cs:200-206: Autoplay always forces Max before JudgementMaps.
    if (global_autoplay || autoplay) {
        return ARK_JUDGEMENT_MAX;
    }
    const uint32_t idx = static_cast<uint32_t>(raw);
    if (idx >= 7u) return raw;
    const uint8_t mapped = result_map[idx];
    if (mapped <= static_cast<uint8_t>(ARK_JUDGEMENT_MISS_MAPPED)) {
        return static_cast<ArkJudgementKind>(mapped);
    }
    return raw;
}

std::unordered_set<AcEventId> identify_first_arcs_of_groups(const AcChartDocument& doc) {
    std::vector<const AcEvent*> solid_arcs;
    for (const auto& ev : doc.events) {
        if (ev.kind == AcEventKind::Arc && !ev.is_skyline) {
            solid_arcs.push_back(&ev);
        }
    }

    std::unordered_set<AcEventId> first_arcs;
    first_arcs.reserve(solid_arcs.size());

    for (const AcEvent* cur : solid_arcs) {
        bool has_predecessor = false;
        for (const AcEvent* prev : solid_arcs) {
            if (prev == cur) continue;
            if (prev->timing_group != cur->timing_group || prev->color != cur->color) continue;
            if (prev->end_time_ms == cur->time_ms &&
                approx_f(prev->x2, cur->x1) &&
                approx_f(prev->y2, cur->y1)) {
                has_predecessor = true;
                break;
            }
        }
        if (!has_predecessor) {
            first_arcs.insert(cur->id);
        }
    }
    return first_arcs;
}

AcLongNoteJudgePlan compute_hold_judge_plan(const AcEvent& hold,
                                            double bpm_at_start,
                                            double timing_point_density) {
    AcLongNoteJudgePlan plan{};
    const int32_t duration = hold.end_time_ms - hold.time_ms;
    if (duration <= 0 || !std::isfinite(bpm_at_start) || bpm_at_start == 0.0 ||
        !std::isfinite(timing_point_density) || timing_point_density <= 0.0) {
        plan.first_judge_time = std::numeric_limits<double>::max();
        plan.time_increment = std::numeric_limits<double>::max();
        return plan;
    }

    // ArcCreate Hold.cs:66-82
    const double abs_bpm = std::fabs(bpm_at_start);
    const double time_inc = (abs_bpm >= 255.0 ? 60000.0 : 30000.0) / abs_bpm / timing_point_density;
    plan.time_increment = time_inc;

    const int32_t count = static_cast<int32_t>(static_cast<double>(duration) / time_inc);
    if (count <= 1) {
        plan.total_combo = 1;
        plan.first_judge_time = static_cast<double>(hold.time_ms);
        // Hold.cs:296-308 special handling for 1-combo hold
        AcJudgePointWindow w{};
        w.combo_index = 0;
        w.start_at_ms = static_cast<int32_t>(static_cast<double>(hold.time_ms) - time_inc);
        w.expire_at_ms = hold.time_ms + (duration / 2);
        w.auto_at_ms = hold.time_ms;
        plan.windows.push_back(w);
    } else {
        plan.total_combo = count - 1;
        plan.first_judge_time = static_cast<double>(hold.time_ms) + time_inc;
        const double clamped_inc = std::min(time_inc, static_cast<double>(AcJudgementEngine::kLongNoteMaxJudgeWindowMs));
        plan.windows.reserve(static_cast<size_t>(plan.total_combo));
        for (int32_t t = 0; t < plan.total_combo; ++t) {
            const int32_t timing = static_cast<int32_t>(std::llround(plan.first_judge_time + t * time_inc));
            AcJudgePointWindow w{};
            w.combo_index = static_cast<uint32_t>(t);
            w.start_at_ms = timing;
            w.expire_at_ms = timing + static_cast<int32_t>(2.0 * clamped_inc);
            w.auto_at_ms = timing;
            plan.windows.push_back(w);
        }
    }
    return plan;
}

AcLongNoteJudgePlan compute_arc_judge_plan(const AcEvent& arc,
                                           double bpm_at_start,
                                           bool is_first_arc_of_group,
                                           bool early_judge,
                                           double timing_point_density) {
    AcLongNoteJudgePlan plan{};
    plan.is_first_arc_of_group = is_first_arc_of_group;
    const int32_t duration = arc.end_time_ms - arc.time_ms;
    if (arc.is_skyline || duration <= 0 || !std::isfinite(bpm_at_start) || bpm_at_start == 0.0 ||
        !std::isfinite(timing_point_density) || timing_point_density <= 0.0) {
        plan.first_judge_time = std::numeric_limits<double>::max();
        plan.time_increment = std::numeric_limits<double>::max();
        return plan;
    }

    // ArcCreate Arc.Judgement.cs:48-62
    const double abs_bpm = std::fabs(bpm_at_start);
    const double time_inc = (abs_bpm >= 255.0 ? 60000.0 : 30000.0) / abs_bpm / timing_point_density;
    plan.time_increment = time_inc;

    const int32_t total_combo = static_cast<int32_t>(static_cast<double>(duration) / time_inc);
    const int32_t combo_modifier = (is_first_arc_of_group ? 0 : 1) ^ 1;
    if (total_combo <= combo_modifier) {
        plan.total_combo = 1;
        plan.first_judge_time = static_cast<double>(arc.time_ms + (duration / 2));
    } else {
        plan.total_combo = total_combo - combo_modifier;
        plan.first_judge_time = static_cast<double>(arc.time_ms) + (combo_modifier * time_inc);
    }

    // ArcCreate Arc.Judgement.cs:136-154
    const bool x_changes = !approx_f(arc.x1, arc.x2, 1e-5f);
    plan.windows.reserve(static_cast<size_t>(plan.total_combo));
    for (int32_t t = 0; t < plan.total_combo; ++t) {
        const int32_t timing = static_cast<int32_t>(std::llround(static_cast<double>(arc.time_ms) + t * time_inc));
        const int32_t start_timing = (early_judge && t == 0)
                                         ? (timing - AcJudgementEngine::kPerfectJudgeWindowMs)
                                         : timing;
        double inc = std::min(time_inc, static_cast<double>(AcJudgementEngine::kLongNoteMaxJudgeWindowMs));
        if (x_changes && t == 0) {
            inc = std::min(time_inc * 0.25, static_cast<double>(AcJudgementEngine::kLongNoteMaxJudgeWindowMs));
        }
        const int32_t late_timing = static_cast<int32_t>(std::llround(plan.first_judge_time + (t + 2) * inc));
        AcJudgePointWindow w{};
        w.combo_index = static_cast<uint32_t>(t);
        w.start_at_ms = start_timing;
        w.expire_at_ms = late_timing;
        w.auto_at_ms = timing;
        plan.windows.push_back(w);
    }
    return plan;
}

ArkJudgementKind AcJudgementEngine::classify_offset(int32_t offset_ms) noexcept {
    const int32_t abs_off = std::abs(offset_ms);
    if (abs_off <= kMaxJudgeWindowMs) return ARK_JUDGEMENT_MAX;
    if (abs_off <= kPerfectJudgeWindowMs) {
        return offset_ms < 0 ? ARK_JUDGEMENT_PERFECT_EARLY : ARK_JUDGEMENT_PERFECT_LATE;
    }
    if (abs_off <= kGoodJudgeWindowMs) {
        return offset_ms < 0 ? ARK_JUDGEMENT_GOOD_EARLY : ARK_JUDGEMENT_GOOD_LATE;
    }
    return offset_ms < 0 ? ARK_JUDGEMENT_MISS_EARLY : ARK_JUDGEMENT_MISS_LATE;
}

void AcJudgementEngine::load_chart(const AcChartDocument& doc,
                                   const AcChartTimeline& timeline,
                                   bool global_autoplay,
                                   bool mirror,
                                   float global_drop_rate,
                                   std::span<const AcScDynamicGroupOverride> dyn_overrides) {
    global_autoplay_ = global_autoplay;
    mirror_ = mirror;
    paused_ = false;
    group_props_.clear();
    entries_.clear();
    hold_unlocked_.clear();
    feedbacks_.clear();
    score_ = AcScoreSnapshot{};

    int32_t max_gid = 0;
    for (const auto& tg : doc.timing_groups) {
        max_gid = std::max(max_gid, tg.id);
    }
    group_props_.resize(static_cast<size_t>(max_gid) + 1u);
    for (const auto& tg : doc.timing_groups) {
        if (tg.id < 0) continue;
        const auto uid = static_cast<size_t>(tg.id);
        const AcScDynamicGroupOverride dyn =
            (uid < dyn_overrides.size()) ? dyn_overrides[uid] : AcScDynamicGroupOverride{};
        group_props_[uid] = AcEffectiveGroupProps::synthesize(tg, dyn, global_drop_rate);
    }

    const auto first_arcs = identify_first_arcs_of_groups(doc);
    const double density = (doc.has_density_factor && doc.density_factor > 0.0f)
                               ? static_cast<double>(doc.density_factor)
                               : 1.0;

    for (const auto& ev : doc.events) {
        const auto* gp = group_props(ev.timing_group);
        if (gp && gp->no_input) {
            continue; // noinput groups contribute 0 combo, 0 judge requests, 0 score!
        }
        const bool eff_mirror = mirror_ && !(gp && gp->ignore_mirror);

        if (ev.kind == AcEventKind::Tap) {
            const float eff_lane = eff_mirror ? (5.0f - ev.lane) : ev.lane;
            JudgeEntry e{};
            e.kind = EntryKind::Tap;
            e.event_id = ev.id;
            e.timing_group = ev.timing_group;
            e.start_at_ms = ev.time_ms - kMissJudgeWindowMs;
            e.expire_at_ms = ev.time_ms + kMissJudgeWindowMs;
            e.auto_at_ms = ev.time_ms;
            e.note_end_ms = ev.time_ms;
            e.lane = eff_lane;
            e.base_world_unity = AcVec3{lane_to_unity_world_x(eff_lane), 0.0f, 0.0f};
            entries_.push_back(e);
        } else if (ev.kind == AcEventKind::Hold) {
            const float eff_lane = eff_mirror ? (5.0f - ev.lane) : ev.lane;
            const double bpm = static_cast<double>(timeline.bpm_at(ev.timing_group, static_cast<double>(ev.time_ms)));
            const auto plan = compute_hold_judge_plan(ev, bpm, density);
            hold_unlocked_[ev.id] = false;
            for (const auto& w : plan.windows) {
                JudgeEntry e{};
                e.kind = EntryKind::HoldPoint;
                e.event_id = ev.id;
                e.point_index = w.combo_index;
                e.timing_group = ev.timing_group;
                e.start_at_ms = w.start_at_ms;
                e.expire_at_ms = w.expire_at_ms;
                e.auto_at_ms = w.auto_at_ms;
                e.note_end_ms = ev.end_time_ms;
                e.lane = eff_lane;
                e.base_world_unity = AcVec3{lane_to_unity_world_x(eff_lane), 0.0f, 0.0f};
                entries_.push_back(e);
            }
        } else if (ev.kind == AcEventKind::Arc) {
            if (!ev.is_skyline) {
                const double bpm = static_cast<double>(timeline.bpm_at(ev.timing_group, static_cast<double>(ev.time_ms)));
                const bool is_first = first_arcs.contains(ev.id);
                const bool early = gp && gp->early_judge;
                const auto plan = compute_arc_judge_plan(ev, bpm, is_first, early, density);
                for (const auto& w : plan.windows) {
                    const AcVec2 wxy = eval_arc_world_xy_unity(ev, w.auto_at_ms, eff_mirror);
                    JudgeEntry e{};
                    e.kind = EntryKind::ArcPoint;
                    e.event_id = ev.id;
                    e.point_index = w.combo_index;
                    e.timing_group = ev.timing_group;
                    e.start_at_ms = w.start_at_ms;
                    e.expire_at_ms = w.expire_at_ms;
                    e.auto_at_ms = w.auto_at_ms;
                    e.note_end_ms = ev.end_time_ms;
                    e.base_world_unity = AcVec3{wxy.x, wxy.y, 0.0f};
                    entries_.push_back(e);
                }
            }
            for (const auto& at : ev.arctap_items) {
                const AcVec2 wxy = eval_arc_world_xy_unity(ev, at.time_ms, eff_mirror);
                JudgeEntry e{};
                e.kind = EntryKind::ArcTap;
                e.event_id = at.event_id;
                e.point_index = at.child_index;
                e.timing_group = at.timing_group;
                e.start_at_ms = at.time_ms - kMissJudgeWindowMs;
                e.expire_at_ms = at.time_ms + kMissJudgeWindowMs;
                e.auto_at_ms = at.time_ms;
                e.note_end_ms = at.time_ms;
                e.width = at.width;
                e.base_world_unity = AcVec3{wxy.x, wxy.y, 0.0f};
                entries_.push_back(e);
            }
        }
    }

    std::stable_sort(entries_.begin(), entries_.end(), [](const JudgeEntry& a, const JudgeEntry& b) {
        if (a.auto_at_ms != b.auto_at_ms) return a.auto_at_ms < b.auto_at_ms;
        if (a.event_id != b.event_id) return a.event_id < b.event_id;
        return a.point_index < b.point_index;
    });

    score_.total_note_count = static_cast<int32_t>(entries_.size());
}

const AcEffectiveGroupProps* AcJudgementEngine::group_props(int32_t group_id) const noexcept {
    if (group_id < 0 || static_cast<size_t>(group_id) >= group_props_.size()) return nullptr;
    return &group_props_[static_cast<size_t>(group_id)];
}

void AcJudgementEngine::reset_to(int32_t target_ms,
                                 JudgementHistoryBuffer* history,
                                 ark_scenecontrol::ScGraph* graph) {
    paused_ = false;
    feedbacks_.clear();
    for (auto& kv : hold_unlocked_) kv.second = false;

    const int32_t total = score_.total_note_count;
    score_ = AcScoreSnapshot{};
    score_.total_note_count = total;

    int32_t prior_combo = 0;
    for (auto& e : entries_) {
        if (e.auto_at_ms < target_ms) {
            e.settled = true;
            ++prior_combo;
        } else {
            e.settled = false;
        }
    }
    if (prior_combo > 0 && total > 0) {
        const double spn = kMaxScore / static_cast<double>(total);
        score_.current_combo = prior_combo;
        score_.max_combo = prior_combo;
        score_.raw_score_total = (spn + 1.0) * prior_combo;
        score_.current_score = static_cast<int32_t>(std::llround(score_.raw_score_total));
        score_.judge_counts[ARK_JUDGEMENT_MAX] = prior_combo;
    }
    if (history) {
        if (target_ms <= 0) {
            history->clear();
        } else {
            (void)history->truncate_to(target_ms);
        }
    }
    if (graph) {
        graph->reset_triggers();
    }
}

void AcJudgementEngine::settle_entry(JudgeEntry& e,
                                     int32_t current_ms,
                                     ArkJudgementKind raw_kind,
                                     int32_t offset_ms,
                                     bool from_autoplay,
                                     JudgementHistoryBuffer* history) {
    if (e.settled) {
        ++score_.duplicate_settlement_attempts;
        return;
    }
    e.settled = true;

    const auto* gp = group_props(e.timing_group);
    const ArkJudgementKind mapped =
        gp ? gp->map_judgement_result(raw_kind, global_autoplay_) : raw_kind;

    const size_t kidx = static_cast<size_t>(mapped);
    if (kidx < score_.judge_counts.size()) {
        ++score_.judge_counts[kidx];
    }

    if (is_miss_kind(mapped)) {
        score_.current_combo = 0;
    } else {
        ++score_.current_combo;
        score_.max_combo = std::max(score_.max_combo, score_.current_combo);
        const double spn = score_.total_note_count > 0
                               ? (kMaxScore / static_cast<double>(score_.total_note_count))
                               : 0.0;
        if (is_good_kind(mapped)) {
            score_.raw_score_total += spn * kGoodPenaltyMultiplier;
        } else if (mapped == ARK_JUDGEMENT_MAX) {
            score_.raw_score_total += spn + 1.0;
        } else {
            score_.raw_score_total += spn;
        }
    }
    score_.current_score = static_cast<int32_t>(std::llround(score_.raw_score_total));
    ++score_.settled_events;

    AcVec3 fb = e.base_world_unity;
    if (gp) {
        fb.x += gp->judge_offset_unity.x;
        fb.y += gp->judge_offset_unity.y;
        fb.z += gp->judge_offset_unity.z;
    }
    feedbacks_.push_back(AcJudgementFeedbackRecord{
        current_ms,
        e.event_id,
        e.point_index,
        e.timing_group,
        raw_kind,
        mapped,
        offset_ms,
        from_autoplay,
        fb,
    });

    if (history) {
        ark_scenecontrol::ScJudgementEvent sev{};
        sev.timing_ms = current_ms;
        sev.kind = static_cast<ark_scenecontrol::ScJudgementKind>(mapped);
        sev.timing_group = e.timing_group;
        sev.score = score_.current_score;
        sev.combo = score_.current_combo;
        history->push_event(sev);
    }
}

size_t AcJudgementEngine::step_frame(int32_t current_ms,
                                     int32_t frame_dt_ms,
                                     std::span<const AcSimInputEvent> inputs,
                                     JudgementHistoryBuffer* history) {
    if (paused_) return 0u;
    size_t settled_this_frame = 0u;

    // 1) Autoplay settlement (global or group autoplay) — single canonical pass
    for (auto& e : entries_) {
        if (e.settled) continue;
        const auto* gp = group_props(e.timing_group);
        const bool is_auto = global_autoplay_ || (gp && gp->autoplay);
        if (is_auto && current_ms >= e.auto_at_ms) {
            settle_entry(e, e.auto_at_ms, ARK_JUDGEMENT_MAX, 0, true, history);
            ++settled_this_frame;
        }
    }

    // 2) Manual inputs (respecting JudgeOffset/JudgeSize, ArcTap width formula, SloppyJudge)
    std::vector<bool> tap_input_used(inputs.size(), false);
    for (size_t i = 0; i < inputs.size(); ++i) {
        const auto& inp = inputs[i];
        if (!inp.active) continue;

        if (inp.kind == AcSimInputKind::TapLane) {
            // Unlock any eligible Hold on this lane (respecting SloppyJudgement on late unlock)
            for (const auto& e : entries_) {
                if (e.kind != EntryKind::HoldPoint) continue;
                const auto* gp = group_props(e.timing_group);
                if (global_autoplay_ || (gp && gp->autoplay)) continue;
                const float jsz_x = gp ? gp->judge_size.x : 1.0f;
                const bool sloppy = gp && gp->sloppy_judge;
                if (!sloppy && (current_ms - frame_dt_ms) > e.note_end_ms) continue;
                if (std::fabs(inp.lane_or_x - e.lane) <= 0.5f * jsz_x &&
                    current_ms >= e.start_at_ms - kMissJudgeWindowMs &&
                    current_ms <= e.note_end_ms + kGoodJudgeWindowMs) {
                    hold_unlocked_[e.event_id] = true;
                }
            }
            // Match earliest unsettled Tap in window
            for (auto& e : entries_) {
                if (e.settled || e.kind != EntryKind::Tap) continue;
                const auto* gp = group_props(e.timing_group);
                if (global_autoplay_ || (gp && gp->autoplay)) continue;
                if (current_ms < e.start_at_ms || current_ms >= e.expire_at_ms) continue;
                const float jsz_x = gp ? gp->judge_size.x : 1.0f;
                if (std::fabs(inp.lane_or_x - e.lane) <= 0.5f * jsz_x) {
                    const int32_t offset = current_ms - e.auto_at_ms;
                    settle_entry(e, current_ms, classify_offset(offset), offset, false, history);
                    tap_input_used[i] = true;
                    ++settled_this_frame;
                    break;
                }
            }
        } else if (inp.kind == AcSimInputKind::ArcTapPoint) {
            for (auto& e : entries_) {
                if (e.settled || e.kind != EntryKind::ArcTap) continue;
                const auto* gp = group_props(e.timing_group);
                if (global_autoplay_ || (gp && gp->autoplay)) continue;
                if (current_ms < e.start_at_ms || current_ms >= e.expire_at_ms) continue;
                AcArcTapHitInput hit{};
                hit.touch_vertical_unity = AcVec3{inp.lane_or_x, inp.y_unity, 0.0f};
                hit.arctap_world_unity = e.base_world_unity;
                if (gp) {
                    hit.arctap_world_unity.x += gp->judge_offset_unity.x;
                    hit.arctap_world_unity.y += gp->judge_offset_unity.y;
                    hit.judgement_size = gp->judge_size;
                }
                hit.width = e.width;
                if (eval_arctap_collide_arccreate(hit)) {
                    const int32_t offset = current_ms - e.auto_at_ms;
                    settle_entry(e, current_ms, classify_offset(offset), offset, false, history);
                    tap_input_used[i] = true;
                    ++settled_this_frame;
                    break;
                }
            }
        } else if (inp.kind == AcSimInputKind::HoldLaneState) {
            for (auto& e : entries_) {
                if (e.settled || e.kind != EntryKind::HoldPoint) continue;
                const auto* gp = group_props(e.timing_group);
                if (global_autoplay_ || (gp && gp->autoplay)) continue;
                if (current_ms < e.start_at_ms || current_ms >= e.expire_at_ms) continue;
                const float jsz_x = gp ? gp->judge_size.x : 1.0f;
                if (std::fabs(inp.lane_or_x - e.lane) <= 0.5f * jsz_x) {
                    settle_entry(e, current_ms, ARK_JUDGEMENT_MAX, 0, false, history);
                    ++settled_this_frame;
                }
            }
        } else if (inp.kind == AcSimInputKind::ArcPointState) {
            for (auto& e : entries_) {
                if (e.settled || e.kind != EntryKind::ArcPoint) continue;
                const auto* gp = group_props(e.timing_group);
                if (global_autoplay_ || (gp && gp->autoplay)) continue;
                if (current_ms < e.start_at_ms || current_ms >= e.expire_at_ms) continue;
                const AcVec2 jsz = gp ? gp->judge_size : AcVec2{1.0f, 1.0f};
                const AcVec3 joff = gp ? gp->judge_offset_unity : AcVec3{0.0f, 0.0f, 0.0f};
                const float dx = std::fabs(inp.lane_or_x - (e.base_world_unity.x + joff.x));
                const float dy = std::fabs(inp.y_unity - (e.base_world_unity.y + joff.y));
                if (dx <= 1.9f * jsz.x && dy <= 2.5f * jsz.y) {
                    settle_entry(e, current_ms, ARK_JUDGEMENT_MAX, 0, false, history);
                    ++settled_this_frame;
                }
            }
        }
    }

    // 3) Expire missed non-autoplay judge entries strictly once
    for (auto& e : entries_) {
        if (e.settled) continue;
        const auto* gp = group_props(e.timing_group);
        if (global_autoplay_ || (gp && gp->autoplay)) continue;
        if (current_ms >= e.expire_at_ms) {
            const int32_t offset = current_ms - e.auto_at_ms;
            settle_entry(e, current_ms, ARK_JUDGEMENT_MISS_LATE, offset, false, history);
            ++settled_this_frame;
        }
    }

    return settled_this_frame;
}

} // namespace ark_scenecontrol_ext
