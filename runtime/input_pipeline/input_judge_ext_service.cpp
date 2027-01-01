#include "input_pipeline/input_judge_ext_service.hpp"
#include "host/generated/ark_input_judge_ext_api.generated.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>

#include "ark/core/signature_resolver.hpp"
#include "game/arctap_entry.hpp"
#include "game/targets.hpp"
#include "game/views/gameplay_views.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

namespace {

constexpr std::string_view kHookOwner = "ark:input_judge_ext";

using GroundRayToLaneFn = uint64_t (*)(void* game_model, const float* ray);
using ArcMatchesPointFn = bool (*)(void* game_model, const float* point, void* logic_arc, bool mode);
using ScoreRegisterJudgeFn = uintptr_t (*)(void* score_state,
                                           void* logic_note,
                                           uint32_t judge_type,
                                           uint32_t early_late,
                                           int32_t hit_time_ms,
                                           int32_t extra);
using ScoreRegisterMissFn = void (*)(void* score_state, void* logic_note, int32_t time_ms);
using SceneOnNoteHitFn = void (*)(void* game_scene, void* logic_note, int32_t judge_type, int32_t early_late);
using SceneOnNoteMissFn = void (*)(void* game_scene, void* logic_note);
using EmitTapBurstFn = void (*)(void* track_layer, void* logic_note, int32_t judge_type, int32_t early_late);
using EmitSustainFn = void (*)(void* emitter, void* logic_note, const float* screen);
using RenderArcClipFn = void (*)(void* render_arc);

struct JudgeExtHookState {
    std::atomic<InputJudgeExtService*> instance{nullptr};
    std::atomic<void* const*> next_ground_ray{nullptr};
    std::atomic<void* const*> next_tap_settle{nullptr};
    std::atomic<void* const*> next_arc_matches{nullptr};
    std::atomic<void* const*> next_camera_project{nullptr};
    std::atomic<void* const*> next_score_judge{nullptr};
    std::atomic<void* const*> next_score_miss{nullptr};
    std::atomic<void* const*> next_scene_hit{nullptr};
    std::atomic<void* const*> next_scene_miss{nullptr};
    std::atomic<void* const*> next_tap_burst{nullptr};
    std::atomic<void* const*> next_sustain_particles{nullptr};
    std::atomic<void* const*> next_arc_clip{nullptr};
};

JudgeExtHookState& judge_ext_hooks() noexcept {
    static JudgeExtHookState s;
    return s;
}

template <typename Fn>
Fn load_next(const std::atomic<void* const*>& slot_atomic) noexcept {
    void* const* slot = slot_atomic.load(std::memory_order_acquire);
    if (!slot) return nullptr;
    return reinterpret_cast<Fn>(
        reinterpret_cast<const std::atomic<void*>*>(slot)->load(std::memory_order_acquire));
}

struct FeedbackNoteStack {
    static constexpr size_t kCapacity = 8u;
    const void* notes[kCapacity]{};
    size_t depth = 0;
};

FeedbackNoteStack& thread_feedback_stack() noexcept {
    static thread_local FeedbackNoteStack stack;
    return stack;
}

struct ScopedFeedbackNote {
    InputJudgeExtService* svc = nullptr;
    ScopedFeedbackNote(InputJudgeExtService* s, const void* note) noexcept : svc(s) {
        if (svc && note) svc->push_feedback_note(note);
        else svc = nullptr;
    }
    ~ScopedFeedbackNote() {
        if (svc) svc->pop_feedback_note();
    }
};

// Native touch_start compares NotePosition::touch_lane inline against two packed lanes.
// Stage only the differing comparisons, then undo them before native scoring/feedback.
struct TouchCandidates {
    struct Change {
        bindings::NotePositionView position;
        int32_t original;
        int32_t candidate;
        size_t references = 0;
    };
    void* model;
    float x, y, height;
    float radius[2]{};
    bool projected = false;
    bool ground_processed = false;
    // Keep touch_start allocation-free. On overflow leave the entire candidate set native.
    std::array<Change, 64> lanes;
    size_t count = 0;
    TouchCandidates* previous = nullptr;
    static thread_local TouchCandidates* current;

    TouchCandidates(void* game, float tx, float ty, const Vec2f& win, float fov_deg = 50.0f)
        : model(game), x(tx), y(ty), height(win.y), previous(current) {
        projected = InputJudgeExtService::compute_ground_radius(win.x, win.y, radius, fov_deg);
        current = this;
    }
    void restore() noexcept {
        for (size_t i = 0; i < count; ++i) lanes[i].position.set_touch_lane(lanes[i].original);
        count = 0;
    }
    ~TouchCandidates() {
        restore();
        current = previous;
    }
};
thread_local TouchCandidates* TouchCandidates::current = nullptr;

// Native touch_move builds one active record per ground ray before iterating
// notes. Keep the ACE lane for each of those touches, including sky-only rays.
struct MoveLanes {
    void* model;
    std::array<int32_t, 64> lanes{};
    size_t count = 0;
    static thread_local MoveLanes* current;
    MoveLanes* previous = current;
    explicit MoveLanes(void* game) : model(game) { current = this; }
    ~MoveLanes() { current = previous; }
};
thread_local MoveLanes* MoveLanes::current = nullptr;

bool hooked_tap_settle(void* model, void* note, int32_t touch_id) {
    InputJudgeExtService::restore_tap_lanes(model);
    using Fn = bool (*)(void*, void*, int32_t);
    auto next = load_next<Fn>(judge_ext_hooks().next_tap_settle);
    return next && next(model, note, touch_id);
}

uint64_t hooked_ground_ray_to_lane(void* game_model, const float* ray) {
    auto next = load_next<GroundRayToLaneFn>(judge_ext_hooks().next_ground_ray);
    const uint64_t native_res = next ? next(game_model, ray) : 0u;
    if (auto* svc = judge_ext_hooks().instance.load(std::memory_order_acquire)) {
        return svc->on_ground_ray_to_lane(game_model, ray, native_res);
    }
    return native_res;
}

// arcMatchesPoint performs native timing/trace/state checks before its shared
// collision call. Only the latter is allowed to replace the spatial predicate.
struct ScopedArcTarget {
    void* model;
    void* arc;
    static thread_local ScopedArcTarget* current;
    ScopedArcTarget* previous = current;
    ScopedArcTarget(void* game, void* note) : model(game), arc(note) { current = this; }
    ~ScopedArcTarget() { current = previous; }
};
thread_local ScopedArcTarget* ScopedArcTarget::current = nullptr;

bool hooked_arc_matches_point(void* game_model, const float* point, void* logic_arc, bool mode) {
    auto next = load_next<ArcMatchesPointFn>(judge_ext_hooks().next_arc_matches);
    auto* svc = judge_ext_hooks().instance.load(std::memory_order_acquire);
    if (svc) return svc->on_arc_matches_point(game_model, point, logic_arc, mode, next);
    return next && next(game_model, point, logic_arc, mode);
}

void dispatch_camera_project_hook(void* camera, const float* world, float* out_screen) noexcept {
    void* const* next_slot = judge_ext_hooks().next_camera_project.load(std::memory_order_acquire);
    uintptr_t next_addr = 0;
    if (next_slot) {
        next_addr = reinterpret_cast<uintptr_t>(
            reinterpret_cast<const std::atomic<void*>*>(next_slot)->load(std::memory_order_acquire));
    }
    if (!next_addr) {
        if (out_screen) {
            out_screen[0] = 0.0f;
            out_screen[1] = 0.0f;
        }
        return;
    }
    const float* effective_world = world;
    float shifted[3]{};
    if (world) {
        if (auto* svc = judge_ext_hooks().instance.load(std::memory_order_acquire)) {
            if (svc->transform_feedback_world(world, shifted)) {
                effective_world = shifted;
            }
        }
    }
    bindings::call_camera_project_x8(next_addr, camera, effective_world, out_screen);
}

uintptr_t hooked_score_register_judge(void* score_state,
                                      void* logic_note,
                                      uint32_t judge_type,
                                      uint32_t early_late,
                                      int32_t hit_time_ms,
                                      int32_t extra) {
    auto orig_judge = load_next<ScoreRegisterJudgeFn>(judge_ext_hooks().next_score_judge);
    auto orig_miss = load_next<ScoreRegisterMissFn>(judge_ext_hooks().next_score_miss);
    if (auto* svc = judge_ext_hooks().instance.load(std::memory_order_acquire)) {
        uintptr_t ret = 0;
        svc->on_score_register_judge(score_state, logic_note, judge_type, early_late,
                                     hit_time_ms, extra, orig_judge, orig_miss, ret);
        return ret;
    }
    return orig_judge ? orig_judge(score_state, logic_note, judge_type, early_late, hit_time_ms, extra) : 0u;
}

void hooked_score_register_miss(void* score_state, void* logic_note, int32_t time_ms) {
    auto orig_judge = load_next<ScoreRegisterJudgeFn>(judge_ext_hooks().next_score_judge);
    auto orig_miss = load_next<ScoreRegisterMissFn>(judge_ext_hooks().next_score_miss);
    if (auto* svc = judge_ext_hooks().instance.load(std::memory_order_acquire)) {
        svc->on_score_register_miss(score_state, logic_note, time_ms, orig_judge, orig_miss);
        return;
    }
    if (orig_miss) orig_miss(score_state, logic_note, time_ms);
}

void hooked_scene_on_note_hit(void* game_scene, void* logic_note, int32_t judge_type, int32_t early_late) {
    auto orig_hit = load_next<SceneOnNoteHitFn>(judge_ext_hooks().next_scene_hit);
    auto orig_miss = load_next<SceneOnNoteMissFn>(judge_ext_hooks().next_scene_miss);
    if (auto* svc = judge_ext_hooks().instance.load(std::memory_order_acquire)) {
        svc->on_scene_note_hit(game_scene, logic_note, judge_type, early_late, orig_hit, orig_miss);
        return;
    }
    if (orig_hit) orig_hit(game_scene, logic_note, judge_type, early_late);
}

void hooked_scene_on_note_miss(void* game_scene, void* logic_note) {
    auto orig_hit = load_next<SceneOnNoteHitFn>(judge_ext_hooks().next_scene_hit);
    auto orig_miss = load_next<SceneOnNoteMissFn>(judge_ext_hooks().next_scene_miss);
    if (auto* svc = judge_ext_hooks().instance.load(std::memory_order_acquire)) {
        svc->on_scene_note_miss(game_scene, logic_note, orig_hit, orig_miss);
        return;
    }
    if (orig_miss) orig_miss(game_scene, logic_note);
}

void hooked_track_emit_tap_burst(void* track_layer, void* logic_note, int32_t judge_type, int32_t early_late) {
    auto* svc = judge_ext_hooks().instance.load(std::memory_order_acquire);
    ScopedFeedbackNote scope(svc, logic_note);
    if (auto orig = load_next<EmitTapBurstFn>(judge_ext_hooks().next_tap_burst)) {
        orig(track_layer, logic_note, judge_type, early_late);
    }
}

// TrackLayer::updateSustainParticles visits a whole note vector. Only the emitter
// receives one LogicNote and its projected position. Never scope a batch as a note.
void hooked_emit_sustain(void* emitter, void* logic_note, const float* screen) {
    auto orig = load_next<EmitSustainFn>(judge_ext_hooks().next_sustain_particles);
    if (!orig) return;
    auto* svc = judge_ext_hooks().instance.load(std::memory_order_acquire);
    float shifted[2]{};
    if (svc && screen && svc->project_sustain_feedback(logic_note, shifted)) {
        screen = shifted;
    }
    orig(emitter, logic_note, screen);
}

void hooked_render_arc_clip(void* render_arc) {
    auto* svc = judge_ext_hooks().instance.load(std::memory_order_acquire);
    if (svc && svc->should_skip_arc_clip(render_arc)) {
        return;
    }
    if (auto orig = load_next<RenderArcClipFn>(judge_ext_hooks().next_arc_clip)) {
        orig(render_arc);
    }
}

inline float live_vertical_fov_deg(void* game_model,
                                   const bindings::ResolvedBindings& b,
                                   bool opaque_camera_for_test) noexcept {
    if (!game_model || opaque_camera_for_test || !b.verified_layout) return 50.0f;
    const auto ctrl = bindings::GameModelView(game_model, b).camera_controller();
    if (!ctrl) return 50.0f;
    const auto cam = ctrl.camera();
    if (!cam) return 50.0f;
    const float fov = cam.field_of_view();
    return (std::isfinite(fov) && fov >= 10.0f && fov <= 170.0f) ? fov : 50.0f;
}

inline void sky_ray_intersect_z(const float ray[6], float target_z, float out_xy[2]) noexcept {
    const float dist = (target_z - ray[2]) / ray[5];
    out_xy[0] = ray[0] + ray[3] * dist;
    out_xy[1] = ray[1] + ray[4] * dist;
}

} // namespace

InputJudgeExtService::InputJudgeExtService(InputJudgeExtServiceConfig config)
    : cfg_(config) {
    init_api_table();
    judge_ext_hooks().instance.store(this, std::memory_order_release);
}

InputJudgeExtService::~InputJudgeExtService() {
    uninstall();
    unexport();
    InputJudgeExtService* expected = this;
    (void)judge_ext_hooks().instance.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

void InputJudgeExtService::log(ArkLogLevel level, std::string_view msg) const {
    if (cfg_.logger) cfg_.logger->log(level, "InputJudgeExt", msg);
}

InputJudgeExtService* InputJudgeExtService::active_instance() noexcept {
    return judge_ext_hooks().instance.load(std::memory_order_acquire);
}

void InputJudgeExtService::init_api_table() {
    const auto fn_caps = []() -> uint32_t {
        auto* svc = active_instance();
        return svc ? svc->get_capabilities() : 0u;
    };
    const auto fn_begin = [](const ArkModContext* ctx, uint32_t count, uint64_t* out_id) -> ArkInputJudgeExtStatus {
        auto* svc = active_instance();
        return svc ? svc->begin_judge_session(ctx, count, out_id) : ARK_INPUT_JUDGE_UNAVAILABLE;
    };
    const auto fn_end = [](const ArkModContext* ctx, uint64_t id) -> ArkInputJudgeExtStatus {
        auto* svc = active_instance();
        return svc ? svc->end_judge_session(ctx, id) : ARK_INPUT_JUDGE_UNAVAILABLE;
    };
    const auto fn_set_lane = [](const ArkModContext* ctx, uint64_t id, float from, float to) -> ArkInputJudgeExtStatus {
        auto* svc = active_instance();
        return svc ? svc->set_input_lane_range(ctx, id, from, to) : ARK_INPUT_JUDGE_UNAVAILABLE;
    };
    const auto fn_clear_lane = [](const ArkModContext* ctx, uint64_t id) -> ArkInputJudgeExtStatus {
        auto* svc = active_instance();
        return svc ? svc->clear_input_lane_range(ctx, id) : ARK_INPUT_JUDGE_UNAVAILABLE;
    };
    const auto fn_set_group = [](const ArkModContext* ctx, uint64_t id, uint32_t gid,
                                 const ArkGroupJudgeTransform* tr) -> ArkInputJudgeExtStatus {
        auto* svc = active_instance();
        return svc ? svc->set_group_judge_transform(ctx, id, gid, tr) : ARK_INPUT_JUDGE_UNAVAILABLE;
    };
    const auto fn_stage_mirror = [](const ArkModContext* ctx, const ArkChartIgnoreMirrorDesc* desc,
                                    const uint32_t* gids, size_t count) -> ArkInputJudgeExtStatus {
        auto* svc = active_instance();
        return svc ? svc->stage_chart_ignore_mirror(ctx, desc, gids, count) : ARK_INPUT_JUDGE_UNAVAILABLE;
    };
    const auto fn_sub_stream = [](const ArkModContext* ctx, ArkPostJudgementStreamFn cb,
                                  void* ud, uint64_t* out_sub) -> ArkInputJudgeExtStatus {
        auto* svc = active_instance();
        return svc ? svc->subscribe_post_judgement_stream(ctx, cb, ud, out_sub) : ARK_INPUT_JUDGE_UNAVAILABLE;
    };
    const auto fn_unsub_stream = [](const ArkModContext* ctx, uint64_t sub_id) -> ArkInputJudgeExtStatus {
        auto* svc = active_instance();
        return svc ? svc->unsubscribe_post_judgement_stream(ctx, sub_id) : ARK_INPUT_JUDGE_UNAVAILABLE;
    };
    const auto fn_unreg = [](const char* mod_id) {
        if (auto* svc = active_instance()) svc->unregister_mod(mod_id);
    };

    api_ = idl::make_ArkInputJudgeExtAPI(
        fn_caps, fn_begin, fn_end, fn_set_lane, fn_clear_lane,
        fn_set_group, fn_stage_mirror, fn_sub_stream, fn_unsub_stream, fn_unreg);
}

bool InputJudgeExtService::export_to_mod_bus(core::ModBus& bus) {
    judge_ext_hooks().instance.store(this, std::memory_order_release);
    bus_ = &bus;
    if (exported_) return true;
    exported_ = idl::export_api(bus, api_);
    return exported_;
}

void InputJudgeExtService::unexport() {
    if (exported_ && bus_) {
        idl::unexport_api(*bus_, api_);
        exported_ = false;
    }
    bus_ = nullptr;
    InputJudgeExtService* expected = this;
    (void)judge_ext_hooks().instance.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

InputJudgeExtSignatureStatus InputJudgeExtService::verify_host_signatures(
    const core::IBinaryImage& image) const {
    using GS = bindings::GameplaySeams;
    using AI = bindings::AdvancedInputSignatures;
    using NP = bindings::NotePipelineSignatures;
    core::SignatureResolver sig(image);
    InputJudgeExtSignatureStatus st{};
    st.camera_controller_project_ok = sig.verify_entry(GS::kCameraControllerProject).has_value();
    st.cocos_camera_project_ok      = sig.verify_entry(GS::kCocosCameraProject).has_value();
    st.ground_ray_to_lane_ok        = sig.verify_entry(AI::kGroundRayToLane).has_value();
    st.arc_matches_point_ok         = sig.verify_entry(AI::kArcMatchesPoint).has_value();
    st.on_note_hit_ok               = sig.verify_entry(GS::kGameSceneOnNoteHit).has_value();
    st.on_note_miss_ok              = sig.verify_entry(GS::kGameSceneOnNoteMiss).has_value();
    st.emit_tap_burst_ok            = sig.verify_entry(GS::kTrackLayerEmitTapBurst).has_value();
    st.emit_sustain_ok  = sig.verify_entry(GS::kSustainBurst).has_value();
    st.score_register_judge_ok      = sig.verify_entry(NP::kScoreStateRegisterJudge).has_value();
    st.score_register_miss_ok       = sig.verify_entry(NP::kScoreStateRegisterMiss).has_value();
    st.render_arc_clip_mesh_ok      = sig.verify_entry(GS::kRenderArcClip).has_value();
    return st;
}

bool InputJudgeExtService::install(const core::IBinaryImage& image,
                                   core::NativeHookRegistry& registry,
                                   core::ModBus* bus) {
    if (installed_) return true;
    bindings_.set_from_image(image);
    registry_ = &registry;
    judge_ext_hooks().instance.store(this, std::memory_order_release);
    if (bus && !exported_) {
        (void)export_to_mod_bus(*bus);
    }

    using GS = bindings::GameplaySeams;
    using AI = bindings::AdvancedInputSignatures;
    using NP = bindings::NotePipelineSignatures;

    core::SignatureResolver sig(image);
    if (auto addr = sig.verify_entry(GS::kCameraControllerProject)) {
        camera_controller_project_addr_ = *addr;
    }
    if (auto addr = sig.verify_entry(GS::kCocosCameraProject)) {
        cocos_camera_project_addr_ = *addr;
    }

    if (!registry.is_inline_hooking_available()) {
        return true;
    }

    auto& g = judge_ext_hooks();
    auto install_inline = [&](const core::VerifiedEntry& entry,
                              void* detour,
                              int32_t priority,
                              std::atomic<void* const*>& next_slot) -> bool {
        ArkHookResult res{};
        if (!registry.hook_inline_verified(kHookOwner, entry, detour, priority, &res)) {
            return false;
        }
        hook_handles_.push_back(res.handle);
        next_slot.store(res.next_fn_slot, std::memory_order_release);
        return true;
    };

    const bool lane_ok = install_inline(
        AI::kGroundRayToLane, reinterpret_cast<void*>(&hooked_ground_ray_to_lane), 20, g.next_ground_ray);
    tap_settle_installed_ = lane_ok && install_inline(
        AI::kTapSettle, reinterpret_cast<void*>(&hooked_tap_settle), 20, g.next_tap_settle);
    const bool arc_ok = install_inline(
        AI::kArcMatchesPoint, reinterpret_cast<void*>(&hooked_arc_matches_point), 20, g.next_arc_matches);

    bindings::set_camera_project_dispatcher(&dispatch_camera_project_hook);
    const bool proj_ok = install_inline(
        GS::kCocosCameraProject, reinterpret_cast<void*>(&bindings::camera_project_hook_entry), 20, g.next_camera_project);
    if (!proj_ok) {
        bindings::set_camera_project_dispatcher(nullptr);
    }

    const bool sj_ok = install_inline(
        NP::kScoreStateRegisterJudge, reinterpret_cast<void*>(&hooked_score_register_judge), 25, g.next_score_judge);
    const bool sm_ok = install_inline(
        NP::kScoreStateRegisterMiss, reinterpret_cast<void*>(&hooked_score_register_miss), 25, g.next_score_miss);
    score_hooks_installed_ = sj_ok && sm_ok;

    const bool sh_ok = install_inline(
        GS::kGameSceneOnNoteHit, reinterpret_cast<void*>(&hooked_scene_on_note_hit), 25, g.next_scene_hit);
    const bool smiss_ok = install_inline(
        GS::kGameSceneOnNoteMiss, reinterpret_cast<void*>(&hooked_scene_on_note_miss), 25, g.next_scene_miss);
    const bool burst_ok = install_inline(
        GS::kTrackLayerEmitTapBurst, reinterpret_cast<void*>(&hooked_track_emit_tap_burst), 20, g.next_tap_burst);
    const bool sust_ok = install_inline(
        GS::kSustainBurst,
        reinterpret_cast<void*>(&hooked_emit_sustain), 20, g.next_sustain_particles);
    const bool clip_ok = install_inline(
        GS::kRenderArcClip, reinterpret_cast<void*>(&hooked_render_arc_clip), 20, g.next_arc_clip);

    if (lane_ok) installed_input_caps_ |= ARK_INPUT_JUDGE_CAP_LANE_RANGE;
    if (clip_ok) installed_input_caps_ |= ARK_INPUT_JUDGE_CAP_NO_CLIP;
    if (score_hooks_installed_ && sh_ok && smiss_ok) installed_input_caps_ |= ARK_INPUT_JUDGE_CAP_JUDGE_MAP;
    if (proj_ok && sh_ok && smiss_ok && burst_ok && sust_ok) installed_input_caps_ |= ARK_INPUT_JUDGE_CAP_FEEDBACK_OFFSET;
    const auto input = adv_input_ ? adv_input_->status() : AdvancedInputStatus{};
    if (input.continuous_hooked) installed_input_caps_ |= ARK_INPUT_JUDGE_CAP_AUTOPLAY;
    if (tap_settle_installed_ && arc_ok && input.touch_start_hooked && input.touch_move_hooked && input.arctap_hit_hooked &&
        adv_input_->has_arctap_judge_site() && camera_controller_project_addr_ && cfg_.gameplay) {
        installed_input_caps_ |= ARK_INPUT_JUDGE_CAP_JUDGE_TRANSFORM;
    }
    installed_ = lane_ok || arc_ok || proj_ok || sj_ok || sm_ok || sh_ok || smiss_ok || burst_ok || sust_ok || clip_ok;
    log(ARK_LOG_INFO,
        "Installed input_judge_ext hooks (lane=" + std::to_string(lane_ok) +
            " tap_settle=" + std::to_string(tap_settle_installed_) +
            " transform=" + std::to_string((installed_input_caps_ & ARK_INPUT_JUDGE_CAP_JUDGE_TRANSFORM) != 0) +
            " arc=" + std::to_string(arc_ok) +
            " proj=" + std::to_string(proj_ok) +
            " score=" + std::to_string(score_hooks_installed_) +
            " feedback=" + std::to_string(sh_ok && smiss_ok && burst_ok && sust_ok) +
            " noclip=" + std::to_string(clip_ok) + ")");
    return installed_;
}

void InputJudgeExtService::uninstall() {
    auto& g = judge_ext_hooks();
    bindings::set_camera_project_dispatcher(nullptr);
    if (registry_) {
        for (const uint64_t h : hook_handles_) {
            registry_->unhook(h, kHookOwner);
        }
        hook_handles_.clear();
        registry_ = nullptr;
    }
    g.next_ground_ray.store(nullptr, std::memory_order_release);
    g.next_tap_settle.store(nullptr, std::memory_order_release);
    tap_settle_installed_ = false;
    installed_input_caps_ = 0;
    g.next_arc_matches.store(nullptr, std::memory_order_release);
    g.next_camera_project.store(nullptr, std::memory_order_release);
    g.next_score_judge.store(nullptr, std::memory_order_release);
    g.next_score_miss.store(nullptr, std::memory_order_release);
    g.next_scene_hit.store(nullptr, std::memory_order_release);
    g.next_scene_miss.store(nullptr, std::memory_order_release);
    g.next_tap_burst.store(nullptr, std::memory_order_release);
    g.next_sustain_particles.store(nullptr, std::memory_order_release);
    g.next_arc_clip.store(nullptr, std::memory_order_release);
    installed_ = false;
    score_hooks_installed_ = false;
    camera_controller_project_addr_ = 0;
    cocos_camera_project_addr_ = 0;

    {
        std::lock_guard lock(control_mutex_);
        clear_session_locked();
    }
    {
        std::lock_guard lock(staged_mutex_);
        clear_staged_ignore_mirror_locked();
    }
    {
        std::lock_guard lock(stream_mutex_);
        for (auto& sub : stream_subs_) {
            sub = StreamSubscriber{};
        }
        active_stream_sub_count_.store(0u, std::memory_order_release);
    }
}

void InputJudgeExtService::set_sandbox_mode(ArkSandboxMode mode) noexcept {
    sandbox_mode_.store(mode, std::memory_order_release);
    if (mode != ARK_SANDBOX_OFFLINE) {
        std::lock_guard lock(control_mutex_);
        clear_session_locked();
        write_latched_ = false;
        std::lock_guard slock(staged_mutex_);
        clear_staged_ignore_mirror_locked();
    }
}

void InputJudgeExtService::on_scene_exit(void* /*scene*/) noexcept {
    {
        std::lock_guard lock(control_mutex_);
        clear_session_locked();
        write_latched_ = false;
        last_remapped_note_ = nullptr;
    }
    {
        std::lock_guard slock(staged_mutex_);
        clear_staged_ignore_mirror_locked();
    }
}

uint32_t InputJudgeExtService::get_capabilities() const noexcept {
    // Availability of a helper or an exported API does not imply an installed detour.
    return installed_input_caps_ | ARK_INPUT_JUDGE_CAP_IGNORE_MIRROR | ARK_INPUT_JUDGE_CAP_POST_STREAM;
}

ArkInputJudgeExtStatus InputJudgeExtService::authenticate(const ArkModContext* ctx,
                                                          std::string_view& out_mod_id,
                                                          core::OwnerToken& out_owner) const noexcept {
    if (!ctx) return ARK_INPUT_JUDGE_INVALID_ARG;
    if (cfg_.mod_bus_facet) {
        out_owner = cfg_.mod_bus_facet->authenticate_context(ctx);
        if (!out_owner || !out_owner->active()) return ARK_INPUT_JUDGE_INVALID_ARG;
        out_mod_id = out_owner->mod_id;
        return ARK_INPUT_JUDGE_OK;
    }
    out_owner = core::current_owner();
    if (out_owner && !out_owner->active()) return ARK_INPUT_JUDGE_INVALID_ARG;
    out_mod_id = out_owner ? std::string_view(out_owner->mod_id) : std::string_view("test.caller");
    return ARK_INPUT_JUDGE_OK;
}

ArkInputJudgeExtStatus InputJudgeExtService::enforce_offline_write(std::string_view reason,
                                                                   bool hot_path,
                                                                   const core::OwnerToken& owner) noexcept {
    if (!cfg_.isolator) return ARK_INPUT_JUDGE_OFFLINE_REQUIRED;
    if (cfg_.isolator->sandbox_mode() != ARK_SANDBOX_OFFLINE) {
        write_latched_ = false;
        write_latched_owner_.reset();
        return ARK_INPUT_JUDGE_OFFLINE_REQUIRED;
    }
    const uint64_t run_id = (cfg_.gameplay && cfg_.gameplay->is_active())
                                ? cfg_.gameplay->run_snapshot().run_id
                                : 0u;
    const core::OwnerToken& eff_owner = owner ? owner : core::current_owner();
    if (hot_path && write_latched_ && write_latched_run_id_ == run_id &&
        write_latched_owner_ == eff_owner) {
        return ARK_INPUT_JUDGE_OK;
    }
    void* scene = cfg_.gameplay ? cfg_.gameplay->active_scene() : nullptr;
    core::OwnerScope owner_scope(eff_owner);
    if (!cfg_.isolator->protect_write(scene, run_id, reason)) {
        write_latched_ = false;
        write_latched_owner_.reset();
        return ARK_INPUT_JUDGE_OFFLINE_REQUIRED;
    }
    write_latched_ = true;
    write_latched_run_id_ = run_id;
    write_latched_owner_ = eff_owner;
    return ARK_INPUT_JUDGE_OK;
}

void InputJudgeExtService::clear_session_locked() noexcept {
    session_active_.store(false, std::memory_order_release);
    lane_range_active_.store(false, std::memory_order_release);
    lane_from_.store(1.0f, std::memory_order_relaxed);
    lane_to_.store(4.0f, std::memory_order_relaxed);
    active_session_id_ = 0;
    session_owner_mod_.clear();
    session_owner_token_.reset();
    groups_.clear();
    last_remapped_note_ = nullptr;
}

void InputJudgeExtService::clear_staged_ignore_mirror_locked() noexcept {
    staged_ignore_mirror_active_ = false;
    staged_owner_mod_.clear();
    staged_song_id_.clear();
    staged_difficulty_ = -1;
    staged_scene_generation_ = 0;
    staged_ignore_mirror_groups_.clear();
}

ArkInputJudgeExtStatus InputJudgeExtService::begin_judge_session(const ArkModContext* ctx,
                                                                 uint32_t group_count,
                                                                 uint64_t* out_session_id) {
    if (!out_session_id || group_count == 0u || group_count > ARK_INPUT_JUDGE_MAX_GROUPS) {
        return ARK_INPUT_JUDGE_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_INPUT_JUDGE_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (const auto st = enforce_offline_write("input_judge_ext.begin_session", /*hot_path=*/false, owner);
        st != ARK_INPUT_JUDGE_OK) {
        return st;
    }
    if (session_active_.load(std::memory_order_acquire) && session_owner_mod_ != mod_id) {
        return ARK_INPUT_JUDGE_SESSION_CONFLICT;
    }

    if (owner && !ownership_.track(mod_id, [this](std::string_view id) {
            std::string copy(id);
            unregister_mod(copy.c_str());
        }, 615, core::ResourceThread::Any)) {
        return ARK_INPUT_JUDGE_UNAVAILABLE;
    }

    groups_.assign(group_count, GroupJudgeState{});
    active_session_id_ = next_session_id_++;
    session_owner_mod_.assign(mod_id.data(), mod_id.size());
    session_owner_token_ = std::move(owner);
    lane_range_active_.store(false, std::memory_order_release);
    lane_from_.store(1.0f, std::memory_order_relaxed);
    lane_to_.store(4.0f, std::memory_order_relaxed);
    session_active_.store(true, std::memory_order_release);
    *out_session_id = active_session_id_;
    return ARK_INPUT_JUDGE_OK;
}

ArkInputJudgeExtStatus InputJudgeExtService::end_judge_session(const ArkModContext* ctx,
                                                               uint64_t session_id) {
    if (session_id == 0u) return ARK_INPUT_JUDGE_INVALID_SESSION;
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_INPUT_JUDGE_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (!session_active_.load(std::memory_order_acquire) || active_session_id_ != session_id ||
        session_owner_mod_ != mod_id) {
        return ARK_INPUT_JUDGE_INVALID_SESSION;
    }
    clear_session_locked();
    return ARK_INPUT_JUDGE_OK;
}

ArkInputJudgeExtStatus InputJudgeExtService::set_input_lane_range(const ArkModContext* ctx,
                                                                  uint64_t session_id,
                                                                  float lane_from,
                                                                  float lane_to) noexcept {
    if (session_id == 0u || !std::isfinite(lane_from) || !std::isfinite(lane_to) || lane_from > lane_to) {
        return ARK_INPUT_JUDGE_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_INPUT_JUDGE_OK) return st;

    if (const auto st = enforce_offline_write("input_judge_ext.lane_range", /*hot_path=*/true, owner);
        st != ARK_INPUT_JUDGE_OK) {
        return st;
    }
    if (!session_active_.load(std::memory_order_acquire) || active_session_id_ != session_id ||
        session_owner_mod_ != mod_id) {
        return ARK_INPUT_JUDGE_INVALID_SESSION;
    }
    // ACE can move the logical lane range entirely outside the physical track.
    lane_from_.store(lane_from, std::memory_order_relaxed);
    lane_to_.store(lane_to, std::memory_order_relaxed);
    lane_range_active_.store(true, std::memory_order_release);
    return ARK_INPUT_JUDGE_OK;
}

ArkInputJudgeExtStatus InputJudgeExtService::clear_input_lane_range(const ArkModContext* ctx,
                                                                    uint64_t session_id) noexcept {
    if (session_id == 0u) return ARK_INPUT_JUDGE_INVALID_SESSION;
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_INPUT_JUDGE_OK) return st;

    if (const auto st = enforce_offline_write("input_judge_ext.lane_range", /*hot_path=*/true, owner);
        st != ARK_INPUT_JUDGE_OK) {
        return st;
    }
    if (!session_active_.load(std::memory_order_acquire) || active_session_id_ != session_id ||
        session_owner_mod_ != mod_id) {
        return ARK_INPUT_JUDGE_INVALID_SESSION;
    }
    lane_range_active_.store(false, std::memory_order_release);
    return ARK_INPUT_JUDGE_OK;
}

ArkInputJudgeExtStatus InputJudgeExtService::set_group_judge_transform(
    const ArkModContext* ctx,
    uint64_t session_id,
    uint32_t group_id,
    const ArkGroupJudgeTransform* transform) noexcept {
    if (session_id == 0u || !transform ||
        (transform->struct_size != 0u && transform->struct_size < sizeof(ArkGroupJudgeTransform))) {
        return ARK_INPUT_JUDGE_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_INPUT_JUDGE_OK) return st;

    if (const auto st = enforce_offline_write("input_judge_ext.group_transform", /*hot_path=*/true, owner);
        st != ARK_INPUT_JUDGE_OK) {
        return st;
    }
    if (!session_active_.load(std::memory_order_acquire) || active_session_id_ != session_id ||
        session_owner_mod_ != mod_id) {
        return ARK_INPUT_JUDGE_INVALID_SESSION;
    }
    if (group_id >= groups_.size()) return ARK_INPUT_JUDGE_OUT_OF_RANGE;

    GroupJudgeState& dst = groups_[group_id];
    dst.flags = transform->flags;
    for (size_t i = 0; i < 3; ++i) {
        dst.offset[i] = std::isfinite(transform->offset[i]) ? transform->offset[i] : 0.0f;
    }
    for (size_t i = 0; i < 2; ++i) {
        const float sz = transform->size[i];
        dst.size[i] = (std::isfinite(sz) && sz >= 0.0f) ? sz : 1.0f;
    }
    for (size_t i = 0; i < 7; ++i) {
        const uint8_t m = transform->result_map[i];
        dst.result_map[i] = (m <= static_cast<uint8_t>(ARK_JUDGEMENT_MISS_MAPPED))
                                ? m
                                : static_cast<uint8_t>(ARK_JUDGEMENT_MAP_IDENTITY);
    }
    ++dst.revision;
    return ARK_INPUT_JUDGE_OK;
}

ArkInputJudgeExtStatus InputJudgeExtService::stage_chart_ignore_mirror(
    const ArkModContext* ctx,
    const ArkChartIgnoreMirrorDesc* desc,
    const uint32_t* group_ids,
    size_t count) {
    if (!desc || (desc->struct_size != 0u && desc->struct_size < sizeof(ArkChartIgnoreMirrorDesc)) ||
        (count > 0u && !group_ids) || count > ARK_INPUT_JUDGE_MAX_GROUPS) {
        return ARK_INPUT_JUDGE_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_INPUT_JUDGE_OK) return st;

    {
        std::lock_guard lock(control_mutex_);
        if (const auto st = enforce_offline_write("input_judge_ext.stage_ignore_mirror", /*hot_path=*/false, owner);
            st != ARK_INPUT_JUDGE_OK) {
            return st;
        }
        if (owner && !ownership_.track(mod_id, [this](std::string_view id) {
                std::string copy(id);
                unregister_mod(copy.c_str());
            }, 615, core::ResourceThread::Any)) {
            return ARK_INPUT_JUDGE_UNAVAILABLE;
        }
    }

    std::lock_guard slock(staged_mutex_);
    staged_owner_mod_.assign(mod_id.data(), mod_id.size());
    staged_song_id_ = desc->song_id ? desc->song_id : "";
    staged_difficulty_ = desc->difficulty;
    staged_scene_generation_ = desc->scene_generation;
    staged_ignore_mirror_groups_.assign(group_ids, group_ids + count);
    std::sort(staged_ignore_mirror_groups_.begin(), staged_ignore_mirror_groups_.end());
    staged_ignore_mirror_groups_.erase(
        std::unique(staged_ignore_mirror_groups_.begin(), staged_ignore_mirror_groups_.end()),
        staged_ignore_mirror_groups_.end());
    staged_ignore_mirror_active_ = !staged_ignore_mirror_groups_.empty();
    return ARK_INPUT_JUDGE_OK;
}

ArkInputJudgeExtStatus InputJudgeExtService::subscribe_post_judgement_stream(
    const ArkModContext* ctx,
    ArkPostJudgementStreamFn cb,
    void* user_data,
    uint64_t* out_sub_id) {
    if (!cb || !out_sub_id) return ARK_INPUT_JUDGE_INVALID_ARG;
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_INPUT_JUDGE_OK) return st;

    if (owner) {
        std::lock_guard lock(control_mutex_);
        if (!ownership_.track(mod_id, [this](std::string_view id) {
                std::string copy(id);
                unregister_mod(copy.c_str());
            }, 615, core::ResourceThread::Any)) {
            return ARK_INPUT_JUDGE_UNAVAILABLE;
        }
    }

    std::lock_guard lock(stream_mutex_);
    for (auto& slot : stream_subs_) {
        if (!slot.active) {
            slot.id = next_sub_id_++;
            slot.cb = cb;
            slot.user_data = user_data;
            slot.owner_mod_id.assign(mod_id.data(), mod_id.size());
            slot.active = true;
            active_stream_sub_count_.fetch_add(1u, std::memory_order_release);
            *out_sub_id = slot.id;
            return ARK_INPUT_JUDGE_OK;
        }
    }
    return ARK_INPUT_JUDGE_OUT_OF_RANGE;
}

ArkInputJudgeExtStatus InputJudgeExtService::unsubscribe_post_judgement_stream(
    const ArkModContext* ctx,
    uint64_t sub_id) {
    if (sub_id == 0u) return ARK_INPUT_JUDGE_INVALID_ARG;
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_INPUT_JUDGE_OK) return st;

    std::lock_guard lock(stream_mutex_);
    for (auto& slot : stream_subs_) {
        if (slot.active && slot.id == sub_id && slot.owner_mod_id == mod_id) {
            slot = StreamSubscriber{};
            active_stream_sub_count_.fetch_sub(1u, std::memory_order_release);
            return ARK_INPUT_JUDGE_OK;
        }
    }
    return ARK_INPUT_JUDGE_NOT_FOUND;
}

void InputJudgeExtService::unregister_mod(const char* mod_id) {
    if (!mod_id || !*mod_id) return;
    const std::string_view id(mod_id);
    {
        std::lock_guard lock(control_mutex_);
        if (session_active_.load(std::memory_order_acquire) && session_owner_mod_ == id) {
            clear_session_locked();
        }
    }
    {
        std::lock_guard slock(staged_mutex_);
        if (staged_ignore_mirror_active_ && staged_owner_mod_ == id) {
            clear_staged_ignore_mirror_locked();
        }
    }
    {
        std::lock_guard lock(stream_mutex_);
        for (auto& slot : stream_subs_) {
            if (slot.active && slot.owner_mod_id == id) {
                slot = StreamSubscriber{};
                active_stream_sub_count_.fetch_sub(1u, std::memory_order_release);
            }
        }
    }
}

bool InputJudgeExtService::is_group_ignore_mirror_staged(uint32_t group_id,
                                                         size_t /*total_groups*/) const noexcept {
    std::lock_guard slock(staged_mutex_);
    if (staged_ignore_mirror_active_) {
        if (std::binary_search(staged_ignore_mirror_groups_.begin(),
                               staged_ignore_mirror_groups_.end(),
                               group_id)) {
            return true;
        }
    }
    if (const auto* g = inspect_group(group_id)) {
        return (g->flags & ARK_JUDGE_GROUP_FLAG_IGNORE_MIRROR) != 0u;
    }
    return false;
}

std::vector<uint32_t> InputJudgeExtService::staged_ignore_mirror_groups() const {
    std::lock_guard slock(staged_mutex_);
    return staged_ignore_mirror_groups_;
}

bool InputJudgeExtService::has_active_lane_range(float& out_from, float& out_to) const noexcept {
    if (!session_active_.load(std::memory_order_acquire) ||
        !lane_range_active_.load(std::memory_order_acquire)) {
        return false;
    }
    out_from = lane_from_.load(std::memory_order_relaxed);
    out_to = lane_to_.load(std::memory_order_relaxed);
    return true;
}

bool InputJudgeExtService::is_group_autoplay(uint32_t group_id) const noexcept {
    const auto* g = inspect_group(group_id);
    return g && (g->flags & ARK_JUDGE_GROUP_FLAG_AUTOPLAY) != 0u;
}

bool InputJudgeExtService::is_group_no_input(uint32_t group_id) const noexcept {
    const auto* g = inspect_group(group_id);
    return g && (g->flags & ARK_JUDGE_GROUP_FLAG_NO_INPUT) != 0u;
}

bool InputJudgeExtService::is_group_no_clip(uint32_t group_id) const noexcept {
    const auto* g = inspect_group(group_id);
    return g && (g->flags & ARK_JUDGE_GROUP_FLAG_NO_CLIP) != 0u;
}

bool InputJudgeExtService::is_note_manual_input_blocked(const void* logic_note) const noexcept {
    if (!logic_note || !session_active_.load(std::memory_order_acquire)) return false;
    const int32_t gid = bindings::LogicNoteView(logic_note, bindings_.get()).timing_group_idx();
    if (gid < 0) return false;
    const auto* g = inspect_group(static_cast<uint32_t>(gid));
    return g && ((g->flags & (ARK_JUDGE_GROUP_FLAG_AUTOPLAY | ARK_JUDGE_GROUP_FLAG_NO_INPUT)) != 0u);
}

void InputJudgeExtService::tick_per_group_autoplay(void* game_model, int32_t now_ms) noexcept {
    if (!game_model || !adv_input_ || !session_active_.load(std::memory_order_acquire)) return;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return;

    bool any_autoplay = false;
    for (const auto& g : groups_) {
        if ((g.flags & ARK_JUDGE_GROUP_FLAG_AUTOPLAY) != 0u) {
            any_autoplay = true;
            break;
        }
    }
    if (!any_autoplay) return;

    if (AdvancedInputService::is_input_bypassed(game_model) ||
        (cfg_.isolator && cfg_.isolator->is_playfield_controlled())) return;
    // Native continuous_update settles the long-note checkpoints. Arc::onHeld
    // requires a real Touch* and can take a color lock, so use the same held
    // flags as full autoplay. The shared loop visits children even on traces.
    adv_input_->drive_autoplay_notes(game_model, now_ms, 0, 160, this);
}

void InputJudgeExtService::emit_post_judgement(const ArkJudgementStreamEvent& ev) noexcept {
    if (active_stream_sub_count_.load(std::memory_order_acquire) == 0u) return;

    struct PendingCall {
        ArkPostJudgementStreamFn cb = nullptr;
        void* user_data = nullptr;
    };
    std::array<PendingCall, kMaxStreamSubscribers> pending{};
    size_t count = 0;
    {
        std::lock_guard lock(stream_mutex_);
        for (const auto& slot : stream_subs_) {
            if (slot.active && slot.cb && count < kMaxStreamSubscribers) {
                pending[count++] = PendingCall{slot.cb, slot.user_data};
            }
        }
    }
    for (size_t i = 0; i < count; ++i) {
        pending[i].cb(&ev, pending[i].user_data);
    }
}

void InputJudgeExtService::on_post_judgement_bus_event(const NoteJudgedEvent& ev,
                                                       const GameplayTelemetry& telemetry,
                                                       int32_t live_score) noexcept {
    // When ScoreState hooks are installed on-device, ScoreState::{hit,miss} emits the stream
    // with exact post-remap 10-state ArkJudgementKind directly to avoid duplicate delivery.
    if (score_hooks_installed_) return;
    if (active_stream_sub_count_.load(std::memory_order_acquire) == 0u) return;

    using C = bindings::GameplayConstants;
    const bool early_miss = (ev.judge_type == C::kJudgeLost && ev.early_late == C::kEarlyLateEarly);
    ArkJudgementKind raw_kind = native_to_judgement_kind(ev.judge_type, ev.early_late, early_miss);
    ArkJudgementKind mapped_kind = raw_kind;
    uint32_t flags = 0u;
    if (ev.timing_group >= 0) {
        if (const auto* gs = inspect_group(static_cast<uint32_t>(ev.timing_group))) {
            if ((gs->flags & ARK_JUDGE_GROUP_FLAG_AUTOPLAY) != 0u) {
                flags |= ARK_JUDGEMENT_EVENT_FLAG_AUTOPLAY;
            } else {
                mapped_kind = remap_judgement_kind(*gs, raw_kind);
                if (mapped_kind != raw_kind) flags |= ARK_JUDGEMENT_EVENT_FLAG_REMAPPED;
            }
        }
    }

    ArkJudgementStreamEvent out{};
    out.struct_size = sizeof(ArkJudgementStreamEvent);
    out.source_timing_ms = ev.hit_time_ms;
    out.judgement_kind = mapped_kind;
    out.timing_group = ev.timing_group;
    out.post_score = live_score;
    out.post_combo = static_cast<int32_t>(telemetry.current_combo);
    out.raw_timing_ms = ev.note_time_ms;
    out.flags = flags;
    emit_post_judgement(out);
}

bool InputJudgeExtService::project_world(const void* camera_or_ctrl,
                                         const float world[3],
                                         float out_screen[2]) const noexcept {
    if (!world || !out_screen) return false;
    if (test_project_fn_) {
        test_project_fn_(camera_or_ctrl, world, out_screen, test_project_ud_);
        return true;
    }
    if (!camera_or_ctrl || !camera_controller_project_addr_ ||
        !bindings::CameraControllerView(camera_or_ctrl, bindings_.get()).camera()) return false;
    // All callers supply a CameraController. A cocos2d::Camera is a different receiver.
    bindings::call_camera_project_x8(camera_controller_project_addr_, camera_or_ctrl, world, out_screen);
    return std::isfinite(out_screen[0]) && std::isfinite(out_screen[1]);
}

void InputJudgeExtService::push_feedback_note(const void* logic_note) noexcept {
    auto& st = thread_feedback_stack();
    if (st.depth < FeedbackNoteStack::kCapacity) {
        st.notes[st.depth++] = logic_note;
    }
}

void InputJudgeExtService::pop_feedback_note() noexcept {
    auto& st = thread_feedback_stack();
    if (st.depth > 0u) {
        st.notes[--st.depth] = nullptr;
    }
}

bool InputJudgeExtService::project_sustain_feedback(void* logic_note, float screen[2]) const noexcept {
    if (!logic_note || !screen || !session_active_.load(std::memory_order_acquire) || !cfg_.gameplay) return false;
    const auto& b = bindings_.get();
    const bindings::LogicNoteView note(logic_note, b);
    const int32_t gid = note.timing_group_idx();
    const auto* group = gid >= 0 ? inspect_group(static_cast<uint32_t>(gid)) : nullptr;
    if (!group || !group->has_transform()) return false;
    const auto render = note.render_note();
    void* scene = cfg_.gameplay->active_scene();
    if (!scene || !render) return false;
    const auto track = bindings::GameSceneView(scene, b).track_layer();
    if (!track) return false;
    const auto controller = track.camera_controller();
    if (!controller) return false;
    const float world[3] = {static_cast<float>(render.judge_x()), static_cast<float>(render.judge_y()), 0.0f};
    float shifted[3]{};
    if (!transform_note_feedback(logic_note, world, shifted)) return false;
    return project_world(controller.raw(), shifted, screen) && std::isfinite(screen[0]) && std::isfinite(screen[1]);
}

bool InputJudgeExtService::transform_feedback_world(const float in_world[3],
                                                    float out_world[3]) const noexcept {
    if (!in_world || !out_world || !session_active_.load(std::memory_order_acquire)) return false;
    const auto& st = thread_feedback_stack();
    if (st.depth == 0u) return false;
    return transform_note_feedback(st.notes[st.depth - 1u], in_world, out_world);
}

bool InputJudgeExtService::transform_note_feedback(const void* note, const float in_world[3],
                                                   float out_world[3]) const noexcept {
    if (!note) return false;

    const auto& b = bindings_.get();
    const bindings::LogicNoteView nv(note, b);
    const auto kind = cfg_.gameplay ? cfg_.gameplay->classify_note(note) : NoteKind::Unknown;
    int32_t gid = nv.timing_group_idx();
    const bindings::LogicArcTapNoteView tap(kind == NoteKind::ArcTap ? note : nullptr, b);
    if (gid == 0 && tap && tap.parent_arc()) {
        gid = bindings::LogicArcNoteView(tap.parent_arc(), b).timing_group_idx();
    }
    if (gid < 0) return false;
    const auto* gs = inspect_group(static_cast<uint32_t>(gid));
    if (!gs || !gs->has_transform()) return false;

    if (tap) {
        // The stock burst uses a mesh origin, which may differ from the
        // point used by touch_start. Apply judgeOffset to the same center.
        if (const auto target = tap.judge_center()) {
            const float center[3]{target->x, target->y, 0.0f};
            shift_feedback_world(*gs, center, out_world);
            return true;
        }
    }
    const auto sp = nv.start_pos();
    if (sp && (sp.lane_mode() == 1 || kind == NoteKind::Tap || kind == NoteKind::Hold)) {
        const float native_lane = sp.ground_touch_lane();
        shift_ground_feedback_world(*gs, native_lane, out_world);
        return true;
    }
    shift_feedback_world(*gs, in_world, out_world);
    return true;
}

uint32_t InputJudgeExtService::clamp_ground_point_to_lane(float ground_x,
                                                          float ground_z,
                                                          float lane_from,
                                                          float lane_to) noexcept {
    if (!std::isfinite(ground_x) || !std::isfinite(ground_z)) return 0u;
    if (ground_z < -500.0f || ground_z > 5350.0f) return 0u;
    if (!std::isfinite(lane_from) || !std::isfinite(lane_to) || lane_from > lane_to) return 0u;
    // ArcFormula.WorldXToLane rounds to even before clamping to the context.
    const float lane = ground_x / 425.0f + 2.5f;
    const float lower = std::floor(lane);
    const float frac = lane - lower;
    const bool up = frac > 0.5f || (frac == 0.5f && std::fmod(lower, 2.0f) != 0.0f);
    const float bounded = std::clamp(lower + (up ? 1.0f : 0.0f), lane_from, lane_to);
    if (bounded < 0.0f || bounded >= static_cast<float>(std::numeric_limits<int32_t>::max())) return 0u;
    // Reserve zero for "no ground". Custom lanes still participate in LaneCollide.
    return static_cast<uint32_t>(bounded) + 1u;
}

uint32_t InputJudgeExtService::compute_ground_ray_lane(const float ray_origin[3],
                                                       const float ray_dir[3],
                                                       float lane_from,
                                                       float lane_to) noexcept {
    if (!ray_origin || !ray_dir) return 0u;
    if (std::fabs(ray_dir[1]) < 1e-6f) return 0u;
    const float t = -ray_origin[1] / ray_dir[1];
    if (!std::isfinite(t) || t < 0.0f) return 0u;
    const float gx = ray_origin[0] + ray_dir[0] * t;
    const float gz = ray_origin[2] + ray_dir[2] * t;
    return clamp_ground_point_to_lane(gx, gz, lane_from, lane_to);
}

bool InputJudgeExtService::compute_ground_radius(float width,
                                                 float height,
                                                 float out_radius[2],
                                                 float fov_deg) noexcept {
    if (!out_radius || !std::isfinite(width) || !std::isfinite(height) ||
        width < 1.0f || height < 1.0f) {
        return false;
    }
    const double eff_fov = (std::isfinite(fov_deg) && fov_deg >= 10.0f && fov_deg <= 170.0f)
                               ? static_cast<double>(fov_deg)
                               : 50.0;
    // Base gameplay camera: position (0, 9, 9), pitch 26.565 deg, vertical FOV = eff_fov (50 deg default, 65 deg 4:3, or animated SC FOV).
    constexpr double kZ = 9.0;
    constexpr double kPitchRad = 26.565 * 0.017453292519943295;
    const double half_fov_rad = eff_fov * 0.008726646259971648;
    const double s = std::sin(kPitchRad);
    const double c = std::cos(kPitchRad);
    const double focal = static_cast<double>(height) * std::cos(half_fov_rad) / (2.0 * std::sin(half_fov_rad));
    const double depth = kZ * c + 9.0 * s;
    out_radius[0] = static_cast<float>(focal * 2.125 / depth);
    out_radius[1] = static_cast<float>(focal * kZ * 2.5 / (depth * (depth - 2.5 * s)));
    return true;
}

bool InputJudgeExtService::evaluate_ground_note_hit(float note_native_lane,
                                                    int32_t touch_lane,
                                                    float touch_x,
                                                    float touch_y,
                                                    float design_height,
                                                    const float ground_radius[2],
                                                    const GroupJudgeState& group,
                                                    const float projected_screen[2]) noexcept {
    if ((group.flags & (ARK_JUDGE_GROUP_FLAG_AUTOPLAY | ARK_JUDGE_GROUP_FLAG_NO_INPUT)) != 0u) {
        return false;
    }
    // TouchInputHandler.LaneCollide uses the authored lane whenever Y is
    // unshifted. All three offsets affect the independent screen-space test.
    if (group.offset[1] == 0.0f && touch_lane > 0 &&
        std::fabs(static_cast<float>(touch_lane) - note_native_lane) <= 0.5f * group.size[0]) return true;
    if (!ground_radius || !projected_screen) return false;
    const float flipped_y = design_height - touch_y;
    return std::fabs(touch_x - projected_screen[0]) <= ground_radius[0] * group.size[0] &&
           std::fabs(flipped_y - projected_screen[1]) <= ground_radius[1] * group.size[1];
}

bool InputJudgeExtService::evaluate_arctap_hit(const float center[2],
                                               float width,
                                               const float touch_ray[6],
                                               float touch_x,
                                               float touch_y,
                                               float design_height,
                                               const float arctap_screen_scale[2],
                                               const GroupJudgeState& group,
                                               const float projected_screen[2],
                                               float half_width,
                                               const float native_point[2]) noexcept {
    if (!center) return false;
    if ((group.flags & (ARK_JUDGE_GROUP_FLAG_AUTOPLAY | ARK_JUDGE_GROUP_FLAG_NO_INPUT)) != 0u) {
        return false;
    }
    const float effective_w = (std::isfinite(width) && width > 0.0f) ? width : 1.0f;
    if (half_width == 0.0f) return false; // Non-positive authored hitbox, marked by sc_note_identity.
    const float base = half_width > 0.0f ? half_width : 302.0f + 212.5f * (effective_w - 1.0f);
    const float x_radius = base * group.size[0];
    const float y_down = 310.0f * group.size[1];
    const float y_up = 250.0f * group.size[1];

    float world[3] = {center[0], center[1], 0.0f};
    shift_feedback_world(group, world, world);

    // ACE VerticalPos is the intersection with the judgement plane. Z offset
    // changes the note projection, while VerticalPos stays on that plane.
    if (native_point || (touch_ray && std::fabs(touch_ray[5]) >= 1e-6f)) {
        float pt[2]{};
        if (touch_ray && std::fabs(touch_ray[5]) >= 1e-6f) {
            sky_ray_intersect_z(touch_ray, 0.0f, pt);
        } else {
            pt[0] = native_point[0];
            pt[1] = native_point[1];
        }
        if (world[1] <= kSkyInputY) pt[1] = std::min(pt[1], kSkyInputY);
        const float dy = pt[1] - world[1];
        if (std::fabs(pt[0] - world[0]) <= x_radius && dy >= -y_down && dy <= y_up) {
            return true;
        }
    }

    if (arctap_screen_scale && projected_screen) {
        const float dy = (design_height - touch_y) - projected_screen[1];
        if (std::fabs(touch_x - projected_screen[0]) <= x_radius * arctap_screen_scale[0] &&
            dy >= -y_down * arctap_screen_scale[1] && dy <= y_up * arctap_screen_scale[1]) {
            return true;
        }
    }
    return false;
}

bool InputJudgeExtService::evaluate_arc_hit(const float center[2],
                                            float start_y_factor,
                                            bool zero_duration,
                                            const float touch_ray[6],
                                            const float native_point[2],
                                            const float arctap_screen_scale[2],
                                            const GroupJudgeState& group,
                                            const float projected_world_screen[2],
                                            const float projected_touch_screen[2]) noexcept {
    if (!center) return false;
    if ((group.flags & (ARK_JUDGE_GROUP_FLAG_AUTOPLAY | ARK_JUDGE_GROUP_FLAG_NO_INPUT)) != 0u) {
        return false;
    }
    const float x_radius = 190.0f * group.size[0];
    const float y_radius = 250.0f * group.size[1];
    const float y = zero_duration ? (100.0f + 450.0f * start_y_factor) : center[1];
    float world[3] = {center[0], y, 0.0f};
    shift_feedback_world(group, world, world);

    const bool has_screen_proj =
        arctap_screen_scale != nullptr && projected_world_screen != nullptr && projected_touch_screen != nullptr;
    if (touch_ray || native_point) {
        float pt[2] = {native_point ? native_point[0] : 0.0f, native_point ? native_point[1] : 0.0f};
        if (touch_ray) {
            if (std::fabs(touch_ray[5]) < 1e-6f) return false;
            sky_ray_intersect_z(touch_ray, 0.0f, pt);
        }
        if (world[1] <= kSkyInputY) pt[1] = std::min(pt[1], kSkyInputY);
        if (std::fabs(pt[0] - world[0]) <= x_radius && std::fabs(pt[1] - world[1]) <= y_radius) {
            return true;
        }
    }

    if (has_screen_proj) {
        return std::fabs(projected_touch_screen[0] - projected_world_screen[0]) <=
                   x_radius * arctap_screen_scale[0] &&
               std::fabs(projected_touch_screen[1] - projected_world_screen[1]) <=
                   y_radius * arctap_screen_scale[1];
    }
    return false;
}

void InputJudgeExtService::shift_feedback_world(const GroupJudgeState& group,
                                                const float base_world[3],
                                                float out_world[3]) noexcept {
    if (!base_world || !out_world) return;
    out_world[0] = base_world[0] + group.offset[0];
    out_world[1] = base_world[1] + group.offset[1];
    out_world[2] = base_world[2] + group.offset[2];
}

void InputJudgeExtService::shift_ground_feedback_world(const GroupJudgeState& group,
                                                       float note_native_lane,
                                                       float out_world[3]) noexcept {
    if (!out_world) return;
    // Native lanes 1..6 map to authored lanes 0..5 -> world X = (lane - 2.5) * 425.
    const float base[3] = {(note_native_lane - 3.5f) * 425.0f, 0.0f, 0.0f};
    shift_feedback_world(group, base, out_world);
}

ArkJudgementKind InputJudgeExtService::remap_judgement_kind(const GroupJudgeState& group,
                                                            ArkJudgementKind raw_kind) noexcept {
    // ArcCreate GroupProperties.cs:200-206: Autoplay always forces Max before JudgementMaps.
    if ((group.flags & ARK_JUDGE_GROUP_FLAG_AUTOPLAY) != 0u) return ARK_JUDGEMENT_MAX;
    if ((group.flags & ARK_JUDGE_GROUP_FLAG_RESULT_MAP) == 0u) return raw_kind;
    const uint32_t idx = static_cast<uint32_t>(raw_kind);
    if (idx >= 7u) return raw_kind;
    const uint8_t mapped = group.result_map[idx];
    if (mapped <= static_cast<uint8_t>(ARK_JUDGEMENT_MISS_MAPPED)) {
        return static_cast<ArkJudgementKind>(mapped);
    }
    return raw_kind;
}

void InputJudgeExtService::judgement_kind_to_native(ArkJudgementKind kind,
                                                    int32_t& out_grade,
                                                    int32_t& out_early_late) noexcept {
    using C = bindings::GameplayConstants;
    static constexpr int32_t kGrades[10] = {
        C::kJudgeMaxPure, C::kJudgePure, C::kJudgePure,
        C::kJudgeFar, C::kJudgeFar, C::kJudgeLost, C::kJudgeLost,
        C::kJudgePure, C::kJudgeFar, C::kJudgeLost,
    };
    static constexpr int32_t kSides[10] = {
        C::kEarlyLateNone, C::kEarlyLateEarly, C::kEarlyLateLate,
        C::kEarlyLateEarly, C::kEarlyLateLate, C::kEarlyLateEarly, C::kEarlyLateLate,
        C::kEarlyLateNone, C::kEarlyLateNone, C::kEarlyLateNone,
    };
    const uint32_t idx = static_cast<uint32_t>(kind);
    if (idx < 10u) {
        out_grade = kGrades[idx];
        out_early_late = kSides[idx];
    } else {
        out_grade = C::kJudgeLost;
        out_early_late = C::kEarlyLateNone;
    }
}

ArkJudgementKind InputJudgeExtService::native_to_judgement_kind(int32_t grade,
                                                                int32_t early_late,
                                                                bool early_miss) noexcept {
    using C = bindings::GameplayConstants;
    if (grade == C::kJudgeMaxPure) return ARK_JUDGEMENT_MAX;
    if (grade == C::kJudgePure) {
        return (early_late == C::kEarlyLateLate) ? ARK_JUDGEMENT_PERFECT_LATE : ARK_JUDGEMENT_PERFECT_EARLY;
    }
    if (grade == C::kJudgeFar) {
        return (early_late == C::kEarlyLateLate) ? ARK_JUDGEMENT_GOOD_LATE : ARK_JUDGEMENT_GOOD_EARLY;
    }
    return early_miss ? ARK_JUDGEMENT_MISS_EARLY : ARK_JUDGEMENT_MISS_LATE;
}

void InputJudgeExtService::on_touch_start(void* model, void* touch, int32_t lane_override, TouchStartFn next) {
    if (!next) return;
    if (!model || !touch || !cfg_.gameplay || !cfg_.gameplay->is_gameplay_thread() ||
        !has_active_session() || !cfg_.isolator || cfg_.isolator->sandbox_mode() != ARK_SANDBOX_OFFLINE ||
        cfg_.isolator->is_playfield_controlled()) {
        next(model, touch, lane_override);
        return;
    }
    const auto& b = bindings_.get();
    const bindings::CocosTouchView point(touch, b);
    TouchCandidates scope(model, point.point_x(), point.point_y(), cfg_.gameplay->win_size(),
                          live_vertical_fov_deg(model, b, test_project_fn_ != nullptr));
    // A nonzero lane supplied by the caller skips groundRayToLane in the native function.
    // Preserve that explicit input path. ArcTap can still use the screen projection.
    scope.ground_processed = lane_override != 0;
    next(model, touch, lane_override);
}

void InputJudgeExtService::restore_tap_lanes(void* model) noexcept {
    auto* touch = TouchCandidates::current;
    if (touch && touch->model == model) touch->restore();
}

void* InputJudgeExtService::on_touch_move_active(void* model, TouchMoveActiveFn next) {
    if (!next) return nullptr;
    if (!model || !cfg_.gameplay || !cfg_.gameplay->is_gameplay_thread() || !has_active_session() ||
        !cfg_.isolator || cfg_.isolator->sandbox_mode() != ARK_SANDBOX_OFFLINE ||
        cfg_.isolator->is_playfield_controlled() || AdvancedInputService::is_input_bypassed(model)) {
        return next(model);
    }
    const auto& b = bindings_.get();
    const bindings::GameModelView game(model, b);
    const auto clock = game.timeline();
    auto** begin = game.notes_begin();
    auto** end = game.notes_end();
    if (!clock || !begin || !end || end <= begin || end - begin > 65536) return next(model);
    const int32_t now = clock.effective_time_ms();
    // The initial tap unlocks a Hold. While native code builds the active
    // touch list, suppress only its lane-based onHeld call for those Holds.
    struct UnlockedHolds {
        std::array<bindings::LogicLongNoteView, 64> notes{};
        size_t count = 0;
        void restore() noexcept {
            for (size_t i = 0; i < count; ++i) notes[i].set_hold_touched_flag(1);
            count = 0;
        }
        ~UnlockedHolds() { restore(); }
    } unlocked;
    const bool project_plain = lane_range_active_.load(std::memory_order_acquire);
    for (auto it = begin; it != end; ++it) {
        const bindings::LogicLongNoteView note(*it, b);
        if (!note || !note.active_flag() || now <= note.start_time_ms() || now >= note.end_time_ms() ||
            cfg_.gameplay->classify_note(*it) != NoteKind::Hold || !note.hold_touched_flag()) continue;
        const auto* group = inspect_group(static_cast<uint32_t>(note.timing_group_idx()));
        const auto pos = note.start_pos();
        if (!group || !pos || (!project_plain && !group->has_transform() && !is_note_manual_input_blocked(*it) &&
                               pos.touch_lane() >= 1 && pos.touch_lane() <= 6)) continue;
        if (unlocked.count == unlocked.notes.size()) {
            unlocked.restore();
            return next(model);
        }
        unlocked.notes[unlocked.count++] = note;
        note.set_hold_touched_flag(0);
    }
    if (!unlocked.count) return next(model);
    MoveLanes move(model);
    void* result = next(model);
    const size_t held_count = unlocked.count;
    unlocked.restore();
    const size_t fingers = game.active_touch_count();
    if (!fingers || fingers > move.lanes.size() || !has_active_session()) return result;
    const auto controller = game.camera_controller();
    const Vec2f win = cfg_.gameplay->win_size();
    float radius[2]{};
    const bool can_project = controller && compute_ground_radius(
        win.x, win.y, radius, live_vertical_fov_deg(model, b, test_project_fn_ != nullptr));
    for (size_t i = 0; i < held_count; ++i) {
        const auto note = unlocked.notes[i];
        const auto* group = inspect_group(static_cast<uint32_t>(note.timing_group_idx()));
        if (!group || is_note_manual_input_blocked(note.raw()) || !note.start_pos()) continue;
        const float lane = note.start_pos().ground_touch_lane();
        float world[3]{}, screen[2]{};
        shift_ground_feedback_world(*group, lane, world);
        const bool projected = can_project && project_world(controller.raw(), world, screen);
        for (size_t j = 0; j < fingers; ++j) {
            const auto finger = game.active_touch_at(j).touch();
            if (!finger) continue;
            const auto ground = move.count == fingers ? move.lanes[j] : 0;
            if (evaluate_ground_note_hit(lane, ground, finger.point_x(), finger.point_y(), win.y,
                                         radius, *group, projected ? screen : nullptr)) {
                (void)note.try_on_held_vcall(finger.raw(), now);
                break;
            }
        }
    }
    return result;
}

uint64_t InputJudgeExtService::on_ground_ray_to_lane(void* model,
                                                     const float* ray,
                                                     uint64_t native_result) noexcept {
    float lo = 1.0f, hi = 4.0f;
    const bool clamped = ray && has_active_lane_range(lo, hi);
    const auto logical_lane = ray ? compute_ground_ray_lane(ray, ray + 3, lo, hi) : 0u;
    // The track highlighter has only six nodes. A virtual lane must never
    // light the outermost node or escape as a physical lane index.
    const uint64_t lanes = clamped ? (logical_lane <= 6 ? logical_lane : 0u) : native_result;
    if (auto* move = MoveLanes::current; move && move->model == model && ray && move->count < move->lanes.size()) {
        move->lanes[move->count++] = static_cast<int32_t>(logical_lane);
        return lanes;
    }
    auto* touch = TouchCandidates::current;
    if (!model || !ray || !touch || touch->model != model || touch->ground_processed ||
        !cfg_.gameplay || !has_active_session()) return lanes;
    touch->ground_processed = true;
    const auto& b = bindings_.get();
    const bindings::GameModelView game(model, b);
    auto* begin = game.notes_begin();
    auto* end = game.notes_end();
    if (!begin || !end || end <= begin || end - begin > 65536) return lanes;
    const int32_t first = static_cast<int32_t>(lanes & 0xffffffffu);
    const int32_t second = static_cast<int32_t>(lanes >> 32);
    // Never stage a projected candidate on lane 0 (native no-ground sentinel).
    // Use a private comparison value only if a candidate actually needs it.
    constexpr int32_t projected_lane = std::numeric_limits<int32_t>::max();
    const int32_t match_lane = first ? first : (second ? second : projected_lane);
    const auto controller = game.camera_controller();
    const auto clock = game.timeline();
    const int32_t now = clock ? clock.effective_time_ms() : 0;
    const int32_t input_lane = static_cast<int32_t>(logical_lane);
    for (auto it = begin; it != end; ++it) {
        const bindings::LogicNoteView note(*it, b);
        if (!note || !note.active_flag()) continue;
        if (clock && static_cast<int64_t>(note.start_time_ms()) - now > 120) continue;
        const auto* group = inspect_group(static_cast<uint32_t>(note.timing_group_idx()));
        if (!group) continue;
        const bool blocked = (group->flags & (ARK_JUDGE_GROUP_FLAG_NO_INPUT | ARK_JUDGE_GROUP_FLAG_AUTOPLAY)) != 0;
        const auto kind = cfg_.gameplay->classify_note(*it);
        if (kind == NoteKind::Tap) {
            if (note.judged_flag() || note.missed_flag() ||
                (clock && static_cast<int64_t>(now) - note.start_time_ms() > 120)) continue;
        } else if (kind == NoteKind::Hold) {
            if (clock && now >= note.end_time_ms()) continue;
        } else continue;
        const auto pos = note.start_pos();
        if (!pos) continue;
        const int32_t lane = pos.touch_lane();
        const float authored_lane = pos.ground_touch_lane();
        if (!clamped && !blocked && !group->has_transform() && lane >= 1 && lane <= 6) continue;
        const bool native_match = lane == first || lane == second;
        bool hit = false;
        if (!blocked) {
            float world[3]{}, screen[2]{};
            shift_ground_feedback_world(*group, authored_lane, world);
            const bool projected = touch->projected && controller && project_world(controller.raw(), world, screen);
            if (!projected && group->offset[1] != 0.0f) continue;
            hit = evaluate_ground_note_hit(authored_lane, input_lane,
                                           touch->x, touch->y, touch->height, touch->radius, *group,
                                           projected ? screen : nullptr);
        }
        if (hit != native_match || (hit && lane == 0)) {
            if (touch->count == touch->lanes.size()) {
                touch->count = 0;
                return lanes;
            }
            touch->lanes[touch->count++] = {pos, lane, hit ? match_lane : -1};
        }
    }
    if (!touch->count) return lanes;
    // Never edit a position shared by multiple active notes. Some custom carriers alias
    // positions, in which case keep the stock comparison rather than affecting a sibling.
    std::span changes(touch->lanes.data(), touch->count);
    const auto key = [](const auto& change) { return change.position.raw(); };
    std::ranges::sort(changes, {}, key);
    for (auto it = begin; it != end; ++it) {
        const bindings::LogicNoteView other(*it, b);
        if (!other || !other.active_flag()) continue;
        void* pos = other.start_pos().raw();
        const auto found = std::ranges::lower_bound(changes, pos, {}, key);
        if (found != changes.end() && key(*found) == pos) ++found->references;
    }
    touch->count = 0;
    bool use_projected_lane = false;
    for (const auto& change : changes) {
        if (change.references != 1) continue;
        touch->lanes[touch->count++] = change;
        change.position.set_touch_lane(change.candidate);
        use_projected_lane |= change.candidate == projected_lane;
    }
    return use_projected_lane ? static_cast<uint64_t>(projected_lane) : lanes;
}

std::optional<bool> InputJudgeExtService::on_arctap_hit(
    void* model, const void* tap, const void* parent_arc, const float point[3],
    const float center[2], float width, float half_width) const {
    if (!model || !tap || !point || !center || !has_active_session()) return std::nullopt;
    const auto& b = bindings_.get();
    int32_t gid = bindings::LogicNoteView(tap, b).timing_group_idx();
    // Match get_logic_arctap_details when the child has no separate group index.
    if (gid == 0 && parent_arc) gid = bindings::LogicArcNoteView(parent_arc, b).timing_group_idx();
    const auto* group = inspect_group(static_cast<uint32_t>(gid));
    if (!group) return std::nullopt;
    if (group->flags & (ARK_JUDGE_GROUP_FLAG_AUTOPLAY | ARK_JUDGE_GROUP_FLAG_NO_INPUT)) return false;
    if (!group->has_transform() && half_width < 0.0f) return std::nullopt;

    const auto* touch = TouchCandidates::current;
    const bool scoped = touch && touch->model == model;
    // A zero-length carrier may supply a non-finite interpolated position.
    // Its start point is well-defined. Keep finite native components (mirror, offsets).
    float target[2]{center[0], center[1]};
    if (parent_arc && (!std::isfinite(target[0]) || !std::isfinite(target[1]))) {
        const bindings::LogicArcNoteView arc(parent_arc, b);
        if (arc.start_time_ms() == arc.end_time_ms()) {
            if (!std::isfinite(target[0]) && arc.start_pos()) {
                target[0] = std::trunc(850.0f * arc.start_pos().sky_touch() - 425.0f);
            }
            if (!std::isfinite(target[1])) target[1] = 100.0f + 450.0f * arc.start_y_factor();
        }
    }
    if (!std::isfinite(target[0]) || !std::isfinite(target[1])) return false;
    float world[3]{target[0], target[1], 0.0f};
    shift_feedback_world(*group, world, world);
    float screen[2]{}, scale[2]{};
    const auto camera = bindings::GameModelView(model, b).camera_controller();
    const bool projected = scoped && touch->projected && camera && project_world(camera.raw(), world, screen);
    if (projected) {
        scale[0] = touch->radius[0] * (2.0f / 425.0f);
        scale[1] = touch->radius[1] * (2.0f / 425.0f);
    }
    return evaluate_arctap_hit(target, width, nullptr,
                               scoped ? touch->x : 0.0f, scoped ? touch->y : 0.0f,
                               scoped ? touch->height : 0.0f, scale, *group,
                               projected ? screen : nullptr, half_width, point);
}

bool InputJudgeExtService::on_arc_matches_point(void* game_model, const float* point,
                                                void* logic_arc, bool mode, ArcMatchesPointFn next) noexcept {
    if (!next || is_note_manual_input_blocked(logic_arc)) return false;
    ScopedArcTarget scope(game_model, logic_arc);
    return next(game_model, point, logic_arc, mode);
}

std::optional<bool> InputJudgeExtService::on_arc_hit(void* game_model, const float* native_point,
                                                      const float* center) const noexcept {
    const auto* target = ScopedArcTarget::current;
    if (!target || target->model != game_model || !target->arc || !native_point || !center ||
        !has_active_session()) return std::nullopt;
    const auto& b = bindings_.get();
    const bindings::LogicArcNoteView av(target->arc, b);
    const auto* gs = inspect_group(static_cast<uint32_t>(av.timing_group_idx()));
    if (!gs || !gs->has_transform()) return std::nullopt;
    const bool zero_dur = (av.start_time_ms() == av.end_time_ms());
    float radius[2]{};
    float scale[2]{};
    const Vec2f win = cfg_.gameplay ? cfg_.gameplay->win_size() : Vec2f{1280.0f, 720.0f};
    const bool have_scale = compute_ground_radius(
        win.x, win.y, radius, live_vertical_fov_deg(game_model, b, test_project_fn_ != nullptr));
    if (have_scale) {
        scale[0] = radius[0] * (2.0f / 425.0f);
        scale[1] = radius[1] * (2.0f / 425.0f);
    }

    void* cam_ctrl = game_model ? bindings::GameModelView(game_model, b).camera_controller().raw() : nullptr;
    float world[3] = {center[0], zero_dur ? (100.0f + 450.0f * av.start_y_factor()) : center[1], 0.0f};
    shift_feedback_world(*gs, world, world);
    const float touch_world[3] = {native_point[0], native_point[1], 0.0f};
    float proj_w[2]{};
    float proj_t[2]{};
    const bool have_proj = cam_ctrl &&
                           project_world(cam_ctrl, world, proj_w) &&
                           project_world(cam_ctrl, touch_world, proj_t);

    return evaluate_arc_hit(center, av.start_y_factor(), zero_dur, nullptr, native_point,
                            have_scale ? scale : nullptr, *gs,
                            have_proj ? proj_w : nullptr, have_proj ? proj_t : nullptr);
}

void InputJudgeExtService::on_score_register_judge(
    void* score_state,
    void* logic_note,
    uint32_t judge_type,
    uint32_t early_late,
    int32_t hit_time_ms,
    int32_t extra,
    uintptr_t (*orig_judge)(void*, void*, uint32_t, uint32_t, int32_t, int32_t),
    void (*orig_miss)(void*, void*, int32_t),
    uintptr_t& out_ret) noexcept {
    out_ret = 0u;
    if (!orig_judge) return;
    if (!score_state || !logic_note) {
        out_ret = orig_judge(score_state, logic_note, judge_type, early_late, hit_time_ms, extra);
        return;
    }

    const auto& b = bindings_.get();
    const bindings::LogicNoteView nv(logic_note, b);
    const int32_t gid = nv.timing_group_idx();
    const GroupJudgeState* gs = (gid >= 0) ? inspect_group(static_cast<uint32_t>(gid)) : nullptr;
    if (gs && (gs->flags & ARK_JUDGE_GROUP_FLAG_NO_INPUT) != 0u) {
        return;
    }

    const ArkJudgementKind original = native_to_judgement_kind(
        static_cast<int32_t>(judge_type), static_cast<int32_t>(early_late), false);
    const ArkJudgementKind mapped = gs ? remap_judgement_kind(*gs, original) : original;
    const bool changed = (mapped != original);

    int32_t eff_grade = static_cast<int32_t>(judge_type);
    int32_t eff_side = static_cast<int32_t>(early_late);
    if (changed) {
        judgement_kind_to_native(mapped, eff_grade, eff_side);
    }

    const bindings::ScoreStateView sv(score_state, b);
    const int32_t before_count = (eff_grade == bindings::GameplayConstants::kJudgeLost)
                                     ? sv.lost()
                                     : sv.combo();

    last_remapped_note_ = nullptr;
    if (eff_grade == bindings::GameplayConstants::kJudgeLost && orig_miss) {
        orig_miss(score_state, logic_note, hit_time_ms);
    } else {
        out_ret = orig_judge(score_state, logic_note,
                             static_cast<uint32_t>(eff_grade),
                             static_cast<uint32_t>(eff_side),
                             hit_time_ms, extra);
    }
    if (changed) {
        last_remapped_note_ = logic_note;
        last_remapped_kind_ = mapped;
    }

    const int32_t after_count = (eff_grade == bindings::GameplayConstants::kJudgeLost)
                                    ? sv.lost()
                                    : sv.combo();
    if (after_count != before_count && active_stream_sub_count_.load(std::memory_order_acquire) > 0u) {
        ArkJudgementStreamEvent ev{};
        ev.struct_size = sizeof(ArkJudgementStreamEvent);
        ev.source_timing_ms = hit_time_ms;
        ev.judgement_kind = mapped;
        ev.timing_group = gid;
        ev.post_score = sv.score();
        ev.post_combo = sv.combo();
        ev.raw_timing_ms = nv.start_time_ms();
        ev.flags = (changed ? ARK_JUDGEMENT_EVENT_FLAG_REMAPPED : 0u) |
                   ((gs && (gs->flags & ARK_JUDGE_GROUP_FLAG_AUTOPLAY) != 0u)
                        ? ARK_JUDGEMENT_EVENT_FLAG_AUTOPLAY
                        : 0u);
        emit_post_judgement(ev);
    }
}

void InputJudgeExtService::on_score_register_miss(
    void* score_state,
    void* logic_note,
    int32_t time_ms,
    uintptr_t (*orig_judge)(void*, void*, uint32_t, uint32_t, int32_t, int32_t),
    void (*orig_miss)(void*, void*, int32_t)) noexcept {
    if (!orig_miss) return;
    if (!score_state || !logic_note) {
        orig_miss(score_state, logic_note, time_ms);
        return;
    }

    const auto& b = bindings_.get();
    const bindings::LogicNoteView nv(logic_note, b);
    const int32_t gid = nv.timing_group_idx();
    const GroupJudgeState* gs = (gid >= 0) ? inspect_group(static_cast<uint32_t>(gid)) : nullptr;
    if (gs && (gs->flags & ARK_JUDGE_GROUP_FLAG_NO_INPUT) != 0u) {
        return;
    }

    const bool early_miss = time_ms < nv.start_time_ms();
    const ArkJudgementKind original = early_miss ? ARK_JUDGEMENT_MISS_EARLY : ARK_JUDGEMENT_MISS_LATE;
    const ArkJudgementKind mapped = gs ? remap_judgement_kind(*gs, original) : original;
    const bool changed = (mapped != original);

    int32_t eff_grade = bindings::GameplayConstants::kJudgeLost;
    int32_t eff_side = bindings::GameplayConstants::kEarlyLateNone;
    if (changed) {
        judgement_kind_to_native(mapped, eff_grade, eff_side);
    }

    const bindings::ScoreStateView sv(score_state, b);
    const int32_t before_count = (eff_grade == bindings::GameplayConstants::kJudgeLost)
                                     ? sv.lost()
                                     : sv.combo();

    last_remapped_note_ = nullptr;
    if (eff_grade != bindings::GameplayConstants::kJudgeLost && orig_judge) {
        (void)orig_judge(score_state, logic_note,
                         static_cast<uint32_t>(eff_grade),
                         static_cast<uint32_t>(eff_side),
                         time_ms, -1);
    } else {
        orig_miss(score_state, logic_note, time_ms);
    }
    if (changed) {
        last_remapped_note_ = logic_note;
        last_remapped_kind_ = mapped;
    }

    const int32_t after_count = (eff_grade == bindings::GameplayConstants::kJudgeLost)
                                    ? sv.lost()
                                    : sv.combo();
    if (after_count != before_count && active_stream_sub_count_.load(std::memory_order_acquire) > 0u) {
        ArkJudgementStreamEvent ev{};
        ev.struct_size = sizeof(ArkJudgementStreamEvent);
        ev.source_timing_ms = time_ms;
        ev.judgement_kind = mapped;
        ev.timing_group = gid;
        ev.post_score = sv.score();
        ev.post_combo = sv.combo();
        ev.raw_timing_ms = nv.start_time_ms();
        ev.flags = changed ? ARK_JUDGEMENT_EVENT_FLAG_REMAPPED : 0u;
        emit_post_judgement(ev);
    }
}

void InputJudgeExtService::on_scene_note_hit(void* game_scene,
                                             void* logic_note,
                                             int32_t judge_type,
                                             int32_t early_late,
                                             void (*orig_hit)(void*, void*, int32_t, int32_t),
                                             void (*orig_miss)(void*, void*)) noexcept {
    ScopedFeedbackNote scope(this, logic_note);
    if (logic_note && logic_note == last_remapped_note_) {
        last_remapped_note_ = nullptr;
        int32_t eff_grade = judge_type;
        int32_t eff_side = early_late;
        judgement_kind_to_native(last_remapped_kind_, eff_grade, eff_side);
        if (eff_grade == bindings::GameplayConstants::kJudgeLost && orig_miss) {
            orig_miss(game_scene, logic_note);
            return;
        }
        judge_type = eff_grade;
        early_late = eff_side;
    }
    if (orig_hit) orig_hit(game_scene, logic_note, judge_type, early_late);
}

void InputJudgeExtService::on_scene_note_miss(void* game_scene,
                                              void* logic_note,
                                              void (*orig_hit)(void*, void*, int32_t, int32_t),
                                              void (*orig_miss)(void*, void*)) noexcept {
    ScopedFeedbackNote scope(this, logic_note);
    if (logic_note && logic_note == last_remapped_note_) {
        last_remapped_note_ = nullptr;
        int32_t eff_grade = bindings::GameplayConstants::kJudgeLost;
        int32_t eff_side = bindings::GameplayConstants::kEarlyLateNone;
        judgement_kind_to_native(last_remapped_kind_, eff_grade, eff_side);
        if (eff_grade != bindings::GameplayConstants::kJudgeLost && orig_hit) {
            orig_hit(game_scene, logic_note, eff_grade, eff_side);
            return;
        }
    }
    if (orig_miss) orig_miss(game_scene, logic_note);
}

bool InputJudgeExtService::should_skip_arc_clip(void* render_arc) const noexcept {
    if (!render_arc || !session_active_.load(std::memory_order_acquire)) return false;
    const auto& b = bindings_.get();
    void* logic_note = bindings::RenderNoteView(render_arc, b).logic_note();
    if (!logic_note) return false;
    const int32_t gid = bindings::LogicNoteView(logic_note, b).timing_group_idx();
    return gid >= 0 && is_group_no_clip(static_cast<uint32_t>(gid));
}

} // namespace ark::runtime
