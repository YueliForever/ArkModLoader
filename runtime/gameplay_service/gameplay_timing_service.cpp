#include "gameplay_service/gameplay_timing_service.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>

#include "ark/core/shadow_vtable_manager.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "audio_service/audio_port.hpp"
#include "cocos312/node_abi.hpp"
#include "game/platform_bindings.hpp"
#include "game/targets.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

namespace {

using bindings::GameplayTimelineSignatures;
using ClockUpdateFn      = void (*)(void* clock_obj);
using RelaunchFn         = void (*)(void* scene, int32_t restart);
using LogicChartCreateFn = uintptr_t (*)(void*, void*, void*, int, int, void*, int, int, float);

constexpr int64_t kRelaunchGuardMs = 2000;

struct ClockUpdateTag {
    using Service = GameplayTimingService;
    static void invoke(GameplayTimingService* svc, ClockUpdateFn next, void* clock_obj) {
        if (next) next(clock_obj);
        if (svc) svc->handle_clock_update_post(clock_obj);
    }
};

struct RelaunchTag {
    using Service = GameplayTimingService;
    static void invoke(GameplayTimingService* svc, RelaunchFn next, void* scene, int32_t restart) {
        if (svc) svc->handle_relaunch_pre(scene, restart);
        if (next) next(scene, restart);
    }
};

struct LogicChartCreateTag {
    using Service = GameplayTimingService;
    static uintptr_t invoke(GameplayTimingService* svc, LogicChartCreateFn next,
                            void* a0, void* a1, void* a2, int a3, int a4,
                            void* a5, int a6, int a7, float speed) {
        if (svc) speed = svc->adjust_chart_scroll_speed(speed);
        return next ? next(a0, a1, a2, a3, a4, a5, a6, a7, speed) : 0;
    }
};

using ClockUpdatePool      = core::TrampolineSlotPool<ClockUpdateTag, void(void*), 8>;
using RelaunchPool         = core::TrampolineSlotPool<RelaunchTag, void(void*, int32_t), 8>;
using LogicChartCreatePool = core::TrampolineSlotPool<LogicChartCreateTag,
                                                      uintptr_t(void*, void*, void*, int, int, void*, int, int, float),
                                                      8>;

template <typename T>
T read_mem(const void* p, size_t off) noexcept {
    T v{};
    std::memcpy(&v, static_cast<const uint8_t*>(p) + off, sizeof(T));
    return v;
}

struct PtrVecRaw {
    void** begin = nullptr;
    void** end = nullptr;
    void** cap = nullptr;
};

bool valid_ptr_vec(const PtrVecRaw& v, size_t& out_count) noexcept {
    const uintptr_t b = reinterpret_cast<uintptr_t>(v.begin);
    const uintptr_t e = reinterpret_cast<uintptr_t>(v.end);
    const uintptr_t c = reinterpret_cast<uintptr_t>(v.cap);
    if (b == 0 && e == 0) {
        out_count = 0;
        return true;
    }
    if (b > e || e > c || ((e - b) % sizeof(void*)) != 0) return false;
    const size_t n = static_cast<size_t>((e - b) / sizeof(void*));
    if (n > 250000u) return false;
    out_count = n;
    return true;
}

std::string_view rtti_name_of(const void* obj) {
    if (!obj) return {};
    const auto* vt = reinterpret_cast<const uintptr_t*>(core::ShadowVTableManager::canonical_vtable(obj));
    if (!vt) return {};
    const uintptr_t ti = vt[-1];
    if (!ti) return {};
    uintptr_t raw_name = read_mem<uintptr_t>(reinterpret_cast<const void*>(ti), 8);
    if constexpr (sizeof(uintptr_t) == 8) {
        raw_name &= ~(uintptr_t{1} << 63); /* Strip Apple ARM64 _LIBCXXABI_NON_UNIQUE_RTTI_BIT */
    }
    const char* name = reinterpret_cast<const char*>(raw_name);
    if (!name) return {};
    size_t len = 0;
    while (len < 96 && name[len] != '\0') ++len;
    return std::string_view(name, len);
}

void mark_judge_points_outside(void* long_note,
                               int32_t min_ms,
                               int32_t max_ms,
                               bool force_all,
                               const bindings::ResolvedBindings& b) {
    const bindings::LogicLongNoteView ln(long_note, b);
    const size_t count = ln.judge_point_count();
    if (count == 0 || count > 20000u) return;
    for (size_t i = 0; i < count; ++i) {
        const int32_t t = ln.judge_point_time(i);
        const bool before_a = (min_ms != INT32_MIN && t < min_ms);
        const bool after_b = (max_ms != INT32_MAX && t > max_ms);
        if (force_all || before_a || after_b) {
            ln.set_judge_point_judged(i, 1);
        }
    }
}

void suppress_single_logic_note(void* logic_note, const bindings::ResolvedBindings& b) {
    if (!logic_note) return;
    const bindings::LogicNoteView nv(logic_note, b);
    // Leave authored timing-group visibility and input flags intact.
    nv.set_missed_flag(0);
    nv.set_judged_flag(1);
}

void set_node_visible_raw(void* node, bool visible, const bindings::ResolvedBindings& b) {
    if (!node) return;
    bindings::CocosNodeView(node, b).set_visible(visible);
}

} // namespace

struct GameplayTimingService::DetourSlots {
    ClockUpdatePool::Lease clock_update;
    RelaunchPool::Lease relaunch;
    LogicChartCreatePool::Lease logic_chart_create;
};

GameplayTimingService::GameplayTimingService(IAudioPort* audio,
                                               ISandboxIsolationPort* isolator,
                                               core::ILogger* logger,
                                               MainThreadDispatcher* dispatcher)
    : audio_(audio), isolator_(isolator), logger_(logger),
      local_dispatcher_(dispatcher ? nullptr : std::make_unique<MainThreadDispatcher>()),
      dispatcher_(dispatcher ? dispatcher : local_dispatcher_.get()) {
    if (local_dispatcher_) local_dispatcher_->bind_current_thread_as_main();
}

GameplayTimingService::~GameplayTimingService() {
    uninstall();
}

bool GameplayTimingService::install(const core::IBinaryImage& image, core::NativeHookRegistry& registry) {
    if (clock_hook_) return true;
    bindings_.set_from_image(image);
    if (!bindings::has_baseline_game_layout(image) || !registry.is_inline_hooking_available()) return false;

    using Signatures = GameplayTimelineSignatures;
    const auto relaunch_addr = registry.resolve_verified_entry(Signatures::kGameRelaunch);
    if (!relaunch_addr) {
        if (logger_) logger_->log(ARK_LOG_WARN, "GameplayTiming", "GameScene relaunch signature mismatch");
        return false;
    }

    const auto seek_addr = registry.resolve_verified_entry(Signatures::kGameModelSeek);

    auto slots = std::make_unique<DetourSlots>();
    slots->clock_update = ClockUpdatePool::acquire(this);
    if (!slots->clock_update) return false;

    ArkHookResult result{};
    if (!registry.hook_inline_verified("ark:gameplay_timing", Signatures::kClockUpdate,
                                       slots->clock_update.fn_ptr(), 10, &result, slots->clock_update.next_slot_sink())) {
        return false;
    }

    registry_ = &registry;
    clock_hook_ = result.handle;
    relaunch_ = reinterpret_cast<decltype(relaunch_)>(*relaunch_addr);
    native_seek_ = seek_addr ? reinterpret_cast<decltype(native_seek_)>(*seek_addr) : nullptr;

    slots->relaunch = RelaunchPool::acquire(this);
    if (slots->relaunch) {
        ArkHookResult rel_res{};
        if (registry.hook_inline_verified("ark:gameplay_timing", Signatures::kGameRelaunch,
                                          slots->relaunch.fn_ptr(), 10, &rel_res, slots->relaunch.next_slot_sink())) {
            relaunch_hook_ = rel_res.handle;
        } else {
            slots->relaunch.release();
        }
    }

    slots->logic_chart_create = LogicChartCreatePool::acquire(this);
    if (slots->logic_chart_create) {
        ArkHookResult spd_res{};
        if (registry.hook_inline_verified("ark:gameplay_timing", Signatures::kLogicChartCreate,
                                          slots->logic_chart_create.fn_ptr(), 10, &spd_res, slots->logic_chart_create.next_slot_sink())) {
            logic_chart_create_hook_ = spd_res.handle;
        } else {
            slots->logic_chart_create.release();
        }
    }

    slots_ = std::move(slots);

    if (logger_) {
        logger_->log(ARK_LOG_INFO, "GameplayTiming",
                     "Installed timeline hooks: clock=1 relaunch=" +
                         std::string(relaunch_hook_ ? "1" : "0") +
                         " native_seek=" + (native_seek_ ? "1" : "0") +
                         " scroll_speed=" + (logic_chart_create_hook_ ? "1" : "0"));
    }
    return true;
}

void GameplayTimingService::uninstall() {
    bool has_controller = false;
    {
        std::lock_guard lock(mutex_);
        has_controller = static_cast<bool>(controller_);
    }
    if (has_controller) reset_controls();
    if (restart_pending()) {
        restart_.finish(RequestPhase::Unconfirmed, "shutdown");
        on_restart_request_terminal(RequestPhase::Unconfirmed, "shutdown");
    }
    restart_ = {};
    timing_scene_ = nullptr;
    if (registry_) {
        if (clock_hook_) registry_->unhook(clock_hook_, "ark:gameplay_timing");
        if (relaunch_hook_) registry_->unhook(relaunch_hook_, "ark:gameplay_timing");
        if (logic_chart_create_hook_) registry_->unhook(logic_chart_create_hook_, "ark:gameplay_timing");
    }
    clock_hook_ = 0;
    relaunch_hook_ = 0;
    logic_chart_create_hook_ = 0;
    relaunch_ = nullptr;
    native_seek_ = nullptr;
    registry_ = nullptr;
    relaunching_scene_.store(nullptr, std::memory_order_release);
    relaunch_guard_until_.store(0, std::memory_order_release);
    slots_.reset();
}

void GameplayTimingService::set_sandbox_mode(ArkSandboxMode mode) {
    sandbox_mode_.store(mode, std::memory_order_release);
    if (mode != ARK_SANDBOX_OFFLINE) {
        if (restart_pending()) {
            restart_.finish(RequestPhase::Unconfirmed, "offline_revoked");
            on_restart_request_terminal(RequestPhase::Unconfirmed, "offline_revoked");
        }
        reset_controls();
    }
}

void GameplayTimingService::bind_run(void* scene, uint64_t run) {
    if (!scene || !run) return;
    if (active_scene_.load() != scene) attach_scene(scene);
    const auto prior = run_id_.exchange(run);
    if (prior && prior != run && !is_relaunching()) {
        reset_controls();
    }
    {
        std::lock_guard lock(mutex_);
        clear_held_failure_if_stale_locked(current_scene_generation(), run);
    }
    if (prior != run) sync_.reset();
}

void GameplayTimingService::attach_scene(void* scene) {
    const auto previous = active_scene_.exchange(scene);
    if (previous == scene) return;
    const bool relaunching_now = is_relaunching();
    bool has_controller = false;
    {
        std::lock_guard lock(mutex_);
        has_controller = static_cast<bool>(controller_);
    }
    if (previous && has_controller && !relaunching_now) reset_controls();
    run_id_ = 0;
    {
        std::lock_guard lock(mutex_);
        held_failure_ = false;
        held_failure_reason_.clear();
        held_failure_scene_gen_ = 0;
        held_failure_run_id_ = 0;
    }
    set_previewing_notes(false);
    if (scene && scene != relaunching_scene_.load(std::memory_order_acquire)) {
        relaunching_scene_.store(nullptr, std::memory_order_release);
    }
    reset_clock_history(true);
    if (scene && (clock_rate() != 1.0f || note_hide_before_ms() != INT32_MIN ||
                  note_hide_after_ms() != INT32_MAX || preserve_scroll_speed()) &&
        !require_offline_and_latch("timeline_control")) reset_controls();
    if (audio_ && clock_rate() != 1.0f) {
        core::OwnerToken sync_owner;
        bool allow_sync = false;
        {
            std::lock_guard lock(mutex_);
            allow_sync = !audio_->song_busy(controller_) &&
                         (owns_song_ || (!controller_ && timing_wrote_audio_rate_));
            if (allow_sync) sync_owner = controller_;
        }
        if (allow_sync) {
            const float desired = clock_rate();
            const auto st = audio_->rate_status();
            const bool needs_sync =
                !st.interrupted && !st.fallback_active &&
                (std::fabs(st.requested_rate - desired) > 1e-4f ||
                 !st.has_applied_rate || std::fabs(st.applied_rate - desired) > 1e-4f);
            if (needs_sync) {
                if (sync_owner) {
                    core::OwnerScope scope(sync_owner);
                    if (scope.entered()) audio_->set_desired_song_rate(desired);
                } else {
                    audio_->set_desired_song_rate(desired);
                }
                std::lock_guard lock(mutex_);
                last_timing_audio_source_gen_ = audio_->source_generation();
                last_timing_audio_write_version_ = audio_->rate_write_version();
            }
        }
    }
}

void GameplayTimingService::detach_scene(void* scene) {
    if (!scene || !active_scene_.compare_exchange_strong(scene, nullptr)) return;
    const bool relaunching_now = is_relaunching();
    bool owned = false;
    bool restore_owned_audio = false;
    bool restore_unowned_audio = false;
    uint64_t expected_src_gen = 0;
    uint64_t expected_audio_ver = 0;
    {
        std::lock_guard lock(mutex_);
        owned = static_cast<bool>(controller_);
        if (!relaunching_now && timing_wrote_audio_rate_) {
            if (owned) {
                restore_owned_audio = true;
            } else {
                restore_unowned_audio = true;
                expected_src_gen = last_timing_audio_source_gen_;
                expected_audio_ver = last_timing_audio_write_version_;
                timing_wrote_audio_rate_ = false;
            }
        }
        if (!relaunching_now) {
            held_failure_ = false;
            held_failure_reason_.clear();
            held_failure_scene_gen_ = 0;
            held_failure_run_id_ = 0;
        }
    }
    if (owned && !relaunching_now) reset_controls();
    run_id_ = 0;
    set_previewing_notes(false);
    reset_clock_history(true);
    chart_time_ms_.store(-3000, std::memory_order_release);
    if (restore_owned_audio && audio_ && !audio_->song_busy(nullptr)) {
        const auto st = audio_->rate_status();
        if (std::fabs(st.requested_rate - 1.0f) > 1e-4f) {
            audio_->set_desired_song_rate(1.0f);
        }
    } else if (restore_unowned_audio && audio_ && !audio_->song_busy(nullptr)) {
        (void)audio_->restore_song_rate_if_matching(
            nullptr, expected_src_gen, expected_audio_ver, 1.0f, audio_->is_pitch_preserve(), false);
    }
}

bool GameplayTimingService::is_relaunching() const noexcept {
    return relaunching_scene_.load(std::memory_order_acquire) != nullptr &&
           monotonic_ms() < relaunch_guard_until_.load(std::memory_order_acquire);
}

void GameplayTimingService::begin_relaunch_guard(void* scene) {
    // Keep the published two-second is_relaunching window independent from
    // evidence of the incoming chart. Its expiry cannot confirm a restart.
    relaunching_scene_.store(scene, std::memory_order_release);
    relaunch_guard_until_.store(monotonic_ms() + kRelaunchGuardMs, std::memory_order_release);
    reset_clock_history(true);
}

uint64_t GameplayTimingService::last_restart_request_id() const {
    return dispatcher_->is_main_thread() ? dispatcher_->find_request(restart_.id()).id() : 0;
}

void GameplayTimingService::handle_relaunch_pre(void* scene, int32_t /*restart*/) {
    if (!scene || !dispatcher_->is_main_thread() || scene != active_scene_.load()) return;
    // This is an observation of an independent native action. The detour must
    // always forward it, even when no request capacity remains.
    auto origin = timing_scene_ ? timing_scene_->entered_chart(scene) : RestartScene{};
    const bool ambiguous = restart_pending() || origin.launch_busy;
    if (restart_pending()) {
        restart_.finish(RequestPhase::Unconfirmed, "native_restart");
        on_restart_request_terminal(RequestPhase::Unconfirmed, "native_restart");
    }
    if (timing_scene_) timing_scene_->interrupt_launch();
    core::OwnerScope host({});
    origin_ = std::move(origin);
    restart_ = dispatcher_->accept_request({}, "native_restart");
    if (restart_ && restart_.commit()) {
        restart_.await_confirmation();
        if (ambiguous || !origin_.generation || origin_.song_id.empty() || origin_.difficulty < 0) {
            const char* why = ambiguous ? "ambiguous_source" : "missing_origin";
            restart_.finish(RequestPhase::Unconfirmed, why);
            on_restart_request_terminal(RequestPhase::Unconfirmed, why);
        }
    }
    begin_relaunch_guard(scene);
}

void GameplayTimingService::observe_restart_clock(void* scene, bool valid) {
    if (!valid || !dispatcher_->is_main_thread() || !timing_scene_ || !scene ||
        restart_.phase() != RequestPhase::AwaitingConfirmation || active_scene_.load() != scene) return;
    auto current = timing_scene_->entered_chart(scene);
    if (current.generation <= origin_.generation || (origin_.run_id && (!current.run_id || current.run_id == origin_.run_id))) return;
    if (current.generation != origin_.generation + 1 || current.launch_busy) {
        restart_.finish(RequestPhase::Unconfirmed, "generation_mismatch");
        on_restart_request_terminal(RequestPhase::Unconfirmed, "generation_mismatch");
    } else if (!current.song_id.empty() && current.difficulty >= 0) {
        if (current.song_id == origin_.song_id && current.difficulty == origin_.difficulty) {
            const RestartScene confirmed = current;
            restart_.finish(RequestPhase::Succeeded, {}, std::move(current));
            on_restart_request_terminal(RequestPhase::Succeeded, {}, &confirmed);
        } else {
            restart_.finish(RequestPhase::Unconfirmed, "chart_mismatch");
            on_restart_request_terminal(RequestPhase::Unconfirmed, "chart_mismatch");
        }
    }
}

float GameplayTimingService::adjust_chart_scroll_speed(float speed) const {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return speed;
    if (!preserve_scroll_speed_.load(std::memory_order_acquire)) return speed;
    const float rate = clock_rate_.load(std::memory_order_acquire);
    if (rate <= 0.01f || std::fabs(rate - 1.0f) <= 1e-3f || speed <= 0.0f) return speed;
    const float adjusted = speed / rate;
    if (logger_ && diag_speed_logs_.fetch_add(1, std::memory_order_relaxed) < 24) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "LogicChart::create speed held: %.4f / %.2f = %.4f",
                      speed, rate, adjusted);
        logger_->log(ARK_LOG_INFO, "GameplayTiming", buf);
    }
    return adjusted;
}

bool GameplayTimingService::control_busy(bool with_audio) const {
    const auto& owner = core::current_owner();
    std::lock_guard lock(mutex_);
    return (controller_ && controller_ != owner) || (with_audio && audio_ && audio_->song_busy(owner));
}

bool GameplayTimingService::reserve_control(std::string_view reason, bool with_audio) {
    if (!dispatcher_->is_main_thread()) return false;
    if (!reason.empty() && !offline_control_available(reason)) return false;
    const auto owner = core::current_owner();
    if (owner && !owner->permits(ARK_CAP_TIMELINE_CONTROL)) return false;
    if (isolator_ && isolator_->is_playfield_controlled()) return false;
    // Main-thread writers always visit timeline then audio. No callbacks, stop,
    // device operations or latch until both checks and registration succeed.
    {
        std::lock_guard lock(mutex_);
        if (controller_ && controller_ != owner) return false;
        if (owner) {
            if (with_audio && audio_ && audio_->song_busy(owner)) return false;
            if (!controller_ && !ownership_.track(owner->mod_id,
                [this](std::string_view id) { unregister_mod(id); }, 550)) return false;
        }
        const bool add_song = owner && with_audio && audio_ && !owns_song_;
        if (add_song && !audio_->reserve_song(owner)) return false;
        const bool live = clock_hooked() || run_id_.load() || (isolator_ && isolator_->has_result_session());
        if ((owner && !owner->permits(ARK_CAP_TIMELINE_CONTROL)) ||
            (!reason.empty() && live && (!isolator_ ||
                !isolator_->protect_write(active_scene_.load(), run_id_.load(), reason)))) {
            if (add_song) audio_->release_song(owner);
            return false;
        }
        if (!reason.empty() && !live && isolator_) isolator_->mark_session_modified(reason);
        if (owner) {
            if (add_song) {
                controlled_source_ = audio_->source_generation();
                owns_song_ = true;
            }
            controller_ = owner;
        }
    }
    return true;
}

void GameplayTimingService::unregister_mod(std::string_view mod_id) {
    {
        std::lock_guard lock(mutex_);
        if (!controller_ || controller_ != core::current_owner() || controller_->mod_id != mod_id) return;
    }
    reset_controls();
}

void GameplayTimingService::reset_clock_history(bool reset_offsets) {
    last_real_ms_.store(0, std::memory_order_relaxed);
    seek_remainder_ = 0.0;
    sync_.reset();
    if (reset_offsets) {
        captured_base_offset_ = false;
        base_total_offset_ms_ = 0;
        base_aff_offset_ms_ = 0;
        last_applied_offset_ms_ = 0;
    }
}

void GameplayTimingService::reset_controls() {
    core::OwnerToken release;
    {
        std::lock_guard lock(mutex_);
        if (owns_song_) release = controller_;
        owns_song_ = false;
        active_lease_id_ = 0;
        timing_wrote_audio_rate_ = false;
        last_timing_audio_source_gen_ = 0;
        last_timing_audio_write_version_ = 0;
        held_failure_ = false;
        held_failure_reason_.clear();
        held_failure_scene_gen_ = 0;
        held_failure_run_id_ = 0;
        sync_.reset(TimingPolicy{});
        last_real_ms_.store(0, std::memory_order_relaxed);
        seek_remainder_ = 0.0;
        clock_rate_.store(1.0f, std::memory_order_release);
        preserve_scroll_speed_.store(false, std::memory_order_release);
        note_hide_before_ms_.store(INT32_MIN, std::memory_order_release);
        note_hide_after_ms_.store(INT32_MAX, std::memory_order_release);
        write_version_.fetch_add(1, std::memory_order_acq_rel);
        set_previewing_notes(false);
        relaunching_scene_.store(nullptr, std::memory_order_release);
        controller_.reset();
    }
    if (release && audio_) audio_->release_song(release);
}

bool GameplayTimingService::offline_control_available(std::string_view reason) const {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        if (logger_) logger_->log(ARK_LOG_WARN, "GameplayTiming",
                                  "Refused timeline mutation outside ARK_SANDBOX_OFFLINE: " + std::string(reason));
        return false;
    }
    if (clock_hooked() && (!isolator_ || !isolator_->result_isolation_ready(isolator_->runtime_status())))
        return false;
    return true;
}

bool GameplayTimingService::require_offline_and_latch(std::string_view reason) {
    if (!offline_control_available(reason)) return false;
    if (run_id_ || clock_hooked()) return isolator_ && isolator_->protect_write(active_scene_, run_id_, reason);
    if (isolator_) isolator_->mark_session_modified(reason);
    return true;
}

int64_t GameplayTimingService::monotonic_ms() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

void* GameplayTimingService::active_game_model() const {
    if (!registry_ && !native_seek_) return nullptr;
    void* scene = active_scene_.load(std::memory_order_acquire);
    if (!scene) return nullptr;
    return bindings::GameSceneView(scene, bindings_.get()).game_model().raw();
}

void* GameplayTimingService::active_chart_clock() const {
    void* gm = active_game_model();
    if (!gm) return nullptr;
    return bindings::GameModelView(gm, bindings_.get()).timeline().raw();
}

int32_t GameplayTimingService::read_chart_time_ms(const void* clock_obj) const {
    if (!clock_obj) return -3000;
    const bindings::GameTimelineView tl(clock_obj, bindings_.get());
    const uint8_t arrived = tl.clock_arrived();
    const int32_t offset  = tl.clock_offset();
    if (arrived != 0) {
        return tl.clock_current() - offset;
    }
    const int32_t seek = tl.clock_seek();
    return seek - offset + (seek <= 0 ? -3000 : 0);
}

int32_t GameplayTimingService::compute_seek_delta(int32_t current_time_ms,
                                                  int32_t current_seek_ms,
                                                  int32_t target_ms) noexcept {
    // Verified in GameTimeline::update (0x165b3ac..0x165b490) and GameModel::seek (0x13685a4..0x1368628):
    // chart_time = (elapsed - offset) + (seek <= 0 ? -3000 : 0) + seek.
    // Crossing seek == 0 adds/removes 3000ms, so compensate when computing the native delta.
    const int64_t old_bias = (current_seek_ms <= 0) ? -3000 : 0;
    const int64_t raw_delta = static_cast<int64_t>(target_ms) - static_cast<int64_t>(current_time_ms);
    const int64_t delta_pos = raw_delta + old_bias;
    if (static_cast<int64_t>(current_seek_ms) + delta_pos > 0) {
        return static_cast<int32_t>(std::clamp<int64_t>(delta_pos, INT32_MIN, INT32_MAX));
    }
    const int64_t delta_neg = raw_delta + (old_bias + 3000);
    if (static_cast<int64_t>(current_seek_ms) + delta_neg <= 0) {
        return static_cast<int32_t>(std::clamp<int64_t>(delta_neg, INT32_MIN, INT32_MAX));
    }
    const int64_t fallback = (target_ms > 0) ? (1 - static_cast<int64_t>(current_seek_ms))
                                             : (-static_cast<int64_t>(current_seek_ms));
    return static_cast<int32_t>(std::clamp<int64_t>(fallback, INT32_MIN, INT32_MAX));
}

bool GameplayTimingService::seek_to(int32_t target_ms, bool with_audio) {
    if (!dispatcher_->is_main_thread() || (!registry_ && !native_seek_)) return false;
    void* gm = active_game_model();
    void* clk = active_chart_clock();
    if (!gm || !clk || !native_seek_ || !reserve_control("timeline_seek", with_audio)) return false;
    const int32_t current = read_chart_time_ms(clk);
    const int32_t cur_seek = bindings::GameTimelineView(clk, bindings_.get()).clock_seek();
    const int32_t delta = compute_seek_delta(current, cur_seek, target_ms);
    native_seek_(gm, delta, with_audio ? 1 : 0);
    if (timing_scene_) timing_scene_->timeline_changed();
    if (with_audio && audio_ && target_ms < current) audio_->clear_gameplay_hit_sfx_history();
    note_timeline_seeked(read_chart_time_ms(clk));
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "GameplayTiming",
                     "native seek: " + std::to_string(current) + " -> " + std::to_string(target_ms) +
                         " (seek=" + std::to_string(cur_seek) + ", delta=" + std::to_string(delta) +
                         ", audio=" + (with_audio ? "1" : "0") + ")");
    }
    return true;
}

void GameplayTimingService::note_timeline_seeked(int32_t chart_time_ms) {
    chart_time_ms_.store(chart_time_ms, std::memory_order_release);
    reset_clock_history(false);
}

bool GameplayTimingService::initialize_music_origin() {
    const auto update = slots_ ? slots_->clock_update.load_next() : nullptr;
    const bindings::GameTimelineView clock(active_chart_clock(), bindings_.get());
    if (!update || !clock || !clock.clock_arrived() || !audio_) return false;
    if (clock.audio_started()) return true;
    const auto start_offset = clock.music_start_offset();
    if (!start_offset || !require_offline_and_latch("seek_music_origin")) return false;

    update(clock.raw());
    if (clock.audio_started()) return true;
    const auto frozen = clock.clock_frozen();
    const auto previous_offset = clock.clock_offset();
    const int64_t prime_offset = static_cast<int64_t>(clock.clock_current()) + *start_offset - 1;
    if (prime_offset < INT32_MIN || prime_offset > INT32_MAX) return false;
    clock.set_clock_frozen(0);
    clock.set_clock_offset(static_cast<int32_t>(prime_offset));
    update(clock.raw());
    clock.set_clock_frozen(frozen);
    if (clock.audio_started()) return audio_->set_bgm_paused(true, 0);
    clock.set_clock_offset(previous_offset);
    return false;
}

bool GameplayTimingService::restart_at(int32_t start_ms) {
    if (!dispatcher_->is_main_thread() || (!registry_ && !relaunch_) || restart_pending()) return false;
    void* scene = active_scene_.load(std::memory_order_acquire);
    if (!scene || !relaunch_ || is_relaunching() || sandbox_mode_.load() != ARK_SANDBOX_OFFLINE) return false;
    auto origin = timing_scene_ ? timing_scene_->entered_chart(scene) : RestartScene{};
    if (origin.launch_busy || !origin.generation || origin.song_id.empty() || origin.difficulty < 0) return false;

    auto orig_relaunch = slots_ ? slots_->relaunch.load_next() : nullptr;
    if (!orig_relaunch) orig_relaunch = relaunch_;

    const bool mid_start = (start_ms > -3000);
    if (mid_start && (!native_seek_ || !active_chart_clock())) return false;
    auto ticket = dispatcher_->accept_request({}, "timeline_restart");
    if (!ticket) return false;
    restart_ = ticket;
    origin_ = std::move(origin);
    // A native seek is already observable. No cancellation after this point
    // can promise that the original scene remained untouched.
    if (!reserve_control("timeline_restart", true) || !ticket.commit()) {
        ticket.finish(RequestPhase::Failed, "restart_unavailable");
        return false;
    }
    if (mid_start) {
        // The new scene copies the model's current time as its native start time.
        if (!seek_to(start_ms, /*with_audio=*/true)) {
            ticket.finish(RequestPhase::Failed, "seek_failed");
            if (logger_) {
                logger_->log(ARK_LOG_WARN, "GameplayTiming",
                             "restart_at(" + std::to_string(start_ms) + "): native seek unavailable");
            }
            return false;
        }
        if (!ticket.live() || scene != active_scene_.load() || !timing_scene_ ||
            timing_scene_->entered_chart(scene).generation != origin_.generation) {
            ticket.finish(RequestPhase::Unconfirmed, "interrupted_after_seek");
            return false;
        }
        // Native seek can leave the cached steady time at the paused frame until the next tick.
        const bindings::GameTimelineView clock(active_chart_clock(), bindings_.get());
        if (clock && clock.use_override()) {
            const int64_t start_clock = static_cast<int64_t>(start_ms) + clock.audio_offset_ms();
            if (start_clock >= INT32_MIN && start_clock <= INT32_MAX) {
                clock.set_override_ms(static_cast<int32_t>(start_clock));
                timing_scene_->timeline_changed();
            }
        }
    }

    begin_relaunch_guard(scene);
    if (audio_) {
        audio_->set_desired_song_rate(clock_rate());
    }
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "GameplayTiming",
                     "relaunch(" + std::to_string(start_ms) + ", mid_start=" +
                         (mid_start ? "1" : "0") + ", rate=" + std::to_string(clock_rate()) + ")");
    }
    if (!ticket.live() || scene != active_scene_.load() || !timing_scene_ ||
        timing_scene_->entered_chart(scene).generation != origin_.generation ||
        !ticket.await_confirmation()) {
        ticket.finish(RequestPhase::Unconfirmed, "restart_interrupted");
        return false;
    }
    orig_relaunch(scene, mid_start ? 1 : 0);
    return true;
}

int32_t GameplayTimingService::compute_scaled_timeline_offset(int32_t aff_offset_ms,
                                                              int32_t base_total_offset_ms,
                                                              float rate,
                                                              bool scale_device_offset) noexcept {
    if (!scale_device_offset || !std::isfinite(rate)) return base_total_offset_ms;
    const float clamped = std::clamp(rate, kMinClockRate, kMaxClockRate);
    if (std::fabs(clamped - 1.0f) < 1e-4f) return base_total_offset_ms;
    const int64_t device_offset = static_cast<int64_t>(base_total_offset_ms) - static_cast<int64_t>(aff_offset_ms);
    const int64_t scaled_device = static_cast<int64_t>(std::llround(static_cast<double>(device_offset) * clamped));
    return static_cast<int32_t>(std::clamp<int64_t>(
        static_cast<int64_t>(aff_offset_ms) + scaled_device, INT32_MIN, INT32_MAX));
}

int32_t GameplayTimingService::compute_smooth_sync_correction(int32_t drift_ms,
                                                              int64_t since_last_sync_ms,
                                                              bool smooth_audio_sync) noexcept {
    TimingPolicy policy;
    policy.smooth_audio_sync = smooth_audio_sync;
    return AudioClockSync::correction(drift_ms, since_last_sync_ms, policy);
}

bool GameplayTimingService::set_timing_policy(TimingPolicy policy) {
    if (!policy.valid() || (isolator_ && isolator_->is_playfield_controlled())) return false;
    if (!reserve_control("timeline_policy")) return false;
    sync_.reset(policy);
    return true;
}

TimingPolicy GameplayTimingService::timing_policy() const noexcept {
    return sync_.policy();
}

std::optional<ClockSample> GameplayTimingService::clock_sample() const {
    return sync_.snapshot(audio_);
}

void GameplayTimingService::handle_clock_update_post(void* clock_obj) {
    if (!clock_obj || !dispatcher_->is_main_thread()) return;
    void* gm_raw = active_game_model();
    if (!gm_raw) return;
    const auto& b = bindings_.get();
    const bindings::GameModelView gm(gm_raw, b);
    void* chart_clk = gm.timeline().raw();
    if (!chart_clk || chart_clk != clock_obj) return;
    const auto run = run_id_.load();
    const auto scene = active_scene_.load();

    const bindings::GameTimelineView tl(chart_clk, b);
    const bool offline = sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE;
    bool controller_stale = false;
    {
        std::lock_guard lock(mutex_);
        if (controller_ && (!controller_->active() || !controller_->permits(ARK_CAP_TIMELINE_CONTROL))) {
            controller_stale = true;
        }
    }
    if (controller_stale) {
        reset_controls();
    }
    const float rate = offline ? clock_rate() : 1.0f;
    const bool arrived = tl.clock_arrived() != 0;
    const bool frozen = tl.clock_frozen() != 0;

    if (!captured_base_offset_) {
        base_total_offset_ms_ = tl.clock_offset();
        const auto chart = gm.logic_chart();
        base_aff_offset_ms_ = chart ? chart.audio_offset() : 0;
        last_applied_offset_ms_ = base_total_offset_ms_;
        captured_base_offset_ = true;
    }
    const auto policy = offline ? timing_policy() : TimingPolicy{};
    if (offline) {
        const bool scale_dev = policy.scale_device_offset;
        const int32_t desired_offset = compute_scaled_timeline_offset(
            base_aff_offset_ms_, base_total_offset_ms_, rate, scale_dev);
        if (desired_offset != last_applied_offset_ms_) {
            tl.set_clock_offset(desired_offset);
            last_applied_offset_ms_ = desired_offset;
        }
    } else if (captured_base_offset_ && last_applied_offset_ms_ != base_total_offset_ms_) {
        tl.set_clock_offset(base_total_offset_ms_);
        last_applied_offset_ms_ = base_total_offset_ms_;
    }

    const int64_t offset_shift =
        static_cast<int64_t>(last_applied_offset_ms_) - static_cast<int64_t>(base_total_offset_ms_);
    const int32_t sync_origin_ms = static_cast<int32_t>(std::clamp<int64_t>(
        static_cast<int64_t>(tl.audio_start_chart_ms()) - offset_shift,
        static_cast<int64_t>(INT32_MIN), static_cast<int64_t>(INT32_MAX)));

    const bool polling = offline && arrived && !frozen && (rate != 1.0f || policy.sample_at_unity);
    if (polling) {
        const int64_t now_ms = monotonic_ms();
        const int64_t prev_ms = last_real_ms_.exchange(now_ms, std::memory_order_relaxed);
        const int64_t raw_elapsed = (prev_ms > 0 && now_ms > prev_ms) ? (now_ms - prev_ms) : 0;
        // Avoid permanent rate-clock lag across >100ms GC/render stutters while bounding suspend jumps.
        const int64_t elapsed = std::min<int64_t>(raw_elapsed, 5000);
        if (elapsed > 0) {
            seek_remainder_ += static_cast<double>(elapsed) * (static_cast<double>(rate) - 1.0);
            const int64_t whole = static_cast<int64_t>(seek_remainder_);
            if (whole != 0) {
                seek_remainder_ -= static_cast<double>(whole);
                const int64_t next_origin = std::clamp<int64_t>(
                    static_cast<int64_t>(tl.clock_origin()) - whole,
                    static_cast<int64_t>(INT32_MIN), static_cast<int64_t>(INT32_MAX));
                tl.set_clock_origin(static_cast<int32_t>(next_origin));
            }
        }
        const auto correction = audio_ ? sync_.poll(*audio_, now_ms, read_chart_time_ms(chart_clk),
                                                     sync_origin_ms, rate != 1.0f, run) : 0;
        if (scene != active_scene_ || run != run_id_) return;
        if (correction) {
            const int64_t origin = std::clamp<int64_t>(
                static_cast<int64_t>(tl.clock_origin()) - static_cast<int64_t>(correction),
                static_cast<int64_t>(INT32_MIN), static_cast<int64_t>(INT32_MAX));
            tl.set_clock_origin(static_cast<int32_t>(origin));
        }
    } else if (last_real_ms_.load(std::memory_order_relaxed) != 0) {
        reset_clock_history(false);
    }

    if (audio_ && rate != 1.0f) {
        core::OwnerToken sync_owner;
        bool allow_sync = false;
        {
            std::lock_guard lock(mutex_);
            allow_sync = !audio_->song_busy(controller_) &&
                         (owns_song_ || (!controller_ && timing_wrote_audio_rate_));
            if (allow_sync) sync_owner = controller_;
        }
        if (allow_sync) {
            const auto st = audio_->rate_status();
            const bool needs_sync =
                !st.interrupted && !st.fallback_active &&
                (std::fabs(st.requested_rate - rate) > 1e-4f ||
                 !st.has_applied_rate || std::fabs(st.applied_rate - rate) > 1e-4f);
            if (needs_sync) {
                if (sync_owner) {
                    core::OwnerScope scope(sync_owner);
                    if (scope.entered()) audio_->set_desired_song_rate(rate);
                } else {
                    audio_->set_desired_song_rate(rate);
                }
                std::lock_guard lock(mutex_);
                last_timing_audio_source_gen_ = audio_->source_generation();
                last_timing_audio_write_version_ = audio_->rate_write_version();
            }
        }
    }

    if (scene != active_scene_ || run != run_id_) return;
    const int32_t chart_time = read_chart_time_ms(chart_clk);
    chart_time_ms_.store(chart_time, std::memory_order_release);
    tick_active_plan_timeout();
    if (restart_pending() && arrived && run && !frozen) {
        // A fresh chart tick is valid during pre-roll, even before BGM starts.
        const bool audio_required = chart_time >= 0 && audio_ && audio_->provider_ready();
        if (audio_required) {
            if (!polling) (void)sync_.poll(*audio_, monotonic_ms(), chart_time, sync_origin_ms, false, run);
            const auto sample = observation();
            if (sample.run_id != run || sample.status != ClockStatus::Valid) return;
        }
        if (scene == active_scene_ && run == run_id_) observe_restart_clock(scene, true);
    }
}

void GameplayTimingService::apply_note_cutoff_to_logic_chart(void* logic_chart) const {
    if (!logic_chart) return;
    if (previewing_notes_.load(std::memory_order_acquire)) return;
    if (isolator_ && isolator_->is_playfield_controlled()) return;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return;
    const int32_t cutoff_a = note_hide_before_ms_.load(std::memory_order_acquire);
    const int32_t cutoff_b = note_hide_after_ms_.load(std::memory_order_acquire);
    if (cutoff_a == INT32_MIN && cutoff_b == INT32_MAX) return;

    const auto& b = bindings_.get();
    const auto all_notes = read_mem<PtrVecRaw>(logic_chart, b.gameplay.logic_chart_all_notes_begin_offset);
    size_t note_count = 0;
    if (!valid_ptr_vec(all_notes, note_count) || note_count == 0) return;

    size_t suppressed_full = 0;
    size_t suppressed_partial = 0;
    for (size_t i = 0; i < note_count; ++i) {
        void* note = all_notes.begin[i];
        const std::string_view rtti = rtti_name_of(note);
        const bool is_arc = (rtti == "12LogicArcNote");
        const bool is_hold = (rtti == "13LogicHoldNote");
        if (!is_arc && !is_hold && rtti != "12LogicTapNote" && rtti != "15LogicArcTapNote" &&
            rtti != "14LogicFlickNote") continue;

        const bindings::LogicNoteView nview(note, b);
        const int32_t start_ms = nview.start_time_ms();
        const int32_t raw_end_ms = nview.end_time_ms();
        const int32_t end_ms = (raw_end_ms >= start_ms) ? raw_end_ms : start_ms;

        const bool entirely_before_a = (cutoff_a != INT32_MIN && end_ms < cutoff_a);
        const bool entirely_after_b = (cutoff_b != INT32_MAX && start_ms > cutoff_b);
        const bool spans_a = (cutoff_a != INT32_MIN && start_ms < cutoff_a && end_ms >= cutoff_a);
        const bool spans_b = (cutoff_b != INT32_MAX && start_ms <= cutoff_b && end_ms > cutoff_b);
        if (!entirely_before_a && !entirely_after_b && !spans_a && !spans_b) continue;

        if (entirely_before_a || entirely_after_b) {
            suppress_single_logic_note(note, b);
            if (is_arc || is_hold) {
                mark_judge_points_outside(note, cutoff_a, cutoff_b, /*force_all=*/true, b);
            }
            ++suppressed_full;
        } else if (is_arc || is_hold) {
            // Long note spanning across cutoff A and/or strict cutoff B:
            // suppress judge points strictly outside [A, B] (keeping t == A and t == B active).
            mark_judge_points_outside(note, cutoff_a, cutoff_b, /*force_all=*/false, b);
            ++suppressed_partial;
        }
        if (is_arc) {
            const auto taps = read_mem<PtrVecRaw>(note, b.gameplay.logic_arc_arctaps_begin_offset);
            size_t tap_count = 0;
            if (valid_ptr_vec(taps, tap_count)) {
                for (size_t j = 0; j < tap_count; ++j) {
                    const bindings::LogicNoteView tap(taps.begin[j], b);
                    if (tap && (tap.start_time_ms() < cutoff_a || tap.start_time_ms() > cutoff_b)) {
                        suppress_single_logic_note(tap.raw(), b);
                    }
                }
            }
        }
    }
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "GameplayTiming",
                     "Suppressed logic notes outside [" +
                         (cutoff_a == INT32_MIN ? std::string("-inf") : std::to_string(cutoff_a)) + ", " +
                         (cutoff_b == INT32_MAX ? std::string("+inf") : std::to_string(cutoff_b)) +
                         "] ms: full=" + std::to_string(suppressed_full) +
                         " partial=" + std::to_string(suppressed_partial));
    }
}

void GameplayTimingService::apply_note_visibility_cutoff(void* render_note,
                                                         void* logic_note,
                                                         uint8_t note_kind) const {
    if (!render_note || !logic_note) return;
    if (previewing_notes_.load(std::memory_order_acquire)) return;
    if (isolator_ && isolator_->is_playfield_controlled()) return;
    if (sandbox_mode_.load(std::memory_order_relaxed) != ARK_SANDBOX_OFFLINE) return;
    const int32_t cutoff_a = note_hide_before_ms_.load(std::memory_order_relaxed);
    const int32_t cutoff_b = note_hide_after_ms_.load(std::memory_order_relaxed);
    if (cutoff_a == INT32_MIN && cutoff_b == INT32_MAX) return;

    const auto& b = bindings_.get();
    const bindings::LogicNoteView nview(logic_note, b);
    const int32_t start_ms = nview.start_time_ms();
    const int32_t raw_end_ms = nview.end_time_ms();
    const int32_t end_ms = (raw_end_ms >= start_ms) ? raw_end_ms : start_ms;

    const bool entirely_before_a = (cutoff_a != INT32_MIN && end_ms < cutoff_a);
    const bool entirely_after_b = (cutoff_b != INT32_MAX && start_ms > cutoff_b);
    const bool spans_a = (cutoff_a != INT32_MIN && start_ms < cutoff_a && end_ms >= cutoff_a);
    const bool spans_b = (cutoff_b != INT32_MAX && start_ms <= cutoff_b && end_ms > cutoff_b);
    const bool outside = entirely_before_a || entirely_after_b;
    const bool before_a = cutoff_a != INT32_MIN && chart_time_ms() < cutoff_a;
    if (!outside && !spans_a && !spans_b && !before_a) return;

    const auto type = note_kind == 255 ? rtti_name_of(render_note) : std::string_view{};
    const bool is_arc = note_kind == 2 || type == "13RenderArcNote";
    const bool is_hold = note_kind == 1 || type == "14RenderHoldNote";
    const bool is_arc_tap = note_kind == 3 || type == "16RenderArcTapNote";
    const bindings::RenderNoteView rview(render_note, b);

    // Native update can show the TrackLayer cap again even for a crossing
    // Arc. Leave the approaching mesh visible and resume native control at A.
    if (is_arc && (outside || before_a)) {
        if (const auto cap = rview.arc_cap_sprite()) cap.set_visible(false);
    }

    if (outside) {
        // Re-assert LogicNote suppression every frame so GameModel::seek/fast-forward cannot re-arm Losts.
        suppress_single_logic_note(logic_note, b);
        if (is_arc || is_hold) {
            mark_judge_points_outside(logic_note, cutoff_a, cutoff_b, /*force_all=*/true, b);
        }
        set_node_visible_raw(render_note, false, b);
        if (is_arc_tap) {
            if (const auto shadow = rview.arctap_ground_shadow()) shadow.set_visible(false);
        }
    } else if ((spans_a || spans_b) && (is_arc || is_hold)) {
        mark_judge_points_outside(logic_note, cutoff_a, cutoff_b, /*force_all=*/false, b);
    }
}

bool GameplayTimingService::set_clock_rate(float rate) {
    if (!std::isfinite(rate)) return false;
    const float clamped = std::clamp(rate, kMinClockRate, kMaxClockRate);
    if (clamped != 1.0f && isolator_ && isolator_->is_playfield_controlled()) return false;
    if (!reserve_control(clamped != 1.0f ? "timeline_rate" : "", true)) return false;
    if (clock_rate_.exchange(clamped, std::memory_order_acq_rel) != clamped) reset_clock_history(false);
    write_version_.fetch_add(1, std::memory_order_acq_rel);
    if (audio_) {
        audio_->set_desired_song_rate(clamped);
        {
            std::lock_guard lock(mutex_);
            timing_wrote_audio_rate_ = true;
            last_timing_audio_source_gen_ = audio_->source_generation();
            last_timing_audio_write_version_ = audio_->rate_write_version();
        }
        const auto st = audio_->rate_status();
        if (st.fallback_active && st.applied_rate > 0.0f && st.applied_rate < clamped - 1e-4f) {
            // Keep chart clock locked to audio's rolled-back rate (e.g. 2.00x on Stage-2 DSP failure).
            clock_rate_.store(st.applied_rate, std::memory_order_release);
            write_version_.fetch_add(1, std::memory_order_acq_rel);
        }
    }
    return true;
}

bool GameplayTimingService::set_preserve_scroll_speed(bool enabled) {
    if (enabled && isolator_ && isolator_->is_playfield_controlled()) return false;
    if (!reserve_control(enabled ? "timeline_scroll_speed_hold" : "")) return false;
    preserve_scroll_speed_.store(enabled, std::memory_order_release);
    write_version_.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

bool GameplayTimingService::set_note_hide_before_ms(int32_t cutoff_ms) {
    const int32_t cur_b = note_hide_after_ms_.load(std::memory_order_acquire);
    if (cutoff_ms != INT32_MIN && cur_b != INT32_MAX && cutoff_ms >= cur_b) {
        return false;
    }
    if (cutoff_ms != INT32_MIN && isolator_ && isolator_->is_playfield_controlled()) return false;
    if (!reserve_control(cutoff_ms != INT32_MIN ? "timeline_note_visibility" : "")) return false;
    {
        std::lock_guard lock(mutex_);
        const int32_t locked_b = note_hide_after_ms_.load(std::memory_order_acquire);
        if (cutoff_ms != INT32_MIN && locked_b != INT32_MAX && cutoff_ms >= locked_b) {
            return false;
        }
        note_hide_before_ms_.store(cutoff_ms, std::memory_order_release);
        write_version_.fetch_add(1, std::memory_order_acq_rel);
    }
    return true;
}

bool GameplayTimingService::set_note_hide_after_ms(int32_t cutoff_ms) {
    const int32_t cur_a = note_hide_before_ms_.load(std::memory_order_acquire);
    if (cutoff_ms != INT32_MAX && cur_a != INT32_MIN && cur_a >= cutoff_ms) {
        return false;
    }
    if (cutoff_ms != INT32_MAX && isolator_ && isolator_->is_playfield_controlled()) return false;
    if (!reserve_control(cutoff_ms != INT32_MAX ? "timeline_note_visibility_end" : "")) return false;
    {
        std::lock_guard lock(mutex_);
        const int32_t locked_a = note_hide_before_ms_.load(std::memory_order_acquire);
        if (cutoff_ms != INT32_MAX && locked_a != INT32_MIN && locked_a >= cutoff_ms) {
            return false;
        }
        note_hide_after_ms_.store(cutoff_ms, std::memory_order_release);
        write_version_.fetch_add(1, std::memory_order_acq_rel);
    }
    return true;
}

bool GameplayTimingService::set_ab_range(int32_t a_ms, int32_t b_ms) {
    if (a_ms != INT32_MIN && b_ms != INT32_MAX && a_ms >= b_ms) {
        return false;
    }
    const bool bounded = (a_ms != INT32_MIN || b_ms != INT32_MAX);
    if (bounded && isolator_ && isolator_->is_playfield_controlled()) return false;
    if (!reserve_control(bounded ? "timeline_ab_range" : "")) return false;
    {
        std::lock_guard lock(mutex_);
        note_hide_before_ms_.store(a_ms, std::memory_order_release);
        note_hide_after_ms_.store(b_ms, std::memory_order_release);
        write_version_.fetch_add(1, std::memory_order_acq_rel);
    }
    return true;
}

} // namespace ark::runtime
