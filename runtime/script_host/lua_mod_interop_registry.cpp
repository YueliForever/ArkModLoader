#include "script_host/lua_mod_interop_registry.hpp"

#include "ark/core/mod_bus.hpp"

#include <vector>

namespace ark::runtime {

void LuaModInteropRegistry::prune_mod(core::ModBus* mod_bus, std::string_view mod_id) {
    std::erase_if(dispatch_registrations_, [&](const DispatchRegistration& endpoint) {
        if (endpoint.owner != mod_id) return false;
        if (mod_bus) mod_bus->unregister_dispatch(endpoint.handle, endpoint.owner);
        return true;
    });
}

void LuaModInteropRegistry::clear_all(core::ModBus* mod_bus) {
    if (mod_bus) {
        for (const auto& endpoint : dispatch_registrations_) {
            mod_bus->unregister_dispatch(endpoint.handle, endpoint.owner);
        }
    }
    dispatch_registrations_.clear();
}

} // namespace ark::runtime
