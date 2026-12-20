#pragma once

#include <cstdint>
#include <functional>
#include <string_view>

namespace ark::runtime {

/**
 * Narrow pure-virtual port for revisioned asset store pin protection,
 * cold-start staging cleanup, and deferred reclamation (`platform_bridge`).
 */
class IPlatformAssetStorePort {
public:
    static constexpr std::string_view kPortName = "IPlatformAssetStorePort";

    virtual ~IPlatformAssetStorePort() = default;

    using PathPinGuardFn = std::function<bool(std::string_view)>;

    virtual void set_path_pin_guard(PathPinGuardFn guard) = 0;
    virtual uint32_t sweep_uncommitted_staging() = 0;
    virtual uint32_t reclaim_deferred_deletes() = 0;
    [[nodiscard]] virtual uint32_t pending_deferred_delete_count() const = 0;
};

} // namespace ark::runtime
