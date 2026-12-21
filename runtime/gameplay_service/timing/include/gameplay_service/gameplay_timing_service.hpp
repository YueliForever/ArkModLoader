#pragma once

#include "ark/core/activation.hpp"

#include <atomic>
#include <climits>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "ark/core/hal.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "game/views/gameplay_views.hpp"
#include "gameplay_service/audio_clock_sync.hpp"
#include "host/main_thread_dispatcher.hpp"

namespace ark::runtime {

class IAudioPort;
class ISandboxIsolationPort;

enum class PlaybackFaultStage : uint8_t {
    ControlAcquire = 0,
    LogicWrite = 1,
    AudioWrite = 2,
    RenderConfirm = 3,
    RestartDispatch = 4,
    CompensationRestore = 5,
    ReadbackUnreadable = 6,
    ExternalInterferenceSameValue = 7,
    ChannelRebuildMidWrite = 8,
};

// Offline-native chart clock, synchronized BGM rate, relaunch and note visibility.
class GameplayTimingService : public IGameplayTimingPort {
public:
    using PlaybackFaultHook = std::function<bool(PlaybackFaultStage stage)>;

    GameplayTimingService(IAudioPort* audio, ISandboxIsolationPort* isolator,
                          core::ILogger* logger = nullptr,
                          MainThreadDispatcher* dispatcher = nullptr);
    ~GameplayTimingService() override;

    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }
    bool install(const core::IBinaryImage& image, core::NativeHookRegistry& registry);
    void uninstall();
    [[nodiscard]] bool clock_hooked() const noexcept override { return clock_hook_ != 0; }
    [[nodiscard]] bool scroll_speed_hooked() const noexcept override { return logic_chart_create_hook_ != 0; }

    void set_sandbox_mode(ArkSandboxMode mode);
    [[nodiscard]] ArkSandboxMode sandbox_mode() const noexcept { return sandbox_mode_.load(std::memory_order_acquire); }
    [[nodiscard]] bool has_scene() const noexcept { return active_scene_.load() != nullptr; }
    void attach_scene(void* scene) override;
    void bind_run(void* scene, uint64_t run) override;
    [[nodiscard]] ClockSample observation() const { return sync_.observation(audio_); }
    void detach_scene(void* scene) override;
    void bind_timing_scene(ITimingScenePort* source) override { timing_scene_ = source; }
    bool restart_pending() const override { return !restart_.terminal(); }
    [[nodiscard]] uint64_t last_restart_request_id() const;
    void unregister_mod(std::string_view mod_id);

    static constexpr float kMinClockRate = 0.25f;
    static constexpr float kMaxClockRate = 2.50f;

    [[nodiscard]] bool control_busy(bool with_audio) const override;
    bool reserve_control(std::string_view offline_reason, bool with_audio = false) override;
    bool set_clock_rate(float rate) override;
    [[nodiscard]] float clock_rate() const noexcept override { return clock_rate_.load(std::memory_order_acquire); }
    bool set_preserve_scroll_speed(bool enabled) override;
    [[nodiscard]] bool preserve_scroll_speed() const noexcept override {
        return preserve_scroll_speed_.load(std::memory_order_acquire);
    }
    bool set_note_hide_before_ms(int32_t cutoff_ms) override;
    [[nodiscard]] int32_t note_hide_before_ms() const noexcept override {
        return note_hide_before_ms_.load(std::memory_order_acquire);
    }
    bool set_note_hide_after_ms(int32_t cutoff_ms) override;
    [[nodiscard]] int32_t note_hide_after_ms() const noexcept override {
        return note_hide_after_ms_.load(std::memory_order_acquire);
    }
    bool set_ab_range(int32_t a_ms, int32_t b_ms) override;
    bool clear_ab_range() override { return set_ab_range(INT32_MIN, INT32_MAX); }
    [[nodiscard]] uint64_t write_version() const noexcept override {
        return write_version_.load(std::memory_order_acquire);
    }
    [[nodiscard]] int32_t chart_time_ms() const noexcept override {
        return chart_time_ms_.load(std::memory_order_acquire);
    }
    bool seek_to(int32_t target_ms, bool with_audio = true) override;
    bool initialize_music_origin() override;
    bool restart_at(int32_t start_ms) override;
    [[nodiscard]] bool is_relaunching() const noexcept override;
    bool set_timing_policy(TimingPolicy policy) override;
    [[nodiscard]] TimingPolicy timing_policy() const noexcept override;
    [[nodiscard]] std::optional<ClockSample> clock_sample() const override;

    /* Unified recoverable playback plan & structured control (A11 / M1) */
    [[nodiscard]] TimelineStatusSnapshot timeline_status() const override;
    TimingControlReceipt acquire_control_lease(bool with_audio) override;
    bool release_control_lease(uint64_t lease_id) override;
    PlaybackPlanReceipt apply_playback_plan(const PlaybackPlanSpec& spec) override;
    [[nodiscard]] std::optional<PlaybackPlanReceipt> playback_plan_status(uint64_t plan_id = 0) const override;
    PlaybackPlanReceipt cancel_playback_plan(uint64_t plan_id = 0) override;
    PlaybackPlanReceipt recover_playback(bool force_clear = false) override;
    PlaybackPlanReceipt request_restart(int32_t start_ms,
                                        uint64_t expected_scene_generation = 0,
                                        uint32_t timeout_ms = 5000) override;
    TimingSeekReceipt seek_structured(const TimingSeekRequest& req) override;

    /* Deterministic fault injection for host unit tests (zero overhead when unset) */
    void set_fault_hook_for_test(PlaybackFaultHook hook);
    void bump_write_version_for_test() noexcept { write_version_.fetch_add(1, std::memory_order_acq_rel); }

    [[nodiscard]] static int32_t compute_seek_delta(int32_t current_time_ms,
                                                    int32_t current_seek_ms,
                                                    int32_t target_ms) noexcept;
    [[nodiscard]] static int32_t compute_scaled_timeline_offset(int32_t aff_offset_ms,
                                                                int32_t base_total_offset_ms,
                                                                float rate,
                                                                bool scale_device_offset) noexcept;
    [[nodiscard]] static int32_t compute_smooth_sync_correction(int32_t drift_ms,
                                                                int64_t since_last_sync_ms,
                                                                bool smooth_audio_sync) noexcept;
    void apply_note_cutoff_to_logic_chart(void* logic_chart) const override;
    void apply_note_visibility_cutoff(void* render_note, void* logic_note, uint8_t note_kind = 255) const override;
    void set_previewing_notes(bool previewing) override {
        previewing_notes_.store(previewing, std::memory_order_release);
    }
    void note_timeline_seeked(int32_t chart_time_ms) override;

    void handle_clock_update_post(void* clock);
    void handle_relaunch_pre(void* scene, int32_t restart);
    void observe_restart_clock(void* scene, bool valid);
    float adjust_chart_scroll_speed(float speed) const;
    void set_relaunch_fn_for_test(void (*fn)(void*, int32_t),
                                  void (*seek_fn)(void*, int32_t, int32_t) = nullptr) noexcept {
        relaunch_ = fn;
        if (seek_fn) native_seek_ = seek_fn;
    }

private:
    struct PlanRecord {
        PlaybackPlanReceipt receipt;
        AsyncRequest request;
        core::OwnerToken owner;
        int64_t deadline_ms = 0;
        bool awaiting_restart = false;
        uint64_t origin_scene_gen = 0;
        uint64_t origin_run_id = 0;
        bool degraded = false;
    };

    void reset_controls();
    void begin_relaunch_guard(void* scene);
    void reset_clock_history(bool reset_offsets);
    bool offline_control_available(std::string_view reason) const;
    bool require_offline_and_latch(std::string_view reason);
    void* active_game_model() const;
    void* active_chart_clock() const;
    int32_t read_chart_time_ms(const void* clock) const;
    static int64_t monotonic_ms();
    [[nodiscard]] bool is_main_thread_now() const noexcept {
        return !dispatcher_ || !dispatcher_->has_main_thread() || dispatcher_->is_main_thread();
    }
    [[nodiscard]] uint64_t current_scene_generation() const;
    [[nodiscard]] uint64_t current_chart_revision() const;
    [[nodiscard]] bool check_fault_for_test(PlaybackFaultStage stage) const;
    void clear_held_failure_if_stale_locked(uint64_t scene_gen, uint64_t run_id);
    void enter_held_failure_locked(uint64_t scene_gen, uint64_t run_id, std::string reason);
    void record_plan_locked(PlanRecord rec);
    void on_restart_request_terminal(RequestPhase phase,
                                     std::string_view error,
                                     const RestartScene* confirmed_scene = nullptr);
    void tick_active_plan_timeout();

    IAudioPort* audio_;
    ISandboxIsolationPort* isolator_;
    core::ILogger* logger_;
    core::NativeHookRegistry* registry_ = nullptr;
    bindings::BindingsHolder bindings_{};
    uint64_t clock_hook_ = 0;
    uint64_t relaunch_hook_ = 0;
    uint64_t logic_chart_create_hook_ = 0;
    struct DetourSlots;
    std::unique_ptr<DetourSlots> slots_;
    void (*relaunch_)(void*, int32_t) = nullptr;
    void (*native_seek_)(void*, int32_t, int32_t) = nullptr;

    std::atomic<ArkSandboxMode> sandbox_mode_{ARK_SANDBOX_STANDARD};
    std::atomic<uint64_t> run_id_{0};
    std::atomic<void*> active_scene_{nullptr};
    std::atomic<float> clock_rate_{1.0f};
    std::atomic<bool> preserve_scroll_speed_{false};
    std::atomic<int32_t> note_hide_before_ms_{INT32_MIN};
    std::atomic<int32_t> note_hide_after_ms_{INT32_MAX};
    std::atomic<uint64_t> write_version_{0};
    std::atomic<bool> previewing_notes_{false};
    std::atomic<int32_t> chart_time_ms_{-3000};
    std::atomic<int64_t> last_real_ms_{0};
    AudioClockSync sync_;
    std::atomic<int64_t> relaunch_guard_until_{0};
    std::atomic<void*> relaunching_scene_{nullptr};
    std::unique_ptr<MainThreadDispatcher> local_dispatcher_;
    MainThreadDispatcher* dispatcher_;
    ITimingScenePort* timing_scene_ = nullptr;
    AsyncRequest restart_;
    RestartScene origin_;
    bool captured_base_offset_ = false;
    int32_t base_total_offset_ms_ = 0;
    int32_t base_aff_offset_ms_ = 0;
    int32_t last_applied_offset_ms_ = 0;
    mutable std::atomic<int> diag_speed_logs_{0};
    double seek_remainder_ = 0.0;

    mutable std::mutex mutex_;
    core::ResourceDomain ownership_;
    uint64_t controlled_source_ = 0;
    bool owns_song_ = false;
    core::OwnerToken controller_;
    uint64_t last_timing_audio_source_gen_ = 0;
    uint64_t last_timing_audio_write_version_ = 0;
    bool timing_wrote_audio_rate_ = false;

    uint64_t next_lease_id_ = 1;
    uint64_t active_lease_id_ = 0;
    uint64_t next_plan_id_ = 1;
    uint64_t active_plan_id_ = 0;
    // A later apply-only plan can become active before the restart gets its first clock sample.
    uint64_t pending_restart_plan_id_ = 0;
    bool held_failure_ = false;
    uint64_t held_failure_scene_gen_ = 0;
    uint64_t held_failure_run_id_ = 0;
    std::string held_failure_reason_;
    PlaybackFaultHook fault_hook_;
    static constexpr size_t kRetainedPlanRecords = 64u;
    std::unordered_map<uint64_t, PlanRecord> plan_records_;
    std::deque<uint64_t> plan_records_order_;
};

} // namespace ark::runtime
