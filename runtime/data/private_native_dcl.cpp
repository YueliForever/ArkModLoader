#include "data/private_native_dcl.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>

#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/json.hpp"
#include "data/atomic_document_store.hpp"
#include "data/zip_archive.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace ark::runtime::data {

namespace fs = std::filesystem;

namespace {

std::string to_lower_ascii(std::string_view s) {
    std::string out(s.size(), '\0');
    for (size_t i = 0; i < s.size(); ++i) {
        out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
    }
    return out;
}

bool is_safe_mod_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 96 || id.front() == '.' || id.find("..") != std::string_view::npos) {
        return false;
    }
    for (unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool is_symlink_or_has_symlink_component(const fs::path& path, const fs::path& stop_ancestor) {
    std::error_code ec;
    fs::path cur = path;
    while (!cur.empty()) {
        const auto st = fs::symlink_status(cur, ec);
        if (!ec && fs::is_symlink(st)) return true;
        if (!stop_ancestor.empty() && cur == stop_ancestor) break;
        const fs::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return false;
}

bool read_bounded_file(const fs::path& path,
                       uint64_t max_bytes,
                       std::string& out_bytes,
                       std::string* out_error) {
    std::error_code ec;
    const auto st = fs::symlink_status(path, ec);
    if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) {
        if (out_error) *out_error = "File is missing, a symlink, or not a regular file";
        return false;
    }
    const uint64_t sz = fs::file_size(path, ec);
    if (ec || sz > max_bytes) {
        if (out_error) *out_error = "File exceeds maximum allowed size";
        return false;
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        if (out_error) *out_error = "Failed to open file";
        return false;
    }
    out_bytes.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        ifs.read(out_bytes.data(), static_cast<std::streamsize>(sz));
        if (static_cast<uint64_t>(ifs.gcount()) != sz || ifs.bad()) {
            out_bytes.clear();
            if (out_error) *out_error = "Short read while reading file";
            return false;
        }
    }
    return true;
}

uint64_t next_stage_seq() noexcept {
    static std::atomic<uint64_t> seq{1};
    return seq.fetch_add(1, std::memory_order_relaxed);
}

uint64_t current_pid() noexcept {
#if defined(_WIN32)
    return static_cast<uint64_t>(_getpid());
#else
    return static_cast<uint64_t>(::getpid());
#endif
}

bool ensure_private_dir_0700(const fs::path& dir, std::string* out_error) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        if (out_error) *out_error = "Failed to create private native_cache directory: " + ec.message();
        return false;
    }
    const auto st = fs::symlink_status(dir, ec);
    if (ec || fs::is_symlink(st) || !fs::is_directory(st)) {
        if (out_error) *out_error = "Private native_cache path is not a regular directory";
        return false;
    }
#if !defined(_WIN32)
    if (::chmod(dir.c_str(), 0700) != 0) {
        if (out_error) *out_error = "Failed to chmod 0700 on private native_cache directory";
        return false;
    }
#endif
    return true;
}

bool check_file_readonly_mode(const fs::path& file, uint32_t* out_mode, std::string* out_error) {
#if defined(_WIN32)
    const DWORD attrs = GetFileAttributesW(file.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        if (out_error) *out_error = "Cannot inspect staged DCL file attributes";
        return false;
    }
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0 || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        if (out_error) *out_error = "Staged DCL path must be a regular non-reparse file";
        return false;
    }
    if ((attrs & FILE_ATTRIBUTE_READONLY) == 0) {
        if (out_error) *out_error = "Staged DCL file is not read-only";
        return false;
    }
    if (out_mode) *out_mode = 0400u;
    return true;
#else
    struct stat st{};
    if (::lstat(file.c_str(), &st) != 0) {
        if (out_error) *out_error = "Cannot stat staged DCL file";
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        if (out_error) *out_error = "Staged DCL path is not a regular file";
        return false;
    }
    const uint32_t perms = static_cast<uint32_t>(st.st_mode & 0777u);
    if (out_mode) *out_mode = perms;
    if (perms != 0400u) {
        if (out_error) {
            char buf[64]{};
            std::snprintf(buf, sizeof(buf), "Staged DCL file mode must be 0400 (got 0%o)", perms);
            *out_error = buf;
        }
        return false;
    }
    if (st.st_uid != ::getuid()) {
        if (out_error) *out_error = "Staged DCL file is not owned by the current app UID";
        return false;
    }
    return true;
#endif
}

bool write_fsync_close_chmod_0400_and_commit(const fs::path& cache_dir,
                                             const fs::path& final_path,
                                             std::string_view bytes,
                                             uint32_t* out_mode,
                                             std::string* out_error) {
    const std::string tmp_name = "." + core::path_to_utf8(final_path.filename()) + "." +
                                 std::to_string(current_pid()) + "." +
                                 std::to_string(next_stage_seq()) + ".tmp";
    const fs::path tmp_path = cache_dir / core::path_from_utf8(tmp_name);

#if defined(_WIN32)
    std::FILE* fp = nullptr;
    if (_wfopen_s(&fp, tmp_path.c_str(), L"wb") != 0 || !fp) {
        if (out_error) *out_error = "Failed to create temporary DCL staging file";
        return false;
    }
    bool write_ok = true;
    if (!bytes.empty()) {
        write_ok = (std::fwrite(bytes.data(), 1, bytes.size(), fp) == bytes.size());
    }
    const bool flush_ok = write_ok && (std::fflush(fp) == 0);
    const int fd = _fileno(fp);
    const bool sync_ok = flush_ok && (fd >= 0) && (_commit(fd) == 0);
    const bool close_ok = (std::fclose(fp) == 0);
    if (!sync_ok || !close_ok) {
        std::error_code ec;
        fs::remove(tmp_path, ec);
        if (out_error) *out_error = "Failed to write, flush, and close staged DCL binary";
        return false;
    }

    if (!SetFileAttributesW(tmp_path.c_str(), FILE_ATTRIBUTE_READONLY)) {
        std::error_code ec;
        fs::remove(tmp_path, ec);
        if (out_error) *out_error = "Failed to lock staged DCL binary read-only";
        return false;
    }

    // Windows refuses MoveFileExW over an existing read-only target unless its attribute is cleared first.
    const DWORD existing_attrs = GetFileAttributesW(final_path.c_str());
    if (existing_attrs != INVALID_FILE_ATTRIBUTES && (existing_attrs & FILE_ATTRIBUTE_READONLY) != 0) {
        (void)SetFileAttributesW(final_path.c_str(), existing_attrs & ~FILE_ATTRIBUTE_READONLY);
    }
    if (!MoveFileExW(tmp_path.c_str(),
                     final_path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        (void)SetFileAttributesW(tmp_path.c_str(), FILE_ATTRIBUTE_NORMAL);
        std::error_code ec;
        fs::remove(tmp_path, ec);
        if (out_error) *out_error = "Failed to atomically commit staged DCL binary";
        return false;
    }
    return check_file_readonly_mode(final_path, out_mode, out_error);
#else
    const int fd = ::open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (out_error) *out_error = "Failed to create temporary DCL staging file";
        return false;
    }

    size_t offset = 0;
    while (offset < bytes.size()) {
        const ssize_t n = ::write(fd, bytes.data() + offset, bytes.size() - offset);
        if (n < 0) {
            if (errno == EINTR) continue;
            (void)::close(fd);
            (void)::unlink(tmp_path.c_str());
            if (out_error) *out_error = "Failed while writing staged DCL binary";
            return false;
        }
        offset += static_cast<size_t>(n);
    }

    // Android 14+ Safer DCL sequence: fsync -> close -> chmod(0400) -> rename.
    if (::fsync(fd) != 0) {
        (void)::close(fd);
        (void)::unlink(tmp_path.c_str());
        if (out_error) *out_error = "fsync failed on staged DCL binary";
        return false;
    }
    if (::close(fd) != 0) {
        (void)::unlink(tmp_path.c_str());
        if (out_error) *out_error = "close failed on staged DCL binary";
        return false;
    }
    if (::chmod(tmp_path.c_str(), 0400) != 0) {
        (void)::unlink(tmp_path.c_str());
        if (out_error) *out_error = "chmod(0400) failed on staged DCL binary";
        return false;
    }

    // Remove any stale/corrupt target before atomic rename (directory write perm permits unlink).
    (void)::unlink(final_path.c_str());
    if (::rename(tmp_path.c_str(), final_path.c_str()) != 0) {
        (void)::unlink(tmp_path.c_str());
        if (out_error) *out_error = "Atomic rename failed for staged DCL binary";
        return false;
    }

    const int dir_fd = ::open(cache_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir_fd >= 0) {
        (void)::fsync(dir_fd);
        (void)::close(dir_fd);
    }
    return check_file_readonly_mode(final_path, out_mode, out_error);
#endif
}

} // namespace

bool PrivateNativeDclStore::is_safe_library_filename(std::string_view name) noexcept {
    if (!name.starts_with("lib") || !name.ends_with(".so") || name.size() <= 6 || name.size() > 128) {
        return false;
    }
    if (name.find("..") != std::string_view::npos) return false;
    for (unsigned char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

bool PrivateNativeDclStore::is_valid_sha256_hex(std::string_view hex) noexcept {
    if (hex.size() != 64) return false;
    for (unsigned char c : hex) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

bool PrivateNativeDclStore::is_valid_elf64_aarch64_dso(std::string_view bytes) noexcept {
    if (bytes.size() < 64) return false;
    const auto* u = reinterpret_cast<const uint8_t*>(bytes.data());
    if (u[0] != 0x7fu || u[1] != 'E' || u[2] != 'L' || u[3] != 'F') return false;
    if (u[4] != 2u || u[5] != 1u) return false; // ELFCLASS64 + ELFDATA2LSB
    uint16_t e_type = 0;
    uint16_t e_machine = 0;
    std::memcpy(&e_type, u + 16, sizeof(e_type));
    std::memcpy(&e_machine, u + 18, sizeof(e_machine));
    return e_type == 3u && e_machine == 183u; // ET_DYN + EM_AARCH64
}

fs::path PrivateNativeDclStore::native_cache_dir(const fs::path& private_files_dir) {
    return private_files_dir / std::string(kNativeCacheDirName);
}

fs::path PrivateNativeDclStore::attestation_dir(const fs::path& private_files_dir,
                                                std::string_view mod_id) {
    return native_cache_dir(private_files_dir) / std::string(kAttestationsDirName) / std::string(mod_id);
}

bool PrivateNativeDclStore::record_attestation(const fs::path& private_files_dir,
                                               std::string_view mod_id,
                                               std::string_view package_json,
                                               std::string_view signature_json,
                                               std::string* out_error) {
    if (private_files_dir.empty() || !is_safe_mod_id(mod_id)) {
        if (out_error) *out_error = "Invalid private_files_dir or mod_id for native attestation";
        return false;
    }
    if (package_json.empty() || signature_json.empty()) {
        if (out_error) *out_error = "Empty signed .amod metadata for native attestation";
        return false;
    }
    const fs::path cache_dir = native_cache_dir(private_files_dir);
    if (!ensure_private_dir_0700(cache_dir, out_error)) return false;
    const fs::path att_root = cache_dir / std::string(kAttestationsDirName);
    if (!ensure_private_dir_0700(att_root, out_error)) return false;
    const fs::path mod_att = att_root / std::string(mod_id);
    if (!ensure_private_dir_0700(mod_att, out_error)) return false;

    if (!atomic_write_file(mod_att / "package.json", package_json, out_error) ||
        !atomic_write_file(mod_att / "signature.json", signature_json, out_error)) {
        clear_attestation(private_files_dir, mod_id);
        return false;
    }
    return true;
}

void PrivateNativeDclStore::clear_attestation(const fs::path& private_files_dir,
                                              std::string_view mod_id) {
    if (private_files_dir.empty() || !is_safe_mod_id(mod_id)) return;
    std::error_code ec;
    fs::remove_all(attestation_dir(private_files_dir, mod_id), ec);
}

bool PrivateNativeDclStore::has_attestation(const fs::path& private_files_dir,
                                            std::string_view mod_id) {
    if (private_files_dir.empty() || !is_safe_mod_id(mod_id)) return false;
    const fs::path dir = attestation_dir(private_files_dir, mod_id);
    std::error_code ec;
    return fs::is_regular_file(dir / "package.json", ec) && !ec &&
           fs::is_regular_file(dir / "signature.json", ec) && !ec;
}

size_t PrivateNativeDclStore::count_staged_libraries(const fs::path& private_files_dir) {
    if (private_files_dir.empty()) return 0;
    const fs::path cache_dir = native_cache_dir(private_files_dir);
    std::error_code ec;
    if (!fs::is_directory(cache_dir, ec) || ec) return 0;
    size_t count = 0;
    for (const auto& entry : fs::directory_iterator(cache_dir, ec)) {
        std::error_code e_ec;
        if (entry.is_symlink(e_ec) || !entry.is_regular_file(e_ec)) continue;
        const std::string name = core::path_to_utf8(entry.path().filename());
        if (name.size() == 67 && name.ends_with(".so") &&
            is_valid_sha256_hex(std::string_view(name).substr(0, 64))) {
            ++count;
        }
    }
    return count;
}

std::optional<StagedPrivateNativeLib> PrivateNativeDclStore::verify_and_stage(
    const fs::path& private_files_dir,
    const core::ModManifest& manifest,
    const AmodTrustStore& trust_store,
    std::string_view expected_abi,
    const core::SemVer& loader_api_version,
    std::string* out_error) {
    auto fail = [&](std::string msg) -> std::optional<StagedPrivateNativeLib> {
        if (out_error) *out_error = std::move(msg);
        return std::nullopt;
    };

    if (private_files_dir.empty()) {
        return fail("App-private files directory is unavailable for read-only DCL");
    }
    if (!is_safe_mod_id(manifest.id)) {
        return fail("Unsafe mod id for private DCL");
    }
    const std::string raw_entry = manifest.effective_native_entry();
    if (raw_entry.empty()) {
        return fail("Mod manifest does not declare a native library entry");
    }

    const fs::path cache_dir = native_cache_dir(private_files_dir);
    if (is_symlink_or_has_symlink_component(cache_dir, private_files_dir)) {
        return fail("Refusing symlink in private native_cache path");
    }
    const fs::path att_dir = attestation_dir(private_files_dir, manifest.id);
    if (is_symlink_or_has_symlink_component(att_dir, private_files_dir)) {
        return fail("Refusing symlink in private native attestation directory");
    }

    std::string pkg_raw;
    std::string sig_raw;
    std::string io_err;
    if (!read_bounded_file(att_dir / "package.json", 4u * 1024u * 1024u, pkg_raw, &io_err) ||
        !read_bounded_file(att_dir / "signature.json", 256u * 1024u, sig_raw, &io_err)) {
        return fail("Unbundled native library requires a verified signed .amod package attestation");
    }

    // 1. Re-verify Ed25519 signature & live trust store (including local revocations).
    std::string parse_err;
    const auto sig_doc = core::json::parse(sig_raw, &parse_err);
    if (!sig_doc || !sig_doc->is_obj()) {
        return fail("Invalid signed native attestation signature.json: " + parse_err);
    }
    const std::string algo = sig_doc->find("algorithm") ? to_lower_ascii(sig_doc->find("algorithm")->as_str()) : "";
    const std::string key_id = sig_doc->find("key_id") ? sig_doc->find("key_id")->as_str() : "";
    const std::string pub_hex = sig_doc->find("public_key") ? to_lower_ascii(sig_doc->find("public_key")->as_str()) : "";
    const std::string sig_hex = sig_doc->find("signature") ? to_lower_ascii(sig_doc->find("signature")->as_str()) : "";
    const std::string expected_pkg_sha = sig_doc->find("package_sha256")
                                             ? to_lower_ascii(sig_doc->find("package_sha256")->as_str())
                                             : "";
    if (algo != "ed25519" || key_id.empty() || pub_hex.size() != 64 || sig_hex.size() != 128) {
        return fail("Malformed Ed25519 signature envelope in native attestation");
    }

    const std::string actual_pkg_sha = core::crypto::sha256_hex(pkg_raw.data(), pkg_raw.size());
    if (!expected_pkg_sha.empty() && expected_pkg_sha != actual_pkg_sha) {
        return fail("Native attestation package.json SHA-256 mismatch");
    }

    std::string signed_payload;
    signed_payload.reserve(AmodPackageVerifier::kSignatureDomainPrefix.size() + pkg_raw.size());
    signed_payload.append(AmodPackageVerifier::kSignatureDomainPrefix);
    signed_payload.append(pkg_raw);
    if (!core::crypto::ed25519_verify_hex(sig_hex, signed_payload, pub_hex)) {
        return fail("Ed25519 signature verification failed for native extension");
    }

    if (trust_store.is_revoked(key_id, pub_hex)) {
        return fail("Native extension signing key '" + key_id + "' is locally revoked");
    }
    const auto trusted = trust_store.find(key_id);
    if (!trusted || trusted->public_key_hex != pub_hex || !trusted->allow_native_code) {
        return fail("Signing key '" + key_id + "' is not trusted for native code execution");
    }

    // 2. Parse signed package.json and match against live manifest + ABI + loader_api.
    const auto pkg_doc = core::json::parse(pkg_raw, &parse_err);
    if (!pkg_doc || !pkg_doc->is_obj()) {
        return fail("Invalid signed native attestation package.json: " + parse_err);
    }
    const auto* schema_v = pkg_doc->find("amod_schema");
    if (!schema_v || !schema_v->is_num() || schema_v->as_int(0) != 1) {
        return fail("Unsupported amod_schema in native attestation");
    }
    const std::string pkg_id = pkg_doc->find("id") ? pkg_doc->find("id")->as_str() : "";
    const std::string pkg_ver_s = pkg_doc->find("version") ? pkg_doc->find("version")->as_str() : "";
    const std::string pkg_api = pkg_doc->find("loader_api") ? pkg_doc->find("loader_api")->as_str() : "";
    const std::string pkg_key_id = pkg_doc->find("key_id") ? pkg_doc->find("key_id")->as_str() : "";
    const std::string pkg_abi = pkg_doc->find("native_abi") ? pkg_doc->find("native_abi")->as_str() : "";
    if (!pkg_key_id.empty() && pkg_key_id != key_id) {
        return fail("key_id mismatch between package.json and signature.json");
    }
    if (pkg_id != manifest.id || core::SemVer::parse(pkg_ver_s) != std::optional{manifest.version}) {
        return fail("Signed native attestation does not match installed mod id/version");
    }
    const auto api_range = core::SemVerRange::parse(pkg_api);
    if (!api_range || !api_range->matches(loader_api_version)) {
        return fail("Signed native extension loader_api constraint not satisfied");
    }
    if (expected_abi.empty() || pkg_abi != expected_abi) {
        return fail("Signed native extension ABI '" + pkg_abi + "' does not match host ABI '" +
                    std::string(expected_abi) + "'");
    }

    // 3. Resolve relative path of native library inside mod directory & look up signed SHA-256.
    std::error_code ec;
    const fs::path raw_root = core::path_from_utf8(manifest.mod_directory);
    if (raw_root.empty() || is_symlink_or_has_symlink_component(raw_root, raw_root)) {
        return fail("Refusing symlink in native mod directory");
    }
    const fs::path mod_root = fs::weakly_canonical(raw_root, ec);
    if (ec || mod_root.empty()) {
        return fail("Invalid mod directory for native library");
    }
    const fs::path entry_path = core::path_from_utf8(raw_entry);
    fs::path entry_relative = entry_path.lexically_relative(raw_root);
    if (entry_relative.empty() || !SecureZipExtractor::is_safe_relative_entry_path(core::path_to_generic_utf8(entry_relative))) {
        entry_relative = entry_path.is_absolute() ? entry_path.lexically_relative(mod_root) : entry_path;
    }
    if (!SecureZipExtractor::is_safe_relative_entry_path(core::path_to_generic_utf8(entry_relative))) {
        return fail("Native library path escapes mod directory");
    }
    const fs::path src_lib_path = mod_root / entry_relative;
    if (is_symlink_or_has_symlink_component(src_lib_path, mod_root)) {
        return fail("Refusing symlink in native library path");
    }
    const fs::path src_canon = fs::weakly_canonical(src_lib_path, ec);
    if (ec || src_canon.empty()) {
        return fail("Cannot resolve native library path inside mod directory");
    }
    const fs::path rel_path = src_canon.lexically_relative(mod_root);
    const std::string rel_posix = core::path_to_generic_utf8(rel_path);
    if (rel_posix.empty() || rel_posix.starts_with("..") ||
        !SecureZipExtractor::is_safe_relative_entry_path(rel_posix)) {
        return fail("Native library path escapes mod directory");
    }
    const std::string filename = core::path_to_utf8(src_canon.filename());
    if (!is_safe_library_filename(filename)) {
        return fail("Private DCL entry must be a safe lib*.so filename: " + filename);
    }

    const auto* files_obj = pkg_doc->find("files");
    if (!files_obj || !files_obj->is_obj()) {
        return fail("Signed native attestation missing files digest map");
    }
    const auto* manifest_entry = files_obj->find("mod.json");
    const auto* signed_manifest_digest = manifest_entry ? manifest_entry->find("sha256") : nullptr;
    const auto* signed_manifest_size = manifest_entry ? manifest_entry->find("size") : nullptr;
    constexpr uint64_t max_manifest_size = 2u * 1024u * 1024u;
    std::string manifest_raw;
    if (!signed_manifest_digest || !signed_manifest_size ||
        !read_bounded_file(mod_root / "mod.json", max_manifest_size, manifest_raw, &io_err)) {
        return fail("Signed native extension requires an intact mod.json in its signed inventory");
    }
    const auto manifest_digest = core::crypto::sha256_hex(manifest_raw.data(), manifest_raw.size());
    if (signed_manifest_size->as_int(-1) != static_cast<int64_t>(manifest_raw.size()) ||
        to_lower_ascii(signed_manifest_digest->as_str()) != manifest_digest ||
        manifest.source_sha256 != manifest_digest) {
        return fail("Native extension mod.json no longer matches the signed manifest");
    }
    const auto* file_entry = files_obj->find(rel_posix);
    if (!file_entry || !file_entry->is_obj()) {
        return fail("Native library '" + rel_posix + "' is not listed in signed package inventory");
    }
    const uint64_t expected_size = static_cast<uint64_t>(
        std::max<int64_t>(0, file_entry->find("size") ? file_entry->find("size")->as_int(-1) : -1));
    const std::string expected_sha = file_entry->find("sha256")
                                         ? to_lower_ascii(file_entry->find("sha256")->as_str())
                                         : "";
    if (!is_valid_sha256_hex(expected_sha) || expected_size == 0 || expected_size > kMaxNativeLibraryBytes) {
        return fail("Invalid signed SHA-256 digest or size for native library");
    }

    if (!ensure_private_dir_0700(cache_dir, out_error)) {
        return std::nullopt;
    }

    const fs::path final_path = cache_dir / (expected_sha + ".so");

    // 4. Fast path: reuse existing `0400` content-addressed binary only if mode, size, and SHA-256 all match.
    uint32_t existing_mode = 0;
    std::string verify_err;
    if (check_file_readonly_mode(final_path, &existing_mode, &verify_err)) {
        const uint64_t existing_size = fs::file_size(final_path, ec);
        std::string hash_err;
        if (!ec && existing_size == expected_size) {
            const std::string final_utf8 = core::path_to_utf8(final_path);
            const auto existing_sha = core::crypto::sha256_file(final_utf8, &hash_err);
            if (existing_sha && *existing_sha == expected_sha) {
                if (expected_abi == "arm64-v8a") {
                    std::string header_bytes;
                    if (!read_bounded_file(final_path, kMaxNativeLibraryBytes, header_bytes, &io_err) ||
                        !is_valid_elf64_aarch64_dso(header_bytes)) {
                        return fail("Cached native library failed ELF64 AArch64 validation");
                    }
                }
                return StagedPrivateNativeLib{
                    final_utf8,
                    expected_sha,
                    expected_size,
                    existing_mode,
                    key_id,
                    trusted->publisher,
                    pkg_abi,
                    true,
                };
            }
        }
    }

    // 5. Read source `lib*.so`, verify exact byte size + SHA-256 (and ELF64 AArch64 when targeting arm64-v8a).
    if (is_symlink_or_has_symlink_component(src_canon, mod_root)) {
        return fail("Refusing symlinked native library source file");
    }
    std::string lib_bytes;
    if (!read_bounded_file(src_canon, kMaxNativeLibraryBytes, lib_bytes, &io_err)) {
        return fail("Failed to read native library source: " + io_err);
    }
    if (lib_bytes.size() != expected_size) {
        return fail("Native library byte size disagrees with signed .amod manifest");
    }
    const std::string actual_sha = core::crypto::sha256_hex(lib_bytes.data(), lib_bytes.size());
    if (actual_sha != expected_sha) {
        return fail("Native library SHA-256 mismatch (file tampered after .amod import)");
    }
    if (expected_abi == "arm64-v8a" && !is_valid_elf64_aarch64_dso(lib_bytes)) {
        return fail("Native library is not a valid ELF64 AArch64 shared object");
    }

    // 6. Stage into `<private_files_dir>/native_cache/<sha256>.so` with fsync -> close -> chmod(0400).
    uint32_t staged_mode = 0;
    std::string stage_err;
    if (!write_fsync_close_chmod_0400_and_commit(cache_dir, final_path, lib_bytes, &staged_mode, &stage_err)) {
        return fail(stage_err);
    }
    if (!verify_readonly_dcl_file(final_path, cache_dir, expected_sha, &stage_err)) {
        return fail(stage_err);
    }

    return StagedPrivateNativeLib{
        core::path_to_utf8(final_path),
        expected_sha,
        expected_size,
        staged_mode,
        key_id,
        trusted->publisher,
        pkg_abi,
        false,
    };
}

bool PrivateNativeDclStore::verify_readonly_dcl_file(const fs::path& staged_path,
                                                     const fs::path& expected_cache_dir,
                                                     std::string_view expected_sha256,
                                                     std::string* out_error) {
    if (staged_path.empty() || expected_cache_dir.empty() || !is_valid_sha256_hex(expected_sha256)) {
        if (out_error) *out_error = "Invalid staged DCL verification arguments";
        return false;
    }
    std::error_code ec;
    const fs::path expected_name = std::string(expected_sha256) + ".so";
    if (staged_path.filename() != expected_name) {
        if (out_error) *out_error = "Staged DCL filename must equal <sha256>.so";
        return false;
    }
    const fs::path canon_cache = fs::weakly_canonical(expected_cache_dir, ec);
    if (ec || canon_cache.empty()) {
        if (out_error) *out_error = "Cannot canonicalize native_cache directory";
        return false;
    }
    const fs::path canon_parent = fs::weakly_canonical(staged_path.parent_path(), ec);
    if (ec || canon_parent != canon_cache) {
        if (out_error) *out_error = "Staged DCL binary must live directly inside private native_cache/";
        return false;
    }
    if (is_symlink_or_has_symlink_component(staged_path, canon_cache)) {
        if (out_error) *out_error = "Refusing symlinked staged DCL file";
        return false;
    }
    uint32_t mode = 0;
    if (!check_file_readonly_mode(staged_path, &mode, out_error)) {
        return false;
    }
    std::string hash_err;
    const auto actual_sha = core::crypto::sha256_file(core::path_to_utf8(staged_path), &hash_err);
    if (!actual_sha || *actual_sha != expected_sha256) {
        if (out_error) *out_error = "Staged DCL binary SHA-256 verification failed before dlopen";
        return false;
    }
    return true;
}

} // namespace ark::runtime::data
