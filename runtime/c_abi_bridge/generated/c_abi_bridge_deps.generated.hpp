// =============================================================================
// AUTO-GENERATED FROM runtime/c_abi_bridge/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"

namespace ark::runtime {

struct CAbiBridgeDeps {
    core::IModBusFacet* mod_bus_facet = nullptr;
    core::ICodePatchFacet* code_patch_facet = nullptr;
};

class CAbiBridgeModuleBase : public ManifestRuntimeModule {
public:
    CAbiBridgeModuleBase() : ManifestRuntimeModule(manifests::kCAbiBridge) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.mod_bus_facet = facets.mod_bus;
        deps_.code_patch_facet = facets.code_patch;
    }

protected:
    [[nodiscard]] const CAbiBridgeDeps& deps() const noexcept { return deps_; }

private:
    CAbiBridgeDeps deps_{};
};

} // namespace ark::runtime
