#pragma once

#include <any>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace ark::runtime {

using GlProcLoaderFn = std::function<void*(const char*)>;

/**
 * Domain-Free Typed Platform Adapter Registry.
 *
 * Allows platform bootstraps (Android JNI, future iOS, host tests) to pass optional
 * platform-specific binding callbacks into `RuntimeHostConfig` / `RuntimeContext`
 * without leaking concrete domain service types (`FmodAudioService`, `PlatformBridgeService`,
 * etc.) into `runtime/host/base/` or `RuntimeHost`.
 */
class PlatformAdapters {
public:
    template <typename T>
    void set(std::string_view key, T value) {
        entries_.insert_or_assign(std::string(key), std::any(std::move(value)));
    }

    template <typename T>
    [[nodiscard]] const T* get(std::string_view key) const noexcept {
        const auto it = entries_.find(std::string(key));
        if (it == entries_.end()) return nullptr;
        return std::any_cast<const T>(&it->second);
    }

    [[nodiscard]] bool has(std::string_view key) const noexcept {
        return entries_.find(std::string(key)) != entries_.end();
    }

    void clear() noexcept { entries_.clear(); }

private:
    std::unordered_map<std::string, std::any> entries_;
};

inline constexpr std::string_view kApkAssetListerAdapterKey = "ark.platform.apk_asset_lister";
inline constexpr std::string_view kGraphicsGlProcLoaderKey = "ark.platform.gl_proc_loader";

} // namespace ark::runtime
