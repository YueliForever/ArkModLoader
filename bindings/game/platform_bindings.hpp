#pragma once

#include <memory>
#include <string_view>

#include "ark/core/hal.hpp"

namespace ark::core {
struct BindingProfile;
struct CoreTargetProbeResult;
struct ResolvedClass;
class RttiResolver;
}

namespace ark::bindings {

[[nodiscard]] bool is_baseline_game_build(std::string_view build_id) noexcept;
[[nodiscard]] bool has_verified_game_profile(const core::BindingProfile* profile,
                                             std::string_view build_id) noexcept;
[[nodiscard]] bool has_baseline_game_layout(const core::IBinaryImage& image);
[[nodiscard]] void* find_game_string_assign(const core::IBinaryImage& image);
[[nodiscard]] core::CoreTargetProbeResult probe_arcaea_core_targets(const core::IBinaryImage& image,
                                                                    const core::RttiResolver& resolver);

class PlatformBindings {
public:
    explicit PlatformBindings(const core::IBinaryImage& image);

    [[nodiscard]] const core::ResolvedClass* find_file_utils(const core::RttiResolver& resolver) const;
    [[nodiscard]] std::string_view platform_symbol(std::string_view key) const;
    [[nodiscard]] bool uses_baseline_audio_provider() const;

private:
    std::shared_ptr<const core::BindingProfile> profile_;
    const core::BindingProfile* baseline_ = nullptr;
};

} // namespace ark::bindings
