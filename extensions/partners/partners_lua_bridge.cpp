/**
 * Standalone First-Party Partners Extension — Native-to-Lua Bridge (`ark.partners.*`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 */

#include "partners_engine.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ark_partners_ext {

#include "generated/idl_partners_lua_bridge.generated.hpp"

void push_skill_tick_state_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ArkSkillTickState& st) {
    if (!call || !lua || !lua->lua_create_table || !lua->lua_push_result) return;
    idl_bridge::push_table(lua, call, encode_skill_tick_state(lua, call, st));
}

SkillRuntimeDecision parse_skill_decision_value(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ArkValue& val) {
    if (!call || !lua || val.type != ARK_VAL_TABLE) return SkillRuntimeDecision{};
    return decode_skill_decision(lua, call, val.table_handle);
}

bool register_partners_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    return idl_register_partners(ctx, lua);
}

void unregister_partners_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    idl_unregister_partners(ctx, lua);
}

} // namespace ark_partners_ext
