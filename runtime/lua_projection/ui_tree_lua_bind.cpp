#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "ui_service/cocos_bridge.hpp"
#include "ui_service/ui_tree_service.hpp"

#include <algorithm>
#include <string>
#include <utility>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::check_handle;
using lua_bind::get_host;
using lua_bind::invoke_lua_callback;
using lua_bind::retain_lua_ref;

int lua_ui_tree_on_widget_click(lua_State* L) {
    auto* host = get_host(L);
    const ArkNodeHandle widget = check_handle(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (!host || !host->service<CocosBridge>()) {
        lua_pushboolean(L, 0);
        return 1;
    }
    auto fn_guard = retain_lua_ref(L, host, 2);
    const std::string owner = caller_mod_id(L);
    const bool ok = host->service<CocosBridge>()->attach_widget_click(
        owner, widget, [host, fn_guard, owner, widget]() {
            invoke_lua_callback(host, fn_guard, owner, "ui.tree.on_widget_click error", 1,
                                [widget](lua_State* st) { lua_pushinteger(st, static_cast<lua_Integer>(widget)); });
        });
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int lua_ui_csb_on_load(lua_State* L) {
    auto* host = get_host(L);
    const char* pattern = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const int32_t priority = static_cast<int32_t>(luaL_optinteger(L, 3, 0));
    if (!host || !host->service<UiTreeService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto fn_guard = retain_lua_ref(L, host, 2);
    const uint64_t h = host->service<UiTreeService>()->register_managed_csb_callback(
        owner, pattern, priority, [host, fn_guard, owner](std::string_view csb_path, ArkNodeHandle root_h) {
            invoke_lua_callback(host, fn_guard, owner, "ui.csb.on_load error", 2, [&](lua_State* st) {
                lua_pushlstring(st, csb_path.data(), csb_path.size());
                lua_pushinteger(st, static_cast<lua_Integer>(root_h));
            });
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

#include "generated/idl_ui_tree_lua_bind.generated.hpp"

namespace lua_bind {

void register_ui_extensions(ILuaBindingRegistrar& reg) {
    idl_register_ui_tree(reg);
    idl_register_ui_csb(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
