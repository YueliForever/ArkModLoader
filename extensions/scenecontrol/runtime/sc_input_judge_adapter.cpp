#include "sc_input_judge_adapter.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>

namespace ark_scenecontrol_ext {

namespace {

inline char ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

inline bool iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
    }
    return true;
}

inline int parse_outcome_name(std::string_view name) noexcept {
    while (!name.empty() && (name.front() == ' ' || name.front() == '\t' || name.front() == '"')) {
        name.remove_prefix(1);
    }
    while (!name.empty() && (name.back() == ' ' || name.back() == '\t' || name.back() == '"')) {
        name.remove_suffix(1);
    }
    static constexpr std::string_view kNames[10] = {
        "max",
        "perfectearly",
        "perfectlate",
        "goodearly",
        "goodlate",
        "missearly",
        "misslate",
        "perfect",
        "good",
        "miss",
    };
    for (int i = 0; i < 10; ++i) {
        if (iequals(name, kNames[i])) return i;
    }
    // Common Arcaea aliases
    if (iequals(name, "maxpure")) return 0;
    if (iequals(name, "pureearly")) return 1;
    if (iequals(name, "purelate")) return 2;
    if (iequals(name, "farearly")) return 3;
    if (iequals(name, "farlate")) return 4;
    if (iequals(name, "lostearly")) return 5;
    if (iequals(name, "lostlate")) return 6;
    if (iequals(name, "pure")) return 7;
    if (iequals(name, "far")) return 8;
    if (iequals(name, "lost")) return 9;
    return -1;
}

inline bool resolve_tg_group_ids(std::string_view type,
                                 const AcAffCompileResult* aff,
                                 std::vector<uint32_t>& out_ids) noexcept {
    out_ids.clear();
    if (!type.empty() && type.front() == '$') type.remove_prefix(1);
    if (!type.starts_with("tg.")) return false;
    type.remove_prefix(3);
    if (type.empty()) return false;

    uint32_t parsed = 0;
    const auto [ptr, ec] = std::from_chars(type.data(), type.data() + type.size(), parsed);
    if (ec == std::errc{} && ptr == type.data() + type.size()) {
        if (parsed >= ARK_INPUT_JUDGE_MAX_GROUPS) return false;
        out_ids.push_back(parsed);
        return true;
    }
    if (aff && aff->document) {
        if (const auto* ids = aff->document->find_groups_by_name(type)) {
            for (int32_t gid : *ids) {
                if (gid >= 0 && static_cast<uint32_t>(gid) < ARK_INPUT_JUDGE_MAX_GROUPS) {
                    out_ids.push_back(static_cast<uint32_t>(gid));
                }
            }
            if (!out_ids.empty()) return true;
        }
    }
    if (aff && !aff->group_name_to_id.empty()) {
        for (const auto& [name, gid] : aff->group_name_to_id) {
            if (name == type && gid >= 0 && static_cast<uint32_t>(gid) < ARK_INPUT_JUDGE_MAX_GROUPS) {
                out_ids.push_back(static_cast<uint32_t>(gid));
                return true;
            }
        }
    }
    return false;
}

inline ArkGroupJudgeTransform synthesize_transform(uint32_t flags,
                                                   const float aff_off[3],
                                                   const float sc_off[3],
                                                   const float aff_sz[2],
                                                   const float sc_sz[2],
                                                   const uint8_t result_map[7]) noexcept {
    ArkGroupJudgeTransform out{};
    out.struct_size = static_cast<uint32_t>(sizeof(ArkGroupJudgeTransform));
    out.flags = flags;
    const float ox = aff_off[0] + sc_off[0];
    const float oy = aff_off[1] + sc_off[1];
    const float oz = aff_off[2] + sc_off[2];
    // ArcCreate -> Cocos world units: X flipped & *100, Y & Z *100.
    out.offset[0] = std::isfinite(ox) ? (-100.0f * ox) : 0.0f;
    out.offset[1] = std::isfinite(oy) ? ( 100.0f * oy) : 0.0f;
    out.offset[2] = std::isfinite(oz) ? ( 100.0f * oz) : 0.0f;
    const float sx = aff_sz[0] * sc_sz[0];
    const float sy = aff_sz[1] * sc_sz[1];
    out.size[0] = (std::isfinite(sx) && sx >= 0.0f) ? sx : 1.0f;
    out.size[1] = (std::isfinite(sy) && sy >= 0.0f) ? sy : 1.0f;
    std::memcpy(out.result_map, result_map, 7u);
    if (out.offset[0] != 0.0f || out.offset[1] != 0.0f || out.offset[2] != 0.0f ||
        out.size[0] != 1.0f || out.size[1] != 1.0f) {
        out.flags |= ARK_JUDGE_GROUP_FLAG_OFFSET_SIZE;
    }
    return out;
}

inline bool transforms_equal(const ArkGroupJudgeTransform& a,
                             const ArkGroupJudgeTransform& b) noexcept {
    return a.flags == b.flags &&
           a.offset[0] == b.offset[0] && a.offset[1] == b.offset[1] && a.offset[2] == b.offset[2] &&
           a.size[0] == b.size[0] && a.size[1] == b.size[1] &&
           std::memcmp(a.result_map, b.result_map, 7u) == 0;
}

} // namespace

JudgementHistoryBuffer::JudgementHistoryBuffer() {
    events_.reserve(kInitialCapacity);
}

void JudgementHistoryBuffer::clear() noexcept {
    events_.clear();
    {
        std::lock_guard lock(pending_mutex_);
        pending_count_ = 0;
    }
    replay_mode_ = false;
}

ark_scenecontrol::ScJudgementEvent JudgementHistoryBuffer::from_stream_event(
    const ArkJudgementStreamEvent& ev) noexcept {
    ark_scenecontrol::ScJudgementEvent out{};
    out.timing_ms = ev.source_timing_ms;
    const uint32_t k = static_cast<uint32_t>(ev.judgement_kind);
    out.kind = (k <= static_cast<uint32_t>(ark_scenecontrol::ScJudgementKind::MissMapped))
                   ? static_cast<ark_scenecontrol::ScJudgementKind>(k)
                   : ark_scenecontrol::ScJudgementKind::MissMapped;
    out.timing_group = ev.timing_group;
    out.score = ev.post_score;
    out.combo = ev.post_combo;
    return out;
}

void JudgementHistoryBuffer::push_event(const ark_scenecontrol::ScJudgementEvent& ev) noexcept {
    if (events_.size() >= kMaxCapacity) {
        dropped_overflow_.fetch_add(1u, std::memory_order_relaxed);
        return;
    }
    // Preserve chronological order without reallocating while within reserved capacity.
    if (events_.empty() || ev.timing_ms >= events_.back().timing_ms) {
        events_.push_back(ev);
        return;
    }
    auto it = std::upper_bound(
        events_.begin(), events_.end(), ev.timing_ms,
        [](int32_t t, const ark_scenecontrol::ScJudgementEvent& e) { return t < e.timing_ms; });
    events_.insert(it, ev);
}

bool JudgementHistoryBuffer::enqueue_from_stream(const ArkJudgementStreamEvent& ev) noexcept {
    std::lock_guard lock(pending_mutex_);
    if (pending_count_ >= kPendingCapacity) {
        dropped_overflow_.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    pending_[pending_count_++] = from_stream_event(ev);
    return true;
}

size_t JudgementHistoryBuffer::drain_pending() noexcept {
    std::array<ark_scenecontrol::ScJudgementEvent, kPendingCapacity> local{};
    size_t count = 0;
    {
        std::lock_guard lock(pending_mutex_);
        count = pending_count_;
        if (count > 0u) {
            std::memcpy(local.data(), pending_.data(),
                        count * sizeof(ark_scenecontrol::ScJudgementEvent));
            pending_count_ = 0;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        push_event(local[i]);
    }
    return count;
}

size_t JudgementHistoryBuffer::truncate_to(int32_t target_ms) noexcept {
    size_t keep = events_.size();
    while (keep > 0u && events_[keep - 1u].timing_ms > target_ms) {
        --keep;
    }
    const size_t removed = events_.size() - keep;
    if (removed > 0u) {
        events_.resize(keep); // Shrink-only: never reallocates or frees capacity
    }
    return removed;
}

void JudgementHistoryBuffer::load_replay_prefix(const ark_scenecontrol::ScJudgementEvent* events,
                                                size_t count) noexcept {
    clear();
    if (!events || count == 0u) return;
    const size_t n = std::min(count, kMaxCapacity);
    for (size_t i = 0; i < n; ++i) {
        push_event(events[i]);
    }
    replay_mode_ = true;
}

bool ScInputJudgeAdapter::apply_judge_map_entry(std::string_view from_name,
                                                std::string_view to_name,
                                                uint8_t result_map[7]) noexcept {
    if (!result_map) return false;
    const int from = parse_outcome_name(from_name);
    const int to = parse_outcome_name(to_name);
    if (from < 0 || to < 0) return false;
    const uint8_t target = static_cast<uint8_t>(to);
    if (from < 7) {
        result_map[from] = target;
    } else if (from == 7) {
        result_map[ARK_JUDGEMENT_PERFECT_EARLY] = target;
        result_map[ARK_JUDGEMENT_PERFECT_LATE] = target;
    } else if (from == 8) {
        result_map[ARK_JUDGEMENT_GOOD_EARLY] = target;
        result_map[ARK_JUDGEMENT_GOOD_LATE] = target;
    } else if (from == 9) {
        result_map[ARK_JUDGEMENT_MISS_EARLY] = target;
        result_map[ARK_JUDGEMENT_MISS_LATE] = target;
    }
    return true;
}

ScInputJudgeAdapter::~ScInputJudgeAdapter() {
    end_session();
}

void ScInputJudgeAdapter::bind_host_api(const ArkModContext* ctx,
                                        const ArkInputJudgeExtAPI* api) noexcept {
    if (session_id_ != 0u || stream_sub_id_ != 0u) {
        if (ctx_ != ctx || api_ != api) {
            end_session();
        }
    }
    ctx_ = ctx;
    api_ = api;
}

void ScInputJudgeAdapter::on_stream_event_trampoline(const ArkJudgementStreamEvent* ev,
                                                     void* ud) noexcept {
    if (!ev || !ud) return;
    static_cast<ScInputJudgeAdapter*>(ud)->history_.enqueue_from_stream(*ev);
}

void ScInputJudgeAdapter::prepare(const AcAffCompileResult* aff,
                                  const ark_scenecontrol::ScGraph* graph,
                                  uint32_t min_group_count) {
    end_session();
    groups_.clear();
    ignore_mirror_groups_.clear();
    disclosures_.clear();
    history_.clear();
    have_last_source_ms_ = false;
    last_source_ms_ = 0.0;
    has_work_ = false;
    has_judgement_triggers_ = false;
    has_lane_range_ = false;
    lane_from_ref_ = ark_scenecontrol::kInvalidNode;
    lane_to_ref_ = ark_scenecontrol::kInvalidNode;
    last_lane_from_rev_ = 0;
    last_lane_to_rev_ = 0;
    lane_range_pushed_ = false;

    uint32_t max_gid = min_group_count > 0u ? (min_group_count - 1u) : 0u;
    if (aff) {
        for (const auto& tg : aff->timing_groups) {
            if (tg.id >= 0 && static_cast<uint32_t>(tg.id) < ARK_INPUT_JUDGE_MAX_GROUPS) {
                max_gid = std::max(max_gid, static_cast<uint32_t>(tg.id));
            }
        }
    }
    if (graph) {
        std::vector<uint32_t> resolved_ids;
        for (uint32_t uid : graph->controller_nodes()) {
            if (resolve_tg_group_ids(graph->node_type(uid), aff, resolved_ids)) {
                for (uint32_t gid : resolved_ids) {
                    max_gid = std::max(max_gid, gid);
                }
            }
        }
    }

    groups_.resize(static_cast<size_t>(max_gid) + 1u);
    for (uint32_t i = 0; i <= max_gid; ++i) {
        groups_[i].group_id = i;
    }

    uint32_t cnt_ignore_mirror = 0;
    uint32_t cnt_autoplay = 0;
    uint32_t cnt_judgemap = 0;
    uint32_t cnt_noclip = 0;
    uint32_t cnt_earlyjudge = 0;
    uint32_t cnt_sloppyjudge = 0;
    uint32_t cnt_transform = 0;

    if (aff) {
        // A width-only AFF still needs the current touch for the projected hitbox.
        if (!aff->wide_arctaps.empty()) has_work_ = true;
        // Extra lanes are still projectable even without explicit judge channels.
        if (!has_work_ && aff->document) {
            has_work_ = std::any_of(aff->document->events.begin(), aff->document->events.end(),
                [](const AcEvent& event) {
                    return (event.kind == AcEventKind::Tap || event.kind == AcEventKind::Hold) &&
                           (event.lane < 0.0f || event.lane > 5.0f);
                });
        }
        for (const auto& tg : aff->timing_groups) {
            if (tg.id < 0 || static_cast<uint32_t>(tg.id) >= groups_.size()) continue;
            auto& dst = groups_[static_cast<size_t>(tg.id)];
            const auto& p = tg.props;
            if (p.ignore_mirror) {
                dst.base_flags |= ARK_JUDGE_GROUP_FLAG_IGNORE_MIRROR;
                ignore_mirror_groups_.push_back(static_cast<uint32_t>(tg.id));
                ++cnt_ignore_mirror;
                dst.has_any_config = true;
            }
            if (p.autoplay) {
                dst.base_flags |= ARK_JUDGE_GROUP_FLAG_AUTOPLAY;
                ++cnt_autoplay;
                dst.has_any_config = true;
            }
            if (p.no_input) {
                dst.base_flags |= ARK_JUDGE_GROUP_FLAG_NO_INPUT;
                dst.has_any_config = true;
            }
            if (p.no_clip) {
                dst.base_flags |= ARK_JUDGE_GROUP_FLAG_NO_CLIP;
                ++cnt_noclip;
                dst.has_any_config = true;
            }
            if (p.early_judge) {
                dst.base_flags |= ARK_JUDGE_GROUP_FLAG_EARLY_JUDGE;
                ++cnt_earlyjudge;
                dst.has_any_config = true;
            }
            if (p.sloppy_judge) {
                dst.base_flags |= ARK_JUDGE_GROUP_FLAG_SLOPPY_JUDGE;
                ++cnt_sloppyjudge;
                dst.has_any_config = true;
            }
            if (p.has_judge_offset) {
                dst.aff_offset[0] = p.judge_offset_x;
                dst.aff_offset[1] = p.judge_offset_y;
                dst.aff_offset[2] = p.judge_offset_z;
                ++cnt_transform;
                dst.has_any_config = true;
            }
            if (p.has_judge_size) {
                dst.aff_size[0] = p.judge_size_x;
                dst.aff_size[1] = p.judge_size_y;
                ++cnt_transform;
                dst.has_any_config = true;
            }
            if (!p.judge_map.empty()) {
                bool any_mapped = false;
                for (const auto& [from_s, to_s] : p.judge_map) {
                    if (apply_judge_map_entry(from_s, to_s, dst.result_map)) {
                        any_mapped = true;
                    }
                }
                if (any_mapped) {
                    dst.base_flags |= ARK_JUDGE_GROUP_FLAG_RESULT_MAP;
                    ++cnt_judgemap;
                    dst.has_any_config = true;
                }
            }
            if (dst.has_any_config) has_work_ = true;
        }
    }

    if (graph) {
        has_judgement_triggers_ =
            (graph->required_context() & ark_scenecontrol::SC_CTX_JUDGEMENT_TRIGGER) != 0u;
        if (has_judgement_triggers_) has_work_ = true;

        const uint32_t ctx_nid = graph->context_node_id();
        if (ctx_nid != ark_scenecontrol::kInvalidNode) {
            int32_t from_ref = -1, to_ref = -1;
            if (graph->property_ref(ctx_nid, 0, &from_ref) && from_ref >= 0) {
                lane_from_ref_ = static_cast<uint32_t>(from_ref);
            }
            if (graph->property_ref(ctx_nid, 1, &to_ref) && to_ref >= 0) {
                lane_to_ref_ = static_cast<uint32_t>(to_ref);
            }
            if (lane_from_ref_ != ark_scenecontrol::kInvalidNode ||
                lane_to_ref_ != ark_scenecontrol::kInvalidNode) {
                has_lane_range_ = true;
                has_work_ = true;
            }
        }

        std::vector<uint32_t> resolved_ids;
        for (uint32_t uid : graph->controller_nodes()) {
            if (!graph->node_is_runnable(uid)) continue;
            if (!resolve_tg_group_ids(graph->node_type(uid), aff, resolved_ids)) {
                continue;
            }
            ark_scenecontrol::ScModuleSpan ng_span{};
            if (graph->module_span(uid, ark_scenecontrol::ScModuleId::NoteGroup, &ng_span) &&
                ng_span.present && ng_span.enabled && ng_span.prop_count >= 13u) {
                for (uint32_t gid : resolved_ids) {
                    if (gid >= groups_.size()) continue;
                    auto& dst = groups_[gid];
                    bool any_ref = false;
                    for (size_t k = 0; k < 5u; ++k) {
                        int32_t ref = -1;
                        if (graph->property_ref(uid, static_cast<size_t>(ng_span.first_prop) + 8u + k, &ref) &&
                            ref >= 0) {
                            dst.dyn_refs[k] = static_cast<uint32_t>(ref);
                            any_ref = true;
                        }
                    }
                    if (any_ref) {
                        dst.has_dynamic_channels = true;
                        dst.has_any_config = true;
                        ++cnt_transform;
                        has_work_ = true;
                    }
                }
            }
        }
    }

    // Build structured capability disclosures against host capabilities
    const uint32_t host_caps = (api_ && api_->get_capabilities) ? api_->get_capabilities() : 0u;
    auto disclose = [&](const char* key, uint32_t cap_bit, uint32_t count, const char* missing_msg) {
        if (count == 0u) return;
        const bool ok = (host_caps & cap_bit) != 0u;
        disclosures_.push_back(ScInputCapabilityDisclosure{
            key,
            count,
            ok,
            ok ? std::string("supported") : std::string(missing_msg),
        });
    };
    disclose("ignoremirror", ARK_INPUT_JUDGE_CAP_IGNORE_MIRROR, cnt_ignore_mirror,
             "Host lacks per-group ignoremirror build hook");
    disclose("autoplay", ARK_INPUT_JUDGE_CAP_AUTOPLAY, cnt_autoplay,
             "Host lacks per-group autoplay enforcement");
    disclose("judgemap", ARK_INPUT_JUDGE_CAP_JUDGE_MAP, cnt_judgemap,
             "Host lacks per-group judgement result remapping");
    disclose("noclip", ARK_INPUT_JUDGE_CAP_NO_CLIP, cnt_noclip,
             "Host lacks noclip arc-mesh exemption");
    disclose("earlyjudge", ARK_INPUT_JUDGE_CAP_EARLY_JUDGE, cnt_earlyjudge,
             "Host lacks earlyjudge arc pre-window admission");
    disclose("sloppyjudge", ARK_INPUT_JUDGE_CAP_SLOPPY_JUDGE, cnt_sloppyjudge,
             "Host lacks sloppyjudge relaxed hold/arc tail window");
    disclose("judge_transform", ARK_INPUT_JUDGE_CAP_JUDGE_TRANSFORM, cnt_transform,
             "Host lacks JudgeOffset/JudgeSize spatial transform");
    disclose("arctap_width", ARK_INPUT_JUDGE_CAP_JUDGE_TRANSFORM,
             aff ? static_cast<uint32_t>(aff->wide_arctaps.size()) : 0u,
             "Host lacks per-note projected ArcTap hit testing");
    disclose("lane_range", ARK_INPUT_JUDGE_CAP_LANE_RANGE, has_lane_range_ ? 1u : 0u,
             "Host lacks dynamic Context.LaneFrom/LaneTo clamping");
}

bool ScInputJudgeAdapter::stage_build_ignore_mirror(std::string_view song_id,
                                                    int32_t difficulty,
                                                    uint64_t scene_generation) {
    if (!ctx_ || !api_ || !api_->stage_chart_ignore_mirror || ignore_mirror_groups_.empty()) {
        return false;
    }
    std::string sid(song_id);
    ArkChartIgnoreMirrorDesc desc{};
    desc.struct_size = static_cast<uint32_t>(sizeof(desc));
    desc.difficulty = difficulty;
    desc.scene_generation = scene_generation;
    desc.song_id = sid.c_str();
    return api_->stage_chart_ignore_mirror(
               ctx_, &desc, ignore_mirror_groups_.data(), ignore_mirror_groups_.size()) ==
           ARK_INPUT_JUDGE_OK;
}

bool ScInputJudgeAdapter::begin_session() {
    if (!ctx_ || !api_ || !has_work_) return false;
    const bool new_session = session_id_ == 0u;
    if (new_session && api_->begin_judge_session) {
        const uint32_t gcount = std::max<uint32_t>(1u, static_cast<uint32_t>(groups_.size()));
        uint64_t sid = 0u;
        if (api_->begin_judge_session(ctx_, gcount, &sid) == ARK_INPUT_JUDGE_OK && sid != 0u) {
            session_id_ = sid;
        }
    }
    if (stream_sub_id_ == 0u && has_judgement_triggers_ && api_->subscribe_post_judgement_stream) {
        uint64_t sub_id = 0u;
        if (api_->subscribe_post_judgement_stream(
                ctx_, &ScInputJudgeAdapter::on_stream_event_trampoline, this, &sub_id) ==
                ARK_INPUT_JUDGE_OK &&
            sub_id != 0u) {
            stream_sub_id_ = sub_id;
        }
    }
    if (new_session && session_id_ != 0u && api_->set_group_judge_transform) {
        const float zero_off[3]{0.0f, 0.0f, 0.0f};
        const float unit_sz[2]{1.0f, 1.0f};
        for (auto& g : groups_) {
            if (!g.has_any_config) continue;
            g.cached_transform = synthesize_transform(
                g.base_flags, g.aff_offset, zero_off, g.aff_size, unit_sz, g.result_map);
            g.pushed_once = api_->set_group_judge_transform(
                ctx_, session_id_, g.group_id, &g.cached_transform) == ARK_INPUT_JUDGE_OK;
        }
    }
    return session_id_ != 0u || stream_sub_id_ != 0u;
}

void ScInputJudgeAdapter::end_session() noexcept {
    if (ctx_ && api_) {
        if (stream_sub_id_ != 0u && api_->unsubscribe_post_judgement_stream) {
            (void)api_->unsubscribe_post_judgement_stream(ctx_, stream_sub_id_);
        }
        if (session_id_ != 0u && api_->end_judge_session) {
            (void)api_->end_judge_session(ctx_, session_id_);
        }
    }
    stream_sub_id_ = 0u;
    session_id_ = 0u;
    lane_range_pushed_ = false;
    for (auto& g : groups_) {
        g.pushed_once = false;
    }
}

void ScInputJudgeAdapter::reset_all() noexcept {
    end_session();
    groups_.clear();
    ignore_mirror_groups_.clear();
    disclosures_.clear();
    history_.clear();
    have_last_source_ms_ = false;
    last_source_ms_ = 0.0;
    has_work_ = false;
    has_judgement_triggers_ = false;
    has_lane_range_ = false;
    lane_from_ref_ = ark_scenecontrol::kInvalidNode;
    lane_to_ref_ = ark_scenecontrol::kInvalidNode;
}

void ScInputJudgeAdapter::prepare_frame_context(ark_scenecontrol::ScContext& ctx,
                                                double source_ms,
                                                bool discontinuity,
                                                ark_scenecontrol::ScGraph* graph) noexcept {
    if (has_work_ && (session_id_ == 0u || (has_judgement_triggers_ && stream_sub_id_ == 0u))) {
        (void)begin_session();
    }

    (void)history_.drain_pending();

    const bool backward_seek = have_last_source_ms_ && (source_ms < last_source_ms_);
    if (discontinuity || backward_seek) {
        if (!history_.replay_mode()) {
            (void)history_.truncate_to(static_cast<int32_t>(std::floor(source_ms)));
        }
        if (graph) {
            graph->reset_triggers();
        }
        ctx.discontinuity = true;
    }
    have_last_source_ms_ = true;
    last_source_ms_ = source_ms;

    ctx.judgements = history_.data();
    ctx.judgement_count = history_.size();
    ctx.judgement_history_available = !has_judgement_triggers_ || stream_sub_id_ != 0u || history_.replay_mode();
}

bool ScInputJudgeAdapter::sample_and_push(const ark_scenecontrol::ScGraph* graph,
                                          bool discontinuity) noexcept {
    if (!has_work_ || !ctx_ || !api_) return false;
    if (session_id_ == 0u && !begin_session()) return false;
    if (session_id_ == 0u) return false;

    bool pushed_any = false;
    if (graph && has_lane_range_ && api_->set_input_lane_range) {
        const uint64_t r_from = (lane_from_ref_ != ark_scenecontrol::kInvalidNode)
                                    ? graph->node_revision(lane_from_ref_)
                                    : 0u;
        const uint64_t r_to = (lane_to_ref_ != ark_scenecontrol::kInvalidNode)
                                  ? graph->node_revision(lane_to_ref_)
                                  : 0u;
        if (!lane_range_pushed_ || discontinuity ||
            r_from != last_lane_from_rev_ || r_to != last_lane_to_rev_) {
            const float lf = (lane_from_ref_ != ark_scenecontrol::kInvalidNode)
                                 ? graph->number_value_or(lane_from_ref_, 1.0f)
                                 : 1.0f;
            const float lt = (lane_to_ref_ != ark_scenecontrol::kInvalidNode)
                                 ? graph->number_value_or(lane_to_ref_, 4.0f)
                                 : 4.0f;
            if (!lane_range_pushed_ || discontinuity || lf != last_lane_from_ || lt != last_lane_to_) {
                if (api_->set_input_lane_range(ctx_, session_id_, lf, lt) == ARK_INPUT_JUDGE_OK) {
                    last_lane_from_ = lf;
                    last_lane_to_ = lt;
                    lane_range_pushed_ = true;
                    pushed_any = true;
                } else {
                    lane_range_pushed_ = false;
                }
            }
            last_lane_from_rev_ = r_from;
            last_lane_to_rev_ = r_to;
        }
    }

    if (api_->set_group_judge_transform) {
        for (auto& g : groups_) {
            if (!g.has_any_config) continue;
            if (!g.has_dynamic_channels) {
                if (!g.pushed_once || discontinuity) {
                    if (api_->set_group_judge_transform(ctx_, session_id_, g.group_id, &g.cached_transform) ==
                        ARK_INPUT_JUDGE_OK) {
                        g.pushed_once = true;
                        pushed_any = true;
                    } else {
                        g.pushed_once = false;
                    }
                }
                continue;
            }
            if (!graph) continue;
            bool dirty = !g.pushed_once || discontinuity;
            uint64_t revs[5]{};
            for (size_t k = 0; k < 5u; ++k) {
                revs[k] = (g.dyn_refs[k] != ark_scenecontrol::kInvalidNode)
                              ? graph->node_revision(g.dyn_refs[k])
                              : 0u;
                if (revs[k] != g.last_revs[k]) dirty = true;
            }
            if (!dirty) continue;

            // Controller.SerializeProperties and sc_lua_compiler both write SizeXY before OffsetXYZ.
            const auto sample = [&](size_t k, float fallback) {
                return g.dyn_refs[k] != ark_scenecontrol::kInvalidNode
                           ? graph->number_value_or(g.dyn_refs[k], fallback) : fallback;
            };
            const float sc_sz[2] = {sample(0, 1.0f), sample(1, 1.0f)};
            const float sc_off[3] = {sample(2, 0.0f), sample(3, 0.0f), sample(4, 0.0f)};
            const ArkGroupJudgeTransform next = synthesize_transform(
                g.base_flags, g.aff_offset, sc_off, g.aff_size, sc_sz, g.result_map);
            if (!g.pushed_once || discontinuity || !transforms_equal(next, g.cached_transform)) {
                if (api_->set_group_judge_transform(ctx_, session_id_, g.group_id, &next) ==
                    ARK_INPUT_JUDGE_OK) {
                    g.cached_transform = next;
                    g.pushed_once = true;
                    pushed_any = true;
                } else {
                    g.pushed_once = false;
                    continue;
                }
            }
            std::memcpy(g.last_revs, revs, sizeof(revs));
        }
    }

    return pushed_any;
}

} // namespace ark_scenecontrol_ext
