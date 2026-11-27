#include "audio_service/fmod_audio_service.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>

#include "ark/core/trampoline_slot_pool.hpp"
#include "game/platform_bindings.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace {

template <typename Fn>
Fn lookup_fn(const FmodAudioService::SymbolLookupFn& lookup, const char* name) {
    return reinterpret_cast<Fn>(lookup ? lookup(name) : nullptr);
}

using LoadBgmHookFn = void (*)(void* self, const char* path, int slot);
using PlayBgmHookFn = void (*)(void* self, bool loop, int start_ms, int slot);
using PreloadSfxInternalHookFn = void* (*)(void* self, const char* path);

bool& in_sfx_resolver_flag() noexcept {
    static thread_local bool flag = false;
    return flag;
}

constexpr int kDspTypePitchShift = 13; // FMOD_DSP_TYPE_PITCHSHIFT
constexpr int kPitchShiftPitch = 0;    // FMOD_DSP_PITCHSHIFT_PITCH
constexpr int kPitchShiftFftParam = 1; // FMOD_DSP_PITCHSHIFT_FFTSIZE
constexpr float kPitchShiftFftSize = 2048.0f;

} // namespace

struct FmodAudioService::DetourSlots {
    struct LoadBgmTag {
        using Service = FmodAudioService;
        static void invoke(FmodAudioService* svc, LoadBgmHookFn fn, void* self, const char* path, int slot) {
            if (fn) fn(self, path, slot);
            if (svc) svc->on_load_bgm_post(self, path, slot);
        }
    };
    struct PlayBgmTag {
        using Service = FmodAudioService;
        static void invoke(FmodAudioService* svc, PlayBgmHookFn fn, void* self, bool loop, int start_ms, int slot) {
            if (fn) fn(self, loop, start_ms, slot);
            if (svc) svc->on_play_bgm_post(self, loop, start_ms, slot);
        }
    };
    struct PreloadSfxTag {
        using Service = FmodAudioService;
        static void* invoke(FmodAudioService* svc, PreloadSfxInternalHookFn fn, void* self, const char* path) {
            if (!fn) return nullptr;
            if (!in_sfx_resolver_flag() && path && path[0] != '\0' && svc) {
                struct Guard {
                    bool prev;
                    Guard() noexcept : prev(in_sfx_resolver_flag()) { in_sfx_resolver_flag() = true; }
                    ~Guard() noexcept { in_sfx_resolver_flag() = prev; }
                } guard;
                const std::string resolved = svc->resolve_sfx_path(path);
                if (!resolved.empty() && resolved != path) {
                    return fn(self, resolved.c_str());
                }
            }
            return fn(self, path);
        }
    };

    using LoadBgmPool = core::TrampolineSlotPool<LoadBgmTag, void(void*, const char*, int), 8>;
    using PlayBgmPool = core::TrampolineSlotPool<PlayBgmTag, void(void*, bool, int, int), 8>;
    using PreloadSfxPool = core::TrampolineSlotPool<PreloadSfxTag, void*(void*, const char*), 8>;

    LoadBgmPool::Lease load_bgm_lease;
    PlayBgmPool::Lease play_bgm_lease;
    PreloadSfxPool::Lease preload_sfx_lease;
};

FmodAudioService::FmodAudioService(core::ILogger* logger)
    : logger_(logger), slots_(std::make_unique<DetourSlots>()) {}

FmodAudioService::~FmodAudioService() {
    uninstall_provider_hooks();
}

bool FmodAudioService::resolve_from_loader(const SymbolLookupFn& lookup) {
    FmodApiTable t{};
    t.channel_set_frequency     = lookup_fn<decltype(t.channel_set_frequency)>(lookup, "FMOD_Channel_SetFrequency");
    t.channel_get_frequency     = lookup_fn<decltype(t.channel_get_frequency)>(lookup, "FMOD_Channel_GetFrequency");
    t.channel_set_position      = lookup_fn<decltype(t.channel_set_position)>(lookup, "FMOD_Channel_SetPosition");
    t.channel_get_position      = lookup_fn<decltype(t.channel_get_position)>(lookup, "FMOD_Channel_GetPosition");
    t.channel_set_paused        = lookup_fn<decltype(t.channel_set_paused)>(lookup, "FMOD_Channel_SetPaused");
    t.channel_get_paused        = lookup_fn<decltype(t.channel_get_paused)>(lookup, "FMOD_Channel_GetPaused");
    t.channel_is_playing        = lookup_fn<decltype(t.channel_is_playing)>(lookup, "FMOD_Channel_IsPlaying");
    t.channel_get_current_sound = lookup_fn<decltype(t.channel_get_current_sound)>(lookup, "FMOD_Channel_GetCurrentSound");
    t.sound_get_length          = lookup_fn<decltype(t.sound_get_length)>(lookup, "FMOD_Sound_GetLength");
    t.sound_get_name            = lookup_fn<decltype(t.sound_get_name)>(lookup, "FMOD_Sound_GetName");
    t.sound_get_defaults        = lookup_fn<decltype(t.sound_get_defaults)>(lookup, "FMOD_Sound_GetDefaults");
    t.group_get_num_channels    = lookup_fn<decltype(t.group_get_num_channels)>(lookup, "FMOD_ChannelGroup_GetNumChannels");
    t.group_get_channel         = lookup_fn<decltype(t.group_get_channel)>(lookup, "FMOD_ChannelGroup_GetChannel");
    t.channel_get_system_object = lookup_fn<decltype(t.channel_get_system_object)>(lookup, "FMOD_Channel_GetSystemObject");
    t.system_create_dsp_by_type = lookup_fn<decltype(t.system_create_dsp_by_type)>(lookup, "FMOD_System_CreateDSPByType");
    t.dsp_set_parameter_float   = lookup_fn<decltype(t.dsp_set_parameter_float)>(lookup, "FMOD_DSP_SetParameterFloat");
    t.channel_add_dsp           = lookup_fn<decltype(t.channel_add_dsp)>(lookup, "FMOD_Channel_AddDSP");

    api_ = t;
    if (logger_) {
        logger_->log(api_.basic_ready() ? ARK_LOG_INFO : ARK_LOG_WARN, "FmodAudio",
                     api_.basic_ready()
                         ? "Resolved FMOD C API symbols (ChannelGroup unwrap + pitch DSP supported)"
                         : "Incomplete FMOD C API exports; audio rate/seek disabled");
    }
    return api_.basic_ready();
}

void FmodAudioService::bind_api_table(const FmodApiTable& table) {
    api_ = table;
    forget_song();
}

void FmodAudioService::bind_provider_table(const AudioProviderApiTable& table, bool gameplay_bgm_layout_verified) {
    provider_api_ = table;
    gameplay_bgm_layout_verified_ = gameplay_bgm_layout_verified;
}

bool FmodAudioService::bind_game_image(const core::IBinaryImage& image) {
    image_ = &image;
    bindings_.set_from_image(image);
    image_base_.store(bindings::has_baseline_game_layout(image) ? image.base_address() : 0,
                      std::memory_order_release);
    ensure_symbols_resolved();
    return ready();
}

void FmodAudioService::set_provider_override(void* audio_provider_ptr) noexcept {
    provider_override_.store(audio_provider_ptr, std::memory_order_release);
}

bool FmodAudioService::install_provider_hooks(core::NativeHookRegistry& registry) {
    if (load_bgm_hook_ != 0 && play_bgm_hook_ != 0 && preload_sfx_internal_hook_ != 0) return true;
    ensure_symbols_resolved();
    if (!registry.is_inline_hooking_available()) return false;
    if (!provider_api_.load_bgm && !provider_api_.play_bgm && !provider_api_.preload_sfx_internal) return false;

    registry_ = &registry;

    ArkHookResult res{};
    if (!load_bgm_hook_ && provider_api_.load_bgm) {
        if (auto lease = DetourSlots::LoadBgmPool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio",
                                                   reinterpret_cast<uintptr_t>(provider_api_.load_bgm),
                                                   /*is_rva=*/false, nullptr,
                                                   lease.fn_ptr(), 100, &res)) {
            load_bgm_hook_ = res.handle;
            lease.bind_next(res.next_fn_slot);
            slots_->load_bgm_lease = std::move(lease);
        }
    }
    res = {};
    if (!play_bgm_hook_ && provider_api_.play_bgm) {
        if (auto lease = DetourSlots::PlayBgmPool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio",
                                                   reinterpret_cast<uintptr_t>(provider_api_.play_bgm),
                                                   /*is_rva=*/false, nullptr,
                                                   lease.fn_ptr(), 100, &res)) {
            play_bgm_hook_ = res.handle;
            lease.bind_next(res.next_fn_slot);
            slots_->play_bgm_lease = std::move(lease);
        }
    }
    res = {};
    if (!preload_sfx_internal_hook_ && provider_api_.preload_sfx_internal) {
        if (auto lease = DetourSlots::PreloadSfxPool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio",
                                                   reinterpret_cast<uintptr_t>(provider_api_.preload_sfx_internal),
                                                   /*is_rva=*/false, nullptr,
                                                   lease.fn_ptr(), 100, &res)) {
            preload_sfx_internal_hook_ = res.handle;
            lease.bind_next(res.next_fn_slot);
            slots_->preload_sfx_lease = std::move(lease);
        }
    }

    if (logger_) {
        logger_->log(provider_hooks_installed() ? ARK_LOG_INFO : ARK_LOG_WARN, "FmodAudio",
                     "Installed audio provider lifecycle hooks: loadBGM=" +
                         std::string(load_bgm_hook_ ? "1" : "0") +
                         " playBGM=" + (play_bgm_hook_ ? "1" : "0") +
                         " preloadSFXInternal=" + (preload_sfx_internal_hook_ ? "1" : "0"));
    }
    return provider_hooks_installed();
}

void FmodAudioService::uninstall_provider_hooks() {
    if (registry_) {
        if (load_bgm_hook_) registry_->unhook(load_bgm_hook_, "ark:fmod_audio");
        if (play_bgm_hook_) registry_->unhook(play_bgm_hook_, "ark:fmod_audio");
        if (preload_sfx_internal_hook_) registry_->unhook(preload_sfx_internal_hook_, "ark:fmod_audio");
    }
    load_bgm_hook_ = 0;
    play_bgm_hook_ = 0;
    preload_sfx_internal_hook_ = 0;
    registry_ = nullptr;
    if (slots_) {
        slots_->load_bgm_lease.release();
        slots_->play_bgm_lease.release();
        slots_->preload_sfx_lease.release();
    }
}

uint64_t FmodAudioService::add_sfx_path_resolver(std::string_view owner_mod_id,
                                                 SfxPathResolverFn resolver,
                                                 int32_t priority) {
    if (!resolver) return 0;
    std::lock_guard lock(sfx_resolver_mutex_);
    const uint64_t id = next_sfx_resolver_id_++;
    sfx_resolvers_.push_back(SfxResolverEntry{id, std::string(owner_mod_id), priority, std::move(resolver)});
    std::stable_sort(sfx_resolvers_.begin(), sfx_resolvers_.end(),
                     [](const SfxResolverEntry& a, const SfxResolverEntry& b) {
                         return a.priority > b.priority;
                     });
    return id;
}

bool FmodAudioService::remove_sfx_path_resolver(uint64_t resolver_id) {
    if (resolver_id == 0) return false;
    std::lock_guard lock(sfx_resolver_mutex_);
    const size_t before = sfx_resolvers_.size();
    sfx_resolvers_.erase(
        std::remove_if(sfx_resolvers_.begin(), sfx_resolvers_.end(),
                       [resolver_id](const SfxResolverEntry& e) { return e.id == resolver_id; }),
        sfx_resolvers_.end());
    return sfx_resolvers_.size() != before;
}

size_t FmodAudioService::unregister_mod(std::string_view owner_mod_id) {
    if (owner_mod_id.empty()) return 0;
    std::lock_guard lock(sfx_resolver_mutex_);
    const size_t before = sfx_resolvers_.size();
    sfx_resolvers_.erase(
        std::remove_if(sfx_resolvers_.begin(), sfx_resolvers_.end(),
                       [owner_mod_id](const SfxResolverEntry& e) { return e.owner_mod_id == owner_mod_id; }),
        sfx_resolvers_.end());
    return before - sfx_resolvers_.size();
}

std::string FmodAudioService::resolve_sfx_path(std::string_view raw_path) const {
    if (raw_path.empty()) return {};
    std::vector<SfxResolverEntry> snap;
    {
        std::lock_guard lock(sfx_resolver_mutex_);
        if (sfx_resolvers_.empty()) return std::string(raw_path);
        snap = sfx_resolvers_;
    }
    std::string current(raw_path);
    for (const auto& entry : snap) {
        if (!entry.fn) continue;
        if (auto next = entry.fn(current); next && !next->empty()) {
            if (*next != current && logger_ &&
                diag_sfx_rewrite_logs_.fetch_add(1, std::memory_order_relaxed) < 24) {
                logger_->log(ARK_LOG_INFO, "FmodAudio",
                             "SFX resolver (" + entry.owner_mod_id + "): '" + current + "' -> '" + *next + "'");
            }
            current = std::move(*next);
            break;
        }
    }
    return current;
}

bool FmodAudioService::is_song_audio_path(std::string_view path) noexcept {
    if (path.empty()) return false;
    if (path.find("audio/bgm") != std::string_view::npos ||
        path.find("preview.") != std::string_view::npos) {
        return false;
    }
    return path.starts_with("songs/") ||
           path.starts_with("cb/") ||
           path.find("/cb/") != std::string_view::npos ||
           path.find("/songs/") != std::string_view::npos ||
           path.find("/ark_asset_store/") != std::string_view::npos ||
           path.find("/arkmodloader/") != std::string_view::npos;
}

void FmodAudioService::ensure_symbols_resolved() {
    if (!image_ || (ready() && provider_ready())) return;
    const bindings::PlatformBindings platform(*image_);
    if (!api_.basic_ready()) {
        const auto module = platform.platform_symbol("fmod_lib");
        if (!module.empty() && image_->find_module_base(module)) {
            resolve_from_loader([&](const char* sym) { return image_->find_module_symbol(module, sym); });
        }
    }
    if (provider_ready()) return;
    const auto module = platform.platform_symbol("audio_provider_lib");
    if (module.empty() || !image_->find_module_base(module)) return;

    AudioProviderApiTable provider{};
    const auto bind = [&]<typename Fn>(Fn& fn, std::string_view key) {
        const auto symbol = platform.platform_symbol(key);
        if (!symbol.empty()) fn = reinterpret_cast<Fn>(image_->find_module_symbol(module, symbol));
    };
    bind(provider.load_bgm, "audio_provider_load_bgm");
    bind(provider.play_bgm, "audio_provider_play_bgm");
    bind(provider.unload_bgm, "audio_provider_unload_bgm");
    bind(provider.set_bgm_paused, "audio_provider_set_bgm_paused");
    bind(provider.set_bgm_volume, "audio_provider_set_bgm_volume");
    bind(provider.get_bgm_position, "audio_provider_get_bgm_position");
    bind(provider.set_bgm_position, "audio_provider_set_bgm_position");
    bind(provider.play_sfx, "audio_provider_play_sfx");
    bind(provider.stop_sfx, "audio_provider_stop_sfx");
    bind(provider.preload_sfx, "audio_provider_preload_sfx");
    bind(provider.set_sfx_volume, "audio_provider_set_sfx_volume");
    bind(provider.preload_sfx_internal, "audio_provider_preload_sfx_internal");

    const auto& b = bindings_.get();
    baseline_provider_layout_ = image_->supports_native_game_abi() && platform.uses_baseline_audio_provider();
    const bool verified = baseline_provider_layout_ &&
        bindings::AudioProviderView::matches_baseline_get_position_code(
            reinterpret_cast<const void*>(provider.get_bgm_position), b);
    bind_provider_table(provider, verified);
}

void* FmodAudioService::resolve_audio_provider() const noexcept {
    if (void* ovr = provider_override_.load(std::memory_order_acquire)) {
        return ovr;
    }
    if (void* live = live_provider_.load(std::memory_order_acquire)) {
        return live;
    }
    const uintptr_t base = image_base_.load(std::memory_order_acquire);
    if (base == 0) return nullptr;
    const auto& b = bindings_.get();
    return bindings::GameManagerView::from_audio_global(base, b).audio_manager().audio_provider().raw();
}

void* FmodAudioService::resolve_active_channel_group() const noexcept {
    if (image_ && !baseline_provider_layout_) return nullptr;
    void* provider = resolve_audio_provider();
    if (!provider) return nullptr;
    return bindings::AudioProviderView(provider, bindings_.get()).channel_group();
}

void FmodAudioService::forget_song() {
    cached_group_.store(nullptr, std::memory_order_release);
    cached_channel_.store(nullptr, std::memory_order_release);
    base_frequency_.store(0.0f, std::memory_order_release);
    applied_rate_.store(-1.0f, std::memory_order_release);
    pitch_dsp_channel_.store(nullptr, std::memory_order_release);
    pitch_dsp_.store(nullptr, std::memory_order_release);
}

void FmodAudioService::invalidate_channel() {
    cached_channel_.store(nullptr, std::memory_order_release);
    base_frequency_.store(0.0f, std::memory_order_release);
    applied_rate_.store(-1.0f, std::memory_order_release);
    pitch_dsp_channel_.store(nullptr, std::memory_order_release);
    pitch_dsp_.store(nullptr, std::memory_order_release);
}

void FmodAudioService::set_pitch_preserve(bool enabled) noexcept {
    if (pitch_preserve_.exchange(enabled, std::memory_order_acq_rel) != enabled) {
        invalidate_channel();
    }
}

void FmodAudioService::set_desired_song_rate(float rate) {
    if (!std::isfinite(rate) || rate <= 0.0f) return;
    const float clamped = std::clamp(rate, 0.25f, 2.0f);
    desired_song_rate_.store(clamped, std::memory_order_release);
    (void)sync_active_song_rate();
}

bool FmodAudioService::sync_active_song_rate() {
    if (provider_hooks_installed() && !song_audio_active_.load(std::memory_order_acquire)) {
        return false; // Never re-tune menu / title BGM
    }
    return set_active_bgm_rate(desired_song_rate_.load(std::memory_order_acquire));
}

void FmodAudioService::on_load_bgm_post(void* provider, const char* path, int slot) {
    if (provider) {
        live_provider_.store(provider, std::memory_order_release);
    }
    const std::string_view path_sv = path ? std::string_view(path) : std::string_view{};
    const bool is_song = is_song_audio_path(path_sv);
    if (slot == 0 || is_song) {
        song_audio_active_.store(is_song, std::memory_order_release);
    }
    if (logger_ && diag_load_logs_.fetch_add(1, std::memory_order_relaxed) < 24) {
        logger_->log(ARK_LOG_INFO, "FmodAudio",
                     "loadBGM(slot=" + std::to_string(slot) + ", " +
                         (is_song ? "song" : "menu") + "): " + std::string(path_sv));
    }
    forget_song();
    if (is_song) {
        const float rate = desired_song_rate_.load(std::memory_order_acquire);
        if (std::fabs(rate - 1.0f) > 1e-4f) {
            (void)set_active_bgm_rate(rate);
        }
    }
}

void FmodAudioService::on_play_bgm_post(void* provider, bool /*loop*/, int /*start_ms*/, int slot) {
    if (provider) {
        live_provider_.store(provider, std::memory_order_release);
    }
    if (slot == 0 && song_audio_active_.load(std::memory_order_acquire)) {
        // playBGM creates/resumes a fresh channel inside slot 0's ChannelGroup; force rate re-application.
        invalidate_channel();
        const float rate = desired_song_rate_.load(std::memory_order_acquire);
        (void)set_active_bgm_rate(rate);
    }
}

bool FmodAudioService::apply_pitch_dsp_if_enabled(void* channel, float rate) {
    if (!pitch_preserve_.load(std::memory_order_acquire) || !channel || rate <= 0.0f) return true;
    if (!api_.channel_get_system_object || !api_.system_create_dsp_by_type ||
        !api_.dsp_set_parameter_float || !api_.channel_add_dsp) {
        return false;
    }
    void* dsp = pitch_dsp_.load(std::memory_order_acquire);
    if (pitch_dsp_channel_.load(std::memory_order_acquire) != channel || !dsp) {
        void* sys = nullptr;
        if (api_.channel_get_system_object(channel, &sys) != 0 || !sys) return false;
        if (api_.system_create_dsp_by_type(sys, kDspTypePitchShift, &dsp) != 0 || !dsp) return false;
        if (api_.channel_add_dsp(channel, 0, dsp) != 0) return false;
        (void)api_.dsp_set_parameter_float(dsp, kPitchShiftFftParam, kPitchShiftFftSize);
        pitch_dsp_.store(dsp, std::memory_order_release);
        pitch_dsp_channel_.store(channel, std::memory_order_release);
    }
    return api_.dsp_set_parameter_float(dsp, kPitchShiftPitch, 1.0f / rate) == 0;
}

void* FmodAudioService::resolve_channel(void* channel_or_group) {
    if (!channel_or_group) return nullptr;
    ensure_symbols_resolved();

    void* prev_cached = cached_channel_.load(std::memory_order_acquire);
    void* resolved = channel_or_group;
    // Always query FMOD_CHANNELGROUP -> child FMOD_CHANNEL because Arcaea's
    // The audio provider reuses the same ChannelGroup* across song plays.
    // while allocating a fresh FMOD_CHANNEL* inside it.
    if (api_.group_get_num_channels && api_.group_get_channel) {
        int count = 0;
        const int rc_num = api_.group_get_num_channels(channel_or_group, &count);
        if (rc_num == 0) {
            if (count <= 0) {
                // Valid ChannelGroup with no active channel yet (e.g. between loadBGM and playBGM).
                // Never pass the ChannelGroup* itself to FMOD_Channel_* (produces rc=30 INVALID_HANDLE).
                return nullptr;
            }
            void* ch = nullptr;
            if (api_.group_get_channel(channel_or_group, 0, &ch) == 0 && ch != nullptr) {
                resolved = ch;
            } else {
                return nullptr;
            }
        }
    }

    if (prev_cached != resolved) {
        applied_rate_.store(-1.0f, std::memory_order_release);
        base_frequency_.store(0.0f, std::memory_order_release);
        pitch_dsp_.store(nullptr, std::memory_order_release);
        pitch_dsp_channel_.store(nullptr, std::memory_order_release);
    }
    cached_group_.store(channel_or_group, std::memory_order_release);
    cached_channel_.store(resolved, std::memory_order_release);
    return resolved;
}

bool FmodAudioService::set_rate(void* channel_or_group, float rate) {
    ensure_symbols_resolved();
    if (!ready() || !channel_or_group || !std::isfinite(rate) || rate <= 0.0f) return false;
    const float clamped = std::clamp(rate, 0.25f, 2.0f);

    for (int attempt = 0; attempt < 2; ++attempt) {
        void* ch = resolve_channel(channel_or_group);
        if (!ch) return false;

        if (std::fabs(applied_rate_.load(std::memory_order_acquire) - clamped) < 1e-4f) {
            return true; // Idempotent fast path (only after confirming live channel handle unchanged)
        }

        // Prefer the Sound's immutable authored PCM sample rate via FMOD_Sound_GetDefaults
        // so repeated set_rate / forget_song / playBGM / relaunch cycles NEVER compound frequency!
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

        const float target_hz = base_hz * clamped;
        const int rc_set = api_.channel_set_frequency(ch, target_hz);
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

        (void)apply_pitch_dsp_if_enabled(ch, clamped);
        applied_rate_.store(clamped, std::memory_order_release);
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
    return static_cast<int32_t>(pos);
}

int32_t FmodAudioService::song_length_ms(void* channel_or_group) {
    if (!api_.channel_get_current_sound || !api_.sound_get_length || !channel_or_group) return 0;
    void* ch = resolve_channel(channel_or_group);
    if (!ch) return 0;
    void* sound = nullptr;
    if (api_.channel_get_current_sound(ch, &sound) != 0 || !sound) return 0;
    uint32_t len = 0;
    if (api_.sound_get_length(sound, &len, FmodApiTable::kTimeUnitMs) != 0) return 0;
    return static_cast<int32_t>(len);
}

bool FmodAudioService::set_paused(void* channel_or_group, bool paused) {
    if (!ready() || !channel_or_group) return false;
    void* ch = resolve_channel(channel_or_group);
    if (!ch) return false;
    if (api_.channel_set_paused(ch, paused ? 1 : 0) != 0) {
        invalidate_channel();
        return false;
    }
    return true;
}

bool FmodAudioService::is_playing(void* channel_or_group) {
    if (!api_.channel_is_playing || !channel_or_group) return false;
    void* ch = resolve_channel(channel_or_group);
    if (!ch) return false;
    int playing = 0;
    if (api_.channel_is_playing(ch, &playing) != 0) {
        invalidate_channel();
        return false;
    }
    return playing != 0;
}

bool FmodAudioService::load_bgm(std::string_view path, int channel) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.load_bgm || path.empty()) return false;
    std::string owned(path);
    forget_song();
    provider_api_.load_bgm(prov, owned.c_str(), channel);
    return true;
}

bool FmodAudioService::play_bgm(bool loop, int start_ms, int channel) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.play_bgm) return false;
    provider_api_.play_bgm(prov, loop, std::max(0, start_ms), channel);
    return true;
}

bool FmodAudioService::unload_bgm(int channel) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.unload_bgm) return false;
    forget_song();
    provider_api_.unload_bgm(prov, channel);
    return true;
}

bool FmodAudioService::set_bgm_paused(bool paused, int channel) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.set_bgm_paused) return false;
    provider_api_.set_bgm_paused(prov, paused, channel);
    return true;
}

bool FmodAudioService::set_bgm_volume(float volume, int channel) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.set_bgm_volume || !std::isfinite(volume)) return false;
    provider_api_.set_bgm_volume(prov, std::clamp(volume, 0.0f, 2.0f), channel);
    return true;
}

int32_t FmodAudioService::get_bgm_position(int channel) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.get_bgm_position) return 0;
    return static_cast<int32_t>(provider_api_.get_bgm_position(prov, channel));
}

bool FmodAudioService::set_bgm_position(int32_t pos_ms, int channel) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.set_bgm_position) return false;
    provider_api_.set_bgm_position(prov, std::max(0, pos_ms), channel);
    return true;
}

bool FmodAudioService::seek_gameplay_bgm(int32_t pos_ms) {
    using Api = FmodApiTable;
    if (pos_ms < 0 || !gameplay_bgm_layout_verified_ || !provider_api_.set_bgm_position ||
        !api_.channel_get_position || !api_.channel_get_current_sound || !api_.sound_get_length) return false;
    void* provider = resolve_audio_provider();
    if (!provider) return false;

    void* channel = bindings::AudioProviderView(provider, bindings_.get()).bgm_channel_at(0);
    if (!channel) return false;

    void* sound = nullptr;
    uint32_t length = 0;
    uint32_t previous = 0;
    const auto target = static_cast<uint32_t>(pos_ms);
    if (api_.channel_get_current_sound(channel, &sound) != 0 || !sound ||
        api_.sound_get_length(sound, &length, Api::kTimeUnitMs) != 0 || target >= length ||
        api_.channel_get_position(channel, &previous, Api::kTimeUnitMs) != 0) return false;
    if (previous == target) return true;

    // The provider also adjusts scheduled audio channels when it moves the main BGM.
    provider_api_.set_bgm_position(provider, pos_ms, 0);
    uint32_t current = 0;
    constexpr int64_t kPlaybackToleranceMs = 16;
    const bool read_back = api_.channel_get_position(channel, &current, Api::kTimeUnitMs) == 0;
    if (read_back && current != previous &&
        std::abs(static_cast<int64_t>(current) - target) <= kPlaybackToleranceMs) return true;

    if (!read_back || current != previous) {
        provider_api_.set_bgm_position(provider, static_cast<int32_t>(previous), 0);
    }
    return false;
}

bool FmodAudioService::play_sfx_file(std::string_view path, bool loop, float volume) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.play_sfx || path.empty()) return false;
    std::string owned(path);
    const float v = std::isfinite(volume) ? std::clamp(volume, 0.0f, 2.0f) : 1.0f;
    try {
        // The provider's playSFX looks up `path` via std::map::at().
        // auto-preload once if not yet seen so un-preloaded custom/SpecialScene SFX never abort.
        if (provider_api_.preload_sfx) {
            bool already_preloaded = false;
            {
                std::lock_guard lock(sfx_resolver_mutex_);
                already_preloaded = preloaded_sfx_.contains(owned);
            }
            if (!already_preloaded) {
                provider_api_.preload_sfx(prov, owned.c_str());
                std::lock_guard lock(sfx_resolver_mutex_);
                preloaded_sfx_.insert(owned);
            }
        }
        provider_api_.play_sfx(prov, owned.c_str(), loop, false, v, 0, 0);
        return true;
    } catch (const std::exception& e) {
        {
            std::lock_guard lock(sfx_resolver_mutex_);
            preloaded_sfx_.erase(owned);
        }
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "FmodAudio",
                         "play_sfx_file('" + owned + "') failed: " + std::string(e.what()));
        }
        return false;
    } catch (...) {
        std::lock_guard lock(sfx_resolver_mutex_);
        preloaded_sfx_.erase(owned);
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

bool FmodAudioService::preload_sfx_file(std::string_view path) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.preload_sfx || path.empty()) return false;
    std::string owned(path);
    try {
        provider_api_.preload_sfx(prov, owned.c_str());
        {
            std::lock_guard lock(sfx_resolver_mutex_);
            preloaded_sfx_.insert(owned);
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::set_sfx_volume(std::string_view path, float volume) {
    void* prov = resolve_audio_provider();
    if (!prov || !provider_api_.set_sfx_volume || path.empty() || !std::isfinite(volume)) return false;
    std::string owned(path);
    try {
        provider_api_.set_sfx_volume(prov, owned.c_str(), std::clamp(volume, 0.0f, 2.0f));
        return true;
    } catch (...) {
        return false;
    }
}

bool FmodAudioService::set_active_bgm_rate(float rate) {
    void* grp = resolve_active_channel_group();
    if (!grp) return false;
    return set_rate(grp, rate);
}

int32_t FmodAudioService::active_bgm_length_ms() {
    if (void* grp = resolve_active_channel_group()) {
        const int32_t len = song_length_ms(grp);
        if (len > 0) return len;
    }
    /* Fall back to the provider's verified BGM slot layout. */
    if (api_.sound_get_length && gameplay_bgm_layout_verified_) {
        if (void* prov = resolve_audio_provider()) {
            void* slot_sound = bindings::AudioProviderView(prov, bindings_.get()).bgm_sound_at(0);
            if (slot_sound) {
                uint32_t len = 0;
                if (api_.sound_get_length(slot_sound, &len, FmodApiTable::kTimeUnitMs) == 0 &&
                    len > 0 && len <= 0x7FFFFFFFu) {
                    return static_cast<int32_t>(len);
                }
            }
        }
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
            return static_cast<int32_t>(length);
        }
    }
    return 0;
}

} // namespace ark::runtime
