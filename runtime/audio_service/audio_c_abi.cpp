#include "audio_service/audio_c_abi.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <string_view>

#include "audio_service/fmod_audio_service.hpp"
#include "host/generated/ark_audio_api.generated.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {
namespace {

void copy_fixed_str(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

bool valid_utf8_arg(const char* ptr, size_t len, bool allow_empty, std::string_view& out) noexcept {
    if (!ptr) {
        if (len != 0 || !allow_empty) return false;
        out = {};
        return true;
    }
    if (len == 0) {
        out = std::string_view(ptr);
        return allow_empty || !out.empty();
    }
    if (len > 4096u) return false;
    out = std::string_view(ptr, len);
    return true;
}

void fill_c_rate_status(const AudioRateStatus& src, ArkAudioRateStatus& dst) noexcept {
    const uint32_t sz = dst.struct_size;
    std::memset(&dst, 0, sizeof(dst));
    dst.struct_size = sz ? sz : static_cast<uint32_t>(sizeof(ArkAudioRateStatus));
    dst.pitch_dsp_stages = static_cast<uint32_t>(std::max<int32_t>(0, src.pitch_dsp_stages));
    dst.source_generation = src.source_generation;
    dst.write_version = src.write_version;
    dst.requested_rate = src.requested_rate;
    dst.applied_rate = src.has_applied_rate ? src.applied_rate : 0.0f;
    dst.measured_rate = src.measured_rate.value_or(0.0f);
    dst.source_rate = src.source_rate;
    dst.has_applied_rate = src.has_applied_rate ? 1 : 0;
    dst.has_measured_rate = src.measured_rate.has_value() ? 1 : 0;
    dst.source_override = src.source_override ? 1 : 0;
    dst.pitch_preserve = src.pitch_preserve ? 1 : 0;
    dst.fallback_active = src.fallback_active ? 1 : 0;
    dst.interrupted = src.interrupted ? 1 : 0;
    dst.channel_resolved = src.channel_resolved ? 1 : 0;
    copy_fixed_str(dst.diagnostic_code, sizeof(dst.diagnostic_code), src.diagnostic_code);
}

void fill_c_state_event(const AudioStateEvent& src, ArkAudioStateEvent& dst) noexcept {
    std::memset(&dst, 0, sizeof(dst));
    dst.struct_size = static_cast<uint32_t>(sizeof(ArkAudioStateEvent));
    dst.event_kind = static_cast<uint32_t>(src.kind);
    dst.sequence = src.sequence;
    dst.source_generation = src.source_generation;
    dst.monotonic_ms = src.monotonic_ms;
    dst.scope = static_cast<uint32_t>(src.scope);
    dst.applied_rate = src.applied_rate;
    dst.measured_rate = src.measured_rate.value_or(0.0f);
    dst.has_measured_rate = src.measured_rate.has_value() ? 1 : 0;
    dst.interrupted = src.interrupted ? 1 : 0;
    dst.fallback_active = src.fallback_active ? 1 : 0;
    dst.channel_resolved = src.channel_resolved ? 1 : 0;
    copy_fixed_str(dst.diagnostic_code, sizeof(dst.diagnostic_code), src.diagnostic_code);
}

uint32_t map_waveform_state(AudioWaveformState s) noexcept {
    switch (s) {
        case AudioWaveformState::Queued: return ARK_AUDIO_WAVEFORM_QUEUED;
        case AudioWaveformState::Decoding: return ARK_AUDIO_WAVEFORM_DECODING;
        case AudioWaveformState::Succeeded: return ARK_AUDIO_WAVEFORM_SUCCEEDED;
        case AudioWaveformState::Failed: return ARK_AUDIO_WAVEFORM_FAILED;
        case AudioWaveformState::Cancelled: return ARK_AUDIO_WAVEFORM_CANCELLED;
        case AudioWaveformState::TimedOut: return ARK_AUDIO_WAVEFORM_TIMED_OUT;
        default: return ARK_AUDIO_WAVEFORM_UNKNOWN;
    }
}

} // namespace

AudioCAbiBridge* AudioCAbiBridge::active_instance() noexcept {
    return core::ServiceInstanceSlot<AudioCAbiBridge>::get();
}

core::OwnerToken AudioCAbiBridge::resolve_caller(const ArkModContext* ctx, int32_t& out_err) const noexcept {
    out_err = ARK_AUDIO_OK;
    if (!ctx) {
        out_err = ARK_AUDIO_ERR_UNAUTHORIZED;
        return {};
    }
    if (!cfg_.authenticate_context) {
        out_err = ARK_AUDIO_ERR_UNAVAILABLE;
        return {};
    }
    auto owner = cfg_.authenticate_context(ctx);
    if (!owner || !owner->active()) {
        out_err = ARK_AUDIO_ERR_UNAUTHORIZED;
        return {};
    }
    return owner;
}

bool AudioCAbiBridge::check_main_thread() const noexcept {
    return !cfg_.is_main_thread || cfg_.is_main_thread();
}

AudioCAbiBridge::AudioCAbiBridge(AudioCAbiBridgeConfig cfg) : cfg_(std::move(cfg)) {
    auto fn_get_status = +[](const ArkModContext* ctx, ArkAudioStatus* out) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!out || out->struct_size < sizeof(ArkAudioStatus)) return ARK_AUDIO_ERR_INVALID_ARG;
        core::OwnerToken caller;
        if (ctx && self->cfg_.authenticate_context) {
            caller = self->cfg_.authenticate_context(ctx);
            if (!caller || !caller->active()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        }
        core::OwnerScope scope(caller);
        const auto snap = self->cfg_.audio->audio_status();
        const uint32_t sz = out->struct_size;
        std::memset(out, 0, sizeof(*out));
        out->struct_size = sz;
        out->scope = static_cast<uint32_t>(snap.scope);
        out->source_generation = snap.source_generation;
        out->monotonic_ms = snap.monotonic_ms;
        out->position_ms = snap.position_ms;
        out->length_ms = snap.length_ms;
        out->active_bgm_channel = snap.active_bgm_channel;
        out->mixer_resume_swallowed = snap.mixer_resume_swallowed;
        out->backend_ready = snap.backend_ready ? 1 : 0;
        out->provider_ready = snap.provider_ready ? 1 : 0;
        out->channel_resolved = snap.channel_resolved ? 1 : 0;
        out->interrupted = snap.interrupted ? 1 : 0;
        out->playing = snap.playing ? 1 : 0;
        out->paused = snap.paused ? 1 : 0;
        out->bgm_control_busy = snap.bgm_control_busy ? 1 : 0;
        out->bgm_control_owned = snap.bgm_control_owned ? 1 : 0;
        out->song_control_busy = snap.song_control_busy ? 1 : 0;
        out->song_control_owned = snap.song_control_owned ? 1 : 0;
        return ARK_AUDIO_OK;
    };

    auto fn_get_rate_status = +[](const ArkModContext* ctx, ArkAudioRateStatus* out) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!out || out->struct_size < sizeof(ArkAudioRateStatus)) return ARK_AUDIO_ERR_INVALID_ARG;
        if (ctx && self->cfg_.authenticate_context) {
            auto caller = self->cfg_.authenticate_context(ctx);
            if (!caller || !caller->active()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        }
        fill_c_rate_status(self->cfg_.audio->rate_status(), *out);
        return ARK_AUDIO_OK;
    };

    auto fn_acquire_bgm = +[](const ArkModContext* ctx, uint32_t /*flags*/) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!self->check_main_thread()) return ARK_AUDIO_ERR_WRONG_THREAD;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        if (!owner->permits(ARK_CAP_AUDIO_CONTROL)) return ARK_AUDIO_ERR_PERMISSION_DENIED;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        if (!self->cfg_.audio->provider_ready()) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (self->cfg_.audio->active_scope() == AudioScope::GameplaySong) {
            if (self->cfg_.audio->sandbox_mode() != ARK_SANDBOX_OFFLINE) {
                return ARK_AUDIO_ERR_NOT_OFFLINE;
            }
            if (self->cfg_.audio->song_busy(owner)) {
                return ARK_AUDIO_ERR_CONFLICT;
            }
            if (self->cfg_.isolation) {
                if (!self->cfg_.isolation->allows_playfield_mutation(owner->mod_id)) {
                    return ARK_AUDIO_ERR_CONFLICT;
                }
                if (!self->cfg_.isolation->protect_write(nullptr, 0, "ark_audio_acquire_bgm")) {
                    return ARK_AUDIO_ERR_NOT_OFFLINE;
                }
            }
        }
        if (self->cfg_.audio->acquire_bgm_control(owner->mod_id)) return ARK_AUDIO_OK;
        return ARK_AUDIO_ERR_CONFLICT;
    };

    auto fn_release_bgm = +[](const ArkModContext* ctx) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!self->check_main_thread()) return ARK_AUDIO_ERR_WRONG_THREAD;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        return self->cfg_.audio->release_bgm_control(owner->mod_id) ? ARK_AUDIO_OK : ARK_AUDIO_ERR_NOT_FOUND;
    };

    auto fn_control_bgm = +[](const ArkModContext* ctx, const ArkAudioBgmCommand* cmd,
                              ArkAudioBgmReceipt* out) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!cmd || cmd->struct_size < sizeof(ArkAudioBgmCommand)) return ARK_AUDIO_ERR_INVALID_ARG;
        if (out && out->struct_size < sizeof(ArkAudioBgmReceipt)) return ARK_AUDIO_ERR_INVALID_ARG;
        if (!self->check_main_thread()) return ARK_AUDIO_ERR_WRONG_THREAD;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        if (!owner->permits(ARK_CAP_AUDIO_CONTROL)) return ARK_AUDIO_ERR_PERMISSION_DENIED;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        auto* audio = self->cfg_.audio;
        if (!audio->provider_ready()) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (cmd->channel < 0 || cmd->channel > 16) return ARK_AUDIO_ERR_INVALID_ARG;

        const bool mutates_gameplay_pos =
            (cmd->op == ARK_AUDIO_BGM_LOAD || cmd->op == ARK_AUDIO_BGM_PLAY ||
             cmd->op == ARK_AUDIO_BGM_PAUSE || cmd->op == ARK_AUDIO_BGM_RESUME ||
             cmd->op == ARK_AUDIO_BGM_UNLOAD || cmd->op == ARK_AUDIO_BGM_SEEK);
        if (mutates_gameplay_pos && audio->active_scope() == AudioScope::GameplaySong) {
            if (audio->sandbox_mode() != ARK_SANDBOX_OFFLINE) {
                return ARK_AUDIO_ERR_NOT_OFFLINE;
            }
            if (self->cfg_.isolation) {
                if (!self->cfg_.isolation->allows_playfield_mutation(owner->mod_id)) {
                    return ARK_AUDIO_ERR_CONFLICT;
                }
                if (!self->cfg_.isolation->protect_write(nullptr, 0, "ark_audio_bgm_command")) {
                    return ARK_AUDIO_ERR_NOT_OFFLINE;
                }
            }
        }
        if (mutates_gameplay_pos && audio->song_busy(owner)) {
            return ARK_AUDIO_ERR_CONFLICT;
        }

        bool ok = false;
        int32_t rc = ARK_AUDIO_OK;
        switch (cmd->op) {
            case ARK_AUDIO_BGM_LOAD: {
                std::string_view p;
                if (!valid_utf8_arg(cmd->path, cmd->path_len, false, p)) return ARK_AUDIO_ERR_INVALID_ARG;
                ok = audio->load_bgm(p, cmd->channel);
                break;
            }
            case ARK_AUDIO_BGM_PLAY:
                ok = audio->play_bgm((cmd->flags & ARK_AUDIO_BGM_FLAG_LOOP) != 0, cmd->position_ms, cmd->channel);
                break;
            case ARK_AUDIO_BGM_PAUSE:
                ok = audio->set_bgm_paused(true, cmd->channel);
                break;
            case ARK_AUDIO_BGM_RESUME:
                ok = audio->set_bgm_paused(false, cmd->channel);
                break;
            case ARK_AUDIO_BGM_UNLOAD:
                ok = audio->unload_bgm(cmd->channel);
                break;
            case ARK_AUDIO_BGM_SEEK:
                if (cmd->position_ms < 0) return ARK_AUDIO_ERR_INVALID_ARG;
                ok = audio->set_bgm_position(cmd->position_ms, cmd->channel);
                break;
            case ARK_AUDIO_BGM_SET_VOLUME:
                if (!std::isfinite(cmd->volume) || cmd->volume < 0.0f || cmd->volume > 4.0f) {
                    return ARK_AUDIO_ERR_INVALID_ARG;
                }
                ok = audio->set_bgm_volume(cmd->volume, cmd->channel);
                break;
            case ARK_AUDIO_BGM_GET_POSITION:
                ok = true;
                break;
            default:
                return ARK_AUDIO_ERR_INVALID_ARG;
        }
        if (!ok) rc = audio->interrupted() ? ARK_AUDIO_ERR_INTERRUPTED : ARK_AUDIO_ERR_FAILED;
        if (out) {
            const uint32_t sz = out->struct_size;
            std::memset(out, 0, sizeof(*out));
            out->struct_size = sz;
            out->status_code = rc;
            const auto st = audio->audio_status();
            out->source_generation = st.source_generation;
            out->position_ms = audio->get_bgm_position(cmd->channel);
            out->length_ms = st.length_ms;
            out->paused = st.paused ? 1 : 0;
            out->playing = st.playing ? 1 : 0;
        }
        return rc;
    };

    auto fn_set_song_rate = +[](const ArkModContext* ctx, const ArkAudioRateRequest* req,
                                ArkAudioRateStatus* out) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!req || req->struct_size < sizeof(ArkAudioRateRequest)) return ARK_AUDIO_ERR_INVALID_ARG;
        if (out && out->struct_size < sizeof(ArkAudioRateStatus)) return ARK_AUDIO_ERR_INVALID_ARG;
        if (!std::isfinite(req->rate) || req->rate < FmodAudioService::kMinPlaybackRate ||
            req->rate > FmodAudioService::kMaxPlaybackRate) {
            return ARK_AUDIO_ERR_INVALID_ARG;
        }
        if (!self->check_main_thread()) return ARK_AUDIO_ERR_WRONG_THREAD;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        if (!owner->permits(ARK_CAP_AUDIO_CONTROL)) return ARK_AUDIO_ERR_PERMISSION_DENIED;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        auto* audio = self->cfg_.audio;
        if (audio->sandbox_mode() != ARK_SANDBOX_OFFLINE) return ARK_AUDIO_ERR_NOT_OFFLINE;
        if (req->expected_source_generation != 0 &&
            audio->source_generation() != req->expected_source_generation) {
            return ARK_AUDIO_ERR_STALE_GENERATION;
        }
        if (audio->song_busy(owner)) return ARK_AUDIO_ERR_CONFLICT;
        if (self->cfg_.isolation) {
            if (!self->cfg_.isolation->allows_playfield_mutation(owner->mod_id)) {
                return ARK_AUDIO_ERR_CONFLICT;
            }
            if (self->cfg_.isolation->has_result_session()) {
                if (!self->cfg_.isolation->protect_write(nullptr, 0, "ark_audio_song_rate")) {
                    return ARK_AUDIO_ERR_NOT_OFFLINE;
                }
            } else if (audio->provider_hooks_installed() &&
                       !self->cfg_.isolation->result_isolation_ready(self->cfg_.isolation->runtime_status())) {
                return ARK_AUDIO_ERR_NOT_OFFLINE;
            } else {
                self->cfg_.isolation->mark_session_modified("ark_audio_song_rate");
            }
        }
        const bool already_owned = audio->audio_status().song_control_owned;
        if (!audio->reserve_song(owner)) return ARK_AUDIO_ERR_CONFLICT;
        AudioRateStatus rst{};
        const bool pitch = (req->flags & ARK_AUDIO_RATE_FLAG_PITCH_PRESERVE) != 0;
        const bool allow_degrade = (req->flags & ARK_AUDIO_RATE_FLAG_ALLOW_DEGRADE) != 0;
        const bool sync_now = (req->flags & ARK_AUDIO_RATE_FLAG_SYNC_NOW) != 0;
        const bool ok = audio->apply_song_rate_and_pitch(req->rate, pitch, allow_degrade, sync_now, &rst);
        if (out) fill_c_rate_status(rst, *out);
        if (!ok) {
            if (!already_owned) audio->release_song(owner);
            if (rst.interrupted) return ARK_AUDIO_ERR_INTERRUPTED;
            return ARK_AUDIO_ERR_FAILED;
        }
        return rst.fallback_active ? ARK_AUDIO_DEGRADED : ARK_AUDIO_OK;
    };

    auto fn_play_sfx = +[](const ArkModContext* ctx, const ArkAudioSfxCommand* cmd) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!cmd || cmd->struct_size < sizeof(ArkAudioSfxCommand)) return ARK_AUDIO_ERR_INVALID_ARG;
        if (!self->check_main_thread()) return ARK_AUDIO_ERR_WRONG_THREAD;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        if (!owner->permits(ARK_CAP_AUDIO_CONTROL)) return ARK_AUDIO_ERR_PERMISSION_DENIED;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        auto* audio = self->cfg_.audio;
        if (cmd->op == ARK_AUDIO_SFX_UI_ID) {
            std::function<bool(int32_t)> play_ui;
            {
                std::lock_guard lock(self->mutex_);
                play_ui = self->cfg_.play_ui_sfx;
            }
            if (!play_ui) return ARK_AUDIO_ERR_UNAVAILABLE;
            return play_ui(cmd->sfx_id) ? ARK_AUDIO_OK : ARK_AUDIO_ERR_FAILED;
        }
        std::string_view p;
        if (!valid_utf8_arg(cmd->path, cmd->path_len, false, p)) return ARK_AUDIO_ERR_INVALID_ARG;
        if (!audio->provider_ready()) return ARK_AUDIO_ERR_UNAVAILABLE;
        switch (cmd->op) {
            case ARK_AUDIO_SFX_PRELOAD_FILE:
                return audio->preload_sfx_file(p) ? ARK_AUDIO_OK : ARK_AUDIO_ERR_FAILED;
            case ARK_AUDIO_SFX_PLAY_FILE:
                if (!std::isfinite(cmd->volume) || cmd->volume < 0.0f || cmd->volume > 4.0f) {
                    return ARK_AUDIO_ERR_INVALID_ARG;
                }
                return audio->play_sfx_file(p, cmd->loop != 0, cmd->volume) ? ARK_AUDIO_OK : ARK_AUDIO_ERR_FAILED;
            case ARK_AUDIO_SFX_STOP_FILE:
                return audio->stop_sfx_file(p) ? ARK_AUDIO_OK : ARK_AUDIO_ERR_FAILED;
            case ARK_AUDIO_SFX_SET_FILE_VOLUME:
                if (!std::isfinite(cmd->volume) || cmd->volume < 0.0f || cmd->volume > 4.0f) {
                    return ARK_AUDIO_ERR_INVALID_ARG;
                }
                return audio->set_sfx_volume(p, cmd->volume) ? ARK_AUDIO_OK : ARK_AUDIO_ERR_FAILED;
            default:
                return ARK_AUDIO_ERR_INVALID_ARG;
        }
    };

    auto fn_register_override = +[](const ArkModContext* ctx, const ArkAudioSourceOverrideSpec* spec) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!spec || spec->struct_size < sizeof(ArkAudioSourceOverrideSpec)) return ARK_AUDIO_ERR_INVALID_ARG;
        if (!self->check_main_thread()) return ARK_AUDIO_ERR_WRONG_THREAD;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        if (!owner->permits(ARK_CAP_AUDIO_CONTROL)) return ARK_AUDIO_ERR_PERMISSION_DENIED;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        std::string_view song_id, host_path;
        if (!valid_utf8_arg(spec->song_id, spec->song_id_len, false, song_id) ||
            !valid_utf8_arg(spec->host_audio_path, spec->host_audio_path_len, true, host_path)) {
            return ARK_AUDIO_ERR_INVALID_ARG;
        }
        if (self->cfg_.audio->sandbox_mode() != ARK_SANDBOX_OFFLINE) return ARK_AUDIO_ERR_NOT_OFFLINE;
        return self->cfg_.audio->register_bgm_source_override(
                   owner->mod_id, song_id, spec->difficulty, spec->rate, host_path)
                   ? ARK_AUDIO_OK
                   : ARK_AUDIO_ERR_INVALID_ARG;
    };

    auto fn_clear_override = +[](const ArkModContext* ctx, const char* song_id, size_t song_id_len,
                                 int32_t difficulty) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!self->check_main_thread()) return ARK_AUDIO_ERR_WRONG_THREAD;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        if (!owner->permits(ARK_CAP_AUDIO_CONTROL)) return ARK_AUDIO_ERR_PERMISSION_DENIED;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        std::string_view sid;
        if (!valid_utf8_arg(song_id, song_id_len, false, sid)) return ARK_AUDIO_ERR_INVALID_ARG;
        return self->cfg_.audio->clear_bgm_source_override(owner->mod_id, sid, difficulty)
                   ? ARK_AUDIO_OK
                   : ARK_AUDIO_ERR_NOT_FOUND;
    };

    auto fn_register_resolver = +[](const ArkModContext* ctx, ArkAudioSfxResolverFn cb, void* ud,
                                    int32_t priority, uint64_t* out_handle) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!cb || !out_handle) return ARK_AUDIO_ERR_INVALID_ARG;
        *out_handle = 0;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        if (!owner->permits(ARK_CAP_AUDIO_CONTROL)) return ARK_AUDIO_ERR_PERMISSION_DENIED;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        auto alive = std::make_shared<std::atomic<bool>>(true);
        const uint64_t h = self->cfg_.audio->add_sfx_path_resolver(
            owner->mod_id,
            [cb, ud, alive](std::string_view raw) -> std::optional<std::string> {
                if (!alive->load(std::memory_order_acquire)) return std::nullopt;
                char buf[1024]{};
                size_t out_len = 0;
                if (!cb(raw.data(), raw.size(), buf, sizeof(buf), &out_len, ud)) return std::nullopt;
                if (out_len == 0 || out_len >= sizeof(buf)) return std::nullopt;
                return std::string(buf, out_len);
            },
            priority);
        if (h == 0) return ARK_AUDIO_ERR_FAILED;
        {
            std::lock_guard lock(self->mutex_);
            self->c_resolvers_[h] = std::move(alive);
        }
        *out_handle = h;
        return ARK_AUDIO_OK;
    };

    auto fn_unregister_resolver = +[](const ArkModContext* ctx, uint64_t handle) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (handle == 0) return ARK_AUDIO_ERR_INVALID_ARG;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        const bool removed = self->cfg_.audio->remove_sfx_path_resolver(handle);
        if (removed) {
            std::lock_guard lock(self->mutex_);
            if (auto it = self->c_resolvers_.find(handle); it != self->c_resolvers_.end()) {
                it->second->store(false, std::memory_order_release);
                self->c_resolvers_.erase(it);
            }
        }
        return removed ? ARK_AUDIO_OK : ARK_AUDIO_ERR_NOT_FOUND;
    };

    auto fn_request_waveform = +[](const ArkModContext* ctx, const ArkAudioWaveformRequest* req,
                                   ArkAudioWaveformCallback cb, void* ud,
                                   uint64_t* out_request_id) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!req || req->struct_size < sizeof(ArkAudioWaveformRequest) || !cb || !out_request_id) {
            return ARK_AUDIO_ERR_INVALID_ARG;
        }
        *out_request_id = 0;
        if (!self->check_main_thread()) return ARK_AUDIO_ERR_WRONG_THREAD;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        if (!owner->permits(ARK_CAP_AUDIO_CONTROL)) return ARK_AUDIO_ERR_PERMISSION_DENIED;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        std::string_view song_id, explicit_path, hint;
        if (!valid_utf8_arg(req->song_id, req->song_id_len, true, song_id) ||
            !valid_utf8_arg(req->explicit_path, req->explicit_path_len, true, explicit_path) ||
            !valid_utf8_arg(req->cache_key_hint, req->cache_key_hint_len, true, hint)) {
            return ARK_AUDIO_ERR_INVALID_ARG;
        }
        WaveformRequest wreq{};
        wreq.resolved_path = FmodAudioService::resolve_waveform_source_path(
            song_id, req->difficulty, explicit_path, std::nullopt, self->cfg_.vfs_resolver);
        if (wreq.resolved_path.empty()) return ARK_AUDIO_ERR_INVALID_ARG;
        wreq.cache_key_hint = std::string(hint);
        wreq.bins = req->bins > 0 ? req->bins : 256;
        wreq.rms_mode = (req->flags & ARK_AUDIO_WAVEFORM_FLAG_RMS) != 0;
        wreq.start_ms = req->start_ms;
        wreq.end_ms = req->end_ms;
        const auto timeout = req->timeout_ms > 0
                                 ? std::chrono::milliseconds(req->timeout_ms)
                                 : std::chrono::seconds(30);
        const uint64_t id = self->cfg_.audio->extract_waveform(
            owner->mod_id, std::move(wreq),
            [cb, ud](uint64_t rid, const WaveformResult& res) {
                ArkAudioWaveformResult out{};
                out.struct_size = static_cast<uint32_t>(sizeof(ArkAudioWaveformResult));
                out.request_id = rid;
                out.ok = res.ok ? 1 : 0;
                out.cache_hit = res.cache_hit ? 1 : 0;
                out.state = res.ok ? ARK_AUDIO_WAVEFORM_SUCCEEDED
                                   : (res.error == "cancelled" ? ARK_AUDIO_WAVEFORM_CANCELLED
                                      : (res.error == "timeout" ? ARK_AUDIO_WAVEFORM_TIMED_OUT
                                                                : ARK_AUDIO_WAVEFORM_FAILED));
                out.status_code = res.ok ? ARK_AUDIO_OK
                                         : (res.error == "cancelled" ? ARK_AUDIO_ERR_CANCELLED
                                            : (res.error == "timeout" ? ARK_AUDIO_ERR_TIMED_OUT
                                                                      : ARK_AUDIO_ERR_FAILED));
                out.duration_ms = res.duration_ms;
                out.sample_rate = res.sample_rate;
                out.channels = res.channels;
                out.bins = res.bins.empty() ? nullptr : res.bins.data();
                out.bin_count = res.bins.size();
                copy_fixed_str(out.error, sizeof(out.error), res.error);
                cb(&out, ud);
            },
            timeout);
        if (id == 0) return ARK_AUDIO_ERR_QUEUE_FULL;
        *out_request_id = id;
        return ARK_AUDIO_PENDING;
    };

    auto fn_cancel_waveform = +[](const ArkModContext* ctx, uint64_t request_id) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (request_id == 0) return ARK_AUDIO_ERR_INVALID_ARG;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        return self->cfg_.audio->cancel_waveform(request_id) ? ARK_AUDIO_OK : ARK_AUDIO_ERR_NOT_FOUND;
    };

    auto fn_get_waveform_status = +[](const ArkModContext* ctx, uint64_t request_id,
                                      ArkAudioWaveformStatus* out) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (request_id == 0 || !out || out->struct_size < sizeof(ArkAudioWaveformStatus)) {
            return ARK_AUDIO_ERR_INVALID_ARG;
        }
        core::OwnerToken caller;
        if (ctx && self->cfg_.authenticate_context) {
            caller = self->cfg_.authenticate_context(ctx);
            if (!caller || !caller->active()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        }
        core::OwnerScope scope(caller);
        const auto st = self->cfg_.audio->waveform_status(request_id);
        if (!st) return ARK_AUDIO_ERR_NOT_FOUND;
        const uint32_t sz = out->struct_size;
        std::memset(out, 0, sizeof(*out));
        out->struct_size = sz;
        out->state = map_waveform_state(st->state);
        out->request_id = st->request_id;
        out->status_code = st->ok ? ARK_AUDIO_OK
                                  : (st->state == AudioWaveformState::Cancelled ? ARK_AUDIO_ERR_CANCELLED
                                     : (st->state == AudioWaveformState::TimedOut ? ARK_AUDIO_ERR_TIMED_OUT
                                        : (st->terminal ? ARK_AUDIO_ERR_FAILED : ARK_AUDIO_PENDING)));
        out->duration_ms = st->duration_ms;
        out->ok = st->ok ? 1 : 0;
        out->cache_hit = st->cache_hit ? 1 : 0;
        out->terminal = st->terminal ? 1 : 0;
        copy_fixed_str(out->error, sizeof(out->error), st->error);
        return ARK_AUDIO_OK;
    };

    auto fn_sub_state = +[](const ArkModContext* ctx, ArkAudioStateCallback cb, void* ud,
                            uint64_t* out_handle) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!cb || !out_handle) return ARK_AUDIO_ERR_INVALID_ARG;
        *out_handle = 0;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        auto alive = std::make_shared<std::atomic<bool>>(true);
        const uint64_t h = self->cfg_.audio->subscribe_audio_state(
            owner->mod_id, [cb, ud, alive](const AudioStateEvent& ev) {
                if (!alive->load(std::memory_order_acquire)) return;
                ArkAudioStateEvent cev{};
                fill_c_state_event(ev, cev);
                cb(&cev, ud);
            });
        if (h == 0) return ARK_AUDIO_ERR_FAILED;
        {
            std::lock_guard lock(self->mutex_);
            self->c_state_subs_[h] = std::move(alive);
        }
        *out_handle = h;
        return ARK_AUDIO_OK;
    };

    auto fn_unsub_state = +[](const ArkModContext* ctx, uint64_t handle) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (handle == 0) return ARK_AUDIO_ERR_INVALID_ARG;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        const bool removed = self->cfg_.audio->unsubscribe_audio_state(handle);
        if (removed) {
            std::lock_guard lock(self->mutex_);
            if (auto it = self->c_state_subs_.find(handle); it != self->c_state_subs_.end()) {
                it->second->store(false, std::memory_order_release);
                self->c_state_subs_.erase(it);
            }
        }
        return removed ? ARK_AUDIO_OK : ARK_AUDIO_ERR_NOT_FOUND;
    };

    auto fn_acquire_bgm_fft = +[](const ArkModContext* ctx, uint64_t* out_lease_id) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!out_lease_id) return ARK_AUDIO_ERR_INVALID_ARG;
        *out_lease_id = 0;
        if (!self->check_main_thread()) return ARK_AUDIO_ERR_WRONG_THREAD;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        auto* audio = self->cfg_.audio;
        const ArkSandboxMode mode = self->cfg_.isolation ? self->cfg_.isolation->sandbox_mode()
                                                         : audio->sandbox_mode();
        if (mode != ARK_SANDBOX_OFFLINE) return ARK_AUDIO_ERR_NOT_OFFLINE;
        if (self->cfg_.isolation &&
            !self->cfg_.isolation->protect_write(nullptr, 0, "ark_audio_acquire_bgm_fft")) {
            return ARK_AUDIO_ERR_NOT_OFFLINE;
        }
        return audio->acquire_bgm_fft(owner->mod_id, out_lease_id) ? ARK_AUDIO_OK : ARK_AUDIO_ERR_FAILED;
    };

    auto fn_release_bgm_fft = +[](const ArkModContext* ctx, uint64_t lease_id) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (lease_id == 0) return ARK_AUDIO_ERR_INVALID_ARG;
        int32_t err = ARK_AUDIO_OK;
        auto owner = self->resolve_caller(ctx, err);
        if (!owner) return err;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        return self->cfg_.audio->release_bgm_fft(owner->mod_id, lease_id) ? ARK_AUDIO_OK : ARK_AUDIO_ERR_NOT_FOUND;
    };

    auto fn_sample_bgm_fft_band = +[](const ArkModContext* ctx, int32_t band_min, int32_t band_max,
                                      float* out_amp) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!out_amp) return ARK_AUDIO_ERR_INVALID_ARG;
        if (ctx && self->cfg_.authenticate_context) {
            auto caller = self->cfg_.authenticate_context(ctx);
            if (!caller || !caller->active()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        }
        return self->cfg_.audio->sample_bgm_fft_band(band_min, band_max, out_amp)
                   ? ARK_AUDIO_OK
                   : ARK_AUDIO_ERR_UNAVAILABLE;
    };

    auto fn_get_bgm_dsp_time_ms = +[](const ArkModContext* ctx, double* out_time_ms) -> int32_t {
        auto* self = AudioCAbiBridge::active_instance();
        if (!self || !self->cfg_.audio) return ARK_AUDIO_ERR_UNAVAILABLE;
        if (!out_time_ms) return ARK_AUDIO_ERR_INVALID_ARG;
        if (ctx && self->cfg_.authenticate_context) {
            auto caller = self->cfg_.authenticate_context(ctx);
            if (!caller || !caller->active()) return ARK_AUDIO_ERR_UNAUTHORIZED;
        }
        return self->cfg_.audio->get_bgm_dsp_time_ms(out_time_ms) ? ARK_AUDIO_OK : ARK_AUDIO_ERR_UNAVAILABLE;
    };

    api_ = idl::make_ArkAudioAPI(
        fn_get_status,
        fn_get_rate_status,
        fn_acquire_bgm,
        fn_release_bgm,
        fn_control_bgm,
        fn_set_song_rate,
        fn_play_sfx,
        fn_register_override,
        fn_clear_override,
        fn_register_resolver,
        fn_unregister_resolver,
        fn_request_waveform,
        fn_cancel_waveform,
        fn_get_waveform_status,
        fn_sub_state,
        fn_unsub_state,
        fn_acquire_bgm_fft,
        fn_release_bgm_fft,
        fn_sample_bgm_fft_band,
        fn_get_bgm_dsp_time_ms);
}

AudioCAbiBridge::~AudioCAbiBridge() {
    unexport();
}

bool AudioCAbiBridge::export_to_mod_bus(core::ModBus& bus) {
    if (exported_) return bus_ == &bus;
    bus_ = &bus;
    active_guard_.bind(this);
    exported_ = idl::export_api(bus, api_);
    if (!exported_) {
        active_guard_.reset();
        bus_ = nullptr;
    }
    return exported_;
}

void AudioCAbiBridge::unexport() {
    if (bus_) {
        if (exported_) {
            idl::unexport_api(*bus_, api_);
            exported_ = false;
        }
        bus_ = nullptr;
    }
    {
        std::lock_guard lock(mutex_);
        for (const auto& [_, flag] : c_state_subs_) flag->store(false, std::memory_order_release);
        c_state_subs_.clear();
        for (const auto& [_, flag] : c_resolvers_) flag->store(false, std::memory_order_release);
        c_resolvers_.clear();
    }
    active_guard_.reset();
}

} // namespace ark::runtime
