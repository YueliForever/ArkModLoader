// =============================================================================
// AUTO-GENERATED FROM runtime/registry_service/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/runtime_module.hpp"
#include "host/runtime_services_port.hpp"
#include "host/service_locator.hpp"

namespace ark::runtime {

struct RegistryDeps {
    IRuntimeServicesRegistryPort* runtime_services_registry = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
    core::INetworkModeFacet* network_mode_facet = nullptr;
};

class RegistryModuleBase : public ManifestRuntimeModule {
public:
    RegistryModuleBase() : ManifestRuntimeModule(manifests::kRegistry) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.runtime_services_registry = services.get<IRuntimeServicesRegistryPort>();
        deps_.mod_bus_facet = facets.mod_bus;
        deps_.network_mode_facet = facets.network_mode;
    }

protected:
    [[nodiscard]] const RegistryDeps& deps() const noexcept { return deps_; }

private:
    RegistryDeps deps_{};
};

} // namespace ark::runtime
