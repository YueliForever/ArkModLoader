// =============================================================================
// AUTO-GENERATED FROM runtime/note_pipeline/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

struct NotePipelineDeps {
    ISandboxIsolationPort* sandbox_isolation = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    const core::IRttiFacet* rtti_facet = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
};

class NotePipelineModuleBase : public ManifestRuntimeModule {
public:
    NotePipelineModuleBase() : ManifestRuntimeModule(manifests::kNotePipeline) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.sandbox_isolation = &services.require<ISandboxIsolationPort>();
        deps_.hook_facet = facets.hook;
        deps_.rtti_facet = facets.rtti;
        deps_.mod_bus_facet = facets.mod_bus;
    }

protected:
    [[nodiscard]] const NotePipelineDeps& deps() const noexcept { return deps_; }

private:
    NotePipelineDeps deps_{};
};

} // namespace ark::runtime
