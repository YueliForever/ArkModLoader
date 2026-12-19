#include "lua_projection/reflect_engine.hpp"
#include "host/reflect_host_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "ui_service/ui_tree_port.hpp"

#include "generated/reflect_lua_deps.generated.hpp"

namespace ark::runtime {
#include "generated/idl_reflect_lua_bind.generated.hpp"
namespace lua_bind {
void register_reflect(ILuaBindingRegistrar& reg) {
    bind_reflect_ports(reg);
    idl_register_reflect(reg);
}
} // namespace lua_bind
} // namespace ark::runtime
