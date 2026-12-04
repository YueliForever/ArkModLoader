#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "mod_discovery/hot_reload_manager.hpp"
#include "safety_service/crash_guard.hpp"

#include <string>

namespace ark::runtime {

using lua_bind::get_host;

inline void push_mod_metrics_table(lua_State* L, const ModResourceMetrics& value);

int lua_manager_import_archive(lua_State* L) {
    auto* host = get_host(L);
    const char *zip_path = luaL_checkstring(L, 1), *display_name = luaL_optstring(L, 2, "");
    auto* hrm = host ? host->service<HotReloadManager>() : nullptr;
    if (!hrm) { lua_pushinteger(L, 0); lua_pushliteral(L, "Manager unavailable"); lua_newtable(L); lua_pushliteral(L, ""); return 4; }
    const ArchiveImportResult res = hrm->import_mod_archive(zip_path, display_name);
    lua_pushinteger(L, static_cast<lua_Integer>(res.imported_count));
    lua_pushstring(L, res.error.c_str());
    lua_createtable(L, static_cast<int>(res.imported_ids.size()), 0);
    for (size_t i = 0; i < res.imported_ids.size(); ++i) { lua_pushlstring(L, res.imported_ids[i].data(), res.imported_ids[i].size()); lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1)); }
    lua_pushlstring(L, res.target_subdir.data(), res.target_subdir.size());
    return 4;
}

int lua_manager_import_pending(lua_State* L) {
    auto* host = get_host(L);
    auto* hrm = host ? host->service<HotReloadManager>() : nullptr;
    if (!hrm) { lua_pushinteger(L, 0); lua_pushliteral(L, "Manager unavailable"); return 2; }
    std::string err;
    lua_pushinteger(L, static_cast<lua_Integer>(hrm->import_pending_mods(&err)));
    lua_pushstring(L, err.c_str());
    return 2;
}

int lua_manager_mod_metrics(lua_State* L) {
    auto* host = get_host(L);
    if (!host) { lua_pushnil(L); return 1; }
    if (!lua_isnoneornil(L, 1)) {
        if (const auto m = host->mod_metrics(luaL_checkstring(L, 1))) push_mod_metrics_table(L, *m); else lua_pushnil(L);
        return 1;
    }
    const auto list = host->list_mod_metrics();
    lua_createtable(L, static_cast<int>(list.size()), 0);
    for (size_t i = 0; i < list.size(); ++i) { push_mod_metrics_table(L, list[i]); lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1)); }
    return 1;
}

int lua_manager_crash_status(lua_State* L) {
    auto* host = get_host(L);
    auto* cg = host ? host->service<CrashGuard>() : nullptr;
    const auto st = cg ? cg->status() : decltype(cg->status()){};
    const size_t q_count = cg ? cg->quarantined_mods().size() : 0;
    lua_createtable(L, 0, 9);
    lua_pushboolean(L, st.safe_mode ? 1 : 0);                                   lua_setfield(L, -2, "safe_mode");
    lua_pushboolean(L, st.safe_mode_exit_scheduled ? 1 : 0);                    lua_setfield(L, -2, "safe_mode_exit_scheduled");
    lua_pushinteger(L, static_cast<lua_Integer>(st.consecutive_crashes));       lua_setfield(L, -2, "consecutive_crashes");
    lua_bind::set_string_field(L, "last_culprit_mod", st.last_culprit_mod);
    lua_bind::set_string_field(L, "last_crash_phase", st.last_crash_phase);
    lua_pushinteger(L, static_cast<lua_Integer>(st.last_crash_signal));         lua_setfield(L, -2, "last_crash_signal");
    lua_pushboolean(L, st.targeted_quarantine_applied ? 1 : 0);                 lua_setfield(L, -2, "targeted_quarantine_applied");
    lua_bind::set_string_field(L, "safe_mode_reason", st.safe_mode_reason);
    lua_pushinteger(L, static_cast<lua_Integer>(q_count));                      lua_setfield(L, -2, "quarantined_count");
    return 1;
}

int lua_manager_disable_recent_mod(lua_State* L) {
    auto* host = get_host(L);
    if (!host || lua_bind::caller_mod_id(L) != HotReloadManager::kBuiltinModManagerId) {
        lua_pushboolean(L, 0); lua_pushliteral(L, ""); lua_pushliteral(L, "disable_recent_mod is restricted to ark.mod_manager");
        return 3;
    }
    auto* hrm = host->service<HotReloadManager>();
    std::string disabled_id, err = "Manager unavailable";
    const bool ok = hrm && hrm->disable_most_recent_mod(&disabled_id, &err);
    lua_pushboolean(L, ok ? 1 : 0);
    lua_pushlstring(L, disabled_id.data(), disabled_id.size());
    if (ok) lua_pushnil(L); else lua_pushlstring(L, err.data(), err.size());
    return 3;
}

#include "generated/idl_manager_lua_bind.generated.hpp"

namespace lua_bind {

void register_manager(ILuaBindingRegistrar& reg) {
    idl_register_manager(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
