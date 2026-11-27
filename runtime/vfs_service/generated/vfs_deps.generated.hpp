// =============================================================================
// AUTO-GENERATED FROM runtime/vfs_service/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/runtime_module.hpp"
#include "host/runtime_services_port.hpp"
#include "host/service_locator.hpp"

namespace ark::runtime {

struct VfsDeps {
    IRuntimeServicesRegistryPort* runtime_services_registry = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    const core::IRttiFacet* rtti_facet = nullptr;
    core::IVfsFacet* vfs_facet = nullptr;
};

class VfsModuleBase : public ManifestRuntimeModule {
public:
    VfsModuleBase() : ManifestRuntimeModule(manifests::kVfs) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.runtime_services_registry = services.get<IRuntimeServicesRegistryPort>();
        deps_.hook_facet = facets.hook;
        deps_.rtti_facet = facets.rtti;
        deps_.vfs_facet = facets.vfs;
    }

protected:
    [[nodiscard]] const VfsDeps& deps() const noexcept { return deps_; }

private:
    VfsDeps deps_{};
};

} // namespace ark::runtime
