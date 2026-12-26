#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "ark_api.h"
#include "ark_input_judge_ext_api.h"

#include "../core/sc_graph.hpp"
#include "../importer/arccreate_aff.hpp"

namespace ark_scenecontrol_ext {

/**
 * Preallocated append-only judgement history buffer feeding `ScContext::judgements`
 * on every frame with strictly zero heap allocations on the 120Hz steady-state path.
 *
 * Supports:
 *  - Thread-safe ingestion from `ArkPostJudgementStreamFn` callbacks via a fixed-size
 *    pending queue drained synchronously prior to `ScGraph::sample()`.
 *  - Same-millisecond chord bursts and same-millisecond re-triggers.
 *  - Practice mode A-B rewind prefix truncation (`truncate_to(target_ms)`).
 *  - Deterministic replay history preloading (`load_replay_prefix(...)`).
 */
class JudgementHistoryBuffer {
public:
    static constexpr size_t kInitialCapacity = 4096u;
    static constexpr size_t kMaxCapacity = 65536u;
    static constexpr size_t kPendingCapacity = 512u;

    JudgementHistoryBuffer();

    JudgementHistoryBuffer(const JudgementHistoryBuffer&) = delete;
    JudgementHistoryBuffer& operator=(const JudgementHistoryBuffer&) = delete;

    void clear() noexcept;
    void push_event(const ark_scenecontrol::ScJudgementEvent& ev) noexcept;
    bool enqueue_from_stream(const ArkJudgementStreamEvent& ev) noexcept;
    size_t drain_pending() noexcept;

    /**
     * Truncates all events strictly after `target_ms` (keeping `[0..target_ms]`) for
     * practice-mode A-B rewind without shrinking reserved capacity.
     */
    size_t truncate_to(int32_t target_ms) noexcept;

    /**
     * Loads a pre-recorded chronological judgement prefix (e.g. from `.arkrep` v4 replay).
     * While `replay_mode()` is true, backward scrubbing preserves the full recorded timeline
     * and relies on `ScGraph::sample_with_history()` to replay only `[0..target_ms]`.
     */
    void load_replay_prefix(const ark_scenecontrol::ScJudgementEvent* events, size_t count) noexcept;
    void set_replay_mode(bool enabled) noexcept { replay_mode_ = enabled; }
    [[nodiscard]] bool replay_mode() const noexcept { return replay_mode_; }

    [[nodiscard]] const ark_scenecontrol::ScJudgementEvent* data() const noexcept {
        return events_.data();
    }
    [[nodiscard]] size_t size() const noexcept { return events_.size(); }
    [[nodiscard]] size_t capacity() const noexcept { return events_.capacity(); }
    [[nodiscard]] bool empty() const noexcept { return events_.empty(); }
    [[nodiscard]] uint64_t dropped_overflow_count() const noexcept {
        return dropped_overflow_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] static ark_scenecontrol::ScJudgementEvent from_stream_event(
        const ArkJudgementStreamEvent& ev) noexcept;

private:
    std::vector<ark_scenecontrol::ScJudgementEvent> events_;
    mutable std::mutex pending_mutex_;
    std::array<ark_scenecontrol::ScJudgementEvent, kPendingCapacity> pending_{};
    size_t pending_count_ = 0;
    std::atomic<uint64_t> dropped_overflow_{0};
    bool replay_mode_ = false;
};

struct ScInputCapabilityDisclosure {
    std::string capability_key;
    uint32_t affected_groups = 0;
    bool supported_by_host = true;
    std::string message;
};

/**
 * Pure public-SDK coordinator binding `ScGraph` (`Context.LaneFrom/LaneTo`,
 * `NoteGroup` `JudgeOffset/Size`, `TriggerJudgement`) and `AcAffCompileResult`
 * (`ignoremirror`, `autoplay`, `noinput`, `noclip`, `earlyjudge`, `sloppyjudge`,
 * `judgemap`, static `judgeoffset`/`judgesize`) to `ArkInputJudgeExtAPI` v1.0.
 *
 * Strictly zero heap allocations on 120Hz `prepare_frame_context()` and `sample_and_push()`.
 */
class ScInputJudgeAdapter {
public:
    ScInputJudgeAdapter() = default;
    ~ScInputJudgeAdapter();

    ScInputJudgeAdapter(const ScInputJudgeAdapter&) = delete;
    ScInputJudgeAdapter& operator=(const ScInputJudgeAdapter&) = delete;

    void bind_host_api(const ArkModContext* ctx, const ArkInputJudgeExtAPI* api) noexcept;

    /**
     * Compiles static AFF attributes + dynamic `ScGraph` channels (`Context` and
     * `NoteGroup` props 8..12) into preallocated flat tables and builds structured
     * capability disclosures against `api->get_capabilities()`.
     */
    void prepare(const AcAffCompileResult* aff,
                 const ark_scenecontrol::ScGraph* graph,
                 uint32_t min_group_count = 1u);

    /**
     * Stages `ignoremirror` timing groups before `LogicChart::setupNotes` runs.
     */
    bool stage_build_ignore_mirror(std::string_view song_id,
                                   int32_t difficulty,
                                   uint64_t scene_generation);

    bool begin_session();
    void end_session() noexcept;
    void reset_all() noexcept;

    /**
     * Pre-sample frame hook (120Hz, 0 heap allocs):
     *  - Drains pending streamed judgements into `JudgementHistoryBuffer`.
     *  - Handles discontinuity / backward seek by truncating live history to `source_ms`
     *    and invoking `graph->reset_triggers()` so triggers rebuild deterministically.
     *  - Populates `ctx.judgements`, `ctx.judgement_count`, `ctx.judgement_history_available`.
     */
    void prepare_frame_context(ark_scenecontrol::ScContext& ctx,
                               double source_ms,
                               bool discontinuity,
                               ark_scenecontrol::ScGraph* graph) noexcept;

    /**
     * Post-sample frame hook (120Hz, 0 heap allocs):
     *  - Pushes `Context.LaneFrom/LaneTo` changes via `set_input_lane_range`.
     *  - Synthesizes AFF + SC `JudgeOffset/Size` and pushes dirty groups via
     *    `set_group_judge_transform`.
     */
    bool sample_and_push(const ark_scenecontrol::ScGraph* graph, bool discontinuity) noexcept;

    [[nodiscard]] bool has_work() const noexcept { return has_work_; }
    [[nodiscard]] bool session_active() const noexcept { return session_id_ != 0u; }
    [[nodiscard]] uint64_t session_id() const noexcept { return session_id_; }
    [[nodiscard]] uint64_t stream_sub_id() const noexcept { return stream_sub_id_; }
    [[nodiscard]] uint32_t group_count() const noexcept {
        return static_cast<uint32_t>(groups_.size());
    }
    [[nodiscard]] JudgementHistoryBuffer& history() noexcept { return history_; }
    [[nodiscard]] const JudgementHistoryBuffer& history() const noexcept { return history_; }
    [[nodiscard]] const std::vector<uint32_t>& ignore_mirror_groups() const noexcept {
        return ignore_mirror_groups_;
    }
    [[nodiscard]] const std::vector<ScInputCapabilityDisclosure>& disclosures() const noexcept {
        return disclosures_;
    }

    /**
     * Parses a single AFF `judgemap` pair (e.g. `("perfect", "max")` or
     * `("missearly", "good")`) into `result_map[7]`.
     */
    static bool apply_judge_map_entry(std::string_view from_name,
                                      std::string_view to_name,
                                      uint8_t result_map[7]) noexcept;

private:
    struct BoundGroupJudge {
        uint32_t group_id = 0;
        uint32_t base_flags = 0;
        float aff_offset[3]{0.0f, 0.0f, 0.0f}; // ArcCreate units
        float aff_size[2]{1.0f, 1.0f};
        uint8_t result_map[7]{
            ARK_JUDGEMENT_MAP_IDENTITY,
            ARK_JUDGEMENT_MAP_IDENTITY,
            ARK_JUDGEMENT_MAP_IDENTITY,
            ARK_JUDGEMENT_MAP_IDENTITY,
            ARK_JUDGEMENT_MAP_IDENTITY,
            ARK_JUDGEMENT_MAP_IDENTITY,
            ARK_JUDGEMENT_MAP_IDENTITY,
        };

        bool has_dynamic_channels = false;
        uint32_t dyn_refs[5]{
            ark_scenecontrol::kInvalidNode,
            ark_scenecontrol::kInvalidNode,
            ark_scenecontrol::kInvalidNode,
            ark_scenecontrol::kInvalidNode,
            ark_scenecontrol::kInvalidNode,
        };
        uint64_t last_revs[5]{0, 0, 0, 0, 0};
        ArkGroupJudgeTransform cached_transform{};
        bool pushed_once = false;
        bool has_any_config = false;
    };

    static void on_stream_event_trampoline(const ArkJudgementStreamEvent* ev, void* ud) noexcept;

    const ArkModContext* ctx_ = nullptr;
    const ArkInputJudgeExtAPI* api_ = nullptr;
    uint64_t session_id_ = 0;
    uint64_t stream_sub_id_ = 0;
    bool has_work_ = false;
    bool has_judgement_triggers_ = false;

    /* Context.LaneFrom / LaneTo channel binding */
    bool has_lane_range_ = false;
    uint32_t lane_from_ref_ = ark_scenecontrol::kInvalidNode;
    uint32_t lane_to_ref_ = ark_scenecontrol::kInvalidNode;
    uint64_t last_lane_from_rev_ = 0;
    uint64_t last_lane_to_rev_ = 0;
    float last_lane_from_ = 1.0f;
    float last_lane_to_ = 4.0f;
    bool lane_range_pushed_ = false;

    /* Per-group static + dynamic judge state */
    std::vector<BoundGroupJudge> groups_;
    std::vector<uint32_t> ignore_mirror_groups_;
    std::vector<ScInputCapabilityDisclosure> disclosures_;

    /* Preallocated append-only judgement history */
    JudgementHistoryBuffer history_;
    bool have_last_source_ms_ = false;
    double last_source_ms_ = 0.0;
};

} // namespace ark_scenecontrol_ext
