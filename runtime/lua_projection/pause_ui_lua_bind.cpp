#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "ui_service/native_menu_service.hpp"

namespace ark::runtime {

using lua_bind::get_host;
using lua_bind::caller_mod_id;
using lua_bind::retain_lua_ref;
using lua_bind::invoke_lua_callback;

int lua_ui_on_pause_overlay(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    auto* menu = host ? host->service<NativeMenuService>() : nullptr;
    if (!menu) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto fn_guard = retain_lua_ref(L, host, 1);
    const uint64_t h = menu->on_pause_overlay(
        owner, [host, fn_guard, owner](ArkNodeHandle overlay_root, void*) {
            invoke_lua_callback(host, fn_guard, owner, "ui.on_pause_overlay", 1, [overlay_root](lua_State* vm) {
                lua_pushinteger(vm, static_cast<lua_Integer>(overlay_root));
            });
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_ui_add_pause_button(lua_State* L) {
    auto* host = get_host(L);
    const char* button_id = luaL_checkstring(L, 1);
    const char* label = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    auto* menu = host ? host->service<NativeMenuService>() : nullptr;
    if (!menu) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto fn_guard = retain_lua_ref(L, host, 3);
    const uint64_t h = menu->add_pause_button(
        owner, button_id, label, [host, fn_guard, owner](const std::string& clicked_id) {
            invoke_lua_callback(host, fn_guard, owner, "ui.add_pause_button", 1, [&clicked_id](lua_State* vm) {
                lua_pushlstring(vm, clicked_id.data(), clicked_id.size());
            });
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

#include "generated/idl_pause_ui_lua_bind.generated.hpp"

namespace lua_bind {

void register_pause_ui(ILuaBindingRegistrar& reg) {
    idl_register_pause_ui(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
