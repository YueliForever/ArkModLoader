// =============================================================================
// AUTO-GENERATED FROM runtime/gameplay_service/gameplay/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "audio_service/audio_port.hpp"
#include "chart_pipeline/chart_pipeline_port.hpp"
#include "chart_service/live_catalog_port.hpp"
#include "gameplay_service/telemetry_port.hpp"
#include "gameplay_service/timing_port.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"
#include "note_pipeline/note_pipeline_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/touch_port.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "vfs_service/vfs_port.hpp"

namespace ark::runtime {

struct GameplayDeps {
    ISandboxIsolationPort* sandbox_isolation = nullptr;
    ISceneDelegateRegistryPort* scene_delegate_registry = nullptr;
    IUiBridgePort* ui_bridge = nullptr;
    IAudioPort* audio = nullptr;
    IChartPipelinePort* chart_pipeline = nullptr;
    IGameplayTimingPort* gameplay_timing = nullptr;
    ILiveCatalogPort* live_catalog = nullptr;
    INotePipelinePort* note_pipeline = nullptr;
    ISceneLifecyclePort* scene_lifecycle = nullptr;
    ITelemetryPort* telemetry = nullptr;
    ITouchRouterPort* touch_router = nullptr;
    IVfsPort* vfs = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    const core::IRttiFacet* rtti_facet = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
};

class GameplayModuleBase : public ManifestRuntimeModule {
public:
    GameplayModuleBase() : ManifestRuntimeModule(manifests::kGameplay) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.sandbox_isolation = &services.require<ISandboxIsolationPort>();
        deps_.scene_delegate_registry = &services.require<ISceneDelegateRegistryPort>();
        deps_.ui_bridge = &services.require<IUiBridgePort>();
        deps_.audio = services.get<IAudioPort>();
        deps_.chart_pipeline = services.get<IChartPipelinePort>();
        deps_.gameplay_timing = services.get<IGameplayTimingPort>();
        deps_.live_catalog = services.get<ILiveCatalogPort>();
        deps_.note_pipeline = services.get<INotePipelinePort>();
        deps_.scene_lifecycle = services.get<ISceneLifecyclePort>();
        deps_.telemetry = services.get<ITelemetryPort>();
        deps_.touch_router = services.get<ITouchRouterPort>();
        deps_.vfs = services.get<IVfsPort>();
        deps_.hook_facet = facets.hook;
        deps_.rtti_facet = facets.rtti;
        deps_.mod_bus_facet = facets.mod_bus;
    }

protected:
    [[nodiscard]] const GameplayDeps& deps() const noexcept { return deps_; }

private:
    GameplayDeps deps_{};
};

} // namespace ark::runtime
