#pragma once

struct lua_State;

namespace ark::runtime {

int lua_reflect_classes(lua_State* L);
int lua_reflect_describe(lua_State* L);
int lua_reflect_wrap(lua_State* L);
int lua_reflect_hook_vmethod(lua_State* L);
int lua_reflect_unhook(lua_State* L);

} // namespace ark::runtime
