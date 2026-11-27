#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "audio_service/fmod_audio_service.hpp"
#include "host/gameplay_probe.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

#include <algorithm>

namespace ark::runtime {

using lua_bind::get_host;
using lua_bind::caller_mod_id;
using lua_bind::retain_lua_ref;
using lua_bind::invoke_lua_callback_ret;

static bool allow_live_gameplay_audio_mutation(const LuaScriptHost* host) noexcept {
    if (!host) return false;
    auto* probe = host->service<IGameplayActiveProbe>();
    const bool in_game = probe && probe->is_gameplay_active();
    if (!in_game) return true;
    return host->sandbox_mode() == ARK_SANDBOX_OFFLINE;
}

static void latch_gameplay_audio_mutation(ISandboxIsolationPort* isolator,
                                          const IGameplayActiveProbe* gameplay,
                                          std::string_view reason) {
    if (isolator && gameplay && gameplay->is_gameplay_active()) {
        isolator->latch_chart_not_saved(reason);
    }
}

int lua_audio_get_length_ms(lua_State* L) {
    auto* host = get_host(L);
    auto* audio = host ? host->service<FmodAudioService>() : nullptr;
    int32_t len = 0;
    if (audio && lua_isnoneornil(L, 1)) {
        len = audio->active_bgm_length_ms();
    } else if (audio) {
        const char* id = luaL_checkstring(L, 1);
        if (is_valid_custom_song_id(id)) len = audio->loaded_song_length_ms(id);
    }
    lua_pushinteger(L, static_cast<lua_Integer>(len));
    return 1;
}

int lua_audio_add_sfx_resolver(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    const int32_t priority = static_cast<int32_t>(luaL_optinteger(L, 2, 0));
    auto* audio = host ? host->service<FmodAudioService>() : nullptr;
    if (!audio) {
        lua_pushinteger(L, 0);
        return 1;
    }
    auto fn_guard = retain_lua_ref(L, host, 1);
    const std::string mod_id = caller_mod_id(L);
    const uint64_t id = audio->add_sfx_path_resolver(
        mod_id,
        [host, fn_guard, mod_id](std::string_view raw_path) -> std::optional<std::string> {
            std::optional<std::string> out;
            invoke_lua_callback_ret(
                host, fn_guard, mod_id, "SFX resolver error", 1, 1,
                [raw_path](lua_State* vm) { lua_pushlstring(vm, raw_path.data(), raw_path.size()); },
                [&out](lua_State* vm) {
                    if (lua_isstring(vm, -1)) {
                        size_t len = 0;
                        const char* s = lua_tolstring(vm, -1, &len);
                        if (s && len > 0) out.emplace(s, len);
                    }
                });
            return out;
        },
        priority);
    lua_pushinteger(L, static_cast<lua_Integer>(id));
    return 1;
}

template <typename Method, typename... Args>
static bool change_gameplay_audio(FmodAudioService& audio, Method method, LuaScriptHost* host,
                                  std::string_view reason, Args... args) {
    const bool changed = (audio.*method)(args...);
    if (changed) {
        latch_gameplay_audio_mutation(host->service<ISandboxIsolationPort>(),
                                      host->service<IGameplayActiveProbe>(), reason);
    }
    return changed;
}

static bool any_audio_backend_ready(const FmodAudioService& audio) {
    return audio.ready() || audio.provider_ready();
}

#include "generated/idl_audio_lua_bind.generated.hpp"

namespace lua_bind {

void register_audio(ILuaBindingRegistrar& reg) {
    idl_register_audio(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
