#pragma once

#include "ark/core/activation.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace ark::core {
class NativeHookRegistry;
}

namespace ark::runtime {

enum class AudioScope : uint8_t {
    Unknown = 0,
    MenuBgm = 1,
    GameplaySong = 2,
    Preview = 3,
    UiSfx = 4,
};

enum class AudioStateEventKind : uint8_t {
    None = 0,
    SourceChanged = 1,
    ChannelRebuilt = 2,
    Interrupted = 3,
    Recovered = 4,
    RateChanged = 5,
    Degraded = 6,
    ControlChanged = 7,
};

struct AudioStateEvent {
    AudioStateEventKind kind = AudioStateEventKind::None;
    uint64_t sequence = 0;
    uint64_t source_generation = 0;
    int64_t monotonic_ms = 0;
    AudioScope scope = AudioScope::Unknown;
    float applied_rate = 0.0f;
    std::optional<float> measured_rate;
    bool interrupted = false;
    bool fallback_active = false;
    bool channel_resolved = false;
    std::string diagnostic_code;
};

struct AudioStatusSnapshot {
    AudioScope scope = AudioScope::Unknown;
    uint64_t source_generation = 0;
    int64_t monotonic_ms = 0;
    int32_t position_ms = 0;
    int32_t length_ms = 0;
    int32_t active_bgm_channel = 0;
    uint32_t mixer_resume_swallowed = 0;
    bool backend_ready = false;
    bool provider_ready = false;
    bool channel_resolved = false;
    bool interrupted = false;
    bool playing = false;
    bool paused = false;
    bool bgm_control_busy = false;
    bool bgm_control_owned = false;
    bool song_control_busy = false;
    bool song_control_owned = false;
};

enum class AudioWaveformState : uint8_t {
    Unknown = 0,
    Queued = 1,
    Decoding = 2,
    Succeeded = 3,
    Failed = 4,
    Cancelled = 5,
    TimedOut = 6,
};

struct AudioWaveformStatus {
    uint64_t request_id = 0;
    AudioWaveformState state = AudioWaveformState::Unknown;
    int32_t duration_ms = 0;
    bool ok = false;
    bool cache_hit = false;
    bool terminal = false;
    std::string error;
};

struct AudioRateStatus {
    float requested_rate = 1.0f;
    float applied_rate = 0.0f;
    bool has_applied_rate = false;
    int32_t pitch_dsp_stages = 0;
    bool pitch_preserve = false;
    bool fallback_active = false;
    std::string diagnostic_code;
    float source_rate = 1.0f;
    bool source_override = false;
    uint64_t source_generation = 0;
    uint64_t write_version = 0;
    bool channel_resolved = false;
    bool interrupted = false;
    std::optional<float> measured_rate;
};

/**
 * Narrow Pure-Virtual Service Port for Audio BGM/SFX & Playback Rate Control (`audio`).
 */
class IAudioPort {
public:
    static constexpr std::string_view kPortName = "IAudioPort";

    using SfxPathResolverFn = std::function<std::optional<std::string>(std::string_view raw_path)>;
    using AudioStateCallbackFn = std::function<void(const AudioStateEvent& event)>;

    virtual ~IAudioPort() = default;

    [[nodiscard]] virtual bool ready() const noexcept = 0;
    [[nodiscard]] virtual bool provider_ready() const noexcept = 0;

    [[nodiscard]] virtual uint64_t source_generation() const noexcept { return 0; }
    [[nodiscard]] virtual uint64_t rate_write_version() const noexcept { return 0; }
    [[nodiscard]] virtual bool interrupted() const noexcept { return false; }
    [[nodiscard]] virtual AudioScope active_scope() const noexcept { return AudioScope::Unknown; }
    [[nodiscard]] virtual AudioStatusSnapshot audio_status() const { return {}; }
    [[nodiscard]] virtual std::string bgm_control_owner() const { return {}; }
    [[nodiscard]] virtual std::string song_control_owner() const { return {}; }
    virtual void forget_song() = 0;
    virtual void set_pitch_preserve(bool enabled) noexcept = 0;
    [[nodiscard]] virtual bool is_pitch_preserve() const noexcept { return false; }
    virtual void set_desired_song_rate(float rate) = 0;
    virtual bool apply_song_rate_and_pitch(float rate, bool pitch_preserve, bool allow_degrade,
                                           bool sync_now, AudioRateStatus* out_status = nullptr) {
        set_pitch_preserve(pitch_preserve);
        set_desired_song_rate(rate);
        if (out_status) *out_status = rate_status();
        (void)allow_degrade;
        (void)sync_now;
        return true;
    }
    virtual bool restore_song_rate_if_matching(const core::OwnerToken& /*expected_owner*/,
                                               uint64_t /*expected_source_gen*/,
                                               uint64_t /*expected_write_version*/,
                                               float /*prior_rate*/,
                                               bool /*prior_pitch_preserve*/,
                                               bool /*sync_channel*/) {
        return false;
    }
    [[nodiscard]] virtual float effective_song_rate() const noexcept { return 1.0f; }
    [[nodiscard]] virtual AudioRateStatus rate_status() const { return {}; }
    [[nodiscard]] virtual int32_t active_bgm_length_ms() { return 0; }

    virtual uint64_t subscribe_audio_state(std::string_view /*owner_mod_id*/,
                                           AudioStateCallbackFn /*cb*/) {
        return 0;
    }
    virtual bool unsubscribe_audio_state(uint64_t /*handle*/) { return false; }
    virtual bool cancel_waveform(uint64_t /*request_id*/) { return false; }
    [[nodiscard]] virtual std::optional<AudioWaveformStatus> waveform_status(uint64_t /*request_id*/) const {
        return std::nullopt;
    }

    virtual bool load_bgm(std::string_view path, int channel = 0) = 0;
    virtual bool play_bgm(bool loop = true, int start_ms = 0, int channel = 0) = 0;
    virtual bool unload_bgm(int channel = 0) = 0;
    virtual bool set_bgm_paused(bool paused, int channel = 0) = 0;
    virtual bool set_bgm_volume(float volume, int channel = 0) = 0;
    [[nodiscard]] virtual int32_t get_bgm_position(int channel = 0) = 0;
    virtual bool set_bgm_position(int32_t pos_ms, int channel = 0) = 0;
    virtual bool seek_gameplay_bgm(int32_t pos_ms) = 0;
    virtual void clear_gameplay_hit_sfx_history() {}

    /* Exclusive mod BGM takeover & native BGM suppression (prevents native menu/songselect/sandbox BGM leaks) */
    // This reservation shares the BGM writer but never stops/suppresses music.
    [[nodiscard]] virtual bool song_busy(const core::OwnerToken&) const { return false; }
    virtual bool reserve_song(const core::OwnerToken&) { return false; }
    virtual void release_song(const core::OwnerToken&) {}
    virtual bool acquire_bgm_control(std::string_view /*owner_mod_id*/) { return false; }
    virtual bool release_bgm_control(std::string_view /*owner_mod_id*/) { return false; }
    virtual void release_all_bgm_control() {}
    virtual void set_native_bgm_suppressed(bool /*suppressed*/) {}
    virtual bool stop_all_bgm() { return false; }

    virtual bool play_sfx_file(std::string_view path, bool loop = false, float volume = 1.0f) = 0;
    virtual bool stop_sfx_file(std::string_view path) = 0;
    virtual bool preload_sfx_file(std::string_view path) = 0;
    virtual bool unload_sfx_file(std::string_view path) { (void)path; return false; }

    virtual uint64_t add_sfx_path_resolver(std::string_view owner_mod_id,
                                           SfxPathResolverFn resolver,
                                           int32_t priority = 0) = 0;
    virtual bool remove_sfx_path_resolver(uint64_t resolver_id) = 0;
    virtual size_t unregister_mod(std::string_view owner_mod_id) = 0;

    virtual bool install_essential_vfs_redirect_hooks(core::NativeHookRegistry&) { return false; }
};

} // namespace ark::runtime
