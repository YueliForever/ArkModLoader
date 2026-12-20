#include "chart_service/live_catalog_internal.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <utility>

#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/owned_callback.hpp"
#include "chart_service/catalog_port.hpp"
#include "data/zip_archive.hpp"
#include "platform_bridge/platform_asset_store_port.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

namespace {

namespace fs = std::filesystem;
using live_catalog_detail::effective_declared_mask;

constexpr size_t kMaxRetainedReceipts = 512;

std::string normalize_path_key(std::string_view raw) {
    if (raw.empty()) return {};
    std::string out(raw);
    std::replace(out.begin(), out.end(), '\\', '/');
    while (out.size() > 1 && out.back() == '/') out.pop_back();
#ifdef _WIN32
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
    return out;
}

bool paths_overlap_or_equal(const std::string& a_norm, const std::string& b_norm) noexcept {
    if (a_norm.empty() || b_norm.empty()) return false;
    if (a_norm == b_norm) return true;
    if (a_norm.size() > b_norm.size() && a_norm.starts_with(b_norm) && a_norm[b_norm.size()] == '/') {
        return true;
    }
    if (b_norm.size() > a_norm.size() && b_norm.starts_with(a_norm) && b_norm[a_norm.size()] == '/') {
        return true;
    }
    return false;
}

bool is_safe_asset_relpath(std::string_view rel) noexcept {
    if (rel.empty()) return true;
    return SecureZipExtractor::is_safe_relative_entry_path(rel) &&
           !SecureZipExtractor::is_blocked_executable_filename(rel);
}

std::string join_host_path(std::string_view dir, std::string_view file) {
    if (dir.empty()) return std::string(file);
    if (file.empty()) return std::string(dir);
    if (dir.back() == '/' || dir.back() == '\\') {
        return std::string(dir) + std::string(file);
    }
    return std::string(dir) + "/" + std::string(file);
}

bool path_strictly_inside(const fs::path& candidate, const fs::path& root) {
    std::error_code ec;
    const fs::path c = fs::weakly_canonical(candidate, ec);
    if (ec) return false;
    const fs::path r = fs::weakly_canonical(root, ec);
    if (ec) return false;
    const std::string cs = normalize_path_key(core::path_to_utf8(c));
    const std::string rs = normalize_path_key(core::path_to_utf8(r));
    if (cs.empty() || rs.empty() || cs == rs) return false;
    return cs.size() > rs.size() && cs.starts_with(rs) && cs[rs.size()] == '/';
}

std::string to_lower_ext(std::string_view name) {
    const size_t dot = name.rfind('.');
    if (dot == std::string_view::npos) return {};
    std::string ext(name.substr(dot));
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

bool is_supported_audio_ext(std::string_view ext) noexcept {
    return ext == ".ogg" || ext == ".wav" || ext == ".mp3" || ext == ".flac";
}

bool is_supported_image_ext(std::string_view ext) noexcept {
    return ext == ".jpg" || ext == ".jpeg" || ext == ".png";
}

void hash_kv(core::crypto::Sha256& sha, std::string_view k, std::string_view v) noexcept {
    sha.update(reinterpret_cast<const uint8_t*>(k.data()), k.size());
    const uint8_t sep = 0x1Fu;
    sha.update(&sep, 1);
    sha.update(reinterpret_cast<const uint8_t*>(v.data()), v.size());
    const uint8_t nl = 0x1Eu;
    sha.update(&nl, 1);
}

std::string resolve_aff_for_rc(const LiveSongSpec& spec, int32_t rc) {
    if (auto it = spec.aff_files.find(rc); it != spec.aff_files.end() && !it->second.empty()) {
        return it->second;
    }
    if (!spec.aff_filename.empty()) return spec.aff_filename;
    if (auto it = spec.aff_files.find(spec.rating_class); it != spec.aff_files.end() && !it->second.empty()) {
        return it->second;
    }
    if (!spec.aff_files.empty()) return spec.aff_files.begin()->second;
    return std::to_string(std::clamp(spec.rating_class, 0, 4)) + ".aff";
}

std::string resolve_audio_for_rc(const LiveSongSpec& spec, int32_t rc, bool preview) {
    if (preview && !spec.preview_audio_filename.empty()) return spec.preview_audio_filename;
    if (auto it = spec.audio_files.find(rc); it != spec.audio_files.end() && !it->second.empty()) {
        return it->second;
    }
    return spec.audio_filename.empty() ? std::string("base.ogg") : spec.audio_filename;
}

std::string resolve_jacket_for_rc(const LiveSongSpec& spec, int32_t rc, bool small_img) {
    if (small_img) {
        if (auto it = spec.small_jacket_files.find(rc);
            it != spec.small_jacket_files.end() && !it->second.empty()) {
            return it->second;
        }
        if (auto it = spec.jacket_files.find(rc);
            it != spec.jacket_files.end() && !it->second.empty()) {
            return it->second;
        }
        if (!spec.small_jacket_filename.empty()) return spec.small_jacket_filename;
    } else {
        if (auto it = spec.jacket_files.find(rc);
            it != spec.jacket_files.end() && !it->second.empty()) {
            return it->second;
        }
    }
    return spec.jacket_filename.empty() ? std::string("base.jpg") : spec.jacket_filename;
}

std::string resolve_bg_for_rc(const LiveSongSpec& spec, int32_t rc) {
    if (auto it = spec.background_files.find(rc);
        it != spec.background_files.end() && !it->second.empty()) {
        return it->second;
    }
    return spec.background_filename;
}

bool stage_directory_copy(const fs::path& src_dir,
                          const fs::path& staging_dir,
                          std::string* out_error) {
    std::error_code ec;
    if (!fs::is_directory(src_dir, ec)) {
        if (out_error) *out_error = "Source directory does not exist";
        return false;
    }
    fs::remove_all(staging_dir, ec);
    ec.clear();
    fs::create_directories(staging_dir, ec);
    if (ec) {
        if (out_error) *out_error = "Failed to create staging directory: " + ec.message();
        return false;
    }
    const fs::path canon_src = fs::weakly_canonical(src_dir, ec);
    if (ec) {
        if (out_error) *out_error = "Failed to canonicalize source directory";
        return false;
    }
    for (const auto& ent : fs::recursive_directory_iterator(src_dir, ec)) {
        if (ec) {
            if (out_error) *out_error = "Failed scanning source directory: " + ec.message();
            return false;
        }
        if (ent.is_symlink(ec)) {
            if (out_error) *out_error = "Symlink rejected in song staging directory";
            return false;
        }
        const fs::path rel = fs::relative(ent.path(), src_dir, ec);
        if (ec) {
            if (out_error) *out_error = "Failed computing relative staging path";
            return false;
        }
        const std::string rel_utf8 = core::path_to_utf8(rel);
        if (!is_safe_asset_relpath(rel_utf8)) {
            if (out_error) *out_error = "Unsafe asset filename rejected during staging: " + rel_utf8;
            return false;
        }
        if (!path_strictly_inside(ent.path(), canon_src)) {
            if (out_error) *out_error = "Asset escapes source directory";
            return false;
        }
        const fs::path dst = staging_dir / rel;
        if (ent.is_directory(ec)) {
            fs::create_directories(dst, ec);
        } else if (ent.is_regular_file(ec)) {
            fs::create_directories(dst.parent_path(), ec);
            fs::copy_file(ent.path(), dst, fs::copy_options::overwrite_existing, ec);
        }
        if (ec) {
            if (out_error) *out_error = "Failed staging file '" + rel_utf8 + "': " + ec.message();
            return false;
        }
    }
    return true;
}

} // namespace

void LiveCatalogService::set_asset_store(IPlatformAssetStorePort* store) noexcept {
    if (asset_store_ && asset_store_ != store) {
        asset_store_->set_path_pin_guard({});
    }
    asset_store_ = store;
    if (asset_store_) {
        asset_store_->set_path_pin_guard([this](std::string_view path) {
            return is_path_pinned(path);
        });
    }
}

void LiveCatalogService::set_staging_root(std::string staging_root) {
    {
        std::lock_guard lock(data_mutex_);
        staging_root_ = std::move(staging_root);
    }
    (void)sweep_uncommitted_staging();
}

uint32_t LiveCatalogService::sweep_uncommitted_staging() {
    std::string root;
    {
        std::lock_guard lock(data_mutex_);
        root = staging_root_;
    }
    uint32_t swept = 0;
    if (!root.empty()) {
        std::error_code ec;
        const fs::path root_fs = core::path_from_utf8(root);
        if (fs::is_directory(root_fs, ec)) {
            const fs::path canon = fs::weakly_canonical(root_fs, ec);
            if (!ec) {
                for (const auto& ent : fs::directory_iterator(root_fs, ec)) {
                    if (ec) break;
                    const std::string name = core::path_to_utf8(ent.path().filename());
                    if (name.rfind(".staging_", 0) == 0 || name.rfind(".incoming_", 0) == 0 ||
                        name.rfind(".tmp_", 0) == 0) {
                        if (path_strictly_inside(ent.path(), canon)) {
                            fs::remove_all(ent.path(), ec);
                            if (!ec) ++swept;
                            ec.clear();
                        }
                    }
                }
            }
        }
    }
    if (asset_store_) {
        swept += asset_store_->sweep_uncommitted_staging();
    }
    return swept;
}

std::string LiveCatalogService::compute_song_content_digest(const LiveSongSpec& spec) {
    core::crypto::Sha256 sha;
    hash_kv(sha, "song_id", spec.song_id);
    hash_kv(sha, "pack_id", spec.pack_id);
    hash_kv(sha, "song_json", spec.song_json);
    hash_kv(sha, "directory", normalize_path_key(spec.directory));
    hash_kv(sha, "aff", spec.aff_filename);
    hash_kv(sha, "jacket", spec.jacket_filename);
    hash_kv(sha, "small_jacket", spec.small_jacket_filename);
    hash_kv(sha, "audio", spec.audio_filename);
    hash_kv(sha, "preview_audio", spec.preview_audio_filename);
    hash_kv(sha, "bg", spec.background_filename);
    hash_kv(sha, "bg_day", spec.bg_day_filename);
    hash_kv(sha, "bg_night", spec.bg_night_filename);
    hash_kv(sha, "rating_class", std::to_string(spec.rating_class));
    hash_kv(sha, "mask", std::to_string(effective_declared_mask(spec)));
    hash_kv(sha, "keep_scores", spec.keep_local_scores ? "1" : "0");

    auto hash_map = [&](std::string_view tag, const std::map<int32_t, std::string>& m) {
        for (const auto& [k, v] : m) {
            hash_kv(sha, std::string(tag) + ":" + std::to_string(k), v);
        }
    };
    hash_map("aff_files", spec.aff_files);
    hash_map("jacket_files", spec.jacket_files);
    hash_map("small_jacket_files", spec.small_jacket_files);
    hash_map("audio_files", spec.audio_files);
    hash_map("bg_files", spec.background_files);

    // Incorporate on-disk asset file digests when directory exists so changing file bytes
    // under the same path + same revision is detected deterministically.
    if (!spec.directory.empty()) {
        std::error_code ec;
        const fs::path dir_fs = core::path_from_utf8(spec.directory);
        if (fs::is_directory(dir_fs, ec)) {
            std::set<std::string> files;
            auto collect = [&](const std::string& f) {
                if (!f.empty() && is_safe_asset_relpath(f)) files.insert(f);
            };
            collect(resolve_aff_for_rc(spec, spec.rating_class));
            collect(resolve_audio_for_rc(spec, spec.rating_class, false));
            collect(resolve_audio_for_rc(spec, spec.rating_class, true));
            collect(resolve_jacket_for_rc(spec, spec.rating_class, false));
            collect(resolve_jacket_for_rc(spec, spec.rating_class, true));
            collect(spec.background_filename);
            collect(spec.bg_day_filename);
            collect(spec.bg_night_filename);
            for (const auto& [_, f] : spec.aff_files) collect(f);
            for (const auto& [_, f] : spec.audio_files) collect(f);
            for (const auto& [_, f] : spec.jacket_files) collect(f);
            for (const auto& [_, f] : spec.small_jacket_files) collect(f);
            for (const auto& [_, f] : spec.background_files) collect(f);

            for (const auto& rel : files) {
                const fs::path p = dir_fs / core::path_from_utf8(rel);
                if (fs::is_regular_file(p, ec)) {
                    if (auto fsha = core::crypto::sha256_file(core::path_to_utf8(p))) {
                        hash_kv(sha, "file:" + rel, *fsha);
                    }
                }
                ec.clear();
            }
        }
    }
    return sha.final_hex();
}

std::vector<CatalogAssetEntry> LiveCatalogService::inspect_song_assets(const LiveSongSpec& spec,
                                                                       bool check_disk) {
    std::vector<CatalogAssetEntry> out;
    std::set<std::string> accounted;
    const std::string base_vpath = "songs/" + spec.song_id + "/";

    auto add_asset = [&](std::string purpose,
                         int32_t diff,
                         std::string rel,
                         std::string vpath,
                         bool required,
                         bool expect_audio,
                         bool expect_image,
                         bool expect_aff) {
        if (rel.empty()) return;
        CatalogAssetEntry entry;
        entry.purpose = std::move(purpose);
        entry.difficulty = diff;
        entry.relative_path = rel;
        entry.host_path = join_host_path(spec.directory, rel);
        entry.vfs_path = std::move(vpath);
        entry.required = required;
        accounted.insert(normalize_path_key(rel));

        if (!is_safe_asset_relpath(rel)) {
            entry.status = CatalogAssetSupportStatus::UnsupportedFormat;
            entry.detail = "Unsafe relative asset path";
            out.push_back(std::move(entry));
            return;
        }

        const std::string ext = to_lower_ext(rel);
        if (expect_aff && ext != ".aff") {
            entry.status = CatalogAssetSupportStatus::UnsupportedFormat;
            entry.detail = "Expected .aff chart file";
        } else if (expect_audio && !is_supported_audio_ext(ext)) {
            entry.status = CatalogAssetSupportStatus::UnsupportedFormat;
            entry.detail = "Unsupported audio format: " + ext;
        } else if (expect_image && !is_supported_image_ext(ext)) {
            entry.status = CatalogAssetSupportStatus::UnsupportedFormat;
            entry.detail = "Unsupported image format (expected .jpg/.jpeg/.png): " + ext;
        }

        if (check_disk && !spec.directory.empty()) {
            std::error_code ec;
            const fs::path hp = core::path_from_utf8(entry.host_path);
            if (!fs::is_regular_file(hp, ec)) {
                entry.status = required ? CatalogAssetSupportStatus::RequiredMissing
                                        : CatalogAssetSupportStatus::OptionalMissing;
                entry.detail = required ? "Required asset missing on disk" : "Optional asset not present";
            } else if (entry.status == CatalogAssetSupportStatus::Supported) {
                if (auto fsha = core::crypto::sha256_file(entry.host_path)) {
                    entry.digest = fsha->substr(0, 16);
                }
            }
        }
        out.push_back(std::move(entry));
    };

    // 1. Chart AFF files
    if (!spec.aff_files.empty()) {
        for (const auto& [rc, fname] : spec.aff_files) {
            if (rc < 0 || rc > 4 || fname.empty()) continue;
            add_asset("aff", rc, fname, base_vpath + std::to_string(rc) + ".aff",
                      /*required=*/true, false, false, true);
        }
    } else {
        const std::string aff = resolve_aff_for_rc(spec, spec.rating_class);
        add_asset("aff", spec.rating_class, aff, base_vpath + std::to_string(spec.rating_class) + ".aff",
                  /*required=*/true, false, false, true);
    }

    // 2. Audio & preview
    const std::string audio = spec.audio_filename.empty() ? "base.ogg" : spec.audio_filename;
    add_asset("audio", -1, audio, base_vpath + "base.ogg", /*required=*/true, true, false, false);
    for (const auto& [rc, fname] : spec.audio_files) {
        if (rc < 0 || rc > 4 || fname.empty()) continue;
        add_asset("audio", rc, fname, base_vpath + std::to_string(rc) + ".ogg",
                  /*required=*/false, true, false, false);
    }
    if (!spec.preview_audio_filename.empty()) {
        add_asset("preview_audio", -1, spec.preview_audio_filename, base_vpath + "preview.ogg",
                  /*required=*/false, true, false, false);
    }

    // 3. Jackets
    if (!spec.jacket_filename.empty()) {
        add_asset("jacket", -1, spec.jacket_filename, base_vpath + "base.jpg",
                  /*required=*/false, false, true, false);
    }
    if (!spec.small_jacket_filename.empty()) {
        add_asset("small_jacket", -1, spec.small_jacket_filename, base_vpath + "base_256.jpg",
                  /*required=*/false, false, true, false);
    }
    for (const auto& [rc, fname] : spec.jacket_files) {
        if (rc < 0 || rc > 4 || fname.empty()) continue;
        add_asset("jacket", rc, fname, base_vpath + std::to_string(rc) + ".jpg",
                  /*required=*/false, false, true, false);
    }
    for (const auto& [rc, fname] : spec.small_jacket_files) {
        if (rc < 0 || rc > 4 || fname.empty()) continue;
        add_asset("small_jacket", rc, fname, base_vpath + std::to_string(rc) + "_256.jpg",
                  /*required=*/false, false, true, false);
    }

    // 4. Backgrounds (base, per-diff, day/night)
    if (!spec.background_filename.empty()) {
        const std::string key = "custombg_" + spec.song_id + "_" + spec.revision;
        add_asset("background", -1, spec.background_filename, "img/bg/1080/" + key + ".jpg",
                  /*required=*/false, false, true, false);
    }
    for (const auto& [rc, fname] : spec.background_files) {
        if (rc < 0 || rc > 4 || fname.empty()) continue;
        const std::string key = "custombg_" + spec.song_id + "_" + spec.revision + "_d" + std::to_string(rc);
        add_asset("background", rc, fname, "img/bg/1080/" + key + ".jpg",
                  /*required=*/false, false, true, false);
    }
    if (!spec.bg_day_filename.empty()) {
        add_asset("bg_day", -1, spec.bg_day_filename, base_vpath + spec.bg_day_filename,
                  /*required=*/false, false, true, false);
    }
    if (!spec.bg_night_filename.empty()) {
        add_asset("bg_night", -1, spec.bg_night_filename, base_vpath + spec.bg_night_filename,
                  /*required=*/false, false, true, false);
    }

    // 5. Discover optional hitsound SFX & unknown extra files in directory without failing on unknown assets
    if (check_disk && !spec.directory.empty()) {
        std::error_code ec;
        const fs::path dir_fs = core::path_from_utf8(spec.directory);
        if (fs::is_directory(dir_fs, ec)) {
            std::vector<fs::path> discovered;
            for (const auto& ent : fs::directory_iterator(dir_fs, ec)) {
                if (ec) break;
                if (ent.is_regular_file(ec)) discovered.push_back(ent.path());
                ec.clear();
            }
            std::sort(discovered.begin(), discovered.end());
            for (const auto& p : discovered) {
                const std::string name = core::path_to_utf8(p.filename());
                if (name.empty() || name.front() == '.') continue;
                if (accounted.contains(normalize_path_key(name))) continue;
                const std::string ext = to_lower_ext(name);
                CatalogAssetEntry extra;
                extra.relative_path = name;
                extra.host_path = core::path_to_utf8(p);
                extra.vfs_path = base_vpath + name;
                extra.required = false;
                if (ext == ".wav" || ext == ".ogg") {
                    extra.purpose = "sfx";
                    extra.status = CatalogAssetSupportStatus::Supported;
                    extra.detail = "Optional song-scoped SFX/audio asset";
                } else {
                    extra.purpose = "extra";
                    extra.status = CatalogAssetSupportStatus::OptionalIgnored;
                    extra.detail = "Unrecognized optional asset preserved without failing publish";
                }
                out.push_back(std::move(extra));
            }
        }
    }
    return out;
}

bool LiveCatalogService::has_active_pins_for_song_locked(std::string_view song_id) const {
    for (const auto& [_, pin] : active_pins_) {
        if (pin.song_id == song_id) return true;
    }
    return false;
}

bool LiveCatalogService::has_active_run_pin_for_song_locked(std::string_view song_id) const {
    for (const auto& [_, pin] : active_pins_) {
        if (pin.song_id == song_id && (pin.run_id != 0 || pin.scene_generation != 0)) return true;
    }
    return false;
}

bool LiveCatalogService::is_path_pinned_locked(std::string_view path) const {
    const std::string target = normalize_path_key(path);
    if (target.empty()) return false;
    for (const auto& [_, pin] : active_pins_) {
        if (paths_overlap_or_equal(target, pin.pinned_directory)) return true;
    }
    return false;
}

bool LiveCatalogService::is_path_pinned(std::string_view path) const {
    std::lock_guard lock(data_mutex_);
    return is_path_pinned_locked(path);
}

std::optional<ResolvedSongSnapshot> LiveCatalogService::active_run_pinned_snapshot_locked(
    std::string_view song_id) const {
    for (auto it = active_pins_.rbegin(); it != active_pins_.rend(); ++it) {
        if (it->second.song_id == song_id &&
            (it->second.run_id != 0 || it->second.scene_generation != 0)) {
            return it->second.snapshot;
        }
    }
    return std::nullopt;
}

ResolvedSongSnapshot LiveCatalogService::build_custom_snapshot_locked(
    const LiveSongSpec& spec,
    int32_t difficulty,
    uint64_t cat_rev,
    uint64_t epoch,
    const std::string& digest,
    CatalogNativeApplyState native_state,
    const std::string& native_diag,
    bool deactivated,
    const std::vector<CatalogAssetEntry>& assets) const {
    ResolvedSongSnapshot snap;
    snap.found = true;
    snap.origin = CatalogSongOrigin::Custom;
    snap.song_id = spec.song_id;
    snap.provider_mod_id = spec.owner_mod_id;
    snap.pack_id = spec.pack_id;
    snap.catalog_revision = cat_rev;
    snap.asset_revision = spec.revision.empty() ? ("r" + std::to_string(cat_rev)) : spec.revision;
    snap.asset_epoch = epoch;
    snap.content_digest = digest;
    snap.native_state = native_state;
    snap.native_diagnostic = native_diag;
    snap.playable = (!deactivated && native_state == CatalogNativeApplyState::Applied);
    snap.deactivated = deactivated;
    snap.difficulty = difficulty >= 0 ? difficulty : spec.rating_class;
    snap.rating_class = spec.rating_class;
    snap.declared_class_mask = effective_declared_mask(spec);
    snap.directory = spec.directory;
    snap.assets = assets;

    uint32_t pins = 0;
    for (const auto& [_, p] : active_pins_) {
        if (p.song_id == spec.song_id) ++pins;
    }
    snap.pinned_count = pins;

    const int32_t rc = snap.difficulty;
    const std::string base_vpath = "songs/" + spec.song_id + "/";
    const std::string aff_file = resolve_aff_for_rc(spec, rc);
    const std::string audio_file = resolve_audio_for_rc(spec, rc, false);
    const std::string preview_file = resolve_audio_for_rc(spec, rc, true);
    const std::string jacket_file = resolve_jacket_for_rc(spec, rc, false);
    const std::string small_jacket_file = resolve_jacket_for_rc(spec, rc, true);
    const std::string bg_file = resolve_bg_for_rc(spec, rc);

    snap.aff_path = join_host_path(spec.directory, aff_file);
    snap.aff_vfs_path = base_vpath + std::to_string(std::clamp(rc, 0, 4)) + ".aff";
    snap.audio_path = join_host_path(spec.directory, audio_file);
    snap.audio_vfs_path = spec.audio_files.contains(rc)
                              ? (base_vpath + std::to_string(rc) + ".ogg")
                              : (base_vpath + "base.ogg");
    snap.preview_audio_path = join_host_path(spec.directory, preview_file);
    snap.preview_audio_vfs_path = base_vpath + "preview.ogg";
    snap.jacket_path = join_host_path(spec.directory, jacket_file);
    snap.jacket_vfs_path = spec.jacket_files.contains(rc)
                               ? (base_vpath + std::to_string(rc) + ".jpg")
                               : (base_vpath + "base.jpg");
    snap.small_jacket_path = join_host_path(spec.directory, small_jacket_file);
    snap.small_jacket_vfs_path = spec.small_jacket_files.contains(rc)
                                     ? (base_vpath + std::to_string(rc) + "_256.jpg")
                                     : (base_vpath + "base_256.jpg");
    if (!bg_file.empty()) {
        snap.background_path = join_host_path(spec.directory, bg_file);
        const std::string key = spec.background_files.contains(rc)
                                    ? ("custombg_" + spec.song_id + "_" + spec.revision + "_d" + std::to_string(rc))
                                    : ("custombg_" + spec.song_id + "_" + spec.revision);
        snap.background_vfs_path = "img/bg/1080/" + key + ".jpg";
    }
    if (!spec.bg_day_filename.empty()) {
        snap.bg_day_path = join_host_path(spec.directory, spec.bg_day_filename);
    }
    if (!spec.bg_night_filename.empty()) {
        snap.bg_night_path = join_host_path(spec.directory, spec.bg_night_filename);
    }
    return snap;
}

ResolvedSongSnapshot LiveCatalogService::resolve_song_ref(const LogicalSongRef& ref) const {
    ResolvedSongSnapshot out;
    if (ref.song_id.empty()) return out;

    uint64_t current_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        current_rev = revision_;

        // 1. Explicit historical asset_revision lookup in active pinned snapshots
        if (!ref.asset_revision.empty()) {
            for (const auto& [_, pin] : active_pins_) {
                if (pin.song_id == ref.song_id && pin.snapshot.asset_revision == ref.asset_revision &&
                    (ref.provider_mod_id.empty() || pin.snapshot.provider_mod_id == ref.provider_mod_id)) {
                    out = pin.snapshot;
                    return out;
                }
            }
        }

        // 2. Active custom song
        if (auto it = active_songs_.find(ref.song_id); it != active_songs_.end() && it->second) {
            const auto& rec = *it->second;
            const std::string eff_rev = rec.spec.revision.empty()
                                            ? ("r" + std::to_string(rec.catalog_revision))
                                            : rec.spec.revision;
            const bool provider_ok = ref.provider_mod_id.empty() || rec.spec.owner_mod_id == ref.provider_mod_id;
            const bool rev_ok = ref.asset_revision.empty() || eff_rev == ref.asset_revision;
            if (provider_ok && rev_ok) {
                return build_custom_snapshot_locked(
                    rec.spec, ref.difficulty, rec.catalog_revision ? rec.catalog_revision : current_rev,
                    rec.asset_epoch, rec.content_digest, rec.native_state, rec.native_diagnostic,
                    rec.deactivated, rec.assets);
            }
            return out;
        }

        // 3. Pending custom song awaiting native SongDatabase readiness
        for (const auto& pending : restore_queue_) {
            if (pending.spec.song_id != ref.song_id) continue;
            const std::string eff_rev = pending.spec.revision.empty()
                                            ? ("r" + std::to_string(pending.catalog_revision))
                                            : pending.spec.revision;
            const bool provider_ok = ref.provider_mod_id.empty() || pending.spec.owner_mod_id == ref.provider_mod_id;
            const bool rev_ok = ref.asset_revision.empty() || eff_rev == ref.asset_revision;
            if (provider_ok && rev_ok) {
                return build_custom_snapshot_locked(
                    pending.spec, ref.difficulty, pending.catalog_revision ? pending.catalog_revision : current_rev,
                    pending.asset_epoch, pending.content_digest,
                    CatalogNativeApplyState::Pending, "native_pending", false, pending.assets);
            }
            return out;
        }
    }

    // 4. Fallback to CatalogService (official songs or static CustomChartService songs)
    if (!catalog_) return out;
    const auto song = catalog_->get_song(ref.song_id);
    if (!song) return out;
    if (!ref.provider_mod_id.empty() && !song->is_custom && ref.provider_mod_id != "official") {
        return out;
    }

    const int32_t rc = ref.difficulty >= 0 ? ref.difficulty : 2;
    out.found = true;
    out.origin = song->is_custom ? CatalogSongOrigin::Custom : CatalogSongOrigin::Official;
    out.song_id = song->id;
    out.provider_mod_id = song->is_custom ? "custom_chart" : "official";
    out.pack_id = song->pack_id;
    out.catalog_revision = std::max(current_rev, catalog_->catalog_revision());
    out.asset_revision = song->is_custom ? ("static_" + std::to_string(out.catalog_revision)) : "official";
    out.asset_epoch = out.catalog_revision;
    out.native_state = song->is_custom ? CatalogNativeApplyState::Pending
                                       : CatalogNativeApplyState::NotApplicable;
    out.native_diagnostic = song->is_custom ? "static_custom_chart" : "official_catalog";
    out.playable = !song->is_custom;
    out.difficulty = rc;
    out.rating_class = rc;
    uint32_t mask = 0;
    for (const auto& d : song->difficulties) {
        if (d.rating_class >= 0 && d.rating_class <= 4) mask |= (1u << static_cast<uint32_t>(d.rating_class));
    }
    out.declared_class_mask = mask;
    out.aff_vfs_path = catalog_->get_chart_path(song->id, rc);
    out.audio_vfs_path = catalog_->get_audio_path(song->id, rc);
    out.preview_audio_vfs_path = "songs/" + song->id + "/preview.ogg";
    out.jacket_vfs_path = catalog_->get_jacket_path(song->id, rc);
    out.small_jacket_vfs_path = out.jacket_vfs_path;
    if (auto bg = catalog_->resolve_bg_path(song->id, rc)) {
        out.background_vfs_path = *bg;
    }

    // Resolve host paths via VFS when overlaid
    if (vfs_) {
        if (auto r = vfs_->resolve(out.aff_vfs_path)) out.aff_path = r->host_path;
        if (auto r = vfs_->resolve(out.audio_vfs_path)) out.audio_path = r->host_path;
        if (auto r = vfs_->resolve(out.preview_audio_vfs_path)) out.preview_audio_path = r->host_path;
        if (auto r = vfs_->resolve(out.jacket_vfs_path)) out.jacket_path = r->host_path;
        if (!out.background_vfs_path.empty()) {
            if (auto r = vfs_->resolve(out.background_vfs_path)) out.background_path = r->host_path;
        }
    }
    if (out.aff_path.empty()) out.aff_path = out.aff_vfs_path;
    if (out.audio_path.empty()) out.audio_path = out.audio_vfs_path;
    if (out.preview_audio_path.empty()) out.preview_audio_path = out.preview_audio_vfs_path;
    if (out.jacket_path.empty()) out.jacket_path = out.jacket_vfs_path;
    if (out.small_jacket_path.empty()) out.small_jacket_path = out.small_jacket_vfs_path;
    if (out.background_path.empty()) out.background_path = out.background_vfs_path;

    {
        std::lock_guard lock(data_mutex_);
        for (const auto& [_, p] : active_pins_) {
            if (p.song_id == ref.song_id) ++out.pinned_count;
        }
    }
    return out;
}

void LiveCatalogService::store_publish_receipt_locked(const CatalogPublishReceipt& receipt) {
    if (receipt.receipt_id == 0) return;
    const bool is_new = !publish_receipts_.contains(receipt.receipt_id);
    publish_receipts_[receipt.receipt_id] = receipt;
    if (is_new) {
        receipt_order_.push_back(receipt.receipt_id);
        while (receipt_order_.size() > kMaxRetainedReceipts) {
            const uint64_t oldest = receipt_order_.front();
            receipt_order_.pop_front();
            publish_receipts_.erase(oldest);
        }
    }
}

void LiveCatalogService::update_publish_receipt_native_locked(uint64_t receipt_id,
                                                              std::string_view song_id,
                                                              CatalogNativeApplyState state,
                                                              std::string_view diagnostic,
                                                              std::string_view error) {
    if (receipt_id == 0) return;
    auto it = publish_receipts_.find(receipt_id);
    if (it == publish_receipts_.end()) return;
    auto& rec = it->second;
    for (auto& item : rec.items) {
        if (item.song_id == song_id) {
            item.native_state = state;
            item.playable = (state == CatalogNativeApplyState::Applied);
            if (state == CatalogNativeApplyState::Applied) {
                item.stage = CatalogPublishStage::NativeApplied;
            } else if (state == CatalogNativeApplyState::Failed) {
                item.stage = CatalogPublishStage::NativeFailed;
            } else if (state == CatalogNativeApplyState::Pending) {
                item.stage = CatalogPublishStage::NativePending;
            }
            if (!diagnostic.empty()) item.diagnostic_code.assign(diagnostic);
            if (!error.empty()) item.error.assign(error);
        }
    }
    rec.native_pending_count = 0;
    rec.native_applied_count = 0;
    rec.native_failed_count = 0;
    for (const auto& item : rec.items) {
        if (!item.committed && !item.idempotent_reuse) continue;
        if (item.native_state == CatalogNativeApplyState::Pending) ++rec.native_pending_count;
        else if (item.native_state == CatalogNativeApplyState::Applied) ++rec.native_applied_count;
        else if (item.native_state == CatalogNativeApplyState::Failed) ++rec.native_failed_count;
    }
    if (rec.native_failed_count > 0) {
        rec.native_state = CatalogNativeApplyState::Failed;
        rec.stage = CatalogPublishStage::NativeFailed;
        rec.playable = false;
        rec.diagnostic_code = "native_failed";
    } else if (rec.native_pending_count > 0) {
        rec.native_state = CatalogNativeApplyState::Pending;
        rec.stage = CatalogPublishStage::NativePending;
        rec.playable = false;
        rec.diagnostic_code = "native_pending";
    } else if (rec.native_applied_count > 0) {
        rec.native_state = CatalogNativeApplyState::Applied;
        rec.stage = CatalogPublishStage::NativeApplied;
        rec.playable = true;
        rec.diagnostic_code = "native_applied";
    }
}

std::optional<CatalogPublishReceipt> LiveCatalogService::get_publish_receipt(uint64_t receipt_id) const {
    std::lock_guard lock(data_mutex_);
    auto it = publish_receipts_.find(receipt_id);
    if (it == publish_receipts_.end()) return std::nullopt;
    return it->second;
}

CatalogPublishReceipt LiveCatalogService::publish_songs_batch(std::string_view owner_mod_id,
                                                              const std::vector<LiveSongSpec>& specs,
                                                              const CatalogPublishOptions& opts) {
    CatalogPublishReceipt receipt;
    std::string ignored;
    (void)run_on_gl_thread([&](std::string*) {
        receipt = publish_songs_batch_gl(owner_mod_id, specs, opts);
        return true;
    }, &ignored);
    return receipt;
}

CatalogPublishReceipt LiveCatalogService::publish_songs_batch_gl(std::string_view owner_mod_id,
                                                                 const std::vector<LiveSongSpec>& specs,
                                                                 const CatalogPublishOptions& opts) {
    CatalogPublishReceipt receipt;
    receipt.owner_mod_id = std::string(owner_mod_id);
    receipt.atomic_batch = opts.atomic_batch;

    {
        std::lock_guard lock(data_mutex_);
        receipt.receipt_id = next_receipt_id_++;
        receipt.previous_catalog_revision = revision_;
        receipt.catalog_revision = revision_;
    }

    if (specs.empty()) {
        receipt.ok = true;
        receipt.stage = CatalogPublishStage::Committed;
        receipt.diagnostic_code = "empty_batch";
        std::lock_guard lock(data_mutex_);
        store_publish_receipt_locked(receipt);
        return receipt;
    }

    if (!owner_mod_id.empty() && !track_owner(owner_mod_id)) {
        receipt.ok = false;
        receipt.stage = CatalogPublishStage::PreflightFailed;
        receipt.diagnostic_code = "unauthorized_owner";
        receipt.error = "Caller mod activation is inactive or unauthorized";
        std::lock_guard lock(data_mutex_);
        store_publish_receipt_locked(receipt);
        return receipt;
    }

    if (opts.expected_catalog_revision && *opts.expected_catalog_revision != receipt.previous_catalog_revision) {
        receipt.ok = false;
        receipt.stage = CatalogPublishStage::PreflightFailed;
        receipt.diagnostic_code = "expected_revision_mismatch";
        receipt.error = "Expected catalog revision " + std::to_string(*opts.expected_catalog_revision) +
                        " does not match current revision " + std::to_string(receipt.previous_catalog_revision);
        std::lock_guard lock(data_mutex_);
        store_publish_receipt_locked(receipt);
        return receipt;
    }

    struct PreparedItem {
        size_t receipt_index = 0;
        LiveSongSpec spec;
        std::string digest;
        std::vector<CatalogAssetEntry> assets;
        bool is_update = false;
        bool idempotent = false;
        fs::path staged_tmp_dir;
        fs::path committed_dir;
    };

    std::vector<PreparedItem> prepared;
    prepared.reserve(specs.size());
    receipt.items.resize(specs.size());

    std::set<std::string> batch_seen_ids;
    bool any_preflight_failure = false;

    // Stages 1 & 2: Parse/Normalize + Dependency/Conflict/Asset Preflight
    for (size_t i = 0; i < specs.size(); ++i) {
        LiveSongSpec spec = specs[i];
        if (spec.owner_mod_id.empty()) spec.owner_mod_id = std::string(owner_mod_id);
        if (core::current_owner()) spec.activation = core::current_owner();

        auto& item_rcpt = receipt.items[i];
        item_rcpt.song_id = spec.song_id;
        item_rcpt.provider_mod_id = spec.owner_mod_id;
        item_rcpt.asset_revision = spec.revision;

        auto fail_item = [&](std::string diag, std::string msg) {
            item_rcpt.stage = CatalogPublishStage::PreflightFailed;
            item_rcpt.rejected = true;
            item_rcpt.diagnostic_code = std::move(diag);
            item_rcpt.error = std::move(msg);
            ++receipt.failed_count;
            any_preflight_failure = true;
        };

        if (!is_valid_custom_song_id(spec.song_id)) {
            fail_item("invalid_song_id", "Invalid custom song_id '" + spec.song_id + "'");
            continue;
        }
        if (spec.pack_id.empty()) {
            fail_item("invalid_pack_id", "pack_id is required");
            continue;
        }
        if (!batch_seen_ids.insert(spec.song_id).second) {
            fail_item("duplicate_in_batch", "Duplicate song_id '" + spec.song_id + "' in publish batch");
            continue;
        }
        if (is_official_song_id(spec.song_id)) {
            fail_item("official_id_collision",
                      "Refused official song ID collision '" + spec.song_id + "'");
            continue;
        }
        if (spec.rating_class < 0 || spec.rating_class > 4) {
            fail_item("invalid_rating_class", "rating_class must be in range 0..4");
            continue;
        }

        // Stage 1: parser extensions + 3.3 lenient JSON normalization
        std::string working_json = spec.song_json;
        std::string norm_err;
        if (!run_parser_ext_json("song", "live_publish", spec.song_id, spec.owner_mod_id, working_json, &norm_err)) {
            fail_item("parser_ext_rejected", norm_err.empty() ? "Song parser extension rejected payload" : norm_err);
            continue;
        }
        auto normalized = normalize_live_song_json(working_json, spec.song_id, spec.pack_id, &norm_err);
        if (!normalized) {
            fail_item("invalid_song_json", norm_err.empty() ? "Invalid song JSON" : norm_err);
            continue;
        }
        spec.song_json = std::move(*normalized);
        item_rcpt.stage = CatalogPublishStage::Parsed;

        // Stage 2: Asset inspection & support report
        auto assets = inspect_song_assets(spec, /*check_disk=*/opts.verify_assets || !spec.directory.empty());
        item_rcpt.assets = assets;
        if (opts.verify_assets) {
            bool asset_bad = false;
            std::string asset_err;
            std::string asset_diag;
            for (const auto& a : assets) {
                if (a.status == CatalogAssetSupportStatus::RequiredMissing) {
                    asset_bad = true;
                    asset_diag = "required_asset_missing";
                    asset_err = "Missing required " + a.purpose + " asset: " + a.relative_path;
                    break;
                }
                if (a.required && a.status == CatalogAssetSupportStatus::UnsupportedFormat) {
                    asset_bad = true;
                    asset_diag = "unsupported_asset_format";
                    asset_err = "Unsupported required " + a.purpose + " format: " + a.relative_path;
                    break;
                }
            }
            if (asset_bad) {
                fail_item(std::move(asset_diag), std::move(asset_err));
                continue;
            }
        }

        const std::string digest = compute_song_content_digest(spec);
        item_rcpt.content_digest = digest;

        // Check existing ownership, idempotency, and same-revision-different-content conflict
        bool exists = false;
        bool is_idempotent = false;
        bool conflict = false;
        std::string conflict_diag;
        std::string conflict_err;
        CatalogNativeApplyState existing_native = CatalogNativeApplyState::Pending;
        uint64_t existing_cat_rev = 0;
        std::string existing_diag;

        {
            std::lock_guard lock(data_mutex_);
            auto check_existing = [&](const LiveSongSpec& ex_spec,
                                      const std::string& ex_digest,
                                      uint64_t ex_cat_rev,
                                      CatalogNativeApplyState ex_native,
                                      const std::string& ex_diag) {
                exists = true;
                existing_cat_rev = ex_cat_rev;
                existing_native = ex_native;
                existing_diag = ex_diag;
                const bool same_provider =
                    (!core::current_owner() || core::same_owner(ex_spec.activation)) &&
                    (ex_spec.owner_mod_id == spec.owner_mod_id);
                if (!same_provider) {
                    conflict = true;
                    conflict_diag = "owner_conflict";
                    conflict_err = "Song '" + spec.song_id + "' is owned by another mod '" + ex_spec.owner_mod_id + "'";
                    return;
                }
                const std::string ex_rev = ex_spec.revision;
                if (!spec.revision.empty() && !ex_rev.empty() && spec.revision == ex_rev) {
                    if (digest == ex_digest) {
                        is_idempotent = true;
                    } else {
                        conflict = true;
                        conflict_diag = "same_revision_content_mismatch";
                        conflict_err = "Same revision '" + spec.revision +
                                       "' with different content for song '" + spec.song_id + "'";
                    }
                }
            };

            if (auto ait = active_songs_.find(spec.song_id); ait != active_songs_.end() && ait->second) {
                check_existing(ait->second->spec, ait->second->content_digest,
                               ait->second->catalog_revision, ait->second->native_state,
                               ait->second->native_diagnostic);
            } else {
                for (const auto& p : restore_queue_) {
                    if (p.spec.song_id == spec.song_id) {
                        check_existing(p.spec, p.content_digest, p.catalog_revision,
                                       CatalogNativeApplyState::Pending, "native_pending");
                        break;
                    }
                }
            }
        }

        if (conflict) {
            fail_item(std::move(conflict_diag), std::move(conflict_err));
            continue;
        }
        if (is_idempotent) {
            item_rcpt.idempotent_reuse = true;
            item_rcpt.committed = true;
            item_rcpt.catalog_revision = existing_cat_rev;
            item_rcpt.native_state = existing_native;
            item_rcpt.playable = (existing_native == CatalogNativeApplyState::Applied);
            item_rcpt.stage = item_rcpt.playable ? CatalogPublishStage::NativeApplied
                                                 : CatalogPublishStage::NativePending;
            item_rcpt.diagnostic_code = "idempotent_reuse";
            ++receipt.idempotent_count;
            if (item_rcpt.native_state == CatalogNativeApplyState::Applied) ++receipt.native_applied_count;
            else if (item_rcpt.native_state == CatalogNativeApplyState::Pending) ++receipt.native_pending_count;
            else if (item_rcpt.native_state == CatalogNativeApplyState::Failed) ++receipt.native_failed_count;
            continue;
        }

        PreparedItem prep;
        prep.receipt_index = i;
        prep.spec = std::move(spec);
        prep.digest = digest;
        prep.assets = std::move(assets);
        prep.is_update = exists;
        prepared.push_back(std::move(prep));
    }

    // Atomic batch aborts before Stage 3 / Stage 4 if ANY item failed preflight!
    if (opts.atomic_batch && any_preflight_failure) {
        receipt.ok = false;
        receipt.stage = CatalogPublishStage::PreflightFailed;
        receipt.diagnostic_code = "atomic_preflight_failed";
        for (const auto& it : receipt.items) {
            if (it.rejected && !it.error.empty()) {
                receipt.error = it.song_id + ": " + it.error;
                receipt.diagnostic_code = it.diagnostic_code;
                break;
            }
        }
        std::lock_guard lock(data_mutex_);
        store_publish_receipt_locked(receipt);
        return receipt;
    }

    // Pure idempotent batch (nothing new to stage/commit)
    if (prepared.empty()) {
        receipt.ok = (receipt.failed_count == 0);
        receipt.stage = receipt.native_applied_count > 0 ? CatalogPublishStage::NativeApplied
                                                         : CatalogPublishStage::NativePending;
        receipt.native_state = receipt.native_applied_count > 0 && receipt.native_pending_count == 0
                                   ? CatalogNativeApplyState::Applied
                                   : (receipt.native_pending_count > 0 ? CatalogNativeApplyState::Pending
                                                                       : CatalogNativeApplyState::NotApplicable);
        receipt.playable = (receipt.native_state == CatalogNativeApplyState::Applied);
        receipt.diagnostic_code = receipt.idempotent_count > 0 ? "idempotent_reuse" : "preflight_failed";
        std::lock_guard lock(data_mutex_);
        store_publish_receipt_locked(receipt);
        return receipt;
    }

    // Stage 3: Isolated File Staging (never visible until Stage 4 commit!)
    std::string stage_root;
    {
        std::lock_guard lock(data_mutex_);
        stage_root = staging_root_;
    }
    bool stage_failed = false;
    if (opts.stage_files && !stage_root.empty()) {
        const fs::path stage_root_fs = core::path_from_utf8(stage_root);
        std::error_code ec;
        fs::create_directories(stage_root_fs, ec);
        for (auto& prep : prepared) {
            if (prep.spec.directory.empty()) continue;
            const std::string token = std::to_string(receipt.receipt_id) + "_" + prep.spec.song_id;
            prep.staged_tmp_dir = stage_root_fs / core::path_from_utf8(".staging_" + token);
            std::string st_err;
            if (!stage_directory_copy(core::path_from_utf8(prep.spec.directory), prep.staged_tmp_dir, &st_err)) {
                auto& irc = receipt.items[prep.receipt_index];
                irc.stage = CatalogPublishStage::RolledBack;
                irc.rejected = true;
                irc.diagnostic_code = "stage_failed";
                irc.error = st_err;
                ++receipt.failed_count;
                stage_failed = true;
                fs::remove_all(prep.staged_tmp_dir, ec);
                prep.staged_tmp_dir.clear();
                if (opts.atomic_batch) break;
            } else {
                receipt.items[prep.receipt_index].stage = CatalogPublishStage::Staged;
            }
        }
        if (stage_failed && opts.atomic_batch) {
            for (const auto& prep : prepared) {
                if (!prep.staged_tmp_dir.empty()) {
                    fs::remove_all(prep.staged_tmp_dir, ec);
                }
            }
            receipt.ok = false;
            receipt.stage = CatalogPublishStage::RolledBack;
            receipt.diagnostic_code = "stage_failed";
            receipt.error = "File staging failed; uncommitted staging cleaned up";
            std::lock_guard lock(data_mutex_);
            store_publish_receipt_locked(receipt);
            return receipt;
        }
        // Filter out failed items in partial-success mode
        if (stage_failed) {
            std::erase_if(prepared, [&](const PreparedItem& p) {
                return receipt.items[p.receipt_index].rejected;
            });
        }
    }

    if (prepared.empty()) {
        receipt.ok = false;
        receipt.stage = CatalogPublishStage::RolledBack;
        receipt.diagnostic_code = "stage_failed";
        std::lock_guard lock(data_mutex_);
        store_publish_receipt_locked(receipt);
        return receipt;
    }

    // Stage 4 & Stage 5: Atomic Catalog Commit (single monotonic catalog_revision) + Decoupled Native Apply
    std::vector<LiveSongSpec> to_insert;
    std::vector<PreparedItem*> insert_items;
    std::vector<PreparedItem*> update_items;

    const uint64_t planned_rev = receipt.previous_catalog_revision + 1;
    std::error_code ec;
    for (auto& prep : prepared) {
        if (!prep.staged_tmp_dir.empty()) {
            const std::string rev_tag = prep.spec.revision.empty()
                                            ? ("r" + std::to_string(planned_rev))
                                            : prep.spec.revision;
            const fs::path final_dir = core::path_from_utf8(stage_root) /
                                       core::path_from_utf8("committed_" + prep.spec.song_id + "_" +
                                                            std::to_string(planned_rev) + "_" + rev_tag);
            fs::remove_all(final_dir, ec);
            ec.clear();
            fs::rename(prep.staged_tmp_dir, final_dir, ec);
            if (!ec) {
                prep.committed_dir = final_dir;
                prep.spec.directory = core::path_to_utf8(final_dir);
                prep.assets = inspect_song_assets(prep.spec, true);
                prep.digest = compute_song_content_digest(prep.spec);
                receipt.items[prep.receipt_index].assets = prep.assets;
                receipt.items[prep.receipt_index].content_digest = prep.digest;
            }
        }
        if (prep.spec.revision.empty()) {
            prep.spec.revision = "r" + std::to_string(planned_rev);
            receipt.items[prep.receipt_index].asset_revision = prep.spec.revision;
        }
        if (prep.is_update) {
            update_items.push_back(&prep);
        } else {
            to_insert.push_back(prep.spec);
            insert_items.push_back(&prep);
        }
    }

    std::vector<std::string> committed_song_ids;
    std::vector<std::string> committed_pack_ids;
    std::map<std::string, std::string> committed_asset_revs;
    bool covers_changed = false;

    if (catalog_) catalog_->begin_live_batch();
    {
        live_catalog_detail::ScopedLiveParserFlags tx_guard(/*skip_hooks=*/true, /*skip_notify=*/false,
                                                            /*in_transaction=*/true);

        if (!to_insert.empty()) {
            const auto bres = hot_register_songs_gl(to_insert, false);
            for (auto* prep : insert_items) {
                auto& irc = receipt.items[prep->receipt_index];
                const auto f_it = std::find_if(bres.failed.begin(), bres.failed.end(),
                                               [&](const auto& kv) { return kv.first == prep->spec.song_id; });
                if (f_it != bres.failed.end()) {
                    irc.rejected = true;
                    irc.stage = CatalogPublishStage::NativeFailed;
                    irc.native_state = CatalogNativeApplyState::Failed;
                    irc.diagnostic_code = "commit_failed";
                    irc.error = f_it->second;
                    ++receipt.failed_count;
                } else {
                    irc.committed = true;
                    ++receipt.committed_count;
                    committed_song_ids.push_back(prep->spec.song_id);
                    committed_asset_revs[prep->spec.song_id] = prep->spec.revision;
                    if (std::find(committed_pack_ids.begin(), committed_pack_ids.end(), prep->spec.pack_id) ==
                        committed_pack_ids.end()) {
                        committed_pack_ids.push_back(prep->spec.pack_id);
                    }
                    if (!prep->spec.jacket_filename.empty() || !prep->spec.background_filename.empty()) {
                        covers_changed = true;
                    }
                }
            }
        }

        for (auto* prep : update_items) {
            LiveSongUpdateSpec upd;
            upd.owner_mod_id = prep->spec.owner_mod_id;
            upd.song_id = prep->spec.song_id;
            upd.pack_id = prep->spec.pack_id;
            upd.song_json = prep->spec.song_json;
            upd.directory = prep->spec.directory;
            upd.aff_filename = prep->spec.aff_filename;
            upd.jacket_filename = prep->spec.jacket_filename;
            upd.small_jacket_filename = prep->spec.small_jacket_filename;
            upd.audio_filename = prep->spec.audio_filename;
            upd.preview_audio_filename = prep->spec.preview_audio_filename;
            upd.background_filename = prep->spec.background_filename;
            upd.aff_files = prep->spec.aff_files;
            upd.jacket_files = prep->spec.jacket_files;
            upd.small_jacket_files = prep->spec.small_jacket_files;
            upd.audio_files = prep->spec.audio_files;
            upd.background_files = prep->spec.background_files;
            upd.revision = prep->spec.revision;
            upd.rating_class = prep->spec.rating_class;
            upd.declared_class_mask = prep->spec.declared_class_mask;
            upd.keep_local_scores = prep->spec.keep_local_scores;

            std::string uerr;
            auto& irc = receipt.items[prep->receipt_index];
            if (!hot_update_song_gl(upd, &uerr)) {
                irc.rejected = true;
                irc.stage = CatalogPublishStage::NativeFailed;
                irc.native_state = CatalogNativeApplyState::Failed;
                irc.diagnostic_code = "update_failed";
                irc.error = uerr;
                ++receipt.failed_count;
            } else {
                irc.committed = true;
                ++receipt.committed_count;
                committed_song_ids.push_back(prep->spec.song_id);
                committed_asset_revs[prep->spec.song_id] = prep->spec.revision;
                if (std::find(committed_pack_ids.begin(), committed_pack_ids.end(), prep->spec.pack_id) ==
                    committed_pack_ids.end()) {
                    committed_pack_ids.push_back(prep->spec.pack_id);
                }
                covers_changed = true;
            }
        }
    }

    // Stamp single monotonic catalog_revision and link receipt_id to active/pending records
    uint64_t final_rev = receipt.previous_catalog_revision;
    {
        std::lock_guard lock(data_mutex_);
        if (!committed_song_ids.empty()) {
            final_rev = bump_revision_locked();
        }
        receipt.catalog_revision = final_rev;

        for (auto* prep : insert_items) {
            auto& irc = receipt.items[prep->receipt_index];
            if (!irc.committed) continue;
            irc.catalog_revision = final_rev;
            if (auto ait = active_songs_.find(prep->spec.song_id); ait != active_songs_.end() && ait->second) {
                ait->second->catalog_revision = final_rev;
                ait->second->asset_epoch = next_asset_epoch_++;
                ait->second->content_digest = prep->digest;
                ait->second->assets = prep->assets;
                const bool native_ok = hooks_installed_ && ait->second->native_song != nullptr;
                ait->second->native_state = native_ok ? CatalogNativeApplyState::Applied
                                                      : CatalogNativeApplyState::Pending;
                ait->second->native_diagnostic = native_ok ? "native_applied" : "native_pending";
                irc.native_state = ait->second->native_state;
                irc.playable = native_ok;
                irc.stage = native_ok ? CatalogPublishStage::NativeApplied : CatalogPublishStage::NativePending;
                irc.diagnostic_code = ait->second->native_diagnostic;
            } else {
                for (auto& pq : restore_queue_) {
                    if (pq.spec.song_id == prep->spec.song_id) {
                        pq.catalog_revision = final_rev;
                        pq.asset_epoch = next_asset_epoch_++;
                        pq.content_digest = prep->digest;
                        pq.assets = prep->assets;
                        pq.receipt_id = receipt.receipt_id;
                        break;
                    }
                }
                irc.native_state = CatalogNativeApplyState::Pending;
                irc.playable = false;
                irc.stage = CatalogPublishStage::NativePending;
                irc.diagnostic_code = "native_pending";
            }
            if (irc.native_state == CatalogNativeApplyState::Applied) ++receipt.native_applied_count;
            else if (irc.native_state == CatalogNativeApplyState::Pending) ++receipt.native_pending_count;
            else if (irc.native_state == CatalogNativeApplyState::Failed) ++receipt.native_failed_count;
        }

        for (auto* prep : update_items) {
            auto& irc = receipt.items[prep->receipt_index];
            if (!irc.committed) continue;
            irc.catalog_revision = final_rev;
            if (auto ait = active_songs_.find(prep->spec.song_id); ait != active_songs_.end() && ait->second) {
                ait->second->catalog_revision = final_rev;
                ait->second->asset_epoch = next_asset_epoch_++;
                ait->second->content_digest = prep->digest;
                ait->second->assets = prep->assets;
                const bool native_ok = hooks_installed_ && ait->second->native_song != nullptr;
                ait->second->native_state = native_ok ? CatalogNativeApplyState::Applied
                                                      : CatalogNativeApplyState::Pending;
                ait->second->native_diagnostic = native_ok ? "native_applied" : "native_pending";
                irc.native_state = ait->second->native_state;
                irc.playable = native_ok;
                irc.stage = native_ok ? CatalogPublishStage::NativeApplied : CatalogPublishStage::NativePending;
                irc.diagnostic_code = ait->second->native_diagnostic;
            }
            if (irc.native_state == CatalogNativeApplyState::Applied) ++receipt.native_applied_count;
            else if (irc.native_state == CatalogNativeApplyState::Pending) ++receipt.native_pending_count;
            else if (irc.native_state == CatalogNativeApplyState::Failed) ++receipt.native_failed_count;
        }

        receipt.ok = (receipt.failed_count == 0) || (!opts.atomic_batch && (receipt.committed_count + receipt.idempotent_count) > 0);
        if (receipt.native_failed_count > 0) {
            receipt.native_state = CatalogNativeApplyState::Failed;
            receipt.stage = CatalogPublishStage::NativeFailed;
            receipt.playable = false;
            receipt.diagnostic_code = "native_failed";
        } else if (receipt.native_pending_count > 0) {
            receipt.native_state = CatalogNativeApplyState::Pending;
            receipt.stage = CatalogPublishStage::NativePending;
            receipt.playable = false;
            receipt.diagnostic_code = receipt.failed_count > 0 ? "partial_native_pending" : "native_pending";
        } else if (receipt.native_applied_count > 0) {
            receipt.native_state = CatalogNativeApplyState::Applied;
            receipt.stage = CatalogPublishStage::NativeApplied;
            receipt.playable = true;
            receipt.diagnostic_code = receipt.failed_count > 0 ? "partial_native_applied" : "native_applied";
        } else {
            receipt.native_state = CatalogNativeApplyState::NotApplicable;
            receipt.stage = receipt.ok ? CatalogPublishStage::Committed : CatalogPublishStage::PreflightFailed;
            receipt.playable = false;
            if (receipt.diagnostic_code.empty()) receipt.diagnostic_code = receipt.ok ? "ok" : "failed";
        }
        store_publish_receipt_locked(receipt);
    }

    if (catalog_) catalog_->end_live_batch(final_rev);
    if (!committed_song_ids.empty()) {
        if (covers_changed) notify_pack_cover_changed();
        notify_catalog_changed(CatalogInvalidation{
            .revision = final_rev,
            .song_ids = std::move(committed_song_ids),
            .pack_ids = std::move(committed_pack_ids),
            .song_asset_revisions = std::move(committed_asset_revs),
            .metadata = true,
            .covers = covers_changed,
            .assets = true,
            .song_select = true,
        });
    }
    return receipt;
}

uint64_t LiveCatalogService::on_revision_changed(std::string owner_mod_id, RevisionChangedCallback cb) {
    if (!owner_mod_id.empty() && !track_owner(owner_mod_id)) return 0;
    if (!cb) return 0;
    std::lock_guard lock(listeners_mutex_);
    const uint64_t h = next_listener_handle_++;
    revision_listeners_.push_back(RevisionListener{
        h, std::move(owner_mod_id), core::owned_callback(std::move(cb))});
    return h;
}

bool LiveCatalogService::unregister_revision_changed(uint64_t handle) {
    if (handle == 0) return false;
    std::lock_guard lock(listeners_mutex_);
    const auto before = revision_listeners_.size();
    revision_listeners_.erase(
        std::remove_if(revision_listeners_.begin(), revision_listeners_.end(),
                       [handle](const RevisionListener& l) {
                           return (!core::current_owner() || core::same_owner(l.activation)) && l.handle == handle;
                       }),
        revision_listeners_.end());
    return revision_listeners_.size() != before;
}

uint64_t LiveCatalogService::pin_song_snapshot(const SongSnapshotPinRequest& req,
                                               ResolvedSongSnapshot* out_snapshot) {
    if (req.song_id.empty()) return 0;
    if (!req.owner_mod_id.empty() && !track_owner(req.owner_mod_id)) return 0;

    LogicalSongRef lref;
    lref.song_id = req.song_id;
    lref.difficulty = req.difficulty;
    ResolvedSongSnapshot snap = resolve_song_ref(lref);
    if (!snap.found) return 0;

    uint64_t handle = 0;
    {
        std::lock_guard lock(data_mutex_);
        handle = next_pin_handle_++;
        ActiveSongPin pin;
        pin.handle = handle;
        pin.owner_mod_id = req.owner_mod_id;
        pin.activation = core::current_owner();
        pin.song_id = req.song_id;
        pin.difficulty = req.difficulty;
        pin.run_id = req.run_id;
        pin.scene_generation = req.scene_generation;
        pin.chart_revision = req.chart_revision;
        snap.pinned_count += 1;
        pin.snapshot = snap;
        pin.pinned_directory = normalize_path_key(snap.directory);
        active_pins_.emplace(handle, std::move(pin));
    }
    if (out_snapshot) *out_snapshot = std::move(snap);
    return handle;
}

bool LiveCatalogService::release_song_snapshot(uint64_t pin_handle) {
    if (pin_handle == 0) return false;
    bool released = false;
    {
        std::lock_guard lock(data_mutex_);
        auto it = active_pins_.find(pin_handle);
        if (it == active_pins_.end()) return false;
        active_pins_.erase(it);
        released = true;
    }
    if (released) {
        (void)reclaim_retired_resources();
    }
    return released;
}

void LiveCatalogService::unmount_or_defer_song_vfs(std::string_view song_id,
                                                   std::string_view asset_revision,
                                                   std::string_view directory,
                                                   uint64_t retired_rev,
                                                   bool delete_directory,
                                                   std::string_view confined_delete_root) {
    bool pinned = false;
    {
        std::lock_guard lock(data_mutex_);
        pinned = has_active_pins_for_song_locked(song_id) ||
                 (!directory.empty() && is_path_pinned_locked(directory));
        if (pinned) {
            DeferredRetiredSong def;
            def.song_id = std::string(song_id);
            def.asset_revision = std::string(asset_revision);
            def.retired_at_revision = retired_rev;
            def.directory = std::string(directory);
            def.unmount_live_vfs = true;
            def.delete_directory = delete_directory;
            def.confined_delete_root = std::string(confined_delete_root);
            deferred_retired_songs_.push_back(std::move(def));
        }
    }
    if (pinned) {
        return; // Keep VFS mounts & disk files alive for active gameplay run(s) until pin release!
    }
    unmount_song_vfs(song_id);
    if (delete_directory && !directory.empty() && !confined_delete_root.empty()) {
        const fs::path dir_fs = core::path_from_utf8(directory);
        const fs::path root_fs = core::path_from_utf8(confined_delete_root);
        if (path_strictly_inside(dir_fs, root_fs)) {
            std::error_code ec;
            fs::remove_all(dir_fs, ec);
        }
    }
}

void LiveCatalogService::reclaim_retired_indices_locked(CatalogReclaimReport& report,
                                                        bool force_when_unpinned) {
    if (retired_indices_.empty()) {
        report.remaining_retired_index_bytes = retired_index_bytes_;
        return;
    }
    if (!active_pins_.empty()) {
        report.remaining_retired_index_bytes = retired_index_bytes_;
        return;
    }
    bool live_view_active = false;
    {
        std::lock_guard vlock(view_mutex_);
        live_view_active = (active_song_select_scene_ != nullptr && last_view_.self != nullptr);
    }
    const uint64_t cur_frame = frame_counter_.load(std::memory_order_relaxed);
    std::vector<std::unique_ptr<RetiredIndices, RetiredIndicesDeleter>> kept;
    for (auto& idx : retired_indices_) {
        if (!idx) continue;
        const bool quiescent = !live_view_active ||
                               (cur_frame >= idx->retired_at_frame + 120);
        if (!quiescent && !force_when_unpinned) {
            kept.push_back(std::move(idx));
            continue;
        }
        // Only invoke verified host tree destroyers for native trees if resolved;
        // synthetic/host retired buffers have null roots and release immediately.
        if (idx->has_native_trees && hooks_installed_) {
            if (native_helpers_.songs_by_id_destroy && idx->indices.ids.root) {
                reinterpret_cast<void (*)(void*, void*)>(native_helpers_.songs_by_id_destroy)(
                    &idx->indices.ids, idx->indices.ids.root);
                idx->indices.ids.root = nullptr;
            }
            if (native_helpers_.songs_by_idx_destroy && idx->indices.numbers.root) {
                reinterpret_cast<void (*)(void*, void*)>(native_helpers_.songs_by_idx_destroy)(
                    &idx->indices.numbers, idx->indices.numbers.root);
                idx->indices.numbers.root = nullptr;
            }
        }
        report.reclaimed_index_buffers += 1;
        report.reclaimed_index_bytes += idx->approx_bytes;
        if (retired_index_bytes_ >= idx->approx_bytes) {
            retired_index_bytes_ -= idx->approx_bytes;
        } else {
            retired_index_bytes_ = 0;
        }
    }
    retired_indices_ = std::move(kept);
    report.remaining_retired_index_bytes = retired_index_bytes_;
}

CatalogReclaimReport LiveCatalogService::reclaim_retired_resources() {
    CatalogReclaimReport report;
    std::vector<DeferredRetiredSong> ready_to_reclaim;
    std::vector<LiveSongSpec> specs_to_remount;
    {
        std::lock_guard lock(data_mutex_);
        std::vector<DeferredRetiredSong> still_pinned;
        for (auto& def : deferred_retired_songs_) {
            const bool song_pinned = has_active_pins_for_song_locked(def.song_id);
            const bool dir_pinned = !def.directory.empty() && is_path_pinned_locked(def.directory);
            if (song_pinned || dir_pinned) {
                still_pinned.push_back(std::move(def));
                continue;
            }
            // Do not unmount VFS if the same song_id has since been re-registered;
            // if a mid-run update deferred VFS remount, schedule remount to the active revision!
            if (auto ait = active_songs_.find(def.song_id); ait != active_songs_.end() && ait->second) {
                def.unmount_live_vfs = false;
                if (def.remount_active_vfs) {
                    specs_to_remount.push_back(ait->second->spec);
                }
                const std::string active_dir = normalize_path_key(ait->second->spec.directory);
                if (!def.directory.empty() && paths_overlap_or_equal(normalize_path_key(def.directory), active_dir)) {
                    def.delete_directory = false;
                }
            }
            ready_to_reclaim.push_back(std::move(def));
        }
        deferred_retired_songs_ = std::move(still_pinned);
        report.deferred_pinned_snapshots = static_cast<uint32_t>(deferred_retired_songs_.size());
        reclaim_retired_indices_locked(report, /*force_when_unpinned=*/false);
    }

    for (const auto& spec : specs_to_remount) {
        unmount_song_vfs(spec.song_id);
        mount_song_vfs(spec);
    }

    for (const auto& item : ready_to_reclaim) {
        if (item.unmount_live_vfs) {
            unmount_song_vfs(item.song_id);
        }
        report.reclaimed_snapshots += 1;
        if (item.delete_directory && !item.directory.empty() && !item.confined_delete_root.empty()) {
            const fs::path dir_fs = core::path_from_utf8(item.directory);
            const fs::path root_fs = core::path_from_utf8(item.confined_delete_root);
            if (path_strictly_inside(dir_fs, root_fs)) {
                std::error_code ec;
                if (fs::exists(dir_fs, ec)) {
                    fs::remove_all(dir_fs, ec);
                    if (!ec) report.reclaimed_dirs += 1;
                }
            }
        }
    }

    if (asset_store_) {
        report.reclaimed_dirs += asset_store_->reclaim_deferred_deletes();
    }
    return report;
}

bool LiveCatalogService::delete_song(std::string_view owner_mod_id,
                                     std::string_view song_id,
                                     bool delete_assets,
                                     std::string_view confined_root,
                                     std::string* out_error) {
    return run_on_gl_thread([&](std::string* err) {
        return delete_song_gl(owner_mod_id, song_id, delete_assets, confined_root, err);
    }, out_error);
}

bool LiveCatalogService::delete_song_gl(std::string_view owner_mod_id,
                                        std::string_view song_id,
                                        bool delete_assets,
                                        std::string_view confined_root,
                                        std::string* out_error) {
    if (song_id.empty()) {
        if (out_error) *out_error = "song_id is required";
        return false;
    }
    if (is_official_song_id(song_id)) {
        if (out_error) *out_error = "Refused deleting official song";
        return false;
    }

    std::string dir;
    std::string asset_rev;
    bool found_active = false;
    {
        std::lock_guard lock(data_mutex_);
        auto it = active_songs_.find(std::string(song_id));
        if (it != active_songs_.end() && it->second) {
            if (!owner_mod_id.empty() && !it->second->spec.owner_mod_id.empty() &&
                it->second->spec.owner_mod_id != owner_mod_id) {
                if (out_error) *out_error = "Song '" + std::string(song_id) + "' belongs to another mod";
                return false;
            }
            dir = it->second->spec.directory;
            asset_rev = it->second->spec.revision;
            found_active = true;
        }
    }

    if (!found_active) {
        if (out_error) *out_error = "Song '" + std::string(song_id) + "' is not registered";
        return false;
    }

    // Unregister from live catalog (already defers VFS unmount if pinned!)
    std::string uerr;
    if (!hot_unregister_song_gl(song_id, &uerr)) {
        if (out_error) *out_error = uerr;
        return false;
    }

    if (delete_assets && !dir.empty() && !confined_root.empty()) {
        const uint64_t rev = catalog_revision();
        bool pinned = false;
        {
            std::lock_guard lock(data_mutex_);
            pinned = has_active_pins_for_song_locked(song_id) || is_path_pinned_locked(dir);
            if (pinned) {
                bool updated_existing = false;
                for (auto& def : deferred_retired_songs_) {
                    if (def.song_id == song_id && normalize_path_key(def.directory) == normalize_path_key(dir)) {
                        def.delete_directory = true;
                        def.confined_delete_root = std::string(confined_root);
                        updated_existing = true;
                        break;
                    }
                }
                if (!updated_existing) {
                    deferred_retired_songs_.push_back(DeferredRetiredSong{
                        .song_id = std::string(song_id),
                        .asset_revision = asset_rev,
                        .retired_at_revision = rev,
                        .directory = dir,
                        .unmount_live_vfs = false,
                        .delete_directory = true,
                        .confined_delete_root = std::string(confined_root),
                    });
                }
            }
        }
        if (!pinned) {
            const fs::path dir_fs = core::path_from_utf8(dir);
            const fs::path root_fs = core::path_from_utf8(confined_root);
            if (path_strictly_inside(dir_fs, root_fs)) {
                std::error_code ec;
                fs::remove_all(dir_fs, ec);
            }
        }
    }
    return true;
}

void LiveCatalogService::record_retired_index_bytes_for_test(uint64_t approx_bytes) {
    std::lock_guard lock(data_mutex_);
    auto entry = std::unique_ptr<RetiredIndices, RetiredIndicesDeleter>(new RetiredIndices());
    entry->approx_bytes = approx_bytes;
    entry->retired_at_revision = revision_;
    entry->retired_at_frame = frame_counter_.load(std::memory_order_relaxed);
    entry->has_native_trees = false;
    retired_index_bytes_ += approx_bytes;
    retired_indices_.push_back(std::move(entry));
}

} // namespace ark::runtime
