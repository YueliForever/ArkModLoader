// =============================================================================
// AUTO-GENERATED FROM runtime/sandbox_service/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/runtime_module.hpp"
#include "host/runtime_services_port.hpp"
#include "host/service_locator.hpp"

namespace ark::runtime {

struct IsolationDeps {
    IRuntimeServicesRegistryPort* runtime_services_registry = nullptr;
    core::IHookFacet* hook_facet = nullptr;
};

class IsolationModuleBase : public ManifestRuntimeModule {
public:
    IsolationModuleBase() : ManifestRuntimeModule(manifests::kIsolation) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.runtime_services_registry = services.get<IRuntimeServicesRegistryPort>();
        deps_.hook_facet = facets.hook;
    }

protected:
    [[nodiscard]] const IsolationDeps& deps() const noexcept { return deps_; }

private:
    IsolationDeps deps_{};
};

} // namespace ark::runtime
