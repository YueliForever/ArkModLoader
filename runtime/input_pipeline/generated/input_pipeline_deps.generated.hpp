// =============================================================================
// AUTO-GENERATED FROM runtime/input_pipeline/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "chart_pipeline/chart_pipeline_port.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/touch_port.hpp"

namespace ark::runtime {

struct InputPipelineDeps {
    ISandboxIsolationPort* sandbox_isolation = nullptr;
    IChartPipelinePort* chart_pipeline = nullptr;
    IGameplayPort* gameplay = nullptr;
    ITouchRouterPort* touch_router = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
};

class InputPipelineModuleBase : public ManifestRuntimeModule {
public:
    InputPipelineModuleBase() : ManifestRuntimeModule(manifests::kInputPipeline) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.sandbox_isolation = &services.require<ISandboxIsolationPort>();
        deps_.chart_pipeline = services.get<IChartPipelinePort>();
        deps_.gameplay = services.get<IGameplayPort>();
        deps_.touch_router = services.get<ITouchRouterPort>();
        deps_.hook_facet = facets.hook;
        deps_.mod_bus_facet = facets.mod_bus;
    }

protected:
    [[nodiscard]] const InputPipelineDeps& deps() const noexcept { return deps_; }

private:
    InputPipelineDeps deps_{};
};

} // namespace ark::runtime
