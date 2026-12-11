#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace ark::core {

/**
 * Cross-platform UTF-8 <-> std::filesystem::path conversion helpers (WP-2.8.0-C).
 *
 * Avoids narrow-string ACP codepage conversions on Windows (`fs::path(std::string)` /
 * `path.string()`), which throw `std::system_error` or corrupt non-ASCII CJK/Emoji
 * paths when the active Windows codepage is not UTF-8.
 */
[[nodiscard]] inline std::filesystem::path path_from_utf8(std::string_view utf8) {
    if (utf8.empty()) return {};
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

[[nodiscard]] inline std::string path_to_utf8(const std::filesystem::path& p) {
    const std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

[[nodiscard]] inline std::string path_to_generic_utf8(const std::filesystem::path& p) {
    const std::u8string u8 = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

} // namespace ark::core
