#include "game/platform_bindings.hpp"

#include "ark/core/binding_profile.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "cocos312/game_string.hpp"
#include "game/embedded_profile_source.hpp"
#include "game/targets.hpp"

namespace ark::bindings {

bool is_baseline_game_build(std::string_view build_id) noexcept {
    return build_id == kAndroidArm64BaselineBuildId;
}

bool has_verified_game_profile(const core::BindingProfile* profile,
                               std::string_view build_id) noexcept {
    if (build_id.empty()) return false;
    if (is_baseline_game_build(build_id)) return true;
    return core::BindingProfileLoader::has_verified_profile(
        profile, build_id, &arcaea_embedded_profile_source());
}

bool has_baseline_game_layout(const core::IBinaryImage& image) {
    if (!image.supports_native_game_abi()) return false;
    const auto prof = image.binding_profile();
    return has_verified_game_profile(prof.get(), image.build_id());
}

void* find_game_string_assign(const core::IBinaryImage& image) {
    if (void* fn = image.find_exported_symbol(GameStdStringBridge::kAndroidAssignSymbol)) return fn;
    return image.find_exported_symbol(GameStdStringBridge::kIosAssignSymbol);
}

core::CoreTargetProbeResult probe_arcaea_core_targets(const core::IBinaryImage& image,
                                                      const core::RttiResolver& resolver) {
    core::CoreTargetProbeResult result{};
    result.special_scene_count =
        resolver.find_classes_with_prefix(CoreTargetNames::kSpecialScenePrefix).size();

    const PlatformBindings platform(image);
    for (std::string_view req : kRequiredP0Targets) {
        const auto* found = req == CoreTargetNames::kCocosFileUtils
            ? platform.find_file_utils(resolver)
            : resolver.find_class(req);
        if (found) {
            ++result.resolved_p0_targets;
        } else {
            ++result.missing_p0_targets;
            result.missing_target_names.emplace_back(req);
        }
    }
    return result;
}

PlatformBindings::PlatformBindings(const core::IBinaryImage& image)
    : profile_(image.binding_profile()) {
    const auto* baseline = arcaea_embedded_profile_source().baseline_profile();
    if (baseline && (is_baseline_game_build(image.build_id()) ||
                     (profile_ && image.supports_native_game_abi() &&
                      baseline->matches_target(profile_->platform, profile_->arch, baseline->build_id)))) {
        baseline_ = baseline;
    }
}

const core::ResolvedClass* PlatformBindings::find_file_utils(const core::RttiResolver& resolver) const {
    const auto base = profile_ ? profile_->rtti_name("file_utils_base", CoreTargetNames::kCocosFileUtils)
                               : CoreTargetNames::kCocosFileUtils;
    const auto primary = baseline_ ? baseline_->rtti_name("file_utils", {}) : std::string_view{};
    const auto name = profile_ ? profile_->rtti_name("file_utils", primary) : primary;
    if (!name.empty()) {
        if (const auto* found = resolver.find_class(name);
            found && (name == primary || resolver.is_derived_from(name, base))) return found;
    }
    return resolver.find_class(base);
}

std::string_view PlatformBindings::platform_symbol(std::string_view key) const {
    const auto fallback = baseline_ ? baseline_->platform_symbol(key, {}) : std::string_view{};
    return profile_ ? profile_->platform_symbol(key, fallback) : fallback;
}

bool PlatformBindings::uses_baseline_audio_provider() const {
    constexpr std::string_view library = "audio_provider_lib";
    constexpr std::string_view position = "audio_provider_get_bgm_position";
    return baseline_ && platform_symbol(library) == baseline_->platform_symbol(library, {}) &&
           platform_symbol(position) == baseline_->platform_symbol(position, {});
}

} // namespace ark::bindings
