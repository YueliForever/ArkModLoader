#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace ark_scenecontrol_ext {

/**
 * Host ZIP extraction / creation adapter bound by `ark.scenecontrol` to
 * `ArkPlatformBridgeAPI::extract_zip_secure` & `create_zip_secure` (keeping the
 * extension strictly isolated from kernel/miniz internals).
 */
struct ArcCreateZipOps {
    std::function<bool(const std::string& zip_path,
                       const std::string& dest_dir,
                       uint32_t& out_files,
                       uint64_t& out_bytes,
                       std::string& out_error)> extract_zip_secure;
    std::function<bool(const std::string& src_dir,
                       const std::string& zip_path,
                       uint32_t& out_files,
                       uint64_t& out_bytes,
                       std::string& out_error)> create_zip_secure;
};

struct ArcCreateDifficultyInfo {
    int32_t rating_class = 0;          /* 0=PST, 1=PRS, 2=FTR, 3=BYD, 4=ETR */
    int32_t rating = 1;
    bool rating_plus = false;
    bool audio_override = false;
    bool jacket_override = false;
    std::string source_chart_path;
    std::string source_difficulty;
    std::string scenecontrol_json;     /* e.g. "2.sc.json" */
    std::string video_file;            /* e.g. "2.mp4" or "2.webm" */
    std::string background_name;       /* e.g. "arccreate_bg_2" */
    std::vector<uint32_t> arc_palette_rgb;
    std::vector<uint8_t> arc_palette_alpha;
};

struct ArcCreateImportedLevel {
    std::string identifier;
    std::string song_id;
    std::string title;
    std::string output_dir;
    std::string songlist_json;
    std::string source_archive_path;
    bool has_lua_scenecontrol = false;
    bool has_compiled_scenecontrol = false;
    std::vector<ArcCreateDifficultyInfo> difficulties;
    std::vector<std::string> warnings;
};

struct ArcCreateImportedPack {
    std::string identifier;
    std::string pack_name;
    std::string cover_path;
    std::vector<std::string> member_level_ids;
};

struct ArcCreateImportFailure {
    std::string identifier;
    std::string reason;
};

struct ArcCreateImportOptions {
    uint64_t max_package_bytes = 2ull * 1024ull * 1024ull * 1024ull; /* 2 GiB hard ceiling */
    uint32_t max_entries = 16384u;
    size_t max_levels = 256u;
    size_t max_yaml_bytes = 4u * 1024u * 1024u;
    size_t max_aff_bytes = 8u * 1024u * 1024u;
    size_t max_sc_json_bytes = 16u * 1024u * 1024u;
    bool write_source_archive = true;
};

struct ArcCreateImportResult {
    bool ok = false;
    std::string error;
    std::vector<ArcCreateImportedLevel> levels;
    std::vector<ArcCreateImportedPack> packs;
    std::vector<ArcCreateImportFailure> failures;
};

/**
 * Hardened `.arcpkg` community format importer owned strictly by `ark.scenecontrol`.
 *
 * The kernel remains completely unaware of `.arcpkg`; all YAML parsing, package
 * layout mapping, ArcCreate AFF lowering, and asset retention live in this extension
 * and are exported through `ArkScenecontrolAPI`.
 */
class ArcCreatePackageImporter {
public:
    [[nodiscard]] static bool is_arcpkg(const std::string& zip_path);
    [[nodiscard]] static bool is_safe_package_path(std::string_view rel_path) noexcept;
    [[nodiscard]] static bool is_blocked_executable_filename(std::string_view path) noexcept;
    [[nodiscard]] static bool has_blocked_binary_magic(const uint8_t* data, size_t len) noexcept;
    [[nodiscard]] static bool has_valid_mp4_header(const uint8_t* data, size_t len) noexcept;
    [[nodiscard]] static bool has_valid_webm_header(const uint8_t* data, size_t len) noexcept;

    [[nodiscard]] static ArcCreateImportResult import_package(
        const std::string& arcpkg_path,
        const std::string& dest_root_dir,
        const ArcCreateZipOps& zip_ops,
        const ArcCreateImportOptions& opts = {});
};

} // namespace ark_scenecontrol_ext
