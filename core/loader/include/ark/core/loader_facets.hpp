#pragma once

#include "ark/core/core_facets.hpp"
#include "ark/core/loader.hpp"

namespace ark::core {

/**
 * Adapts an `ArkLoader` instance into the six narrow core facet interfaces consumed by
 * composition roots (`RuntimeHost` -> `ModuleRegistry::bind_core_facets()`).
 */
class LoaderCoreFacets final : public IHookFacet,
                               public IRttiFacet,
                               public IVfsFacet,
                               public IModBusFacet,
                               public ICodePatchFacet,
                               public INetworkModeFacet {
public:
    explicit LoaderCoreFacets(ArkLoader& loader) noexcept : loader_(loader) {}

    [[nodiscard]] NativeHookRegistry& hook_registry() noexcept override {
        return loader_.hook_registry();
    }

    [[nodiscard]] const RttiResolver& rtti_resolver() const noexcept override {
        return loader_.resolver();
    }

    [[nodiscard]] size_t total_rtti_classes() const noexcept override {
        return loader_.diagnostics().total_rtti_classes;
    }

    [[nodiscard]] VirtualFileSystem& vfs() noexcept override {
        return loader_.vfs();
    }

    [[nodiscard]] const VirtualFileSystem& vfs() const noexcept override {
        return loader_.vfs();
    }

    [[nodiscard]] ModBus& mod_bus() noexcept override {
        return loader_.mod_bus();
    }

    [[nodiscard]] const ModBus& mod_bus() const noexcept override {
        return loader_.mod_bus();
    }

    [[nodiscard]] OwnerToken authenticate_context(const ArkModContext* ctx) const noexcept override {
        if (!ctx) return {};
        const auto rec = loader_.contexts().resolve(ctx);
        if (!rec || !rec->owner || !rec->owner->active()) return {};
        return rec->owner;
    }

    [[nodiscard]] bool has_binding_code_patch(const ArkModContext* ctx,
                                              std::string_view patch_key) const override {
        return loader_.has_binding_code_patch(ctx, patch_key);
    }

    bool apply_binding_code_patch(const ArkModContext* ctx, std::string_view patch_key) override {
        return loader_.apply_binding_code_patch(ctx, patch_key);
    }

    bool restore_binding_code_patch(const ArkModContext* ctx, std::string_view patch_key) override {
        return loader_.restore_binding_code_patch(ctx, patch_key);
    }

    [[nodiscard]] ArkNetworkMode network_mode() const noexcept override {
        return loader_.network_mode();
    }

    void set_network_mode(ArkNetworkMode mode) noexcept override {
        loader_.set_network_mode(mode);
    }

    [[nodiscard]] CoreFacetBundle bundle() noexcept {
        return CoreFacetBundle{
            static_cast<IHookFacet*>(this),
            static_cast<const IRttiFacet*>(this),
            static_cast<IVfsFacet*>(this),
            static_cast<IModBusFacet*>(this),
            static_cast<ICodePatchFacet*>(this),
            static_cast<INetworkModeFacet*>(this),
        };
    }

private:
    ArkLoader& loader_;
};

} // namespace ark::core
