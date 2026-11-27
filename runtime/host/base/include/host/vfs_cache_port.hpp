#pragma once

#include <string_view>

namespace ark::runtime {

/**
 * Narrow Pure-Virtual Port for Flushing Host Engine VFS Caches.
 *
 * Published by the VFS runtime module on `ServiceLocator` and consumed by
 * `RuntimeHost` / `HotReloadManager`.
 */
class IVfsCachePort {
public:
    static constexpr std::string_view kPortName = "IVfsCachePort";

    virtual ~IVfsCachePort() = default;
    virtual void purge_cache() = 0;
};

} // namespace ark::runtime
