#include "extensions/first_party_extensions.hpp"

#include <array>
#include <string>
#include <string_view>

#include "first_party_extension_manifests.hpp"
#include "host/runtime_host.hpp"
#include "mod_discovery/mod_scanner.hpp"

namespace ark::runtime {

#if defined(ARK_MONOLITHIC_BUNDLE)
extern "C" {
#define ARK_BUNDLED_EXTENSION(name)                                                             \
    uint32_t ark_ext_##name##_min_api_version();                                                \
    bool ark_ext_##name##_init(const ArkModContext*, const ArkHostAPI*, const ArkModMetadata**); \
    void ark_ext_##name##_shutdown();
ARK_BUNDLED_EXTENSIONS
#undef ARK_BUNDLED_EXTENSION
}

namespace {

struct BundledExtension {
    std::string_view id;
    ArkModApiVersionFn min_api_version;
    ArkModInitFn init;
    ArkModShutdownFn shutdown;
};

constexpr std::array<BundledExtension, ARK_BUNDLED_EXTENSION_COUNT> kBundledExtensions{{
#define ARK_BUNDLED_EXTENSION(name) \
    {"ark." #name, ark_ext_##name##_min_api_version, ark_ext_##name##_init, ark_ext_##name##_shutdown},
    ARK_BUNDLED_EXTENSIONS
#undef ARK_BUNDLED_EXTENSION
}};

bool open_bundled_extension(const core::ModManifest& manifest,
                           LoadedFirstPartyExtension& out,
                           std::string& error) {
    out = {};
    for (const auto& entry : kBundledExtensions) {
        if (entry.id == manifest.id) {
            out = {entry.min_api_version, entry.init, entry.shutdown, {}};
            return true;
        }
    }
    error = "First-party extension '" + manifest.id + "' is absent from this loader bundle";
    return false;
}

} // namespace
#endif

void configure_first_party_extensions(RuntimeHostConfig& config) {
#if defined(ARK_MONOLITHIC_BUNDLE)
    if (!config.open_first_party_extension) {
        config.open_first_party_extension = &open_bundled_extension;
    }
#endif
    for (size_t i = 0; i < first_party_ext_detail::kManifestCount; ++i) {
        const auto& entry = first_party_ext_detail::kManifests[i];
        if (!entry.json_data || entry.json_size == 0) continue;

        const std::string_view grp(entry.extension_group);
        const bool group_selected =
#if ARK_EXT_PRESENTATION
            (grp == "presentation") ||
#endif
#if ARK_EXT_PLAY
            (grp == "play") ||
#endif
#if ARK_EXT_OPS
            (grp == "ops") ||
#endif
            false;
        std::string err;
        const std::string_view json_view(reinterpret_cast<const char*>(entry.json_data), entry.json_size);
        if (auto parsed = ModScanner::parse_manifest_json(json_view, "", &err); parsed && parsed->enabled) {
            const bool selected = group_selected || parsed->manifest.safe_mode_required;
            if (selected) {
                config.first_party_extensions.push_back(std::move(parsed->manifest));
            }
        }
    }
}

} // namespace ark::runtime
