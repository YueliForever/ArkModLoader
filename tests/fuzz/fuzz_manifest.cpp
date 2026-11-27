#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/manifest.hpp"
#include "mod_discovery/mod_scanner.hpp"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size > 262144u) return 0;
    const std::string_view input(reinterpret_cast<const char*>(data), size);
    std::string err;
    const auto parsed = ark::runtime::ModScanner::parse_manifest_json(input, "/fuzz/mod", &err);
    if (parsed.has_value()) {
        const auto& m = parsed->manifest;
        (void)m.effective_capability_ids();
        (void)m.has_capability_id("vfs_overlay");
        (void)m.has_capability_id("ark.cap.native_hook");
        std::vector<ark::core::ModManifest> list;
        list.push_back(m);
        (void)ark::core::ModResolver::resolve(list, ark::core::ModManifest::current_loader_api_version());
    }
    return 0;
}
