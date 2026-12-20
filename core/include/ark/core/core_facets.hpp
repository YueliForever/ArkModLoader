#pragma once

#include <cstddef>
#include <string_view>

#include "ark/core/activation.hpp"
#include "ark_api.h"

namespace ark::core {

class ModBus;
class NativeHookRegistry;
class RttiResolver;
class VirtualFileSystem;

/**
 * Narrow, capability-scoped core facets injected selectively into runtime modules
 * according to each module's `module.yaml` `core_facets` declaration.
 *
 * Modules never receive `ArkLoader*`; attempting to access an undeclared facet fails
 * at compile time via generated per-module `<Module>Deps` structs.
 */
class IHookFacet {
public:
    virtual ~IHookFacet() = default;
    [[nodiscard]] virtual NativeHookRegistry& hook_registry() noexcept = 0;
};

class IRttiFacet {
public:
    virtual ~IRttiFacet() = default;
    [[nodiscard]] virtual const RttiResolver& rtti_resolver() const noexcept = 0;
    [[nodiscard]] virtual size_t total_rtti_classes() const noexcept = 0;
};

class IVfsFacet {
public:
    virtual ~IVfsFacet() = default;
    [[nodiscard]] virtual VirtualFileSystem& vfs() noexcept = 0;
    [[nodiscard]] virtual const VirtualFileSystem& vfs() const noexcept = 0;
};

class IModBusFacet {
public:
    virtual ~IModBusFacet() = default;
    [[nodiscard]] virtual ModBus& mod_bus() noexcept = 0;
    [[nodiscard]] virtual const ModBus& mod_bus() const noexcept = 0;
    [[nodiscard]] virtual OwnerToken authenticate_context(const ArkModContext* ctx) const noexcept {
        (void)ctx;
        return {};
    }
};

class ICodePatchFacet {
public:
    virtual ~ICodePatchFacet() = default;
    [[nodiscard]] virtual bool has_binding_code_patch(const ArkModContext* ctx,
                                                      std::string_view patch_key) const = 0;
    virtual bool apply_binding_code_patch(const ArkModContext* ctx, std::string_view patch_key) = 0;
    virtual bool restore_binding_code_patch(const ArkModContext* ctx, std::string_view patch_key) = 0;
};

class INetworkModeFacet {
public:
    virtual ~INetworkModeFacet() = default;
    [[nodiscard]] virtual ArkNetworkMode network_mode() const noexcept = 0;
    virtual void set_network_mode(ArkNetworkMode mode) noexcept = 0;
};

/**
 * Composition-root-only bundle passed into `ModuleRegistry::bind_core_facets()`.
 * Never exposed on `RuntimeContext`; generated `<Module>ModuleBase::bind_dependencies()`
 * extracts strictly the subset declared in that module's `module.yaml`.
 */
struct CoreFacetBundle {
    IHookFacet* hook = nullptr;
    const IRttiFacet* rtti = nullptr;
    IVfsFacet* vfs = nullptr;
    IModBusFacet* mod_bus = nullptr;
    ICodePatchFacet* code_patch = nullptr;
    INetworkModeFacet* network_mode = nullptr;
};

} // namespace ark::core
