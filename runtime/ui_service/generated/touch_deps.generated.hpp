// =============================================================================
// AUTO-GENERATED FROM runtime/ui_service/touch/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"
#include "platform_bridge/platform_input_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

struct TouchDeps {
    IUiBridgePort* ui_bridge = nullptr;
    IPlatformInputPort* platform_input = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    const core::IRttiFacet* rtti_facet = nullptr;
};

class TouchModuleBase : public ManifestRuntimeModule {
public:
    TouchModuleBase() : ManifestRuntimeModule(manifests::kTouch) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.ui_bridge = &services.require<IUiBridgePort>();
        deps_.platform_input = services.get<IPlatformInputPort>();
        deps_.hook_facet = facets.hook;
        deps_.rtti_facet = facets.rtti;
    }

protected:
    [[nodiscard]] const TouchDeps& deps() const noexcept { return deps_; }

private:
    TouchDeps deps_{};
};

} // namespace ark::runtime
