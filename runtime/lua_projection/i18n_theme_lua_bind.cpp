#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "i18n_theme_service/i18n_theme_service.hpp"

#include <string>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::get_host;

int lua_i18n_load_table(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    const char* loc = luaL_optstring(L, 2, "*");
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 3, 0));
    if (!host || !host->service<I18nThemeService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    size_t count = 0;
    lua_pushnil(L);
    while (lua_next(L, 1) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING) {
            if (host->service<I18nThemeService>()->set_translation(
                    owner, loc, lua_tostring(L, -2), lua_tostring(L, -1), prio)) {
                ++count;
            }
        }
        lua_pop(L, 1);
    }
    lua_pushinteger(L, static_cast<lua_Integer>(count));
    return 1;
}

#include "generated/idl_i18n_theme_lua_bind.generated.hpp"

namespace lua_bind {

void register_i18n(ILuaBindingRegistrar& reg) {
    idl_register_i18n(reg);
}

void register_theme(ILuaBindingRegistrar& reg) {
    idl_register_theme(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
