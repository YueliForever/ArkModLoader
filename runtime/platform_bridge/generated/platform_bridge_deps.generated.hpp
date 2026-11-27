// =============================================================================
// AUTO-GENERATED FROM runtime/platform_bridge/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"

namespace ark::runtime {

struct PlatformBridgeDeps {
    core::IModBusFacet* mod_bus_facet = nullptr;
};

class PlatformBridgeModuleBase : public ManifestRuntimeModule {
public:
    PlatformBridgeModuleBase() : ManifestRuntimeModule(manifests::kPlatformBridge) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.mod_bus_facet = facets.mod_bus;
    }

protected:
    [[nodiscard]] const PlatformBridgeDeps& deps() const noexcept { return deps_; }

private:
    PlatformBridgeDeps deps_{};
};

} // namespace ark::runtime
