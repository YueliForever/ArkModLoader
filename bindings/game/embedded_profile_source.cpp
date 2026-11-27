#include "game/embedded_profile_source.hpp"

#include <algorithm>
#include <string_view>
#include <vector>

#include "default_binding_profiles.hpp"

namespace ark::bindings {

namespace {

class ArcaeaEmbeddedProfileSource final : public core::IProfileSource {
public:
    const std::vector<core::BindingProfile>& embedded_profiles() const override {
        static const auto profiles = [] {
            std::vector<core::BindingProfile> out;
            out.reserve(embedded_profiles::kEmbeddedProfileCount);
            for (const auto& blob : embedded_profiles::kEmbeddedProfiles) {
                const std::string_view text(reinterpret_cast<const char*>(blob.data), blob.size);
                if (auto parsed = core::BindingProfile::parse_json(text)) {
                    out.push_back(std::move(*parsed));
                }
            }
            return out;
        }();
        return profiles;
    }

    const core::BindingProfile* baseline_profile() const override {
        const auto& profiles = embedded_profiles();
        const auto it = std::find_if(profiles.begin(), profiles.end(), [](const auto& profile) {
            return profile.profile_id == embedded_profiles::kBaselineProfileId;
        });
        return it != profiles.end() ? &*it : nullptr;
    }
};

} // namespace

const core::IProfileSource& arcaea_embedded_profile_source() {
    static const ArcaeaEmbeddedProfileSource instance;
    return instance;
}

} // namespace ark::bindings
