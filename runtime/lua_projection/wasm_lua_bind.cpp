#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "wasm_host/wasm_host_service.hpp"

#include <algorithm>
#include <array>

#include "generated/wasm_lua_deps.generated.hpp"

namespace ark::runtime {
namespace {

using lua_bind::caller_mod_id;
using lua_bind::get_host;

int lua_wasm_call(lua_State* L) {
    const auto name = lua_bind::arg_sv(L, 1);
    const auto input = lua_isnoneornil(L, 2) ? std::string_view{} : lua_bind::arg_sv(L, 2);
    std::array<uint32_t, 16> args{};
    const auto count = std::max(lua_gettop(L) - 2, 0);
    if (count > static_cast<int>(args.size())) return luaL_error(L, "too many WebAssembly arguments");
    for (int i = 0; i < count; ++i) {
        const auto value = luaL_checkinteger(L, i + 3);
        if (value < INT32_MIN || value > UINT32_MAX) {
            return luaL_argerror(L, i + 3, "expected 32-bit integer");
        }
        args[static_cast<size_t>(i)] = static_cast<uint32_t>(value);
    }

    auto* host = get_host(L);
    auto* wasm = wasm_ports(host).wasm_host_service;
    uint32_t result = 0;
    bool trapped = false;
    std::string error = "WebAssembly host unavailable";
    std::string output;
    if (!wasm || !wasm->exchange(caller_mod_id(L), name, input,
        std::span(args).first(static_cast<size_t>(count)), result, output, trapped, error)) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushinteger(L, static_cast<int32_t>(result));
    lua_pushlstring(L, output.data(), output.size());
    return 2;
}

} // namespace

#include "generated/idl_wasm_lua_bind.generated.hpp"

namespace lua_bind {

void register_wasm(ILuaBindingRegistrar& reg) {
    bind_wasm_ports(reg);
    idl_register_wasm(reg);
}

} // namespace lua_bind
} // namespace ark::runtime
