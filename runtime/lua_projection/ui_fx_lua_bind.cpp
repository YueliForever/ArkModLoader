#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "ui_service/touch_port.hpp"
#include "ui_service/tween_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::check_handle;
using lua_bind::get_host;
using lua_bind::invoke_lua_callback;
using lua_bind::invoke_lua_callback_ret;
using lua_bind::retain_lua_ref;

int lua_ui_register_button(lua_State* L) {
    auto* host = get_host(L);
    const ArkNodeHandle h = check_handle(L, 1);
    const bool modal_only = lua_toboolean(L, 2) != 0;
    luaL_checktype(L, 3, LUA_TFUNCTION);
    if (!host || !host->service<IUiBridgePort>() || !host->service<ITouchRouterPort>() || h == kInvalidNodeHandle) {
        lua_pushinteger(L, 0);
        return 1;
    }

    const std::string mod_id = caller_mod_id(L);
    void* owner_scene = host->service<IUiBridgePort>()->owner_scene_of(h);
    auto click_guard = retain_lua_ref(L, host, 3);

    ButtonPressCallback press_cb = nullptr;
    if (lua_gettop(L) >= 4 && lua_isfunction(L, 4)) {
        auto press_guard = retain_lua_ref(L, host, 4);
        press_cb = [host, press_guard, mod_id](bool pressed) {
            invoke_lua_callback(host, press_guard, mod_id, "Button press error", 1,
                                [pressed](lua_State* st) { lua_pushboolean(st, pressed ? 1 : 0); });
        };
    }

    DesignRect fallback{};
    if (auto b = host->service<IUiBridgePort>()->get_design_bounds(h)) {
        fallback = DesignRect{b->cx, b->cy, b->width, b->height};
    }
    const uint64_t bid = host->service<ITouchRouterPort>()->register_button(
        mod_id, owner_scene, h, fallback, modal_only,
        [host, click_guard, mod_id]() {
            invoke_lua_callback(host, click_guard, mod_id, "Button click error", 0, [](lua_State*) {});
        },
        std::move(press_cb));
    lua_pushinteger(L, static_cast<lua_Integer>(bid));
    return 1;
}

static uint64_t register_scroll_common(lua_State* L, ArkNodeHandle owner_h, ArkNodeHandle bounds_h,
                                       DesignRect rect, bool modal_only, int fn_idx) {
    auto* host = get_host(L);
    if (!host || !host->service<IUiBridgePort>() || !host->service<ITouchRouterPort>()) return 0;
    const std::string mod_id = caller_mod_id(L);
    void* owner_scene = host->service<IUiBridgePort>()->owner_scene_of(owner_h);
    auto fn_guard = retain_lua_ref(L, host, fn_idx);
    return host->service<ITouchRouterPort>()->register_scroll_area(
        mod_id, owner_scene, bounds_h, rect, modal_only, [host, fn_guard, mod_id](float dy) {
            invoke_lua_callback(host, fn_guard, mod_id, "Scroll callback error", 1,
                                [dy](lua_State* st) { lua_pushnumber(st, static_cast<lua_Number>(dy)); });
        });
}

int lua_ui_register_scroll_area(lua_State* L) {
    auto* host = get_host(L);
    const ArkNodeHandle bounds_h = check_handle(L, 1);
    const bool modal_only = lua_toboolean(L, 2) != 0;
    luaL_checktype(L, 3, LUA_TFUNCTION);
    if (!host || !host->service<IUiBridgePort>() || bounds_h == kInvalidNodeHandle) {
        lua_pushinteger(L, 0);
        return 1;
    }
    DesignRect fallback{};
    if (auto b = host->service<IUiBridgePort>()->get_design_bounds(bounds_h)) {
        fallback = DesignRect{b->cx, b->cy, b->width, b->height};
    }
    lua_pushinteger(L, static_cast<lua_Integer>(register_scroll_common(L, bounds_h, bounds_h, fallback, modal_only, 3)));
    return 1;
}

int lua_ui_register_scroll_rect(lua_State* L) {
    const ArkNodeHandle owner_h = check_handle(L, 1);
    const DesignRect rect{static_cast<float>(luaL_checknumber(L, 2)), static_cast<float>(luaL_checknumber(L, 3)),
                          static_cast<float>(luaL_checknumber(L, 4)), static_cast<float>(luaL_checknumber(L, 5))};
    const bool modal_only = lua_toboolean(L, 6) != 0;
    luaL_checktype(L, 7, LUA_TFUNCTION);
    lua_pushinteger(L, static_cast<lua_Integer>(register_scroll_common(L, owner_h, kInvalidNodeHandle, rect, modal_only, 7)));
    return 1;
}

int lua_ui_register_drag_rect(lua_State* L) {
    auto* host = get_host(L);
    const ArkNodeHandle owner_h = check_handle(L, 1);
    const DesignRect rect{static_cast<float>(luaL_checknumber(L, 2)), static_cast<float>(luaL_checknumber(L, 3)),
                          static_cast<float>(luaL_checknumber(L, 4)), static_cast<float>(luaL_checknumber(L, 5))};
    const bool modal_only = lua_toboolean(L, 6) != 0;
    luaL_checktype(L, 7, LUA_TFUNCTION);
    if (!host || !host->service<IUiBridgePort>() || !host->service<ITouchRouterPort>()) {
        lua_pushinteger(L, 0);
        return 1;
    }

    const std::string mod_id = caller_mod_id(L);
    void* owner_scene = host->service<IUiBridgePort>()->owner_scene_of(owner_h);
    auto fn_guard = retain_lua_ref(L, host, 7);
    const uint64_t sid = host->service<ITouchRouterPort>()->register_drag_area_filter(
        mod_id, owner_scene, kInvalidNodeHandle, rect, modal_only,
        [host, fn_guard, mod_id](int phase, float x, float y, float dx, float dy) -> bool {
            bool accepted = true;
            invoke_lua_callback_ret(
                host, fn_guard, mod_id, "Drag callback error", 5, 1,
                [&](lua_State* st) {
                    lua_pushinteger(st, phase);
                    lua_pushnumber(st, static_cast<lua_Number>(x));
                    lua_pushnumber(st, static_cast<lua_Number>(y));
                    lua_pushnumber(st, static_cast<lua_Number>(dx));
                    lua_pushnumber(st, static_cast<lua_Number>(dy));
                },
                [&](lua_State* st) {
                    if (lua_isboolean(st, -1) && lua_toboolean(st, -1) == 0) accepted = false;
                });
            return accepted;
        });
    lua_pushinteger(L, static_cast<lua_Integer>(sid));
    return 1;
}

int lua_ui_create_button(lua_State* L) {
    auto* host = get_host(L);
    const ArkNodeHandle parent = check_handle(L, 1);
    const char* bg_tex = luaL_checkstring(L, 2);
    const char* label = luaL_checkstring(L, 3);
    const float x = static_cast<float>(luaL_checknumber(L, 4));
    const float y = static_cast<float>(luaL_checknumber(L, 5));
    const float w = static_cast<float>(luaL_checknumber(L, 6));
    const float h = static_cast<float>(luaL_checknumber(L, 7));
    const int z = static_cast<int>(luaL_optinteger(L, 8, 20));
    luaL_checktype(L, 9, LUA_TFUNCTION);
    const bool modal_only = lua_toboolean(L, 10) != 0;
    if (!host || !host->service<IUiBridgePort>()) {
        lua_pushinteger(L, 0);
        return 1;
    }

    auto* ui = host->service<IUiBridgePort>();
    const std::string mod_id = caller_mod_id(L);
    const ArkNodeHandle btn = ui->create_sprite(mod_id, parent, bg_tex, z);
    if (btn == kInvalidNodeHandle) {
        lua_pushinteger(L, 0);
        return 1;
    }
    ui->set_position(btn, x, y);
    ui->size_sprite(btn, w, h);
    if (label && label[0] != '\0') {
        auto tex_sz = ui->get_content_size(btn);
        auto sc = ui->get_scale(btn);
        const float lw = (tex_sz && tex_sz->x > 0.5f) ? tex_sz->x : w;
        const float lh = (tex_sz && tex_sz->y > 0.5f) ? tex_sz->y : h;
        const float inv_sx = (sc && std::fabs(sc->x) > 0.01f) ? (1.0f / sc->x) : 1.0f;
        const float inv_sy = (sc && std::fabs(sc->y) > 0.01f) ? (1.0f / sc->y) : 1.0f;
        if (const ArkNodeHandle txt = ui->create_label(mod_id, btn, label, 1.0f, 1); txt != kInvalidNodeHandle) {
            ui->set_position(txt, lw * 0.5f, lh * 0.5f);
            ui->set_scale(txt, 0.85f * inv_sx, 0.85f * inv_sy);
        }
    }

    if (host->service<ITouchRouterPort>()) {
        auto fn_guard = retain_lua_ref(L, host, 9);
        void* owner_scene = ui->owner_scene_of(btn);
        auto base_sc = ui->get_scale(btn);
        const float bsx = base_sc ? base_sc->x : 1.0f;
        const float bsy = base_sc ? base_sc->y : 1.0f;
        DesignRect hit_rect{x, y, w, h};
        if (auto bounds = ui->get_design_bounds(btn); bounds && bounds->width > 0.5f && bounds->height > 0.5f) {
            hit_rect = DesignRect{bounds->cx, bounds->cy, bounds->width, bounds->height};
        }
        std::weak_ptr<bool> press_tok = host->vm_token();
        host->service<ITouchRouterPort>()->register_button(
            mod_id, owner_scene, btn, hit_rect, modal_only,
            [host, fn_guard, mod_id]() {
                invoke_lua_callback(host, fn_guard, mod_id, "Button click error", 0, [host](lua_State*) {
                    if (host->service<IUiBridgePort>()) host->service<IUiBridgePort>()->play_ui_sfx(13);
                });
            },
            [host, press_tok, btn, bsx, bsy](bool pressed) {
                if (press_tok.expired() || !host->service<IUiBridgePort>() || !host->service<IUiBridgePort>()->is_valid(btn)) {
                    return;
                }
                const float k = pressed ? 0.94f : 1.0f;
                if (host->service<ITweenPort>()) {
                    host->service<ITweenPort>()->cancel_for_node(btn);
                    host->service<ITweenPort>()->fx_scale(btn, bsx * k, bsy * k, 0.06f, EaseType::OutQuad);
                } else {
                    host->service<IUiBridgePort>()->set_scale(btn, bsx * k, bsy * k);
                }
            });
    }
    lua_pushinteger(L, static_cast<lua_Integer>(btn));
    return 1;
}

int lua_ui_create_native_button(lua_State* L) {
    auto* host = get_host(L);
    const ArkNodeHandle parent = check_handle(L, 1);
    const char* normal_tex = luaL_checkstring(L, 2);
    const char* pressed_tex = luaL_optstring(L, 3, normal_tex);
    const int z = static_cast<int>(luaL_optinteger(L, 4, 0));
    if (!host || !host->service<IUiBridgePort>() || parent == kInvalidNodeHandle) {
        lua_pushinteger(L, 0);
        return 1;
    }

    const std::string mod_id = caller_mod_id(L);
    std::function<void()> click_cb = nullptr;
    if (lua_gettop(L) >= 5 && lua_isfunction(L, 5)) {
        auto fn_guard = retain_lua_ref(L, host, 5);
        click_cb = [host, fn_guard, mod_id]() {
            invoke_lua_callback(host, fn_guard, mod_id, "Native button click error", 0, [](lua_State*) {});
        };
    }
    const ArkNodeHandle h = host->service<IUiBridgePort>()->create_native_button(
        mod_id, parent, normal_tex, pressed_tex ? pressed_tex : "", z, std::move(click_cb));
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_ui_push_modal(lua_State* L) {
    auto* host = get_host(L);
    const char* modal_id = luaL_checkstring(L, 1);
    const ArkNodeHandle owner_h = static_cast<ArkNodeHandle>(luaL_optinteger(L, 2, 0));
    void* owner_scene = (host && host->service<IUiBridgePort>() && owner_h != 0)
                            ? host->service<IUiBridgePort>()->owner_scene_of(owner_h)
                            : nullptr;
    if (host && host->service<ITouchRouterPort>()) {
        host->service<ITouchRouterPort>()->push_modal(modal_id, owner_scene, caller_mod_id(L));
    }
    return 0;
}

static std::vector<Vec2f> read_point_list(lua_State* L, int idx) {
    std::vector<Vec2f> pts;
    luaL_checktype(L, idx, LUA_TTABLE);
    const lua_Integer n = luaL_len(L, idx);
    if (n <= 0 || n > 4096) return pts;
    pts.reserve(static_cast<size_t>(n));
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_geti(L, idx, i);
        if (lua_istable(L, -1)) {
            lua_geti(L, -1, 1);
            lua_geti(L, -2, 2);
            if (lua_isnumber(L, -2) && lua_isnumber(L, -1)) {
                pts.push_back(Vec2f{static_cast<float>(lua_tonumber(L, -2)),
                                    static_cast<float>(lua_tonumber(L, -1))});
                lua_pop(L, 2);
            } else {
                lua_pop(L, 2);
                lua_getfield(L, -1, "x");
                lua_getfield(L, -2, "y");
                if (lua_isnumber(L, -2) && lua_isnumber(L, -1)) {
                    pts.push_back(Vec2f{static_cast<float>(lua_tonumber(L, -2)),
                                        static_cast<float>(lua_tonumber(L, -1))});
                }
                lua_pop(L, 2);
            }
        }
        lua_pop(L, 1);
    }
    return pts;
}

static ArkTweenHandle tag_lua_tween(ITweenPort* fx, const std::string& owner, ArkTweenHandle id) {
    if (fx && id != kInvalidTweenHandle && !owner.empty()) fx->tag_owner(id, owner);
    return id;
}

template <typename Method, typename... Args>
static ArkTweenHandle start_owned_tween(ITweenPort& engine, Method method,
                                        const std::string& owner, Args... args) {
    return tag_lua_tween(&engine, owner, (engine.*method)(args...));
}

#include "generated/idl_ui_fx_lua_bind.generated.hpp"

namespace lua_bind {

void register_ui(ILuaBindingRegistrar& reg) {
    idl_register_ui(reg);
}

void register_fx(ILuaBindingRegistrar& reg) {
    idl_register_fx(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
