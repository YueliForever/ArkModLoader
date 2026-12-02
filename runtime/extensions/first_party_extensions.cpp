#include "extensions/first_party_extensions.hpp"

#include <string>
#include <string_view>

#include "first_party_extension_manifests.hpp"
#include "host/runtime_host.hpp"
#include "mod_discovery/mod_scanner.hpp"

namespace ark::runtime {

void configure_first_party_extensions(RuntimeHostConfig& config) {
    for (size_t i = 0; i < first_party_ext_detail::kManifestCount; ++i) {
        const auto& entry = first_party_ext_detail::kManifests[i];
        if (!entry.json_data || entry.json_size == 0) continue;

        const std::string_view grp(entry.extension_group);
        const bool selected =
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
        if (!selected) continue;

        std::string err;
        const std::string_view json_view(reinterpret_cast<const char*>(entry.json_data), entry.json_size);
        if (auto parsed = ModScanner::parse_manifest_json(json_view, "", &err);
            parsed && parsed->enabled) {
            config.first_party_extensions.push_back(std::move(parsed->manifest));
        }
    }
}

} // namespace ark::runtime
