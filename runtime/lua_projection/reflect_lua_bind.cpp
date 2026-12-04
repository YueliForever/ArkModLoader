#include "lua_projection/reflect_engine.hpp"
#include "host/reflect_host_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "ui_service/ui_tree_service.hpp"

namespace ark::runtime {
ReflectServices resolve_reflect_services(LuaScriptHost* h) {
    if (!h) return {};
    return {h->service<IReflectHostPort>(), h->service<IUiBridgePort>(),
            h->service<ISandboxIsolationPort>(), h->service<UiTreeService>()};
}
#include "generated/idl_reflect_lua_bind.generated.hpp"
namespace lua_bind {
void register_reflect(ILuaBindingRegistrar& reg) { idl_register_reflect(reg); }
} // namespace lua_bind
} // namespace ark::runtime
