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

inline constexpr std::string_view kPlatformSystemCjkFontName =
#if defined(__APPLE__) && defined(__MACH__)
    "PingFangSC-Regular";
#else
    "sans-serif";
#endif

inline constexpr const char* kPlatformSystemCjkFontLogLabel =
#if defined(__APPLE__) && defined(__MACH__)
    "iOS PingFangSC-Regular";
#else
    "Android sans-serif";
#endif

enum class ResolvedUiFontKind : uint8_t {
    ManagerBundledTtf = 0, // Scoped `ark.mod_manager/Fonts/*` host path (never overrides stock game Fonts/*)
    VfsModTtf         = 1, // Explicit non-manager VFS-mounted TTF (`Fonts/L2-Semibold.ttf` or `Fonts/L2-Regular.ttf`)
    GameAsciiTtf      = 2, // Stock game ASCII font (`Fonts/L2-Regular.ttf`) for pure-ASCII labels when manager font absent
    SystemFont        = 3, // Platform system CJK fallback (`PingFangSC-Regular` on iOS, `sans-serif` on Android/Host)
};

struct ResolvedUiFont {
    ResolvedUiFontKind kind = ResolvedUiFontKind::SystemFont;
    std::string font_name;
};

/**
 * Single unified manager-font & CJK fallback resolver shared by `CocosNodeOps` and `NativeMenuService`.
 *
 * Precedence:
 *  1. Built-in manager scoped CJK font (`ark.mod_manager/Fonts/L2-Semibold.ttf`,
 *     then `ark.mod_manager/Fonts/NotoSansCJKtc-Regular.otf`) owned strictly by `ark.mod_manager`.
 *  2. When `allow_vfs_game_fonts` is true (pause-overlay buttons), an explicit VFS-mounted
 *     `Fonts/L2-Semibold.ttf` or `Fonts/L2-Regular.ttf` if mounted by a mod; or `Fonts/L2-Regular.ttf`
 *     only for pure-ASCII labels.
 *  3. Platform system CJK font (`PingFangSC-Regular` on iOS, `sans-serif` on Android/Host) whenever
 *     manager resources are absent and text needs non-ASCII CJK glyphs — never guessing the game's
 *     aggressively subsetted `Fonts/L2-Semibold.ttf` for arbitrary Chinese text.
 */
template <typename VfsLike>
inline ResolvedUiFont resolve_manager_or_fallback_font(const VfsLike* vfs,
                                                       bool has_non_ascii,
                                                       bool allow_vfs_game_fonts = false) {
    if (vfs) {
        static constexpr std::string_view kManagerFonts[] = {
            "ark.mod_manager/Fonts/L2-Semibold.ttf",
            "ark.mod_manager/Fonts/NotoSansCJKtc-Regular.otf",
        };
        for (const auto vpath : kManagerFonts) {
            const auto font = vfs->resolve(vpath);
            if (font && font->owner_mod_id == "ark.mod_manager" &&
                !font->is_virtual_alias && !font->host_path.empty()) {
                return ResolvedUiFont{ResolvedUiFontKind::ManagerBundledTtf, font->host_path};
            }
        }
        if (allow_vfs_game_fonts) {
            if (const auto semi = vfs->resolve("Fonts/L2-Semibold.ttf");
                semi && !semi->is_virtual_alias && !semi->host_path.empty()) {
                return ResolvedUiFont{ResolvedUiFontKind::VfsModTtf, "Fonts/L2-Semibold.ttf"};
            }
            if (const auto reg = vfs->resolve("Fonts/L2-Regular.ttf");
                reg && !reg->is_virtual_alias && !reg->host_path.empty()) {
                return ResolvedUiFont{ResolvedUiFontKind::VfsModTtf, "Fonts/L2-Regular.ttf"};
            }
        }
    }
    if (allow_vfs_game_fonts && !has_non_ascii) {
        return ResolvedUiFont{ResolvedUiFontKind::GameAsciiTtf, "Fonts/L2-Regular.ttf"};
    }
    return ResolvedUiFont{ResolvedUiFontKind::SystemFont, std::string(kPlatformSystemCjkFontName)};
}

} // namespace ark::runtime
