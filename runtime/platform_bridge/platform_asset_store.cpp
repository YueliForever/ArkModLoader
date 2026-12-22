// PlatformBridgeService — Responsibility 1: File Authorization, Storage Adapter & Revisioned Asset Store.
#include "platform_bridge/detail/platform_bridge_internal.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "data/atomic_document_store.hpp"
#include "data/zip_archive.hpp"

namespace ark::runtime {

namespace {

namespace fs = std::filesystem;
using platform_internal::next_platform_bridge_seq;
using platform_internal::path_is_inside_root;

bool can_access_store(std::string_view ns) noexcept {
    const auto& token = core::current_owner();
    return !token || (token->permits(ARK_CAP_FILE_IMPORT) && (token->mod_id == ns || core::is_manager()));
}

struct AssetInput {
    std::string rel;
    fs::path src;
    std::string digest{};
};

struct UnpublishedDirectory {
    fs::path path;
    ~UnpublishedDirectory() {
        if (path.empty()) return;
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

// Full imports and single-file patches share one writer. Digest the exact
// bytes copied to a private directory so the revision identifies its content.
std::optional<AssetStoreRecord> publish_assets(
    const std::string& store_root, std::string_view ns, std::string_view item_id,
    std::vector<AssetInput> files, std::string* out_error, const AsyncRequest& request = {}) {
    using Bridge = PlatformBridgeService;
    auto fail = [&](std::string_view message) -> std::optional<AssetStoreRecord> {
        if (out_error) *out_error = message;
        return std::nullopt;
    };
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.rel < b.rel; });
    std::error_code ec;
    const auto root = fs::weakly_canonical(core::path_from_utf8(store_root), ec);
    if (ec || root.empty()) return fail("Invalid asset store root");
    const auto item = root / core::path_from_utf8(ns) / core::path_from_utf8(item_id);
    if (!path_is_inside_root(item, root)) return fail("Store path escapes store_root");
    fs::create_directories(item, ec);
    if (ec) return fail("Cannot create store item directory");

    const auto tmp = item / (".incoming_" + std::to_string(next_platform_bridge_seq()));
    if (!fs::create_directory(tmp, ec)) return fail("Cannot create private asset directory");
    UnpublishedDirectory cleanup{tmp};
    std::ostringstream manifest;
    std::vector<uint8_t> buffer(65536);
    uint64_t total = 0;
    for (auto& file : files) {
        if (request && !request.live()) return fail("Asset import cancelled");
        const auto dst = tmp / core::path_from_utf8(file.rel);
        fs::create_directories(dst.parent_path(), ec);
        if (ec || fs::exists(dst, ec) || ec) return fail("Conflicting asset path: " + file.rel);
        const auto st = fs::symlink_status(file.src, ec);
        if (ec || !fs::is_regular_file(st)) return fail("Invalid source file: " + file.rel);
        std::ifstream in(file.src, std::ios::binary);
        std::ofstream out(dst, std::ios::binary);
        if (!in || !out) return fail("Cannot open asset file: " + file.rel);
        core::crypto::Sha256 digest;
        uint64_t size = 0;
        while (in) {
            if (request && !request.live()) return fail("Asset import cancelled");
            in.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
            const auto count = static_cast<size_t>(in.gcount());
            if (size == 0 && Bridge::has_blocked_binary_magic(buffer.data(), count))
                return fail("Blocked executable binary payload: " + file.rel);
            if (count == 0) break;
            out.write(reinterpret_cast<const char*>(buffer.data()), in.gcount());
            if (!out) return fail("Cannot write asset file: " + file.rel);
            digest.update(buffer.data(), count);
            size += count;
        }
        out.close();
        if (in.bad() || !out) return fail("Incomplete asset copy: " + file.rel);
        total += size;
        file.digest = digest.final_hex();
        manifest << file.digest << "  " << size << "  " << file.rel << '\n';
    }
    const auto contents = manifest.str();
    const auto sha = Bridge::sha256_bytes(contents.data(), contents.size());
    const auto rev = sha.substr(0, 16);
    const auto live = item / ("rev_" + rev);
    const auto marker = ".ark_manifest.sha256";
    const bool reuse = fs::exists(live, ec);
    if (ec) return fail("Cannot inspect asset revision");
    if (reuse) {
        if (!path_is_inside_root(live, root) || Bridge::sha256_file(core::path_to_utf8(live / marker)) != sha)
            return fail("Conflicting asset revision");
        for (const auto& file : files) {
            if (request && !request.live()) return fail("Asset import cancelled");
            const auto rel = core::path_from_utf8(file.rel);
            if (!path_is_inside_root(live / rel, live) ||
                Bridge::sha256_file(core::path_to_utf8(live / rel)) != file.digest)
                return fail("Existing revision differs: " + file.rel);
        }
    } else {
        std::ofstream out(tmp / marker, std::ios::binary);
        out << contents;
        out.close();
        if (!out) return fail("Cannot write asset manifest");
    }

    std::ostringstream pointer;
    pointer << rev << '\n' << sha << '\n' << files.size() << '\n' << total << '\n';
    AssetStoreRecord record{std::string(ns), std::string(item_id), rev, sha, core::path_to_utf8(live),
                            static_cast<uint32_t>(files.size()), total};
    // Once the final rename sequence begins the host owns its outcome.
    if (request && !request.commit()) return fail("Asset import cancelled");
    if (!reuse) {
        fs::rename(tmp, live, ec);
        if (ec) return fail("Cannot publish asset revision");
        cleanup.path.clear();
    }
    if (!data::atomic_write_file(item / "current.rev", pointer.str(), out_error)) return std::nullopt;
    return record;
}

std::optional<AssetStoreRecord> import_assets(
    const std::string& store_root, std::string_view ns, std::string_view item_id,
    const std::string& staged_dir, std::string* out_error, const AsyncRequest& request = {}) {
    auto fail = [&](std::string_view message) -> std::optional<AssetStoreRecord> {
        if (out_error) *out_error = message;
        return std::nullopt;
    };
    std::error_code ec;
    const fs::path source = fs::canonical(core::path_from_utf8(staged_dir), ec);
    if (ec || !fs::is_directory(source, ec)) return fail("Invalid staged directory");
    std::vector<AssetInput> files;
    for (fs::recursive_directory_iterator it(source, ec), end; !ec && it != end; it.increment(ec)) {
        if (request && !request.live()) return fail("Asset import cancelled");
        if (it.depth() > 10) return fail("Staged directory exceeds max depth");
        const auto st = it->symlink_status(ec);
        if (ec || fs::is_symlink(st)) return fail("Symlinks are forbidden in staged assets");
        if (!fs::is_regular_file(st)) continue;
        if (files.size() >= 4096) return fail("Staged asset exceeds 4096 file limit");
        const auto rel = core::path_to_generic_utf8(it->path().lexically_relative(source));
        if (rel == ".ark_manifest.sha256" || !PlatformBridgeService::is_safe_relative_entry_path(rel) ||
            PlatformBridgeService::is_blocked_executable_filename(rel))
            return fail("Blocked or unsafe file in staged assets: " + rel);
        files.push_back({rel, it->path()});
    }
    if (ec || files.empty()) return fail("Cannot read regular files from staged directory");
    return publish_assets(store_root, ns, item_id, std::move(files), out_error, request);
}

} // namespace

// A store item has one writer from admission through publication. Readers keep
// seeing the previous current.rev while the next revision is prepared.
struct PlatformBridgeService::StoreWrite {
    PlatformBridgeService* service = nullptr;
    std::string key;
    ~StoreWrite() {
        if (!service) return;
        std::lock_guard lock(service->writers_mutex_);
        service->store_writers_.erase(key);
    }
};

bool PlatformBridgeService::is_valid_store_token(std::string_view token) noexcept {
    if (token.empty() || token.size() > 96) return false;
    for (unsigned char c : token) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    if (token == "." || token == ".." || token.find("..") != std::string_view::npos) return false;
    return true;
}

bool PlatformBridgeService::is_safe_relative_entry_path(std::string_view rel_path) noexcept {
    return SecureZipExtractor::is_safe_relative_entry_path(rel_path);
}

bool PlatformBridgeService::is_blocked_executable_filename(std::string_view name) noexcept {
    return SecureZipExtractor::is_blocked_executable_filename(name);
}

bool PlatformBridgeService::has_blocked_binary_magic(const uint8_t* data, size_t len) noexcept {
    return SecureZipExtractor::has_blocked_binary_magic(data, len);
}

std::string PlatformBridgeService::sha256_bytes(const void* data, size_t len) {
    return core::crypto::sha256_hex(data, len);
}

std::optional<std::string> PlatformBridgeService::sha256_file(const std::string& path, std::string* out_error) {
    return core::crypto::sha256_file(path, out_error);
}

ZipExtractResult PlatformBridgeService::extract_zip_secure(const std::string& zip_path,
                                                           const std::string& dest_dir) {
    const auto r = SecureZipExtractor::extract(zip_path, dest_dir);
    return ZipExtractResult{r.ok, r.file_count, r.total_bytes, r.error};
}

ZipExtractResult PlatformBridgeService::extract_zip_secure(const std::string& zip_path,
                                                           const std::string& dest_dir,
                                                           uint32_t max_entries) {
    ZipExtractOptions opts;
    if (max_entries > 0) {
        opts.max_entries = std::clamp<uint32_t>(max_entries, 1u, 32768u);
    }
    const auto r = SecureZipExtractor::extract(zip_path, dest_dir, opts);
    return ZipExtractResult{r.ok, r.file_count, r.total_bytes, r.error};
}

ZipExtractResult PlatformBridgeService::create_zip_secure(const std::string& src_dir,
                                                          const std::string& zip_path) {
    if (src_dir.empty() || zip_path.empty() ||
        src_dir.find('\0') != std::string::npos || zip_path.find('\0') != std::string::npos) {
        return ZipExtractResult{false, 0, 0, "Invalid source directory or destination ZIP path"};
    }
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(core::path_from_utf8(src_dir), ec);
    if (ec || !fs::is_directory(root, ec)) {
        return ZipExtractResult{false, 0, 0, "Source directory does not exist"};
    }
    std::vector<ZipWriteEntry> entries;
    std::string rejected_reason;
    const auto collect = SecureZipWriter::collect_directory_entries_checked(
        root, "", entries,
        [&](std::string_view rel_posix) -> bool {
            if (!is_safe_relative_entry_path(rel_posix)) {
                if (rejected_reason.empty()) rejected_reason = "Unsafe relative path: " + std::string(rel_posix);
                return false;
            }
            if (is_blocked_executable_filename(rel_posix)) {
                if (rejected_reason.empty()) rejected_reason = "Blocked executable file in archive: " + std::string(rel_posix);
                return false;
            }
            return true;
        });
    if (!rejected_reason.empty()) {
        return ZipExtractResult{false, 0, 0, rejected_reason};
    }
    if (!collect.ok) {
        const std::string msg = collect.errors.empty() ? "Failed to enumerate archive directory" : collect.errors.front();
        return ZipExtractResult{false, 0, 0, msg};
    }
    if (entries.empty()) {
        return ZipExtractResult{false, 0, 0, "Source directory contains no regular files to archive"};
    }
    for (const auto& entry : entries) {
        if (entry.is_inline) continue;
        std::ifstream probe(entry.source_file, std::ios::binary);
        if (!probe) {
            return ZipExtractResult{false, 0, 0, "Cannot read file for archiving: " + entry.archive_path};
        }
        uint8_t head[16]{};
        probe.read(reinterpret_cast<char*>(head), sizeof(head));
        const size_t n = static_cast<size_t>(probe.gcount());
        if (n > 0 && has_blocked_binary_magic(head, n)) {
            return ZipExtractResult{false, 0, 0, "Blocked executable binary payload: " + entry.archive_path};
        }
    }
    const auto wr = SecureZipWriter::create_from_entries(zip_path, entries);
    return ZipExtractResult{wr.ok, wr.file_count, wr.total_bytes, wr.error};
}

bool PlatformBridgeService::copy_import_file(const std::string& src_path,
                                             const std::string& dst_path,
                                             std::string* out_error, const AsyncRequest& request) const {
    constexpr uint64_t kMaxImportCopyBytes = 256ull * 1024ull * 1024ull;
    auto fail = [&](std::string_view msg) {
        if (out_error) *out_error = msg;
        return false;
    };
    if (src_path.empty() || dst_path.empty() ||
        src_path.find('\0') != std::string::npos || dst_path.find('\0') != std::string::npos) {
        return fail("Invalid source or destination path");
    }
    const fs::path src_fs = core::path_from_utf8(src_path);
    const fs::path dst_fs = core::path_from_utf8(dst_path);
    const std::string src_name = core::path_to_generic_utf8(src_fs.filename());
    const std::string dst_name = core::path_to_generic_utf8(dst_fs.filename());
    if (src_name.empty() || dst_name.empty() ||
        is_blocked_executable_filename(src_name) || is_blocked_executable_filename(dst_name)) {
        return fail("Blocked executable filename in import copy");
    }

    std::error_code ec;
    const auto src_st = fs::symlink_status(src_fs, ec);
    if (ec || fs::is_symlink(src_st) || !fs::is_regular_file(src_st)) {
        return fail("Source file unavailable or symlink");
    }
    const uint64_t src_size = fs::file_size(src_fs, ec);
    if (ec || src_size > kMaxImportCopyBytes) {
        return fail("Source file exceeds 256 MiB import copy limit");
    }

    const auto dst_st = fs::symlink_status(dst_fs, ec);
    if (!ec && fs::exists(dst_st)) {
        if (fs::is_symlink(dst_st) || fs::is_directory(dst_st)) {
            return fail("Destination path must not be a symlink or directory");
        }
        std::error_code eq_ec;
        if (fs::equivalent(src_fs, dst_fs, eq_ec) && !eq_ec) {
            return true;
        }
    }

    std::ifstream ifs(src_fs, std::ios::binary);
    if (!ifs.is_open()) {
        return fail("Failed to open source file");
    }
    uint8_t head[4]{};
    ifs.read(reinterpret_cast<char*>(head), 4);
    const auto head_got = static_cast<size_t>(ifs.gcount());
    if (has_blocked_binary_magic(head, head_got)) {
        return fail("Blocked executable binary magic");
    }
    ifs.clear();
    ifs.seekg(0, std::ios::beg);

    ec.clear();
    if (dst_fs.has_parent_path()) {
        fs::create_directories(dst_fs.parent_path(), ec);
        if (ec) return fail("Failed to create destination parent directories");
    }

    const fs::path tmp_fs = core::path_from_utf8(
        dst_path + ".ark_copy_" + std::to_string(next_platform_bridge_seq()) + ".tmp");
    {
        std::ofstream ofs(tmp_fs, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return fail("Failed to create temporary destination file");
        }
        std::vector<char> buf(65536);
        while (ifs) {
            if (request && !request.live()) break;
            ifs.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            const auto got = ifs.gcount();
            if (got > 0) {
                ofs.write(buf.data(), got);
                if (!ofs) {
                    ofs.close();
                    fs::remove(tmp_fs, ec);
                    return fail("Write error during import file copy");
                }
            }
        }
        if (ifs.bad()) {
            ofs.close();
            fs::remove(tmp_fs, ec);
            return fail("Read error during import file copy");
        }
        ofs.flush();
        if (!ofs) {
            ofs.close();
            fs::remove(tmp_fs, ec);
            return fail("Flush error during import file copy");
        }
    }

    if (request && !request.commit()) {
        fs::remove(tmp_fs, ec);
        return fail("Import copy cancelled");
    }
    ec.clear();
    fs::rename(tmp_fs, dst_fs, ec);
    if (ec) {
        std::error_code cp_ec;
        fs::copy_file(tmp_fs, dst_fs, fs::copy_options::overwrite_existing, cp_ec);
        std::error_code rm_ec;
        fs::remove(tmp_fs, rm_ec);
        if (cp_ec) {
            return fail("Failed to finalize copied file: " + cp_ec.message());
        }
    }
    return true;
}

std::shared_ptr<PlatformBridgeService::StoreWrite> PlatformBridgeService::begin_store_write(
    std::string_view ns, std::string_view item_id, std::string* out_error) {
    if (!can_access_store(ns) || !is_valid_store_token(ns) || !is_valid_store_token(item_id) || store_root_.empty()) {
        if (out_error) *out_error = "Invalid asset store namespace, item_id, or root";
        return {};
    }
    // Store tokens are ASCII. Fold case to serialize aliases on case-insensitive filesystems.
    std::string key = std::string(ns) + "/" + std::string(item_id);
    for (char& c : key) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    auto writer = std::make_shared<StoreWrite>();
    writer->key = std::move(key);
    std::lock_guard lock(writers_mutex_);
    if (!store_writers_.insert(writer->key).second) {
        if (out_error) *out_error = "Asset store item busy";
        return {};
    }
    writer->service = this;
    return writer;
}

std::optional<AssetStoreRecord> PlatformBridgeService::store_commit(
    std::string_view ns, std::string_view item_id, const std::string& staged_dir, std::string* out_error) {
    auto writer = begin_store_write(ns, item_id, out_error);
    if (!writer) return std::nullopt;
    return import_assets(store_root_, ns, item_id, staged_dir, out_error);
}

uint64_t PlatformBridgeService::store_commit_async(
    std::string owner, std::string ns, std::string item_id, std::string staged_dir, std::string mod_files_root,
    ImportCallback callback, std::string* out_error) {
    if (staged_dir.empty() || staged_dir.find('\0') != std::string::npos || (!core::is_manager() && owner != ns)) {
        if (out_error) *out_error = "Invalid asset import request";
        return 0;
    }
    auto writer = begin_store_write(ns, item_id, out_error);
    if (!writer) return 0;
    return submit_import(owner, std::move(callback),
        [this, owner, writer = std::move(writer), ns = std::move(ns), item = std::move(item_id),
         dir = std::move(staged_dir), root = std::move(mod_files_root)]
        (const AsyncRequest& request, std::string& error) -> std::any {
            if (!is_confined_import_path(owner, dir, root, true, false)) {
                error = "Staged directory outside import scope";
                return {};
            }
            auto record = import_assets(store_root_, ns, item, dir, &error, request);
            if (record) return std::move(*record);
            return {};
        }, out_error);
}

uint64_t PlatformBridgeService::stage_import_async(
    std::string owner, std::string src, std::string dst, std::optional<uint32_t> zip_limit,
    std::string mod_files_root, ImportCallback callback, std::string* out_error) {
    return submit_import(owner, std::move(callback),
        [this, owner, src = std::move(src), dst = std::move(dst), zip_limit, root = std::move(mod_files_root)]
        (const AsyncRequest& request, std::string& error) -> std::any {
            if (!is_confined_import_path(owner, src, root, true, false) ||
                !is_confined_import_path(owner, dst, root, false, true)) {
                error = "Paths outside import scope";
                return {};
            }
            if (zip_limit) {
                // Extraction can create several entries and has no rollback.
                if (!request.commit()) return {};
                auto result = extract_zip_secure(src, dst, *zip_limit);
                if (result.ok) return result.file_count;
                error = std::move(result.error);
            } else if (copy_import_file(src, dst, &error, request)) {
                return uint32_t{1};
            }
            return {};
        }, out_error);
}

std::optional<AssetStoreRecord> PlatformBridgeService::store_patch_file(std::string_view ns,
                                                                        std::string_view item_id,
                                                                        std::string_view rel_path,
                                                                        const std::string& src_path,
                                                                        std::string* out_error) {
    constexpr uint64_t kMaxPatchFileBytes = 256ull * 1024ull * 1024ull;
    auto fail = [&](std::string_view msg) -> std::optional<AssetStoreRecord> {
        if (out_error) *out_error = msg;
        return std::nullopt;
    };
    auto writer = begin_store_write(ns, item_id, out_error);
    if (!writer) return std::nullopt;
    if (rel_path.empty() || rel_path == ".ark_manifest.sha256" ||
        !is_safe_relative_entry_path(rel_path) || is_blocked_executable_filename(rel_path)) {
        return fail("Blocked or unsafe relative target path");
    }
    const auto cur = store_get(ns, item_id);
    if (!cur) {
        return fail("Asset store item not found");
    }

    std::error_code ec;
    const fs::path store_root_fs = core::path_from_utf8(store_root_);
    const fs::path canon_store = fs::canonical(store_root_fs, ec);
    if (ec) return fail("Cannot canonicalize store root");
    const fs::path cur_root_fs = fs::canonical(core::path_from_utf8(cur->root_dir), ec);
    if (ec || !fs::is_directory(cur_root_fs, ec) || !path_is_inside_root(cur_root_fs, canon_store)) {
        return fail("Current asset revision root is invalid");
    }

    const std::string target_rel = core::path_to_generic_utf8(core::path_from_utf8(rel_path).lexically_normal());
    if (target_rel.empty() || target_rel == ".ark_manifest.sha256" ||
        !is_safe_relative_entry_path(target_rel) || is_blocked_executable_filename(target_rel)) {
        return fail("Normalized target path is unsafe");
    }

    std::vector<AssetInput> files;

    std::optional<AssetInput> replacement;
    if (!src_path.empty()) {
        if (src_path.find('\0') != std::string::npos) return fail("Invalid source path");
        const fs::path src_fs = core::path_from_utf8(src_path);
        const std::string src_name = core::path_to_generic_utf8(src_fs.filename());
        if (src_name.empty() || is_blocked_executable_filename(src_name)) {
            return fail("Blocked executable source filename");
        }
        const auto st = fs::symlink_status(src_fs, ec);
        if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) {
            return fail("Replacement source file unavailable or symlink");
        }
        const uint64_t fsz = fs::file_size(src_fs, ec);
        if (ec || fsz > kMaxPatchFileBytes) {
            return fail("Replacement file exceeds 256 MiB limit");
        }
        replacement = AssetInput{target_rel, src_fs};
    }

    for (auto it = fs::recursive_directory_iterator(cur_root_fs, fs::directory_options::none, ec);
         !ec && it != fs::recursive_directory_iterator(); ++it) {
        if (it.depth() > 10) return fail("Asset revision exceeds max depth");
        const auto st = it->symlink_status(ec);
        if (ec || fs::is_symlink(st)) return fail("Symlinks are forbidden in asset store");
        if (!fs::is_regular_file(st)) continue;
        const std::string rel = core::path_to_generic_utf8(fs::relative(it->path(), cur_root_fs, ec));
        if (ec) return fail("Failed computing relative path");
        if (rel == ".ark_manifest.sha256" || rel == target_rel) continue;
        if (!is_safe_relative_entry_path(rel) || is_blocked_executable_filename(rel)) {
            return fail("Unsafe file in existing asset revision: " + rel);
        }
        if (files.size() >= 4096) return fail("Asset exceeds 4096 file limit");
        files.push_back({rel, it->path()});
    }
    if (ec) return fail("Failed scanning current asset revision");

    if (replacement) {
        if (files.size() >= 4096) return fail("Asset exceeds 4096 file limit");
        files.push_back(std::move(*replacement));
    }
    if (files.empty()) {
        return fail("Cannot remove the last file from an asset store item");
    }

    return publish_assets(store_root_, ns, item_id, std::move(files), out_error);
}

std::optional<AssetStoreRecord> PlatformBridgeService::store_get(std::string_view ns,
                                                                 std::string_view item_id) const {
    if (!can_access_store(ns) || !is_valid_store_token(ns) || !is_valid_store_token(item_id) || store_root_.empty()) {
        return std::nullopt;
    }
    const fs::path item_root = core::path_from_utf8(store_root_) / core::path_from_utf8(ns) / core::path_from_utf8(item_id);
    std::ifstream ifs(item_root / "current.rev", std::ios::binary);
    if (!ifs.is_open()) return std::nullopt;

    AssetStoreRecord rec;
    rec.ns = std::string(ns);
    rec.item_id = std::string(item_id);
    std::getline(ifs, rec.revision);
    std::getline(ifs, rec.sha256);
    ifs >> rec.file_count >> rec.total_bytes;
    if (!rec.revision.empty() && rec.revision.back() == '\r') rec.revision.pop_back();
    if (!rec.sha256.empty() && rec.sha256.back() == '\r') rec.sha256.pop_back();
    const auto is_hex = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); };
    if (!ifs || rec.revision.size() != 16 || rec.sha256.size() != 64 || !rec.sha256.starts_with(rec.revision) ||
        !std::all_of(rec.sha256.begin(), rec.sha256.end(), is_hex) ||
        rec.file_count == 0 || rec.file_count > 4096) return std::nullopt;
    const fs::path rev_dir = item_root / ("rev_" + rec.revision);
    std::error_code ec;
    if (!fs::is_directory(rev_dir, ec)) return std::nullopt;
    rec.root_dir = core::path_to_utf8(rev_dir);
    return rec;
}

bool PlatformBridgeService::store_verify(std::string_view ns, std::string_view item_id,
                                         std::string* out_error) const {
    const auto fail = [&](std::string_view message) {
        if (out_error) *out_error = message;
        return false;
    };
    const auto record = store_get(ns, item_id);
    if (!record) return fail("Asset revision is unavailable");
    const fs::path root = core::path_from_utf8(record->root_dir);
    std::error_code ec;
    const auto canonical_root = fs::canonical(root, ec);
    const auto canonical_store = fs::canonical(core::path_from_utf8(store_root_), ec);
    if (ec || !path_is_inside_root(canonical_root, canonical_store)) return fail("Invalid asset revision root");
    const auto manifest_path = root / ".ark_manifest.sha256";
    const auto manifest_size = fs::file_size(manifest_path, ec);
    if (ec || manifest_size > 16 * 1024 * 1024) return fail("Invalid asset manifest size");
    std::ifstream in(manifest_path, std::ios::binary);
    std::string manifest(static_cast<size_t>(manifest_size), '\0');
    if (!in || !in.read(manifest.data(), static_cast<std::streamsize>(manifest.size())) ||
        sha256_bytes(manifest.data(), manifest.size()) != record->sha256) return fail("Asset manifest checksum failed");

    std::istringstream rows(manifest);
    std::string line;
    uint32_t count = 0;
    uint64_t total = 0;
    while (std::getline(rows, line)) {
        constexpr size_t kSizeStart = 66;
        const auto separator = line.find("  ", kSizeStart);
        if (line.size() < kSizeStart || line.compare(64, 2, "  ") != 0 || separator == std::string::npos) {
            return fail("Invalid asset manifest entry");
        }
        const std::string_view rel(line.data() + separator + 2, line.size() - separator - 2);
        if (!is_safe_relative_entry_path(rel) || is_blocked_executable_filename(rel)) return fail("Invalid asset name");
        const fs::path path = root / core::path_from_utf8(rel);
        if (!path_is_inside_root(path, canonical_root)) return fail("Asset escapes revision root");
        const auto size = fs::file_size(path, ec);
        if (ec || std::to_string(size) != std::string_view(line).substr(kSizeStart, separator - kSizeStart) ||
            size > UINT64_MAX - total) return fail("Asset size mismatch: " + std::string(rel));
        const auto sha = sha256_file(core::path_to_utf8(path));
        if (!sha || *sha != std::string_view(line).substr(0, 64)) return fail("Asset checksum failed: " + std::string(rel));
        ++count;
        total += size;
    }
    if (count != record->file_count || total != record->total_bytes) return fail("Asset manifest totals mismatch");
    return true;
}

std::vector<AssetStoreRecord> PlatformBridgeService::store_list(std::string_view ns) const {
    std::vector<AssetStoreRecord> out;
    if (!can_access_store(ns) || !is_valid_store_token(ns) || store_root_.empty()) return out;
    std::error_code ec;
    const fs::path ns_dir = core::path_from_utf8(store_root_) / core::path_from_utf8(ns);
    if (!fs::is_directory(ns_dir, ec)) return out;
    for (const auto& ent : fs::directory_iterator(ns_dir, ec)) {
        if (ec || !ent.is_directory()) continue;
        const std::string item_id = core::path_to_utf8(ent.path().filename());
        if (auto rec = store_get(ns, item_id)) {
            out.push_back(std::move(*rec));
        }
    }
    std::sort(out.begin(), out.end(),
              [](const AssetStoreRecord& a, const AssetStoreRecord& b) { return a.item_id < b.item_id; });
    return out;
}

bool PlatformBridgeService::is_store_path_pinned(const std::string& path) const {
    PathPinGuardFn guard;
    {
        std::lock_guard lock(pin_guard_mutex_);
        guard = path_pin_guard_;
    }
    return guard ? guard(path) : false;
}

void PlatformBridgeService::set_path_pin_guard(PathPinGuardFn guard) {
    std::lock_guard lock(pin_guard_mutex_);
    path_pin_guard_ = std::move(guard);
}

uint32_t PlatformBridgeService::sweep_uncommitted_staging() {
    uint32_t swept = 0;
    std::error_code ec;
    auto is_uncommitted_name = [](std::string_view name) noexcept {
        return name.rfind(".incoming_", 0) == 0 ||
               name.rfind(".staging_", 0) == 0 ||
               name.rfind(".tmp_", 0) == 0 ||
               (name.size() > 8 && name.ends_with(".rev.tmp"));
    };

    auto sweep_root = [&](const std::string& raw_root, int max_depth) {
        if (raw_root.empty()) return;
        const fs::path root_fs = core::path_from_utf8(raw_root);
        if (!fs::is_directory(root_fs, ec)) return;
        const fs::path canon_root = fs::weakly_canonical(root_fs, ec);
        if (ec) return;

        std::vector<std::pair<fs::path, int>> stack;
        stack.emplace_back(root_fs, 0);
        while (!stack.empty()) {
            auto [dir, depth] = std::move(stack.back());
            stack.pop_back();
            for (const auto& ent : fs::directory_iterator(dir, ec)) {
                if (ec) {
                    ec.clear();
                    break;
                }
                const fs::path p = ent.path();
                const std::string name = core::path_to_utf8(p.filename());
                if (is_uncommitted_name(name)) {
                    if (path_is_inside_root(p, canon_root)) {
                        fs::remove_all(p, ec);
                        if (!ec) ++swept;
                        ec.clear();
                    }
                    continue;
                }
                if (depth < max_depth && ent.is_directory(ec)) {
                    if (name.rfind("rev_", 0) == 0) continue;
                    stack.emplace_back(p, depth + 1);
                }
                ec.clear();
            }
        }
    };

    sweep_root(store_root_, 3);
    if (!staging_root_.empty() && staging_root_ != store_root_) {
        sweep_root(staging_root_, 1);
    }
    return swept;
}

uint32_t PlatformBridgeService::reclaim_deferred_deletes() {
    std::vector<std::string> candidates;
    {
        std::lock_guard lock(pin_guard_mutex_);
        candidates.assign(deferred_reclaim_dirs_.begin(), deferred_reclaim_dirs_.end());
    }
    if (candidates.empty() || store_root_.empty()) return 0;

    std::error_code ec;
    const fs::path store_root_fs = core::path_from_utf8(store_root_);
    const fs::path canon_store = fs::weakly_canonical(store_root_fs, ec);
    if (ec) return 0;

    uint32_t reclaimed = 0;
    std::vector<std::string> done;
    for (const auto& raw : candidates) {
        if (is_store_path_pinned(raw)) continue;
        const fs::path p = core::path_from_utf8(raw);
        if (!fs::exists(p, ec)) {
            done.push_back(raw);
            continue;
        }
        if (!path_is_inside_root(p, canon_store)) {
            done.push_back(raw);
            continue;
        }
        fs::remove_all(p, ec);
        if (!ec) {
            ++reclaimed;
            done.push_back(raw);
            const fs::path parent = p.parent_path();
            if (parent != store_root_fs && path_is_inside_root(parent, canon_store) &&
                !fs::exists(parent / "current.rev", ec) && fs::is_directory(parent, ec) &&
                fs::is_empty(parent, ec)) {
                fs::remove(parent, ec);
            }
        }
        ec.clear();
    }
    if (!done.empty()) {
        std::lock_guard lock(pin_guard_mutex_);
        for (const auto& d : done) deferred_reclaim_dirs_.erase(d);
    }
    return reclaimed;
}

uint32_t PlatformBridgeService::pending_deferred_delete_count() const {
    std::lock_guard lock(pin_guard_mutex_);
    return static_cast<uint32_t>(deferred_reclaim_dirs_.size());
}

bool PlatformBridgeService::store_delete(std::string_view ns, std::string_view item_id, std::string* out_error) {
    auto writer = begin_store_write(ns, item_id, out_error);
    if (!writer) return false;
    std::error_code ec;
    const fs::path store_root_fs = core::path_from_utf8(store_root_);
    const fs::path canon_store = fs::weakly_canonical(store_root_fs, ec);
    const fs::path item_root = store_root_fs / core::path_from_utf8(ns) / core::path_from_utf8(item_id);
    if (!path_is_inside_root(item_root, canon_store)) {
        if (out_error) *out_error = "Store path escapes store_root";
        return false;
    }
    if (!fs::exists(item_root, ec)) return true;

    bool any_pinned = false;
    if (fs::is_directory(item_root, ec)) {
        for (const auto& ent : fs::directory_iterator(item_root, ec)) {
            if (ec) break;
            if (!ent.is_directory()) continue;
            const std::string pstr = core::path_to_utf8(ent.path());
            if (is_store_path_pinned(pstr)) {
                any_pinned = true;
                std::lock_guard lock(pin_guard_mutex_);
                deferred_reclaim_dirs_.insert(pstr);
            }
        }
    }
    if (!any_pinned && is_store_path_pinned(core::path_to_utf8(item_root))) {
        any_pinned = true;
        std::lock_guard lock(pin_guard_mutex_);
        deferred_reclaim_dirs_.insert(core::path_to_utf8(item_root));
    }

    if (any_pinned) {
        fs::remove(item_root / "current.rev", ec);
        ec.clear();
        for (const auto& ent : fs::directory_iterator(item_root, ec)) {
            if (ec) break;
            const std::string pstr = core::path_to_utf8(ent.path());
            if (is_store_path_pinned(pstr)) continue;
            fs::remove_all(ent.path(), ec);
            ec.clear();
        }
        return true;
    }

    fs::remove_all(item_root, ec);
    if (ec) {
        if (out_error) *out_error = ec.message();
        return false;
    }
    return true;
}

uint32_t PlatformBridgeService::store_gc(std::string_view ns, std::string_view item_id) {
    auto writer = begin_store_write(ns, item_id, nullptr);
    if (!writer) return 0;
    const auto cur = store_get(ns, item_id);
    if (!cur) return 0;
    const std::string keep_name = "rev_" + cur->revision;
    const fs::path item_root = core::path_from_utf8(store_root_) / core::path_from_utf8(ns) / core::path_from_utf8(item_id);
    std::error_code ec;
    uint32_t removed = 0;
    for (const auto& ent : fs::directory_iterator(item_root, ec)) {
        if (ec || !ent.is_directory()) continue;
        const std::string name = core::path_to_utf8(ent.path().filename());
        if (name.rfind("rev_", 0) == 0 && name != keep_name) {
            const std::string pstr = core::path_to_utf8(ent.path());
            if (is_store_path_pinned(pstr)) {
                std::lock_guard lock(pin_guard_mutex_);
                deferred_reclaim_dirs_.insert(pstr);
                continue;
            }
            fs::remove_all(ent.path(), ec);
            if (!ec) ++removed;
        }
    }
    return removed;
}

uint64_t PlatformBridgeService::pick_directory(std::string owner_mod_id, PickerCallback cb) {
    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.pick_directory;
        req_id = begin_request_locked(owner_mod_id, cb, ARK_CAP_FILE_IMPORT, bool(fn)).id();
        if (!req_id) return 0;
    }
    if (fn) {
        fn(req_id);
    } else {
        post_picker_result(req_id, false, "", "UNSUPPORTED: directory picker backend unavailable on this host");
    }
    return req_id;
}

uint64_t PlatformBridgeService::pick_file(std::string owner_mod_id,
                                          const std::string& mime_type,
                                          PickerCallback cb) {
    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.pick_file;
        req_id = begin_request_locked(owner_mod_id, cb, ARK_CAP_FILE_IMPORT, bool(fn)).id();
        if (!req_id) return 0;
    }
    if (fn) {
        fn(req_id, mime_type);
    } else {
        post_picker_result(req_id, false, "", "UNSUPPORTED: file picker backend unavailable on this host");
    }
    return req_id;
}

uint64_t PlatformBridgeService::export_file_to_directory(std::string owner_mod_id,
                                                         const std::string& src_path,
                                                         const std::string& suggested_name,
                                                         const std::string& mime_type,
                                                         PickerCallback cb) {
    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        const auto& owner = core::current_owner();
        const auto required = owner && owner->backend == core::Backend::Native
            ? ARK_CAP_PLATFORM_UI : ARK_CAP_FILE_IMPORT;
        req_id = begin_request_locked(owner_mod_id, cb, required, false).id();
        if (!req_id) return 0;
        fn = jni_.export_file_to_directory;
    }
    if (src_path.empty() || src_path.find('\0') != std::string::npos) {
        post_picker_result(req_id, false, "", "Source file path is empty or invalid");
        return req_id;
    }
    std::error_code ec;
    const fs::path src_fs = core::path_from_utf8(src_path);
    if (!fs::is_regular_file(src_fs, ec) || ec) {
        post_picker_result(req_id, false, "", "Source file to export does not exist");
        return req_id;
    }
    std::string clean_name = suggested_name;
    if (clean_name.empty()) {
        clean_name = core::path_to_utf8(src_fs.filename());
    }
    for (char& c : clean_name) {
        if (c == '/' || c == '\\' || c == ':' || c == '\r' || c == '\n' || c == '\t' || c == '\0') {
            c = '_';
        }
    }
    if (clean_name.empty() || clean_name == "." || clean_name == "..") {
        clean_name = "ark_export.dat";
    }
    const std::string effective_mime = mime_type.empty() ? std::string("application/octet-stream") : mime_type;
    if (fn) {
        auto request = pending_request<PickerCallback>(req_id);
        if (!request.commit()) return req_id;
        request.await_confirmation();
        fn(req_id, src_path, clean_name, effective_mime);
    } else {
        post_picker_result(req_id, false, "", "UNSUPPORTED: directory export picker unavailable on this host");
    }
    return req_id;
}

void PlatformBridgeService::post_picker_result(uint64_t req_id, bool ok, std::string staged_path, std::string error) {
    auto request = pending_request<PickerCallback>(req_id);
    if (request) request.complete(ok ? RequestPhase::Succeeded : RequestPhase::Failed,
                                  std::move(error), std::move(staged_path));
}

bool PlatformBridgeService::is_confined_import_path(std::string_view active_mod_id,
                                                    std::string_view raw_path,
                                                    std::string_view mod_files_root,
                                                    bool allow_store,
                                                    bool require_strict_subdir) const {
    const auto& token = core::current_owner();
    if (token && (!token->active() || token->mod_id != active_mod_id)) return false;
    if (core::is_manager() || (!token && active_mod_id.empty())) return true;
    const auto st = status();
    if (raw_path.empty() || raw_path.find('\0') != std::string_view::npos) return false;
    std::error_code ec;
    const fs::path target = fs::weakly_canonical(core::path_from_utf8(raw_path), ec);
    if (ec || target.empty()) return false;
    auto under = [&](const fs::path& base) {
        ec.clear();
        const fs::path canon = fs::weakly_canonical(base, ec);
        return !ec && !canon.empty() &&
               std::mismatch(canon.begin(), canon.end(), target.begin(), target.end()).first == canon.end() &&
               (!require_strict_subdir || target != canon);
    };
    if (!st.staging_root.empty() && under(core::path_from_utf8(st.staging_root))) return true;
    if (allow_store && !st.store_root.empty() && is_valid_store_token(active_mod_id) &&
        under(core::path_from_utf8(st.store_root) / core::path_from_utf8(active_mod_id))) {
        return true;
    }
    if (!mod_files_root.empty() && under(core::path_from_utf8(mod_files_root))) return true;
    return false;
}

} // namespace ark::runtime
