// =============================================================================
// AUTO-GENERATED FROM runtime/lifecycle/lifecycle_hooks/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"

namespace ark::runtime {

struct LifecycleHooksDeps {
    core::IHookFacet* hook_facet = nullptr;
    const core::IRttiFacet* rtti_facet = nullptr;
};

class LifecycleHooksModuleBase : public ManifestRuntimeModule {
public:
    LifecycleHooksModuleBase() : ManifestRuntimeModule(manifests::kLifecycleHooks) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.hook_facet = facets.hook;
        deps_.rtti_facet = facets.rtti;
    }

protected:
    [[nodiscard]] const LifecycleHooksDeps& deps() const noexcept { return deps_; }

private:
    LifecycleHooksDeps deps_{};
};

} // namespace ark::runtime
