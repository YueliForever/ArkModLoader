// =============================================================================
// AUTO-GENERATED FROM runtime/ipc_service/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/runtime_module.hpp"
#include "host/script_debug_port.hpp"
#include "host/service_locator.hpp"

namespace ark::runtime {

struct IpcDeps {
    IScriptDebugPort* script_debug = nullptr;
};

class IpcModuleBase : public ManifestRuntimeModule {
public:
    IpcModuleBase() : ManifestRuntimeModule(manifests::kIpc) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.script_debug = nullptr;
    }

    void bind_host_services(const ServiceLocator& services) final {
        deps_.script_debug = services.get<IScriptDebugPort>();
    }

protected:
    [[nodiscard]] const IpcDeps& deps() const noexcept { return deps_; }

private:
    IpcDeps deps_{};
};

} // namespace ark::runtime
