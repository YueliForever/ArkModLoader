#include "data/atomic_document_store.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <fstream>

#include "ark/core/crc32.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/result.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace ark::runtime::data {

namespace {

constexpr int64_t kArkDocEnvelopeVersion = 1;
constexpr std::string_view kDocSuffix = ".arkdoc.json";
constexpr size_t kMaxDocumentReadBytes = 32u * 1024u * 1024u;

std::optional<std::string_view> extract_raw_envelope_payload(std::string_view raw) noexcept {
    const std::string_view marker = "\"payload\":";
    const size_t pos = raw.find(marker);
    if (pos == std::string_view::npos) return std::nullopt;
    size_t start = pos + marker.size();
    while (start < raw.size() &&
           (raw[start] == ' ' || raw[start] == '\t' || raw[start] == '\r' || raw[start] == '\n')) {
        ++start;
    }
    size_t end = raw.size();
    while (end > start &&
           (raw[end - 1] == ' ' || raw[end - 1] == '\t' || raw[end - 1] == '\r' || raw[end - 1] == '\n')) {
        --end;
    }
    if (end <= start || raw[end - 1] != '}') return std::nullopt;
    --end;
    while (end > start &&
           (raw[end - 1] == ' ' || raw[end - 1] == '\t' || raw[end - 1] == '\r' || raw[end - 1] == '\n')) {
        --end;
    }
    if (end <= start) return std::nullopt;
    return raw.substr(start, end - start);
}

std::string format_crc32_hex(uint32_t crc) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%08x", crc);
    return std::string(buf);
}

uint64_t current_pid() noexcept {
#if defined(_WIN32)
    return static_cast<uint64_t>(_getpid());
#else
    return static_cast<uint64_t>(::getpid());
#endif
}

std::filesystem::path make_temp_sibling(const std::filesystem::path& target) {
    static std::atomic<uint64_t> tmp_seq{1};
    const uint64_t seq = tmp_seq.fetch_add(1, std::memory_order_relaxed);
    std::filesystem::path tmp = target;
    tmp += ".tmp." + std::to_string(current_pid()) + "." + std::to_string(seq);
    return tmp;
}

bool flush_and_close_file(std::FILE* fp) {
    if (!fp) return false;
    if (std::fflush(fp) != 0) {
        std::fclose(fp);
        return false;
    }
#if defined(_WIN32)
    const int fd = _fileno(fp);
    const bool sync_ok = (fd >= 0) ? (_commit(fd) == 0) : false;
#else
    const int fd = ::fileno(fp);
    const bool sync_ok = (fd >= 0) ? (::fsync(fd) == 0) : false;
#endif
    const bool close_ok = (std::fclose(fp) == 0);
    return sync_ok && close_ok;
}

void best_effort_sync_parent_dir(const std::filesystem::path& target) {
#if !defined(_WIN32)
    const auto parent = target.parent_path();
    if (parent.empty()) return;
    const int dir_fd = ::open(parent.c_str(), O_RDONLY);
    if (dir_fd >= 0) {
        (void)::fsync(dir_fd);
        (void)::close(dir_fd);
    }
#else
    (void)target;
#endif
}

core::Result<std::string> read_document_bytes(const std::filesystem::path& path) {
    using ReadResult = core::Result<std::string>;
    using core::ErrorCode;

    if (path.empty()) {
        return ReadResult::failure({ErrorCode::InvalidArg, "Empty document path"});
    }
    std::error_code ec;
    // A dangling symlink or an inaccessible path cannot establish absence.
    auto status = std::filesystem::symlink_status(path, ec);
    if (status.type() == std::filesystem::file_type::not_found &&
        (!ec || ec == std::errc::no_such_file_or_directory)) {
        return ReadResult::failure({ErrorCode::NotFound, "Document not found"});
    }
    if (std::filesystem::is_symlink(status)) {
        return ReadResult::failure({ErrorCode::IoError, "Refusing to read symlink document"});
    }
    if (ec) {
        return ReadResult::failure({ErrorCode::IoError, "Failed to inspect document: " + ec.message()});
    }
    if (!std::filesystem::is_regular_file(status)) {
        return ReadResult::failure({ErrorCode::IoError, "Document path is not a regular file"});
    }
    const uintmax_t file_sz = std::filesystem::file_size(path, ec);
    if (!ec && file_sz > kMaxDocumentReadBytes) {
        return ReadResult::failure({ErrorCode::IoError, "Document exceeds maximum allowed size (32 MiB)"});
    }

    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) {
        return ReadResult::failure({ErrorCode::IoError, "Failed to open document"});
    }
    std::string bytes;
    std::array<char, 8192> buffer;
    while (input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()))) {
        if (bytes.size() + buffer.size() > kMaxDocumentReadBytes) {
            return ReadResult::failure({ErrorCode::IoError, "Document exceeds maximum allowed size (32 MiB)"});
        }
        bytes.append(buffer.data(), buffer.size());
    }
    if (!input.eof() || input.bad()) {
        return ReadResult::failure({ErrorCode::IoError, "Failed to read document bytes"});
    }
    const size_t tail = static_cast<size_t>(input.gcount());
    if (bytes.size() + tail > kMaxDocumentReadBytes) {
        return ReadResult::failure({ErrorCode::IoError, "Document exceeds maximum allowed size (32 MiB)"});
    }
    bytes.append(buffer.data(), tail);
    return ReadResult::success(std::move(bytes));
}

} // namespace

bool is_valid_document_namespace(std::string_view ns) noexcept {
    if (ns.empty() || ns.size() > 128) return false;
    if (ns == "." || ns == ".." || ns.find("..") != std::string_view::npos) return false;
    for (unsigned char c : ns) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool atomic_write_file(const std::filesystem::path& target_path,
                       std::string_view bytes,
                       std::string* out_error) {
    if (target_path.empty()) {
        if (out_error) *out_error = "Empty target path";
        return false;
    }

    std::error_code ec;
    const auto parent = target_path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            if (out_error) *out_error = "Failed to create parent directory: " + ec.message();
            return false;
        }
    }

    const auto tmp_path = make_temp_sibling(target_path);

#if defined(_WIN32)
    std::FILE* fp = nullptr;
    if (_wfopen_s(&fp, tmp_path.c_str(), L"wb") != 0) fp = nullptr;
#else
    std::FILE* fp = nullptr;
    const int fd = ::open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd >= 0) {
        fp = ::fdopen(fd, "wb");
        if (!fp) ::close(fd);
    }
#endif
    if (!fp) {
        if (out_error) *out_error = "Failed to open temporary file for atomic write";
        return false;
    }

    if (!bytes.empty()) {
        const size_t written = std::fwrite(bytes.data(), 1, bytes.size(), fp);
        if (written != bytes.size()) {
            std::fclose(fp);
            std::filesystem::remove(tmp_path, ec);
            if (out_error) *out_error = "Short write while writing temporary file";
            return false;
        }
    }

    if (!flush_and_close_file(fp)) {
        std::filesystem::remove(tmp_path, ec);
        if (out_error) *out_error = "Failed to flush/fsync temporary file";
        return false;
    }

#if defined(_WIN32)
    bool moved = false;
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (MoveFileExW(tmp_path.c_str(),
                        target_path.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            moved = true;
            break;
        }
        const DWORD last_err = GetLastError();
        if (last_err != ERROR_ACCESS_DENIED && last_err != ERROR_SHARING_VIOLATION) break;
        Sleep(static_cast<DWORD>(attempt + 1));
    }
    if (!moved) {
        std::filesystem::remove(tmp_path, ec);
        if (out_error) *out_error = "MoveFileExW atomic replace failed";
        return false;
    }
#else
    if (std::rename(tmp_path.c_str(), target_path.c_str()) != 0) {
        std::filesystem::remove(tmp_path, ec);
        if (out_error) *out_error = "POSIX rename atomic replace failed";
        return false;
    }
    best_effort_sync_parent_dir(target_path);
#endif
    return true;
}

bool read_file_bytes(const std::filesystem::path& path,
                     std::string& out_bytes,
                     bool* out_not_found) {
    auto result = read_document_bytes(path);
    if (out_not_found) {
        *out_not_found = !result.ok() && result.error().code == core::ErrorCode::NotFound;
    }
    if (!result.ok()) {
        out_bytes.clear();
        return false;
    }
    out_bytes = std::move(result).value();
    return true;
}

bool save_versioned_document(const std::filesystem::path& target_path,
                             std::string_view namespace_id,
                             uint32_t schema_version,
                             const core::json::JsonVal& payload,
                             std::string* out_error) {
    if (!is_valid_document_namespace(namespace_id)) {
        if (out_error) *out_error = "Invalid document namespace: " + std::string(namespace_id);
        return false;
    }
    if (schema_version == 0) {
        if (out_error) *out_error = "schema_version must be >= 1";
        return false;
    }

    std::string payload_json;
    core::json::serialize(payload, payload_json);
    const uint32_t crc = core::crc32_compute(
        reinterpret_cast<const uint8_t*>(payload_json.data()), payload_json.size());
    const std::string crc_hex = format_crc32_hex(crc);

    std::string out;
    out.reserve(payload_json.size() + 128);
    out += "{\"ark_doc\":";
    out += std::to_string(kArkDocEnvelopeVersion);
    out += ",\"namespace\":";
    core::json::serialize_string(namespace_id, out);
    out += ",\"schema_version\":";
    out += std::to_string(schema_version);
    out += ",\"crc32\":\"";
    out += crc_hex;
    out += "\",\"payload\":";
    out += payload_json;
    out += "}\n";

    return atomic_write_file(target_path, out, out_error);
}

DocumentLoadResult load_versioned_document(const std::filesystem::path& path,
                                           std::string_view expected_namespace,
                                           uint32_t current_schema_version,
                                           const DocumentMigrator& migrator,
                                           bool persist_migrated) {
    DocumentLoadResult res;
    auto read = read_document_bytes(path);
    if (!read.ok()) {
        res.status = read.error().code == core::ErrorCode::NotFound ? DocumentLoadStatus::NotFound
                                                                  : DocumentLoadStatus::IoError;
        res.error = read.error().context;
        return res;
    }
    auto raw = std::move(read).value();

    // Detect empty/NUL-corrupted files before falling back to LegacyFormat
    size_t first_non_ws = 0;
    while (first_non_ws < raw.size() &&
           (raw[first_non_ws] == ' ' || raw[first_non_ws] == '\t' ||
            raw[first_non_ws] == '\r' || raw[first_non_ws] == '\n')) {
        ++first_non_ws;
    }
    if (first_non_ws >= raw.size() || raw[first_non_ws] == '\0') {
        res.status = DocumentLoadStatus::Corrupted;
        res.error = "Empty or NUL-corrupted document file";
        return res;
    }
    if (raw[first_non_ws] != '{') {
        res.status = DocumentLoadStatus::LegacyFormat;
        res.legacy_bytes = std::move(raw);
        return res;
    }

    std::string parse_err;
    auto parsed = core::json::parse(raw, &parse_err);
    if (!parsed || !parsed->is_obj()) {
        res.status = DocumentLoadStatus::Corrupted;
        res.error = "Invalid JSON document envelope: " + parse_err;
        return res;
    }

    const auto* env_ver = parsed->find("ark_doc");
    if (!env_ver || !env_ver->is_int() || env_ver->as_int() != kArkDocEnvelopeVersion) {
        res.status = DocumentLoadStatus::Corrupted;
        res.error = "Missing or unsupported ark_doc envelope marker";
        return res;
    }

    const auto* ns_val = parsed->find("namespace");
    const auto* sv_val = parsed->find("schema_version");
    const auto* crc_val = parsed->find("crc32");
    const auto* payload_val = parsed->find("payload");
    if (!ns_val || !ns_val->is_str() || !sv_val || !sv_val->is_int() ||
        !crc_val || !crc_val->is_str() || !payload_val) {
        res.status = DocumentLoadStatus::Corrupted;
        res.error = "Malformed ARKDOC envelope fields";
        return res;
    }

    const std::string doc_ns = ns_val->as_str();
    if (!expected_namespace.empty() && doc_ns != expected_namespace) {
        res.status = DocumentLoadStatus::Corrupted;
        res.error = "Document namespace mismatch: expected '" + std::string(expected_namespace) +
                    "', got '" + doc_ns + "'";
        return res;
    }

    const int64_t raw_sv = sv_val->as_int();
    if (raw_sv <= 0 || raw_sv > 0x7FFFFFFFLL) {
        res.status = DocumentLoadStatus::Corrupted;
        res.error = "Invalid schema_version in ARKDOC envelope";
        return res;
    }
    const uint32_t doc_sv = static_cast<uint32_t>(raw_sv);

    // Verify IEEE CRC-32 over raw payload slice (locale-independent) or canonical serialized payload
    const std::string expected_crc = crc_val->as_str();
    bool crc_ok = false;
    if (const auto raw_payload = extract_raw_envelope_payload(raw)) {
        const uint32_t raw_crc = core::crc32_compute(
            reinterpret_cast<const uint8_t*>(raw_payload->data()), raw_payload->size());
        crc_ok = (format_crc32_hex(raw_crc) == expected_crc);
    }
    if (!crc_ok) {
        std::string canon_payload;
        core::json::serialize(*payload_val, canon_payload);
        const uint32_t actual_crc = core::crc32_compute(
            reinterpret_cast<const uint8_t*>(canon_payload.data()), canon_payload.size());
        crc_ok = (format_crc32_hex(actual_crc) == expected_crc);
    }
    if (!crc_ok) {
        res.status = DocumentLoadStatus::Corrupted;
        res.error = "CRC-32 integrity check failed for namespace '" + doc_ns + "'";
        return res;
    }

    if (current_schema_version > 0 && doc_sv > current_schema_version) {
        res.status = DocumentLoadStatus::UnsupportedSchema;
        res.namespace_id = doc_ns;
        res.schema_version = doc_sv;
        res.error = "Document schema_version " + std::to_string(doc_sv) +
                    " exceeds supported version " + std::to_string(current_schema_version);
        return res;
    }

    core::json::JsonVal payload_copy = *payload_val;
    bool migrated = false;
    uint32_t final_sv = doc_sv;
    if (current_schema_version > 0 && doc_sv < current_schema_version) {
        if (!migrator || !migrator(doc_sv, payload_copy)) {
            res.status = DocumentLoadStatus::MigrationFailed;
            res.namespace_id = doc_ns;
            res.schema_version = doc_sv;
            res.error = "Failed to migrate namespace '" + doc_ns + "' from schema " +
                        std::to_string(doc_sv) + " to " + std::to_string(current_schema_version);
            return res;
        }
        migrated = true;
        final_sv = current_schema_version;
        if (persist_migrated) {
            std::string save_err;
            (void)save_versioned_document(path, doc_ns, final_sv, payload_copy, &save_err);
        }
    }

    res.status = DocumentLoadStatus::Ok;
    res.namespace_id = doc_ns;
    res.schema_version = final_sv;
    res.migrated = migrated;
    res.payload = std::move(payload_copy);
    return res;
}

AtomicDocumentStore::AtomicDocumentStore(std::filesystem::path root_dir)
    : root_dir_(std::move(root_dir)) {}

std::filesystem::path AtomicDocumentStore::path_for(std::string_view namespace_id) const {
    if (root_dir_.empty() || !is_valid_document_namespace(namespace_id)) return {};
    return root_dir_ / (std::string(namespace_id) + std::string(kDocSuffix));
}

bool AtomicDocumentStore::save(std::string_view namespace_id,
                               uint32_t schema_version,
                               const core::json::JsonVal& payload,
                               std::string* out_error) const {
    const auto p = path_for(namespace_id);
    if (p.empty()) {
        if (out_error) *out_error = "Invalid store root or namespace";
        return false;
    }
    return save_versioned_document(p, namespace_id, schema_version, payload, out_error);
}

DocumentLoadResult AtomicDocumentStore::load(std::string_view namespace_id,
                                             uint32_t current_schema_version,
                                             const DocumentMigrator& migrator,
                                             bool persist_migrated) const {
    const auto p = path_for(namespace_id);
    if (p.empty()) {
        DocumentLoadResult res;
        res.status = DocumentLoadStatus::Corrupted;
        res.error = "Invalid store root or namespace";
        return res;
    }
    return load_versioned_document(p, namespace_id, current_schema_version, migrator, persist_migrated);
}

bool AtomicDocumentStore::exists(std::string_view namespace_id) const {
    const auto p = path_for(namespace_id);
    if (p.empty()) return false;
    std::error_code ec;
    return std::filesystem::is_regular_file(p, ec);
}

bool AtomicDocumentStore::remove(std::string_view namespace_id) const {
    const auto p = path_for(namespace_id);
    if (p.empty()) return false;
    std::error_code ec;
    return std::filesystem::remove(p, ec);
}

std::vector<std::string> AtomicDocumentStore::list_namespaces() const {
    std::vector<std::string> out;
    if (root_dir_.empty()) return out;
    std::error_code ec;
    if (!std::filesystem::is_directory(root_dir_, ec)) return out;
    for (const auto& entry : std::filesystem::directory_iterator(root_dir_, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const std::string fname = core::path_to_utf8(entry.path().filename());
        if (fname.size() > kDocSuffix.size() &&
            std::string_view(fname).ends_with(kDocSuffix)) {
            out.push_back(fname.substr(0, fname.size() - kDocSuffix.size()));
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool prepare_document_update(const std::filesystem::path& path, std::string_view ns,
                             uint32_t version, std::string* error) {
    const auto current = load_versioned_document(path, ns, version);
    if (current.ok() || current.status == DocumentLoadStatus::NotFound) return true;
    if (current.status == DocumentLoadStatus::LegacyFormat) {
        auto backup = path;
        backup += ".legacy.bak";
        std::error_code ec;
        if (!std::filesystem::exists(backup, ec) && !ec)
            return atomic_write_file(backup, current.legacy_bytes, error);
        std::string bytes;
        if (!ec && read_file_bytes(backup, bytes)) {
            if (bytes == current.legacy_bytes) return true;
            // Repeated legacy restores can contain different revisions.
            for (size_t n = 1; n <= 1024; ++n) {
                auto older = path;
                older += "." + std::to_string(n) + ".legacy.bak";
                if (!std::filesystem::exists(older, ec) && !ec)
                    return atomic_write_file(older, current.legacy_bytes, error);
                if (ec || !read_file_bytes(older, bytes)) break;
                if (bytes == current.legacy_bytes) return true;
            }
        }
    }
    if (error) *error = "Original retained: " + (current.error.empty()
        ? std::string("cannot preserve legacy document") : current.error);
    return false;
}

} // namespace ark::runtime::data
