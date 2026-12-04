#include "game/embedded_profile_source.hpp"

#include <algorithm>
#include <string_view>
#include <vector>

#include "default_binding_profiles.hpp"
#include "generated/reflection_descriptors.generated.hpp"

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

    bool query_class_metadata(const core::BindingProfile& profile, std::string_view rtti,
                              ArkBindingClassMetadata& metadata) const override {
        const auto cls = std::ranges::find(reflection::kClasses, rtti, &reflection::Class::rtti);
        if (cls == reflection::kClasses.end() || cls->access == reflection::Access::Forbidden) return false;
        size_t length = profile.vtable_slot(cls->length_key, 0);
        if (profile.schema_version == 3) {
            const auto found = profile.class_vtable_lengths.find(std::string(rtti));
            if (found == profile.class_vtable_lengths.end() || length != found->second) length = 0;
        }
        if (length > UINT32_MAX || std::ranges::any_of(cls->slots, [&](const auto& slot) {
                return profile.vtable_slot(slot.profile_key, slot.index) >= length;
            })) return false;
        metadata.class_id = cls->id;
        metadata.vtable_length = static_cast<uint32_t>(length);
        metadata.rtti_name = cls->rtti.data();
        metadata.base_rtti_names = cls->bases.empty() ? nullptr : cls->bases.data();
        metadata.base_count = cls->bases.size();
        return true;
    }
};

} // namespace

const core::IProfileSource& arcaea_embedded_profile_source() {
    static const ArcaeaEmbeddedProfileSource instance;
    return instance;
}

} // namespace ark::bindings
