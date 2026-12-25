// =============================================================================
// AUTO-GENERATED FROM runtime/net_service/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/registry_port.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "storage_service/mod_storage_port.hpp"

namespace ark::runtime {

struct NetDeps {
    ISandboxIsolationPort* sandbox_isolation = nullptr;
    IModStoragePort* mod_storage = nullptr;
    IRegistryPort* registry = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
    core::INetworkModeFacet* network_mode_facet = nullptr;
};

class NetModuleBase : public ManifestRuntimeModule {
public:
    NetModuleBase() : ManifestRuntimeModule(manifests::kNet) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.sandbox_isolation = &services.require<ISandboxIsolationPort>();
        deps_.mod_storage = services.get<IModStoragePort>();
        deps_.registry = services.get<IRegistryPort>();
        deps_.hook_facet = facets.hook;
        deps_.mod_bus_facet = facets.mod_bus;
        deps_.network_mode_facet = facets.network_mode;
    }

protected:
    [[nodiscard]] const NetDeps& deps() const noexcept { return deps_; }

private:
    NetDeps deps_{};
};

} // namespace ark::runtime
