#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "chart_service/catalog_port.hpp"
#include "history_service/history_port.hpp"
#include "song_select_service/song_select_service.hpp"
#include "ui_service/ui_bridge_port.hpp"

#include <string>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::get_host;
using lua_bind::invoke_lua_callback;
using lua_bind::invoke_lua_callback_ret;
using lua_bind::push_completed_run_table;
using lua_bind::push_pack_table;
using lua_bind::push_song_table;
using lua_bind::retain_lua_ref;
using lua_bind::set_string_field;

inline void push_song_selection_table(lua_State* L, const SongSelectionState& value);
inline void push_play_result_hook_table(lua_State* L, const PlayResultInfo& value);
inline void encode_play_launch_request(lua_State* L, const PlayLaunchRequest& value);
inline void push_intro_cutscene_table(lua_State* L, const IntroCutsceneContext& value);
inline void push_results_before_show_table(lua_State* L, const ResultsBeforeShowContext& value);

int lua_song_select_get_visible_packs(lua_State* L) {
    auto* host = get_host(L);
    lua_newtable(L);
    if (!host || !host->service<SongSelectService>()) return 1;
    const auto packs = host->service<SongSelectService>()->get_visible_packs();
    for (size_t i = 0; i < packs.size(); ++i) {
        push_pack_table(L, packs[i].pack);
        lua_pushinteger(L, static_cast<lua_Integer>(packs[i].visible_song_count)); lua_setfield(L, -2, "visible_song_count");
        lua_pushinteger(L, static_cast<lua_Integer>(packs[i].cleared_song_count)); lua_setfield(L, -2, "cleared_song_count");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int lua_song_select_get_visible_songs(lua_State* L) {
    auto* host = get_host(L);
    const char* pack_override = luaL_optstring(L, 1, "");
    const int32_t score_diff = static_cast<int32_t>(luaL_optinteger(L, 2, -1));
    lua_newtable(L);
    if (!host || !host->service<SongSelectService>()) return 1;
    const auto songs = host->service<SongSelectService>()->get_visible_songs(pack_override, score_diff);
    for (size_t i = 0; i < songs.size(); ++i) {
        const auto& e = songs[i];
        push_song_table(L, e.song);
        set_string_field(L, "display_title", e.display_title);
        set_string_field(L, "display_artist", e.display_artist);
        set_string_field(L, "display_jacket", e.display_jacket);
        lua_pushinteger(L, e.best_score);                        lua_setfield(L, -2, "best_score");
        lua_pushstring(L, history_clear_lamp_name(e.best_lamp)); lua_setfield(L, -2, "best_lamp");
        set_string_field(L, "best_grade", e.best_grade);
        lua_pushinteger(L, static_cast<lua_Integer>(e.play_count)); lua_setfield(L, -2, "play_count");
        lua_pushboolean(L, e.unlocked ? 1 : 0);                  lua_setfield(L, -2, "unlocked");
        set_string_field(L, "lock_hint", e.lock_hint);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int lua_song_select_on_selection_changed(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (!host || !host->service<SongSelectService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    auto fn_ref = retain_lua_ref(L, host, 1);
    const std::string mod_id = caller_mod_id(L);
    const uint64_t sub_id = host->service<SongSelectService>()->add_selection_listener(
        mod_id, [host, fn_ref, mod_id](const SongSelectionState& sel) {
            invoke_lua_callback(host, fn_ref, mod_id, "song_select on_selection_changed error", 1,
                                [&](lua_State* st) { push_song_selection_table(st, sel); }, false);
        });
    lua_pushinteger(L, static_cast<lua_Integer>(sub_id));
    return 1;
}

int lua_play_launch(lua_State* L) {
    auto* host = get_host(L);
    const char* song_id = luaL_checkstring(L, 1);
    const int32_t diff = static_cast<int32_t>(luaL_optinteger(L, 2, 2));
    if (!host || !host->service<SongSelectService>()) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, "SongSelectService unavailable");
        return 2;
    }
    PlayLaunchOptions opts;
    if (lua_istable(L, 3)) {
        auto rstr = [&](const char* k, std::string& dst) {
            if (auto s = lua_bind::string_field(L, 3, k); !s.empty()) dst = std::move(s);
        };
        lua_getfield(L, 3, "game_mode");    if (lua_isinteger(L, -1)) opts.game_mode = static_cast<int32_t>(lua_tointeger(L, -1)); lua_pop(L, 1);
        lua_getfield(L, 3, "partner_id");   if (lua_isinteger(L, -1)) opts.partner_id = static_cast<int32_t>(lua_tointeger(L, -1)); lua_pop(L, 1);
        lua_getfield(L, 3, "scroll_speed"); if (lua_isnumber(L, -1)) opts.scroll_speed = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
        lua_getfield(L, 3, "side");         if (lua_isinteger(L, -1)) opts.side = static_cast<int32_t>(lua_tointeger(L, -1)); lua_pop(L, 1);
        rstr("aff_override", opts.aff_override);
        rstr("track_texture", opts.track_texture);
        rstr("background", opts.background_texture);
        rstr("title", opts.title);
        rstr("artist", opts.artist);
        rstr("difficulty_text", opts.difficulty_text);
        rstr("jacket", opts.jacket_path);
    } else if (lua_isinteger(L, 3)) {
        opts.game_mode = static_cast<int32_t>(lua_tointeger(L, 3));
    }
    std::string err;
    const bool ok = host->service<SongSelectService>()->launch_song_with_options(song_id, diff, opts, &err);
    return lua_bind::push_mutation_status(L, ok, err);
}

int lua_play_on_before_launch(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (!host || !host->service<SongSelectService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    auto fn_ref = retain_lua_ref(L, host, 1);
    const std::string mod_id = caller_mod_id(L);
    const uint64_t sub_id = host->service<SongSelectService>()->add_before_launch_listener(
        mod_id, [host, fn_ref, mod_id](const PlayLaunchRequest& req) -> bool {
            bool allow = true;
            invoke_lua_callback_ret(
                host, fn_ref, mod_id, "play on_before_launch error", 1, 1,
                [&](lua_State* st) { encode_play_launch_request(st, req); },
                [&](lua_State* st) { allow = lua_isnil(st, -1) ? true : (lua_toboolean(st, -1) != 0); }, false);
            return allow;
        });
    lua_pushinteger(L, static_cast<lua_Integer>(sub_id));
    return 1;
}

int lua_play_on_intro_cutscene(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (!host || !host->service<SongSelectService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    auto fn_ref = retain_lua_ref(L, host, 1);
    const std::string mod_id = caller_mod_id(L);
    const uint64_t sub_id = host->service<SongSelectService>()->add_intro_cutscene_listener(
        mod_id, [host, fn_ref, mod_id](const IntroCutsceneContext& ctx) -> bool {
            bool allow = true;
            invoke_lua_callback_ret(
                host, fn_ref, mod_id, "play on_intro_cutscene error", 1, 1,
                [&](lua_State* st) {
                    lua_createtable(st, 0, 4);
                    set_string_field(st, "layer", ctx.layer_name);
                    lua_pushinteger(st, static_cast<lua_Integer>(ctx.root)); lua_setfield(st, -2, "root");
                    set_string_field(st, "song_id", ctx.song_id);
                    lua_pushinteger(st, ctx.difficulty); lua_setfield(st, -2, "difficulty");
                },
                [&](lua_State* st) { allow = lua_isnil(st, -1) ? true : (lua_toboolean(st, -1) != 0); }, false);
            return allow;
        });
    lua_pushinteger(L, static_cast<lua_Integer>(sub_id));
    return 1;
}

int lua_play_on_result(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (!host || !host->service<SongSelectService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    auto fn_ref = retain_lua_ref(L, host, 1);
    const std::string mod_id = caller_mod_id(L);
    const uint64_t sub_id = host->service<SongSelectService>()->add_result_listener(
        mod_id, [host, fn_ref, mod_id](const PlayResultInfo& r) {
            invoke_lua_callback(host, fn_ref, mod_id, "play on_result error", 1,
                                [&](lua_State* st) { push_play_result_hook_table(st, r); }, false);
        });
    lua_pushinteger(L, static_cast<lua_Integer>(sub_id));
    return 1;
}

int lua_results_get_last_run(lua_State* L) {
    auto* host = get_host(L);
    std::optional<CompletedRunRecord> run;
    // Prefer SongSelectService so active ResultsScene native ResultData takes precedence over stale history.
    if (host && host->service<SongSelectService>()) run = host->service<SongSelectService>()->last_completed_run();
    if (!run && host && host->service<IHistoryPort>()) run = host->service<IHistoryPort>()->last_completed_run();
    if (run) {
        push_completed_run_table(L, *run);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

namespace {

void push_play_launch_hook_table(lua_State* L, const PlayLaunchHookPayload& ctx) {
    lua_createtable(L, 0, 6);
    if (ctx.request) {
        set_string_field(L, "song_id", ctx.request->song_id);
        lua_pushinteger(L, ctx.request->difficulty);             lua_setfield(L, -2, "difficulty");
        lua_pushinteger(L, ctx.request->game_mode);              lua_setfield(L, -2, "game_mode");
        lua_pushboolean(L, ctx.request->programmatic ? 1 : 0);   lua_setfield(L, -2, "programmatic");
    }
    lua_pushboolean(L, ctx.allow ? 1 : 0); lua_setfield(L, -2, "allow");
    set_string_field(L, "reason", ctx.deny_reason);
}

void read_back_play_launch_table(lua_State* L, int tbl_idx, PlayLaunchHookPayload& ctx) {
    const int abs_idx = lua_absindex(L, tbl_idx);
    lua_getfield(L, abs_idx, "allow");
    if (lua_isboolean(L, -1)) ctx.allow = (lua_toboolean(L, -1) != 0);
    lua_pop(L, 1);
    lua_getfield(L, abs_idx, "reason");
    if (lua_isstring(L, -1)) {
        size_t len = 0;
        const char* s = lua_tolstring(L, -1, &len);
        ctx.deny_reason.assign(s, len);
    }
    lua_pop(L, 1);
}

template <typename T, typename PushFn, typename ApplyFn>
void run_hook_modifier(LuaScriptHost* host, int callback_ref, void* data, PushFn push_fn, ApplyFn apply_fn) {
    auto* ctx = static_cast<T*>(data);
    lua_State* L = host->vm_state();
    push_fn(L, *ctx);
    const int arg_tbl = lua_gettop(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, callback_ref);
    lua_pushvalue(L, arg_tbl);
    host->reset_watchdog();
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
        const char* emsg = lua_tostring(L, -1);
        host->log(ARK_LOG_ERROR, std::string("ark.hooks modifier error: ") + (emsg ? emsg : ""));
        lua_pop(L, 2);
        return;
    }
    apply_fn(L, arg_tbl, *ctx);
    lua_pop(L, 2);
}

template <typename T, typename PushFn>
bool run_hook_replace(LuaScriptHost* host, int callback_ref, void* data, PushFn push_fn) {
    auto* ctx = static_cast<T*>(data);
    lua_State* L = host->vm_state();
    lua_rawgeti(L, LUA_REGISTRYINDEX, callback_ref);
    push_fn(L, *ctx);
    host->reset_watchdog();
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
        const char* emsg = lua_tostring(L, -1);
        host->log(ARK_LOG_ERROR, std::string("ark.hooks replace error: ") + (emsg ? emsg : ""));
        lua_pop(L, 1);
        return false;
    }
    const bool handled = lua_isnil(L, -1) ? true : (lua_toboolean(L, -1) != 0);
    lua_pop(L, 1);
    return handled;
}

} // namespace

#include "generated/idl_song_select_lua_bind.generated.hpp"

namespace lua_bind {

void register_song_select(ILuaBindingRegistrar& reg) {
    reg.register_hook_payload("play_launch", {
        .push = [](lua_State* L, const void* data) {
            push_play_launch_hook_table(L, *static_cast<const PlayLaunchHookPayload*>(data));
        },
        .modify = [](LuaScriptHost* host, int ref, void* data) {
            run_hook_modifier<PlayLaunchHookPayload>(
                host, ref, data, push_play_launch_hook_table,
                [](lua_State* L, int arg_tbl, PlayLaunchHookPayload& ctx) {
                    if (lua_isboolean(L, -1)) {
                        if (lua_toboolean(L, -1) == 0) ctx.allow = false;
                    } else if (lua_istable(L, -1)) {
                        read_back_play_launch_table(L, -1, ctx);
                    } else if (lua_isnil(L, -1)) {
                        read_back_play_launch_table(L, arg_tbl, ctx);
                    }
                });
        },
        .replace = {},
    });
    reg.register_hook_payload("play_result", {
        .push = [](lua_State* L, const void* data) {
            push_play_result_hook_table(L, *static_cast<const PlayResultInfo*>(data));
        },
        .modify = {},
        .replace = {},
    });
    reg.register_hook_payload("intro_cutscene", {
        .push = [](lua_State* L, const void* data) {
            push_intro_cutscene_table(L, *static_cast<const IntroCutsceneContext*>(data));
        },
        .modify = [](LuaScriptHost* host, int ref, void* data) {
            run_hook_modifier<IntroCutsceneContext>(
                host, ref, data, push_intro_cutscene_table,
                [](lua_State* L, int arg_tbl, IntroCutsceneContext& ctx) {
                    lua_getfield(L, lua_istable(L, -1) ? -1 : arg_tbl, "skip");
                    if (lua_isboolean(L, -1)) ctx.skip = (lua_toboolean(L, -1) != 0);
                    lua_pop(L, 1);
                });
        },
        .replace = [](LuaScriptHost* host, int ref, void* data) {
            return run_hook_replace<IntroCutsceneContext>(host, ref, data, push_intro_cutscene_table);
        },
    });
    reg.register_hook_payload("results_before_show", {
        .push = [](lua_State* L, const void* data) {
            push_results_before_show_table(L, *static_cast<const ResultsBeforeShowContext*>(data));
        },
        .modify = [](LuaScriptHost* host, int ref, void* data) {
            run_hook_modifier<ResultsBeforeShowContext>(
                host, ref, data, push_results_before_show_table,
                [](lua_State* L, int arg_tbl, ResultsBeforeShowContext& ctx) {
                    lua_getfield(L, lua_istable(L, -1) ? -1 : arg_tbl, "return_route");
                    if (const char* s = lua_tostring(L, -1)) ctx.custom_return_route = s;
                    lua_pop(L, 1);
                });
        },
        .replace = [](LuaScriptHost* host, int ref, void* data) {
            return run_hook_replace<ResultsBeforeShowContext>(host, ref, data, push_results_before_show_table);
        },
    });
    idl_register_song_select(reg);
}

void register_play(ILuaBindingRegistrar& reg) {
    idl_register_play(reg);
}

void register_results(ILuaBindingRegistrar& reg) {
    idl_register_results(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
