/**
 * Standalone First-Party Replay Extension — Native-to-Lua Bridge (`ark.replay.*`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 */

#include "replay_engine.hpp"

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

namespace ark_replay_ext {

inline const char* pace_status_name(int32_t pace_sign) noexcept {
    return pace_sign > 0 ? "ahead" : (pace_sign < 0 ? "behind" : "tied");
}

#include "generated/idl_replay_lua_bridge.generated.hpp"

void push_replay_summary_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ReplaySummary& s) {
    if (!call || !lua || !lua->lua_push_result) return;
    idl_bridge::push_table(lua, call, encode_replay_summary(lua, call, s));
}

void push_ghost_pace_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ArkGhostPaceSnapshot& p) {
    if (!call || !lua || !lua->lua_push_result) return;
    idl_bridge::push_table(lua, call, encode_ghost_pace(lua, call, p));
}

bool register_replay_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    if (!ctx || !lua || !ARK_API_HAS_FIELD(lua, ArkHostLuaBridgeAPI, lua_release_callback)) {
        return false;
    }
    return idl_register_replay(ctx, lua);
}

void unregister_replay_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    if (!ctx || !lua || !ARK_API_HAS_FIELD(lua, ArkHostLuaBridgeAPI, unregister_lua_namespace)) {
        return;
    }
    idl_unregister_replay(ctx, lua);
}

} // namespace ark_replay_ext
