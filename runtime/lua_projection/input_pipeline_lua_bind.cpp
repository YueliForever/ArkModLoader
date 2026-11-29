#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "input_pipeline/advanced_input_service.hpp"
#include "note_pipeline/note_pipeline_port.hpp"
#include "ui_service/touch_port.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::get_host;
using lua_bind::invoke_lua_callback;
using lua_bind::invoke_lua_callback_ret;
using lua_bind::raw_get_field;
using lua_bind::retain_lua_ref;

inline void encode_active_finger(lua_State* L, const ArkActiveFingerSample& value);
inline ArkGestureRuleSpec decode_gesture_rule_spec(lua_State* L, int idx);

int lua_input_pipeline_register_gesture_rule(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    if (!host || !host->service<AdvancedInputService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    ArkGestureRuleSpec spec = decode_gesture_rule_spec(L, 1);
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    raw_get_field(L, 1, "note_handle");
    std::function<void*()> resolve_note;
    if (!lua_isnil(L, -1)) {
        const auto handle = static_cast<uint64_t>(lua_tointeger(L, -1));
        auto* notes = host->service<INotePipelinePort>();
        if (!notes || host->sandbox_mode() != ARK_SANDBOX_OFFLINE || !notes->resolve_owned_note(handle, owner)) {
            lua_pushinteger(L, 0);
            return 1;
        }
        lua_pop(L, 1);
        spec.judge_type = static_cast<uint8_t>(std::clamp(lua_bind::int_field(L, 1, "judge_type", 0), 0, 2));
        spec.auto_settle = 1;
        resolve_note = [notes, handle, owner]() { return notes->resolve_owned_note(handle, owner); };
    } else {
        lua_pop(L, 1);
    }

    AdvancedInputService::LuaGestureTriggerFn cb;
    if (lua_isfunction(L, 2)) {
        auto fn_ref = retain_lua_ref(L, host, 2);
        cb = [host, fn_ref, owner](int32_t touch_id, int32_t clock_ms, int32_t delta_ms) {
            invoke_lua_callback(host, fn_ref, owner, "input_pipeline.gesture error", 3, [&](lua_State* vm) {
                lua_pushinteger(vm, touch_id);
                lua_pushinteger(vm, clock_ms);
                lua_pushinteger(vm, delta_ms);
            }, false);
        };
    }
    const uint64_t h = host->service<AdvancedInputService>()->register_lua_gesture_rule(
        owner, spec, std::move(cb), std::move(resolve_note));
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_input_pipeline_on_touch_move(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (!host || !host->service<AdvancedInputService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto fn_ref = retain_lua_ref(L, host, 1);
    const uint64_t h = host->service<AdvancedInputService>()->register_lua_touch_move_hook(
        owner, [host, fn_ref, owner](int32_t clock_ms, const std::vector<ArkActiveFingerSample>& fingers) {
            invoke_lua_callback(host, fn_ref, owner, "input_pipeline.on_touch_move error", 2, [&](lua_State* vm) {
                lua_pushinteger(vm, clock_ms);
                lua_createtable(vm, static_cast<int>(fingers.size()), 0);
                for (size_t i = 0; i < fingers.size(); ++i) {
                    encode_active_finger(vm, fingers[i]);
                    lua_rawseti(vm, -2, static_cast<lua_Integer>(i + 1));
                }
            }, false);
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_input_pipeline_on_continuous_tick(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (!host || !host->service<AdvancedInputService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto fn_ref = retain_lua_ref(L, host, 1);
    const uint64_t h = host->service<AdvancedInputService>()->register_lua_continuous_hook(
        owner, [host, fn_ref, owner](int32_t clock_ms) {
            invoke_lua_callback(host, fn_ref, owner, "input_pipeline.on_continuous_tick error", 1,
                                [clock_ms](lua_State* vm) { lua_pushinteger(vm, clock_ms); }, false);
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_input_pipeline_register_dynamic_area(lua_State* L) {
    auto* host = get_host(L);
    const auto handle = static_cast<uint64_t>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TFUNCTION);
    auto* notes = host ? host->service<INotePipelinePort>() : nullptr;
    if (!host || !host->service<AdvancedInputService>() || !notes ||
        host->sandbox_mode() != ARK_SANDBOX_OFFLINE || handle == 0) {
        lua_pushinteger(L, 0);
        return 1;
    }
    void* initial = notes->resolve_live_note(handle);
    if (!initial) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto fn_ref = retain_lua_ref(L, host, 2);
    auto eval = [host, fn_ref, owner](int32_t now_ms, ArkDynamicAreaBounds& out_bounds) -> bool {
        bool ok = false;
        invoke_lua_callback_ret(
            host, fn_ref, owner, "input_pipeline.dynamic_area error", 1, 1,
            [now_ms](lua_State* vm) { lua_pushinteger(vm, now_ms); },
            [&](lua_State* vm) {
                if (!lua_istable(vm, -1)) return;
                out_bounds = ArkDynamicAreaBounds{};
                raw_get_field(vm, -1, "active");
                out_bounds.active = lua_isnil(vm, -1) ? 1 : (lua_toboolean(vm, -1) ? 1 : 0);
                lua_pop(vm, 1);
                raw_get_field(vm, -1, "plane");
                const char* pl = lua_tostring(vm, -1);
                out_bounds.plane = (pl && std::string_view(pl) == "xz") ? 0 : 1;
                lua_pop(vm, 1);
                auto rf = [&](const char* k, float& dst) {
                    raw_get_field(vm, -1, k);
                    if (lua_isnumber(vm, -1)) dst = static_cast<float>(lua_tonumber(vm, -1));
                    lua_pop(vm, 1);
                };
                rf("min_x", out_bounds.min_x); rf("max_x", out_bounds.max_x);
                rf("min_v", out_bounds.min_v); rf("max_v", out_bounds.max_v);
                ok = (out_bounds.active != 0) &&
                     std::isfinite(out_bounds.min_x) && std::isfinite(out_bounds.max_x) &&
                     std::isfinite(out_bounds.min_v) && std::isfinite(out_bounds.max_v) &&
                     out_bounds.min_x <= out_bounds.max_x && out_bounds.min_v <= out_bounds.max_v;
            },
            false);
        return ok;
    };
    const uint64_t h = host->service<AdvancedInputService>()->register_lua_dynamic_area(
        owner, initial, std::move(eval), [notes, handle]() { return notes->resolve_live_note(handle); });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_input_pipeline_set_arctap_horizontal_span(lua_State* L) {
    auto* host = get_host(L);
    const auto handle = static_cast<uint64_t>(luaL_checkinteger(L, 1));
    const float center_x = static_cast<float>(luaL_checknumber(L, 2));
    const float half_width = static_cast<float>(luaL_checknumber(L, 3));
    void* note = (host && host->service<AdvancedInputService>() && host->service<INotePipelinePort>() &&
                  host->sandbox_mode() == ARK_SANDBOX_OFFLINE && handle != 0)
                     ? host->service<INotePipelinePort>()->resolve_live_note(handle)
                     : nullptr;
    if (!note) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    lua_pushboolean(L, host->service<AdvancedInputService>()->set_arctap_horizontal_span(
                           owner, note, center_x, half_width) ? 1 : 0);
    return 1;
}

#include "generated/idl_input_pipeline_lua_bind.generated.hpp"

namespace lua_bind {

void register_input_pipeline(ILuaBindingRegistrar& reg) {
    idl_register_input_pipeline(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
