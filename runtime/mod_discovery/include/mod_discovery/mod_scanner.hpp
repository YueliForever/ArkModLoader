#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/manifest.hpp"

namespace ark::runtime {

struct DiscoveredMod {
    core::ModManifest manifest;
    std::string mod_dir;
    bool enabled = true;
};

/**
 * Lightweight, zero-dependency mod.json parser & non-root mods directory scanner.
 *
 * Expected directory structure under `<mods_root_dir>/`:
 *   <mods_root_dir>/
 *     my_texture_pack/
 *       mod.json
 *       assets/
 *         img/...
 */
class ModScanner {
public:
    /**
     * Parses a mod.json document into a DiscoveredMod record.
     * `mod_dir` is used to resolve relative `asset_root` paths (default: "<mod_dir>/assets").
     */
    [[nodiscard]] static std::optional<DiscoveredMod> parse_manifest_json(
        std::string_view json_text,
        std::string_view mod_dir,
        std::string* out_error = nullptr);

    /**
     * Scans immediate subdirectories of `mods_root_dir` for valid, enabled `mod.json` files.
     */
    [[nodiscard]] static std::vector<core::ModManifest> scan_directory(
        std::string_view mods_root_dir,
        std::vector<std::string>* out_warnings = nullptr);
};

} // namespace ark::runtime
