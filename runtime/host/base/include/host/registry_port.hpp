#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark_api.h"
#include "host/capability_graph.hpp"

namespace ark::runtime {

inline constexpr std::string_view kBuiltinRegistryNamespace = "ark";

enum class AccessTier : uint8_t {
    Standard = 0,        /* Read-only / visual presentation / non-score-affecting */
    OfflineNotSaved = 1, /* Gameplay / chart / timeline mutations (forces ARK_SANDBOX_OFFLINE + NOT SAVED) */
    CapabilityGated = 2  /* Requires explicit ARK_CAP_* manifest capability (e.g. local_ipc, net_route) */
};

[[nodiscard]] std::string_view access_tier_name(AccessTier tier) noexcept;
[[nodiscard]] std::optional<AccessTier> parse_access_tier(std::string_view name) noexcept;

struct TypeDescriptor {
    std::string kind;                /* Registry domain: "scene", "note_type", "hook_point", "service", ... */
    std::string id;                  /* Stable qualified ID: "<mod_id>:<local_name>" or "ark:<local_name>" */
    std::string owner_mod_id;        /* Owning mod ID ("ark" for built-ins) */
    std::string base_id;             /* Optional base descriptor ID within the same kind */
    std::string version = "1.0.0";
    std::string description;
    AccessTier access_tier = AccessTier::Standard;
    std::string required_capability; /* Optional capability tag when CapabilityGated */
    bool builtin = false;
    std::unordered_map<std::string, std::string> attributes;
};

struct HostProfile {
    std::string platform = "unknown"; /* "android-arm64", "ios-arm64", "host-win64", ... */
    std::string build_id;
    std::string loader_version;
    uint32_t api_version = ARK_API_VERSION_PACKED;
    bool native_bridge = false;
    bool inline_hooks_available = true;
    bool safe_mode = false;
    ArkSandboxMode sandbox_mode = ARK_SANDBOX_STANDARD;
    ArkNetworkMode network_mode = ARK_NET_MODE_OFFICIAL;
    std::string community_server_id;
    std::string binding_profile_id;
    std::string binding_profile_source;
    bool binding_enforcement_active = false;
    double binding_coverage_ratio = 1.0;
    size_t total_required_bindings = 0;
    size_t satisfied_required_bindings = 0;
    std::vector<std::string> supported_capabilities;
    std::vector<std::string> degraded_capabilities;
    std::vector<std::string> degraded_modules;
    std::vector<ModuleCapabilityStatus> module_capabilities;
    std::vector<CapabilityStatus> capability_statuses;
};

/**
 * Narrow Pure-Virtual Service Port for Typed Descriptor Registry & HostProfile (`registry`).
 * Hosted in `ark_host_base` so infrastructure layers (e.g. `mod_discovery`) and composition roots
 * can depend on the contract without inverting the infra -> kernel layering invariant.
 */
class IRegistryPort {
public:
    static constexpr std::string_view kPortName = "IRegistryPort";

    virtual ~IRegistryPort() = default;

    virtual void add_host_capabilities(const std::vector<std::string>& capabilities) = 0;
    virtual void bind_capability_snapshot(std::shared_ptr<const CapabilitySnapshot> snapshot,
                                          std::function<void()> on_registration_changed) = 0;
    [[nodiscard]] virtual std::vector<std::string> registered_host_capabilities() const = 0;
    virtual void set_network_mode(ArkNetworkMode mode, std::string_view community_server_id = {}) = 0;
    [[nodiscard]] virtual HostProfile host_profile() const = 0;
    [[nodiscard]] virtual bool has_host_capability(std::string_view capability) const = 0;
    [[nodiscard]] virtual bool is_host_module_active(std::string_view module_id) const = 0;

    virtual std::optional<std::string> register_descriptor(std::string_view owner_mod_id,
                                                           std::string_view kind,
                                                           std::string_view local_name,
                                                           TypeDescriptor spec,
                                                           std::string* out_error = nullptr) = 0;
    virtual bool register_or_update_internal(TypeDescriptor descriptor,
                                             std::string* out_error = nullptr) = 0;
    virtual bool unregister_descriptor(std::string_view kind,
                                       std::string_view qualified_id,
                                       std::string_view requester_mod_id = {}) = 0;
    virtual size_t unregister_mod(std::string_view mod_id) = 0;

    [[nodiscard]] virtual bool has(std::string_view kind, std::string_view qualified_id) const = 0;
    [[nodiscard]] virtual std::optional<TypeDescriptor> get(std::string_view kind,
                                                            std::string_view qualified_id) const = 0;
    [[nodiscard]] virtual std::vector<TypeDescriptor> list(std::string_view kind = {}) const = 0;
    [[nodiscard]] virtual std::vector<std::string> list_kinds() const = 0;
};

[[nodiscard]] bool is_valid_registry_local_name(std::string_view local_name) noexcept;
[[nodiscard]] std::optional<std::string> qualify_registry_id(std::string_view owner_mod_id,
                                                             std::string_view name_or_qualified,
                                                             bool allow_builtin_ns,
                                                             std::string* out_error = nullptr);

} // namespace ark::runtime
