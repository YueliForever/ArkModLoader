/**
 * Standalone First-Party ArcCreate Scenecontrol & .arcpkg Extension — Lua Bridge (`ark.scenecontrol.*`).
 *
 * Compiles strictly against public `sdk/c_api/` + `sdk/cpp/` ONLY (zero kernel libs or `lua.h`).
 */

#include "scenecontrol_engine.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ark_scenecontrol_ext {

#include "generated/idl_scenecontrol_lua_bridge.generated.hpp"

bool register_scenecontrol_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    if (!ctx || !lua || !ARK_API_HAS_FIELD(lua, ArkHostLuaBridgeAPI, register_lua_namespace)) {
        return false;
    }
    return idl_register_scenecontrol(ctx, lua);
}

void unregister_scenecontrol_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    if (!ctx || !lua || !ARK_API_HAS_FIELD(lua, ArkHostLuaBridgeAPI, unregister_lua_namespace)) {
        return;
    }
    idl_unregister_scenecontrol(ctx, lua);
}

} // namespace ark_scenecontrol_ext
