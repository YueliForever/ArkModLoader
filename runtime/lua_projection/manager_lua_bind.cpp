#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "mod_discovery/hot_reload_manager.hpp"
#include "safety_service/crash_guard.hpp"

#include <string>

#include "generated/manager_lua_deps.generated.hpp"

namespace ark::runtime {

using lua_bind::get_host;

inline void push_mod_metrics_table(lua_State* L, const ModResourceMetrics& value);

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

int lua_manager_import_async(lua_State* L) {
    auto* host = get_host(L);
    auto* manager = host && core::is_manager() ? manager_ports(host).hot_reload_manager : nullptr;
    if (!manager) {
        lua_pushinteger(L, 0);
        lua_pushliteral(L, "Import is restricted to ark.mod_manager");
        return 2;
    }
    const auto* path = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    auto guard = lua_bind::retain_lua_ref(L, host, 2);
    const auto owner = lua_bind::caller_mod_id(L);
    std::string error;
    auto request = manager->submit_import(path, [host, guard, owner](const RequestReceipt& receipt) {
        const auto* result = std::any_cast<ArchiveImportResult>(&receipt.result);
        lua_bind::invoke_lua_callback(host, guard, owner, "manager.import_async", 4, [&](lua_State* vm) {
            lua_pushinteger(vm, result ? static_cast<lua_Integer>(result->imported_count) : 0);
            lua_pushstring(vm, receipt.error.c_str());
            lua_pushboolean(vm, result && result->requires_restart);
            lua_pushstring(vm, result && !result->stage.empty() ? result->stage.c_str() :
                receipt.phase == RequestPhase::Unconfirmed ? "unconfirmed" : "import");
        });
    }, error);
    lua_pushinteger(L, static_cast<lua_Integer>(request.id()));
    if (request) lua_pushnil(L); else lua_pushstring(L, error.c_str());
    return 2;
}

int lua_manager_disable_recent_mod(lua_State* L) {
    auto* host = get_host(L);
    if (!host || !core::is_manager()) {
        lua_pushboolean(L, 0); lua_pushliteral(L, ""); lua_pushliteral(L, "disable_recent_mod is restricted to ark.mod_manager");
        return 3;
    }
    auto* hrm = manager_ports(host).hot_reload_manager;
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
    bind_manager_ports(reg);
    idl_register_manager(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
