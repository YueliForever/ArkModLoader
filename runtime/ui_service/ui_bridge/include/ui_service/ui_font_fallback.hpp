#pragma once

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace ark::runtime {

/**
 * Resolves all readable full-glyph system CJK font file paths in priority order as a
 * defense-in-depth fallback so mod UI labels and injected pause buttons remain readable if
 * VFS-bundled fonts are unavailable and the host game ships aggressively subsetted fonts.
 */
inline const std::vector<std::string>& resolve_system_cjk_font_candidates() {
    static const std::vector<std::string> kResolved = []() -> std::vector<std::string> {
        static constexpr const char* kCandidates[] = {
#if defined(__APPLE__) && defined(__MACH__)
            "/System/Library/Fonts/LanguageSupport/PingFang.ttc",
            "/System/Library/Fonts/Core/PingFang.ttc",
            "/System/Library/Fonts/CoreUI/PingFang.ttc",
            "/System/Library/Fonts/CoreAddition/HiraginoSans-W3.ttc",
            "/System/Library/Fonts/Core/Helvetica.ttc",
#else
            "/system/fonts/NotoSansCJK-Regular.ttc",
            "/system/fonts/NotoSansTC-Regular.otf",
            "/system/fonts/NotoSansCJKtc-Regular.otf",
            "/system/fonts/NotoSansSC-Regular.otf",
            "/system/fonts/NotoSansSC-Regular.ttf",
            "/system/fonts/SourceHanSansTC-Regular.otf",
            "/system/fonts/SourceHanSansSC-Regular.otf",
            "/system/fonts/HarmonyOS_Sans_SC.ttf",
            "/system/fonts/MiSans-Regular.ttf",
            "/system/fonts/MiSansVF.ttf",
            "/system/fonts/NotoSansCJKsc-Regular.ttf",
            "/system/fonts/DroidSansFallback.ttf",
#endif
        };
        std::vector<std::string> found;
        std::error_code ec;
        for (const char* path : kCandidates) {
            if (std::filesystem::is_regular_file(path, ec) && !ec) {
                std::ifstream probe(path, std::ios::binary);
                if (probe.good()) {
                    found.emplace_back(path);
                }
            }
            ec.clear();
        }
        return found;
    }();
    return kResolved;
}

/**
 * Convenience accessor returning the highest-priority readable system CJK font path,
 * or an empty string on hosts where none of the system font paths exist.
 */
inline const std::string& resolve_system_cjk_font_path() {
    static const std::string kEmpty;
    const auto& candidates = resolve_system_cjk_font_candidates();
    return candidates.empty() ? kEmpty : candidates.front();
}

inline bool contains_non_ascii_utf8(std::string_view text) noexcept {
    for (unsigned char c : text) {
        if ((c & 0x80u) != 0u) return true;
    }
    return false;
}

} // namespace ark::runtime
