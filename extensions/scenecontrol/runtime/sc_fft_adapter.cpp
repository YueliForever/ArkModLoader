#include "sc_fft_adapter.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ark_scenecontrol_ext {

namespace {

uint32_t float_bits(float v) noexcept {
    uint32_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

} // namespace

ScFftAdapter::~ScFftAdapter() {
    teardown();
}

void ScFftAdapter::bind_host_api(const ArkModContext* ctx, const ArkAudioAPI* audio_api) noexcept {
    if (audio_api_ != audio_api || ctx_ != ctx) {
        release_lease();
    }
    ctx_ = ctx;
    audio_api_ = audio_api;
    if (requires_fft_ && lease_id_ == 0u) {
        try_acquire_lease();
    }
}

bool ScFftAdapter::has_audio_fft_api() const noexcept {
    return ctx_ != nullptr && audio_api_ != nullptr &&
           ARK_API_HAS_FIELD(audio_api_, ArkAudioAPI, sample_bgm_fft_band) &&
           audio_api_->acquire_bgm_fft != nullptr &&
           audio_api_->release_bgm_fft != nullptr &&
           audio_api_->sample_bgm_fft_band != nullptr;
}

void ScFftAdapter::try_acquire_lease() noexcept {
    if (!requires_fft_ || lease_id_ != 0u || !has_audio_fft_api()) return;
    uint64_t lid = 0u;
    if (audio_api_->acquire_bgm_fft(ctx_, &lid) == ARK_AUDIO_OK && lid != 0u) {
        lease_id_ = lid;
    }
}

void ScFftAdapter::release_lease() noexcept {
    if (lease_id_ == 0u) return;
    const uint64_t lid = lease_id_;
    lease_id_ = 0u;
    if (ctx_ && audio_api_ &&
        ARK_API_HAS_FIELD(audio_api_, ArkAudioAPI, release_bgm_fft) &&
        audio_api_->release_bgm_fft) {
        (void)audio_api_->release_bgm_fft(ctx_, lid);
    }
}

bool ScFftAdapter::bind_graph(const ark_scenecontrol::ScGraph* graph) noexcept {
    teardown();
    if (!graph) return false;
    requires_fft_ = (graph->required_context() & ark_scenecontrol::SC_CTX_FFT) != 0u;
    if (!requires_fft_) {
        return false; // Zero DSP attachment when the chart does not use Channel.FFT!
    }
    try_acquire_lease();
    return true;
}

void ScFftAdapter::reset_smoothing() noexcept {
    for (size_t i = 0u; i < slot_count_; ++i) {
        slots_[i].smoothed_amp = 0.0f;
        slots_[i].last_timing_ms = -1e18;
        slots_[i].initialized = false;
    }
}

void ScFftAdapter::teardown() noexcept {
    release_lease();
    requires_fft_ = false;
    for (size_t i = 0u; i < slot_count_; ++i) {
        slots_[i] = SmoothSlot{};
    }
    slot_count_ = 0u;
}

bool ScFftAdapter::query_bgm_dsp_time_ms(double* out_time_ms) const noexcept {
    if (!out_time_ms || !ctx_ || !audio_api_ ||
        !ARK_API_HAS_FIELD(audio_api_, ArkAudioAPI, get_bgm_dsp_time_ms) ||
        !audio_api_->get_bgm_dsp_time_ms) {
        return false;
    }
    return audio_api_->get_bgm_dsp_time_ms(ctx_, out_time_ms) == ARK_AUDIO_OK;
}

ScFftAdapter::SmoothSlot* ScFftAdapter::find_or_claim_slot(int32_t band_min,
                                                           int32_t band_max,
                                                           float smooth) noexcept {
    const uint32_t sb = float_bits(smooth);
    for (size_t i = 0u; i < slot_count_; ++i) {
        auto& s = slots_[i];
        if (s.in_use && s.band_min == band_min && s.band_max == band_max && s.smooth_bits == sb) {
            return &s;
        }
    }
    if (slot_count_ < kMaxSmoothingSlots) {
        auto& s = slots_[slot_count_++];
        s.in_use = true;
        s.band_min = band_min;
        s.band_max = band_max;
        s.smooth_bits = sb;
        s.smoothed_amp = 0.0f;
        s.last_timing_ms = -1e18;
        s.initialized = false;
        return &s;
    }
    return nullptr;
}

double ScFftAdapter::eval_fft_channel(int32_t band_min,
                                      int32_t band_max,
                                      double min_v,
                                      double max_v,
                                      double smoothness,
                                      double scalar,
                                      double timing_ms) noexcept {
    if (!std::isfinite(min_v)) min_v = 0.0;
    if (!std::isfinite(max_v)) max_v = min_v;
    if (!std::isfinite(scalar)) scalar = 0.0;

    if (band_min > band_max) std::swap(band_min, band_max);
    band_min = std::clamp<int32_t>(band_min, 0, 255);
    band_max = std::clamp<int32_t>(band_max, 0, 255);
    const float smooth = std::clamp(
        std::isfinite(smoothness) ? static_cast<float>(smoothness) : 0.0f,
        0.0f, 1.0f);

    if (requires_fft_ && lease_id_ == 0u) {
        try_acquire_lease();
    }

    float raw_amp = 0.0f;
    bool sampled = false;
    if (has_audio_fft_api()) {
        sampled = (audio_api_->sample_bgm_fft_band(ctx_, band_min, band_max, &raw_amp) == ARK_AUDIO_OK);
        if (!sampled || !std::isfinite(raw_amp) || raw_amp < 0.0f) {
            raw_amp = 0.0f;
        }
    }

    float amp = raw_amp;
    if (SmoothSlot* slot = find_or_claim_slot(band_min, band_max, smooth)) {
        if (!slot->initialized || timing_ms != slot->last_timing_ms) {
            slot->smoothed_amp = (raw_amp * (1.0f - smooth)) + (slot->smoothed_amp * smooth);
            slot->last_timing_ms = timing_ms;
            slot->initialized = true;
        }
        amp = slot->smoothed_amp;
    } else {
        amp = raw_amp * (1.0f - smooth);
    }

    const double scaled_amp = static_cast<double>(amp) * scalar;
    const double mapped = min_v + (max_v - min_v) * scaled_amp;
    const double lo = std::min(min_v, max_v);
    const double hi = std::max(min_v, max_v);
    if (!std::isfinite(mapped)) return min_v;
    return std::clamp(mapped, lo, hi);
}

double ScFftAdapter::sc_context_fft_callback(void* userdata,
                                             int32_t band_min,
                                             int32_t band_max,
                                             double min_v,
                                             double max_v,
                                             double smoothness,
                                             double scalar,
                                             double timing_ms) noexcept {
    auto* self = static_cast<ScFftAdapter*>(userdata);
    if (!self) return std::isfinite(min_v) ? min_v : 0.0;
    return self->eval_fft_channel(band_min, band_max, min_v, max_v, smoothness, scalar, timing_ms);
}

} // namespace ark_scenecontrol_ext
