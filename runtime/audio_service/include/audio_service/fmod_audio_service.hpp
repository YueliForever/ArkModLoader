#pragma once

#include "ark/core/owned_callback.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "audio_service/audio_port.hpp"
#include "game/views/memory_view.hpp"
#include "host/main_thread_dispatcher.hpp"

namespace ark::core {
class VirtualFileSystem;
}

namespace ark::runtime {

class ISandboxIsolationPort;

class FmodAudioService;

/* Platform adapter contract passed via `RuntimeContext::platform_adapters`. */
using AudioLibraryBinder = std::function<bool(FmodAudioService&)>;
inline constexpr std::string_view kAudioLibraryBinderKey = "audio_libraries";

/**
 * Exported audio provider methods resolved by the active binding profile.
 */
struct AudioProviderApiTable {
    void (*load_bgm)(void* self, const char* path, int channel) = nullptr;
    void (*play_bgm)(void* self, bool loop, int start_ms, int channel) = nullptr;
    void (*unload_bgm)(void* self, int channel) = nullptr;
    void (*set_bgm_paused)(void* self, bool paused, int channel) = nullptr;
    void (*set_bgm_volume)(void* self, float volume, int channel) = nullptr;
    int  (*get_bgm_position)(void* self, int channel) = nullptr;
    void (*set_bgm_position)(void* self, int pos_ms, int channel) = nullptr;
    void (*play_sfx)(void* self, const char* path, bool loop, bool async_flag, float vol, int a5, int a6) = nullptr;
    void (*stop_sfx)(void* self, const char* path) = nullptr;
    void (*preload_sfx)(void* self, const char* path) = nullptr;
    void (*unload_sfx)(void* self, const char* path) = nullptr;
    void (*set_sfx_volume)(void* self, const char* path, float vol) = nullptr;
    void* (*preload_sfx_internal)(void* self, const char* path) = nullptr;
    void (*schedule_sfx)(void* self, const void* events) = nullptr;

    [[nodiscard]] bool bgm_ready() const noexcept {
        return load_bgm && play_bgm && unload_bgm && set_bgm_paused && set_bgm_volume &&
               get_bgm_position && set_bgm_position;
    }
    [[nodiscard]] bool sfx_ready() const noexcept {
        return play_sfx && stop_sfx && preload_sfx;
    }
};

/**
 * Plain C FMOD API function table resolved strictly by exported symbol name
 * (zero hardcoded addresses).
 *
 * Uses C API (FMOD_Channel_* / FMOD_ChannelGroup_* / FMOD_Sound_*) rather than C++
 * member wrappers to avoid ABI mangling & INVALID_HANDLE issues observed on device.
 */
struct FmodApiTable {
    static constexpr uint32_t kTimeUnitMs = 1u;

    int (*channel_set_frequency)(void* channel, float hz) = nullptr;
    int (*channel_get_frequency)(void* channel, float* hz) = nullptr;
    int (*channel_set_position)(void* channel, uint32_t pos, uint32_t time_unit) = nullptr;
    int (*channel_get_position)(void* channel, uint32_t* pos, uint32_t time_unit) = nullptr;
    int (*channel_set_paused)(void* channel, int paused) = nullptr;
    int (*channel_get_paused)(void* channel, int* paused) = nullptr;
    int (*channel_is_playing)(void* channel, int* playing) = nullptr;
    int (*channel_get_current_sound)(void* channel, void** sound) = nullptr;
    int (*sound_get_length)(void* sound, uint32_t* length, uint32_t time_unit) = nullptr;
    int (*sound_get_name)(void* sound, char* name, int capacity) = nullptr;
    int (*sound_get_defaults)(void* sound, float* frequency, int* priority) = nullptr;
    int (*group_get_num_channels)(void* group, int* count) = nullptr;
    int (*group_get_channel)(void* group, int index, void** channel) = nullptr;
    /* Optional pitch-preservation DSP exports (FMOD C API) */
    int (*channel_get_system_object)(void* channel, void** system) = nullptr;
    int (*system_create_dsp_by_type)(void* system, int type, void** dsp) = nullptr;
    int (*dsp_set_parameter_float)(void* dsp, int index, float value) = nullptr;
    int (*dsp_set_parameter_int)(void* dsp, int index, int value) = nullptr;
    int (*dsp_get_parameter_data)(void* dsp, int index, void** data, uint32_t* length,
                                  char* valuestr, int valuestrlen) = nullptr;
    int (*channel_add_dsp)(void* channel, int index, void* dsp) = nullptr;
    int (*channel_remove_dsp)(void* channel, void* dsp) = nullptr;
    int (*group_get_system_object)(void* group, void** system) = nullptr;
    int (*group_add_dsp)(void* group, int index, void* dsp) = nullptr;
    int (*group_remove_dsp)(void* group, void* dsp) = nullptr;
    int (*dsp_release)(void* dsp) = nullptr;
    /* Optional offline PCM decoding exports for waveform extraction */
    int (*system_create_sound)(void* system, const char* name_or_data, uint32_t mode,
                               void* exinfo, void** sound) = nullptr;
    int (*sound_get_format)(void* sound, int* type, int* format, int* channels, int* bits) = nullptr;
    int (*sound_read_data)(void* sound, void* buffer, uint32_t length, uint32_t* read) = nullptr;
    int (*sound_release)(void* sound) = nullptr;
    int (*system_get_software_format)(void*, int*, int*, int*) = nullptr;
    int (*channel_get_dsp_clock)(void*, uint64_t*, uint64_t*) = nullptr;
    int (*channel_get_delay)(void*, uint64_t*, uint64_t*, int*) = nullptr;
    int (*channel_set_delay)(void*, uint64_t, uint64_t, int) = nullptr;
    int (*channel_stop)(void*) = nullptr;
    /* Optional FMOD System::mixerResume exports for Android AudioFlinger transient-death recovery */
    int (*system_mixer_resume)(void* system) = nullptr;
    int (*system_mixer_resume_c)(void* system) = nullptr;

    // The statically linked C++ API uses bool, unlike the C API's FMOD_BOOL (int).
    int (*channel_control_set_paused)(void*, bool) = nullptr;
    int (*channel_control_get_paused)(void*, bool*) = nullptr;
    int (*channel_control_is_playing)(void*, bool*) = nullptr;
    int (*channel_control_get_delay)(void*, uint64_t*, uint64_t*, bool*) = nullptr;
    int (*channel_control_set_delay)(void*, uint64_t, uint64_t, bool) = nullptr;

    [[nodiscard]] bool basic_ready() const noexcept {
        return channel_set_frequency && channel_get_frequency &&
               channel_set_position && channel_get_position &&
               ((channel_set_paused && channel_get_paused) || channel_control_set_paused);
    }
};

struct WaveformRequest {
    std::string resolved_path;
    std::string cache_key_hint;
    std::string song_id;
    std::string asset_revision;
    int32_t bins = 256;
    bool rms_mode = false;
    int32_t start_ms = 0;
    int32_t end_ms = -1; /* -1 = full track */
};

struct WaveformResult {
    bool ok = false;
    int32_t duration_ms = 0;
    int32_t sample_rate = 0;
    int32_t channels = 0;
    std::vector<float> bins;
    std::string error;
    bool cache_hit = false;
};

/**
 * Cross-platform FMOD BGM & AudioProvider controller (rate, seek, A-B loop sync, preview/BGM/SFX).
 *
 * Automatically unwraps the provider's FMOD_CHANNELGROUP*
 * to its underlying FMOD_CHANNEL* via FMOD_ChannelGroup_GetChannel, and resolves the live
 * AudioProvider* singleton via GameManager (+0x10 AudioManager -> +0x2C0 AudioProvider).
 */
class FmodAudioService : public IAudioPort, public std::enable_shared_from_this<FmodAudioService> {
public:
    using SymbolLookupFn = std::function<void*(const char* symbol_name)>;
    using WaveformCallback = std::function<void(uint64_t req_id, const WaveformResult& result)>;

    explicit FmodAudioService(core::ILogger* logger = nullptr,
                              MainThreadDispatcher* main_thread = nullptr,
                              const core::VirtualFileSystem* vfs = nullptr);
    ~FmodAudioService() override;

    void bind_main_thread(MainThreadDispatcher* main_thread);
    void drain_on_main_thread();

    /* Phase 2D-1: Transient AudioFlinger/output-init recovery on FMOD::System::mixerResume */
    [[nodiscard]] static bool is_transient_mixer_resume_error(int fmod_result) noexcept;
    int handle_mixer_resume_call(void* fmod_system, int (*orig_fn)(void*));
    void tick_mixer_resume_retry();
    [[nodiscard]] uint32_t mixer_resume_swallowed_count() const noexcept {
        return mixer_resume_swallowed_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool mixer_resume_hook_installed() const noexcept {
        return mixer_resume_hook_ != 0 || mixer_resume_c_hook_ != 0;
    }

    bool resolve_from_loader(const SymbolLookupFn& lookup);
    bool bind_game_image(const core::IBinaryImage& image);
    bool install_provider_hooks(core::NativeHookRegistry& registry);
    bool install_essential_vfs_redirect_hooks(core::NativeHookRegistry& registry) override;
    void uninstall_provider_hooks();
    [[nodiscard]] bool provider_hooks_installed() const noexcept {
        return load_bgm_hook_ != 0 || play_bgm_hook_ != 0 || unload_bgm_hook_ != 0 ||
               set_bgm_paused_hook_ != 0 || set_bgm_volume_hook_ != 0 ||
               preload_sfx_internal_hook_ != 0;
    }
    [[nodiscard]] bool sfx_hook_installed() const noexcept { return preload_sfx_internal_hook_ != 0; }
    [[nodiscard]] bool scheduled_sfx_hook_installed() const noexcept { return schedule_sfx_hook_ != 0; }

    /* Composable SFX path resolution pipeline for the provider's preload callback.
     * Allows mods to redirect packaged SFX paths (e.g. special ArcTap hitsounds)
     * through VFS mounts, custom song folders, and hot-update bundles without altering FMOD cache keys. */
    using SfxPathResolverFn = IAudioPort::SfxPathResolverFn;
    uint64_t add_sfx_path_resolver(std::string_view owner_mod_id,
                                   SfxPathResolverFn resolver,
                                   int32_t priority = 0) override;
    bool remove_sfx_path_resolver(uint64_t resolver_id) override;
    size_t unregister_mod(std::string_view owner_mod_id) override;
    [[nodiscard]] std::string resolve_sfx_path(std::string_view raw_path) const;
    void bind_api_table(const FmodApiTable& table);
    void bind_provider_table(const AudioProviderApiTable& table, bool gameplay_bgm_layout_verified = false);
    void set_provider_override(void* audio_provider_ptr) noexcept;

    [[nodiscard]] bool ready() const noexcept override { return api_.basic_ready(); }
    [[nodiscard]] bool provider_ready() const noexcept override {
        return provider_api_.bgm_ready() || provider_api_.sfx_ready() ||
               (gameplay_bgm_layout_verified_ && provider_api_.get_bgm_position &&
                provider_api_.set_bgm_position && provider_api_.set_bgm_paused);
    }
    [[nodiscard]] bool is_song_audio_active() const noexcept { return song_audio_active_.load(std::memory_order_acquire); }
    [[nodiscard]] static bool is_song_audio_path(std::string_view path) noexcept;

    /* Resolves live AudioProvider* via override, hooked provider capture, or GameManager -> AudioManager using the active profile. */
    [[nodiscard]] void* resolve_audio_provider() const noexcept;
    [[nodiscard]] void* resolve_active_channel_group() const noexcept;

    static constexpr float kMinPlaybackRate = 0.25f;
    static constexpr float kMaxPlaybackRate = 2.50f;

    /**
     * Resets cached base sample frequency & resolved channel handle when loading a new track.
     */
    void forget_song() override;
    uint64_t source_generation() const noexcept override { return source_generation_.load(std::memory_order_acquire); }
    uint64_t rate_write_version() const noexcept override { return rate_version_.load(std::memory_order_acquire); }
    bool interrupted() const noexcept override { return interrupted_.load(std::memory_order_acquire) || has_pending_mixer_resume_.load(std::memory_order_acquire); }
    AudioScope active_scope() const noexcept override { return active_scope_.load(std::memory_order_acquire); }
    AudioStatusSnapshot audio_status() const override;
    [[nodiscard]] std::string bgm_control_owner() const override;
    [[nodiscard]] std::string song_control_owner() const override;
    void set_interrupted(bool value);
    void set_pitch_preserve(bool enabled) noexcept override;
    bool set_pitch_preserve_and_sync(bool enabled);
    [[nodiscard]] bool is_pitch_preserve() const noexcept override { return pitch_preserve(); }
    [[nodiscard]] bool pitch_preserve() const noexcept { return pitch_preserve_.load(std::memory_order_acquire); }
    [[nodiscard]] static int compute_pitch_dsp_stages(float rate,
                                                      float& out_stage1,
                                                      float& out_stage2) noexcept;
    void set_desired_song_rate(float rate) override;
    bool apply_song_rate_and_pitch(float rate, bool pitch_preserve, bool allow_degrade,
                                   bool sync_now, AudioRateStatus* out_status = nullptr) override;
    bool restore_song_rate_if_matching(const core::OwnerToken& expected_owner,
                                       uint64_t expected_source_gen,
                                       uint64_t expected_write_version,
                                       float prior_rate,
                                       bool prior_pitch_preserve,
                                       bool sync_channel) override;
    [[nodiscard]] float effective_song_rate() const noexcept override {
        const float applied = applied_rate_.load(std::memory_order_acquire);
        return applied > 0.0f ? applied : desired_song_rate_.load(std::memory_order_acquire);
    }
    [[nodiscard]] AudioRateStatus rate_status() const override;
    bool sync_active_song_rate();
    void on_load_bgm_post(void* provider, const char* path, int slot);
    void bind_isolation(ISandboxIsolationPort* isolation) noexcept { isolation_ = isolation; }
    void set_sandbox_mode(ArkSandboxMode mode) noexcept { sandbox_mode_.store(mode, std::memory_order_release); }
    [[nodiscard]] ArkSandboxMode sandbox_mode() const noexcept {
        return static_cast<ArkSandboxMode>(sandbox_mode_.load(std::memory_order_acquire));
    }
    [[nodiscard]] bool bgm_override_active() const noexcept {
        return bgm_override_rate_.load(std::memory_order_acquire) > 0.0f;
    }
    void on_play_bgm_post(void* provider, bool loop, int start_ms, int slot);

    /* Main-thread out-of-lock audio state change subscriptions (F04) */
    uint64_t subscribe_audio_state(std::string_view owner_mod_id, AudioStateCallbackFn cb) override;
    bool unsubscribe_audio_state(uint64_t handle) override;

    /* Background PCM waveform envelope extraction with bounded LRU cache & cancel/status (WAV native + FMOD decode) */
    static constexpr size_t kWaveformMaxCacheBytes = 2u * 1024u * 1024u;
    static constexpr size_t kWaveformMaxInFlight = 16u;
    static constexpr size_t kWaveformRetainedStatuses = 128u;
    static constexpr size_t kMaxPreloadedSfxGlobal = 256u;
    using HostPathResolverFn = std::function<std::optional<std::string>(std::string_view)>;
    [[nodiscard]] static std::string resolve_waveform_source_path(std::string_view song_id,
                                                                  int32_t difficulty,
                                                                  std::string_view explicit_path,
                                                                  const std::optional<std::string>& custom_audio_override,
                                                                  const HostPathResolverFn& vfs_resolver);
    uint64_t extract_waveform(std::string owner_mod_id, WaveformRequest req, WaveformCallback cb,
                              std::chrono::milliseconds timeout = std::chrono::seconds(30));
    bool cancel_waveform(uint64_t request_id) override;
    [[nodiscard]] std::optional<AudioWaveformStatus> waveform_status(uint64_t request_id) const override;
    [[nodiscard]] size_t waveform_cache_size() const;
    [[nodiscard]] size_t waveform_cache_bytes() const;
    size_t invalidate_song_caches(const std::vector<std::string>& song_ids,
                                  uint64_t catalog_revision = 0,
                                  const std::map<std::string, std::string>& song_asset_revisions = {});

    /* Pre-rendered BGM source override hook slot (for high-quality offline time-stretch extensions) */
    bool set_bgm_source_override(std::string_view owner_mod_id,
                                 std::string_view song_id,
                                 int32_t difficulty,
                                 float rate,
                                 std::string_view host_audio_path,
                                 std::string_view asset_revision = {});
    bool register_bgm_source_override(std::string_view owner_mod_id, std::string_view song_id,
                                      int32_t difficulty, float rate, std::string_view host_audio_path,
                                      std::string_view asset_revision = {});
    bool clear_bgm_source_override(std::string_view owner_mod_id,
                                   std::string_view song_id,
                                   int32_t difficulty);
    [[nodiscard]] std::optional<std::string> find_bgm_source_override(std::string_view song_id,
                                                                      int32_t difficulty,
                                                                      float rate, float* matched_rate = nullptr) const;
    [[nodiscard]] std::string resolve_bgm_override_for_path(std::string_view raw_path,
                                                           float* matched_rate = nullptr) const;

    /**
     * Unwraps a ChannelGroup handle (or returns raw Channel unchanged) with stale-handle recovery.
     */
    [[nodiscard]] void* resolve_channel(void* channel_or_group);

    /* Low-level FMOD channel operations */
    bool set_rate(void* channel_or_group, float rate);
    bool seek_ms(void* channel_or_group, int32_t ms);
    [[nodiscard]] int32_t position_ms(void* channel_or_group);
    [[nodiscard]] int32_t song_length_ms(void* channel_or_group);
    bool set_paused(void* channel_or_group, bool paused);
    [[nodiscard]] bool is_playing(void* channel_or_group);

    /* High-level audio provider BGM / SFX operations ( ark.audio.*) */
    bool load_bgm(std::string_view path, int channel = 0) override;
    bool play_bgm(bool loop = true, int start_ms = 0, int channel = 0) override;
    bool unload_bgm(int channel = 0) override;
    bool set_bgm_paused(bool paused, int channel = 0) override;
    bool set_bgm_volume(float volume, int channel = 0) override;
    [[nodiscard]] int32_t get_bgm_position(int channel = 0) override;
    bool set_bgm_position(int32_t pos_ms, int channel = 0) override;
    bool seek_gameplay_bgm(int32_t pos_ms) override;
    void clear_gameplay_hit_sfx_history() override;
    bool song_busy(const core::OwnerToken& owner) const override;
    bool reserve_song(const core::OwnerToken& owner) override;
    void release_song(const core::OwnerToken& owner) override;
    bool acquire_bgm_control(std::string_view owner_mod_id) override;
    bool release_bgm_control(std::string_view owner_mod_id) override;
    void release_all_bgm_control() override;
    void clear_sdk_bgm_ownership() noexcept {
        sdk_owned_bgm_slots_.store(0, std::memory_order_release);
    }
    void set_native_bgm_suppressed(bool suppressed) override;
    bool stop_all_bgm() override;
    [[nodiscard]] bool is_native_bgm_blocked() const noexcept {
        return bgm_control_active_.load(std::memory_order_acquire) ||
               native_bgm_suppressed_.load(std::memory_order_acquire);
    }
    bool play_sfx_file(std::string_view path, bool loop = false, float volume = 1.0f) override;
    bool stop_sfx_file(std::string_view path) override;
    bool preload_sfx_file(std::string_view path) override;
    bool unload_sfx_file(std::string_view path) override;
    bool set_sfx_volume(std::string_view path, float volume);
    bool set_active_bgm_rate(float rate);
    [[nodiscard]] int32_t active_bgm_length_ms() override;
    [[nodiscard]] int32_t loaded_song_length_ms(std::string_view song_id);

    /* On-demand FMOD_DSP_TYPE_FFT real-time spectrum & sub-ms DSP clock (ArkAudioAPI v1.1) */
    static constexpr size_t kFftSpectrumBins = 512u;
    bool acquire_bgm_fft(std::string_view owner_mod_id, uint64_t* out_lease_id);
    bool release_bgm_fft(std::string_view owner_mod_id, uint64_t lease_id);
    bool sample_bgm_fft_band(int32_t band_min, int32_t band_max, float* out_amp) noexcept;
    bool get_bgm_dsp_time_ms(double* out_time_ms) noexcept;
    void advance_fft_frame() noexcept;

    /* Deterministic host test injection & leak-verification hooks */
    void set_test_fft_spectrum(const float* bins, size_t count);
    void clear_test_fft_spectrum();
    void set_test_dsp_clock_ms(std::optional<double> time_ms) noexcept;
    [[nodiscard]] size_t fft_active_lease_count() const noexcept {
        return fft_lease_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint64_t fft_dsp_attach_count() const noexcept {
        return fft_dsp_attach_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint64_t fft_dsp_detach_count() const noexcept {
        return fft_dsp_detach_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] int64_t fft_dsp_live_count() const noexcept {
        return fft_dsp_live_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint64_t fft_fmod_pull_count() const noexcept {
        return fft_fmod_pull_count_.load(std::memory_order_acquire);
    }

private:
    [[nodiscard]] std::string resolve_vfs_audio_path(std::string_view path) const;

    struct DetourSlots;
    core::ResourceDomain ownership_;
    struct PendingWaveformJob {
        AsyncRequest request;
        WaveformRequest req;
        std::string file_fingerprint;
        // FMOD System is borrowed until the service joins its worker. No
        // live game provider or playback channel crosses the queue.
        void* system = nullptr;
        FmodApiTable api{};
    };
    struct WaveformRecord {
        AsyncRequest request;
        core::OwnerToken owner;
        std::string owner_mod_id;
        AudioWaveformStatus status;
    };
    struct AudioStateSubscriber {
        uint64_t id = 0;
        std::string owner_mod_id;
        core::OwnerToken owner;
        std::shared_ptr<std::atomic<bool>> alive;
        AudioStateCallbackFn cb;
    };
    struct StateEventSignature {
        AudioStateEventKind kind = AudioStateEventKind::None;
        uint64_t source_generation = 0;
        AudioScope scope = AudioScope::Unknown;
        int32_t applied_millis = 0;
        bool interrupted = false;
        bool fallback_active = false;
        bool channel_resolved = false;
        std::string diagnostic_code;
        bool operator==(const StateEventSignature&) const = default;
    };
    struct BgmSourceOverride {
        std::string owner_mod_id;
        std::string song_id;
        int32_t difficulty = -1;
        int32_t rate_millis = 1000;
        std::string host_audio_path;
        std::string asset_revision;
        core::OwnerToken owner = core::current_owner();
    };
    struct WaveformCacheEntry {
        std::string key;
        std::string song_id;
        std::string asset_revision;
        WaveformResult result;
        core::OwnerToken owner;
        size_t reserved_bytes = 0;
    };

    [[nodiscard]] float source_rate(int slot = 0) const noexcept;
    bool apply_channel_rate(void* channel_or_group, float rate, float rendered_rate);
    void invalidate_channel();
    void emit_state_event(AudioStateEventKind kind);
    void dispatch_state_event_now(const AudioStateEvent& ev);
    void clear_audio_state_subscribers();
    void record_scheduled_sfx(void* provider, size_t first, const std::vector<int32_t>& times);
    [[nodiscard]] bool has_scheduled_sfx(void* provider, void* channel) const;
    void retime_scheduled_sfx(void* provider, void* channel, int32_t position_ms, bool seek);
    void clear_scheduled_sfx();
    bool bind_static_bgm(const core::IBinaryImage& image);
    [[nodiscard]] void* resolve_bgm_provider(int channel) const noexcept;
    bool stop_bgm_slot_channels(void* provider, int slot) const noexcept;
    bool stop_all_bgm_channels(void* provider, int keep_slot = -1) const noexcept;
    void ensure_symbols_resolved();
    bool apply_pitch_dsp_if_enabled(void* channel, float rate);
    void detach_pitch_dsp_slot(void* channel, std::atomic<void*>& slot) noexcept;
    void ensure_fft_dsp_attached_locked() noexcept;
    void detach_fft_dsp_locked() noexcept;
    void detach_fft_dsp() noexcept;
    bool refresh_fft_spectrum_locked() noexcept;
    void reset_dsp_clock_anchor() noexcept;
    void ensure_waveform_worker_locked();
    void waveform_worker_loop();
    MainThreadDispatcher* active_dispatcher() noexcept;
    [[nodiscard]] static std::string compute_waveform_file_fingerprint(const std::string& resolved_path);
    [[nodiscard]] static std::string build_waveform_cache_key(const WaveformRequest& req,
                                                              const std::string& file_fingerprint);
    [[nodiscard]] std::optional<WaveformResult> lookup_waveform_cache(const std::string& key);
    void store_waveform_cache(const std::string& key,
                              const WaveformResult& res,
                              std::string_view song_id = {},
                              std::string_view asset_revision = {},
                              core::OwnerToken owner = {});
    void release_waveform_entry_budget_locked(WaveformCacheEntry& entry) noexcept;
    void record_waveform_state_locked(uint64_t id, AudioWaveformState state,
                                      const WaveformResult* res = nullptr,
                                      std::string_view error = {});
    [[nodiscard]] void* waveform_system() const;
    WaveformResult decode_waveform_sync(const PendingWaveformJob& job);
    static bool decode_waveform_via_fmod(const PendingWaveformJob& job, WaveformResult& out);

    core::ILogger* logger_ = nullptr;
    const core::VirtualFileSystem* vfs_ = nullptr;
    std::unique_ptr<MainThreadDispatcher> owned_dispatcher_;
    std::atomic<MainThreadDispatcher*> dispatcher_{nullptr};
    std::string dispatcher_owner_;
    core::NativeHookRegistry* registry_ = nullptr;
    uint64_t load_bgm_hook_ = 0;
    uint64_t play_bgm_hook_ = 0;
    uint64_t unload_bgm_hook_ = 0;
    uint64_t set_bgm_paused_hook_ = 0;
    uint64_t set_bgm_volume_hook_ = 0;
    uint64_t preload_sfx_internal_hook_ = 0;
    uint64_t schedule_sfx_hook_ = 0;
    uint64_t mixer_resume_hook_ = 0;
    uint64_t mixer_resume_c_hook_ = 0;
    mutable std::mutex mixer_resume_mutex_;
    void* pending_mixer_resume_system_ = nullptr;
    int (*pending_mixer_resume_fn_)(void*) = nullptr;
    int32_t pending_mixer_resume_retries_ = 0;
    int64_t next_mixer_resume_retry_ms_ = 0;
    std::atomic<bool> has_pending_mixer_resume_{false};
    std::atomic<uint32_t> mixer_resume_swallowed_count_{0};
    std::unique_ptr<DetourSlots> slots_;
    FmodApiTable api_{};
    AudioProviderApiTable provider_api_{};
    bool gameplay_bgm_layout_verified_ = false;
    bool baseline_provider_layout_ = false;
    bool static_bgm_ = false;
    bindings::BindingsHolder bindings_{};
    const core::IBinaryImage* image_ = nullptr;
    std::atomic<uintptr_t> image_base_{0};
    std::atomic<void*> provider_override_{nullptr};
    std::atomic<void*> live_provider_{nullptr};
    std::atomic<bool> song_audio_active_{false};
    std::atomic<AudioScope> active_scope_{AudioScope::Unknown};
    std::atomic<int32_t> active_bgm_channel_{0};
    std::atomic<bool> last_bgm_playing_{false};
    std::atomic<bool> last_bgm_paused_{false};
    std::atomic<float> desired_song_rate_{1.0f};
    std::atomic<float> requested_rate_{1.0f};
    std::atomic<bool> pitch_preserve_{false};
    std::atomic<int32_t> last_pitch_dsp_stages_{0};
    std::atomic<bool> rate_fallback_active_{false};
    mutable std::mutex rate_diag_mutex_;
    std::string last_rate_diag_code_;
    std::atomic<int> sandbox_mode_{ARK_SANDBOX_STANDARD};
    // Zero means no replacement. A 1x replacement is still an active override.
    ISandboxIsolationPort* isolation_ = nullptr;
    std::atomic<float> bgm_override_rate_{0.0f};

    std::atomic<void*> cached_group_{nullptr};
    std::atomic<void*> cached_channel_{nullptr};
    std::atomic<float> base_frequency_{0.0f};
    std::atomic<uint64_t> source_generation_{1};
    std::atomic_bool interrupted_{false};
    uint64_t measured_generation_ = 0;
    std::optional<float> measured_rate_;
    std::atomic<float> applied_rate_{-1.0f};
    std::atomic<void*> pitch_dsp_channel_{nullptr};
    std::atomic<void*> pitch_dsp_{nullptr};
    std::atomic<void*> pitch_dsp_stage2_{nullptr};
    std::atomic<int> diag_rate_logs_{0};
    std::atomic<int> diag_load_logs_{0};
    mutable std::atomic<int> diag_sfx_rewrite_logs_{0};

    struct SfxResolverEntry {
        uint64_t id = 0;
        std::string owner_mod_id;
        int32_t priority = 0;
        SfxPathResolverFn fn;
        core::OwnerToken owner = core::current_owner();
    };
    mutable std::mutex sfx_resolver_mutex_;
    std::atomic<bool> has_sfx_resolvers_{false};
    [[nodiscard]] bool may_control_bgm() const;
    mutable std::mutex bgm_control_mutex_;
    core::OwnerToken bgm_controller_;
    core::OwnerToken song_controller_;
    uint64_t song_generation_ = 0;
    float original_rate_ = 1.0f;
    std::atomic<uint64_t> rate_version_{0};
    uint64_t song_write_ = 0;
    std::string bgm_control_owner_;
    std::atomic<bool> bgm_control_active_{false};
    std::atomic<bool> native_bgm_suppressed_{false};
    std::atomic<uint32_t> sdk_owned_bgm_slots_{0};
    std::atomic<int64_t> suppressed_stale_unload0_ms_{0};
    std::atomic<int> diag_stale_unload_logs_{0};
    std::vector<SfxResolverEntry> sfx_resolvers_;
    std::vector<BgmSourceOverride> bgm_overrides_;
    struct ScheduledSfx {
        size_t voice_index = 0;
        void* channel = nullptr;
        void* sound = nullptr;
        int32_t time_ms = 0;
    };
    mutable std::mutex scheduled_sfx_mutex_;
    void* scheduled_sfx_provider_ = nullptr;
    void* scheduled_sfx_bgm_ = nullptr;
    std::vector<ScheduledSfx> scheduled_sfx_;
    std::unordered_set<std::string> preloaded_sfx_;
    std::unordered_map<std::string, core::OwnerToken> preloaded_sfx_owners_;
    uint64_t next_sfx_resolver_id_ = 1;

    mutable std::mutex state_sub_mutex_;
    std::shared_ptr<std::atomic<bool>> service_alive_ = std::make_shared<std::atomic<bool>>(true);
    uint64_t next_state_sub_id_ = 1;
    uint64_t state_event_seq_ = 0;
    std::optional<StateEventSignature> last_state_sig_;
    std::vector<AudioStateSubscriber> state_subs_;

    mutable std::mutex waveform_mutex_;
    std::condition_variable waveform_cv_;
    bool waveform_stop_ = false;
    std::thread waveform_worker_;
    std::deque<PendingWaveformJob> waveform_queue_;
    size_t waveform_in_flight_ = 0;
    size_t waveform_cache_bytes_ = 0;
    size_t waveform_cache_peak_bytes_ = 0;
    std::list<WaveformCacheEntry> waveform_lru_;
    std::unordered_map<std::string, std::list<WaveformCacheEntry>::iterator> waveform_cache_idx_;
    std::unordered_map<uint64_t, WaveformRecord> waveform_records_;
    std::deque<uint64_t> waveform_records_order_;

    struct FftLease {
        uint64_t id = 0;
        std::string owner_mod_id;
        core::OwnerToken owner;
    };
    mutable std::mutex fft_mutex_;
    std::vector<FftLease> fft_leases_;
    uint64_t next_fft_lease_id_ = 1;
    std::atomic<size_t> fft_lease_count_{0};
    void* fft_dsp_ = nullptr;
    void* fft_dsp_target_ = nullptr;
    bool fft_dsp_on_group_ = false;
    std::array<float, kFftSpectrumBins> fft_spectrum_{};
    std::atomic<uint64_t> fft_frame_epoch_{1};
    uint64_t fft_cached_epoch_ = 0;
    uint64_t fft_cached_source_gen_ = 0;
    bool fft_cache_valid_ = false;
    bool test_fft_override_active_ = false;
    std::array<float, kFftSpectrumBins> test_fft_spectrum_{};
    std::atomic<uint64_t> fft_dsp_attach_count_{0};
    std::atomic<uint64_t> fft_dsp_detach_count_{0};
    std::atomic<int64_t> fft_dsp_live_count_{0};
    std::atomic<uint64_t> fft_fmod_pull_count_{0};

    mutable std::mutex dsp_clock_mutex_;
    bool dsp_anchor_valid_ = false;
    void* dsp_anchor_channel_ = nullptr;
    uint64_t dsp_anchor_source_gen_ = 0;
    uint64_t dsp_anchor_clock_ = 0;
    double dsp_anchor_stream_ms_ = 0.0;
    int dsp_anchor_output_rate_ = 0;
    float dsp_anchor_rate_ = 1.0f;
    std::optional<double> test_dsp_clock_ms_;
};

} // namespace ark::runtime
