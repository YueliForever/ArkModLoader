#include "data/amod_package.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>
#include <unordered_set>

#include "ark/core/binding_profile.hpp"
#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/json.hpp"
#include "data/zip_archive.hpp"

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

bool read_file_bytes(const fs::path& path, std::string& out, size_t max_bytes = 4u * 1024u * 1024u) {
    std::error_code ec;
    const auto sz = fs::file_size(path, ec);
    if (ec || sz > max_bytes) return false;
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return false;
    out.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        ifs.read(out.data(), static_cast<std::streamsize>(sz));
        if (static_cast<uint64_t>(ifs.gcount()) != sz) return false;
    }
    return !ifs.bad();
}

std::string extract_url_host(std::string_view url) {
    const size_t scheme = url.find("://");
    if (scheme == std::string_view::npos) return {};
    const std::string_view proto = url.substr(0, scheme);
    if (to_lower_ascii(proto) != "https" && to_lower_ascii(proto) != "http" &&
        to_lower_ascii(proto) != "file") {
        return {};
    }
    if (to_lower_ascii(proto) == "file") return "localhost";
    std::string_view rest = url.substr(scheme + 3);
    const size_t slash = rest.find('/');
    if (slash != std::string_view::npos) rest = rest.substr(0, slash);
    const size_t at = rest.rfind('@');
    if (at != std::string_view::npos) rest = rest.substr(at + 1);
    const size_t colon = rest.find(':');
    if (colon != std::string_view::npos) rest = rest.substr(0, colon);
    return to_lower_ascii(rest);
}

bool is_official_lowiro_host(std::string_view lower_host) noexcept {
    if (lower_host == "lowiro.com") return true;
    constexpr std::string_view kSuffix = ".lowiro.com";
    return lower_host.size() > kSuffix.size() && lower_host.ends_with(kSuffix);
}

std::vector<core::ModDependency> parse_dependencies_json(const core::json::JsonVal* dep_val) {
    std::vector<core::ModDependency> deps;
    if (!dep_val) return deps;
    if (const auto* arr = dep_val->as_arr()) {
        for (const auto& item : *arr) {
            if (item.is_str()) {
                deps.push_back(core::ModDependency{item.as_str(), core::SemVer{0, 0, 0}});
            } else if (item.is_obj()) {
                const std::string id = item.find("id") ? item.find("id")->as_str() : std::string{};
                if (id.empty()) continue;
                core::SemVer min_v{0, 0, 0};
                if (const auto* mv = item.find("min_version"); mv && mv->is_str()) {
                    if (auto parsed = core::SemVer::parse(mv->as_str())) min_v = *parsed;
                }
                deps.push_back(core::ModDependency{id, min_v});
            }
        }
    } else if (const auto* obj = dep_val->as_obj()) {
        for (const auto& [id, ver_v] : *obj) {
            if (id.empty()) continue;
            core::SemVer min_v{0, 0, 0};
            if (ver_v.is_str()) {
                const std::string ver_str = ver_v.as_str();
                std::string_view sv = ver_str;
                while (!sv.empty() && !std::isdigit(static_cast<unsigned char>(sv.front()))) {
                    sv.remove_prefix(1);
                }
                if (auto parsed = core::SemVer::parse(sv)) min_v = *parsed;
            }
            deps.push_back(core::ModDependency{id, min_v});
        }
    }
    return deps;
}

std::vector<std::string> parse_permissions_json(const core::json::JsonVal* perm_val) {
    std::vector<std::string> out;
    if (!perm_val || !perm_val->is_arr()) return out;
    for (const auto& item : *perm_val->as_arr()) {
        if (item.is_str() && !item.as_str().empty()) {
            out.push_back(item.as_str());
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

bool is_valid_hex_build_id(std::string_view s) noexcept {
    if (s.size() < 16 || s.size() > 64 || (s.size() % 2) != 0) return false;
    for (unsigned char c : s) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok) return false;
    }
    return true;
}

bool is_safe_profile_id_filename(std::string_view s) noexcept {
    if (s.empty() || s.size() > 128 || s.front() == '.' || s.find("..") != std::string_view::npos) {
        return false;
    }
    for (unsigned char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) return false;
    }
    return true;
}

bool is_allowed_profile_payload_path(std::string_view rel) noexcept {
    const std::string lower = to_lower_ascii(rel);
    return lower.ends_with(".profile.json") || lower.ends_with(".facts.json") ||
           lower.ends_with(".md") || lower.ends_with(".txt");
}

std::optional<AmodPackageType> parse_package_type_json(const core::json::JsonVal* val) {
    if (!val) return AmodPackageType::Mod;
    if (!val->is_str()) return std::nullopt;
    const std::string t = to_lower_ascii(val->as_str());
    if (t.empty() || t == "mod") return AmodPackageType::Mod;
    if (t == "profile") return AmodPackageType::Profile;
    return std::nullopt;
}

std::optional<AmodProfileTarget> parse_profile_target_json(const core::json::JsonVal* obj,
                                                           bool require_profile_file,
                                                           std::string* out_err) {
    if (!obj || !obj->is_obj()) {
        if (out_err) *out_err = "Missing or malformed 'profile_target' object";
        return std::nullopt;
    }
    auto get_str = [&](const char* k) -> std::string {
        const auto* v = obj->find(k);
        return (v && v->is_str()) ? v->as_str() : std::string{};
    };
    AmodProfileTarget t;
    t.platform = get_str("platform");
    t.arch = get_str("arch");
    t.build_id = to_lower_ascii(get_str("build_id"));
    t.profile_id = get_str("profile_id");
    t.game_version = get_str("game_version");
    t.profile_file = get_str("profile_file");

    if (t.platform.empty() || t.arch.empty() || !is_valid_hex_build_id(t.build_id)) {
        if (out_err) *out_err = "Invalid platform, arch, or build_id in profile_target";
        return std::nullopt;
    }
    if (!is_safe_profile_id_filename(t.profile_id)) {
        if (out_err) *out_err = "Invalid or unsafe profile_id in profile_target";
        return std::nullopt;
    }
    if (require_profile_file) {
        if (!SecureZipExtractor::is_safe_relative_entry_path(t.profile_file) ||
            !to_lower_ascii(t.profile_file).ends_with(".profile.json")) {
            if (out_err) *out_err = "profile_target.profile_file must be a safe relative *.profile.json path";
            return std::nullopt;
        }
    }
    return t;
}

bool write_bytes_atomic(const fs::path& dst, const std::string& bytes, std::string* out_err) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    if (ec) {
        if (out_err) *out_err = "Failed to create profile destination directory: " + ec.message();
        return false;
    }
    const fs::path tmp = dst.parent_path() / core::path_from_utf8(core::path_to_utf8(dst.filename()) + ".tmp");
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            if (out_err) *out_err = "Failed to open temporary profile file for writing";
            return false;
        }
        ofs.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        ofs.flush();
        if (!ofs.good()) {
            if (out_err) *out_err = "Failed writing temporary profile file";
            return false;
        }
    }
    fs::rename(tmp, dst, ec);
    if (ec) {
        // Windows std::filesystem::rename fails if destination already exists; replace cleanly.
        std::error_code rm_ec;
        fs::remove(dst, rm_ec);
        ec.clear();
        fs::rename(tmp, dst, ec);
        if (ec) {
            fs::remove(tmp, rm_ec);
            if (out_err) *out_err = "Failed to commit profile file atomically: " + ec.message();
            return false;
        }
    }
    return true;
}

} // namespace

void AmodTrustStore::add_key(AmodTrustedKey key) {
    if (key.key_id.empty()) return;
    key.public_key_hex = to_lower_ascii(key.public_key_hex);
    keys_[key.key_id] = std::move(key);
}

bool AmodTrustStore::remove_key(std::string_view key_id) {
    return keys_.erase(std::string(key_id)) > 0;
}

std::optional<AmodTrustedKey> AmodTrustStore::find(std::string_view key_id) const {
    auto it = keys_.find(std::string(key_id));
    if (it == keys_.end()) return std::nullopt;
    return it->second;
}

bool AmodTrustStore::load_keyring(const fs::path& path, std::string& error) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (status.type() == fs::file_type::not_found) return true;
    std::string raw;
    if (ec || !fs::is_regular_file(status) || !read_file_bytes(path, raw, 256 * 1024)) {
        error = "Cannot read local AMOD keyring";
        return false;
    }
    const auto doc = core::json::parse(raw);
    const auto* version = doc ? doc->find("schema_version") : nullptr;
    const auto* value = doc ? doc->find("keys") : nullptr;
    const auto* list = value ? value->as_arr() : nullptr;
    error = "Invalid local AMOD keyring (expected schema version 1)";
    if (!version || !version->is_num() || version->as_num() != 1 || !list) return false;
    AmodTrustStore updated = *this;
    for (const auto& item : *list) {
        const auto string_field = [&](std::string_view name) {
            const auto* field = item.find(name);
            return field ? field->as_str() : std::string{};
        };
        AmodTrustedKey key{string_field("key_id"), string_field("publisher"),
                          to_lower_ascii(string_field("public_key"))};
        uint8_t bytes[32];
        if (key.key_id.empty() || key.key_id.size() > 128 || key.publisher.empty() ||
            !core::crypto::hex_decode(key.public_key_hex, bytes, sizeof(bytes))) return false;
        if (const auto* allow = item.find("allow_native_code")) {
            if (!allow->is_bool()) return false;
            key.allow_native_code = allow->as_bool();
        }
        if (const auto* allow = item.find("allow_binding_profiles")) {
            if (!allow->is_bool()) return false;
            key.allow_binding_profiles = allow->as_bool();
        }
        if (const auto existing = updated.find(key.key_id); existing &&
            (existing->public_key_hex != key.public_key_hex || existing->publisher != key.publisher ||
             existing->allow_native_code != key.allow_native_code ||
             existing->allow_binding_profiles != key.allow_binding_profiles)) {
            error = "Conflicting local AMOD key_id; use a new ID when rotating keys";
            return false;
        }
        updated.add_key(std::move(key));
    }
    *this = std::move(updated);
    error.clear();
    return true;
}

bool AmodTrustStore::load_revocations(const fs::path& path, std::string& error) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (status.type() == fs::file_type::not_found) return true;
    std::string raw;
    if (ec || !fs::is_regular_file(status) || !read_file_bytes(path, raw, 256 * 1024)) {
        error = "Cannot read local AMOD revocations";
        return false;
    }
    const auto doc = core::json::parse(raw);
    const auto* version = doc ? doc->find("schema_version") : nullptr;
    auto ids = revoked_ids_;
    auto keys = revoked_public_keys_;
    const auto read = [&](std::string_view field, auto& output, bool public_key) {
        const auto* value = doc->find(field);
        const auto* list = value ? value->as_arr() : nullptr;
        if (!list) return false;
        for (const auto& item : *list) {
            const std::string text = item.as_str();
            if (text.empty() || text.size() > 128 ||
                (public_key && (text.size() != 64 || text.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos))) {
                return false;
            }
            output.insert(public_key ? to_lower_ascii(text) : text);
        }
        return true;
    };
    if (!version || !version->is_num() || version->as_num() != 1 ||
        !read("key_ids", ids, false) || !read("public_keys", keys, true)) {
        error = "Invalid local AMOD revocations (expected schema version 1)";
        return false;
    }
    revoked_ids_ = std::move(ids);
    revoked_public_keys_ = std::move(keys);
    return true;
}

bool AmodTrustStore::is_revoked(std::string_view key_id, std::string_view public_key_hex) const {
    const auto normalized = to_lower_ascii(public_key_hex);
    if (revoked_ids_.contains(std::string(key_id)) || revoked_public_keys_.contains(normalized)) return true;
    for (const auto& id : revoked_ids_) {
        const auto it = keys_.find(id);
        if (it != keys_.end() && it->second.public_key_hex == normalized) return true;
    }
    return false;
}

bool AmodPackageVerifier::has_amod_extension(const fs::path& path) noexcept {
    return to_lower_ascii(core::path_to_utf8(path.extension())) == ".amod";
}

AmodVerificationResult AmodPackageVerifier::verify_package(const fs::path& amod_path,
                                                           const fs::path& staging_dir,
                                                           const AmodTrustStore* trust_store,
                                                           const AmodVerifyOptions& opts) {
    AmodVerificationResult res;
    std::error_code ec;
    if (!fs::is_regular_file(amod_path, ec)) {
        res.error = "Package file does not exist: " + core::path_to_generic_utf8(amod_path);
        return res;
    }

    fs::remove_all(staging_dir, ec);
    fs::create_directories(staging_dir, ec);

    auto cleanup_staging = [&]() {
        std::error_code rm_ec;
        fs::remove_all(staging_dir, rm_ec);
    };

    // Extract into isolated staging directory (allowing .so/.dll/.dylib ONLY for inspection;
    // any signature/trust failure below deletes staging_dir immediately).
    ZipExtractOptions zopts;
    zopts.allow_native_shared_libs = true;
    if (opts.max_archive_bytes > 0) {
        zopts.max_entry_bytes = opts.max_archive_bytes;
        zopts.max_total_bytes = opts.max_archive_bytes;
    }
    const auto zres = SecureZipExtractor::extract(core::path_to_utf8(amod_path), core::path_to_utf8(staging_dir), zopts);
    if (!zres.ok) {
        cleanup_staging();
        res.error = "Archive extraction failed: " + zres.error;
        return res;
    }

    const fs::path pkg_json_path = staging_dir / "AMOD-META" / "package.json";
    const fs::path sig_json_path = staging_dir / "AMOD-META" / "signature.json";
    const fs::path mod_json_path = staging_dir / "mod.json";

    std::string pkg_raw;
    std::string sig_raw;
    if (!read_file_bytes(pkg_json_path, pkg_raw)) {
        cleanup_staging();
        res.error = "Missing AMOD-META/package.json";
        return res;
    }
    if (!read_file_bytes(sig_json_path, sig_raw)) {
        cleanup_staging();
        res.error = "Missing AMOD-META/signature.json";
        return res;
    }

    // 1. Parse & verify Ed25519 signature over domain-separated AMOD-META/package.json bytes
    std::string parse_err;
    const auto sig_doc = core::json::parse(sig_raw, &parse_err);
    if (!sig_doc || !sig_doc->is_obj()) {
        cleanup_staging();
        res.error = "Invalid AMOD-META/signature.json: " + parse_err;
        return res;
    }
    const std::string algo = sig_doc->find("algorithm") ? to_lower_ascii(sig_doc->find("algorithm")->as_str()) : "";
    const std::string key_id = sig_doc->find("key_id") ? sig_doc->find("key_id")->as_str() : "";
    const std::string pub_hex = sig_doc->find("public_key") ? to_lower_ascii(sig_doc->find("public_key")->as_str()) : "";
    const std::string sig_hex = sig_doc->find("signature") ? to_lower_ascii(sig_doc->find("signature")->as_str()) : "";
    const std::string expected_pkg_sha = sig_doc->find("package_sha256")
                                             ? to_lower_ascii(sig_doc->find("package_sha256")->as_str())
                                             : "";
    if (algo != "ed25519" || key_id.empty() || pub_hex.size() != 64 || sig_hex.size() != 128) {
        cleanup_staging();
        res.error = "Unsupported or malformed Ed25519 signature envelope";
        return res;
    }

    const std::string actual_pkg_sha = core::crypto::sha256_hex(pkg_raw.data(), pkg_raw.size());
    res.package_sha256 = actual_pkg_sha;
    if (!expected_pkg_sha.empty() && expected_pkg_sha != actual_pkg_sha) {
        cleanup_staging();
        res.error = "AMOD-META/package.json SHA-256 mismatch";
        return res;
    }

    std::string signed_payload;
    signed_payload.reserve(kSignatureDomainPrefix.size() + pkg_raw.size());
    signed_payload.append(kSignatureDomainPrefix);
    signed_payload.append(pkg_raw);

    res.signature_valid = core::crypto::ed25519_verify_hex(sig_hex, signed_payload, pub_hex);
    if (!res.signature_valid) {
        cleanup_staging();
        res.error = "Ed25519 signature verification failed";
        return res;
    }

    // Check against trusted publisher keyring
    bool native_allowed_by_key = false;
    bool profiles_allowed_by_key = false;
    if (trust_store) {
        if (trust_store->is_revoked(key_id, pub_hex)) {
            cleanup_staging();
            res.error = "AMOD signing key is locally revoked";
            return res;
        }
        if (const auto tk = trust_store->find(key_id); tk.has_value()) {
            if (tk->public_key_hex != pub_hex) {
                cleanup_staging();
                res.error = "Public key mismatch for trusted key_id '" + key_id + "'";
                return res;
            }
            res.signed_by_trusted_key = true;
            res.publisher = tk->publisher;
            native_allowed_by_key = tk->allow_native_code;
            profiles_allowed_by_key = tk->allow_binding_profiles;
        }
    }
    res.key_id = key_id;

    // 2. Parse AMOD-META/package.json and verify complete payload SHA-256 inventory
    const auto pkg_doc = core::json::parse(pkg_raw, &parse_err);
    if (!pkg_doc || !pkg_doc->is_obj()) {
        cleanup_staging();
        res.error = "Invalid AMOD-META/package.json: " + parse_err;
        return res;
    }
    const auto* schema_v = pkg_doc->find("amod_schema");
    if (!schema_v || !schema_v->is_num() || schema_v->as_int(0) != 1) {
        cleanup_staging();
        res.error = "Unsupported amod_schema version";
        return res;
    }
    const auto parsed_type = parse_package_type_json(pkg_doc->find("package_type"));
    if (!parsed_type) {
        cleanup_staging();
        res.error = "Unsupported package_type in AMOD-META/package.json (expected 'mod' or 'profile')";
        return res;
    }

    AmodPackageMetadata meta;
    meta.amod_schema = 1;
    meta.package_type = *parsed_type;
    meta.id = pkg_doc->find("id") ? pkg_doc->find("id")->as_str() : "";
    meta.name = pkg_doc->find("name") ? pkg_doc->find("name")->as_str() : meta.id;
    const std::string ver_str = pkg_doc->find("version") ? pkg_doc->find("version")->as_str() : "";
    auto parsed_ver = core::SemVer::parse(ver_str);
    if (meta.id.empty() || !parsed_ver) {
        cleanup_staging();
        res.error = "Invalid id or version in AMOD-META/package.json";
        return res;
    }
    meta.version = *parsed_ver;
    meta.loader_api = pkg_doc->find("loader_api") ? pkg_doc->find("loader_api")->as_str() : "";
    meta.publisher = pkg_doc->find("publisher") ? pkg_doc->find("publisher")->as_str() : "";
    meta.key_id = pkg_doc->find("key_id") ? pkg_doc->find("key_id")->as_str() : "";
    meta.native_abi = pkg_doc->find("native_abi") ? pkg_doc->find("native_abi")->as_str() : "";
    meta.permissions = parse_permissions_json(pkg_doc->find("permissions"));
    meta.dependencies = parse_dependencies_json(pkg_doc->find("dependencies"));
    if (meta.package_type == AmodPackageType::Profile) {
        std::string target_err;
        meta.profile_target = parse_profile_target_json(pkg_doc->find("profile_target"), true, &target_err);
        if (!meta.profile_target) {
            cleanup_staging();
            res.error = "Invalid profile .amod metadata: " + target_err;
            return res;
        }
    }
    if (res.publisher.empty()) res.publisher = meta.publisher;
    if (!meta.key_id.empty() && meta.key_id != key_id) {
        cleanup_staging();
        res.error = "key_id mismatch between package.json and signature.json";
        return res;
    }

    const auto* files_obj = pkg_doc->find("files");
    if (!files_obj || !files_obj->is_obj() || files_obj->as_obj()->empty()) {
        cleanup_staging();
        res.error = "AMOD-META/package.json missing non-empty 'files' digest map";
        return res;
    }

    std::unordered_map<std::string, AmodFileDigest> expected_files;
    for (const auto& [rel, info] : *files_obj->as_obj()) {
        if (!SecureZipExtractor::is_safe_relative_entry_path(rel) || rel.starts_with("AMOD-META/")) {
            cleanup_staging();
            res.error = "Invalid file entry in AMOD-META/package.json: " + rel;
            return res;
        }
        if (!info.is_obj()) {
            cleanup_staging();
            res.error = "Malformed file digest entry: " + rel;
            return res;
        }
        AmodFileDigest fd;
        fd.path = rel;
        fd.size = static_cast<uint64_t>(std::max<int64_t>(0, info.find("size") ? info.find("size")->as_int(-1) : -1));
        fd.sha256 = info.find("sha256") ? to_lower_ascii(info.find("sha256")->as_str()) : "";
        if (fd.sha256.size() != 64) {
            cleanup_staging();
            res.error = "Invalid SHA-256 digest in package.json for: " + rel;
            return res;
        }
        meta.files.push_back(fd);
        expected_files.emplace(rel, std::move(fd));
    }

    // Walk every extracted payload file: reject unlisted files & verify exact size + SHA-256
    std::unordered_set<std::string> verified_paths;
    bool has_native_bin = false;
    for (const auto& entry : fs::recursive_directory_iterator(staging_dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        const std::string rel = core::path_to_generic_utf8(fs::relative(entry.path(), staging_dir, ec));
        if (rel == "AMOD-META/package.json" || rel == "AMOD-META/signature.json") continue;
        if (rel.starts_with("AMOD-META/")) {
            cleanup_staging();
            res.error = "Unexpected file in AMOD-META/: " + rel;
            return res;
        }
        auto it = expected_files.find(rel);
        if (it == expected_files.end()) {
            cleanup_staging();
            res.error = "Unlisted payload file in .amod archive: " + rel;
            return res;
        }
        const uint64_t fsz = fs::file_size(entry.path(), ec);
        if (ec || fsz != it->second.size) {
            cleanup_staging();
            res.error = "Payload file size mismatch: " + rel;
            return res;
        }
        std::string hash_err;
        const auto sha = core::crypto::sha256_file(core::path_to_utf8(entry.path()), &hash_err);
        if (!sha || *sha != it->second.sha256) {
            cleanup_staging();
            res.error = "Payload SHA-256 digest mismatch: " + rel;
            return res;
        }
        if (SecureZipExtractor::is_native_shared_lib_filename(rel)) {
            has_native_bin = true;
        }
        verified_paths.insert(rel);
    }
    if (verified_paths.size() != expected_files.size()) {
        cleanup_staging();
        res.error = "One or more files declared in AMOD-META/package.json are missing from archive";
        return res;
    }
    res.contains_native_binary = has_native_bin;

    // 3. Package-type-specific manifest & payload contract validation
    if (meta.package_type == AmodPackageType::Mod) {
        std::string mod_raw;
        if (!read_file_bytes(mod_json_path, mod_raw)) {
            cleanup_staging();
            res.error = "Missing mod.json";
            return res;
        }
        const auto mod_doc = core::json::parse(mod_raw, &parse_err);
        if (!mod_doc || !mod_doc->is_obj()) {
            cleanup_staging();
            res.error = "Invalid mod.json inside .amod: " + parse_err;
            return res;
        }
        const int64_t mv = mod_doc->find("manifest_version") ? mod_doc->find("manifest_version")->as_int(1) : 1;
        if (mv < 2) {
            cleanup_staging();
            res.error = ".amod packages require Manifest v2 (manifest_version >= 2)";
            return res;
        }
        const std::string mod_id = mod_doc->find("id") ? mod_doc->find("id")->as_str() : "";
        const std::string mod_ver_s = mod_doc->find("version") ? mod_doc->find("version")->as_str() : "";
        const std::string mod_api = mod_doc->find("loader_api") ? mod_doc->find("loader_api")->as_str() : "";
        const auto mod_perms = parse_permissions_json(mod_doc->find("permissions"));
        if (mod_id != meta.id || core::SemVer::parse(mod_ver_s) != std::optional{meta.version} ||
            mod_api != meta.loader_api || mod_perms != meta.permissions) {
            cleanup_staging();
            res.error = "mod.json metadata disagrees with signed AMOD-META/package.json";
            return res;
        }
    } else {
        // Signed profile packages carry strictly zero executable/script payloads and exactly one
        // valid Schema v2 BindingProfile JSON matching the signed profile_target metadata.
        if (has_native_bin) {
            cleanup_staging();
            res.error = "Profile .amod package must not contain native shared libraries";
            return res;
        }
        if (!meta.permissions.empty() || !meta.dependencies.empty()) {
            cleanup_staging();
            res.error = "Profile .amod package must not declare mod permissions or dependencies";
            return res;
        }
        size_t profile_json_count = 0;
        for (const auto& [rel, _] : expected_files) {
            if (!is_allowed_profile_payload_path(rel)) {
                cleanup_staging();
                res.error = "Disallowed payload file in profile .amod package (only .profile.json/.facts.json/.md/.txt permitted): " + rel;
                return res;
            }
            if (to_lower_ascii(rel).ends_with(".profile.json")) {
                ++profile_json_count;
            }
        }
        if (profile_json_count != 1u || !expected_files.contains(meta.profile_target->profile_file)) {
            cleanup_staging();
            res.error = "Profile .amod must contain exactly one .profile.json matching profile_target.profile_file";
            return res;
        }
        std::string profile_raw;
        if (!read_file_bytes(staging_dir / meta.profile_target->profile_file, profile_raw)) {
            cleanup_staging();
            res.error = "Unable to read bundled profile JSON: " + meta.profile_target->profile_file;
            return res;
        }
        std::string prof_err;
        const auto parsed_profile = core::BindingProfile::parse_json(profile_raw, &prof_err);
        if (!parsed_profile) {
            cleanup_staging();
            res.error = "Bundled BindingProfile JSON invalid: " + prof_err;
            return res;
        }
        if (parsed_profile->platform != meta.profile_target->platform ||
            parsed_profile->arch != meta.profile_target->arch ||
            to_lower_ascii(parsed_profile->build_id) != meta.profile_target->build_id ||
            parsed_profile->profile_id != meta.profile_target->profile_id) {
            cleanup_staging();
            res.error = "Bundled BindingProfile target metadata disagrees with signed profile_target";
            return res;
        }
    }

    auto api_range = core::SemVerRange::parse(meta.loader_api);
    if (!api_range) {
        cleanup_staging();
        res.error = "Invalid loader_api constraint in .amod: '" + meta.loader_api + "'";
        return res;
    }
    res.loader_api_compatible = api_range->matches(opts.loader_api_version);
    if (!res.loader_api_compatible) {
        cleanup_staging();
        res.error = "Package requires loader_api '" + meta.loader_api + "' (host is " +
                    opts.loader_api_version.to_string() + ")";
        return res;
    }

    // Collect high-risk permissions for caller consent UI
    uint32_t cap_mask = ARK_CAP_NONE;
    for (const auto& p : meta.permissions) {
        cap_mask |= core::ModManifest::parse_capability_name(p);
    }
    res.high_risk_permissions =
        core::ModManifest::capability_names(cap_mask & core::ModManifest::kHighRiskCapabilities);

    // 4. Enforce trust boundaries (native shared libs & profile packages ALWAYS require scoped trusted keys)
    if (meta.package_type == AmodPackageType::Profile &&
        (!res.signed_by_trusted_key || !profiles_allowed_by_key)) {
        cleanup_staging();
        res.error = "Profile .amod rejected: publisher key '" + key_id +
                    "' is not trusted for binding profile distribution";
        return res;
    }
    if (has_native_bin && (!res.signed_by_trusted_key || !native_allowed_by_key)) {
        cleanup_staging();
        res.error = "Native binary .amod rejected: publisher key '" + key_id +
                    "' is not trusted for native code execution";
        return res;
    }
    if (opts.require_trusted_signature && !res.signed_by_trusted_key) {
        cleanup_staging();
        res.error = "Untrusted publisher key '" + key_id + "' (trusted signature required)";
        return res;
    }

    res.raw_package_json = pkg_raw;
    res.raw_signature_json = sig_raw;
    res.metadata = std::move(meta);
    res.ok = true;

    if (!opts.extract_payload) {
        cleanup_staging();
    } else {
        // Strip AMOD-META before caller copies payload into mods/<id>/ or profiles/
        std::error_code rm_ec;
        fs::remove_all(staging_dir / "AMOD-META", rm_ec);
    }
    return res;
}

AmodProfileInstallResult AmodProfileInstaller::install_profile_package(
    const fs::path& amod_path,
    const fs::path& profiles_dir,
    const fs::path& staging_dir,
    const AmodTrustStore* trust_store,
    const AmodProfileInstallOptions& opts) {
    AmodProfileInstallResult out;
    if (profiles_dir.empty()) {
        out.error = "profiles_dir must not be empty";
        return out;
    }
    AmodVerifyOptions vopts;
    vopts.loader_api_version = opts.loader_api_version;
    vopts.require_trusted_signature = true;
    vopts.extract_payload = true;

    const auto vres = AmodPackageVerifier::verify_package(amod_path, staging_dir, trust_store, vopts);
    auto cleanup = [&]() {
        std::error_code ec;
        fs::remove_all(staging_dir, ec);
    };
    if (!vres.ok) {
        cleanup();
        out.error = vres.error;
        return out;
    }
    if (vres.metadata.package_type != AmodPackageType::Profile || !vres.metadata.profile_target) {
        cleanup();
        out.error = "Package is not a signed binding profile .amod (package_type != 'profile')";
        return out;
    }

    const auto& target = *vres.metadata.profile_target;
    if (!opts.expected_platform.empty() && target.platform != opts.expected_platform) {
        cleanup();
        out.error = "Profile target platform mismatch (package='" + target.platform +
                    "', expected='" + opts.expected_platform + "')";
        return out;
    }
    if (!opts.expected_arch.empty() && target.arch != opts.expected_arch) {
        cleanup();
        out.error = "Profile target arch mismatch (package='" + target.arch +
                    "', expected='" + opts.expected_arch + "')";
        return out;
    }
    if (!opts.expected_build_id.empty() && target.build_id != to_lower_ascii(opts.expected_build_id)) {
        cleanup();
        out.error = "Profile target build_id mismatch (package='" + target.build_id +
                    "', expected='" + to_lower_ascii(opts.expected_build_id) + "')";
        return out;
    }

    std::string profile_bytes;
    if (!read_file_bytes(staging_dir / target.profile_file, profile_bytes)) {
        cleanup();
        out.error = "Failed to read verified profile JSON from staging directory";
        return out;
    }

    const fs::path dst = profiles_dir / (target.profile_id + ".profile.json");
    std::string write_err;
    if (!write_bytes_atomic(dst, profile_bytes, &write_err)) {
        cleanup();
        out.error = write_err;
        return out;
    }
    cleanup();

    out.ok = true;
    out.requires_restart = true;
    out.profile_id = target.profile_id;
    out.platform = target.platform;
    out.arch = target.arch;
    out.build_id = target.build_id;
    out.game_version = target.game_version;
    out.installed_path = core::path_to_generic_utf8(dst);
    out.publisher = vres.publisher;
    out.key_id = vres.key_id;
    return out;
}

/* ============================================================================
 * Repository Index Parser, Signature Verifier & Dependency Install Planner
 * ============================================================================ */

bool AmodRepositoryIndex::is_allowed_repository_url(std::string_view url) noexcept {
    if (url.empty()) return false;
    const std::string host = extract_url_host(url);
    if (host.empty()) return false;
    return !is_official_lowiro_host(host);
}

RepoIndexParseResult AmodRepositoryIndex::parse_and_verify(std::string_view index_json,
                                                           const AmodTrustStore* trust_store,
                                                           bool require_trusted_signature) {
    RepoIndexParseResult res;
    std::string parse_err;
    const auto doc = core::json::parse(index_json, &parse_err);
    if (!doc || !doc->is_obj()) {
        res.error = "Invalid repository index JSON: " + parse_err;
        return res;
    }

    const auto* schema_v = doc->find("repo_schema");
    if (!schema_v || !schema_v->is_num() || schema_v->as_int(0) != 1) {
        res.error = "Unsupported repository index repo_schema";
        return res;
    }
    res.repo_schema = 1;
    res.repository_id = doc->find("repository_id") ? doc->find("repository_id")->as_str() : "";
    res.name = doc->find("name") ? doc->find("name")->as_str() : res.repository_id;
    res.base_url = doc->find("base_url") ? doc->find("base_url")->as_str() : "";

    if (!res.base_url.empty() && !is_allowed_repository_url(res.base_url)) {
        res.error = "Repository base_url violates official-server isolation (*.lowiro.com forbidden)";
        return res;
    }

    // Optional repository-level Ed25519 signature over canonical index body (excluding "signature")
    if (const auto* sig_obj = doc->find("signature"); sig_obj && sig_obj->is_obj()) {
        res.signature_present = true;
        const std::string key_id = sig_obj->find("key_id") ? sig_obj->find("key_id")->as_str() : "";
        const std::string pub_hex = sig_obj->find("public_key") ? to_lower_ascii(sig_obj->find("public_key")->as_str()) : "";
        const std::string sig_hex = sig_obj->find("signature") ? to_lower_ascii(sig_obj->find("signature")->as_str()) : "";
        res.signer_key_id = key_id;

        core::json::JsonObject unsigned_obj;
        for (const auto& [k, v] : *doc->as_obj()) {
            if (k != "signature") unsigned_obj.emplace_back(k, v);
        }
        const std::string canonical_body = core::json::serialize(core::json::JsonVal{std::move(unsigned_obj)});
        std::string msg;
        msg.reserve(AmodPackageVerifier::kRepoIndexSignatureDomainPrefix.size() + canonical_body.size());
        msg.append(AmodPackageVerifier::kRepoIndexSignatureDomainPrefix);
        msg.append(canonical_body);

        const bool sig_ok = core::crypto::ed25519_verify_hex(sig_hex, msg, pub_hex);
        if (!sig_ok) {
            res.error = "Repository index Ed25519 signature verification failed";
            return res;
        }
        if (trust_store) {
            if (trust_store->is_revoked(key_id, pub_hex)) {
                res.error = "Repository signing key is locally revoked";
                return res;
            }
            if (const auto tk = trust_store->find(key_id); tk.has_value() && tk->public_key_hex == pub_hex) {
                res.signature_verified = true;
            }
        }
    }
    if (require_trusted_signature && !res.signature_verified) {
        res.error = "Repository index requires a trusted Ed25519 signature";
        return res;
    }

    const auto* pkgs = doc->find("packages");
    if (!pkgs || !pkgs->is_arr()) {
        res.error = "Repository index missing 'packages' array";
        return res;
    }

    for (const auto& item : *pkgs->as_arr()) {
        if (!item.is_obj()) continue;
        RepoPackageEntry e;
        const auto ptype = parse_package_type_json(item.find("package_type"));
        if (!ptype) {
            res.error = "Unsupported package_type in repository index";
            return res;
        }
        e.package_type = *ptype;
        e.id = item.find("id") ? item.find("id")->as_str() : "";
        e.name = item.find("name") ? item.find("name")->as_str() : e.id;
        auto pv = core::SemVer::parse(item.find("version") ? item.find("version")->as_str() : "");
        if (e.id.empty() || !pv) {
            res.error = "Invalid package id/version in repository index";
            return res;
        }
        e.version = *pv;
        e.loader_api = item.find("loader_api") ? item.find("loader_api")->as_str() : "";
        e.loader_api_range = core::SemVerRange::parse(e.loader_api);
        if (!e.loader_api_range) {
            res.error = "Invalid loader_api constraint for package '" + e.id + "'";
            return res;
        }
        if (e.package_type == AmodPackageType::Profile) {
            std::string target_err;
            e.profile_target = parse_profile_target_json(item.find("profile_target"), false, &target_err);
            if (!e.profile_target) {
                res.error = "Profile package '" + e.id + "' invalid profile_target: " + target_err;
                return res;
            }
        }
        e.permissions = parse_permissions_json(item.find("permissions"));
        e.dependencies = parse_dependencies_json(item.find("dependencies"));
        e.native_abi = item.find("native_abi") ? item.find("native_abi")->as_str() : "";
        e.publisher = item.find("publisher") ? item.find("publisher")->as_str() : "";
        e.key_id = item.find("key_id") ? item.find("key_id")->as_str() : "";
        e.download_url = item.find("download_url") ? item.find("download_url")->as_str() : "";
        e.sha256 = item.find("sha256") ? to_lower_ascii(item.find("sha256")->as_str()) : "";
        e.size_bytes = static_cast<uint64_t>(std::max<int64_t>(
            0, item.find("size_bytes") ? item.find("size_bytes")->as_int(0) : 0));

        if (!is_allowed_repository_url(e.download_url)) {
            res.error = "Package '" + e.id + "' download_url rejected (invalid scheme or forbidden *.lowiro.com host)";
            return res;
        }
        if (e.sha256.size() != 64) {
            res.error = "Package '" + e.id + "' missing 64-hex SHA-256 digest";
            return res;
        }
        res.packages.push_back(std::move(e));
    }

    res.ok = true;
    return res;
}

RepoInstallPlan AmodRepositoryIndex::resolve_install_plan(
    const RepoIndexParseResult& index,
    std::string_view target_mod_id,
    const std::unordered_map<std::string, core::SemVer>& installed_mods,
    core::SemVer loader_api_version,
    std::string_view target_abi) {
    RepoInstallPlan plan;
    if (!index.ok) {
        plan.error = "Repository index is not valid";
        return plan;
    }

    // Pick highest compatible version per mod package id
    std::unordered_map<std::string, const RepoPackageEntry*> best_by_id;
    for (const auto& p : index.packages) {
        if (p.package_type != AmodPackageType::Mod) continue;
        if (!p.loader_api_range || !p.loader_api_range->matches(loader_api_version)) continue;
        if (!p.native_abi.empty() && !target_abi.empty() && p.native_abi != target_abi) continue;
        auto it = best_by_id.find(p.id);
        if (it == best_by_id.end() || p.version > it->second->version) {
            best_by_id[p.id] = &p;
        }
    }

    std::unordered_set<std::string> visiting;
    std::unordered_set<std::string> visited;

    auto dfs = [&](auto&& self, const std::string& id, const core::SemVer& min_ver) -> bool {
        if (auto inst_it = installed_mods.find(id);
            inst_it != installed_mods.end() && inst_it->second >= min_ver && id != target_mod_id) {
            return true;
        }
        if (visited.count(id) > 0) return true;
        if (!visiting.insert(id).second) {
            plan.error = "Dependency cycle detected involving package '" + id + "'";
            return false;
        }
        auto it = best_by_id.find(id);
        if (it == best_by_id.end()) {
            plan.error = "No compatible package found in repository index for '" + id + "'";
            return false;
        }
        const RepoPackageEntry& pkg = *it->second;
        if (pkg.version < min_ver) {
            plan.error = "Repository version " + pkg.version.to_string() + " for '" + id +
                         "' does not satisfy >= " + min_ver.to_string();
            return false;
        }
        for (const auto& dep : pkg.dependencies) {
            if (!self(self, dep.id, dep.min_version)) return false;
        }
        visiting.erase(id);
        visited.insert(id);
        plan.packages_to_install.push_back(pkg);
        return true;
    };

    if (!dfs(dfs, std::string(target_mod_id), core::SemVer{0, 0, 0})) {
        plan.packages_to_install.clear();
        return plan;
    }

    plan.ok = true;
    return plan;
}

std::optional<RepoPackageEntry> AmodRepositoryIndex::resolve_profile_package(
    const RepoIndexParseResult& index,
    std::string_view platform,
    std::string_view arch,
    std::string_view build_id,
    core::SemVer loader_api_version) {
    if (!index.ok || platform.empty() || arch.empty() || build_id.empty()) {
        return std::nullopt;
    }
    const std::string want_build = to_lower_ascii(build_id);
    const RepoPackageEntry* best = nullptr;
    for (const auto& p : index.packages) {
        if (p.package_type != AmodPackageType::Profile || !p.profile_target) continue;
        if (!p.loader_api_range || !p.loader_api_range->matches(loader_api_version)) continue;
        if (p.profile_target->platform != platform ||
            p.profile_target->arch != arch ||
            p.profile_target->build_id != want_build) {
            continue;
        }
        if (!best || p.version > best->version) {
            best = &p;
        }
    }
    if (!best) return std::nullopt;
    return *best;
}

} // namespace ark::runtime::data
