#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/json.hpp"

namespace ark::runtime::data {

/**
 * Unified Versioned Atomic Persistence Layer.
 *
 * Replaces ad-hoc per-service file writers with a single zero-dependency, cross-platform
 * (Windows, Android, Linux, iOS) durable document layer providing:
 *   1. Atomic write-temp -> flush/fsync -> atomic-replace semantics (never leaves partial files).
 *   2. Explicit `schema_version` envelope with forward-version fail-closed protection and
 *      deterministic in-place schema migration callbacks.
 *   3. IEEE CRC-32 payload integrity verification (`ark::core::crc32_compute`) to reject
 *      silent truncation or disk corruption.
 *   4. Seamless detection of pre- plain-text legacy files (`DocumentLoadStatus::LegacyFormat`)
 *      so existing user configs migrate transparently on next save.
 */

enum class DocumentLoadStatus : uint8_t {
    Ok = 0,
    NotFound = 1,
    LegacyFormat = 2,
    Corrupted = 3,
    UnsupportedSchema = 4,
    MigrationFailed = 5,
    IoError = 6,
};

struct DocumentLoadResult {
    DocumentLoadStatus status = DocumentLoadStatus::NotFound;
    std::string namespace_id;
    uint32_t schema_version = 0;
    bool migrated = false;
    core::json::JsonVal payload{};
    std::string error;
    std::string legacy_bytes;

    [[nodiscard]] bool ok() const noexcept { return status == DocumentLoadStatus::Ok; }
};

using DocumentMigrator =
    std::function<bool(uint32_t from_schema_version, core::json::JsonVal& io_payload)>;

/* Low-level cross-platform durable atomic file write (temp sibling + flush/fsync + replace). */
[[nodiscard]] bool atomic_write_file(const std::filesystem::path& target_path,
                                     std::string_view bytes,
                                     std::string* out_error = nullptr);

/* Read entire file into `out_bytes` (returns false if missing or unreadable). */
[[nodiscard]] bool read_file_bytes(const std::filesystem::path& path,
                                   std::string& out_bytes,
                                   bool* out_not_found = nullptr);

/* Save a versioned, CRC-32-protected ARKDOC envelope atomically to `target_path`. */
[[nodiscard]] bool save_versioned_document(const std::filesystem::path& target_path,
                                           std::string_view namespace_id,
                                           uint32_t schema_version,
                                           const core::json::JsonVal& payload,
                                           std::string* out_error = nullptr);

/* Load and verify a versioned ARKDOC envelope from `target_path`, optionally migrating older schemas. */
[[nodiscard]] DocumentLoadResult load_versioned_document(
    const std::filesystem::path& path,
    std::string_view expected_namespace,
    uint32_t current_schema_version,
    const DocumentMigrator& migrator = {},
    bool persist_migrated = false);

// Before replacing a user document, retain legacy bytes and refuse unknown envelopes.
[[nodiscard]] bool prepare_document_update(const std::filesystem::path& path, std::string_view ns,
                             uint32_t version, std::string* error = nullptr);

/* Validate namespace identifier (alphanumeric, '.', '_', '-', no path traversal). */
[[nodiscard]] bool is_valid_document_namespace(std::string_view ns) noexcept;

/**
 * Namespaced directory-backed AtomicDocumentStore (`<root>/<namespace>.arkdoc.json`).
 */
class AtomicDocumentStore {
public:
    explicit AtomicDocumentStore(std::filesystem::path root_dir);

    [[nodiscard]] const std::filesystem::path& root_dir() const noexcept { return root_dir_; }
    [[nodiscard]] std::filesystem::path path_for(std::string_view namespace_id) const;

    [[nodiscard]] bool save(std::string_view namespace_id,
                            uint32_t schema_version,
                            const core::json::JsonVal& payload,
                            std::string* out_error = nullptr) const;

    [[nodiscard]] DocumentLoadResult load(std::string_view namespace_id,
                                          uint32_t current_schema_version,
                                          const DocumentMigrator& migrator = {},
                                          bool persist_migrated = false) const;

    [[nodiscard]] bool exists(std::string_view namespace_id) const;
    bool remove(std::string_view namespace_id) const;
    [[nodiscard]] std::vector<std::string> list_namespaces() const;

private:
    std::filesystem::path root_dir_;
};

} // namespace ark::runtime::data
