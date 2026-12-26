// =============================================================================
// AUTO-GENERATED FROM runtime/graphics_service/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "audio_service/audio_port.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"
#include "note_pipeline/note_pipeline_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "vfs_service/vfs_port.hpp"

namespace ark::runtime {

struct GfxDeps {
    IAudioPort* audio = nullptr;
    IGameplayPort* gameplay = nullptr;
    INotePipelinePort* note_pipeline = nullptr;
    ISandboxIsolationPort* sandbox_isolation = nullptr;
    IUiBridgePort* ui_bridge = nullptr;
    IVfsPort* vfs = nullptr;
    const core::IRttiFacet* rtti_facet = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
};

class GfxModuleBase : public ManifestRuntimeModule {
public:
    GfxModuleBase() : ManifestRuntimeModule(manifests::kGfx) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.audio = services.get<IAudioPort>();
        deps_.gameplay = services.get<IGameplayPort>();
        deps_.note_pipeline = services.get<INotePipelinePort>();
        deps_.sandbox_isolation = services.get<ISandboxIsolationPort>();
        deps_.ui_bridge = services.get<IUiBridgePort>();
        deps_.vfs = services.get<IVfsPort>();
        deps_.rtti_facet = facets.rtti;
        deps_.mod_bus_facet = facets.mod_bus;
    }

protected:
    [[nodiscard]] const GfxDeps& deps() const noexcept { return deps_; }

private:
    GfxDeps deps_{};
};

} // namespace ark::runtime
