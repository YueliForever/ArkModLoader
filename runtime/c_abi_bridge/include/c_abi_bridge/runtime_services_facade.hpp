#pragma once

#include <shared_mutex>

#include "ark/core/core_facets.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "host/runtime_services_port.hpp"

namespace ark::runtime {

/**
 * Zero-Domain-Dependency `ark:runtime_services` Compatibility Facade.
 *
 * Owns the single RAII `ServiceInstanceSlot<RuntimeServicesFacade>::Guard` boundary for the
 * frozen context-free `ArkRuntimeServicesAPI` C-ABI table, forwarding each domain slice through
 * explicit per-instance `void* ctx` pointers registered via `IRuntimeServicesRegistryPort`.
 */
class RuntimeServicesFacade final : public IRuntimeServicesRegistryPort {
public:
    explicit RuntimeServicesFacade(core::ICodePatchFacet* code_patch = nullptr) noexcept;
    ~RuntimeServicesFacade() override;

    RuntimeServicesFacade(const RuntimeServicesFacade&) = delete;
    RuntimeServicesFacade& operator=(const RuntimeServicesFacade&) = delete;

    bool export_to_mod_bus(core::ModBus& bus);
    void unexport();
    void withdraw(void* owner) noexcept override;

    void register_storage_ops(const RuntimeServicesStorageOps& ops) noexcept override;
    void register_settings_ops(const RuntimeServicesSettingsOps& ops) noexcept override;
    void register_registry_ops(const RuntimeServicesRegistryOps& ops) noexcept override;
    void register_hooks_ops(const RuntimeServicesHooksOps& ops) noexcept override;
    void register_catalog_ops(const RuntimeServicesCatalogOps& ops) noexcept override;
    void register_audio_ops(const RuntimeServicesAudioOps& ops) noexcept override;
    void register_vfs_ops(const RuntimeServicesVfsOps& ops) noexcept override;
    void register_lifecycle_ops(const RuntimeServicesLifecycleOps& ops) noexcept override;
    void register_manager_ops(const RuntimeServicesManagerOps& ops) noexcept override;
    void register_settings_ui_ops(const RuntimeServicesSettingsUiOps& ops) noexcept override;
    void register_diagnostics_ops(const RuntimeServicesDiagnosticsOps& ops) noexcept override;
    void register_isolation_ops(const RuntimeServicesIsolationOps& ops) noexcept override;

    [[nodiscard]] const ArkRuntimeServicesAPI& api() const noexcept { return services_api_; }
    [[nodiscard]] core::ICodePatchFacet* code_patch() const noexcept { return code_patch_; }
    [[nodiscard]] RuntimeServicesStorageOps storage_ops() const noexcept {
        std::shared_lock lock(ops_mutex_);
        return storage_ops_;
    }
    [[nodiscard]] RuntimeServicesSettingsOps settings_ops() const noexcept {
        std::shared_lock lock(ops_mutex_);
        return settings_ops_;
    }
    [[nodiscard]] RuntimeServicesRegistryOps registry_ops() const noexcept {
        std::shared_lock lock(ops_mutex_);
        return registry_ops_;
    }
    [[nodiscard]] RuntimeServicesHooksOps hooks_ops() const noexcept {
        std::shared_lock lock(ops_mutex_);
        return hooks_ops_;
    }
    [[nodiscard]] RuntimeServicesCatalogOps catalog_ops() const noexcept {
        std::shared_lock lock(ops_mutex_);
        return catalog_ops_;
    }
    [[nodiscard]] RuntimeServicesAudioOps audio_ops() const noexcept {
        std::shared_lock lock(ops_mutex_);
        return audio_ops_;
    }
    [[nodiscard]] RuntimeServicesVfsOps vfs_ops() const noexcept {
        std::shared_lock lock(ops_mutex_);
        return vfs_ops_;
    }
    [[nodiscard]] RuntimeServicesLifecycleOps lifecycle_ops() const noexcept {
        std::shared_lock lock(ops_mutex_);
        return lifecycle_ops_;
    }
    [[nodiscard]] RuntimeServicesManagerOps manager_ops() const noexcept {
        std::shared_lock lock(ops_mutex_);
        return manager_ops_;
    }
    [[nodiscard]] RuntimeServicesSettingsUiOps settings_ui_ops() const noexcept {
        std::shared_lock lock(ops_mutex_);
        return settings_ui_ops_;
    }
    [[nodiscard]] RuntimeServicesDiagnosticsOps diagnostics_ops() const noexcept {
        std::shared_lock lock(ops_mutex_);
        return diagnostics_ops_;
    }
    [[nodiscard]] RuntimeServicesIsolationOps isolation_ops() const noexcept {
        std::shared_lock lock(ops_mutex_);
        return isolation_ops_;
    }

private:
    void reset_to_defaults() noexcept;

    core::ICodePatchFacet* code_patch_ = nullptr;
    core::ModBus* bus_ = nullptr;
    bool exported_ = false;
    mutable std::shared_mutex ops_mutex_;
    RuntimeServicesStorageOps storage_ops_{};
    RuntimeServicesSettingsOps settings_ops_{};
    RuntimeServicesRegistryOps registry_ops_{};
    RuntimeServicesHooksOps hooks_ops_{};
    RuntimeServicesCatalogOps catalog_ops_{};
    RuntimeServicesAudioOps audio_ops_{};
    RuntimeServicesVfsOps vfs_ops_{};
    RuntimeServicesLifecycleOps lifecycle_ops_{};
    RuntimeServicesManagerOps manager_ops_{};
    RuntimeServicesSettingsUiOps settings_ui_ops_{};
    RuntimeServicesDiagnosticsOps diagnostics_ops_{};
    RuntimeServicesIsolationOps isolation_ops_{};
    ArkRuntimeServicesAPI services_api_{};
    core::ServiceInstanceSlot<RuntimeServicesFacade>::Guard active_guard_;
};

} // namespace ark::runtime
