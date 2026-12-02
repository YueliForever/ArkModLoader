#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ark::runtime::data {

struct IosIpaRepackageRequest {
    std::string bundle_dir;
    std::string app_dir_name;     /* e.g. "Arc-mobile.app" (defaults to bundle_dir filename) */
    std::string executable_name;  /* e.g. "Arc-mobile" */
    std::string output_ipa_path;
    /* Map of relative path inside .app (e.g. "Frameworks/libarkloader.dylib") -> local file path */
    std::unordered_map<std::string, std::string> replacements;
    /* Optional replacement raw bytes for Info.plist (e.g. normalized CFBundleIdentifier) */
    std::vector<uint8_t> info_plist_override;
    bool strip_code_signature = true;
};

struct IosIpaRepackageResult {
    bool ok = false;
    uint32_t files_written = 0;
    uint32_t files_replaced = 0;
    uint32_t entries_stripped = 0;
    uint64_t output_bytes = 0;
    std::string output_path;
    std::string error;
};

using RepackageProgressFn = std::function<void(uint32_t percent, const std::string& stage)>;

/**
 * Strips LC_CODE_SIGNATURE (0x1D) and trailing EOF signature bytes from a thin 64-bit ARM64 Mach-O
 * executable, adjusting __LINKEDIT filesize/vmsize and mach_header_64 ncmds/sizeofcmds cleanly.
 * No-op (returns true) when LC_CODE_SIGNATURE is absent.
 */
[[nodiscard]] bool strip_macho_code_signature(std::vector<uint8_t>& macho_bytes,
                                              std::string* out_error = nullptr);

/**
 * Returns true if the thin 64-bit Mach-O image contains the `__ARK_DATA` static bridge segment.
 */
[[nodiscard]] bool macho_has_static_bridge(const uint8_t* data, size_t len) noexcept;

/**
 * Streams an installed iOS `.app` bundle directory into a clean unsigned `.ipa` archive with
 * replaced Frameworks dylib entries, stripped signatures, UNIX 0100755 executable permissions,
 * and atomic `.tmp` -> final rename.
 */
[[nodiscard]] IosIpaRepackageResult repackage_ios_app_bundle_to_ipa(
    const IosIpaRepackageRequest& req,
    const RepackageProgressFn& on_progress = {});

} // namespace ark::runtime::data
