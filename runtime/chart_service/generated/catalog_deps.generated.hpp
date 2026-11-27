// =============================================================================
// AUTO-GENERATED FROM runtime/chart_service/catalog/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/runtime_module.hpp"
#include "host/runtime_services_port.hpp"
#include "host/service_locator.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "storage_service/mod_storage_port.hpp"
#include "vfs_service/vfs_port.hpp"

namespace ark::runtime {

struct CatalogDeps {
    IModStoragePort* mod_storage = nullptr;
    IRuntimeServicesRegistryPort* runtime_services_registry = nullptr;
    ISandboxIsolationPort* sandbox_isolation = nullptr;
    IVfsPort* vfs = nullptr;
    core::IVfsFacet* vfs_facet = nullptr;
};

class CatalogModuleBase : public ManifestRuntimeModule {
public:
    CatalogModuleBase() : ManifestRuntimeModule(manifests::kCatalog) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.mod_storage = &services.require<IModStoragePort>();
        deps_.runtime_services_registry = services.get<IRuntimeServicesRegistryPort>();
        deps_.sandbox_isolation = services.get<ISandboxIsolationPort>();
        deps_.vfs = services.get<IVfsPort>();
        deps_.vfs_facet = facets.vfs;
    }

protected:
    [[nodiscard]] const CatalogDeps& deps() const noexcept { return deps_; }

private:
    CatalogDeps deps_{};
};

} // namespace ark::runtime
