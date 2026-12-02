#include "updater_engine.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ark_updater_ext {

#include "generated/idl_updater_lua_bridge.generated.hpp"

bool register_updater_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    return ctx && lua && ARK_API_HAS_FIELD(lua, ArkHostLuaBridgeAPI, register_lua_namespace) &&
           idl_register_updater(ctx, lua);
}

void unregister_updater_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    if (ctx && lua && ARK_API_HAS_FIELD(lua, ArkHostLuaBridgeAPI, unregister_lua_namespace)) {
        idl_unregister_updater(ctx, lua);
    }
}

} // namespace ark_updater_ext
