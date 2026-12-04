#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/manifest.hpp"

namespace ark::runtime::data {

/**
 * Trusted Ed25519 publisher key entry for `.amod` package verification.
 */
struct AmodTrustedKey {
    std::string key_id;
    std::string publisher;
    std::string public_key_hex; /* 64 lowercase hex chars (32-byte Ed25519 public key) */
    bool allow_native_code = false;
    bool allow_binding_profiles = false; /* Required for package_type == "profile" */
};

enum class AmodPackageType : uint8_t {
    Mod = 0,     /* Standard Lua or native C-ABI mod package ("mod") */
    Profile = 1, /* Signed runtime BindingProfile hot-update package ("profile") */
};

[[nodiscard]] constexpr std::string_view amod_package_type_name(AmodPackageType type) noexcept {
    switch (type) {
        case AmodPackageType::Mod: return "mod";
        case AmodPackageType::Profile: return "profile";
    }
    return "mod";
}

struct AmodProfileTarget {
    std::string platform;     /* e.g. "android-arm64", "ios-arm64" */
    std::string arch;         /* e.g. "arm64-v8a", "arm64" */
    std::string build_id;     /* Full lowercase hex Build-ID / Mach-O UUID */
    std::string profile_id;   /* e.g. "android-arm64-831159a0" */
    std::string game_version; /* Optional informational game version string */
    std::string profile_file; /* Relative archive path to the bundled .profile.json */
};

class AmodTrustStore {
public:
    void add_key(AmodTrustedKey key);
    bool remove_key(std::string_view key_id);
    [[nodiscard]] std::optional<AmodTrustedKey> find(std::string_view key_id) const;
    [[nodiscard]] bool load_keyring(const std::filesystem::path& path, std::string& error);
    [[nodiscard]] bool load_revocations(const std::filesystem::path& path, std::string& error);
    [[nodiscard]] bool is_revoked(std::string_view key_id, std::string_view public_key_hex) const;
    [[nodiscard]] bool empty() const noexcept { return keys_.empty(); }
    [[nodiscard]] size_t size() const noexcept { return keys_.size(); }

private:
    std::unordered_map<std::string, AmodTrustedKey> keys_;
    std::unordered_set<std::string> revoked_ids_;
    std::unordered_set<std::string> revoked_public_keys_;
};

struct AmodFileDigest {
    std::string path;
    uint64_t size = 0;
    std::string sha256;
};

struct AmodPackageMetadata {
    uint32_t amod_schema = 0;
    AmodPackageType package_type = AmodPackageType::Mod;
    std::string id;
    std::string name;
    core::SemVer version{};
    std::string loader_api;
    std::string publisher;
    std::string key_id;
    std::string native_abi;
    std::optional<AmodProfileTarget> profile_target;
    std::vector<std::string> permissions;
    std::vector<core::ModDependency> dependencies;
    std::vector<AmodFileDigest> files;
};

struct AmodVerifyOptions {
    core::SemVer loader_api_version = core::ModManifest::current_loader_api_version();
    bool require_trusted_signature = false; /* Always enforced as true when package contains native code */
    bool extract_payload = false;           /* Keep verified payload files inside `staging_dir` on success */
    uint64_t max_archive_bytes = 0;         /* Optional byte cap for extraction (0 = ZipExtractOptions default) */
};

struct AmodVerificationResult {
    bool ok = false;
    bool signature_valid = false;
    bool signed_by_trusted_key = false;
    bool contains_native_binary = false;
    bool loader_api_compatible = false;
    std::string publisher;
    std::string key_id;
    std::string package_sha256;
    std::string raw_package_json;
    std::string raw_signature_json;
    AmodPackageMetadata metadata;
    std::vector<std::string> high_risk_permissions;
    std::string error;
};

/**
 * Verifies a signed `.amod` package archive (ZIP container with Manifest v2 `mod.json`,
 * `AMOD-META/package.json` SHA-256 inventory, and RFC 8032 Ed25519 `AMOD-META/signature.json`).
 *
 * Security invariants (fail-closed):
 *  - Every payload file must match its exact byte size & SHA-256 digest; extra/missing files fail.
 *  - `mod.json` (Manifest v2) id, version, loader_api, and permissions must match `package.json`.
 *  - Native shared libraries (`.so`/`.dll`/`.dylib`) are ONLY permitted when signed by a
 *    trusted key with `allow_native_code == true`.
 */
class AmodPackageVerifier {
public:
    static constexpr std::string_view kSignatureDomainPrefix = "ARK-AMOD-SIG-V1\n";
    static constexpr std::string_view kRepoIndexSignatureDomainPrefix = "ARK-REPO-INDEX-V1\n";

    [[nodiscard]] static bool has_amod_extension(const std::filesystem::path& path) noexcept;

    [[nodiscard]] static AmodVerificationResult verify_package(
        const std::filesystem::path& amod_path,
        const std::filesystem::path& staging_dir,
        const AmodTrustStore* trust_store = nullptr,
        const AmodVerifyOptions& opts = {});
};

struct AmodProfileInstallOptions {
    core::SemVer loader_api_version = core::ModManifest::current_loader_api_version();
    std::string expected_platform; /* Optional target filter: reject mismatched platform when non-empty */
    std::string expected_arch;     /* Optional target filter: reject mismatched arch when non-empty */
    std::string expected_build_id; /* Optional target filter: reject mismatched build_id when non-empty */
};

struct AmodProfileInstallResult {
    bool ok = false;
    bool requires_restart = false;
    std::string profile_id;
    std::string platform;
    std::string arch;
    std::string build_id;
    std::string game_version;
    std::string installed_path;
    std::string publisher;
    std::string key_id;
    std::string error;
};

class AmodProfileInstaller {
public:
    /**
     * Verifies a signed `package_type: "profile"` `.amod` package against `trust_store`
     * (requiring `allow_binding_profiles == true`, exact SHA-256 inventory, zero script/binary
     * payloads, and valid Schema v2 `BindingProfile` matching signed target metadata), then
     * atomically installs `<profile_id>.profile.json` into `profiles_dir` for the next boot.
     */
    [[nodiscard]] static AmodProfileInstallResult install_profile_package(
        const std::filesystem::path& amod_path,
        const std::filesystem::path& profiles_dir,
        const std::filesystem::path& staging_dir,
        const AmodTrustStore* trust_store,
        const AmodProfileInstallOptions& opts = {});
};

/* ============================================================================
 * Mod Repository Index Schema v1 (Official-Server Red-Line Protected)
 * ============================================================================ */

struct RepoPackageEntry {
    AmodPackageType package_type = AmodPackageType::Mod;
    std::string id;
    std::string name;
    core::SemVer version{};
    std::string loader_api;
    std::optional<core::SemVerRange> loader_api_range;
    std::optional<AmodProfileTarget> profile_target;
    std::vector<std::string> permissions;
    std::vector<core::ModDependency> dependencies;
    std::string native_abi;
    std::string publisher;
    std::string key_id;
    std::string download_url;
    std::string sha256;
    uint64_t size_bytes = 0;
};

struct RepoIndexParseResult {
    bool ok = false;
    uint32_t repo_schema = 0;
    std::string repository_id;
    std::string name;
    std::string base_url;
    bool signature_present = false;
    bool signature_verified = false;
    std::string signer_key_id;
    std::vector<RepoPackageEntry> packages;
    std::string error;
};

struct RepoInstallPlan {
    bool ok = false;
    std::vector<RepoPackageEntry> packages_to_install; /* Topological order: dependencies first */
    std::string error;
};

class AmodRepositoryIndex {
public:
    /* Rejects any URL whose host targets official Arcaea servers (`*.lowiro.com`). */
    [[nodiscard]] static bool is_allowed_repository_url(std::string_view url) noexcept;

    [[nodiscard]] static RepoIndexParseResult parse_and_verify(
        std::string_view index_json,
        const AmodTrustStore* trust_store = nullptr,
        bool require_trusted_signature = false);

    [[nodiscard]] static RepoInstallPlan resolve_install_plan(
        const RepoIndexParseResult& index,
        std::string_view target_mod_id,
        const std::unordered_map<std::string, core::SemVer>& installed_mods = {},
        core::SemVer loader_api_version = core::ModManifest::current_loader_api_version(),
        std::string_view target_abi = {});

    /**
     * Resolves the highest-version compatible signed BindingProfile `.amod` package for a
     * specific `(platform, arch, build_id)` target from a verified repository index.
     */
    [[nodiscard]] static std::optional<RepoPackageEntry> resolve_profile_package(
        const RepoIndexParseResult& index,
        std::string_view platform,
        std::string_view arch,
        std::string_view build_id,
        core::SemVer loader_api_version = core::ModManifest::current_loader_api_version());
};

} // namespace ark::runtime::data
