#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <climits>

namespace ark::runtime::audio_detail {

inline bool& in_sfx_resolver_flag() noexcept {
    static thread_local bool flag = false;
    return flag;
}

inline bool& in_sdk_bgm_call_flag() noexcept {
    static thread_local bool flag = false;
    return flag;
}

struct SdkBgmCallGuard {
    bool prev;
    SdkBgmCallGuard() noexcept : prev(in_sdk_bgm_call_flag()) { in_sdk_bgm_call_flag() = true; }
    ~SdkBgmCallGuard() noexcept { in_sdk_bgm_call_flag() = prev; }
};

inline constexpr int kDspTypePitchShift = 13; // FMOD_DSP_TYPE_PITCHSHIFT
inline constexpr int kPitchShiftPitch = 0;    // FMOD_DSP_PITCHSHIFT_PITCH
inline constexpr int kPitchShiftFftParam = 1; // FMOD_DSP_PITCHSHIFT_FFTSIZE
inline constexpr float kPitchShiftFftSize = 2048.0f;
inline constexpr int kDspTypeFft = 26;          // FMOD_DSP_TYPE_FFT (verified on Android/iOS FMOD 2.x)
inline constexpr int kFftParamWindowSize = 0;   // FMOD_DSP_FFT_WINDOWSIZE
inline constexpr int kFftParamWindowType = 1;   // FMOD_DSP_FFT_WINDOWTYPE
inline constexpr int kFftParamSpectrumData = 2; // FMOD_DSP_FFT_SPECTRUMDATA
inline constexpr int kFftWindowTypeHanning = 3; // FMOD_DSP_FFT_WINDOW_HANNING
inline constexpr int kFftWindowSize = 1024;     // 512 positive frequency bins (bins 0..255 align with ArcCreate)

struct FmodDspParameterFft {
    int length = 0;
    int numchannels = 0;
    float* spectrum[32]{};
};
inline constexpr uint32_t kFmodModeOpenOnly = 0x00000800u;
inline constexpr uint32_t kFmodModeCreateStream = 0x00000080u;
inline constexpr size_t kWaveformLruCapacity = 32u;

inline int32_t scale_ms(int32_t ms, double ratio) noexcept {
    if (ms <= 0 || ratio == 1.0) return ms;
    return static_cast<int32_t>(std::llround(std::min(ms * ratio, static_cast<double>(INT32_MAX))));
}

inline int64_t monotonic_now_ms() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

inline uint16_t read_u16_le(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t read_u32_le(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

} // namespace ark::runtime::audio_detail
