#pragma once

#include <array>
#include <cstdint>

#include "ark_audio_api.h"
#include "../core/sc_graph.hpp"

namespace ark_scenecontrol_ext {

/**
 * Extension-side adapter bridging `ScContext::fft_at` and sub-ms audio DSP time to
 * `ArkAudioAPI` v1.1 (`acquire_bgm_fft` / `release_bgm_fft` / `sample_bgm_fft_band` /
 * `get_bgm_dsp_time_ms`).
 *
 * Strictly zero heap allocations on the 120Hz frame path:
 *  - Only acquires an FMOD FFT DSP lease when the active `ScGraph` declares `SC_CTX_FFT`.
 *  - Pre-allocates fixed smoothing slots so arbitrary FFT channel nodes smooth per-timing
 *    identically to `ArcCreate/Assets/Scripts/Gameplay/Scenecontrol/Channels/EffectChannels/FFTChannel.cs`.
 *  - Releases the FFT lease deterministically on graph clear, teardown, or shutdown.
 */
class ScFftAdapter final {
public:
    static constexpr size_t kMaxSmoothingSlots = 64u;

    ScFftAdapter() = default;
    ~ScFftAdapter();

    ScFftAdapter(const ScFftAdapter&) = delete;
    ScFftAdapter& operator=(const ScFftAdapter&) = delete;

    void bind_host_api(const ArkModContext* ctx, const ArkAudioAPI* audio_api) noexcept;

    /**
     * Binds a loaded `ScGraph`. Acquires a BGM FFT lease ONLY if
     * `(graph->required_context() & SC_CTX_FFT) != 0u`.
     */
    bool bind_graph(const ark_scenecontrol::ScGraph* graph) noexcept;

    /** Resets per-channel EMA smoothing state (called on seek/rewind discontinuity). */
    void reset_smoothing() noexcept;

    /** Releases the active FFT lease and resets state cleanly. */
    void teardown() noexcept;
    void reset_all() noexcept { teardown(); }

    [[nodiscard]] bool requires_fft() const noexcept { return requires_fft_; }
    [[nodiscard]] bool lease_active() const noexcept { return lease_id_ != 0u; }
    [[nodiscard]] uint64_t lease_id() const noexcept { return lease_id_; }
    [[nodiscard]] bool has_audio_fft_api() const noexcept;

    /**
     * Queries sub-millisecond smoothed BGM playback time via `ArkAudioAPI::get_bgm_dsp_time_ms`.
     * Returns false if unavailable or if `ArkAudioAPI` predates v1.1.
     */
    [[nodiscard]] bool query_bgm_dsp_time_ms(double* out_time_ms) const noexcept;

    /**
     * Evaluates a single `Channel.FFT` sample aligned to ArcCreate's `FFTChannel.cs`:
     *  - Clamps & normalizes `band_min`/`band_max` to `[0, 255]` (swapping if inverted).
     *  - Clamps `smoothness` to `[0, 1]` and applies per-timing EMA smoothing once per timing step.
     *  - Multiplies smoothed band average by `scalar` (which is already pre-scaled by
     *    `pow(256, 0.58) * 4` in both Lua compilation and `.sc.json` serialization).
     *  - Maps linearly from `min_v` to `max_v` and clamps within `[min(min_v, max_v), max(min_v, max_v)]`.
     */
    [[nodiscard]] double eval_fft_channel(int32_t band_min,
                                          int32_t band_max,
                                          double min_v,
                                          double max_v,
                                          double smoothness,
                                          double scalar,
                                          double timing_ms) noexcept;

    /** Static callback compatible with `ark_scenecontrol::ScContext::fft_at`. */
    static double sc_context_fft_callback(void* userdata,
                                          int32_t band_min,
                                          int32_t band_max,
                                          double min_v,
                                          double max_v,
                                          double smoothness,
                                          double scalar,
                                          double timing_ms) noexcept;

private:
    struct SmoothSlot {
        bool in_use = false;
        int32_t band_min = 0;
        int32_t band_max = 0;
        uint32_t smooth_bits = 0;
        float smoothed_amp = 0.0f;
        double last_timing_ms = -1e18;
        bool initialized = false;
    };

    void try_acquire_lease() noexcept;
    void release_lease() noexcept;
    SmoothSlot* find_or_claim_slot(int32_t band_min, int32_t band_max, float smooth) noexcept;

    const ArkModContext* ctx_ = nullptr;
    const ArkAudioAPI* audio_api_ = nullptr;
    bool requires_fft_ = false;
    uint64_t lease_id_ = 0u;
    std::array<SmoothSlot, kMaxSmoothingSlots> slots_{};
    size_t slot_count_ = 0u;
};

} // namespace ark_scenecontrol_ext
