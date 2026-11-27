#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "graphics_service/graphics_media_service.hpp"
#include "ui_service/cocos_bridge.hpp"

#include <algorithm>
#include <string_view>

namespace ark::runtime {

using lua_bind::get_host;
using lua_bind::caller_mod_id;
using lua_bind::check_handle;

#include "generated/idl_gfx_lua_bind.generated.hpp"

namespace {

template <typename ScreenFn, typename HandleFn, typename... Args>
int dispatch_shader_uniform(lua_State* L, ScreenFn screen_fn, HandleFn handle_fn,
                            const char* uniform, Args... args) {
    auto* host = get_host(L);
    auto* gfx = host ? host->service<GraphicsMediaService>() : nullptr;
    bool ok = false;
    if (gfx) {
        if (lua_type(L, 1) == LUA_TSTRING && std::string_view(lua_tostring(L, 1)) == "screen") {
            ok = (gfx->*screen_fn)(uniform, args...);
        } else {
            ok = (gfx->*handle_fn)(check_handle(L, 1), uniform, args...);
        }
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

} // namespace

int lua_gfx_set_shader_float(lua_State* L) {
    const char* u = luaL_checkstring(L, 2);
    const float val = static_cast<float>(luaL_checknumber(L, 3));
    return dispatch_shader_uniform(L, &GraphicsMediaService::set_screen_uniform_float,
                                   &GraphicsMediaService::set_handle_uniform_float, u, val);
}

int lua_gfx_set_shader_vec2(lua_State* L) {
    const char* u = luaL_checkstring(L, 2);
    const float x = static_cast<float>(luaL_checknumber(L, 3));
    const float y = static_cast<float>(luaL_checknumber(L, 4));
    return dispatch_shader_uniform(L, &GraphicsMediaService::set_screen_uniform_vec2,
                                   &GraphicsMediaService::set_handle_uniform_vec2, u, x, y);
}

int lua_gfx_set_shader_vec4(lua_State* L) {
    const char* u = luaL_checkstring(L, 2);
    const float x = static_cast<float>(luaL_checknumber(L, 3));
    const float y = static_cast<float>(luaL_checknumber(L, 4));
    const float z = static_cast<float>(luaL_checknumber(L, 5));
    const float w = static_cast<float>(luaL_checknumber(L, 6));
    return dispatch_shader_uniform(L, &GraphicsMediaService::set_screen_uniform_vec4,
                                   &GraphicsMediaService::set_handle_uniform_vec4, u, x, y, z, w);
}

int lua_gfx_set_shader_texture(lua_State* L) {
    const char* u = luaL_checkstring(L, 2);
    const char* vpath = luaL_checkstring(L, 3);
    return dispatch_shader_uniform(L, &GraphicsMediaService::set_screen_uniform_texture,
                                   &GraphicsMediaService::set_handle_uniform_texture, u, vpath);
}

int lua_gfx_set_sprite_quad_3d(lua_State* L) {
    auto* host = get_host(L);
    const ArkNodeHandle h = check_handle(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    auto* gfx = host ? host->service<GraphicsMediaService>() : nullptr;
    if (!gfx) {
        lua_pushboolean(L, 0);
        return 1;
    }
    ArkQuadVertex3D verts[4]{};
    static constexpr float kDefU[4]{0.0f, 0.0f, 1.0f, 1.0f};
    static constexpr float kDefV[4]{0.0f, 1.0f, 0.0f, 1.0f};
    if (!gfx->get_handle_quad_vertices(h, verts)) {
        for (int i = 0; i < 4; ++i) {
            verts[i] = ArkQuadVertex3D{0.0f, 0.0f, 0.0f, 255, 255, 255, 255, kDefU[i], kDefV[i]};
        }
    }
    for (int i = 0; i < 4; ++i) {
        lua_rawgeti(L, 2, i + 1);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            lua_pushboolean(L, 0);
            return 1;
        }
        auto num = [&](const char* k, float def) -> float {
            lua_getfield(L, -1, k);
            const float r = lua_isnumber(L, -1) ? static_cast<float>(lua_tonumber(L, -1)) : def;
            lua_pop(L, 1);
            return r;
        };
        auto u8 = [&](const char* k, uint8_t def) -> uint8_t {
            lua_getfield(L, -1, k);
            const int r = lua_isnumber(L, -1) ? static_cast<int>(lua_tointeger(L, -1)) : static_cast<int>(def);
            lua_pop(L, 1);
            return static_cast<uint8_t>(std::clamp(r, 0, 255));
        };
        verts[i].x = num("x", verts[i].x); verts[i].y = num("y", verts[i].y); verts[i].z = num("z", verts[i].z);
        verts[i].r = u8("r", verts[i].r);  verts[i].g = u8("g", verts[i].g);  verts[i].b = u8("b", verts[i].b);
        verts[i].a = u8("a", verts[i].a);  verts[i].u = num("u", verts[i].u); verts[i].v = num("v", verts[i].v);
        lua_pop(L, 1);
    }
    lua_pushboolean(L, gfx->set_handle_quad_vertices(h, verts) ? 1 : 0);
    return 1;
}

int lua_gfx_get_sprite_quad_3d(lua_State* L) {
    auto* host = get_host(L);
    const ArkNodeHandle h = check_handle(L, 1);
    auto* gfx = host ? host->service<GraphicsMediaService>() : nullptr;
    ArkQuadVertex3D verts[4]{};
    if (!gfx || !gfx->get_handle_quad_vertices(h, verts)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 4, 0);
    for (int i = 0; i < 4; ++i) {
        encode_quad_vertex_3d(L, verts[i]);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

int lua_gfx_play_video(lua_State* L) {
    auto* host = get_host(L);
    auto* gfx = host ? host->service<GraphicsMediaService>() : nullptr;
    const char* res_id = luaL_checkstring(L, 1);
    const int32_t offset_ms = static_cast<int32_t>(luaL_optinteger(L, 2, 0));
    if (!lua_isnoneornil(L, 3)) {
        const auto parent = check_handle(L, 3);
        const auto z = static_cast<int32_t>(luaL_optinteger(L, 4, 1));
        const auto video = gfx ? gfx->play_video_on_node(caller_mod_id(L), parent, res_id, offset_ms, z)
                               : kInvalidNodeHandle;
        lua_pushinteger(L, static_cast<lua_Integer>(video));
        return 1;
    }
    lua_pushboolean(L, gfx && gfx->play_video(res_id, offset_ms) ? 1 : 0);
    return 1;
}

namespace lua_bind {

void register_gfx(ILuaBindingRegistrar& reg) {
    idl_register_gfx(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
