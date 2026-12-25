// =============================================================================
// AUTO-GENERATED FROM runtime/audio_service/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/runtime_module.hpp"
#include "host/runtime_services_port.hpp"
#include "host/service_locator.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

struct AudioDeps {
    IRuntimeServicesRegistryPort* runtime_services_registry = nullptr;
    ISandboxIsolationPort* sandbox_isolation = nullptr;
    IUiBridgePort* ui_bridge = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    core::IVfsFacet* vfs_facet = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
};

class AudioModuleBase : public ManifestRuntimeModule {
public:
    AudioModuleBase() : ManifestRuntimeModule(manifests::kAudio) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.runtime_services_registry = services.get<IRuntimeServicesRegistryPort>();
        deps_.sandbox_isolation = services.get<ISandboxIsolationPort>();
        deps_.ui_bridge = services.get<IUiBridgePort>();
        deps_.hook_facet = facets.hook;
        deps_.vfs_facet = facets.vfs;
        deps_.mod_bus_facet = facets.mod_bus;
    }

protected:
    [[nodiscard]] const AudioDeps& deps() const noexcept { return deps_; }

private:
    AudioDeps deps_{};
};

} // namespace ark::runtime
