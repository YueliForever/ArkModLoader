#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "ark/core/manifest.hpp"
#include "data/amod_package.hpp"

namespace ark::runtime::data {

struct StagedPrivateNativeLib {
    std::string staged_path;
    std::string sha256;
    uint64_t size_bytes = 0;
    uint32_t mode_octal = 0;
    std::string key_id;
    std::string publisher;
    std::string native_abi;
    bool reused_existing = false;
};

/**
 * Manages Ed25519-signed `.amod` native shared library attestations and stages
 * verified `lib*.so` binaries into `<private_files_dir>/native_cache/<sha256>.so`
 * with `fsync` + `close` + `chmod(0400)` (Android 14+ Safer DCL read-only invariant).
 *
 * Fail-closed security invariants:
 *  - Only `.amod` packages signed by a non-revoked trusted Ed25519 key with
 *    `allow_native_code == true` can produce a valid attestation.
 *  - Every staged binary is content-addressed by its verified SHA-256 digest and
 *    locked strictly read-only (`0400` on POSIX, read-only attribute on Windows)
 *    before `dlopen`.
 *  - Symlinks, path traversal, wrong ABI, missing attestations, tampered bytes,
 *    or writable permissions are unconditionally rejected.
 */
class PrivateNativeDclStore {
public:
    static constexpr uint64_t kMaxNativeLibraryBytes = 64u * 1024u * 1024u;
    static constexpr std::string_view kNativeCacheDirName = "native_cache";
    static constexpr std::string_view kAttestationsDirName = "attestations";

    [[nodiscard]] static bool is_safe_library_filename(std::string_view name) noexcept;
    [[nodiscard]] static bool is_valid_sha256_hex(std::string_view hex) noexcept;
    [[nodiscard]] static bool is_valid_elf64_aarch64_dso(std::string_view bytes) noexcept;

    [[nodiscard]] static std::filesystem::path native_cache_dir(
        const std::filesystem::path& private_files_dir);
    [[nodiscard]] static std::filesystem::path attestation_dir(
        const std::filesystem::path& private_files_dir,
        std::string_view mod_id);

    /**
     * Atomically stores signed `AMOD-META/package.json` and `AMOD-META/signature.json`
     * for a verified native `.amod` mod inside `<private_files_dir>/native_cache/attestations/<mod_id>/`.
     */
    static bool record_attestation(const std::filesystem::path& private_files_dir,
                                   std::string_view mod_id,
                                   std::string_view package_json,
                                   std::string_view signature_json,
                                   std::string* out_error = nullptr);

    /**
     * Removes any stored signed native attestation for `mod_id` (used when a mod is
     * deleted or replaced by an unsigned archive).
     */
    static void clear_attestation(const std::filesystem::path& private_files_dir,
                                  std::string_view mod_id);

    [[nodiscard]] static bool has_attestation(const std::filesystem::path& private_files_dir,
                                              std::string_view mod_id);

    /**
     * Counts verified `*.so` binaries currently present in `<private_files_dir>/native_cache/`.
     */
    [[nodiscard]] static size_t count_staged_libraries(
        const std::filesystem::path& private_files_dir);

    /**
     * Re-verifies the stored Ed25519 signature + trust store (including revocations
     * and `allow_native_code == true`) + SHA-256 inventory, then stages the verified
     * `lib*.so` bytes into `<private_files_dir>/native_cache/<sha256>.so` via
     * write -> `fsync` -> `close` -> `chmod(0400)` -> atomic rename.
     */
    [[nodiscard]] static std::optional<StagedPrivateNativeLib> verify_and_stage(
        const std::filesystem::path& private_files_dir,
        const core::ModManifest& manifest,
        const AmodTrustStore& trust_store,
        std::string_view expected_abi,
        const core::SemVer& loader_api_version,
        std::string* out_error = nullptr);

    /**
     * Defense-in-depth check invoked immediately before `dlopen(staged_path)`:
     * confirms `staged_path` lives directly inside `native_cache_dir`, is a regular
     * non-symlink file locked read-only (`0400` on POSIX), and matches `expected_sha256`.
     */
    static bool verify_readonly_dcl_file(const std::filesystem::path& staged_path,
                                         const std::filesystem::path& expected_cache_dir,
                                         std::string_view expected_sha256,
                                         std::string* out_error = nullptr);
};

} // namespace ark::runtime::data
