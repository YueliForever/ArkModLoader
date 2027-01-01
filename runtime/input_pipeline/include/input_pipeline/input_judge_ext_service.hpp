#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/activation.hpp"
#include "ark/core/core_facets.hpp"
#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark_input_judge_ext_api.h"
#include "game/resolved_bindings.hpp"
#include "game/views/memory_view.hpp"
#include "gameplay_service/telemetry_port.hpp"

namespace ark::runtime {

class AdvancedInputService;
class IGameplayPort;
class ISandboxIsolationPort;

struct InputJudgeExtServiceConfig {
    IGameplayPort* gameplay = nullptr;
    ISandboxIsolationPort* isolator = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
    core::ILogger* logger = nullptr;
};

struct InputJudgeExtSignatureStatus {
    bool camera_controller_project_ok = false;
    bool cocos_camera_project_ok = false;
    bool ground_ray_to_lane_ok = false;
    bool arc_matches_point_ok = false;
    bool on_note_hit_ok = false;
    bool on_note_miss_ok = false;
    bool emit_tap_burst_ok = false;
    bool emit_sustain_ok = false;
    bool score_register_judge_ok = false;
    bool score_register_miss_ok = false;
    bool render_arc_clip_mesh_ok = false;

    [[nodiscard]] bool all_ok() const noexcept {
        return camera_controller_project_ok && cocos_camera_project_ok &&
               ground_ray_to_lane_ok && arc_matches_point_ok &&
               on_note_hit_ok && on_note_miss_ok &&
               emit_tap_burst_ok && emit_sustain_ok &&
               score_register_judge_ok && score_register_miss_ok &&
               render_arc_clip_mesh_ok;
    }
};

/**
 * Judgment & Input Extension Kernel Service (`ark:input_judge_ext` v1.0).
 *
 * Preallocates contiguous per-group judgment transform slots at `begin_judge_session` so
 * lane-range clamping, hit testing, feedback projection and post-judgement stream
 * dispatch can run without allocating. get_capabilities() reports installed integrations.
 *
 * Every mutating C-ABI entry enforces `OnlineSyncIsolator::protect_write()`.
 */
class InputJudgeExtService {
public:
    static constexpr size_t kMaxStreamSubscribers = 32u;
    static constexpr float kSkyInputY = 550.0f;

    struct GroupJudgeState {
        uint32_t flags = 0;
        std::array<float, 3> offset{0.0f, 0.0f, 0.0f};
        std::array<float, 2> size{1.0f, 1.0f};
        std::array<uint8_t, 7> result_map{
            ARK_JUDGEMENT_MAP_IDENTITY,
            ARK_JUDGEMENT_MAP_IDENTITY,
            ARK_JUDGEMENT_MAP_IDENTITY,
            ARK_JUDGEMENT_MAP_IDENTITY,
            ARK_JUDGEMENT_MAP_IDENTITY,
            ARK_JUDGEMENT_MAP_IDENTITY,
            ARK_JUDGEMENT_MAP_IDENTITY,
        };
        uint32_t revision = 0;

        [[nodiscard]] bool has_transform() const noexcept {
            return (flags & ARK_JUDGE_GROUP_FLAG_OFFSET_SIZE) != 0u ||
                   offset[0] != 0.0f || offset[1] != 0.0f || offset[2] != 0.0f ||
                   size[0] != 1.0f || size[1] != 1.0f;
        }
    };

    using TestProjectFn = void (*)(const void* camera_or_ctrl,
                                   const float world[3],
                                   float out_screen[2],
                                   void* user_data) noexcept;

    explicit InputJudgeExtService(InputJudgeExtServiceConfig config = {});
    ~InputJudgeExtService();

    InputJudgeExtService(const InputJudgeExtService&) = delete;
    InputJudgeExtService& operator=(const InputJudgeExtService&) = delete;

    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }
    [[nodiscard]] const bindings::ResolvedBindings& resolved_bindings() const noexcept {
        return bindings_.get();
    }

    [[nodiscard]] InputJudgeExtSignatureStatus verify_host_signatures(const core::IBinaryImage& image) const;

    bool export_to_mod_bus(core::ModBus& bus);
    void unexport();
    [[nodiscard]] const ArkInputJudgeExtAPI& api_table() const noexcept { return api_; }

    bool install(const core::IBinaryImage& image,
                 core::NativeHookRegistry& registry,
                 core::ModBus* bus = nullptr);
    void uninstall();
    [[nodiscard]] bool is_installed() const noexcept { return installed_; }
    [[nodiscard]] bool score_hooks_installed() const noexcept { return score_hooks_installed_; }

    void bind_advanced_input(AdvancedInputService* adv) noexcept { adv_input_ = adv; }
    void set_sandbox_mode(ArkSandboxMode mode) noexcept;
    void on_scene_exit(void* scene = nullptr) noexcept;

    /* C-ABI implementation methods */
    [[nodiscard]] uint32_t get_capabilities() const noexcept;
    ArkInputJudgeExtStatus begin_judge_session(const ArkModContext* ctx,
                                               uint32_t group_count,
                                               uint64_t* out_session_id);
    ArkInputJudgeExtStatus end_judge_session(const ArkModContext* ctx, uint64_t session_id);
    ArkInputJudgeExtStatus set_input_lane_range(const ArkModContext* ctx,
                                                uint64_t session_id,
                                                float lane_from,
                                                float lane_to) noexcept;
    ArkInputJudgeExtStatus clear_input_lane_range(const ArkModContext* ctx,
                                                  uint64_t session_id) noexcept;
    ArkInputJudgeExtStatus set_group_judge_transform(const ArkModContext* ctx,
                                                     uint64_t session_id,
                                                     uint32_t group_id,
                                                     const ArkGroupJudgeTransform* transform) noexcept;
    ArkInputJudgeExtStatus stage_chart_ignore_mirror(const ArkModContext* ctx,
                                                     const ArkChartIgnoreMirrorDesc* desc,
                                                     const uint32_t* group_ids,
                                                     size_t count);
    ArkInputJudgeExtStatus subscribe_post_judgement_stream(const ArkModContext* ctx,
                                                           ArkPostJudgementStreamFn cb,
                                                           void* user_data,
                                                           uint64_t* out_sub_id);
    ArkInputJudgeExtStatus unsubscribe_post_judgement_stream(const ArkModContext* ctx,
                                                             uint64_t sub_id);
    void unregister_mod(const char* mod_id);

    /* Chart-build ignoremirror lookup (bound into IChartPipelinePort) */
    [[nodiscard]] bool is_group_ignore_mirror_staged(uint32_t group_id, size_t total_groups) const noexcept;
    [[nodiscard]] std::vector<uint32_t> staged_ignore_mirror_groups() const;

    /* Runtime inspection & per-group lookup (120Hz lock-free read path) */
    [[nodiscard]] bool has_active_session() const noexcept {
        return session_active_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint32_t active_group_count() const noexcept {
        return session_active_.load(std::memory_order_acquire)
                   ? static_cast<uint32_t>(groups_.size())
                   : 0u;
    }
    [[nodiscard]] const GroupJudgeState* inspect_group(uint32_t group_id) const noexcept {
        if (!session_active_.load(std::memory_order_acquire) || group_id >= groups_.size()) return nullptr;
        return &groups_[group_id];
    }
    [[nodiscard]] bool has_active_lane_range(float& out_from, float& out_to) const noexcept;
    [[nodiscard]] bool is_group_autoplay(uint32_t group_id) const noexcept;
    [[nodiscard]] bool is_group_no_input(uint32_t group_id) const noexcept;
    [[nodiscard]] bool is_group_no_clip(uint32_t group_id) const noexcept;
    [[nodiscard]] bool is_note_manual_input_blocked(const void* logic_note) const noexcept;

    /* Per-group autoplay continuous tick (driven on active session frames) */
    void tick_per_group_autoplay(void* game_model, int32_t now_ms) noexcept;

    /* Post-judgement event stream dispatch (zero heap alloc on hot path) */
    void emit_post_judgement(const ArkJudgementStreamEvent& ev) noexcept;
    void on_post_judgement_bus_event(const NoteJudgedEvent& ev,
                                     const GameplayTelemetry& telemetry,
                                     int32_t live_score) noexcept;

    /* Camera projection helper (ARM64 x8 indirect return or test hook) */
    bool project_world(const void* camera_or_ctrl,
                       const float world[3],
                       float out_screen[2]) const noexcept;
    void set_test_project_fn(TestProjectFn fn, void* user_data = nullptr) noexcept {
        test_project_fn_ = fn;
        test_project_ud_ = user_data;
    }

    /* Feedback projection world-shift dispatch (used by cocos2d::Camera::project hook & tests) */
    void push_feedback_note(const void* logic_note) noexcept;
    void pop_feedback_note() noexcept;
    bool project_sustain_feedback(void* logic_note, float screen[2]) const noexcept;
    bool transform_feedback_world(const float in_world[3], float out_world[3]) const noexcept;

    /* Pure deterministic evaluators (shared by live hooks & host unit tests) */
    [[nodiscard]] static uint32_t compute_ground_ray_lane(const float ray_origin[3],
                                                          const float ray_dir[3],
                                                          float lane_from,
                                                          float lane_to) noexcept;
    [[nodiscard]] static uint32_t clamp_ground_point_to_lane(float ground_x,
                                                             float ground_z,
                                                             float lane_from,
                                                             float lane_to) noexcept;
    [[nodiscard]] static bool compute_ground_radius(float width,
                                                    float height,
                                                    float out_radius[2],
                                                    float fov_deg = 50.0f) noexcept;
    [[nodiscard]] static bool evaluate_ground_note_hit(float note_native_lane,
                                                       int32_t touch_lane,
                                                       float touch_x,
                                                       float touch_y,
                                                       float design_height,
                                                       const float ground_radius[2],
                                                       const GroupJudgeState& group,
                                                       const float projected_screen[2]) noexcept;
    [[nodiscard]] static bool evaluate_arctap_hit(const float center[2],
                                                  float width,
                                                  const float touch_ray[6],
                                                  float touch_x,
                                                  float touch_y,
                                                  float design_height,
                                                  const float arctap_screen_scale[2],
                                                  const GroupJudgeState& group,
                                                  const float projected_screen[2],
                                                  float half_width = -1.0f,
                                                  const float native_point[2] = nullptr) noexcept;
    [[nodiscard]] static bool evaluate_arc_hit(const float center[2],
                                               float start_y_factor,
                                               bool zero_duration,
                                               const float touch_ray[6],
                                               const float native_point[2],
                                               const float arctap_screen_scale[2],
                                               const GroupJudgeState& group,
                                               const float projected_world_screen[2],
                                               const float projected_touch_screen[2]) noexcept;
    static void shift_feedback_world(const GroupJudgeState& group,
                                     const float base_world[3],
                                     float out_world[3]) noexcept;
    static void shift_ground_feedback_world(const GroupJudgeState& group,
                                            float note_native_lane,
                                            float out_world[3]) noexcept;
    [[nodiscard]] static ArkJudgementKind remap_judgement_kind(const GroupJudgeState& group,
                                                               ArkJudgementKind raw_kind) noexcept;
    static void judgement_kind_to_native(ArkJudgementKind kind,
                                         int32_t& out_grade,
                                         int32_t& out_early_late) noexcept;
    [[nodiscard]] static ArkJudgementKind native_to_judgement_kind(int32_t grade,
                                                                   int32_t early_late,
                                                                   bool early_miss = false) noexcept;
    [[nodiscard]] static bool should_skip_note_clip(const GroupJudgeState& group) noexcept {
        return (group.flags & ARK_JUDGE_GROUP_FLAG_NO_CLIP) != 0u;
    }
    [[nodiscard]] static int32_t effective_arc_early_start_ms(const GroupJudgeState& group,
                                                              int32_t start_ms,
                                                              int32_t pure_window_ms) noexcept {
        return ((group.flags & ARK_JUDGE_GROUP_FLAG_EARLY_JUDGE) != 0u && pure_window_ms > 0)
                   ? (start_ms - pure_window_ms)
                   : start_ms;
    }
    [[nodiscard]] static int32_t effective_tail_grace_ms(const GroupJudgeState& group,
                                                         int32_t end_ms,
                                                         int32_t tail_window_ms) noexcept {
        return ((group.flags & ARK_JUDGE_GROUP_FLAG_SLOPPY_JUDGE) != 0u && tail_window_ms > 0)
                   ? (end_ms + tail_window_ms)
                   : end_ms;
    }
    [[nodiscard]] static bool is_note_autoplay_due(const GroupJudgeState& group,
                                                   int32_t note_time_ms,
                                                   int32_t now_ms,
                                                   int32_t window_ms = 0) noexcept {
        if ((group.flags & ARK_JUDGE_GROUP_FLAG_AUTOPLAY) == 0u) return false;
        const int32_t w = window_ms > 0 ? window_ms : 0;
        return now_ms >= (note_time_ms - w);
    }

    /* Hook entry points called by static detours */
    using TouchStartFn = void (*)(void* game_model, void* touch, int32_t lane_override);
    using TouchMoveActiveFn = void* (*)(void* game_model);
    [[nodiscard]] bool can_stage_tap_lanes() const noexcept { return tap_settle_installed_; }
    void on_touch_start(void* game_model, void* touch, int32_t lane_override, TouchStartFn next);
    void* on_touch_move_active(void* game_model, TouchMoveActiveFn next);
    [[nodiscard]] std::optional<bool> on_arctap_hit(void* game_model, const void* tap,
                                                   const void* parent_arc, const float point[3],
                                                   const float center[2], float width, float half_width) const;
    static void restore_tap_lanes(void* game_model) noexcept;
    uint64_t on_ground_ray_to_lane(void* game_model,
                                   const float* ray,
                                   uint64_t native_result) noexcept;
    using ArcMatchesPointFn = bool (*)(void*, const float*, void*, bool);
    bool on_arc_matches_point(void* game_model, const float* point, void* logic_arc, bool mode,
                              ArcMatchesPointFn next) noexcept;
    [[nodiscard]] std::optional<bool> on_arc_hit(void* game_model, const float* native_point,
                                                 const float* center) const noexcept;
    void on_score_register_judge(void* score_state,
                                 void* logic_note,
                                 uint32_t judge_type,
                                 uint32_t early_late,
                                 int32_t hit_time_ms,
                                 int32_t extra,
                                 uintptr_t (*orig_judge)(void*, void*, uint32_t, uint32_t, int32_t, int32_t),
                                 void (*orig_miss)(void*, void*, int32_t),
                                 uintptr_t& out_ret) noexcept;
    void on_score_register_miss(void* score_state,
                                void* logic_note,
                                int32_t time_ms,
                                uintptr_t (*orig_judge)(void*, void*, uint32_t, uint32_t, int32_t, int32_t),
                                void (*orig_miss)(void*, void*, int32_t)) noexcept;
    void on_scene_note_hit(void* game_scene,
                           void* logic_note,
                           int32_t judge_type,
                           int32_t early_late,
                           void (*orig_hit)(void*, void*, int32_t, int32_t),
                           void (*orig_miss)(void*, void*)) noexcept;
    void on_scene_note_miss(void* game_scene,
                            void* logic_note,
                            void (*orig_hit)(void*, void*, int32_t, int32_t),
                            void (*orig_miss)(void*, void*)) noexcept;
    bool should_skip_arc_clip(void* render_arc) const noexcept;

    static InputJudgeExtService* active_instance() noexcept;

private:
    bool transform_note_feedback(const void* note, const float in_world[3], float out_world[3]) const noexcept;
    struct StreamSubscriber {
        uint64_t id = 0;
        ArkPostJudgementStreamFn cb = nullptr;
        void* user_data = nullptr;
        std::string owner_mod_id;
        bool active = false;
    };

    void init_api_table();
    ArkInputJudgeExtStatus authenticate(const ArkModContext* ctx,
                                        std::string_view& out_mod_id,
                                        core::OwnerToken& out_owner) const noexcept;
    ArkInputJudgeExtStatus enforce_offline_write(std::string_view reason,
                                                 bool hot_path,
                                                 const core::OwnerToken& owner = {}) noexcept;
    void clear_session_locked() noexcept;
    void clear_staged_ignore_mirror_locked() noexcept;
    void log(ArkLogLevel level, std::string_view msg) const;

    InputJudgeExtServiceConfig cfg_;
    AdvancedInputService* adv_input_ = nullptr;
    bindings::BindingsHolder bindings_{};
    core::ModBus* bus_ = nullptr;
    bool exported_ = false;
    ArkInputJudgeExtAPI api_{};

    core::NativeHookRegistry* registry_ = nullptr;
    std::vector<uint64_t> hook_handles_;
    bool installed_ = false;
    bool score_hooks_installed_ = false;
    uint32_t installed_input_caps_ = 0;
    bool tap_settle_installed_ = false;
    uintptr_t camera_controller_project_addr_ = 0;
    uintptr_t cocos_camera_project_addr_ = 0;

    mutable std::mutex control_mutex_;
    core::ResourceDomain ownership_;
    std::atomic<ArkSandboxMode> sandbox_mode_{ARK_SANDBOX_STANDARD};
    std::atomic<bool> session_active_{false};
    uint64_t active_session_id_ = 0;
    uint64_t next_session_id_ = 1;
    std::string session_owner_mod_;
    core::OwnerToken session_owner_token_;
    bool write_latched_ = false;
    uint64_t write_latched_run_id_ = 0;
    core::OwnerToken write_latched_owner_;

    /* Preallocated contiguous per-group transform array (120Hz lock-free reads, 0 heap allocs) */
    std::vector<GroupJudgeState> groups_;
    std::atomic<bool> lane_range_active_{false};
    std::atomic<float> lane_from_{1.0f};
    std::atomic<float> lane_to_{4.0f};

    /* Staged chart-build ignoremirror timing group IDs */
    mutable std::mutex staged_mutex_;
    bool staged_ignore_mirror_active_ = false;
    std::string staged_owner_mod_;
    std::string staged_song_id_;
    int32_t staged_difficulty_ = -1;
    uint64_t staged_scene_generation_ = 0;
    std::vector<uint32_t> staged_ignore_mirror_groups_;

    /* Fixed-capacity post-judgement stream subscriber table (0 heap allocs on emit) */
    mutable std::mutex stream_mutex_;
    std::array<StreamSubscriber, kMaxStreamSubscribers> stream_subs_{};
    std::atomic<uint32_t> active_stream_sub_count_{0};
    uint64_t next_sub_id_ = 1;

    /* Feedback alignment handoff between ScoreState::{hit,miss} and GameScene::{onNoteHit,onNoteMiss} */
    const void* last_remapped_note_ = nullptr;
    ArkJudgementKind last_remapped_kind_ = ARK_JUDGEMENT_MAX;

    TestProjectFn test_project_fn_ = nullptr;
    void* test_project_ud_ = nullptr;
};

} // namespace ark::runtime
