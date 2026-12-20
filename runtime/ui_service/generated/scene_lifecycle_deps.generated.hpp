// =============================================================================
// AUTO-GENERATED FROM runtime/ui_service/scene_lifecycle/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/runtime_module.hpp"
#include "host/runtime_services_port.hpp"
#include "host/service_locator.hpp"
#include "ui_service/tween_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

struct SceneLifecycleDeps {
    ITweenPort* tween = nullptr;
    IUiBridgePort* ui_bridge = nullptr;
    IRuntimeServicesRegistryPort* runtime_services_registry = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    const core::IRttiFacet* rtti_facet = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
};

class SceneLifecycleModuleBase : public ManifestRuntimeModule {
public:
    SceneLifecycleModuleBase() : ManifestRuntimeModule(manifests::kSceneLifecycle) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.tween = &services.require<ITweenPort>();
        deps_.ui_bridge = &services.require<IUiBridgePort>();
        deps_.runtime_services_registry = services.get<IRuntimeServicesRegistryPort>();
        deps_.hook_facet = facets.hook;
        deps_.rtti_facet = facets.rtti;
        deps_.mod_bus_facet = facets.mod_bus;
    }

protected:
    [[nodiscard]] const SceneLifecycleDeps& deps() const noexcept { return deps_; }

private:
    SceneLifecycleDeps deps_{};
};

} // namespace ark::runtime
