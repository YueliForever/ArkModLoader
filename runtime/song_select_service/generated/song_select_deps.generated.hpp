// =============================================================================
// AUTO-GENERATED FROM runtime/song_select_service/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "chart_service/catalog_port.hpp"
#include "chart_service/live_catalog_port.hpp"
#include "chart_service/parser_extension_port.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "history_service/history_port.hpp"
#include "hook_service/hook_arbitration_port.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

struct SongSelectDeps {
    ICatalogPort* catalog = nullptr;
    IGameplayPort* gameplay = nullptr;
    IHistoryPort* history = nullptr;
    IHookArbitrationPort* hook_arbitration = nullptr;
    ILiveCatalogPort* live_catalog = nullptr;
    IParserExtensionPort* parser_extension = nullptr;
    ISandboxIsolationPort* sandbox_isolation = nullptr;
    ISceneLifecyclePort* scene_lifecycle = nullptr;
    IUiBridgePort* ui_bridge = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    const core::IRttiFacet* rtti_facet = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
};

class SongSelectModuleBase : public ManifestRuntimeModule {
public:
    SongSelectModuleBase() : ManifestRuntimeModule(manifests::kSongSelect) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.catalog = &services.require<ICatalogPort>();
        deps_.gameplay = services.get<IGameplayPort>();
        deps_.history = services.get<IHistoryPort>();
        deps_.hook_arbitration = services.get<IHookArbitrationPort>();
        deps_.live_catalog = services.get<ILiveCatalogPort>();
        deps_.parser_extension = services.get<IParserExtensionPort>();
        deps_.sandbox_isolation = services.get<ISandboxIsolationPort>();
        deps_.scene_lifecycle = services.get<ISceneLifecyclePort>();
        deps_.ui_bridge = services.get<IUiBridgePort>();
        deps_.hook_facet = facets.hook;
        deps_.rtti_facet = facets.rtti;
        deps_.mod_bus_facet = facets.mod_bus;
    }

protected:
    [[nodiscard]] const SongSelectDeps& deps() const noexcept { return deps_; }

private:
    SongSelectDeps deps_{};
};

} // namespace ark::runtime
