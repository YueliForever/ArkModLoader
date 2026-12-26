#include "audio_service/fmod_audio_service.hpp"
#include "audio_service/audio_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <string_view>

#include "game/views.hpp"

namespace ark::runtime {

namespace {
using namespace audio_detail;
} // namespace

void FmodAudioService::detach_pitch_dsp_slot(void* channel, std::atomic<void*>& slot) noexcept {
    void* dsp = slot.exchange(nullptr, std::memory_order_acq_rel);
    if (!dsp) return;
    if (api_.dsp_set_parameter_float) {
        (void)api_.dsp_set_parameter_float(dsp, kPitchShiftPitch, 1.0f);
    }
    if (channel && api_.channel_remove_dsp) {
        (void)api_.channel_remove_dsp(channel, dsp);
    }
    if (api_.dsp_release) {
        (void)api_.dsp_release(dsp);
    }
}

void FmodAudioService::set_pitch_preserve(bool enabled) noexcept {
    if (pitch_preserve_.exchange(enabled, std::memory_order_acq_rel) == enabled) return;
    ++rate_version_;
    if (!enabled) {
        void* ch = pitch_dsp_channel_.exchange(nullptr, std::memory_order_acq_rel);
        detach_pitch_dsp_slot(ch, pitch_dsp_stage2_);
        detach_pitch_dsp_slot(ch, pitch_dsp_);
        last_pitch_dsp_stages_.store(0, std::memory_order_release);
    }
    applied_rate_.store(-1.0f, std::memory_order_release);
}

bool FmodAudioService::set_pitch_preserve_and_sync(bool enabled) {
    const bool prev = pitch_preserve_.load(std::memory_order_acquire);
    set_pitch_preserve(enabled);
    const bool has_active_channel =
        cached_channel_.load(std::memory_order_acquire) != nullptr ||
        (ready() && (!provider_hooks_installed() || song_audio_active_.load(std::memory_order_acquire)) &&
         resolve_active_channel_group() != nullptr);
    if (!has_active_channel) {
        return true; // Staged cleanly before any gameplay song channel exists.
    }
    if (!sync_active_song_rate()) {
        return false;
    }
    const auto st = rate_status();
    if (enabled && std::fabs(st.requested_rate - 1.0f) > 0.005f &&
        (st.fallback_active || st.pitch_dsp_stages <= 0)) {
        (void)prev;
        return false;
    }
    return true;
}

float FmodAudioService::source_rate(int slot) const noexcept {
    const float rate = slot == 0 ? bgm_override_rate_.load(std::memory_order_acquire) : 0.0f;
    return rate > 0.0f ? rate : 1.0f;
}

AudioRateStatus FmodAudioService::rate_status() const {
    AudioRateStatus st{};
    st.requested_rate = requested_rate_.load(std::memory_order_acquire);
    const float raw_applied = applied_rate_.load(std::memory_order_acquire);
    st.has_applied_rate = raw_applied > 0.0f;
    st.applied_rate = st.has_applied_rate ? raw_applied : 0.0f;
    const float rendered = bgm_override_rate_.load(std::memory_order_acquire);
    st.source_override = rendered > 0.0f;
    st.source_rate = st.source_override ? rendered : 1.0f;
    st.pitch_dsp_stages = last_pitch_dsp_stages_.load(std::memory_order_acquire);
    st.pitch_preserve = pitch_preserve_.load(std::memory_order_acquire);
    st.fallback_active = rate_fallback_active_.load(std::memory_order_acquire);
    st.write_version = rate_version_.load(std::memory_order_acquire);
    std::lock_guard lock(rate_diag_mutex_);
    st.source_generation = source_generation();
    st.channel_resolved = cached_channel_.load(std::memory_order_acquire) != nullptr;
    st.interrupted = interrupted();
    if (st.channel_resolved && !st.interrupted && measured_generation_ == st.source_generation) {
        st.measured_rate = measured_rate_;
    }
    st.diagnostic_code = last_rate_diag_code_;
    return st;
}

int FmodAudioService::compute_pitch_dsp_stages(float rate,
                                               float& out_stage1,
                                               float& out_stage2) noexcept {
    out_stage1 = 1.0f;
    out_stage2 = 1.0f;
    if (!std::isfinite(rate) || rate <= 0.0f) return 0;
    const float clamped = std::clamp(rate, kMinPlaybackRate, kMaxPlaybackRate);
    if (std::fabs(clamped - 1.0f) < 1e-4f) {
        return 0;
    }
    const float total_pitch = 1.0f / clamped;
    // FMOD PitchShift DSP clamps pitch strictly to [0.5, 2.0].
    // Rates in [0.50, 2.00] need 1 stage; rates in [0.25, 0.50) or (2.00, 2.50] cascade 2 equal sqrt stages.
    if (total_pitch >= 0.5f - 1e-4f && total_pitch <= 2.0f + 1e-4f) {
        out_stage1 = std::clamp(total_pitch, 0.5f, 2.0f);
        return 1;
    }
    const float per_stage = std::clamp(std::sqrt(total_pitch), 0.5f, 2.0f);
    out_stage1 = per_stage;
    out_stage2 = per_stage;
    return 2;
}

void FmodAudioService::set_desired_song_rate(float rate) {
    if (!std::isfinite(rate) || rate <= 0.0f) return;
    const float clamped = std::clamp(rate, kMinPlaybackRate, kMaxPlaybackRate);
    float previous;
    {
        std::lock_guard lock(bgm_control_mutex_);
        const auto version = ++rate_version_;
        if (song_controller_ && song_controller_ == core::current_owner() &&
            song_generation_ == source_generation()) {
            song_write_ = version;
        }
        requested_rate_.store(clamped, std::memory_order_release);
        previous = desired_song_rate_.exchange(clamped, std::memory_order_acq_rel);
    }
    if (sync_active_song_rate() && previous != clamped && schedule_sfx_hook_) {
        if (auto* provider = resolve_audio_provider()) {
            auto* channel = bindings::AudioProviderView(provider, bindings_.get()).bgm_channel_at(0);
            uint32_t pos = 0;
            if (has_scheduled_sfx(provider, channel) &&
                api_.channel_get_position(channel, &pos, FmodApiTable::kTimeUnitMs) == 0 && pos <= INT32_MAX) {
                retime_scheduled_sfx(provider, channel, scale_ms(static_cast<int32_t>(pos), source_rate()), false);
            }
        }
    }
}

bool FmodAudioService::apply_song_rate_and_pitch(float rate, bool pitch_preserve, bool allow_degrade,
                                                 bool sync_now, AudioRateStatus* out_status) {
    if (!std::isfinite(rate) || rate < kMinPlaybackRate || rate > kMaxPlaybackRate) {
        if (out_status) *out_status = rate_status();
        return false;
    }
    const auto caller = core::current_owner();
    if (caller && song_busy(caller)) {
        if (out_status) *out_status = rate_status();
        return false;
    }
    const float clamped = std::clamp(rate, kMinPlaybackRate, kMaxPlaybackRate);
    set_pitch_preserve(pitch_preserve);
    {
        std::lock_guard lock(bgm_control_mutex_);
        const auto version = ++rate_version_;
        if (song_controller_ && song_controller_ == caller &&
            song_generation_ == source_generation()) {
            song_write_ = version;
        }
        requested_rate_.store(clamped, std::memory_order_release);
        desired_song_rate_.store(clamped, std::memory_order_release);
    }
    if (interrupted()) {
        if (out_status) *out_status = rate_status();
        return false;
    }
    const bool has_channel =
        cached_channel_.load(std::memory_order_acquire) != nullptr ||
        (ready() && (!provider_hooks_installed() || song_audio_active_.load(std::memory_order_acquire)) &&
         resolve_active_channel_group() != nullptr);
    bool ok = true;
    if (sync_now || has_channel) {
        const bool synced = sync_active_song_rate();
        const auto st = rate_status();
        if (out_status) *out_status = st;
        if (!synced) {
            if (allow_degrade && st.has_applied_rate && st.fallback_active) {
                return true;
            }
            return false;
        }
        if (st.fallback_active && !allow_degrade) {
            return false;
        }
        return true;
    }
    if (out_status) *out_status = rate_status();
    return ok;
}

bool FmodAudioService::restore_song_rate_if_matching(const core::OwnerToken& expected_owner,
                                                     uint64_t expected_source_gen,
                                                     uint64_t expected_write_version,
                                                     float prior_rate,
                                                     bool prior_pitch_preserve,
                                                     bool sync_channel) {
    if (!std::isfinite(prior_rate) || prior_rate < kMinPlaybackRate || prior_rate > kMaxPlaybackRate) {
        return false;
    }
    const float clamped = std::clamp(prior_rate, kMinPlaybackRate, kMaxPlaybackRate);
    {
        std::lock_guard lock(bgm_control_mutex_);
        if (expected_owner && (!expected_owner->active() || (song_controller_ && song_controller_ != expected_owner))) {
            return false;
        }
        if (expected_source_gen != 0 && source_generation() != expected_source_gen) {
            return false;
        }
        if (expected_write_version != 0 && rate_version_.load(std::memory_order_acquire) != expected_write_version) {
            return false; // Never overwrite a newer external write even if values happen to match!
        }
        const auto version = ++rate_version_;
        if (song_controller_ && song_controller_ == expected_owner &&
            song_generation_ == source_generation()) {
            song_write_ = version;
        }
        pitch_preserve_.store(prior_pitch_preserve, std::memory_order_release);
        requested_rate_.store(clamped, std::memory_order_release);
        desired_song_rate_.store(clamped, std::memory_order_release);
        applied_rate_.store(-1.0f, std::memory_order_release);
    }
    if (!prior_pitch_preserve) {
        void* ch = pitch_dsp_channel_.exchange(nullptr, std::memory_order_acq_rel);
        detach_pitch_dsp_slot(ch, pitch_dsp_stage2_);
        detach_pitch_dsp_slot(ch, pitch_dsp_);
        last_pitch_dsp_stages_.store(0, std::memory_order_release);
    }
    if (!sync_channel) {
        return true;
    }
    if (expected_source_gen != 0 && source_generation() != expected_source_gen) {
        return false;
    }
    const bool has_channel =
        cached_channel_.load(std::memory_order_acquire) != nullptr ||
        (ready() && (!provider_hooks_installed() || song_audio_active_.load(std::memory_order_acquire)) &&
         resolve_active_channel_group() != nullptr);
    if (!has_channel) {
        return true;
    }
    return sync_active_song_rate();
}

bool FmodAudioService::sync_active_song_rate() {
    if (provider_hooks_installed() && !song_audio_active_.load(std::memory_order_acquire)) {
        return false; // Never re-tune menu / title BGM
    }
    return set_active_bgm_rate(desired_song_rate_.load(std::memory_order_acquire));
}

bool FmodAudioService::apply_pitch_dsp_if_enabled(void* channel, float rate) {
    if (!channel || rate <= 0.0f) return true;
    if (!pitch_preserve_.load(std::memory_order_acquire)) {
        if (pitch_dsp_channel_.load(std::memory_order_acquire) == channel) {
            pitch_dsp_channel_.store(nullptr, std::memory_order_release);
            detach_pitch_dsp_slot(channel, pitch_dsp_stage2_);
            detach_pitch_dsp_slot(channel, pitch_dsp_);
        }
        return true;
    }
    if (!api_.channel_get_system_object || !api_.system_create_dsp_by_type ||
        !api_.dsp_set_parameter_float || !api_.channel_add_dsp) {
        return false;
    }

    float stage1_pitch = 1.0f;
    float stage2_pitch = 1.0f;
    const int stages = compute_pitch_dsp_stages(rate, stage1_pitch, stage2_pitch);
    if (stages <= 0) {
        if (pitch_dsp_channel_.load(std::memory_order_acquire) == channel) {
            pitch_dsp_channel_.store(nullptr, std::memory_order_release);
            detach_pitch_dsp_slot(channel, pitch_dsp_stage2_);
            detach_pitch_dsp_slot(channel, pitch_dsp_);
        }
        return std::isfinite(rate) && rate > 0.0f;
    }

    void* prev_ch = pitch_dsp_channel_.load(std::memory_order_acquire);
    if (prev_ch != channel) {
        detach_pitch_dsp_slot(prev_ch, pitch_dsp_stage2_);
        detach_pitch_dsp_slot(prev_ch, pitch_dsp_);
        pitch_dsp_channel_.store(channel, std::memory_order_release);
    }

    void* sys = nullptr;
    auto ensure_stage = [&](std::atomic<void*>& slot, int dsp_index) -> void* {
        void* dsp = slot.load(std::memory_order_acquire);
        if (dsp) return dsp;
        if (!sys && (api_.channel_get_system_object(channel, &sys) != 0 || !sys)) return nullptr;
        if (api_.system_create_dsp_by_type(sys, kDspTypePitchShift, &dsp) != 0 || !dsp) return nullptr;
        if (api_.channel_add_dsp(channel, dsp_index, dsp) != 0) {
            if (api_.dsp_release) (void)api_.dsp_release(dsp);
            return nullptr;
        }
        (void)api_.dsp_set_parameter_float(dsp, kPitchShiftFftParam, kPitchShiftFftSize);
        slot.store(dsp, std::memory_order_release);
        return dsp;
    };

    void* dsp1 = ensure_stage(pitch_dsp_, 0);
    if (!dsp1) return false;
    bool ok = (api_.dsp_set_parameter_float(dsp1, kPitchShiftPitch, stage1_pitch) == 0);

    if (stages >= 2) {
        void* dsp2 = ensure_stage(pitch_dsp_stage2_, 1);
        if (!dsp2) return false;
        ok = ok && (api_.dsp_set_parameter_float(dsp2, kPitchShiftPitch, stage2_pitch) == 0);
    } else if (pitch_dsp_stage2_.load(std::memory_order_acquire) != nullptr) {
        detach_pitch_dsp_slot(channel, pitch_dsp_stage2_);
    }
    return ok;
}

bool FmodAudioService::set_rate(void* channel_or_group, float rate) {
    return apply_channel_rate(channel_or_group, rate, 1.0f);
}

bool FmodAudioService::apply_channel_rate(void* channel_or_group, float rate, float rendered_rate) {
    ensure_symbols_resolved();
    if (interrupted() || !ready() || !channel_or_group || !std::isfinite(rate) || rate <= 0.0f) return false;
    const float clamped = std::clamp(rate, kMinPlaybackRate, kMaxPlaybackRate);
    {
        std::lock_guard lock(bgm_control_mutex_);
        if (requested_rate_.exchange(clamped) != clamped) {
            const auto version = ++rate_version_;
            if (song_controller_ && song_controller_ == core::current_owner() &&
                song_generation_ == source_generation()) {
                song_write_ = version;
            }
        }
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        void* ch = resolve_channel(channel_or_group);
        if (!ch) return false;

        if (std::fabs(applied_rate_.load(std::memory_order_acquire) - clamped) < 1e-4f &&
            !rate_fallback_active_.load(std::memory_order_acquire)) {
            return true;
        }

        const auto generation = source_generation();
        float base_hz = 0.0f;
        if (api_.channel_get_current_sound && api_.sound_get_defaults) {
            void* sound = nullptr;
            if (api_.channel_get_current_sound(ch, &sound) == 0 && sound) {
                float def_hz = 0.0f;
                int prio = 0;
                if (api_.sound_get_defaults(sound, &def_hz, &prio) == 0 &&
                    std::isfinite(def_hz) && def_hz > 1000.0f) {
                    base_hz = def_hz;
                    base_frequency_.store(base_hz, std::memory_order_release);
                }
            }
        }
        if (base_hz <= 0.0f) {
            base_hz = base_frequency_.load(std::memory_order_acquire);
        }
        if (base_hz <= 0.0f) {
            float current_hz = 0.0f;
            const int rc_get = api_.channel_get_frequency(ch, &current_hz);
            if (rc_get != 0 || current_hz <= 0.0f) {
                const bool benign_reset_invalid_handle =
                    (rc_get == 30) && (std::fabs(clamped - 1.0f) < 1e-4f);
                if (benign_reset_invalid_handle) {
                    invalidate_channel();
                    return false;
                }
                if (attempt == 1 && logger_ && diag_rate_logs_.fetch_add(1, std::memory_order_relaxed) < 32) {
                    char buf[160];
                    std::snprintf(buf, sizeof(buf),
                                  "set_rate(%.2f): getFrequency failed rc=%d hz=%.1f ch=%p grp=%p",
                                  clamped, rc_get, current_hz, ch, channel_or_group);
                    logger_->log(ARK_LOG_WARN, "FmodAudio", buf);
                }
                invalidate_channel();
                continue;
            }
            base_hz = current_hz;
            base_frequency_.store(base_hz, std::memory_order_release);
        }

        if (generation != source_generation()) return false;
        const auto read_back = [&] {
            float hz = 0;
            if (generation != source_generation()) return false;
            const bool valid = api_.channel_get_frequency(ch, &hz) == 0 && std::isfinite(hz) && hz > 0;
            std::lock_guard lock(rate_diag_mutex_);
            if (generation != source_generation()) return false;
            measured_generation_ = generation;
            measured_rate_ = valid ? std::optional<float>(hz / base_hz * rendered_rate) : std::nullopt;
            return true;
        };
        const float dsp_rate = clamped / rendered_rate;
        const float target_hz = base_hz * dsp_rate;
        const int rc_set = api_.channel_set_frequency(ch, target_hz);
        if (generation != source_generation()) return false;
        if (rc_set != 0) {
            if (attempt == 1 && logger_ && diag_rate_logs_.fetch_add(1, std::memory_order_relaxed) < 32) {
                char buf[160];
                std::snprintf(buf, sizeof(buf),
                              "set_rate(%.2f): setFrequency(%.1f) failed rc=%d ch=%p",
                              clamped, target_hz, rc_set, ch);
                logger_->log(ARK_LOG_WARN, "FmodAudio", buf);
            }
            invalidate_channel();
            continue;
        }

        const bool want_pitch = pitch_preserve_.load(std::memory_order_acquire);
        float s1 = 1.0f, s2 = 1.0f;
        const int needed_stages = want_pitch ? compute_pitch_dsp_stages(dsp_rate, s1, s2) : 0;
        const bool dsp_ok = apply_pitch_dsp_if_enabled(ch, dsp_rate);
        if (!dsp_ok && want_pitch && dsp_rate > 2.0f + 1e-4f) {
            // Dual-stage PitchShift DSP failed for 2.01x-2.50x: safely roll back to 2.00x (1-stage 0.5x pitch).
            detach_pitch_dsp_slot(ch, pitch_dsp_stage2_);
            const float fallback_rate = std::clamp(2.0f * rendered_rate, kMinPlaybackRate, 2.0f);
            if (generation != source_generation()) return false;
            if (api_.channel_set_frequency(ch, base_hz * (fallback_rate / rendered_rate)) != 0) {
                invalidate_channel();
                return false;
            }
            const bool fb_dsp_ok = apply_pitch_dsp_if_enabled(ch, fallback_rate / rendered_rate);
            if (!read_back()) return false;
            applied_rate_.store(fallback_rate, std::memory_order_release);
            desired_song_rate_.store(fallback_rate, std::memory_order_release);
            last_pitch_dsp_stages_.store(fb_dsp_ok ? 1 : 0, std::memory_order_release);
            rate_fallback_active_.store(true, std::memory_order_release);
            {
                std::lock_guard lock(rate_diag_mutex_);
                last_rate_diag_code_ = "pitch_dsp_stage2_failed";
            }
            emit_state_event(AudioStateEventKind::Degraded);
            if (logger_) {
                char buf[192];
                std::snprintf(buf, sizeof(buf),
                              "set_rate(%.2f): dual-stage PitchShift DSP failed, rolled back safely to %.2fx",
                              clamped, fallback_rate);
                logger_->log(ARK_LOG_WARN, "FmodAudio", buf);
            }
            return false;
        }
        if (!dsp_ok && want_pitch && needed_stages > 0) {
            // PitchShift DSP failed for rate <= 2.0x: frequency change applied, pitch preservation degraded!
            detach_pitch_dsp_slot(ch, pitch_dsp_stage2_);
            detach_pitch_dsp_slot(ch, pitch_dsp_);
            if (!read_back()) return false;
            applied_rate_.store(clamped, std::memory_order_release);
            last_pitch_dsp_stages_.store(0, std::memory_order_release);
            rate_fallback_active_.store(true, std::memory_order_release);
            {
                std::lock_guard lock(rate_diag_mutex_);
                last_rate_diag_code_ = "pitch_dsp_failed";
            }
            emit_state_event(AudioStateEventKind::Degraded);
            if (logger_ && diag_rate_logs_.fetch_add(1, std::memory_order_relaxed) < 32) {
                char buf[192];
                std::snprintf(buf, sizeof(buf),
                              "set_rate(%.2f): PitchShift DSP unavailable/failed; playback rate applied without pitch compensation",
                              clamped);
                logger_->log(ARK_LOG_WARN, "FmodAudio", buf);
            }
            return false;
        }

        if (!read_back()) return false;
        last_pitch_dsp_stages_.store(dsp_ok ? needed_stages : 0, std::memory_order_release);
        rate_fallback_active_.store(false, std::memory_order_release);
        {
            std::lock_guard lock(rate_diag_mutex_);
            last_rate_diag_code_.clear();
        }
        applied_rate_.store(clamped, std::memory_order_release);
        emit_state_event(AudioStateEventKind::RateChanged);
        if (logger_ && diag_rate_logs_.fetch_add(1, std::memory_order_relaxed) < 32) {
            char buf[160];
            std::snprintf(buf, sizeof(buf),
                          "set_rate(%.2f) OK: base=%.1f Hz -> target=%.1f Hz ch=%p",
                          clamped, base_hz, target_hz, ch);
            logger_->log(ARK_LOG_INFO, "FmodAudio", buf);
        }
        return true;
    }
    return false;
}

bool FmodAudioService::seek_ms(void* channel_or_group, int32_t ms) {
    if (!ready() || !channel_or_group) return false;
    void* ch = resolve_channel(channel_or_group);
    if (!ch) return false;
    const uint32_t clamped = ms < 0 ? 0u : static_cast<uint32_t>(ms);
    if (api_.channel_set_position(ch, clamped, FmodApiTable::kTimeUnitMs) != 0) {
        invalidate_channel();
        return false;
    }
    return true;
}

int32_t FmodAudioService::position_ms(void* channel_or_group) {
    if (!ready() || !channel_or_group) return 0;
    void* ch = resolve_channel(channel_or_group);
    if (!ch) return 0;
    uint32_t pos = 0;
    if (api_.channel_get_position(ch, &pos, FmodApiTable::kTimeUnitMs) != 0) {
        invalidate_channel();
        return 0;
    }
    return static_cast<int32_t>(std::min<uint32_t>(pos, static_cast<uint32_t>(INT32_MAX)));
}

int32_t FmodAudioService::song_length_ms(void* channel_or_group) {
    if (!ready() || !channel_or_group || !api_.channel_get_current_sound || !api_.sound_get_length) return 0;
    void* ch = resolve_channel(channel_or_group);
    if (!ch) return 0;
    void* sound = nullptr;
    uint32_t len = 0;
    if (api_.channel_get_current_sound(ch, &sound) != 0 || !sound) return 0;
    if (api_.sound_get_length(sound, &len, FmodApiTable::kTimeUnitMs) != 0) return 0;
    return static_cast<int32_t>(std::min<uint32_t>(len, static_cast<uint32_t>(INT32_MAX)));
}

bool FmodAudioService::set_paused(void* channel_or_group, bool paused) {
    if (!ready() || !channel_or_group) return false;
    void* ch = resolve_channel(channel_or_group);
    if (!ch) return false;
    const int rc = api_.channel_control_set_paused
        ? api_.channel_control_set_paused(ch, paused)
        : (api_.channel_set_paused ? api_.channel_set_paused(ch, paused ? 1 : 0) : -1);
    if (rc != 0) {
        invalidate_channel();
        return false;
    }
    last_bgm_paused_.store(paused, std::memory_order_release);
    return true;
}

bool FmodAudioService::is_playing(void* channel_or_group) {
    if (!ready() || !channel_or_group) return false;
    void* ch = resolve_channel(channel_or_group);
    if (!ch) return false;
    bool native_playing = false;
    int playing = 0;
    const int rc = api_.channel_control_is_playing
        ? api_.channel_control_is_playing(ch, &native_playing)
        : (api_.channel_is_playing ? api_.channel_is_playing(ch, &playing) : -1);
    if (rc != 0) {
        invalidate_channel();
        return false;
    }
    const bool result = native_playing || playing != 0;
    last_bgm_playing_.store(result, std::memory_order_release);
    return result;
}

bool FmodAudioService::song_busy(const core::OwnerToken& caller) const {
    std::lock_guard lock(bgm_control_mutex_);
    return (bgm_control_active_ && bgm_controller_ != caller) || (song_controller_ && song_controller_ != caller);
}

bool FmodAudioService::reserve_song(const core::OwnerToken& caller) {
    bool changed = false;
    {
        std::lock_guard lock(bgm_control_mutex_);
        if (!caller ||
            (!caller->permits(ARK_CAP_TIMELINE_CONTROL) && !caller->permits(ARK_CAP_AUDIO_CONTROL)) ||
            (bgm_control_active_ && bgm_controller_ != caller)) {
            return false;
        }
        const uint64_t cur_gen = source_generation();
        if (song_controller_) {
            if (song_controller_ != caller) return false;
            if (song_generation_ != cur_gen) {
                song_generation_ = cur_gen;
                original_rate_ = requested_rate_.load(std::memory_order_acquire);
                song_write_ = 0;
            }
            return true;
        }
        if (!ownership_.track(caller->mod_id, [this](std::string_view id) { unregister_mod(id); }, 400)) return false;
        song_controller_ = caller;
        song_generation_ = cur_gen;
        original_rate_ = requested_rate_.load(std::memory_order_acquire);
        song_write_ = 0;
        changed = true;
    }
    if (changed) emit_state_event(AudioStateEventKind::ControlChanged);
    return true;
}

void FmodAudioService::release_song(const core::OwnerToken& caller) {
    uint64_t restored = 0, generation = 0;
    bool released = false;
    {
        std::lock_guard lock(bgm_control_mutex_);
        if (!caller || song_controller_ != caller) return;
        if (song_generation_ == source_generation() && song_write_ && song_write_ == rate_version_) {
            requested_rate_.store(original_rate_, std::memory_order_release);
            desired_song_rate_.store(original_rate_, std::memory_order_release);
            generation = song_generation_;
            restored = ++rate_version_;
        }
        song_controller_.reset();
        song_write_ = 0;
        released = true;
    }
    if (restored && restored == rate_version_ && generation == source_generation()) {
        core::OwnerScope cleanup(nullptr);
        (void)sync_active_song_rate();
    }
    if (released) emit_state_event(AudioStateEventKind::ControlChanged);
}

bool FmodAudioService::may_control_bgm() const {
    const auto& caller = core::current_owner();
    return !caller || (caller->active() && !song_busy(caller));
}

bool FmodAudioService::acquire_bgm_control(std::string_view owner_mod_id) {
    if (owner_mod_id.empty()) return false;
    const auto& caller = core::current_owner();
    {
        std::lock_guard lock(bgm_control_mutex_);
        if (caller && (!caller->permits(ARK_CAP_AUDIO_CONTROL) || caller->mod_id != owner_mod_id)) return false;
        if (song_controller_ && song_controller_ != caller) return false;
        if (bgm_control_active_) return bgm_control_owner_ == owner_mod_id && bgm_controller_ == caller;
        if (!ownership_.track(owner_mod_id, [this](std::string_view id) { unregister_mod(id); }, 400)) return false;
        bgm_controller_ = caller;
        bgm_control_owner_.assign(owner_mod_id);
        bgm_control_active_.store(true, std::memory_order_release);
    }
    if (stop_all_bgm()) {
        active_scope_.store(AudioScope::Preview, std::memory_order_release);
        emit_state_event(AudioStateEventKind::ControlChanged);
        return true;
    }
    (void)release_bgm_control(owner_mod_id);
    return false;
}

bool FmodAudioService::release_bgm_control(std::string_view owner_mod_id) {
    {
        std::lock_guard lock(bgm_control_mutex_);
        if (!bgm_control_active_.load(std::memory_order_acquire)) return false;
        if (bgm_controller_ != core::current_owner()) return false;
        if (!owner_mod_id.empty() && bgm_control_owner_ != owner_mod_id) return false;
        bgm_controller_.reset();
        bgm_control_owner_.clear();
        bgm_control_active_.store(false, std::memory_order_release);
    }
    if (active_scope_.load(std::memory_order_acquire) == AudioScope::Preview) {
        active_scope_.store(AudioScope::Unknown, std::memory_order_release);
    }
    emit_state_event(AudioStateEventKind::ControlChanged);
    return true;
}

void FmodAudioService::release_all_bgm_control() {
    bool was_active = false;
    {
        std::lock_guard lock(bgm_control_mutex_);
        was_active = bgm_control_active_.exchange(false, std::memory_order_acq_rel);
        bgm_controller_.reset();
        bgm_control_owner_.clear();
    }
    if (was_active) {
        if (active_scope_.load(std::memory_order_acquire) == AudioScope::Preview) {
            active_scope_.store(AudioScope::Unknown, std::memory_order_release);
        }
        emit_state_event(AudioStateEventKind::ControlChanged);
    }
}

void FmodAudioService::set_native_bgm_suppressed(bool suppressed) {
    native_bgm_suppressed_.store(suppressed, std::memory_order_release);
    if (suppressed) {
        (void)stop_all_bgm();
    }
}

bool FmodAudioService::stop_bgm_slot_channels(void* provider, int slot) const noexcept {
    if (!provider || slot < 0 || !api_.channel_stop || (!gameplay_bgm_layout_verified_ && !static_bgm_)) {
        return false;
    }
    const bindings::AudioProviderView view(provider, bindings_.get());
    const size_t slot_count = std::min<size_t>(view.bgm_slot_count(), 16u);
    bool stopped = false;
    if (static_cast<size_t>(slot) < slot_count) {
        if (void* slot_ch = view.bgm_channel_at(static_cast<size_t>(slot))) {
            if (api_.channel_stop(slot_ch) == 0) stopped = true;
        }
    }
    if (slot == 0) {
        // Stop orphaned voices inside mainBGMGroup that are NOT owned by any other BGM slot.
        if (void* grp = view.channel_group();
            grp && api_.group_get_num_channels && api_.group_get_channel) {
            int count = 0;
            if (api_.group_get_num_channels(grp, &count) == 0 && count > 0) {
                const int capped = std::min(count, 64);
                for (int i = capped - 1; i >= 0; --i) {
                    void* child_ch = nullptr;
                    if (api_.group_get_channel(grp, i, &child_ch) == 0 && child_ch) {
                        bool owned_by_other_slot = false;
                        for (size_t k = 1; k < slot_count; ++k) {
                            if (view.bgm_channel_at(k) == child_ch) {
                                owned_by_other_slot = true;
                                break;
                            }
                        }
                        if (!owned_by_other_slot && api_.channel_stop(child_ch) == 0) {
                            stopped = true;
                        }
                    }
                }
            }
        }
    }
    return stopped;
}

bool FmodAudioService::stop_all_bgm_channels(void* provider, int keep_slot) const noexcept {
    if (!provider || !api_.channel_stop || (!gameplay_bgm_layout_verified_ && !static_bgm_)) {
        return false;
    }
    const bindings::AudioProviderView view(provider, bindings_.get());
    const size_t slot_count = std::min<size_t>(view.bgm_slot_count(), 16u);
    const size_t limit = slot_count > 0 ? slot_count : 8u;
    void* const keep_ch =
        (keep_slot >= 0 && static_cast<size_t>(keep_slot) < slot_count)
            ? view.bgm_channel_at(static_cast<size_t>(keep_slot))
            : nullptr;
    bool stopped = false;
    for (size_t i = 0; i < limit; ++i) {
        if (static_cast<int>(i) == keep_slot) continue;
        if (i < slot_count) {
            if (void* slot_ch = view.bgm_channel_at(i)) {
                if (slot_ch != keep_ch && api_.channel_stop(slot_ch) == 0) stopped = true;
            }
        }
    }
    if (void* grp = view.channel_group();
        grp && api_.group_get_num_channels && api_.group_get_channel) {
        int count = 0;
        if (api_.group_get_num_channels(grp, &count) == 0 && count > 0) {
            const int capped = std::min(count, 64);
            for (int i = capped - 1; i >= 0; --i) {
                void* child_ch = nullptr;
                if (api_.group_get_channel(grp, i, &child_ch) == 0 && child_ch && child_ch != keep_ch) {
                    if (api_.channel_stop(child_ch) == 0) stopped = true;
                }
            }
        }
    }
    return stopped;
}

bool FmodAudioService::stop_all_bgm() {
    if (!may_control_bgm()) return false;
    SdkBgmCallGuard guard;
    bool any = false;
    for (int ch = 0; ch < 8; ++ch) {
        const bool p = set_bgm_paused(true, ch);
        const bool v = set_bgm_volume(0.0f, ch);
        any = any || p || v;
    }
    if (void* prov = resolve_audio_provider()) {
        // Permanently stop active/delayed FMOD voices across ALL BGM slots (including Arcaea's
        // DSP-clock-delayed MainMenu loop on slot 1 and any orphaned voices in mainBGMGroup)
        // while keeping slots[ch].sound intact so native unloadBGM() remains safe.
        if (stop_all_bgm_channels(prov, /*keep_slot=*/-1)) {
            any = true;
        }
    }
    if (any) {
        invalidate_channel();
        last_bgm_playing_.store(false, std::memory_order_release);
        last_bgm_paused_.store(true, std::memory_order_release);
    }
    return any;
}

bool FmodAudioService::load_bgm(std::string_view path, int channel) {
    if (!may_control_bgm()) return false;
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.load_bgm || path.empty() || channel < 0) return false;
    if (static_bgm_ || gameplay_bgm_layout_verified_) {
        const size_t slot_count = bindings::AudioProviderView(prov, bindings_.get()).bgm_slot_count();
        if (slot_count > 0 && static_cast<size_t>(channel) >= slot_count) return false;
    }
    std::string owned(path);
    forget_song();
    SdkBgmCallGuard guard;
    try {
        if (!load_bgm_hook_) {
            (void)stop_bgm_slot_channels(prov, channel);
            if (is_native_bgm_blocked()) {
                (void)stop_all_bgm_channels(prov, /*keep_slot=*/channel);
            }
        }
        provider_api_.load_bgm(prov, owned.c_str(), channel);
        if (channel < 32) {
            sdk_owned_bgm_slots_.fetch_or(1u << static_cast<unsigned>(channel), std::memory_order_acq_rel);
        }
        active_bgm_channel_.store(channel, std::memory_order_release);
        if (owned.find("audio/bgm") != std::string::npos) {
            active_scope_.store(AudioScope::MenuBgm, std::memory_order_release);
        } else if (bgm_control_active_.load(std::memory_order_acquire) ||
                   owned.find("preview.") != std::string::npos) {
            active_scope_.store(AudioScope::Preview, std::memory_order_release);
        } else if (is_song_audio_path(owned)) {
            active_scope_.store(AudioScope::GameplaySong, std::memory_order_release);
        } else {
            active_scope_.store(AudioScope::MenuBgm, std::memory_order_release);
        }
        emit_state_event(AudioStateEventKind::SourceChanged);
        return true;
    } catch (const std::exception& e) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "FmodAudio",
                         "load_bgm('" + owned + "', ch=" + std::to_string(channel) +
                             ") failed: " + std::string(e.what()));
        }
        return false;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::play_bgm(bool loop, int start_ms, int channel) {
    if (!may_control_bgm()) return false;
    if (channel < 0) return false;
    void* prov = nullptr;
    if (static_bgm_) {
        prov = resolve_audio_provider();
        if (prov) {
            const bindings::AudioProviderView view(prov, bindings_.get());
            const size_t slot_count = view.bgm_slot_count();
            if (slot_count > 0 && static_cast<size_t>(channel) >= slot_count) {
                prov = nullptr;
            }
        }
    } else if (gameplay_bgm_layout_verified_) {
        prov = resolve_bgm_provider(channel);
    } else {
        prov = resolve_audio_provider();
    }
    if (!prov || !provider_api_.play_bgm) return false;
    if (!channel) invalidate_channel();
    SdkBgmCallGuard guard;
    try {
        if (!play_bgm_hook_ && is_native_bgm_blocked()) {
            (void)stop_all_bgm_channels(prov, /*keep_slot=*/channel);
        }
        if (static_bgm_ || baseline_provider_layout_) {
            // Native AudioProvider::playBGM(loop, channel, delay_ms) takes a DSP start delay,
            // not a playback seek offset: start immediately (delay=0) and seek to start_ms.
            provider_api_.play_bgm(prov, loop, channel, 0);
            if (start_ms > 0) {
                (void)set_bgm_position(start_ms, channel);
            }
        } else {
            provider_api_.play_bgm(prov, loop, std::max(0, start_ms), channel);
        }
        active_bgm_channel_.store(channel, std::memory_order_release);
        last_bgm_playing_.store(true, std::memory_order_release);
        last_bgm_paused_.store(false, std::memory_order_release);
        return true;
    } catch (const std::exception& e) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "FmodAudio",
                         "play_bgm(ch=" + std::to_string(channel) + ") failed: " + std::string(e.what()));
        }
        return false;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::unload_bgm(int channel) {
    if (!may_control_bgm()) return false;
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.unload_bgm || channel < 0) return false;
    if (channel < 32) {
        sdk_owned_bgm_slots_.fetch_and(~(1u << static_cast<unsigned>(channel)), std::memory_order_acq_rel);
    }
    if (channel == 0) {
        bgm_override_rate_.store(0.0f, std::memory_order_release);
        if (schedule_sfx_hook_) clear_scheduled_sfx();
    }
    forget_song();
    last_bgm_playing_.store(false, std::memory_order_release);
    last_bgm_paused_.store(false, std::memory_order_release);
    if (!bgm_control_active_.load(std::memory_order_acquire)) {
        active_scope_.store(AudioScope::Unknown, std::memory_order_release);
    }
    if (gameplay_bgm_layout_verified_) {
        const bindings::AudioProviderView view(prov, bindings_.get());
        const size_t slot_count = view.bgm_slot_count();
        if (slot_count > 0 &&
            (static_cast<size_t>(channel) >= slot_count ||
             view.bgm_sound_at(static_cast<size_t>(channel)) == nullptr)) {
            return true;
        }
    }
    SdkBgmCallGuard guard;
    try {
        provider_api_.unload_bgm(prov, channel);
        emit_state_event(AudioStateEventKind::SourceChanged);
        return true;
    } catch (const std::exception& e) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "FmodAudio",
                         "unload_bgm(ch=" + std::to_string(channel) + ") failed: " + std::string(e.what()));
        }
        return false;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::set_bgm_paused(bool paused, int channel) {
    if (!may_control_bgm()) return false;
    void* prov = resolve_bgm_provider(channel);
    if (!prov || !provider_api_.set_bgm_paused) return false;
    SdkBgmCallGuard guard;
    try {
        provider_api_.set_bgm_paused(prov, paused, channel);
        if (channel == active_bgm_channel_.load(std::memory_order_acquire)) {
            last_bgm_paused_.store(paused, std::memory_order_release);
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::set_bgm_volume(float volume, int channel) {
    if (!may_control_bgm()) return false;
    void* prov = resolve_bgm_provider(channel);
    if (!prov || !provider_api_.set_bgm_volume || !std::isfinite(volume)) return false;
    SdkBgmCallGuard guard;
    try {
        provider_api_.set_bgm_volume(prov, std::clamp(volume, 0.0f, 2.0f), channel);
        return true;
    } catch (...) {
        return false;
    }
}

int32_t FmodAudioService::get_bgm_position(int channel) {
    if (interrupted()) return 0;
    const auto source = source_generation();
    void* prov = resolve_bgm_provider(channel);
    if (!prov || !provider_api_.get_bgm_position) return 0;
    try {
        const auto position = static_cast<int32_t>(provider_api_.get_bgm_position(prov, channel));
        return source == source_generation() && !interrupted() ? scale_ms(position, source_rate(channel)) : 0;
    } catch (...) {
        return 0;
    }
}

bool FmodAudioService::set_bgm_position(int32_t pos_ms, int channel) {
    if (!may_control_bgm()) return false;
    void* prov = resolve_bgm_provider(channel);
    if (!prov || !provider_api_.set_bgm_position) return false;
    try {
        provider_api_.set_bgm_position(prov, scale_ms(std::max(0, pos_ms), 1.0 / source_rate(channel)), channel);
        return true;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::seek_gameplay_bgm(int32_t pos_ms) {
    using Api = FmodApiTable;
    if (!may_control_bgm() || pos_ms < 0 || !gameplay_bgm_layout_verified_ || !provider_api_.set_bgm_position ||
        !api_.channel_get_position || !api_.channel_get_current_sound || !api_.sound_get_length) return false;
    void* provider = resolve_audio_provider();
    if (!provider) return false;

    void* channel = bindings::AudioProviderView(provider, bindings_.get()).bgm_channel_at(0);
    if (!channel) return false;

    void* sound = nullptr;
    uint32_t length = 0;
    uint32_t previous = 0;
    const auto target = static_cast<uint32_t>(scale_ms(pos_ms, 1.0 / source_rate()));
    if (api_.channel_get_current_sound(channel, &sound) != 0 || !sound ||
        api_.sound_get_length(sound, &length, Api::kTimeUnitMs) != 0 || target >= length ||
        api_.channel_get_position(channel, &previous, Api::kTimeUnitMs) != 0) return false;
    const bool retime_cues = has_scheduled_sfx(provider, channel);
    if (previous == target) {
        if (retime_cues) retime_scheduled_sfx(provider, channel, pos_ms, true);
        return true;
    }

    const auto set_position = [&](uint32_t pos) {
        if (retime_cues) return api_.channel_set_position(channel, pos, Api::kTimeUnitMs) == 0;
        provider_api_.set_bgm_position(provider, static_cast<int32_t>(pos), 0);
        return true;
    };
    if (!set_position(target)) return false;
    uint32_t current = 0;
    constexpr int64_t kPlaybackToleranceMs = 16;
    const bool read_back = api_.channel_get_position(channel, &current, Api::kTimeUnitMs) == 0;
    if (read_back && current != previous &&
        std::abs(static_cast<int64_t>(current) - target) <= kPlaybackToleranceMs) {
        if (retime_cues) retime_scheduled_sfx(provider, channel, pos_ms, true);
        return true;
    }

    if (!read_back || current != previous) {
        (void)set_position(previous);
    }
    return false;
}

void FmodAudioService::clear_gameplay_hit_sfx_history() {
    const auto& b = bindings_.get();
    const auto base = image_base_.load(std::memory_order_acquire);
    if (base && b.verified_layout && b.audio.hit_sfx_history_offset && b.audio.hold_sfx_history_offset) {
        bindings::GameManagerView::from_audio_global(base, b).audio_manager().clear_hit_sfx_history();
    }
}

void FmodAudioService::clear_scheduled_sfx() {
    std::lock_guard lock(scheduled_sfx_mutex_);
    scheduled_sfx_.clear();
    scheduled_sfx_provider_ = nullptr;
    scheduled_sfx_bgm_ = nullptr;
}

bool FmodAudioService::has_scheduled_sfx(void* provider, void* channel) const {
    if (!schedule_sfx_hook_ || !provider || !channel ||
        sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return false;
    const auto* dispatcher = dispatcher_.load(std::memory_order_acquire);
    if (dispatcher && !dispatcher->is_main_thread()) return false;
    std::lock_guard lock(scheduled_sfx_mutex_);
    return provider == scheduled_sfx_provider_ && channel == scheduled_sfx_bgm_ && !scheduled_sfx_.empty();
}

void FmodAudioService::record_scheduled_sfx(void* provider, size_t first, const std::vector<int32_t>& times) {
    const bindings::AudioProviderView view(provider, bindings_.get());
    const auto count = view.scheduled_voice_count();
    void* bgm = view.bgm_channel_at(0);
    if (!bgm || count < first || count - first != times.size()) return;
    {
        std::lock_guard lock(scheduled_sfx_mutex_);
        if (provider != scheduled_sfx_provider_ || bgm != scheduled_sfx_bgm_ || first == 0) {
            scheduled_sfx_.clear();
        }
        scheduled_sfx_provider_ = provider;
        scheduled_sfx_bgm_ = bgm;
        for (size_t i = 0; i < times.size(); ++i) {
            const auto voice = view.scheduled_voice_at(first + i);
            if (voice.channel && voice.sound) scheduled_sfx_.push_back({first + i, voice.channel, voice.sound, times[i]});
        }
    }
    uint32_t position = 0;
    if (desired_song_rate_.load(std::memory_order_acquire) != 1.0f &&
        api_.channel_get_position(bgm, &position, FmodApiTable::kTimeUnitMs) == 0 && position <= INT32_MAX) {
        retime_scheduled_sfx(provider, bgm, scale_ms(static_cast<int32_t>(position), source_rate()), false);
    }
}

void FmodAudioService::retime_scheduled_sfx(void* provider, void* bgm, int32_t position_ms, bool seek) {
    void* system = nullptr;
    int output_rate = 0, speaker_mode = 0, speakers = 0;
    uint64_t local_clock = 0, parent_clock = 0;
    if (api_.channel_get_system_object(bgm, &system) != 0 || !system ||
        api_.system_get_software_format(system, &output_rate, &speaker_mode, &speakers) != 0 ||
        output_rate <= 0 || api_.channel_get_dsp_clock(bgm, &local_clock, &parent_clock) != 0) return;

    const bindings::AudioProviderView view(provider, bindings_.get());
    const float rate = desired_song_rate_.load(std::memory_order_acquire);
    std::lock_guard lock(scheduled_sfx_mutex_);
    if (provider != scheduled_sfx_provider_ || bgm != scheduled_sfx_bgm_) return;
    for (const auto& cue : scheduled_sfx_) {
        const auto voice = view.scheduled_voice_at(cue.voice_index);
        if (voice.channel != cue.channel || voice.sound != cue.sound) continue;
        void* live_sound = nullptr;
        uint64_t start = 0, end = 0;
        int rc_delay = -1;
        if (api_.channel_control_get_delay) {
            bool stop = false;
            rc_delay = api_.channel_control_get_delay(voice.channel, &start, &end, &stop);
        } else if (api_.channel_get_delay) {
            int stop = 0;
            rc_delay = api_.channel_get_delay(voice.channel, &start, &end, &stop);
        }
        if (api_.channel_get_current_sound(voice.channel, &live_sound) != 0 || live_sound != cue.sound ||
            rc_delay != 0) continue;
        const auto delta = static_cast<int64_t>(cue.time_ms) - position_ms;
        if (delta < 0) {
            if (seek) (void)api_.channel_stop(voice.channel);
            continue;
        }
        if (start <= parent_clock) {
            if (!seek) continue;
            // Seeking backwards before a timed cue that already fired: rewind the voice to 0ms
            // so rescheduling its DSP delay replays the chart SFX cleanly.
            if (api_.channel_set_position) {
                (void)api_.channel_set_position(voice.channel, 0u, FmodApiTable::kTimeUnitMs);
            }
        }
        const auto samples = static_cast<uint64_t>(std::llround(static_cast<double>(delta) * output_rate / (rate * 1000.0)));
        if (samples > UINT64_MAX - parent_clock) continue;
        float frequency = 0.0f;
        if (api_.sound_get_defaults(voice.sound, &frequency, nullptr) == 0 && frequency > 0.0f) {
            (void)api_.channel_set_frequency(voice.channel, frequency * rate);
        }
        if (api_.channel_control_set_delay) {
            (void)api_.channel_control_set_delay(voice.channel, parent_clock + samples, 0, true);
        } else if (api_.channel_set_delay) {
            (void)api_.channel_set_delay(voice.channel, parent_clock + samples, 0, 1);
        }
    }
}

bool FmodAudioService::play_sfx_file(std::string_view path, bool loop, float volume) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.play_sfx || path.empty()) return false;
    std::string owned(path);
    const float v = std::isfinite(volume) ? std::clamp(volume, 0.0f, 4.0f) : 1.0f;
    bool already_preloaded = false;
    auto erase_preloaded_entry = [&]() {
        std::lock_guard lock(sfx_resolver_mutex_);
        preloaded_sfx_.erase(owned);
        if (auto it = preloaded_sfx_owners_.find(owned); it != preloaded_sfx_owners_.end()) {
            if (it->second) {
                if (auto* ledger = it->second->budget_if_allocated()) {
                    ledger->release(core::BudgetBucket::AudioPreloadSfx, 1);
                }
            }
            preloaded_sfx_owners_.erase(it);
        }
    };
    try {
        if (provider_api_.preload_sfx) {
            bool budget_ok = true;
            const auto caller = core::current_owner();
            {
                std::lock_guard lock(sfx_resolver_mutex_);
                already_preloaded = preloaded_sfx_.contains(owned);
                if (!already_preloaded && preloaded_sfx_.size() >= kMaxPreloadedSfxGlobal) {
                    budget_ok = false;
                }
            }
            if (!already_preloaded) {
                if (!budget_ok) return false;
                if (caller && caller->budget().try_reserve(core::BudgetBucket::AudioPreloadSfx, 1) !=
                                  core::BudgetRejectCode::Ok) {
                    return false;
                }
                if (caller && !ownership_.track(caller->mod_id, [this](std::string_view id) { unregister_mod(id); }, 400)) {
                    caller->budget().release(core::BudgetBucket::AudioPreloadSfx, 1);
                    return false;
                }
                try {
                    provider_api_.preload_sfx(prov, owned.c_str());
                } catch (...) {
                    if (caller) caller->budget().release(core::BudgetBucket::AudioPreloadSfx, 1);
                    throw;
                }
                std::lock_guard lock(sfx_resolver_mutex_);
                preloaded_sfx_.insert(owned);
                if (caller) preloaded_sfx_owners_.emplace(owned, caller);
            }
        }
        try {
            provider_api_.play_sfx(prov, owned.c_str(), loop, false, v, 0, 0);
            return true;
        } catch (...) {
            // Native scene transitions may invoke AudioProvider::unloadSFX(path), evicting
            // a previously preloaded entry from AudioProvider's sfx_map (map::at throws).
            // Transparently re-preload and retry once so mod/curtain SFX never silently drop.
            if (already_preloaded && provider_api_.preload_sfx) {
                provider_api_.preload_sfx(prov, owned.c_str());
                provider_api_.play_sfx(prov, owned.c_str(), loop, false, v, 0, 0);
                return true;
            }
            throw;
        }
    } catch (const std::exception& e) {
        erase_preloaded_entry();
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "FmodAudio",
                         "play_sfx_file('" + owned + "') failed: " + std::string(e.what()));
        }
        return false;
    } catch (...) {
        erase_preloaded_entry();
        return false;
    }
}

bool FmodAudioService::stop_sfx_file(std::string_view path) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.stop_sfx || path.empty()) return false;
    std::string owned(path);
    try {
        provider_api_.stop_sfx(prov, owned.c_str());
        return true;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::unload_sfx_file(std::string_view path) {
    if (path.empty()) return false;
    std::string owned(path);
    void* prov = resolve_audio_provider();
    bool native_unloaded = false;
    if (prov) {
        if (provider_api_.stop_sfx) {
            try {
                provider_api_.stop_sfx(prov, owned.c_str());
            } catch (...) {}
        }
        if (provider_api_.unload_sfx) {
            try {
                provider_api_.unload_sfx(prov, owned.c_str());
                native_unloaded = true;
            } catch (...) {}
        }
    }
    bool tracked = false;
    {
        std::lock_guard lock(sfx_resolver_mutex_);
        tracked = preloaded_sfx_.erase(owned) > 0;
        if (auto it = preloaded_sfx_owners_.find(owned); it != preloaded_sfx_owners_.end()) {
            if (it->second) {
                if (auto* ledger = it->second->budget_if_allocated()) {
                    ledger->release(core::BudgetBucket::AudioPreloadSfx, 1);
                }
            }
            preloaded_sfx_owners_.erase(it);
        }
    }
    return native_unloaded || tracked;
}

bool FmodAudioService::preload_sfx_file(std::string_view path) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.preload_sfx || path.empty()) return false;
    std::string owned(path);
    bool already_preloaded = false;
    {
        std::lock_guard lock(sfx_resolver_mutex_);
        already_preloaded = preloaded_sfx_.contains(owned);
        if (!already_preloaded && preloaded_sfx_.size() >= kMaxPreloadedSfxGlobal) {
            if (const auto& caller = core::current_owner()) {
                (void)caller->budget().record_violation(core::BudgetRejectCode::AudioLimit, 1);
            }
            return false;
        }
    }
    const auto caller = core::current_owner();
    bool reserved = false;
    if (!already_preloaded && caller) {
        if (caller->budget().try_reserve(core::BudgetBucket::AudioPreloadSfx, 1) != core::BudgetRejectCode::Ok) {
            return false;
        }
        if (!ownership_.track(caller->mod_id, [this](std::string_view id) { unregister_mod(id); }, 400)) {
            caller->budget().release(core::BudgetBucket::AudioPreloadSfx, 1);
            return false;
        }
        reserved = true;
    }
    try {
        provider_api_.preload_sfx(prov, owned.c_str());
        {
            std::lock_guard lock(sfx_resolver_mutex_);
            preloaded_sfx_.insert(owned);
            if (reserved && caller) preloaded_sfx_owners_.emplace(owned, caller);
        }
        return true;
    } catch (...) {
        if (reserved && caller) caller->budget().release(core::BudgetBucket::AudioPreloadSfx, 1);
        return false;
    }
}

bool FmodAudioService::set_sfx_volume(std::string_view path, float volume) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.set_sfx_volume || path.empty() || !std::isfinite(volume)) return false;
    std::string owned(path);
    try {
        provider_api_.set_sfx_volume(prov, owned.c_str(), std::clamp(volume, 0.0f, 4.0f));
        return true;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::set_active_bgm_rate(float rate) {
    if (!may_control_bgm()) return false;
    if (static_bgm_) {
        void* prov = resolve_audio_provider();
        if (!prov) return false;
        const bindings::AudioProviderView provider(prov, bindings_.get());
        void* ch = provider.bgm_channel_at(0);
        if (!ch) return false;
        return apply_channel_rate(ch, rate, source_rate());
    }
    void* grp = resolve_active_channel_group();
    if (!grp) return false;
    return apply_channel_rate(grp, rate, source_rate());
}

int32_t FmodAudioService::active_bgm_length_ms() {
    if (api_.sound_get_length && (gameplay_bgm_layout_verified_ || static_bgm_)) {
        if (void* prov = resolve_audio_provider()) {
            void* slot_sound = bindings::AudioProviderView(prov, bindings_.get()).bgm_sound_at(0);
            if (slot_sound) {
                uint32_t len = 0;
                if (api_.sound_get_length(slot_sound, &len, FmodApiTable::kTimeUnitMs) == 0 &&
                    len > 0 && len <= 0x7FFFFFFFu) {
                    return scale_ms(static_cast<int32_t>(len), source_rate());
                }
            }
        }
    }
    if (void* grp = resolve_active_channel_group()) {
        const int32_t len = song_length_ms(grp);
        if (len > 0) return scale_ms(len, source_rate());
    }
    return 0;
}

int32_t FmodAudioService::loaded_song_length_ms(std::string_view song_id) {
    if (song_id.empty() || !api_.sound_get_name || !api_.sound_get_length || !gameplay_bgm_layout_verified_) return 0;
    void* provider = resolve_audio_provider();
    if (!provider) return 0;
    const bindings::AudioProviderView pv(provider, bindings_.get());
    const size_t slot_count = pv.bgm_slot_count();
    if (slot_count == 0) return 0;

    const std::string prefix = "/" + std::string(song_id);
    for (size_t i = 0; i < slot_count; ++i) {
        void* sound = pv.bgm_sound_at(i);
        if (!sound) continue;
        std::array<char, 1024> buffer{};
        if (api_.sound_get_name(sound, buffer.data(), static_cast<int>(buffer.size())) != 0) continue;
        const auto end_of_name = std::find(buffer.begin(), buffer.end(), '\0');
        const std::string_view path(buffer.data(), static_cast<size_t>(end_of_name - buffer.begin()));
        if (path.find(prefix + "/") == std::string_view::npos &&
            path.find(prefix + "_") == std::string_view::npos) continue;
        uint32_t length = 0;
        if (api_.sound_get_length(sound, &length, FmodApiTable::kTimeUnitMs) == 0 && length <= INT32_MAX) {
            return scale_ms(static_cast<int32_t>(length), source_rate(static_cast<int>(i)));
        }
    }
    return 0;
}

void FmodAudioService::advance_fft_frame() noexcept {
    fft_frame_epoch_.fetch_add(1, std::memory_order_release);
}

void FmodAudioService::reset_dsp_clock_anchor() noexcept {
    std::lock_guard lock(dsp_clock_mutex_);
    dsp_anchor_valid_ = false;
    dsp_anchor_channel_ = nullptr;
    dsp_anchor_source_gen_ = 0;
    dsp_anchor_clock_ = 0;
    dsp_anchor_stream_ms_ = 0.0;
    dsp_anchor_output_rate_ = 0;
    dsp_anchor_rate_ = 1.0f;
}

void FmodAudioService::detach_fft_dsp_locked() noexcept {
    if (!fft_dsp_) return;
    void* dsp = fft_dsp_;
    void* target = fft_dsp_target_;
    const bool on_group = fft_dsp_on_group_;
    fft_dsp_ = nullptr;
    fft_dsp_target_ = nullptr;
    fft_dsp_on_group_ = false;
    fft_cache_valid_ = false;
    if (target) {
        if (on_group && api_.group_remove_dsp) {
            (void)api_.group_remove_dsp(target, dsp);
        } else if (!on_group && api_.channel_remove_dsp) {
            (void)api_.channel_remove_dsp(target, dsp);
        }
    }
    if (api_.dsp_release) {
        (void)api_.dsp_release(dsp);
    }
    fft_dsp_detach_count_.fetch_add(1, std::memory_order_relaxed);
    fft_dsp_live_count_.fetch_sub(1, std::memory_order_acq_rel);
}

void FmodAudioService::detach_fft_dsp() noexcept {
    std::lock_guard lock(fft_mutex_);
    detach_fft_dsp_locked();
}

void FmodAudioService::ensure_fft_dsp_attached_locked() noexcept {
    if (fft_leases_.empty()) return;
    if (fft_dsp_) return;
    if (!api_.system_create_dsp_by_type || !api_.dsp_get_parameter_data) return;

    void* group = resolve_active_channel_group();
    if (!group) group = cached_group_.load(std::memory_order_acquire);

    void* channel = cached_channel_.load(std::memory_order_acquire);
    if (!channel && group) {
        channel = resolve_channel(group);
    }
    if (!channel && (gameplay_bgm_layout_verified_ || static_bgm_)) {
        if (void* prov = resolve_audio_provider()) {
            channel = bindings::AudioProviderView(prov, bindings_.get()).bgm_channel_at(0);
        }
    }

    void* sys = nullptr;
    void* attach_target = nullptr;
    bool attach_on_group = false;

    if (group && api_.group_add_dsp && api_.group_remove_dsp) {
        if (api_.group_get_system_object) {
            (void)api_.group_get_system_object(group, &sys);
        }
        if (!sys && channel && api_.channel_get_system_object) {
            (void)api_.channel_get_system_object(channel, &sys);
        }
        if (sys) {
            attach_target = group;
            attach_on_group = true;
        }
    }
    if (!attach_target && channel && api_.channel_get_system_object &&
        api_.channel_add_dsp && api_.channel_remove_dsp) {
        if (api_.channel_get_system_object(channel, &sys) == 0 && sys) {
            attach_target = channel;
            attach_on_group = false;
        }
    }
    if (!sys || !attach_target) return;

    void* dsp = nullptr;
    if (api_.system_create_dsp_by_type(sys, kDspTypeFft, &dsp) != 0 || !dsp) return;

    if (api_.dsp_set_parameter_int) {
        (void)api_.dsp_set_parameter_int(dsp, kFftParamWindowSize, kFftWindowSize);
        (void)api_.dsp_set_parameter_int(dsp, kFftParamWindowType, kFftWindowTypeHanning);
    }

    const int rc = attach_on_group
                       ? api_.group_add_dsp(attach_target, 0, dsp)
                       : api_.channel_add_dsp(attach_target, 0, dsp);
    if (rc != 0) {
        if (api_.dsp_release) (void)api_.dsp_release(dsp);
        return;
    }

    fft_dsp_ = dsp;
    fft_dsp_target_ = attach_target;
    fft_dsp_on_group_ = attach_on_group;
    fft_cache_valid_ = false;
    fft_dsp_attach_count_.fetch_add(1, std::memory_order_relaxed);
    fft_dsp_live_count_.fetch_add(1, std::memory_order_acq_rel);
}

bool FmodAudioService::refresh_fft_spectrum_locked() noexcept {
    if (!fft_dsp_) {
        ensure_fft_dsp_attached_locked();
    }
    if (!fft_dsp_ || !api_.dsp_get_parameter_data) return false;

    void* raw_data = nullptr;
    uint32_t data_len = 0;
    const int rc = api_.dsp_get_parameter_data(
        fft_dsp_, kFftParamSpectrumData, &raw_data, &data_len, nullptr, 0);
    fft_fmod_pull_count_.fetch_add(1, std::memory_order_relaxed);
    if (rc != 0 || !raw_data || data_len < (2u * sizeof(int) + sizeof(float*))) {
        return false;
    }

    const auto* param = static_cast<const FmodDspParameterFft*>(raw_data);
    const int length = param->length;
    const int channels = param->numchannels;
    if (length <= 0 || channels <= 0) {
        fft_spectrum_.fill(0.0f);
        fft_cache_valid_ = true;
        return true;
    }

    const int capped_ch = std::min(channels, 32);
    const size_t nyquist = std::min<size_t>(
        kFftSpectrumBins,
        static_cast<size_t>(std::max(1, length / 2)));
    fft_spectrum_.fill(0.0f);

    int valid_channels = 0;
    for (int ch = 0; ch < capped_ch; ++ch) {
        const float* src = param->spectrum[ch];
        if (!src) continue;
        ++valid_channels;
        for (size_t i = 0; i < nyquist; ++i) {
            const float v = src[i];
            if (std::isfinite(v) && v > 0.0f) {
                fft_spectrum_[i] += v;
            }
        }
    }
    if (valid_channels > 1) {
        const float inv = 1.0f / static_cast<float>(valid_channels);
        for (size_t i = 0; i < nyquist; ++i) {
            fft_spectrum_[i] *= inv;
        }
    }
    fft_cache_valid_ = true;
    return true;
}

bool FmodAudioService::acquire_bgm_fft(std::string_view owner_mod_id, uint64_t* out_lease_id) {
    if (owner_mod_id.empty() || !out_lease_id) return false;
    *out_lease_id = 0;
    const auto caller = core::current_owner();
    if (caller && (!caller->active() || caller->mod_id != owner_mod_id)) return false;

    std::lock_guard lock(fft_mutex_);
    if (!ownership_.track(owner_mod_id, [this](std::string_view id) { unregister_mod(id); }, 400)) {
        return false;
    }
    const uint64_t id = next_fft_lease_id_++;
    fft_leases_.push_back(FftLease{id, std::string(owner_mod_id), caller});
    fft_lease_count_.store(fft_leases_.size(), std::memory_order_release);
    if (!test_fft_override_active_) {
        ensure_fft_dsp_attached_locked();
    }
    *out_lease_id = id;
    return true;
}

bool FmodAudioService::release_bgm_fft(std::string_view owner_mod_id, uint64_t lease_id) {
    if (lease_id == 0) return false;
    const auto caller = core::current_owner();
    std::lock_guard lock(fft_mutex_);
    for (auto it = fft_leases_.begin(); it != fft_leases_.end(); ++it) {
        if (it->id == lease_id) {
            if (!owner_mod_id.empty() && it->owner_mod_id != owner_mod_id) return false;
            if (caller && it->owner && it->owner != caller) return false;
            fft_leases_.erase(it);
            fft_lease_count_.store(fft_leases_.size(), std::memory_order_release);
            if (fft_leases_.empty()) {
                detach_fft_dsp_locked();
            }
            return true;
        }
    }
    return false;
}

bool FmodAudioService::sample_bgm_fft_band(int32_t band_min, int32_t band_max, float* out_amp) noexcept {
    if (!out_amp) return false;
    *out_amp = 0.0f;
    if (band_min > band_max) std::swap(band_min, band_max);
    const int32_t lo = std::clamp<int32_t>(band_min, 0, static_cast<int32_t>(kFftSpectrumBins - 1));
    const int32_t hi = std::clamp<int32_t>(band_max, 0, static_cast<int32_t>(kFftSpectrumBins - 1));

    std::lock_guard lock(fft_mutex_);
    if (fft_leases_.empty() && !test_fft_override_active_) {
        return false;
    }
    if (test_fft_override_active_) {
        double sum = 0.0;
        for (int32_t i = lo; i <= hi; ++i) {
            const float v = test_fft_spectrum_[static_cast<size_t>(i)];
            if (std::isfinite(v) && v > 0.0f) sum += static_cast<double>(v);
        }
        *out_amp = static_cast<float>(sum / static_cast<double>(hi - lo + 1));
        return true;
    }

    const uint64_t cur_epoch = fft_frame_epoch_.load(std::memory_order_acquire);
    const uint64_t cur_gen = source_generation();
    if (!fft_cache_valid_ || fft_cached_epoch_ != cur_epoch || fft_cached_source_gen_ != cur_gen) {
        if (!refresh_fft_spectrum_locked()) {
            return false;
        }
        fft_cached_epoch_ = cur_epoch;
        fft_cached_source_gen_ = cur_gen;
    }

    double sum = 0.0;
    for (int32_t i = lo; i <= hi; ++i) {
        sum += static_cast<double>(fft_spectrum_[static_cast<size_t>(i)]);
    }
    *out_amp = static_cast<float>(sum / static_cast<double>(hi - lo + 1));
    return true;
}

bool FmodAudioService::get_bgm_dsp_time_ms(double* out_time_ms) noexcept {
    if (!out_time_ms) return false;
    *out_time_ms = 0.0;
    {
        std::lock_guard lock(dsp_clock_mutex_);
        if (test_dsp_clock_ms_.has_value()) {
            *out_time_ms = *test_dsp_clock_ms_;
            return true;
        }
    }
    if (interrupted()) return false;

    const int active_slot = active_bgm_channel_.load(std::memory_order_acquire);
    const double src_rate = static_cast<double>(source_rate(active_slot));
    const float cur_rate = std::max(kMinPlaybackRate, effective_song_rate());
    const uint64_t cur_gen = source_generation();

    void* ch = cached_channel_.load(std::memory_order_acquire);
    if (!ch && (gameplay_bgm_layout_verified_ || static_bgm_) && active_slot >= 0) {
        if (void* prov = resolve_audio_provider()) {
            const bindings::AudioProviderView view(prov, bindings_.get());
            if (static_cast<size_t>(active_slot) < view.bgm_slot_count()) {
                ch = view.bgm_channel_at(static_cast<size_t>(active_slot));
            }
        }
    }
    if (!ch) {
        if (void* grp = resolve_active_channel_group()) {
            ch = resolve_channel(grp);
        }
    }

    if (ch && api_.channel_get_position) {
        uint32_t pos_u32 = 0;
        if (api_.channel_get_position(ch, &pos_u32, FmodApiTable::kTimeUnitMs) == 0 &&
            pos_u32 <= static_cast<uint32_t>(INT32_MAX)) {
            const double raw_stream_ms = static_cast<double>(pos_u32);
            bool paused = last_bgm_paused_.load(std::memory_order_acquire);
            if (api_.channel_control_get_paused) {
                bool native_paused = false;
                if (api_.channel_control_get_paused(ch, &native_paused) == 0) paused = native_paused;
            } else if (api_.channel_get_paused) {
                int p = 0;
                if (api_.channel_get_paused(ch, &p) == 0) paused = (p != 0);
            }

            if (api_.channel_get_dsp_clock && api_.channel_get_system_object && api_.system_get_software_format) {
                void* sys = nullptr;
                int output_rate = 0, speaker_mode = 0, speakers = 0;
                uint64_t local_clock = 0, parent_clock = 0;
                if (api_.channel_get_system_object(ch, &sys) == 0 && sys &&
                    api_.system_get_software_format(sys, &output_rate, &speaker_mode, &speakers) == 0 &&
                    output_rate > 0 &&
                    api_.channel_get_dsp_clock(ch, &local_clock, &parent_clock) == 0) {
                    const uint64_t clock_now = local_clock != 0 ? local_clock : parent_clock;
                    std::lock_guard lock(dsp_clock_mutex_);
                    const bool rate_changed = std::fabs(cur_rate - dsp_anchor_rate_) > 1e-4f;
                    const bool reanchor = !dsp_anchor_valid_ ||
                                          dsp_anchor_channel_ != ch ||
                                          dsp_anchor_source_gen_ != cur_gen ||
                                          dsp_anchor_output_rate_ != output_rate ||
                                          rate_changed ||
                                          paused ||
                                          clock_now < dsp_anchor_clock_;
                    if (reanchor) {
                        dsp_anchor_valid_ = true;
                        dsp_anchor_channel_ = ch;
                        dsp_anchor_source_gen_ = cur_gen;
                        dsp_anchor_clock_ = clock_now;
                        dsp_anchor_stream_ms_ = raw_stream_ms;
                        dsp_anchor_output_rate_ = output_rate;
                        dsp_anchor_rate_ = cur_rate;
                        *out_time_ms = raw_stream_ms * src_rate;
                        return true;
                    }
                    const double delta_out_ms =
                        static_cast<double>(clock_now - dsp_anchor_clock_) * 1000.0 /
                        static_cast<double>(output_rate);
                    const double dsp_rate = static_cast<double>(cur_rate) / src_rate;
                    const double predicted_stream_ms = dsp_anchor_stream_ms_ + delta_out_ms * dsp_rate;
                    if (std::fabs(predicted_stream_ms - raw_stream_ms) > 25.0) {
                        // Seek / jump discontinuity detected: snap anchor immediately.
                        dsp_anchor_clock_ = clock_now;
                        dsp_anchor_stream_ms_ = raw_stream_ms;
                        *out_time_ms = raw_stream_ms * src_rate;
                        return true;
                    }
                    *out_time_ms = predicted_stream_ms * src_rate;
                    return true;
                }
            }
            *out_time_ms = raw_stream_ms * src_rate;
            return true;
        }
    }

    if (provider_api_.get_bgm_position && resolve_bgm_provider(active_slot)) {
        *out_time_ms = static_cast<double>(get_bgm_position(active_slot));
        return true;
    }
    return false;
}

void FmodAudioService::set_test_fft_spectrum(const float* bins, size_t count) {
    std::lock_guard lock(fft_mutex_);
    test_fft_spectrum_.fill(0.0f);
    if (bins && count > 0) {
        const size_t n = std::min(count, kFftSpectrumBins);
        std::memcpy(test_fft_spectrum_.data(), bins, n * sizeof(float));
    }
    test_fft_override_active_ = true;
}

void FmodAudioService::clear_test_fft_spectrum() {
    std::lock_guard lock(fft_mutex_);
    test_fft_override_active_ = false;
    test_fft_spectrum_.fill(0.0f);
}

void FmodAudioService::set_test_dsp_clock_ms(std::optional<double> time_ms) noexcept {
    std::lock_guard lock(dsp_clock_mutex_);
    test_dsp_clock_ms_ = time_ms;
}

} // namespace ark::runtime
