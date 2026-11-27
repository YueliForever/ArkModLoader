#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "registry_service/registry_port.hpp"

namespace ark::runtime {

using HookHandle = uint64_t;
inline constexpr HookHandle kInvalidHookHandle = 0;

inline constexpr uint32_t kHookModeObserve = 1u << 0;
inline constexpr uint32_t kHookModeModify  = 1u << 1;
inline constexpr uint32_t kHookModeReplace = 1u << 2;

enum class HookConflictPolicy : uint8_t {
    Reject = 0,
    Priority = 1
};

struct HookPayload {
    std::string_view type_tag;
    void* data = nullptr;
};

struct HookPointDescriptor {
    std::string id;
    std::string description;
    std::string default_provider;
    uint32_t allowed_modes = kHookModeObserve | kHookModeModify | kHookModeReplace;
    AccessTier access_tier = AccessTier::Standard;
    std::string required_capability;
};

struct ActiveClaimInfo {
    HookHandle handle = kInvalidHookHandle;
    std::string point_id;
    std::string owner_mod_id;
    int32_t priority = 0;
    std::string reason;
};

struct HookPointStatus {
    HookPointDescriptor descriptor;
    size_t observer_count = 0;
    size_t modifier_count = 0;
    std::optional<ActiveClaimInfo> active_claim;
};

struct ClaimOptions {
    int32_t priority = 0;
    HookConflictPolicy conflict_policy = HookConflictPolicy::Reject;
    std::string reason;
};

struct ClaimResult {
    bool ok = false;
    HookHandle handle = kInvalidHookHandle;
    std::string active_owner;
    std::string superseded_owner;
    std::string reason;
};

using HookObserverFn = std::function<void(const HookPayload&)>;
using HookModifierFn = std::function<void(HookPayload&)>;
using HookReplaceFn = std::function<bool(HookPayload&)>;
using HookReleaseFn = std::function<void(std::string_view reason)>;
using HookDefaultFallbackFn = std::function<void()>;

/**
 * Narrow Pure-Virtual Service Port for Extension & Takeover Hook Arbitration (`registry`).
 */
class IHookArbitrationPort {
public:
    static constexpr std::string_view kPortName = "IHookArbitrationPort";

    virtual ~IHookArbitrationPort() = default;

    virtual bool register_point(HookPointDescriptor desc, HookDefaultFallbackFn default_fallback = nullptr) = 0;
    virtual bool set_default_fallback(std::string_view point_id, HookDefaultFallbackFn default_fallback) = 0;

    virtual HookHandle add_observer(std::string_view point_id,
                                    std::string owner_mod_id,
                                    int32_t priority,
                                    HookObserverFn fn,
                                    std::string* out_error = nullptr) = 0;

    virtual HookHandle add_modifier(std::string_view point_id,
                                    std::string owner_mod_id,
                                    int32_t priority,
                                    HookModifierFn fn,
                                    std::string* out_error = nullptr) = 0;

    virtual ClaimResult claim_replace(std::string_view point_id,
                                      std::string owner_mod_id,
                                      ClaimOptions opts,
                                      HookReplaceFn fn,
                                      HookReleaseFn on_release = nullptr) = 0;

    virtual bool release(HookHandle handle, std::string_view requester_mod_id = {}) = 0;
    virtual size_t unregister_mod(std::string_view mod_id) = 0;

    virtual size_t dispatch_observers(std::string_view point_id, const HookPayload& payload) const = 0;
    virtual size_t run_modifiers(std::string_view point_id, HookPayload& payload) const = 0;
    virtual bool invoke_replacement(std::string_view point_id, HookPayload& payload) const = 0;
    [[nodiscard]] virtual bool has_active_claim(std::string_view point_id) const = 0;

    [[nodiscard]] virtual std::optional<ActiveClaimInfo> active_claim(std::string_view point_id) const = 0;
    [[nodiscard]] virtual std::optional<HookPointStatus> describe_point(std::string_view point_id) const = 0;
    [[nodiscard]] virtual std::vector<HookPointStatus> list_points() const = 0;
};

} // namespace ark::runtime
