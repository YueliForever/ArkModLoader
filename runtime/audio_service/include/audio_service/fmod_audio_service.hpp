#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "audio_service/audio_port.hpp"
#include "game/views/memory_view.hpp"

namespace ark::runtime {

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
    void (*set_sfx_volume)(void* self, const char* path, float vol) = nullptr;
    void* (*preload_sfx_internal)(void* self, const char* path) = nullptr;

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
    int (*channel_add_dsp)(void* channel, int index, void* dsp) = nullptr;

    [[nodiscard]] bool basic_ready() const noexcept {
        return channel_set_frequency && channel_get_frequency &&
               channel_set_position && channel_get_position &&
               channel_set_paused && channel_get_paused;
    }
};

/**
 * Cross-platform FMOD BGM & AudioProvider controller (rate, seek, A-B loop sync, preview/BGM/SFX).
 *
 * Automatically unwraps the provider's FMOD_CHANNELGROUP*
 * to its underlying FMOD_CHANNEL* via FMOD_ChannelGroup_GetChannel, and resolves the live
 * AudioProvider* singleton via GameManager (+0x10 AudioManager -> +0x2C0 AudioProvider).
 */
class FmodAudioService : public IAudioPort {
public:
    using SymbolLookupFn = std::function<void*(const char* symbol_name)>;

    explicit FmodAudioService(core::ILogger* logger = nullptr);
    ~FmodAudioService() override;

    bool resolve_from_loader(const SymbolLookupFn& lookup);
    bool bind_game_image(const core::IBinaryImage& image);
    bool install_provider_hooks(core::NativeHookRegistry& registry);
    void uninstall_provider_hooks();
    [[nodiscard]] bool provider_hooks_installed() const noexcept {
        return load_bgm_hook_ != 0 || play_bgm_hook_ != 0 || preload_sfx_internal_hook_ != 0;
    }
    [[nodiscard]] bool sfx_hook_installed() const noexcept { return preload_sfx_internal_hook_ != 0; }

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
    [[nodiscard]] bool provider_ready() const noexcept override { return provider_api_.bgm_ready() || provider_api_.sfx_ready(); }
    [[nodiscard]] bool is_song_audio_active() const noexcept { return song_audio_active_.load(std::memory_order_acquire); }
    [[nodiscard]] static bool is_song_audio_path(std::string_view path) noexcept;

    /* Resolves live AudioProvider* via override, hooked provider capture, or GameManager -> AudioManager -> +0x2C0. */
    [[nodiscard]] void* resolve_audio_provider() const noexcept;
    [[nodiscard]] void* resolve_active_channel_group() const noexcept;

    /**
     * Resets cached base sample frequency & resolved channel handle when loading a new track.
     */
    void forget_song() override;
    void set_pitch_preserve(bool enabled) noexcept override;
    [[nodiscard]] bool pitch_preserve() const noexcept { return pitch_preserve_.load(std::memory_order_acquire); }
    void set_desired_song_rate(float rate) override;
    bool sync_active_song_rate();
    void on_load_bgm_post(void* provider, const char* path, int slot);
    void on_play_bgm_post(void* provider, bool loop, int start_ms, int slot);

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
    bool play_sfx_file(std::string_view path, bool loop = false, float volume = 1.0f) override;
    bool stop_sfx_file(std::string_view path) override;
    bool preload_sfx_file(std::string_view path) override;
    bool set_sfx_volume(std::string_view path, float volume);
    bool set_active_bgm_rate(float rate);
    [[nodiscard]] int32_t active_bgm_length_ms();
    [[nodiscard]] int32_t loaded_song_length_ms(std::string_view song_id);

private:
    struct DetourSlots;
    void invalidate_channel();
    void ensure_symbols_resolved();
    bool apply_pitch_dsp_if_enabled(void* channel, float rate);

    core::ILogger* logger_ = nullptr;
    core::NativeHookRegistry* registry_ = nullptr;
    uint64_t load_bgm_hook_ = 0;
    uint64_t play_bgm_hook_ = 0;
    uint64_t preload_sfx_internal_hook_ = 0;
    std::unique_ptr<DetourSlots> slots_;
    FmodApiTable api_{};
    AudioProviderApiTable provider_api_{};
    bool gameplay_bgm_layout_verified_ = false;
    bool baseline_provider_layout_ = false;
    bindings::BindingsHolder bindings_{};
    const core::IBinaryImage* image_ = nullptr;
    std::atomic<uintptr_t> image_base_{0};
    std::atomic<void*> provider_override_{nullptr};
    std::atomic<void*> live_provider_{nullptr};
    std::atomic<bool> song_audio_active_{false};
    std::atomic<float> desired_song_rate_{1.0f};
    std::atomic<bool> pitch_preserve_{false};

    std::atomic<void*> cached_group_{nullptr};
    std::atomic<void*> cached_channel_{nullptr};
    std::atomic<float> base_frequency_{0.0f};
    std::atomic<float> applied_rate_{-1.0f};
    std::atomic<void*> pitch_dsp_channel_{nullptr};
    std::atomic<void*> pitch_dsp_{nullptr};
    std::atomic<int> diag_rate_logs_{0};
    std::atomic<int> diag_load_logs_{0};
    mutable std::atomic<int> diag_sfx_rewrite_logs_{0};

    struct SfxResolverEntry {
        uint64_t id = 0;
        std::string owner_mod_id;
        int32_t priority = 0;
        SfxPathResolverFn fn;
    };
    mutable std::mutex sfx_resolver_mutex_;
    std::vector<SfxResolverEntry> sfx_resolvers_;
    std::unordered_set<std::string> preloaded_sfx_;
    uint64_t next_sfx_resolver_id_ = 1;
};

} // namespace ark::runtime
