#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "audio_service/fmod_audio_service.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "host/gameplay_probe.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "vfs_service/vfs_port.hpp"

#include <algorithm>
#include <filesystem>
#include <string>

#include "generated/audio_lua_deps.generated.hpp"

namespace ark::runtime {

using lua_bind::get_host;
using lua_bind::caller_mod_id;
using lua_bind::retain_lua_ref;
using lua_bind::invoke_lua_callback_ret;

static bool allow_live_gameplay_audio_mutation(const LuaScriptHost* host) noexcept {
    if (!host) return false;
    auto* probe = audio_ports(host).gameplay_active_probe;
    const bool in_game = probe && probe->is_gameplay_active();
    if (!in_game) return true;
    return host->sandbox_mode() == ARK_SANDBOX_OFFLINE;
}

static bool reserve_live_audio(const IAudioPort& audio, const LuaScriptHost* host, std::string_view reason) {
    const auto& owner = core::current_owner();
    if (!owner || !owner->permits(ARK_CAP_AUDIO_CONTROL) || audio.song_busy(owner)) return false;
    const auto& ports = audio_ports(host);
    if (!ports.gameplay_active_probe || !ports.gameplay_active_probe->is_gameplay_active()) return true;
    return ports.sandbox_isolation && !ports.sandbox_isolation->is_playfield_controlled() &&
           ports.sandbox_isolation->protect_write(nullptr, 0, reason);
}

static int32_t audio_get_length_ms_lua(FmodAudioService& audio, lua_State* L) {
    if (lua_isnoneornil(L, 1)) return audio.active_bgm_length_ms();
    const char* id = luaL_checkstring(L, 1);
    return is_valid_custom_song_id(id) ? audio.loaded_song_length_ms(id) : 0;
}

template <typename Audio, typename Method, typename... Args>
static bool change_gameplay_audio(Audio& audio, Method method, LuaScriptHost* host,
                                  std::string_view reason, Args... args) {
    return reserve_live_audio(audio, host, reason) && (audio.*method)(args...);
}

static bool any_audio_backend_ready(const IAudioPort& audio) {
    return audio.ready() || audio.provider_ready();
}

static const char* audio_scope_name(AudioScope s) noexcept {
    switch (s) {
        case AudioScope::MenuBgm: return "menu_bgm";
        case AudioScope::GameplaySong: return "gameplay_song";
        case AudioScope::Preview: return "preview";
        case AudioScope::UiSfx: return "ui_sfx";
        default: return "unknown";
    }
}

static const char* audio_event_kind_name(AudioStateEventKind k) noexcept {
    switch (k) {
        case AudioStateEventKind::SourceChanged: return "source_changed";
        case AudioStateEventKind::ChannelRebuilt: return "channel_rebuilt";
        case AudioStateEventKind::Interrupted: return "interrupted";
        case AudioStateEventKind::Recovered: return "recovered";
        case AudioStateEventKind::RateChanged: return "rate_changed";
        case AudioStateEventKind::Degraded: return "degraded";
        case AudioStateEventKind::ControlChanged: return "control_changed";
        default: return "none";
    }
}

static const char* waveform_state_name(AudioWaveformState s) noexcept {
    switch (s) {
        case AudioWaveformState::Queued: return "queued";
        case AudioWaveformState::Decoding: return "decoding";
        case AudioWaveformState::Succeeded: return "succeeded";
        case AudioWaveformState::Failed: return "failed";
        case AudioWaveformState::Cancelled: return "cancelled";
        case AudioWaveformState::TimedOut: return "timed_out";
        default: return "unknown";
    }
}

static void push_float_value(lua_State* L, float v) {
    lua_pushnumber(L, static_cast<lua_Number>(v));
}

inline void encode_waveform_result(lua_State* L, const WaveformResult& value);
inline void encode_audio_state_event(lua_State* L, const AudioStateEvent& value);

static bool is_offline_sandbox_host(const LuaScriptHost* host) noexcept {
    return host && host->sandbox_mode() == ARK_SANDBOX_OFFLINE;
}

static void push_float_array(lua_State* L, const std::vector<float>& values) {
    lua_createtable(L, static_cast<int>(values.size()), 0);
    for (size_t i = 0; i < values.size(); ++i) {
        lua_pushnumber(L, static_cast<lua_Number>(values[i]));
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
}

int lua_audio_extract_waveform(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    const int cb_idx = lua_isfunction(L, 2) ? 2 : 3;
    const int opts_idx = (cb_idx == 2) ? 0 : 2;
    luaL_checktype(L, cb_idx, LUA_TFUNCTION);
    auto* audio = audio_ports(host).fmod_audio_service;
    if (!audio) { lua_pushnil(L); lua_pushliteral(L, "FmodAudioService unavailable"); return 2; }
    const std::string song_id = lua_bind::string_field(L, 1, "song_id");
    const int32_t diff = lua_bind::int_field(L, 1, "difficulty", -1);
    std::optional<std::string> custom_audio;
    std::string asset_revision;
    if (!song_id.empty()) {
        if (auto* live = audio_ports(host).live_catalog_service) {
            LogicalSongRef lref;
            lref.song_id = song_id;
            lref.difficulty = diff >= 0 ? diff : 2;
            const auto snap = live->resolve_song_ref(lref);
            if (snap.found) {
                asset_revision = snap.asset_revision;
                if (!snap.audio_path.empty()) custom_audio = snap.audio_path;
            } else {
                custom_audio = live->resolve_custom_audio_path(song_id, diff, false);
            }
        }
    }
    auto* vfs = audio_ports(host).vfs;
    const std::string resolved = FmodAudioService::resolve_waveform_source_path(
        song_id, diff, lua_bind::string_field(L, 1, "path"), custom_audio,
        [vfs](std::string_view p) { return vfs ? vfs->resolve_host_path(p) : std::nullopt; });
    if (resolved.empty()) { lua_pushnil(L); lua_pushliteral(L, "Unable to resolve audio source path"); return 2; }
    WaveformRequest req{};
    req.resolved_path = resolved;
    req.song_id = song_id;
    req.asset_revision = asset_revision;
    if (!song_id.empty()) req.cache_key_hint = song_id + ":" + std::to_string(diff) + ":" + resolved;
    if (opts_idx != 0 && lua_istable(L, opts_idx)) {
        req.bins = std::clamp(lua_bind::int_field(L, opts_idx, "bins", 256), 16, 4096);
        req.start_ms = std::max(0, lua_bind::int_field(L, opts_idx, "start_ms", 0));
        req.end_ms = lua_bind::int_field(L, opts_idx, "end_ms", -1);
        req.rms_mode = (lua_bind::string_field(L, opts_idx, "mode") == "rms");
    }
    auto fn_guard = retain_lua_ref(L, host, cb_idx);
    const std::string mod_id = caller_mod_id(L);
    const uint64_t id = audio->extract_waveform(mod_id, std::move(req),
        [host, fn_guard, mod_id](uint64_t, const WaveformResult& res) {
            lua_bind::invoke_lua_callback(host, fn_guard, mod_id, "Waveform callback error", 1,
                [&res](lua_State* vm) { encode_waveform_result(vm, res); });
        });
    if (id == 0) { lua_pushnil(L); lua_pushliteral(L, "Failed to schedule waveform extraction"); return 2; }
    lua_pushinteger(L, static_cast<lua_Integer>(id));
    return 1;
}

int lua_audio_acquire_bgm_control(lua_State* L) {
    auto* host = get_host(L);
    auto* audio = audio_ports(host).fmod_audio_service;
    if (!audio) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const bool ok = reserve_live_audio(*audio, host, "bgm_control") && audio->acquire_bgm_control(caller_mod_id(L));
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int lua_audio_release_bgm_control(lua_State* L) {
    auto* host = get_host(L);
    auto* audio = audio_ports(host).fmod_audio_service;
    if (!audio) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const bool ok = audio->release_bgm_control(caller_mod_id(L));
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int lua_audio_stop_all_bgm(lua_State* L) {
    auto* host = get_host(L);
    auto* audio = audio_ports(host).fmod_audio_service;
    if (!audio) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, reserve_live_audio(*audio, host, "stop_all_bgm") && audio->stop_all_bgm());
    return 1;
}

int lua_audio_on_state_changed(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    auto* audio = audio_ports(host).audio;
    if (!audio) {
        lua_pushinteger(L, 0);
        return 1;
    }
    auto fn_guard = retain_lua_ref(L, host, 1);
    const std::string mod_id = caller_mod_id(L);
    const uint64_t handle = audio->subscribe_audio_state(
        mod_id, [host, fn_guard, mod_id](const AudioStateEvent& ev) {
            lua_bind::invoke_lua_callback(host, fn_guard, mod_id, "Audio state callback error", 1,
                [&ev](lua_State* vm) { encode_audio_state_event(vm, ev); });
        });
    lua_pushinteger(L, static_cast<lua_Integer>(handle));
    return 1;
}

#include "generated/idl_audio_lua_bind.generated.hpp"

namespace lua_bind {

void register_audio(ILuaBindingRegistrar& reg) {
    bind_audio_ports(reg);
    idl_register_audio(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
