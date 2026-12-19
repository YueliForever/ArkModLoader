#pragma once

#include "ark/core/activation.hpp"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark_api.h"
#include "host/registry_port.hpp"

namespace ark::runtime {

/**
 * Central Typed Descriptor Registry & Host Capability Introspection Service (`ark.registry`).
 *
 * Enforces the SDK object architecture identity contract:
 *  - Every registration is qualified by `(kind, <mod_id>:<local_name>)`.
 *  - The `ark:` namespace is reserved strictly for built-in descriptors.
 *  - Base descriptor inheritance is validated within the same registry kind.
 *  - Mod teardown (`unregister_mod`) automatically removes all non-builtin descriptors
 *    owned by the unloading mod for zero-restart hot reload.
 */
class RegistryService : public IRegistryPort {
    core::ResourceDomain ownership_;
    bool track_owner(std::string_view owner) {
        return ownership_.track(owner, [this](std::string_view id) { unregister_mod(id); }, 150);
    }

public:
    static constexpr std::string_view kBuiltinNamespace = kBuiltinRegistryNamespace;

    explicit RegistryService(core::ILogger* logger = nullptr);
    ~RegistryService() override = default;

    /* Host capability profile (populated by platform bootstrap / updated on sandbox transitions) */
    void set_host_profile(HostProfile profile);
    void bind_capability_snapshot(std::shared_ptr<CapabilitySnapshot> snapshot) override;
    bool add_extension_capabilities(const std::vector<std::string>& capabilities);
    [[nodiscard]] std::shared_ptr<const CapabilityGraph> capability_view() const;
    void set_sandbox_mode(ArkSandboxMode mode);
    void set_network_mode(ArkNetworkMode mode, std::string_view community_server_id = {}) override;
    void set_safe_mode(bool safe_mode);
    [[nodiscard]] HostProfile host_profile() const override;
    [[nodiscard]] bool has_host_capability(std::string_view capability) const override;
    [[nodiscard]] bool is_host_module_active(std::string_view module_id) const override;

    /* Strict user-mod registration: qualifies `local_name` under `owner_mod_id`, rejects `ark:` spoofing & duplicates */
    std::optional<std::string> register_descriptor(std::string_view owner_mod_id,
                                                   std::string_view kind,
                                                   std::string_view local_name,
                                                   TypeDescriptor spec,
                                                   std::string* out_error = nullptr) override;

    /* Internal runtime mirror upsert (for built-ins or sibling services like NotePipeline / HookArbitration) */
    bool register_or_update_internal(TypeDescriptor descriptor, std::string* out_error = nullptr) override;

    bool unregister_descriptor(std::string_view kind,
                               std::string_view qualified_id,
                               std::string_view requester_mod_id = {}) override;

    /* Removes all non-builtin descriptors belonging to `mod_id` */
    size_t unregister_mod(std::string_view mod_id) override;

    [[nodiscard]] bool has(std::string_view kind, std::string_view qualified_id) const override;
    [[nodiscard]] std::optional<TypeDescriptor> get(std::string_view kind,
                                                    std::string_view qualified_id) const override;
    [[nodiscard]] std::vector<TypeDescriptor> list(std::string_view kind = {}) const override;
    [[nodiscard]] std::vector<std::string> list_kinds() const override;

    /* Validation helpers exposed for sibling services */
    [[nodiscard]] static bool is_valid_kind(std::string_view kind) noexcept;
    [[nodiscard]] static bool is_valid_local_name(std::string_view local_name) noexcept;
    [[nodiscard]] static std::optional<std::string> qualify_id(std::string_view owner_mod_id,
                                                               std::string_view name_or_qualified,
                                                               bool allow_builtin_ns,
                                                               std::string* out_error = nullptr);

private:
    void seed_builtin_descriptors_locked();

    core::ILogger* logger_ = nullptr;
    mutable std::mutex mutex_;
    HostProfile host_profile_{};
    std::shared_ptr<CapabilitySnapshot> capability_snapshot_;
    /* kind -> (qualified_id -> TypeDescriptor) */
    std::unordered_map<std::string, std::unordered_map<std::string, TypeDescriptor>> registries_;
};

} // namespace ark::runtime
