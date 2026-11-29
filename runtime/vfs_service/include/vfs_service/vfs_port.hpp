#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "host/platform_adapters.hpp"

namespace ark::runtime {

/**
 * Narrow Pure-Virtual Service Port for VFS Asset Resolution & Cache Flushing (`vfs`).
 */
class IVfsPort {
public:
    static constexpr std::string_view kPortName = "IVfsPort";

    using PreResolveCallback = std::function<void(const void* file_utils_self, std::string_view canonical_path)>;

    virtual ~IVfsPort() = default;

    virtual void set_pre_resolve_callback(PreResolveCallback cb) = 0;
    [[nodiscard]] virtual std::optional<std::string> read_original_string(
        const void* file_utils_self,
        std::string_view asset_path) const = 0;
    [[nodiscard]] virtual std::optional<std::string> read_effective_string(std::string_view asset_path) const = 0;
    [[nodiscard]] virtual std::optional<std::string> resolve_host_path(std::string_view asset_path) const = 0;
    virtual bool purge_game_path_cache() = 0;
};

} // namespace ark::runtime
