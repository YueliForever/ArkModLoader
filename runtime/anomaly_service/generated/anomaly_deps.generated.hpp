// =============================================================================
// AUTO-GENERATED FROM runtime/anomaly_service/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

struct AnomalyDeps {
    ISandboxIsolationPort* sandbox_isolation = nullptr;
    IGameplayPort* gameplay = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    const core::IRttiFacet* rtti_facet = nullptr;
};

class AnomalyModuleBase : public ManifestRuntimeModule {
public:
    AnomalyModuleBase() : ManifestRuntimeModule(manifests::kAnomaly) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.sandbox_isolation = &services.require<ISandboxIsolationPort>();
        deps_.gameplay = services.get<IGameplayPort>();
        deps_.hook_facet = facets.hook;
        deps_.rtti_facet = facets.rtti;
    }

protected:
    [[nodiscard]] const AnomalyDeps& deps() const noexcept { return deps_; }

private:
    AnomalyDeps deps_{};
};

} // namespace ark::runtime
