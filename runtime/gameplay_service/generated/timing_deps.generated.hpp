// =============================================================================
// AUTO-GENERATED FROM runtime/gameplay_service/timing/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "audio_service/audio_port.hpp"
#include "chart_pipeline/chart_pipeline_port.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"
#include "note_pipeline/note_pipeline_port.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

struct TimingDeps {
    ISandboxIsolationPort* sandbox_isolation = nullptr;
    IAudioPort* audio = nullptr;
    IChartPipelinePort* chart_pipeline = nullptr;
    INotePipelinePort* note_pipeline = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
};

class TimingModuleBase : public ManifestRuntimeModule {
public:
    TimingModuleBase() : ManifestRuntimeModule(manifests::kTiming) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.sandbox_isolation = &services.require<ISandboxIsolationPort>();
        deps_.audio = services.get<IAudioPort>();
        deps_.chart_pipeline = services.get<IChartPipelinePort>();
        deps_.note_pipeline = services.get<INotePipelinePort>();
        deps_.hook_facet = facets.hook;
        deps_.mod_bus_facet = facets.mod_bus;
    }

protected:
    [[nodiscard]] const TimingDeps& deps() const noexcept { return deps_; }

private:
    TimingDeps deps_{};
};

} // namespace ark::runtime
