#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "history_service/history_service.hpp"

#include <algorithm>
#include <climits>
#include <cstdint>

namespace ark::runtime {

#include "generated/idl_history_lua_bind.generated.hpp"

namespace lua_bind {

void push_completed_run_table(lua_State* L, const CompletedRunRecord& r) {
    encode_completed_run(L, r);
}

void register_history(ILuaBindingRegistrar& reg) {
    idl_register_history(reg);
}

void register_profile(ILuaBindingRegistrar& reg) {
    idl_register_profile(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
