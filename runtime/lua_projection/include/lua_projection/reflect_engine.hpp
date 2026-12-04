#pragma once

struct lua_State;

namespace ark::runtime {

class IReflectHostPort;
class ISandboxIsolationPort;
class IUiBridgePort;
class LuaScriptHost;
class UiTreeService;

struct ReflectServices {
    IReflectHostPort* rhost = nullptr;
    IUiBridgePort* bridge = nullptr;
    ISandboxIsolationPort* isolator = nullptr;
    UiTreeService* ui_tree = nullptr;
};

// Resolved strictly at the Lua binding boundary (reflect_lua_bind.cpp) for clean DI.
ReflectServices resolve_reflect_services(LuaScriptHost* host);

int lua_reflect_classes(lua_State* L);
int lua_reflect_describe(lua_State* L);
int lua_reflect_wrap(lua_State* L);
int lua_reflect_hook_vmethod(lua_State* L);
int lua_reflect_unhook(lua_State* L);

} // namespace ark::runtime
