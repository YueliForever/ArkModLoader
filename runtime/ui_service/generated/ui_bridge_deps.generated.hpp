// =============================================================================
// AUTO-GENERATED FROM runtime/ui_service/ui_bridge/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"

namespace ark::runtime {

struct UiBridgeDeps {
    core::IHookFacet* hook_facet = nullptr;
    const core::IRttiFacet* rtti_facet = nullptr;
    core::IVfsFacet* vfs_facet = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
};

class UiBridgeModuleBase : public ManifestRuntimeModule {
public:
    UiBridgeModuleBase() : ManifestRuntimeModule(manifests::kUiBridge) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.hook_facet = facets.hook;
        deps_.rtti_facet = facets.rtti;
        deps_.vfs_facet = facets.vfs;
        deps_.mod_bus_facet = facets.mod_bus;
    }

protected:
    [[nodiscard]] const UiBridgeDeps& deps() const noexcept { return deps_; }

private:
    UiBridgeDeps deps_{};
};

} // namespace ark::runtime
