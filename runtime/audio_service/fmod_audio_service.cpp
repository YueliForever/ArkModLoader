#include "audio_service/fmod_audio_service.hpp"
#include "audio_service/audio_internal.hpp"
#include "sandbox_service/isolation_port.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <string>
#include <vector>

#include "ark/core/binding_profile.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "game/platform_bindings.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace {

using namespace audio_detail;

template <typename Fn>
Fn lookup_fn(const FmodAudioService::SymbolLookupFn& lookup, const char* name) {
    return reinterpret_cast<Fn>(lookup ? lookup(name) : nullptr);
}

using LoadBgmHookFn = void (*)(void* self, const char* path, int slot);
using PlayBgmHookFn = void (*)(void* self, bool loop, int start_ms, int slot);
using UnloadBgmHookFn = void (*)(void* self, int slot);
using SetBgmPausedHookFn = void (*)(void* self, bool paused, int slot);
using SetBgmVolumeHookFn = void (*)(void* self, float volume, int slot);
using PreloadSfxInternalHookFn = void* (*)(void* self, const char* path);
using ScheduleSfxFn = void (*)(void* self, const void* events);

AudioScope classify_audio_scope(std::string_view path, bool is_song) noexcept {
    if (is_song) return AudioScope::GameplaySong;
    if (path.find("preview.") != std::string_view::npos) return AudioScope::Preview;
    if (!path.empty()) return AudioScope::MenuBgm;
    return AudioScope::Unknown;
}

} // namespace

struct FmodAudioService::DetourSlots {
    struct ScheduleSfxTag {
        using Service = FmodAudioService;
        static void invoke(FmodAudioService* svc, ScheduleSfxFn next, void* provider, const void* events) {
            if (!next) return;
            if (!svc || svc->sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
                next(provider, events);
                return;
            }
            const auto* dispatcher = svc->dispatcher_.load(std::memory_order_acquire);
            const auto source = bindings::scheduled_sfx_events(events);
            if ((dispatcher && !dispatcher->is_main_thread()) || source.empty()) {
                next(provider, events);
                return;
            }
            const bindings::AudioProviderView view(provider, svc->bindings_.get());
            const auto first_voice = view.scheduled_voice_count();
            std::vector<int32_t> times;
            times.reserve(source.size());
            for (const auto& event : source) times.push_back(event.time_ms);
            next(provider, events);
            svc->record_scheduled_sfx(provider, first_voice, times);
        }
    };
    struct LoadBgmTag {
        using Service = FmodAudioService;
        static void invoke(FmodAudioService* svc, LoadBgmHookFn fn, void* self, const char* path, int slot) {
            if (svc && self) {
                svc->live_provider_.store(self, std::memory_order_release);
            }
            const bool in_sdk = in_sdk_bgm_call_flag();
            if (svc && !in_sdk && svc->is_native_bgm_blocked()) {
                return;
            }
            std::string overridden;
            const char* effective = path;
            float rendered_rate = 0.0f;
            if (svc && slot == 0) {
                if (path && svc->gameplay_bgm_layout_verified_ &&
                    svc->sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
                    float matched_rate = 0.0f;
                    overridden = svc->resolve_bgm_override_for_path(path, &matched_rate);
                    std::error_code ec;
                    if (!overridden.empty() && std::filesystem::is_regular_file(overridden, ec) &&
                        svc->isolation_ && svc->isolation_->protect_build("bgm_source_override")) {
                        effective = overridden.c_str();
                        rendered_rate = matched_rate;
                    }
                }
            }
            if (svc && path && effective == path) {
                overridden = svc->resolve_vfs_audio_path(path);
                if (!overridden.empty()) effective = overridden.c_str();
            }
            // AudioProviderFMOD::loadBGM overwrites slots[slot].{sound,channel} WITHOUT stopping
            // or releasing the prior stream/channel (leaving orphaned voices playing inside
            // mainBGMGroup!). Stop any active channel on the target slot before loading, and
            // release the overwritten FMOD::Sound* afterward if loadBGM replaced it cleanly.
            void* prev_sound = nullptr;
            const bool has_verified_layout =
                svc && self && slot >= 0 && (svc->gameplay_bgm_layout_verified_ || svc->static_bgm_);
            if (has_verified_layout) {
                const bindings::AudioProviderView view(self, svc->bindings_.get());
                prev_sound = view.bgm_sound_at(static_cast<size_t>(slot));
                (void)svc->stop_bgm_slot_channels(self, slot);
                if (in_sdk && svc->is_native_bgm_blocked()) {
                    (void)svc->stop_all_bgm_channels(self, /*keep_slot=*/slot);
                }
            }
            if (fn) fn(self, effective, slot);
            if (has_verified_layout && prev_sound && svc->api_.sound_release) {
                void* new_sound =
                    bindings::AudioProviderView(self, svc->bindings_.get()).bgm_sound_at(static_cast<size_t>(slot));
                if (new_sound != prev_sound) {
                    (void)svc->api_.sound_release(prev_sound);
                }
            }
            if (svc && slot >= 0 && slot < 32) {
                const uint32_t bit = 1u << static_cast<unsigned>(slot);
                if (in_sdk) {
                    svc->sdk_owned_bgm_slots_.fetch_or(bit, std::memory_order_acq_rel);
                } else {
                    svc->sdk_owned_bgm_slots_.fetch_and(~bit, std::memory_order_acq_rel);
                }
            }
            if (svc && slot == 0) svc->bgm_override_rate_.store(rendered_rate, std::memory_order_release);
            if (svc) svc->on_load_bgm_post(self, path, slot);
        }
    };
    struct PlayBgmTag {
        using Service = FmodAudioService;
        static void invoke(FmodAudioService* svc, PlayBgmHookFn fn, void* self, bool loop, int start_ms, int slot) {
            if (svc && self) {
                svc->live_provider_.store(self, std::memory_order_release);
            }
            const bool in_sdk = in_sdk_bgm_call_flag();
            if (svc && !in_sdk && svc->is_native_bgm_blocked()) {
                return;
            }
            if (svc && in_sdk && svc->is_native_bgm_blocked() && self) {
                const int effective_slot = (svc->static_bgm_ || svc->baseline_provider_layout_) ? start_ms : slot;
                (void)svc->stop_all_bgm_channels(self, /*keep_slot=*/effective_slot);
            }
            if (fn) fn(self, loop, start_ms, slot);
            if (svc) svc->on_play_bgm_post(self, loop, start_ms, slot);
        }
    };
    struct UnloadBgmTag {
        using Service = FmodAudioService;
        static void invoke(FmodAudioService* svc, UnloadBgmHookFn fn, void* self, int slot) {
            const bool in_sdk = in_sdk_bgm_call_flag();
            if (svc && !in_sdk && svc->is_native_bgm_blocked()) {
                return;
            }
            if (svc && !in_sdk && slot == 0 &&
                (svc->sdk_owned_bgm_slots_.load(std::memory_order_acquire) & 1u) != 0u &&
                (svc->gameplay_bgm_layout_verified_ || svc->static_bgm_) && self) {
                const bindings::AudioProviderView view(self, svc->bindings_.get());
                if (view.bgm_slot_count() > 1 && view.bgm_sound_at(1) != nullptr) {
                    // Arcaea's 2-slot MainMenu BGM (slot 0 intro + slot 1 delayed loop) fires a
                    // deferred unloadBGM(0) when its intro timer expires, assuming slot 1 will
                    // keep playing. If a mod replaced slot 0 with a looping menu track and stopped
                    // slot 1, letting this stale native unloadBGM(0) proceed kills menu BGM abruptly.
                    if (svc->logger_ && svc->diag_stale_unload_logs_.fetch_add(1, std::memory_order_relaxed) < 16) {
                        svc->logger_->log(ARK_LOG_INFO, "FmodAudio",
                                          "Suppressed stale native unloadBGM(slot=0) while mod-restored slot 0 is active");
                    }
                    svc->suppressed_stale_unload0_ms_.store(monotonic_now_ms(), std::memory_order_release);
                    return;
                }
            }
            if (svc && !in_sdk && slot == 1) {
                const int64_t suppressed_at = svc->suppressed_stale_unload0_ms_.exchange(0, std::memory_order_acq_rel);
                if (suppressed_at > 0 && (monotonic_now_ms() - suppressed_at) <= 100 && self) {
                    // Native AudioManager is tearing down BOTH slot 0 and slot 1 (e.g. entering a silent scene),
                    // not performing a MainMenu intro->loop handoff: stop & release slot 0 cleanly too.
                    (void)svc->stop_bgm_slot_channels(self, 0);
                    svc->sdk_owned_bgm_slots_.fetch_and(~1u, std::memory_order_acq_rel);
                }
            }
            if (svc && slot >= 0 && slot < 32) {
                svc->sdk_owned_bgm_slots_.fetch_and(~(1u << static_cast<unsigned>(slot)),
                                                    std::memory_order_acq_rel);
            }
            if (svc && slot == 0) {
                svc->bgm_override_rate_.store(0.0f, std::memory_order_release);
                if (svc->schedule_sfx_hook_) svc->clear_scheduled_sfx();
            }
            if (svc && svc->gameplay_bgm_layout_verified_ && self && slot >= 0) {
                const bindings::AudioProviderView view(self, svc->bindings_.get());
                const size_t slot_count = view.bgm_slot_count();
                if (slot_count > 0 &&
                    (static_cast<size_t>(slot) >= slot_count ||
                     view.bgm_sound_at(static_cast<size_t>(slot)) == nullptr)) {
                    // Guard against AudioManager/AudioProvider desync: calling FMOD Sound::release(nullptr)
                    // throws an uncaught std::runtime_error inside AudioProviderFMOD::checkFMODError.
                    if (slot == 0) {
                        svc->song_audio_active_.store(false, std::memory_order_release);
                        svc->active_scope_.store(AudioScope::Unknown, std::memory_order_release);
                        svc->last_bgm_playing_.store(false, std::memory_order_release);
                        svc->forget_song();
                        svc->emit_state_event(AudioStateEventKind::SourceChanged);
                    }
                    return;
                }
            }
            if (fn) {
                try {
                    fn(self, slot);
                } catch (const std::exception& e) {
                    if (svc && svc->logger_) {
                        svc->logger_->log(ARK_LOG_WARN, "FmodAudio",
                                          "Suppressed native unloadBGM(slot=" + std::to_string(slot) +
                                              ") exception: " + std::string(e.what()));
                    }
                } catch (...) {
                    if (svc && svc->logger_) {
                        svc->logger_->log(ARK_LOG_WARN, "FmodAudio",
                                          "Suppressed unknown native unloadBGM(slot=" + std::to_string(slot) +
                                              ") exception");
                    }
                }
            }
            if (svc && slot == 0) {
                svc->song_audio_active_.store(false, std::memory_order_release);
                svc->active_scope_.store(AudioScope::Unknown, std::memory_order_release);
                svc->last_bgm_playing_.store(false, std::memory_order_release);
                svc->forget_song();
                svc->emit_state_event(AudioStateEventKind::SourceChanged);
            }
        }
    };
    struct SetBgmPausedTag {
        using Service = FmodAudioService;
        static void invoke(FmodAudioService* svc, SetBgmPausedHookFn fn, void* self, bool paused, int slot) {
            if (svc && self) {
                svc->live_provider_.store(self, std::memory_order_release);
            }
            if (svc && !in_sdk_bgm_call_flag() && svc->is_native_bgm_blocked()) {
                return;
            }
            if (fn) fn(self, paused, slot);
            if (svc && slot == svc->active_bgm_channel_.load(std::memory_order_acquire)) {
                svc->last_bgm_paused_.store(paused, std::memory_order_release);
            }
        }
    };
    struct SetBgmVolumeTag {
        using Service = FmodAudioService;
        static void invoke(FmodAudioService* svc, SetBgmVolumeHookFn fn, void* self, float volume, int slot) {
            if (svc && self) {
                svc->live_provider_.store(self, std::memory_order_release);
            }
            if (svc && !in_sdk_bgm_call_flag() && svc->is_native_bgm_blocked()) {
                return;
            }
            if (fn) fn(self, volume, slot);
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

    struct MixerResumeTag {
        using Service = FmodAudioService;
        static int invoke(FmodAudioService* svc, int (*fn)(void*), void* fmod_system) {
            if (!fn) return 0;
            if (!svc) return fn(fmod_system);
            return svc->handle_mixer_resume_call(fmod_system, fn);
        }
    };

    struct MixerResumeCTag {
        using Service = FmodAudioService;
        static int invoke(FmodAudioService* svc, int (*fn)(void*), void* fmod_system) {
            if (!fn) return 0;
            if (!svc) return fn(fmod_system);
            return svc->handle_mixer_resume_call(fmod_system, fn);
        }
    };

    using LoadBgmPool = core::TrampolineSlotPool<LoadBgmTag, void(void*, const char*, int), 8>;
    using PlayBgmPool = core::TrampolineSlotPool<PlayBgmTag, void(void*, bool, int, int), 8>;
    using UnloadBgmPool = core::TrampolineSlotPool<UnloadBgmTag, void(void*, int), 8>;
    using SetBgmPausedPool = core::TrampolineSlotPool<SetBgmPausedTag, void(void*, bool, int), 8>;
    using SetBgmVolumePool = core::TrampolineSlotPool<SetBgmVolumeTag, void(void*, float, int), 8>;
    using PreloadSfxPool = core::TrampolineSlotPool<PreloadSfxTag, void*(void*, const char*), 8>;
    using ScheduleSfxPool = core::TrampolineSlotPool<ScheduleSfxTag, void(void*, const void*), 8>;
    using MixerResumePool = core::TrampolineSlotPool<MixerResumeTag, int(void*), 8>;
    using MixerResumeCPool = core::TrampolineSlotPool<MixerResumeCTag, int(void*), 8>;

    LoadBgmPool::Lease load_bgm_lease;
    PlayBgmPool::Lease play_bgm_lease;
    UnloadBgmPool::Lease unload_bgm_lease;
    SetBgmPausedPool::Lease set_bgm_paused_lease;
    SetBgmVolumePool::Lease set_bgm_volume_lease;
    PreloadSfxPool::Lease preload_sfx_lease;
    ScheduleSfxPool::Lease schedule_sfx_lease;
    MixerResumePool::Lease mixer_resume_lease;
    MixerResumeCPool::Lease mixer_resume_c_lease;
};

FmodAudioService::FmodAudioService(core::ILogger* logger, MainThreadDispatcher* main_thread,
                                   const core::VirtualFileSystem* vfs)
    : logger_(logger),
      vfs_(vfs),
      slots_(std::make_unique<DetourSlots>()) {
    dispatcher_owner_ = "fmod_audio:" + std::to_string(reinterpret_cast<uintptr_t>(this));
    if (main_thread) {
        dispatcher_.store(main_thread, std::memory_order_release);
    } else {
        owned_dispatcher_ = std::make_unique<MainThreadDispatcher>();
        dispatcher_.store(owned_dispatcher_.get(), std::memory_order_release);
    }
}

FmodAudioService::~FmodAudioService() {
    service_alive_->store(false, std::memory_order_release);
    clear_audio_state_subscribers();
    active_dispatcher()->retire_requests(dispatcher_owner_);
    {
        std::lock_guard lock(waveform_mutex_);
        waveform_stop_ = true;
        waveform_queue_.clear();
        for (auto& [_, rec] : waveform_records_) {
            if (!rec.status.terminal) {
                rec.status.state = AudioWaveformState::Cancelled;
                rec.status.terminal = true;
                rec.status.ok = false;
                rec.status.error = "service_shutdown";
            }
            rec.request = {};
        }
    }
    waveform_cv_.notify_all();
    if (waveform_worker_.joinable()) {
        waveform_worker_.join();
    }
    {
        std::lock_guard lock(waveform_mutex_);
        for (auto& e : waveform_lru_) {
            release_waveform_entry_budget_locked(e);
        }
        waveform_lru_.clear();
        waveform_cache_idx_.clear();
        waveform_cache_bytes_ = 0;
    }
    {
        std::lock_guard lock(sfx_resolver_mutex_);
        for (const auto& e : sfx_resolvers_) {
            if (e.owner) {
                if (auto* ledger = e.owner->budget_if_allocated()) {
                    ledger->release(core::BudgetBucket::MountsAndSubscriptions, 1);
                }
            }
        }
        sfx_resolvers_.clear();
        for (const auto& [_, owner] : preloaded_sfx_owners_) {
            if (owner) {
                if (auto* ledger = owner->budget_if_allocated()) {
                    ledger->release(core::BudgetBucket::AudioPreloadSfx, 1);
                }
            }
        }
        preloaded_sfx_owners_.clear();
    }
    {
        void* ch = pitch_dsp_channel_.exchange(nullptr, std::memory_order_acq_rel);
        detach_pitch_dsp_slot(ch, pitch_dsp_stage2_);
        detach_pitch_dsp_slot(ch, pitch_dsp_);
    }
    detach_fft_dsp();
    uninstall_provider_hooks();
}

void FmodAudioService::bind_main_thread(MainThreadDispatcher* main_thread) {
    if (main_thread && main_thread != active_dispatcher()) {
        active_dispatcher()->retire_requests(dispatcher_owner_);
        dispatcher_.store(main_thread, std::memory_order_release);
    }
}

MainThreadDispatcher* FmodAudioService::active_dispatcher() noexcept {
    if (auto* d = dispatcher_.load(std::memory_order_acquire)) return d;
    if (!owned_dispatcher_) owned_dispatcher_ = std::make_unique<MainThreadDispatcher>();
    dispatcher_.store(owned_dispatcher_.get(), std::memory_order_release);
    return owned_dispatcher_.get();
}

void FmodAudioService::drain_on_main_thread() {
    if (auto* d = active_dispatcher()) {
        (void)d->drain();
    }
    tick_mixer_resume_retry();
}

bool FmodAudioService::is_transient_mixer_resume_error(int fmod_result) noexcept {
    // 28=FMOD_ERR_INTERNAL, 30=FMOD_ERR_INVALID_HANDLE,
    // 48=FMOD_ERR_OUTPUT_CREATEBUFFER, 49=FMOD_ERR_OUTPUT_DRIVERCALL,
    // 50=FMOD_ERR_OUTPUT_FORMAT, 51=FMOD_ERR_OUTPUT_INIT, 52=FMOD_ERR_OUTPUT_NODRIVERS
    return fmod_result == 28 || fmod_result == 30 ||
           (fmod_result >= 48 && fmod_result <= 52);
}

int FmodAudioService::handle_mixer_resume_call(void* fmod_system, int (*orig_fn)(void*)) {
    if (!orig_fn) return 0;
    invalidate_channel();
    const int rc = orig_fn(fmod_system);
    if (rc == 0) {
        const bool was_pending = has_pending_mixer_resume_.load(std::memory_order_acquire);
        if (was_pending) {
            std::lock_guard lock(mixer_resume_mutex_);
            pending_mixer_resume_system_ = nullptr;
            pending_mixer_resume_fn_ = nullptr;
            pending_mixer_resume_retries_ = 0;
            next_mixer_resume_retry_ms_ = 0;
            has_pending_mixer_resume_.store(false, std::memory_order_release);
        }
        if (was_pending) {
            emit_state_event(AudioStateEventKind::Recovered);
        }
        return 0;
    }
    if (!is_transient_mixer_resume_error(rc)) {
        return rc;
    }
    mixer_resume_swallowed_count_.fetch_add(1, std::memory_order_relaxed);
    const int64_t now_ms = monotonic_now_ms();
    {
        std::lock_guard lock(mixer_resume_mutex_);
        pending_mixer_resume_system_ = fmod_system;
        pending_mixer_resume_fn_ = orig_fn;
        pending_mixer_resume_retries_ = 6; // Up to ~2.4s total recovery window (6 * 400ms)
        next_mixer_resume_retry_ms_ = now_ms + 400;
        has_pending_mixer_resume_.store(true, std::memory_order_release);
    }
    if (logger_) {
        logger_->log(ARK_LOG_WARN, "FmodAudio",
                     "Swallowed transient FMOD::System::mixerResume error (" + std::to_string(rc) +
                         ", AudioFlinger/output restart) to prevent AudioProvider_error SIGABRT; scheduling delayed retry");
    }
    emit_state_event(AudioStateEventKind::Interrupted);
    return 0; // FMOD_OK
}

void FmodAudioService::tick_mixer_resume_retry() {
    if (!has_pending_mixer_resume_.load(std::memory_order_acquire)) return;
    const int64_t now_ms = monotonic_now_ms();
    void* sys = nullptr;
    int (*fn)(void*) = nullptr;
    int32_t retries_left = 0;
    {
        std::lock_guard lock(mixer_resume_mutex_);
        if (!pending_mixer_resume_fn_ || pending_mixer_resume_retries_ <= 0) {
            has_pending_mixer_resume_.store(false, std::memory_order_release);
            return;
        }
        if (now_ms < next_mixer_resume_retry_ms_) return;
        sys = pending_mixer_resume_system_;
        fn = pending_mixer_resume_fn_;
        retries_left = pending_mixer_resume_retries_;
    }
    const int rc = fn(sys);
    bool recovered = false;
    bool exhausted = false;
    {
        std::lock_guard lock(mixer_resume_mutex_);
        if (rc == 0) {
            pending_mixer_resume_system_ = nullptr;
            pending_mixer_resume_fn_ = nullptr;
            pending_mixer_resume_retries_ = 0;
            next_mixer_resume_retry_ms_ = 0;
            has_pending_mixer_resume_.store(false, std::memory_order_release);
            recovered = true;
            if (logger_) {
                logger_->log(ARK_LOG_INFO, "FmodAudio",
                             "Recovered FMOD mixerResume cleanly after transient AudioFlinger restart");
            }
        } else if (!is_transient_mixer_resume_error(rc) || retries_left <= 1) {
            pending_mixer_resume_system_ = nullptr;
            pending_mixer_resume_fn_ = nullptr;
            pending_mixer_resume_retries_ = 0;
            next_mixer_resume_retry_ms_ = 0;
            has_pending_mixer_resume_.store(false, std::memory_order_release);
            exhausted = true;
            if (logger_) {
                logger_->log(ARK_LOG_WARN, "FmodAudio",
                             "Stopped FMOD mixerResume delayed retry after final error=" + std::to_string(rc));
            }
        } else {
            pending_mixer_resume_retries_ = retries_left - 1;
            next_mixer_resume_retry_ms_ = now_ms + 400;
        }
    }
    if (recovered) {
        emit_state_event(AudioStateEventKind::Recovered);
    } else if (exhausted) {
        emit_state_event(AudioStateEventKind::Degraded);
    }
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
    t.dsp_set_parameter_int     = lookup_fn<decltype(t.dsp_set_parameter_int)>(lookup, "FMOD_DSP_SetParameterInt");
    t.dsp_get_parameter_data    = lookup_fn<decltype(t.dsp_get_parameter_data)>(lookup, "FMOD_DSP_GetParameterData");
    t.channel_add_dsp           = lookup_fn<decltype(t.channel_add_dsp)>(lookup, "FMOD_Channel_AddDSP");
    t.channel_remove_dsp        = lookup_fn<decltype(t.channel_remove_dsp)>(lookup, "FMOD_Channel_RemoveDSP");
    t.group_get_system_object   = lookup_fn<decltype(t.group_get_system_object)>(lookup, "FMOD_ChannelGroup_GetSystemObject");
    t.group_add_dsp             = lookup_fn<decltype(t.group_add_dsp)>(lookup, "FMOD_ChannelGroup_AddDSP");
    t.group_remove_dsp          = lookup_fn<decltype(t.group_remove_dsp)>(lookup, "FMOD_ChannelGroup_RemoveDSP");
    t.dsp_release               = lookup_fn<decltype(t.dsp_release)>(lookup, "FMOD_DSP_Release");
    t.system_create_sound       = lookup_fn<decltype(t.system_create_sound)>(lookup, "FMOD_System_CreateSound");
    t.sound_get_format          = lookup_fn<decltype(t.sound_get_format)>(lookup, "FMOD_Sound_GetFormat");
    t.sound_read_data           = lookup_fn<decltype(t.sound_read_data)>(lookup, "FMOD_Sound_ReadData");
    t.sound_release             = lookup_fn<decltype(t.sound_release)>(lookup, "FMOD_Sound_Release");
    t.system_get_software_format = lookup_fn<decltype(t.system_get_software_format)>(lookup, "FMOD_System_GetSoftwareFormat");
    t.channel_get_dsp_clock = lookup_fn<decltype(t.channel_get_dsp_clock)>(lookup, "FMOD_Channel_GetDSPClock");
    t.channel_get_delay = lookup_fn<decltype(t.channel_get_delay)>(lookup, "FMOD_Channel_GetDelay");
    t.channel_set_delay = lookup_fn<decltype(t.channel_set_delay)>(lookup, "FMOD_Channel_SetDelay");
    t.channel_stop = lookup_fn<decltype(t.channel_stop)>(lookup, "FMOD_Channel_Stop");
    t.system_mixer_resume = lookup_fn<decltype(t.system_mixer_resume)>(lookup, "_ZN4FMOD6System11mixerResumeEv");
    t.system_mixer_resume_c = lookup_fn<decltype(t.system_mixer_resume_c)>(lookup, "FMOD_System_MixerResume");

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
    forget_song();
    provider_api_ = table;
    gameplay_bgm_layout_verified_ = gameplay_bgm_layout_verified;
}

// Some builds link FMOD into the game and export neither its C API nor
// the audio provider. Use only functions verified against this image.
bool FmodAudioService::bind_static_bgm(const core::IBinaryImage& image) {
    core::SignatureResolver resolver(image);
    auto bind = [&]<typename Fn>(Fn& fn, std::string_view name) {
        const auto address = resolver.verify_entry(core::VerifiedEntry{name});
        if (address) fn = reinterpret_cast<Fn>(*address);
    };
    FmodApiTable api{};
    bind(api.channel_set_frequency, "FMOD::Channel::setFrequency");
    bind(api.channel_get_frequency, "FMOD::Channel::getFrequency");
    bind(api.channel_set_position, "FMOD::Channel::setPosition");
    bind(api.channel_get_position, "FMOD::Channel::getPosition");
    bind(api.channel_control_set_paused, "FMOD::ChannelControl::setPaused");
    bind(api.channel_control_get_paused, "FMOD::ChannelControl::getPaused");
    bind(api.channel_control_is_playing, "FMOD::ChannelControl::isPlaying");
    bind(api.channel_get_current_sound, "FMOD::Channel::getCurrentSound");
    bind(api.sound_get_length, "FMOD::Sound::getLength");
    bind(api.sound_get_defaults, "FMOD::Sound::getDefaults");
    bind(api.sound_get_name, "FMOD::Sound::getName");
    bind(api.group_get_num_channels, "FMOD::ChannelGroup::getNumChannels");
    bind(api.group_get_channel, "FMOD::ChannelGroup::getChannel");
    bind(api.channel_get_system_object, "FMOD::ChannelControl::getSystemObject");
    bind(api.system_create_dsp_by_type, "FMOD::System::createDSPByType");
    bind(api.dsp_set_parameter_float, "FMOD::DSP::setParameterFloat");
    bind(api.dsp_set_parameter_int, "FMOD::DSP::setParameterInt");
    bind(api.dsp_get_parameter_data, "FMOD::DSP::getParameterData");
    bind(api.channel_add_dsp, "FMOD::ChannelControl::addDSP");
    bind(api.channel_remove_dsp, "FMOD::ChannelControl::removeDSP");
    bind(api.group_get_system_object, "FMOD::ChannelControl::getSystemObject");
    bind(api.group_add_dsp, "FMOD::ChannelControl::addDSP");
    bind(api.group_remove_dsp, "FMOD::ChannelControl::removeDSP");
    bind(api.dsp_release, "FMOD::DSP::release");
    bind(api.system_create_sound, "FMOD::System::createSound");
    bind(api.sound_get_format, "FMOD::Sound::getFormat");
    bind(api.sound_read_data, "FMOD::Sound::readData");
    bind(api.sound_release, "FMOD::Sound::release");
    bind(api.system_get_software_format, "FMOD::System::getSoftwareFormat");
    bind(api.channel_get_dsp_clock, "FMOD::ChannelControl::getDSPClock");
    bind(api.channel_control_get_delay, "FMOD::ChannelControl::getDelay");
    bind(api.channel_control_set_delay, "FMOD::ChannelControl::setDelay");
    bind(api.channel_stop, "FMOD::ChannelControl::stop");

    AudioProviderApiTable provider{};
    bind(provider.load_bgm, "AudioProvider::loadBGM");
    bind(provider.play_bgm, "AudioProvider::playBGM");
    bind(provider.unload_bgm, "AudioProvider::unloadBGM");
    bind(provider.set_bgm_paused, "AudioProvider::setBGMPaused");
    bind(provider.set_bgm_volume, "AudioProvider::setBGMVolume");
    bind(provider.get_bgm_position, "AudioProvider::getBGMPosition");
    bind(provider.set_bgm_position, "AudioProvider::setBGMPosition");
    bind(provider.play_sfx, "AudioProvider::playSFX");
    bind(provider.stop_sfx, "AudioProvider::stopSFX");
    bind(provider.preload_sfx, "AudioProvider::preloadSFX");
    bind(provider.unload_sfx, "AudioProvider::unloadSFX");
    bind(provider.set_sfx_volume, "AudioProvider::setSFXVolume");
    bind(provider.preload_sfx_internal, "AudioProvider::preloadSFXInternal");
    bind(provider.schedule_sfx, "AudioProvider::scheduleSFX");

    if (!api.basic_ready() || !api.channel_get_current_sound || !api.sound_get_length ||
        !api.sound_get_defaults || !provider.get_bgm_position || !provider.set_bgm_position ||
        !provider.set_bgm_paused) {
        if (logger_) logger_->log(ARK_LOG_WARN, "FmodAudio", "Static BGM bindings failed verification");
        return false;
    }

    bind_api_table(api);
    bind_provider_table(provider, true);
    baseline_provider_layout_ = true;
    static_bgm_ = true;
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "FmodAudio",
                     "Verified static FMOD and AudioProvider bindings: bgm=" +
                         std::string(provider.bgm_ready() ? "1" : "0") +
                         " sfx=" + (provider.sfx_ready() ? "1" : "0") +
                         " schedule=" + (provider.schedule_sfx ? "1" : "0") +
                         " waveform=" + ((api.system_create_sound && api.sound_read_data) ? "1" : "0"));
    }
    return true;
}

bool FmodAudioService::bind_game_image(const core::IBinaryImage& image) {
    static_bgm_ = false;
    image_ = &image;
    bindings_.set_from_image(image);
    image_base_.store(bindings::has_baseline_game_layout(image) ? image.base_address() : 0,
                      std::memory_order_release);
    const auto profile = image.binding_profile();
    if (profile && profile->find_symbol("AudioProvider::getBGMPosition")) {
        return image_base_.load(std::memory_order_acquire) && bind_static_bgm(image);
    }
    ensure_symbols_resolved();
    return ready();
}

void FmodAudioService::set_provider_override(void* audio_provider_ptr) noexcept {
    if (provider_override_.exchange(audio_provider_ptr) != audio_provider_ptr) forget_song();
}

bool FmodAudioService::install_provider_hooks(core::NativeHookRegistry& registry) {
    ensure_symbols_resolved();
    if (!registry.is_inline_hooking_available()) return false;
    if (!provider_api_.load_bgm && !provider_api_.play_bgm && !provider_api_.unload_bgm &&
        !provider_api_.preload_sfx_internal && !api_.system_mixer_resume && !api_.system_mixer_resume_c) {
        return false;
    }

    registry_ = &registry;

    ArkHookResult res{};
    if (!load_bgm_hook_ && provider_api_.load_bgm) {
        if (auto lease = DetourSlots::LoadBgmPool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio",
                                                   reinterpret_cast<uintptr_t>(provider_api_.load_bgm),
                                                   /*is_rva=*/false, nullptr,
                                                   lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            load_bgm_hook_ = res.handle;
            slots_->load_bgm_lease = std::move(lease);
        }
    }
    res = {};
    if (!play_bgm_hook_ && provider_api_.play_bgm) {
        if (auto lease = DetourSlots::PlayBgmPool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio",
                                                   reinterpret_cast<uintptr_t>(provider_api_.play_bgm),
                                                   /*is_rva=*/false, nullptr,
                                                   lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            play_bgm_hook_ = res.handle;
            slots_->play_bgm_lease = std::move(lease);
        }
    }
    res = {};
    if (!unload_bgm_hook_ && gameplay_bgm_layout_verified_ && provider_api_.unload_bgm) {
        if (auto lease = DetourSlots::UnloadBgmPool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio",
                                                   reinterpret_cast<uintptr_t>(provider_api_.unload_bgm),
                                                   /*is_rva=*/false, nullptr,
                                                   lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            unload_bgm_hook_ = res.handle;
            slots_->unload_bgm_lease = std::move(lease);
        }
    }
    res = {};
    if (!set_bgm_paused_hook_ && provider_api_.set_bgm_paused) {
        if (auto lease = DetourSlots::SetBgmPausedPool::acquire(this);
            lease && registry.hook_inline_essential("ark:fmod_audio",
                                                    reinterpret_cast<uintptr_t>(provider_api_.set_bgm_paused),
                                                    /*is_rva=*/false, nullptr,
                                                    lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            set_bgm_paused_hook_ = res.handle;
            slots_->set_bgm_paused_lease = std::move(lease);
        }
    }
    res = {};
    if (!set_bgm_volume_hook_ && provider_api_.set_bgm_volume) {
        if (auto lease = DetourSlots::SetBgmVolumePool::acquire(this);
            lease && registry.hook_inline_essential("ark:fmod_audio",
                                                    reinterpret_cast<uintptr_t>(provider_api_.set_bgm_volume),
                                                    /*is_rva=*/false, nullptr,
                                                    lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            set_bgm_volume_hook_ = res.handle;
            slots_->set_bgm_volume_lease = std::move(lease);
        }
    }
    res = {};
    if (!preload_sfx_internal_hook_ && provider_api_.preload_sfx_internal) {
        if (auto lease = DetourSlots::PreloadSfxPool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio",
                                                   reinterpret_cast<uintptr_t>(provider_api_.preload_sfx_internal),
                                                   /*is_rva=*/false, nullptr,
                                                   lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            preload_sfx_internal_hook_ = res.handle;
            slots_->preload_sfx_lease = std::move(lease);
        }
    }

    const auto* schedule_entry = reinterpret_cast<const void*>(provider_api_.schedule_sfx);
    std::array<uint8_t, 16> schedule_prefix{};
    const bool schedule_verified = schedule_entry && (static_bgm_ || (image_
        ? image_->read_pristine_code(reinterpret_cast<uintptr_t>(schedule_entry),
                                     schedule_prefix.data(), schedule_prefix.size()) &&
            bindings::AudioProviderView::matches_schedule_code(schedule_prefix.data())
        : bindings::AudioProviderView::matches_schedule_code(schedule_entry)));
    const bool delay_api_ready =
        (api_.channel_get_delay && api_.channel_set_delay) ||
        (api_.channel_control_get_delay && api_.channel_control_set_delay);
    if (!schedule_sfx_hook_ && gameplay_bgm_layout_verified_ && bindings_.get().verified_layout &&
        api_.basic_ready() && api_.channel_get_current_sound && api_.sound_get_defaults &&
        api_.channel_get_system_object && api_.system_get_software_format && api_.channel_get_dsp_clock &&
        delay_api_ready && api_.channel_stop &&
        schedule_verified) {
        if (auto lease = DetourSlots::ScheduleSfxPool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio", reinterpret_cast<uintptr_t>(schedule_entry),
                                                   false, nullptr, lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            schedule_sfx_hook_ = res.handle;
            slots_->schedule_sfx_lease = std::move(lease);
        }
    }

    res = {};
    if (!mixer_resume_hook_ && api_.system_mixer_resume) {
        if (auto lease = DetourSlots::MixerResumePool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio",
                                                   reinterpret_cast<uintptr_t>(api_.system_mixer_resume),
                                                   /*is_rva=*/false, nullptr,
                                                   lease.fn_ptr(), 200, &res, lease.next_slot_sink())) {
            mixer_resume_hook_ = res.handle;
            slots_->mixer_resume_lease = std::move(lease);
        }
    }
    res = {};
    if (!mixer_resume_c_hook_ && api_.system_mixer_resume_c &&
        reinterpret_cast<uintptr_t>(api_.system_mixer_resume_c) !=
            reinterpret_cast<uintptr_t>(api_.system_mixer_resume)) {
        if (auto lease = DetourSlots::MixerResumeCPool::acquire(this);
            lease && registry.hook_inline_verified("ark:fmod_audio",
                                                   reinterpret_cast<uintptr_t>(api_.system_mixer_resume_c),
                                                   /*is_rva=*/false, nullptr,
                                                   lease.fn_ptr(), 200, &res, lease.next_slot_sink())) {
            mixer_resume_c_hook_ = res.handle;
            slots_->mixer_resume_c_lease = std::move(lease);
        }
    }

    if (logger_) {
        logger_->log((provider_hooks_installed() || mixer_resume_hook_installed()) ? ARK_LOG_INFO : ARK_LOG_WARN,
                     "FmodAudio",
                     "Installed audio provider lifecycle hooks: loadBGM=" +
                         std::string(load_bgm_hook_ ? "1" : "0") +
                         " playBGM=" + (play_bgm_hook_ ? "1" : "0") +
                         " unloadBGM=" + (unload_bgm_hook_ ? "1" : "0") +
                         " setBGMPaused=" + (set_bgm_paused_hook_ ? "1" : "0") +
                         " setBGMVolume=" + (set_bgm_volume_hook_ ? "1" : "0") +
                         " preloadSFXInternal=" + (preload_sfx_internal_hook_ ? "1" : "0") +
                         " scheduleSFX=" + (schedule_sfx_hook_ ? "1" : "0") +
                         " mixerResumeGuard=" + (mixer_resume_hook_installed() ? "1" : "0"));
    }
    return provider_hooks_installed() || mixer_resume_hook_installed();
}

bool FmodAudioService::install_essential_vfs_redirect_hooks(core::NativeHookRegistry& registry) {
    ensure_symbols_resolved();
    if (!registry.is_inline_hooking_available() &&
        !registry.is_safe_mode_essential_inline_hooking_available()) {
        return false;
    }
    if (!provider_api_.load_bgm && !provider_api_.preload_sfx_internal) {
        return false;
    }

    registry_ = &registry;

    ArkHookResult res{};
    if (!load_bgm_hook_ && provider_api_.load_bgm) {
        if (auto lease = DetourSlots::LoadBgmPool::acquire(this);
            lease && registry.hook_inline_essential("ark:fmod_audio",
                                                    reinterpret_cast<uintptr_t>(provider_api_.load_bgm),
                                                    /*is_rva=*/false, nullptr,
                                                    lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            load_bgm_hook_ = res.handle;
            slots_->load_bgm_lease = std::move(lease);
        }
    }
    res = {};
    if (!set_bgm_paused_hook_ && provider_api_.set_bgm_paused) {
        if (auto lease = DetourSlots::SetBgmPausedPool::acquire(this);
            lease && registry.hook_inline_essential("ark:fmod_audio",
                                                    reinterpret_cast<uintptr_t>(provider_api_.set_bgm_paused),
                                                    /*is_rva=*/false, nullptr,
                                                    lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            set_bgm_paused_hook_ = res.handle;
            slots_->set_bgm_paused_lease = std::move(lease);
        }
    }
    res = {};
    if (!set_bgm_volume_hook_ && provider_api_.set_bgm_volume) {
        if (auto lease = DetourSlots::SetBgmVolumePool::acquire(this);
            lease && registry.hook_inline_essential("ark:fmod_audio",
                                                    reinterpret_cast<uintptr_t>(provider_api_.set_bgm_volume),
                                                    /*is_rva=*/false, nullptr,
                                                    lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            set_bgm_volume_hook_ = res.handle;
            slots_->set_bgm_volume_lease = std::move(lease);
        }
    }
    res = {};
    if (!preload_sfx_internal_hook_ && provider_api_.preload_sfx_internal) {
        if (auto lease = DetourSlots::PreloadSfxPool::acquire(this);
            lease && registry.hook_inline_essential("ark:fmod_audio",
                                                    reinterpret_cast<uintptr_t>(provider_api_.preload_sfx_internal),
                                                    /*is_rva=*/false, nullptr,
                                                    lease.fn_ptr(), 100, &res, lease.next_slot_sink())) {
            preload_sfx_internal_hook_ = res.handle;
            slots_->preload_sfx_lease = std::move(lease);
        }
    }

    const bool ok = load_bgm_hook_ != 0 || preload_sfx_internal_hook_ != 0;
    if (logger_) {
        logger_->log(ok ? ARK_LOG_INFO : ARK_LOG_WARN, "FmodAudio",
                     "Installed Safe Mode essential VFS audio redirect hooks: loadBGM=" +
                         std::string(load_bgm_hook_ ? "1" : "0") +
                         " preloadSFXInternal=" + (preload_sfx_internal_hook_ ? "1" : "0"));
    }
    return ok;
}

void FmodAudioService::uninstall_provider_hooks() {
    // Close trampoline admission first so no new callback enters the service while unhooking,
    // while retaining retired_next forwarding for any already-dispatched detour.
    if (slots_) {
        slots_->load_bgm_lease.release();
        slots_->play_bgm_lease.release();
        slots_->unload_bgm_lease.release();
        slots_->set_bgm_paused_lease.release();
        slots_->set_bgm_volume_lease.release();
        slots_->preload_sfx_lease.release();
        slots_->schedule_sfx_lease.release();
        slots_->mixer_resume_lease.release();
        slots_->mixer_resume_c_lease.release();
    }
    if (registry_) {
        if (load_bgm_hook_) registry_->unhook(load_bgm_hook_, "ark:fmod_audio");
        if (play_bgm_hook_) registry_->unhook(play_bgm_hook_, "ark:fmod_audio");
        if (unload_bgm_hook_) registry_->unhook(unload_bgm_hook_, "ark:fmod_audio");
        if (set_bgm_paused_hook_) registry_->unhook(set_bgm_paused_hook_, "ark:fmod_audio");
        if (set_bgm_volume_hook_) registry_->unhook(set_bgm_volume_hook_, "ark:fmod_audio");
        if (preload_sfx_internal_hook_) registry_->unhook(preload_sfx_internal_hook_, "ark:fmod_audio");
        if (schedule_sfx_hook_) registry_->unhook(schedule_sfx_hook_, "ark:fmod_audio");
        if (mixer_resume_hook_) registry_->unhook(mixer_resume_hook_, "ark:fmod_audio");
        if (mixer_resume_c_hook_) registry_->unhook(mixer_resume_c_hook_, "ark:fmod_audio");
    }
    load_bgm_hook_ = 0;
    play_bgm_hook_ = 0;
    unload_bgm_hook_ = 0;
    set_bgm_paused_hook_ = 0;
    set_bgm_volume_hook_ = 0;
    preload_sfx_internal_hook_ = 0;
    schedule_sfx_hook_ = 0;
    mixer_resume_hook_ = 0;
    mixer_resume_c_hook_ = 0;
    {
        std::lock_guard lock(mixer_resume_mutex_);
        pending_mixer_resume_system_ = nullptr;
        pending_mixer_resume_fn_ = nullptr;
        pending_mixer_resume_retries_ = 0;
        next_mixer_resume_retry_ms_ = 0;
        has_pending_mixer_resume_.store(false, std::memory_order_release);
    }
    bgm_override_rate_.store(0.0f, std::memory_order_release);
    sdk_owned_bgm_slots_.store(0, std::memory_order_release);
    clear_scheduled_sfx();
    registry_ = nullptr;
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
    bind(provider.unload_sfx, "audio_provider_unload_sfx");
    bind(provider.set_sfx_volume, "audio_provider_set_sfx_volume");
    bind(provider.preload_sfx_internal, "audio_provider_preload_sfx_internal");
    bind(provider.schedule_sfx, "audio_provider_schedule_sfx");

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

void* FmodAudioService::resolve_bgm_provider(int channel) const noexcept {
    if (channel < 0) return nullptr;
    void* provider = resolve_audio_provider();
    if (!provider) return nullptr;
    // Guard against indexing out-of-bounds or completely uninitialized BGM slots.
    if (static_bgm_) {
        const bindings::AudioProviderView view(provider, bindings_.get());
        const size_t slot_count = view.bgm_slot_count();
        if (slot_count > 0 && static_cast<size_t>(channel) >= slot_count) {
            return nullptr;
        }
        if (!view.bgm_sound_at(static_cast<size_t>(channel)) &&
            !view.bgm_channel_at(static_cast<size_t>(channel))) {
            return nullptr;
        }
    } else if (gameplay_bgm_layout_verified_) {
        const bindings::AudioProviderView view(provider, bindings_.get());
        const size_t slot_count = view.bgm_slot_count();
        if (slot_count > 0 &&
            (static_cast<size_t>(channel) >= slot_count ||
             (!view.bgm_sound_at(static_cast<size_t>(channel)) &&
              !view.bgm_channel_at(static_cast<size_t>(channel))))) {
            return nullptr;
        }
    }
    return provider;
}

void FmodAudioService::set_interrupted(bool value) {
    if (interrupted_.exchange(value, std::memory_order_acq_rel) != value) {
        invalidate_channel();
        emit_state_event(value ? AudioStateEventKind::Interrupted : AudioStateEventKind::Recovered);
    }
}

void FmodAudioService::forget_song() {
    cached_group_.store(nullptr, std::memory_order_release);
    invalidate_channel();
    std::lock_guard lock(rate_diag_mutex_);
    last_rate_diag_code_.clear();
}

void FmodAudioService::invalidate_channel() {
    ++source_generation_;
    last_pitch_dsp_stages_.store(0, std::memory_order_release);
    rate_fallback_active_.store(false, std::memory_order_release);
    cached_channel_.store(nullptr, std::memory_order_release);
    base_frequency_.store(0.0f, std::memory_order_release);
    applied_rate_.store(-1.0f, std::memory_order_release);
    void* old_ch = pitch_dsp_channel_.exchange(nullptr, std::memory_order_acq_rel);
    detach_pitch_dsp_slot(old_ch, pitch_dsp_stage2_);
    detach_pitch_dsp_slot(old_ch, pitch_dsp_);
    detach_fft_dsp();
    reset_dsp_clock_anchor();
}

void FmodAudioService::on_load_bgm_post(void* provider, const char* path, int slot) {
    if (provider) {
        live_provider_.store(provider, std::memory_order_release);
    }
    const std::string_view path_sv = path ? std::string_view(path) : std::string_view{};
    const bool is_song = is_song_audio_path(path_sv);
    if (slot == 0 || is_song) {
        song_audio_active_.store(is_song, std::memory_order_release);
        active_scope_.store(classify_audio_scope(path_sv, is_song), std::memory_order_release);
    }
    if (slot == 0 || in_sdk_bgm_call_flag()) {
        if (slot >= 0) {
            active_bgm_channel_.store(slot, std::memory_order_release);
        }
    }
    if (slot == 0 && schedule_sfx_hook_) clear_scheduled_sfx();
    if (logger_ && diag_load_logs_.fetch_add(1, std::memory_order_relaxed) < 24) {
        logger_->log(ARK_LOG_INFO, "FmodAudio",
                     "loadBGM(slot=" + std::to_string(slot) + ", " +
                         (is_song ? "song" : "menu") + "): " + std::string(path_sv));
    }
    forget_song();
    emit_state_event(AudioStateEventKind::SourceChanged);
    if (is_song) {
        const float rate = desired_song_rate_.load(std::memory_order_acquire);
        if (std::fabs(rate - 1.0f) > 1e-4f) {
            (void)set_active_bgm_rate(rate);
        }
    }
}

void FmodAudioService::on_play_bgm_post(void* provider, bool /*loop*/, int start_ms, int slot) {
    if (provider) {
        live_provider_.store(provider, std::memory_order_release);
    }
    // Native FMOD AudioProvider::playBGM takes (self, loop, channel, delay_ms),
    // so the BGM slot index arrives in arg2 (`start_ms`) when baseline/static bindings are active.
    const int effective_slot = (static_bgm_ || baseline_provider_layout_) ? start_ms : slot;
    if (effective_slot == 0 || in_sdk_bgm_call_flag()) {
        if (effective_slot >= 0) {
            active_bgm_channel_.store(effective_slot, std::memory_order_release);
        }
    }
    last_bgm_playing_.store(true, std::memory_order_release);
    last_bgm_paused_.store(false, std::memory_order_release);
    if (effective_slot == 0) {
        // playBGM creates/resumes a fresh channel inside slot 0's ChannelGroup; force rate re-application.
        invalidate_channel();
        emit_state_event(AudioStateEventKind::ChannelRebuilt);
        if (fft_lease_count_.load(std::memory_order_acquire) > 0u) {
            std::lock_guard lock(fft_mutex_);
            ensure_fft_dsp_attached_locked();
        }
        if (!song_audio_active_.load(std::memory_order_acquire) || interrupted()) return;
        const float rate = desired_song_rate_.load(std::memory_order_acquire);
        (void)set_active_bgm_rate(rate);
    }
}

void* FmodAudioService::resolve_channel(void* channel_or_group) {
    if (!channel_or_group) return nullptr;
    ensure_symbols_resolved();

    void* prev_cached = cached_channel_.load(std::memory_order_acquire);
    void* resolved = channel_or_group;
    // Always query FMOD_CHANNELGROUP -> child FMOD_CHANNEL because Arcaea's
    // audio provider reuses the same ChannelGroup* across song plays
    // while allocating a fresh FMOD_CHANNEL* inside it.
    if (api_.group_get_num_channels && api_.group_get_channel) {
        int count = 0;
        const int rc_num = api_.group_get_num_channels(channel_or_group, &count);
        if (rc_num == 0) {
            if (count <= 0) {
                if (prev_cached) invalidate_channel();
                // Valid ChannelGroup with no active channel yet (e.g. between loadBGM and playBGM).
                // Never pass the ChannelGroup* itself to FMOD_Channel_* (produces rc=30 INVALID_HANDLE).
                return nullptr;
            }
            void* ch = nullptr;
            if (api_.group_get_channel(channel_or_group, 0, &ch) == 0 && ch != nullptr) {
                resolved = ch;
            } else {
                if (prev_cached) invalidate_channel();
                return nullptr;
            }
        }
    }

    const bool rebuilt = (prev_cached != nullptr && prev_cached != resolved);
    if (rebuilt) invalidate_channel();
    cached_group_.store(channel_or_group, std::memory_order_release);
    cached_channel_.store(resolved, std::memory_order_release);
    if (rebuilt) {
        emit_state_event(AudioStateEventKind::ChannelRebuilt);
    }
    return resolved;
}

AudioStatusSnapshot FmodAudioService::audio_status() const {
    AudioStatusSnapshot snap{};
    snap.scope = active_scope_.load(std::memory_order_acquire);
    snap.source_generation = source_generation();
    snap.monotonic_ms = monotonic_now_ms();
    snap.active_bgm_channel = active_bgm_channel_.load(std::memory_order_acquire);
    snap.mixer_resume_swallowed = mixer_resume_swallowed_count();
    snap.backend_ready = ready();
    snap.provider_ready = provider_ready();
    snap.interrupted = interrupted();

    void* ch = cached_channel_.load(std::memory_order_acquire);
    snap.channel_resolved = (ch != nullptr);
    snap.playing = last_bgm_playing_.load(std::memory_order_acquire);
    snap.paused = last_bgm_paused_.load(std::memory_order_acquire);

    if (!snap.interrupted) {
        if (void* prov = resolve_bgm_provider(snap.active_bgm_channel);
            prov && provider_api_.get_bgm_position) {
            try {
                const int32_t raw_pos = static_cast<int32_t>(
                    provider_api_.get_bgm_position(prov, snap.active_bgm_channel));
                snap.position_ms = scale_ms(std::max(0, raw_pos), source_rate(snap.active_bgm_channel));
            } catch (...) {
                snap.position_ms = 0;
            }
        } else if (ch && api_.channel_get_position) {
            uint32_t raw_pos = 0;
            if (api_.channel_get_position(ch, &raw_pos, FmodApiTable::kTimeUnitMs) == 0 &&
                raw_pos <= static_cast<uint32_t>(INT32_MAX)) {
                snap.position_ms = scale_ms(static_cast<int32_t>(raw_pos), source_rate(snap.active_bgm_channel));
            }
        }

        if (api_.sound_get_length) {
            void* sound = nullptr;
            if (gameplay_bgm_layout_verified_ && snap.active_bgm_channel >= 0) {
                if (void* prov = resolve_audio_provider()) {
                    const bindings::AudioProviderView view(prov, bindings_.get());
                    if (static_cast<size_t>(snap.active_bgm_channel) < view.bgm_slot_count()) {
                        sound = view.bgm_sound_at(static_cast<size_t>(snap.active_bgm_channel));
                    }
                }
            }
            if (!sound && ch && api_.channel_get_current_sound) {
                (void)api_.channel_get_current_sound(ch, &sound);
            }
            if (sound) {
                uint32_t raw_len = 0;
                if (api_.sound_get_length(sound, &raw_len, FmodApiTable::kTimeUnitMs) == 0 &&
                    raw_len > 0 && raw_len <= static_cast<uint32_t>(INT32_MAX)) {
                    snap.length_ms = scale_ms(static_cast<int32_t>(raw_len), source_rate(snap.active_bgm_channel));
                }
            }
        }

        void* live_ch = ch;
        if (!live_ch && (gameplay_bgm_layout_verified_ || static_bgm_) && snap.active_bgm_channel >= 0) {
            if (void* prov = resolve_audio_provider()) {
                const bindings::AudioProviderView view(prov, bindings_.get());
                if (static_cast<size_t>(snap.active_bgm_channel) < view.bgm_slot_count()) {
                    live_ch = view.bgm_channel_at(static_cast<size_t>(snap.active_bgm_channel));
                }
            }
        }
        if (live_ch) {
            if (api_.channel_control_is_playing) {
                bool native_playing = false;
                if (api_.channel_control_is_playing(live_ch, &native_playing) == 0) {
                    snap.playing = native_playing;
                }
            } else if (api_.channel_is_playing) {
                int p = 0;
                if (api_.channel_is_playing(live_ch, &p) == 0) {
                    snap.playing = (p != 0);
                }
            }
            if (api_.channel_control_get_paused) {
                bool native_paused = false;
                if (api_.channel_control_get_paused(live_ch, &native_paused) == 0) {
                    snap.paused = native_paused;
                }
            } else if (api_.channel_get_paused) {
                int pa = 0;
                if (api_.channel_get_paused(live_ch, &pa) == 0) {
                    snap.paused = (pa != 0);
                }
            }
        }
    }

    const auto& caller = core::current_owner();
    {
        std::lock_guard lock(bgm_control_mutex_);
        const bool bgm_active = bgm_control_active_.load(std::memory_order_acquire);
        snap.bgm_control_busy = bgm_active;
        snap.bgm_control_owned = bgm_active && ((caller && bgm_controller_ == caller) ||
                                                (!caller && !bgm_controller_));
        snap.song_control_busy = static_cast<bool>(song_controller_);
        snap.song_control_owned = song_controller_ && (song_controller_ == caller);
    }
    return snap;
}

std::string FmodAudioService::bgm_control_owner() const {
    std::lock_guard lock(bgm_control_mutex_);
    if (!bgm_control_active_.load(std::memory_order_acquire)) return {};
    if (!bgm_control_owner_.empty()) return bgm_control_owner_;
    return bgm_controller_ ? bgm_controller_->mod_id : std::string{};
}

std::string FmodAudioService::song_control_owner() const {
    std::lock_guard lock(bgm_control_mutex_);
    return (song_controller_ && song_controller_->active()) ? song_controller_->mod_id : std::string{};
}

uint64_t FmodAudioService::subscribe_audio_state(std::string_view owner_mod_id, AudioStateCallbackFn cb) {
    if (!cb || owner_mod_id.empty()) return 0;
    const auto caller = core::current_owner();
    if (caller && (!caller->active() || caller->mod_id != owner_mod_id)) return 0;
    if (caller &&
        caller->budget().try_reserve(core::BudgetBucket::MountsAndSubscriptions, 1) != core::BudgetRejectCode::Ok) {
        return 0;
    }
    std::lock_guard lock(state_sub_mutex_);
    if (!ownership_.track(owner_mod_id, [this](std::string_view id) { unregister_mod(id); }, 400)) {
        if (caller) caller->budget().release(core::BudgetBucket::MountsAndSubscriptions, 1);
        return 0;
    }
    const uint64_t id = next_state_sub_id_++;
    state_subs_.push_back(AudioStateSubscriber{
        id,
        std::string(owner_mod_id),
        caller,
        std::make_shared<std::atomic<bool>>(true),
        core::owned_callback(std::move(cb)),
    });
    return id;
}

bool FmodAudioService::unsubscribe_audio_state(uint64_t handle) {
    if (handle == 0) return false;
    std::lock_guard lock(state_sub_mutex_);
    for (auto it = state_subs_.begin(); it != state_subs_.end(); ++it) {
        if (it->id == handle) {
            if (!core::same_owner(it->owner)) return false;
            if (it->alive) it->alive->store(false, std::memory_order_release);
            if (it->owner) {
                if (auto* ledger = it->owner->budget_if_allocated()) {
                    ledger->release(core::BudgetBucket::MountsAndSubscriptions, 1);
                }
            }
            state_subs_.erase(it);
            return true;
        }
    }
    return false;
}

void FmodAudioService::clear_audio_state_subscribers() {
    std::lock_guard lock(state_sub_mutex_);
    for (auto& sub : state_subs_) {
        if (sub.alive) sub.alive->store(false, std::memory_order_release);
        if (sub.owner) {
            if (auto* ledger = sub.owner->budget_if_allocated()) {
                ledger->release(core::BudgetBucket::MountsAndSubscriptions, 1);
            }
        }
    }
    state_subs_.clear();
    last_state_sig_.reset();
}

void FmodAudioService::emit_state_event(AudioStateEventKind kind) {
    if (kind == AudioStateEventKind::None) return;
    if (!service_alive_->load(std::memory_order_acquire)) return;
    {
        std::lock_guard lock(state_sub_mutex_);
        if (state_subs_.empty()) return;
    }

    const AudioRateStatus rate = rate_status();
    const AudioScope scope = active_scope_.load(std::memory_order_acquire);
    const bool interrupted_now = interrupted();
    StateEventSignature sig{};
    sig.kind = kind;
    sig.source_generation = rate.source_generation;
    sig.scope = scope;
    sig.applied_millis = static_cast<int32_t>(std::lround(rate.applied_rate * 1000.0f));
    sig.interrupted = interrupted_now;
    sig.fallback_active = rate.fallback_active;
    sig.channel_resolved = rate.channel_resolved;
    sig.diagnostic_code = rate.diagnostic_code;

    AudioStateEvent ev{};
    {
        std::lock_guard lock(state_sub_mutex_);
        if (state_subs_.empty()) return;
        if (last_state_sig_.has_value() && *last_state_sig_ == sig) return;
        last_state_sig_ = std::move(sig);
        ev.kind = kind;
        ev.sequence = ++state_event_seq_;
        ev.source_generation = rate.source_generation;
        ev.monotonic_ms = monotonic_now_ms();
        ev.scope = scope;
        ev.applied_rate = rate.applied_rate;
        ev.measured_rate = rate.measured_rate;
        ev.interrupted = interrupted_now;
        ev.fallback_active = rate.fallback_active;
        ev.channel_resolved = rate.channel_resolved;
        ev.diagnostic_code = rate.diagnostic_code;
    }

    auto* d = active_dispatcher();
    const bool on_main = !d || !d->has_main_thread() || d->is_main_thread();
    if (on_main) {
        dispatch_state_event_now(ev);
    } else {
        auto alive = service_alive_;
        d->post([this, alive = std::move(alive), ev = std::move(ev)]() {
            if (alive && alive->load(std::memory_order_acquire)) {
                dispatch_state_event_now(ev);
            }
        });
    }
}

void FmodAudioService::dispatch_state_event_now(const AudioStateEvent& ev) {
    std::vector<AudioStateSubscriber> snap;
    {
        std::lock_guard lock(state_sub_mutex_);
        if (state_subs_.empty()) return;
        snap = state_subs_;
    }
    for (const auto& sub : snap) {
        if (!sub.alive || !sub.alive->load(std::memory_order_acquire)) continue;
        if (sub.owner && !sub.owner->active()) continue;
        if (!sub.cb) continue;
        try {
            sub.cb(ev);
        } catch (...) {
            // Isolate subscriber failures so remaining listeners still receive notifications.
        }
    }
}

} // namespace ark::runtime
