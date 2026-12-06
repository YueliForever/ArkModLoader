#include "mod_discovery/hot_reload_manager.hpp"

#include "wasm_host/wasm_host_port.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_set>

#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/crypto.hpp"
#include "ark/core/result.hpp"
#include "data/amod_package.hpp"
#include "data/atomic_document_store.hpp"
#include "data/private_native_dcl.hpp"
#include "data/zip_archive.hpp"
#include "host/native_extension_lifecycle.hpp"
#include "host/registry_port.hpp"

namespace ark::runtime {

namespace fs = std::filesystem;

namespace {

uint64_t next_archive_stage_seq() noexcept {
    static std::atomic<uint64_t> seq{1};
    return seq.fetch_add(1, std::memory_order_relaxed);
}

bool has_zip_extension(const fs::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".zip";
}

bool has_archive_extension(const fs::path& p) {
    return has_zip_extension(p) || data::AmodPackageVerifier::has_amod_extension(p);
}

std::optional<data::AmodTrustStore> build_trust_store(const std::vector<AmodTrustedPublisher>& pubs,
                                                     std::string_view base_dir,
                                                     std::string& error) {
    data::AmodTrustStore store;
    for (const auto& p : pubs) {
        store.add_key(data::AmodTrustedKey{
            p.key_id, p.publisher, p.public_key_hex, p.allow_native_code, p.allow_binding_profiles});
    }
    if (!base_dir.empty()) {
        const fs::path root(base_dir);
        if (!store.load_keyring(root / "amod_trust.json", error) ||
            !store.load_revocations(root / "amod_revocations.json", error)) return std::nullopt;
    }
    return store;
}

std::string sanitize_group_folder_name(std::string_view raw) {
    std::string out;
    out.reserve(std::min<size_t>(raw.size(), 96u));
    for (unsigned char c : raw) {
        if (out.size() >= 96u) break;
        if (c < 0x20u || c == '/' || c == '\\' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            if (!out.empty() && out.back() != '_') out.push_back('_');
        } else if (c == ' ') {
            if (!out.empty() && out.back() != '_') out.push_back('_');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    // Strip any ".." path traversal tokens
    size_t pos = 0;
    while ((pos = out.find("..")) != std::string::npos) {
        out.replace(pos, 2, "_");
    }
    while (!out.empty() && (out.front() == '.' || out.front() == '_')) out.erase(out.begin());
    while (!out.empty() && (out.back() == '.' || out.back() == '_')) out.pop_back();
    if (out.empty()) out = "imported_mods";
    return out;
}

bool is_strictly_inside_root(const fs::path& target_canon, const fs::path& root_canon) {
    const std::string root_str = root_canon.generic_string();
    const std::string target_str = target_canon.generic_string();
    return !root_str.empty() &&
           target_str.size() > root_str.size() + 1 &&
           target_str.compare(0, root_str.size(), root_str) == 0 &&
           target_str[root_str.size()] == '/';
}

void prune_empty_ancestors(fs::path dir, const fs::path& root_canon) {
    std::error_code ec;
    while (!dir.empty()) {
        const fs::path canon = fs::weakly_canonical(dir, ec);
        if (ec || !is_strictly_inside_root(canon, root_canon)) break;
        if (!fs::is_directory(canon, ec) || !fs::is_empty(canon, ec)) break;
        fs::remove(canon, ec);
        if (ec) break;
        dir = dir.parent_path();
    }
}

struct ScopedDirCleanup {
    fs::path dir;
    ~ScopedDirCleanup() {
        if (!dir.empty()) {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    }
};

struct InstallBatchItem {
    std::string id;
    fs::path src_dir;
    fs::path dst_dir;
    fs::path orig_dir;
    fs::path staged_dir;
    fs::path backup_dir;
    fs::path backup_orig_dir;
    std::optional<bool> existed_before;
};

bool paths_refer_to_same_dir(const fs::path& a, const fs::path& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec_a;
    std::error_code ec_b;
    const fs::path ca = fs::weakly_canonical(a, ec_a);
    const fs::path cb = fs::weakly_canonical(b, ec_b);
    if (!ec_a && !ec_b) return ca == cb;
    return a.lexically_normal() == b.lexically_normal();
}

using PersistenceResult = core::Result<std::monostate>;

PersistenceResult io_failure(std::string message) {
    return PersistenceResult::failure({core::ErrorCode::IoError, std::move(message)});
}

bool directory_present(const fs::path& path, bool& present, std::string& error) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    present = false;
    if (status.type() == fs::file_type::not_found &&
        (!ec || ec == std::errc::no_such_file_or_directory)) return true;
    if (ec || !fs::is_directory(status)) {
        error = "Cannot use mod directory '" + path.generic_string() + "': " +
                (ec ? ec.message() : "not a directory");
        return false;
    }
    present = true;
    return true;
}

bool contained_path(const fs::path& path, const fs::path& parent) {
    std::error_code ec;
    const auto canonical = path.empty() ? fs::path{} : fs::weakly_canonical(path, ec);
    return !ec && is_strictly_inside_root(canonical, parent);
}

class InstallTransaction {
public:
    explicit InstallTransaction(fs::path root) : root_(std::move(root)) {}

    PersistenceResult stage(const HotReloadConfig& config,
                            const std::function<std::string(const fs::path&)>& prepare = {}) {
        std::error_code ec;
        do {
            dir_ = root_ / (".ark_tx_" + std::to_string(next_archive_stage_seq()));
            if (fs::create_directory(dir_, ec)) break;
            if (ec) return io_failure("Failed to create install transaction: " + ec.message());
        } while (true);
        ScopedDirCleanup cleanup{dir_};
        for (const auto* name : {"new", "bak_dst", "bak_prior"}) {
            fs::create_directory(dir_ / name, ec);
            if (ec) return io_failure("Failed to prepare staging directory: " + ec.message());
        }
        for (auto& item : items) {
            item.staged_dir = dir_ / "new" / item.id;
            item.backup_dir = dir_ / "bak_dst" / item.id;
            if (!item.orig_dir.empty()) item.backup_orig_dir = dir_ / "bak_prior" / item.id;
            if (!valid_member(item)) return io_failure("Invalid install paths for '" + item.id + "'");

            std::string error;
            bool destination_exists = false;
            if (!directory_present(item.dst_dir, destination_exists, error)) return io_failure(error);
            item.existed_before = destination_exists;
            if (config.stage_mod_dir) {
                if (!config.stage_mod_dir(item.id, item.src_dir.generic_string(),
                                          item.staged_dir.generic_string(), error) && error.empty()) {
                    error = "staging callback failed";
                }
            } else {
                auto options = fs::copy_options::recursive;
                if (prepare) options |= fs::copy_options::skip_symlinks;
                fs::copy(item.src_dir, item.staged_dir, options, ec);
                if (ec) error = ec.message();
            }
            if (error.empty() && prepare) error = prepare(item.staged_dir);
            if (!error.empty() || !fs::is_regular_file(item.staged_dir / "mod.json", ec)) {
                return io_failure("Failed to copy mod '" + item.id + "': " +
                                  (error.empty() ? "staged mod.json missing" : error));
            }
        }
        auto prepared = save_journal(config, "swapping");
        if (prepared.ok()) cleanup.dir.clear();
        return prepared;
    }

    PersistenceResult swap(const HotReloadConfig& config) {
        auto rename_step = [&](const InstallBatchItem& item, const fs::path& from,
                               const fs::path& to, std::string& error) {
            if (config.rename_mod_dir) {
                return config.rename_mod_dir(item.id, from.generic_string(), to.generic_string(), error);
            }
            return rename_directory(from, to, error);
        };
        std::error_code ec;
        fs::create_directories(items.front().dst_dir.parent_path(), ec);
        if (ec) return io_failure("Failed to create target mod directory: " + ec.message());
        for (const auto& item : items) {
            std::string error;
            if (!item.orig_dir.empty() && !rename_step(item, item.orig_dir, item.backup_orig_dir, error))
                return io_failure("Failed to back up original mod '" + item.id + "': " + error);
            if (item.existed_before.value_or(false) && !rename_step(item, item.dst_dir, item.backup_dir, error))
                return io_failure("Failed to back up destination '" + item.id + "': " + error);
            if (!rename_step(item, item.staged_dir, item.dst_dir, error))
                return io_failure("Failed to activate mod '" + item.id + "': " + error);
        }
        return save_journal(config, "committed");
    }

    PersistenceResult load(const fs::path& dir) {
        dir_ = dir;
        bool legacy_schema_v1 = false;
        const auto doc = data::load_versioned_document(
            dir_ / "tx_journal.dat",
            "mod_install_tx",
            2,
            [&](uint32_t from_version, core::json::JsonVal& payload) -> bool {
                if (from_version != 1 || !payload.is_obj()) return false;
                legacy_schema_v1 = true;
                return true;
            },
            /*persist_migrated=*/false);
        if (doc.status == data::DocumentLoadStatus::NotFound) {
            std::error_code ec;
            for (const auto* name : {"bak_dst", "bak_prior"}) {
                const auto backup = dir_ / name;
                if (fs::exists(backup, ec) && !fs::is_empty(backup, ec)) {
                    return io_failure("Install journal missing while backups remain");
                }
                if (ec) return io_failure(ec.message());
            }
            return PersistenceResult::success({});
        }
        if (!doc.ok() || !doc.payload.is_obj()) return io_failure("Unreadable install journal: " + doc.error);

        const auto state = string_field(doc.payload, "state");
        if (state != "swapping" && state != "committed") return io_failure("Unknown install journal state");
        committed = state == "committed";
        group_created = string_field(doc.payload, "created_group_dir");
        if (!group_created.empty() && !live_path(group_created)) return io_failure("Invalid install group path");
        const auto* entries = doc.payload.find("entries");
        if (!entries || !entries->is_arr() || entries->as_arr()->empty()) {
            return io_failure("Missing install journal entries");
        }
        for (const auto& entry : *entries->as_arr()) {
            InstallBatchItem item;
            item.id = string_field(entry, "mod_id");
            item.dst_dir = string_field(entry, "dst_dir");
            item.staged_dir = string_field(entry, "staged_dir");
            if (legacy_schema_v1) {
                item.orig_dir = string_field(entry, "prior_dir");
                item.backup_dir = string_field(entry, "backup_dst_dir");
                item.backup_orig_dir = string_field(entry, "backup_prior_dir");
            } else {
                item.orig_dir = string_field(entry, "orig_dir");
                item.backup_dir = string_field(entry, "backup_dir");
                item.backup_orig_dir = string_field(entry, "backup_orig_dir");
                const auto* existed = entry.find("existed_before");
                if (!existed || !existed->is_bool()) return io_failure("Missing original destination status");
                item.existed_before = existed->as_bool();
                if (paths_refer_to_same_dir(item.orig_dir, item.dst_dir)) item.orig_dir.clear();
            }
            if (!valid_member(item)) return io_failure("Invalid install journal member: " + item.id);
            items.push_back(std::move(item));
        }
        return PersistenceResult::success({});
    }

    PersistenceResult rollback() const {
        std::string error;
        std::string first_error;
        for (auto it = items.rbegin(); it != items.rend(); ++it) {
            if (!restore_destination(*it, error) && first_error.empty()) first_error = error;
            if (!it->orig_dir.empty() && !restore_original(*it, error) && first_error.empty()) {
                first_error = error;
            }
        }
        if (!first_error.empty()) return io_failure(std::move(first_error));
        if (!group_created.empty()) prune_empty_ancestors(group_created, root_);
        return cleanup();
    }

    PersistenceResult cleanup() const {
        const auto retired = root_ / (".ark_install_gc_" + dir_.filename().string());
        std::error_code ec;
        fs::remove_all(retired, ec);
        if (ec) return io_failure("Failed to clear retired install transaction: " + ec.message());
        fs::rename(dir_, retired, ec);
        if (ec) return io_failure("Failed to retire install transaction: " + ec.message());
        // A crash during deletion can leave no journal, but this name records that cleanup is safe.
        fs::remove_all(retired, ec);
        return PersistenceResult::success({});
    }

    void prune_previous_group_dirs() const {
        for (const auto& item : items) {
            if (!item.orig_dir.empty()) prune_empty_ancestors(item.orig_dir.parent_path(), root_);
        }
    }

    std::vector<InstallBatchItem> items;
    fs::path group_created;
    bool committed = false;

private:
    static std::string string_field(const core::json::JsonVal& object, const char* key) {
        const auto* value = object.find(key);
        return (value && value->is_str()) ? value->as_str() : "";
    }

    bool live_path(const fs::path& path) const {
        std::error_code ec;
        const auto canonical = path.empty() ? fs::path{} : fs::weakly_canonical(path, ec);
        if (ec || !is_strictly_inside_root(canonical, root_)) return false;
        const auto relative = canonical.lexically_relative(root_);
        return !relative.empty() && !relative.begin()->generic_string().starts_with(".ark_");
    }

    bool valid_member(const InstallBatchItem& item) const {
        std::error_code ec;
        const auto canonical_tx = fs::weakly_canonical(dir_, ec);
        if (ec) return false;
        const auto valid_slot = [&](const fs::path& path, std::string_view kind) {
            return contained_path(path, canonical_tx) &&
                   paths_refer_to_same_dir(path, dir_ / kind / item.id);
        };
        return !item.id.empty() && item.dst_dir.filename().string() == item.id &&
               live_path(item.dst_dir) && valid_slot(item.staged_dir, "new") &&
               valid_slot(item.backup_dir, "bak_dst") &&
               (item.orig_dir.empty() || (live_path(item.orig_dir) &&
                !paths_refer_to_same_dir(item.dst_dir, item.orig_dir) &&
                valid_slot(item.backup_orig_dir, "bak_prior")));
    }

    static bool rename_directory(const fs::path& from, const fs::path& to, std::string& error) {
        std::error_code ec;
        fs::rename(from, to, ec);
        if (!ec) return true;
        error = "Cannot rename '" + from.generic_string() + "' to '" + to.generic_string() + "': " + ec.message();
        return false;
    }

    static bool restore_backup(const fs::path& backup, const fs::path& original, std::string& error) {
        std::error_code ec;
        fs::create_directories(original.parent_path(), ec);
        if (ec) {
            error = "Cannot recreate original mod parent directory: " + ec.message();
            return false;
        }
        return rename_directory(backup, original, error);
    }

    static bool restore_destination(const InstallBatchItem& item, std::string& error) {
        bool destination = false, backup = false, staged = false;
        if (!directory_present(item.dst_dir, destination, error) ||
            !directory_present(item.backup_dir, backup, error) ||
            !directory_present(item.staged_dir, staged, error)) return false;
        if (backup) {
            if (destination) {
                if (staged) {
                    error = "Conflicting install directories for '" + item.id + "'";
                    return false;
                }
                if (!rename_directory(item.dst_dir, item.staged_dir, error)) return false;
            }
            return restore_backup(item.backup_dir, item.dst_dir, error);
        }
        if (!item.existed_before && !staged && destination) {
            // A schema-1 journal cannot distinguish restored data from a newly installed folder.
            error = "Ambiguous legacy install destination '" + item.dst_dir.generic_string() + "'";
            return false;
        }
        if (item.existed_before.value_or(false) && !destination) {
            error = "Missing original install destination '" + item.dst_dir.generic_string() + "'";
            return false;
        }
        if (item.existed_before == false && !staged && destination) {
            return rename_directory(item.dst_dir, item.staged_dir, error);
        }
        return true;
    }

    static bool restore_original(const InstallBatchItem& item, std::string& error) {
        bool original = false, backup = false;
        if (!directory_present(item.orig_dir, original, error) ||
            !directory_present(item.backup_orig_dir, backup, error)) return false;
        if (original && !backup) return true;
        if (original == backup) {
            error = "Cannot locate a unique original install for '" + item.id + "'";
            return false;
        }
        return restore_backup(item.backup_orig_dir, item.orig_dir, error);
    }

    PersistenceResult save_journal(const HotReloadConfig& config, std::string_view state) const {
        if (config.allow_install_journal_write && !config.allow_install_journal_write(state)) {
            return io_failure("Install transaction journal write rejected (" + std::string(state) + ")");
        }
        core::json::JsonArray entries;
        entries.reserve(items.size());
        for (const auto& item : items) {
            core::json::JsonObject entry;
            entry.emplace_back("mod_id", core::json::JsonVal{item.id});
            entry.emplace_back("dst_dir", core::json::JsonVal{item.dst_dir.generic_string()});
            const auto& original = item.orig_dir.empty() && item.existed_before.value()
                ? item.dst_dir : item.orig_dir;
            entry.emplace_back("orig_dir", core::json::JsonVal{original.generic_string()});
            entry.emplace_back("backup_dir", core::json::JsonVal{item.backup_dir.generic_string()});
            entry.emplace_back("backup_orig_dir", core::json::JsonVal{item.backup_orig_dir.generic_string()});
            entry.emplace_back("staged_dir", core::json::JsonVal{item.staged_dir.generic_string()});
            entry.emplace_back("existed_before", core::json::JsonVal{item.existed_before.value()});
            entries.emplace_back(core::json::JsonVal{std::move(entry)});
        }
        core::json::JsonObject root;
        root.emplace_back("state", core::json::JsonVal{std::string(state)});
        root.emplace_back("created_group_dir", core::json::JsonVal{group_created.generic_string()});
        root.emplace_back("entries", core::json::JsonVal{std::move(entries)});
        std::string error;
        if (!data::save_versioned_document(dir_ / "tx_journal.dat", "mod_install_tx", 2,
                                           core::json::JsonVal{std::move(root)}, &error)) {
            return io_failure("Failed to write install transaction journal (" + std::string(state) + "): " + error);
        }
        return PersistenceResult::success({});
    }

    fs::path root_;
    fs::path dir_;
};

} // namespace

HotReloadManager::HotReloadManager(HotReloadConfig config)
    : b_(std::move(config)), trusted_publishers_(b_.trusted_publishers) {
    {
        std::lock_guard lock(mutex_);
        load_toggle_overrides_locked();
    }
    recover_interrupted_installs();
}

void HotReloadManager::recover_interrupted_installs() {
    std::lock_guard install_lock(install_mutex_);
    (void)recover_interrupted_installs_locked();
}

bool HotReloadManager::recover_interrupted_installs_locked() {
    if (b_.mods_root_dir.empty()) return true;
    const fs::path root(b_.mods_root_dir);
    std::string error;
    bool present = false;
    if (!directory_present(root, present, error)) {
        if (b_.logger) b_.logger->log(ARK_LOG_ERROR, "HotReload", error);
        return false;
    }
    if (!present) return true;

    std::error_code ec;
    const fs::path root_canon = fs::weakly_canonical(root, ec);
    if (ec) return false;
    std::vector<fs::path> tx_dirs;
    for (auto it = fs::directory_iterator(root, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const auto& entry = *it;
        std::error_code entry_ec;
        if (entry.is_symlink(entry_ec) || !entry.is_directory(entry_ec)) continue;
        const std::string name = entry.path().filename().string();
        if (name.starts_with(".ark_tx_")) {
            tx_dirs.push_back(entry.path());
        } else if (name.starts_with(".ark_install_gc_")) {
            fs::remove_all(entry.path(), entry_ec);
        }
    }
    if (ec) return false;
    std::sort(tx_dirs.begin(), tx_dirs.end());

    pending_committed_install_ = false;
    bool all_recovered = true;
    for (const auto& dir : tx_dirs) {
        InstallTransaction transaction(root_canon);
        auto recovered = transaction.load(dir);
        if (recovered.ok()) {
            if (transaction.committed) {
                std::vector<std::string> ids;
                for (const auto& item : transaction.items) ids.push_back(item.id);
                recovered = enable_installed_mods(ids);
                if (recovered.ok()) {
                    transaction.prune_previous_group_dirs();
                    recovered = transaction.cleanup();
                }
            } else {
                recovered = transaction.rollback();
            }
        }
        if (!recovered.ok()) {
            all_recovered = false;
            pending_committed_install_ |= transaction.committed;
            if (b_.logger) {
                b_.logger->log(ARK_LOG_ERROR, "HotReload",
                    "Install transaction " + dir.filename().string() + " pending: " + recovered.error().context);
            }
        }
    }
    return all_recovered;
}

void HotReloadManager::add_trusted_publisher(AmodTrustedPublisher pub) {
    std::lock_guard lock(mutex_);
    for (auto& existing : trusted_publishers_) {
        if (existing.key_id == pub.key_id) {
            existing = std::move(pub);
            return;
        }
    }
    trusted_publishers_.push_back(std::move(pub));
}

AmodInspectSummary HotReloadManager::verify_amod_package(std::string_view amod_path,
                                                         bool require_trusted) const {
    AmodInspectSummary out;
    if (amod_path.empty()) {
        out.error = "Empty .amod package path";
        return out;
    }
    std::vector<AmodTrustedPublisher> pubs_copy;
    {
        std::lock_guard lock(mutex_);
        pubs_copy = trusted_publishers_;
    }
    const auto store = build_trust_store(pubs_copy, effective_base_files_dir(), out.error);
    if (!store) return out;
    const fs::path stage_parent = !b_.import_dir.empty()
                                      ? fs::path(b_.import_dir)
                                      : (!b_.mods_root_dir.empty() ? fs::path(b_.mods_root_dir)
                                                                   : fs::temp_directory_path());
    std::error_code ec;
    fs::create_directories(stage_parent, ec);
    const fs::path stage_dir = stage_parent / (".ark_amod_verify_" + std::to_string(next_archive_stage_seq()));

    data::AmodVerifyOptions vopts;
    vopts.loader_api_version = b_.loader_api_version;
    vopts.require_trusted_signature = require_trusted || b_.require_trusted_amod_signatures;
    vopts.extract_payload = false;

    const auto vres = data::AmodPackageVerifier::verify_package(fs::path(amod_path), stage_dir, &*store, vopts);
    out.ok = vres.ok;
    out.signature_valid = vres.signature_valid;
    out.signed_by_trusted_key = vres.signed_by_trusted_key;
    out.contains_native_binary = vres.contains_native_binary;
    out.loader_api_compatible = vres.loader_api_compatible;
    out.package_type = std::string(data::amod_package_type_name(vres.metadata.package_type));
    out.id = vres.metadata.id;
    out.name = vres.metadata.name;
    out.version = vres.metadata.version.to_string();
    out.loader_api = vres.metadata.loader_api;
    out.publisher = vres.publisher;
    out.key_id = vres.key_id;
    out.native_abi = vres.metadata.native_abi;
    out.package_sha256 = vres.package_sha256;
    if (vres.metadata.profile_target) {
        out.target_platform = vres.metadata.profile_target->platform;
        out.target_arch = vres.metadata.profile_target->arch;
        out.target_build_id = vres.metadata.profile_target->build_id;
        out.target_profile_id = vres.metadata.profile_target->profile_id;
        out.target_game_version = vres.metadata.profile_target->game_version;
    }
    out.permissions = vres.metadata.permissions;
    out.high_risk_permissions = vres.high_risk_permissions;
    out.error = vres.error;
    return out;
}

ProfileInstallSummary HotReloadManager::install_profile_package(std::string_view amod_path,
                                                                std::string_view expected_platform,
                                                                std::string_view expected_arch,
                                                                std::string_view expected_build_id) {
    ProfileInstallSummary out;
    if (amod_path.empty()) {
        out.error = "Empty .amod profile package path";
        return out;
    }
    const fs::path profiles_root = !b_.profiles_dir.empty()
                                       ? fs::path(b_.profiles_dir)
                                       : (!b_.mods_root_dir.empty()
                                              ? (fs::path(b_.mods_root_dir).parent_path() / "profiles")
                                              : fs::path{});
    if (profiles_root.empty()) {
        out.error = "profiles_dir is not configured";
        return out;
    }

    std::vector<AmodTrustedPublisher> pubs_copy;
    {
        std::lock_guard lock(mutex_);
        pubs_copy = trusted_publishers_;
    }
    const auto store = build_trust_store(pubs_copy, effective_base_files_dir(), out.error);
    if (!store) return out;
    const fs::path stage_parent = !b_.import_dir.empty()
                                      ? fs::path(b_.import_dir)
                                      : profiles_root;
    std::error_code ec;
    fs::create_directories(stage_parent, ec);
    const fs::path stage_dir = stage_parent / (".ark_profile_stage_" + std::to_string(next_archive_stage_seq()));

    data::AmodProfileInstallOptions iopts;
    iopts.loader_api_version = b_.loader_api_version;
    iopts.expected_platform = std::string(expected_platform);
    iopts.expected_arch = std::string(expected_arch);
    iopts.expected_build_id = std::string(expected_build_id);

    const auto ires = data::AmodProfileInstaller::install_profile_package(
        fs::path(amod_path), profiles_root, stage_dir, &*store, iopts);
    out.ok = ires.ok;
    out.requires_restart = ires.requires_restart;
    out.profile_id = ires.profile_id;
    out.platform = ires.platform;
    out.arch = ires.arch;
    out.build_id = ires.build_id;
    out.game_version = ires.game_version;
    out.installed_path = ires.installed_path;
    out.publisher = ires.publisher;
    out.key_id = ires.key_id;
    out.error = ires.error;
    if (out.ok && b_.logger) {
        b_.logger->log(ARK_LOG_INFO, "HotReload",
                       "Installed signed binding profile '" + out.profile_id + "' (" + out.platform + "/" +
                           out.arch + ", build_id=" + out.build_id + ") to " + out.installed_path +
                           " (restart required)");
    }
    return out;
}

void HotReloadManager::set_sandbox_changed_callback(SandboxChangedCallback cb) {
    std::lock_guard lock(mutex_);
    sandbox_cb_ = std::move(cb);
}

bool HotReloadManager::is_safe_mod_folder_name(std::string_view id) noexcept {
    if (id.empty() || id.size() > 96) return false;
    if (id == "." || id == ".." || id.find("..") != std::string_view::npos) return false;
    for (unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

std::string HotReloadManager::derive_mod_dir(const core::ModManifest& m) {
    if (!m.mod_directory.empty()) return m.mod_directory;
    if (!m.entry_script.empty()) {
        return fs::path(m.entry_script).parent_path().generic_string();
    }
    if (!m.native_entry.empty()) {
        return fs::path(m.native_entry).parent_path().generic_string();
    }
    if (!m.asset_root.empty()) {
        fs::path p(m.asset_root);
        if (fs::exists(p / "mod.json")) return p.generic_string();
        return p.parent_path().generic_string();
    }
    return {};
}

void HotReloadManager::apply_sandbox_policy_locked(const core::ModManifest& m,
                                                   bool protected_mod,
                                                   ModRuntimeState& st) const {
    st.server_is_official = server_is_official_;
    if (protected_mod) {
        st.declared_type = "VIS";
        st.display_type = "VIS";
        st.sandbox_declared = false;
        st.sandbox_enforced = false;
        st.risk_warning = false;
        st.high_risk_edit = false;
        st.risk_reason.clear();
        return;
    }
    const auto edit_it = high_risk_edit_mods_.find(m.id);
    const bool has_runtime_edit = (edit_it != high_risk_edit_mods_.end());
    const std::string_view edit_reason = has_runtime_edit ? std::string_view(edit_it->second) : std::string_view{};
    const auto pol = m.evaluate_sandbox_policy(server_is_official_, has_runtime_edit, edit_reason);
    st.declared_type = std::string(core::ModManifest::mod_category_code(pol.declared_type));
    st.display_type = std::string(core::ModManifest::mod_category_code(pol.display_type));
    st.sandbox_declared = pol.sandbox_declared;
    st.sandbox_enforced = pol.sandbox_enforced;
    st.risk_warning = pol.risk_warning;
    st.high_risk_edit = pol.high_risk_edit;
    st.risk_reason = pol.risk_reason;
}

ArkSandboxMode HotReloadManager::recompute_all_sandbox_policies_locked() {
    ArkSandboxMode next = ARK_SANDBOX_STANDARD;
    for (auto& st : mods_) {
        if (st.protected_mod) {
            core::ModManifest dummy{};
            dummy.id = st.id;
            apply_sandbox_policy_locked(dummy, true, st);
            continue;
        }
        auto mit = known_manifests_.find(st.id);
        if (mit != known_manifests_.end()) {
            apply_sandbox_policy_locked(mit->second, false, st);
        } else if (auto nit = active_native_mods_.find(st.id); nit != active_native_mods_.end()) {
            apply_sandbox_policy_locked(nit->second, false, st);
        } else {
            core::ModManifest synth{};
            synth.id = st.id;
            synth.capabilities = st.capabilities;
            apply_sandbox_policy_locked(synth, false, st);
        }
        if (st.loaded && st.sandbox_enforced) {
            next = ARK_SANDBOX_OFFLINE;
        }
    }
    for (const auto& [nid, nm] : active_native_mods_) {
        const auto edit_it = high_risk_edit_mods_.find(nid);
        const bool has_edit = (edit_it != high_risk_edit_mods_.end());
        if (nm.requires_offline_sandbox(server_is_official_, has_edit)) {
            next = ARK_SANDBOX_OFFLINE;
            break;
        }
    }
    sandbox_mode_ = next;
    return next;
}

void HotReloadManager::evaluate_manifest_gate(const core::ModManifest& m,
                                              uint32_t granted_mask,
                                              bool protected_mod,
                                              ModRuntimeState& st) const {
    st.manifest_version = m.manifest_version;
    st.loader_api = m.loader_api;
    st.high_risk_capabilities = m.high_risk_capabilities();
    st.granted_capabilities = granted_mask & st.high_risk_capabilities;
    st.incompatible_api = false;
    st.awaiting_consent = false;
    st.pending_permissions.clear();

    if (m.loader_api_range && !m.loader_api_range->matches(b_.loader_api_version)) {
        st.incompatible_api = true;
        st.last_error = "Incompatible loader_api '" + m.loader_api +
                        "' (current " + b_.loader_api_version.to_string() + ")";
        return;
    }

    if (m.abi_min_packed.has_value()) {
        const uint32_t provided_abi = core::ModManifest::current_c_abi_version();
        if (!core::ModManifest::is_abi_compatible(*m.abi_min_packed, provided_abi)) {
            st.incompatible_api = true;
            st.last_error = "Incompatible abi_min '" + m.abi_min + "' (host ABI " +
                            std::to_string(ARK_API_VERSION_MAJOR_OF(provided_abi)) + "." +
                            std::to_string(ARK_API_VERSION_MINOR_OF(provided_abi)) + ")";
            return;
        }
    }

    if (!protected_mod && b_.enforce_permission_consent && m.requires_user_consent()) {
        const uint32_t pending = st.high_risk_capabilities & ~granted_mask;
        if (pending != ARK_CAP_NONE) {
            st.awaiting_consent = true;
            st.pending_permissions = core::ModManifest::capability_names(pending);
            std::string joined;
            for (size_t i = 0; i < st.pending_permissions.size(); ++i) {
                if (i > 0) joined += ", ";
                joined += st.pending_permissions[i];
            }
            st.last_error = "Awaiting user consent for permissions: " + joined;
        }
    }
}

void HotReloadManager::load_toggle_overrides_locked() {
    toggle_overrides_.clear();
    granted_consents_.clear();
    allow_unbundled_native_extensions_ = false;
    if (b_.state_file_path.empty()) return;

    const auto doc = data::load_versioned_document(
        fs::path(b_.state_file_path), "mods_state", /*current_schema_version=*/1);
    if (doc.ok() && doc.payload.is_obj()) {
        if (const auto* toggles = doc.payload.find("enabled"); toggles && toggles->is_obj()) {
            for (const auto& [id, v] : *toggles->as_obj()) {
                if (v.is_bool()) toggle_overrides_[id] = v.as_bool();
                else if (v.is_num()) toggle_overrides_[id] = (v.as_int() != 0);
            }
        }
        if (const auto* consents = doc.payload.find("consents"); consents && consents->is_obj()) {
            for (const auto& [id, v] : *consents->as_obj()) {
                if (v.is_num()) {
                    const uint32_t mask = static_cast<uint32_t>(std::max<int64_t>(0, v.as_int()));
                    if (mask != 0) granted_consents_[id] = mask;
                }
            }
        }
        if (const auto* allow_dcl = doc.payload.find("allow_unbundled_native_extensions");
            allow_dcl && allow_dcl->is_bool()) {
            allow_unbundled_native_extensions_ = allow_dcl->as_bool();
        }
        return;
    }
    if (doc.status != data::DocumentLoadStatus::LegacyFormat) return;

    // Seamless fallback for pre- legacy `mods_state.dat` line format
    std::ifstream ifs(b_.state_file_path);
    if (!ifs.is_open()) return;
    std::string line;
    while (std::getline(ifs, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        const std::string key = line.substr(0, eq);
        const std::string val = line.substr(eq + 1);
        constexpr std::string_view kConsentPrefix = "consent:";
        if (key.size() > kConsentPrefix.size() &&
            std::string_view(key).starts_with(kConsentPrefix)) {
            const std::string mod_id = key.substr(kConsentPrefix.size());
            char* endp = nullptr;
            const unsigned long mask = std::strtoul(val.c_str(), &endp, 0);
            if (endp && endp != val.c_str()) {
                granted_consents_[mod_id] = static_cast<uint32_t>(mask);
            }
            continue;
        }
        toggle_overrides_[key] = (val == "1" || val == "true");
    }
}

PersistenceResult HotReloadManager::save_toggle_overrides_locked() const {
    if (b_.state_file_path.empty()) return PersistenceResult::success({});
    std::vector<std::pair<std::string, bool>> sorted_toggles(
        toggle_overrides_.begin(), toggle_overrides_.end());
    std::sort(sorted_toggles.begin(), sorted_toggles.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    core::json::JsonObject enabled_obj;
    enabled_obj.reserve(sorted_toggles.size());
    for (const auto& [id, en] : sorted_toggles) {
        enabled_obj.emplace_back(id, core::json::JsonVal{en});
    }

    std::vector<std::pair<std::string, uint32_t>> sorted_consents(
        granted_consents_.begin(), granted_consents_.end());
    std::sort(sorted_consents.begin(), sorted_consents.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    core::json::JsonObject consents_obj;
    for (const auto& [id, mask] : sorted_consents) {
        if (mask != 0) consents_obj.emplace_back(id, core::json::JsonVal{static_cast<double>(mask)});
    }

    core::json::JsonObject root;
    root.emplace_back("enabled", core::json::JsonVal{std::move(enabled_obj)});
    root.emplace_back("consents", core::json::JsonVal{std::move(consents_obj)});
    root.emplace_back("allow_unbundled_native_extensions",
                      core::json::JsonVal{allow_unbundled_native_extensions_});
    std::string error;
    if (!data::save_versioned_document(
            fs::path(b_.state_file_path), "mods_state", /*schema_version=*/1,
            core::json::JsonVal{std::move(root)}, &error)) {
        return io_failure("Failed to save mod state: " + error);
    }
    return PersistenceResult::success({});
}

bool HotReloadManager::report_state_write_error_locked(
    std::string_view mod_id, std::string error, std::string* out_error) {
    if (out_error) *out_error = error;
    if (b_.logger) b_.logger->log(ARK_LOG_ERROR, "HotReload", std::string(mod_id) + ": " + error);
    state_write_errors_[std::string(mod_id)] = std::move(error);
    return false;
}

PersistenceResult HotReloadManager::enable_installed_mods(const std::vector<std::string>& ids) {
    {
        std::lock_guard lock(mutex_);
        auto previous = toggle_overrides_;
        for (const auto& id : ids) toggle_overrides_[id] = true;
        auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) {
            toggle_overrides_ = std::move(previous);
            for (const auto& id : ids) {
                report_state_write_error_locked(id, saved.error().context, nullptr);
            }
            return saved;
        }
        for (const auto& id : ids) state_write_errors_.erase(id);
    }
    if (b_.crash_guard) {
        for (const auto& id : ids) (void)b_.crash_guard->clear_quarantine(id);
    }
    return PersistenceResult::success({});
}

bool HotReloadManager::load_script_entries(const core::ModManifest& mod, std::string& error) {
    if (!mod.wasm_entry.empty()) {
        if (!b_.wasm_host) {
            error = "WebAssembly host is unavailable";
            return false;
        }
        if (!b_.wasm_host->load(mod.id, derive_mod_dir(mod), mod.wasm_entry,
                               mod.wasm_memory_limit_mib, mod.capabilities, error)) return false;
    }
    if (!b_.script_engine || !mod.has_lua_entry()) return true;

    b_.script_engine->set_mod_capabilities(mod.id, mod.capabilities);
    b_.script_engine->set_mod_capability_ids(mod.id, mod.effective_capability_ids());
    b_.script_engine->set_mod_experimental_apis(mod.id, mod.allows_experimental_apis());
    return b_.script_engine->execute_file(mod.id, mod.priority, mod.entry_script, &error);
}

void HotReloadManager::teardown_mod_resources(std::string_view mod_id) {
    if (mod_id.empty()) return;
    if (b_.main_thread) b_.main_thread->end_mod_generation(mod_id);
    {
        std::lock_guard lock(mutex_);
        high_risk_edit_mods_.erase(std::string(mod_id));
    }
    if (b_.script_engine)   b_.script_engine->remove_callbacks_for_mod(mod_id);
    if (b_.wasm_host) b_.wasm_host->unload(mod_id);
    if (b_.module_registry) b_.module_registry->notify_mod_unload(mod_id);
    if (b_.on_mod_unload)   b_.on_mod_unload(mod_id);
    if (b_.vfs)             b_.vfs->unmount_mod(mod_id);
}

void HotReloadManager::mount_mod_assets(const core::ModManifest& mod) {
    if (mod.asset_root.empty()) return;
    if (b_.vfs) {
        b_.vfs->mount_directory(mod.id, mod.priority, "", mod.asset_root);
        b_.vfs->mount_directory(mod.id, mod.priority, mod.id, mod.asset_root);
        std::error_code ec;
        const fs::path atlas_dir = fs::path(mod.asset_root) / mod.id / "atlases";
        if (fs::is_directory(atlas_dir, ec) && !ec) {
            b_.vfs->mount_directory(mod.id, mod.priority, mod.id + "/atlases", atlas_dir.generic_string());
        }
        if (mod.id == kBuiltinModManagerId) {
            ec.clear();
            const fs::path semibold_font = fs::path(mod.asset_root) / "Fonts" / "L2-Semibold.ttf";
            if (fs::is_regular_file(semibold_font, ec) && !ec) {
                const std::string host_font = semibold_font.generic_string();
                // Override all stock subsetted CJK fonts (SC/TC/JP) so external assets
                // subsetted fonts cannot cause missing glyphs in Traditional/Simplified Chinese UI.
                static constexpr std::string_view kSubsettedCjkFonts[] = {
                    "Fonts/L2-Semibold.ttf",
                    "Fonts/L2-Regular.ttf",
                    "Fonts/L2-Light.ttf",
                    "Fonts/NotoSansCJKsc-Regular.otf",
                    "Fonts/NotoSansCJKsc-Bold.otf",
                    "Fonts/NotoSansCJKsc-Light.otf",
                    "Fonts/NotoSansCJKtc-Regular.otf",
                    "Fonts/NotoSansCJKtc-Bold.otf",
                    "Fonts/NotoSansCJKtc-Light.otf",
                };
                for (const auto font_vpath : kSubsettedCjkFonts) {
                    b_.vfs->mount_file(mod.id, mod.priority, font_vpath, host_font);
                }
            }
        }
    }
    if (b_.on_mod_assets_mounted) {
        b_.on_mod_assets_mounted(mod.id, mod.asset_root);
    }
}

ReloadSummary HotReloadManager::load_initial_mods() {
    if (b_.crash_guard && b_.crash_guard->consume_disable_recent_mod_request()) {
        std::string disabled_id;
        std::string err;
        if (disable_most_recent_mod(&disabled_id, &err)) {
            if (b_.logger) {
                b_.logger->log(ARK_LOG_WARN, "HotReload",
                               "Startup escape hatch disabled most recently modified mod: " + disabled_id);
            }
        } else if (b_.logger) {
            b_.logger->log(ARK_LOG_WARN, "HotReload",
                           "Startup escape hatch requested disabling recent mod, but none disabled: " + err);
        }
    }
    return reload_internal(true, true);
}

ReloadSummary HotReloadManager::reload_all_mods() {
    // Re-entrancy safe: keeps protected system mods (like ark.mod_manager) live!
    bool need_sys = false;
    {
        std::lock_guard lock(mutex_);
        need_sys = !system_mods_loaded_;
    }
    return reload_internal(need_sys);
}

ReloadSummary HotReloadManager::reload_internal(bool include_protected_system_mods, bool native_startup) {
    recover_interrupted_installs();
    ReloadSummary summary{};
    std::vector<std::string> prev_user_mounted;
    std::vector<std::string> prev_sys_mounted;
    std::unordered_map<std::string, bool> overrides_copy;
    std::unordered_map<std::string, uint32_t> consents_copy;
    std::unordered_map<std::string, core::ModManifest> active_native;
    std::unordered_map<std::string, std::string> edit_mods_copy;
    bool server_is_official = true;
    SandboxChangedCallback sb_cb;

    bool allow_unbundled_native = false;
    std::vector<AmodTrustedPublisher> trusted_pubs_copy;
    {
        std::lock_guard lock(mutex_);
        prev_user_mounted = mounted_user_mod_ids_;
        mounted_user_mod_ids_.clear();
        if (include_protected_system_mods) {
            prev_sys_mounted = mounted_system_mod_ids_;
            mounted_system_mod_ids_.clear();
        }
        overrides_copy = toggle_overrides_;
        consents_copy = granted_consents_;
        active_native = active_native_mods_;
        edit_mods_copy = high_risk_edit_mods_;
        server_is_official = server_is_official_;
        allow_unbundled_native = allow_unbundled_native_extensions_;
        trusted_pubs_copy = trusted_publishers_;
        if (native_startup) {
            const bool has_native_loader =
                static_cast<bool>(b_.load_native_mod) ||
                (b_.supports_private_native_dcl && static_cast<bool>(b_.load_private_dcl_native_mod));
            native_startup = !native_startup_attempted_ && has_native_loader;
            native_startup_attempted_ = true;
        }
        sb_cb = sandbox_cb_;
    }

    // 1. Clean teardown of previous user mods (and system mods only on cold initial load)
    for (const auto& mid : prev_user_mounted) {
        teardown_mod_resources(mid);
    }
    if (include_protected_system_mods) {
        for (const auto& sid : prev_sys_mounted) {
            teardown_mod_resources(sid);
        }
        if (b_.script_engine) {
            b_.script_engine->reset_vm();
        }
    }
    if (b_.script_engine) {
        b_.script_engine->collect_garbage();
    }
    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    // 2. Scan mods_root_dir (+ optional legacy system_mods_root_dir).
    //    Behavior for built-in Mod Manager UI (`ark.mod_manager`):
    //      (1) If NO mod with id == "ark.mod_manager" is found, generate the default copy
    //          inside `mods_root_dir/ark.mod_manager/` and re-scan normally.
    //      (2) If one ALREADY exists in `mods_root_dir`, load it directly WITHOUT any
    //          hash/content verification or overwrite so third-party customizers can freely edit it!
    std::vector<std::string> warnings;
    auto scanned_extra_sys = b_.system_mods_root_dir.empty()
                                 ? std::vector<core::ModManifest>{}
                                 : ModScanner::scan_directory(b_.system_mods_root_dir, &warnings, /*include_disabled=*/true);
    auto scanned_mods_dir = b_.mods_root_dir.empty()
                                ? std::vector<core::ModManifest>{}
                                : ModScanner::scan_directory(b_.mods_root_dir, &warnings, /*include_disabled=*/true);

    auto has_manager_mod = [&](const std::vector<core::ModManifest>& list) {
        return std::any_of(list.begin(), list.end(), [](const core::ModManifest& m) {
            return m.id == kBuiltinModManagerId;
        });
    };

    if (!b_.mods_root_dir.empty() && b_.provision_builtin_manager &&
        !has_manager_mod(scanned_mods_dir) && !has_manager_mod(scanned_extra_sys)) {
        if (b_.logger) {
            b_.logger->log(ARK_LOG_INFO, "HotReload",
                           "No Mod Manager UI found in mods/; generating default ark.mod_manager...");
        }
        if (b_.provision_builtin_manager(b_.mods_root_dir)) {
            warnings.clear();
            scanned_mods_dir = ModScanner::scan_directory(b_.mods_root_dir, &warnings, /*include_disabled=*/true);
        }
    } else {
        if (!b_.mods_root_dir.empty() && b_.upgrade_builtin_manager && !b_.bundled_manager_version.empty()) {
            if (const auto target_ver = core::SemVer::parse(b_.bundled_manager_version)) {
                bool needs_upgrade = false;
                core::SemVer current_ver{};
                for (const auto& m : scanned_mods_dir) {
                    if (m.id == kBuiltinModManagerId && m.version < *target_ver) {
                        needs_upgrade = true;
                        current_ver = m.version;
                        break;
                    }
                }
                if (needs_upgrade) {
                    if (b_.logger) {
                        b_.logger->log(ARK_LOG_INFO, "HotReload",
                                       "Upgrading built-in ark.mod_manager from " + current_ver.to_string() +
                                           " to " + b_.bundled_manager_version + "...");
                    }
                    if (b_.upgrade_builtin_manager(b_.mods_root_dir)) {
                        warnings.clear();
                        scanned_mods_dir = ModScanner::scan_directory(
                            b_.mods_root_dir, &warnings, /*include_disabled=*/true);
                    }
                }
            }
        }
        if (b_.repair_builtin_manager_fonts) {
            auto repair_fonts_if_missing = [&](const std::vector<core::ModManifest>& list) {
                namespace fs = std::filesystem;
                for (const auto& m : list) {
                    if (m.id != kBuiltinModManagerId) continue;
                    const std::string mod_dir = derive_mod_dir(m);
                    if (mod_dir.empty()) continue;
                    std::error_code ec;
                    const fs::path fonts_dir = fs::path(mod_dir) / "assets" / "Fonts";
                    const bool has_semibold = fs::is_regular_file(fonts_dir / "L2-Semibold.ttf", ec);
                    if (!has_semibold) {
                        if (b_.logger) {
                            b_.logger->log(ARK_LOG_INFO, "HotReload",
                                           "Existing ark.mod_manager is missing bundled L2-Semibold.ttf font; backfilling assets/Fonts/ without overwriting user scripts");
                        }
                        b_.repair_builtin_manager_fonts(mod_dir);
                    }
                    // Reclaim legacy/superseded bundled fonts if exact stock copies remain on disk.
                    ec.clear();
                    if (fs::is_regular_file(fonts_dir / "L2-Semibold.ttf", ec) && !ec) {
                        constexpr std::pair<const char*, uintmax_t> kLegacyBundledFonts[] = {
                            {"L2-Regular.ttf", 10560076u},
                            {"NotoSansCJKtc-Regular.otf", 17279824u},
                        };
                        for (const auto& [fname, legacy_size] : kLegacyBundledFonts) {
                            const fs::path legacy_path = fonts_dir / fname;
                            ec.clear();
                            if (fs::is_regular_file(legacy_path, ec) && !ec) {
                                const auto sz = fs::file_size(legacy_path, ec);
                                if (!ec && sz == legacy_size) {
                                    fs::remove(legacy_path, ec);
                                }
                            }
                        }
                    }
                }
            };
            repair_fonts_if_missing(scanned_mods_dir);
            repair_fonts_if_missing(scanned_extra_sys);
        }
    }

    if (b_.logger) {
        for (const auto& w : warnings) {
            b_.logger->log(ARK_LOG_WARN, "HotReload", w);
        }
    }

    // Partition into protected manager mod(s) vs regular user mods.
    // Any mod with id == "ark.mod_manager" (whether default or third-party customized in mods/)
    // is kept protected (cannot be disabled/deleted via UI, stays alive across Safe Mode & reloads).
    std::vector<core::ModManifest> scanned_sys;
    std::vector<core::ModManifest> scanned_user;
    for (auto& m : scanned_mods_dir) {
        if (m.id == kBuiltinModManagerId) {
            scanned_sys.push_back(std::move(m));
        } else {
            scanned_user.push_back(std::move(m));
        }
    }
    for (auto& m : scanned_extra_sys) {
        const bool already_present = std::any_of(
            scanned_sys.begin(), scanned_sys.end(),
            [&](const core::ModManifest& x) { return x.id == m.id; });
        if (!already_present) {
            scanned_sys.push_back(std::move(m));
        }
    }

    // Notify scan-time declarative settings listeners for ALL discovered mods (including disabled ones)
    // so users can pre-configure declarative settings before enabling a mod.
    if (b_.on_mod_discovered) {
        for (const auto& m : scanned_sys) {
            b_.on_mod_discovered(m);
        }
        for (const auto& m : scanned_user) {
            b_.on_mod_discovered(m);
        }
    }

    const bool safe_mode = b_.crash_guard && b_.crash_guard->in_safe_mode();
    summary.safe_mode = safe_mode;
    summary.safe_mode_exit_scheduled = b_.crash_guard && b_.crash_guard->safe_mode_exit_scheduled();

    std::vector<ModRuntimeState> next_states;
    std::vector<std::string> newly_sys_mounted;
    std::vector<std::string> newly_user_mounted;

    // 3. Process protected built-in system mods (ALWAYS enabled & active, even in Safe Mode!)
    for (const auto& m : scanned_sys) {
        ModRuntimeState st;
        st.id = m.id;
        st.name = m.name.empty() ? m.id : m.name;
        st.version = std::to_string(m.version.major) + "." +
                     std::to_string(m.version.minor) + "." +
                     std::to_string(m.version.patch);
        st.priority = m.priority;
        st.enabled = true;
        st.protected_mod = true;
        st.mod_dir = derive_mod_dir(m);
        st.asset_root = m.asset_root;
        st.entry_script = m.entry_script;
        st.capabilities = m.capabilities;
        evaluate_manifest_gate(m, 0xFFFFFFFFu, true, st);

        if (include_protected_system_mods) {
            bool ok = true;
            std::string err;
            if (b_.main_thread) b_.main_thread->begin_mod_generation(m.id);
            mount_mod_assets(m);
            ok = load_script_entries(m, err);
            st.loaded = ok;
            if (!ok) {
                teardown_mod_resources(m.id);
                st.last_error = err;
                if (b_.logger) {
                    b_.logger->log(ARK_LOG_ERROR, "HotReload",
                                   "Built-in system mod failed (" + m.id + "): " + err);
                }
            } else {
                newly_sys_mounted.push_back(m.id);
                ++summary.loaded;
            }
        } else {
            // Already running in the live VM
            st.loaded = true;
            ++summary.loaded;
        }
        next_states.push_back(std::move(st));
    }
    if (include_protected_system_mods) {
        std::lock_guard lock(mutex_);
        system_mods_loaded_ = true;
    }

    // 4. Process user mods (deduplicated against protected system mod IDs)
    for (const auto& [id, running] : active_native) {
        const auto found = std::find_if(scanned_user.begin(), scanned_user.end(),
                                        [&](const core::ModManifest& mod) { return mod.id == id; });
        if (found == scanned_user.end()) {
            scanned_user.push_back(running);
        } else {
            *found = running;
        }
    }
    std::vector<core::ModManifest> user_candidates;
    std::unordered_set<std::string> native_candidates;
    std::unordered_map<std::string, core::ModManifest> scanned_manifest_map;
    for (const auto& m : scanned_user) {
        const bool collides_existing = std::any_of(
            next_states.begin(), next_states.end(),
            [&](const ModRuntimeState& s) { return s.id == m.id; });
        if (collides_existing) continue;
        scanned_manifest_map.insert_or_assign(m.id, m);

        ModRuntimeState st;
        st.id = m.id;
        st.name = m.name.empty() ? m.id : m.name;
        st.version = std::to_string(m.version.major) + "." +
                     std::to_string(m.version.minor) + "." +
                     std::to_string(m.version.patch);
        st.priority = m.priority;
        st.protected_mod = false;
        st.mod_dir = derive_mod_dir(m);
        st.asset_root = m.asset_root;
        st.entry_script = m.entry_script;
        st.native_entry = m.effective_native_entry();
        st.capabilities = m.capabilities;
        st.is_native_binary = m.is_native_entry();

        const uint32_t granted_mask =
            consents_copy.contains(m.id) ? consents_copy.at(m.id) : ARK_CAP_NONE;
        evaluate_manifest_gate(m, granted_mask, false, st);

        auto ov_it = overrides_copy.find(m.id);
        st.enabled = (ov_it != overrides_copy.end()) ? ov_it->second : m.default_enabled;

        if (b_.crash_guard) {
            if (auto q = b_.crash_guard->quarantine_info(m.id)) {
                st.quarantined = true;
                st.last_error = q->reason;
                ++summary.quarantined;
            }
        }

        if (active_native.contains(m.id)) {
            st.native_active = true;
            st.requires_restart = !st.enabled || st.quarantined || st.awaiting_consent || st.incompatible_api;
            if (!m.has_lua_entry() || !st.quarantined) {
                st.loaded = true;
                ++summary.loaded;
            }
        } else if (st.is_native_binary) {
            st.requires_restart = st.enabled && !st.quarantined && !st.incompatible_api &&
                                  !st.awaiting_consent && !native_startup;
            if (!b_.load_native_mod &&
                !(b_.supports_private_native_dcl && b_.load_private_dcl_native_mod) &&
                st.last_error.empty()) {
                st.last_error = "Native plugins are unavailable on this host";
            }
        }

        const bool gate_blocked = st.incompatible_api || st.awaiting_consent;
        const bool will_start = st.enabled && !st.quarantined && !gate_blocked &&
                                (!st.is_native_binary || native_startup);
        if (!safe_mode && (st.loaded || will_start)) {
            user_candidates.push_back(m);
            if (st.is_native_binary) native_candidates.insert(m.id);
        }
        next_states.push_back(std::move(st));
    }

    summary.discovered = next_states.size();

    // 5. Resolve user mod dependency order & enforce sandbox mode
    const bool native_needs_offline = std::any_of(active_native.begin(), active_native.end(),
        [&](const auto& mod) {
            return mod.second.requires_offline_sandbox(server_is_official, edit_mods_copy.contains(mod.first));
        });
    ArkSandboxMode eff_sandbox = native_needs_offline ? ARK_SANDBOX_OFFLINE : ARK_SANDBOX_STANDARD;

    bool cap_graph_dirty = false;
    if (!safe_mode && !user_candidates.empty()) {
        std::vector<core::ProvidedDependency> provided_deps;
        std::unordered_set<std::string> provided_ids;
        if (b_.query_host_dependencies) {
            for (auto& hd : b_.query_host_dependencies()) {
                if (!hd.id.empty() && provided_ids.insert(hd.id).second) {
                    provided_deps.push_back(std::move(hd));
                }
            }
        } else if (b_.module_registry) {
            for (const auto& node : b_.module_registry->capability_graph().modules) {
                if (node.module_id.empty() || !provided_ids.insert(node.module_id).second) continue;
                core::ProvidedDependency dep{};
                dep.id = node.module_id;
                dep.version = b_.loader_api_version;
                dep.active = node.is_active();
                dep.unavailable_reason = node.reason.empty() && !dep.active
                    ? std::string(module_activation_state_name(node.state))
                    : node.reason;
                provided_deps.push_back(std::move(dep));
            }
        }
        std::unordered_set<std::string> candidate_ids;
        candidate_ids.reserve(user_candidates.size());
        for (const auto& cm : user_candidates) candidate_ids.insert(cm.id);
        for (const auto& st : next_states) {
            if (st.protected_mod || candidate_ids.contains(st.id) || !provided_ids.insert(st.id).second) {
                continue;
            }
            core::ProvidedDependency dep{};
            dep.id = st.id;
            dep.version = core::SemVer::parse(st.version).value_or(core::SemVer{0, 0, 0});
            dep.active = false;
            if (!st.enabled) {
                dep.unavailable_reason = "Disabled";
            } else if (st.quarantined) {
                dep.unavailable_reason = st.last_error.empty() ? "Quarantined" : ("Quarantined: " + st.last_error);
            } else if (!st.last_error.empty()) {
                dep.unavailable_reason = st.last_error;
            } else if (st.requires_restart) {
                dep.unavailable_reason = "Requires restart";
            } else {
                dep.unavailable_reason = "Not active";
            }
            provided_deps.push_back(std::move(dep));
        }

        auto plan = core::ModResolver::resolve_partial(
            user_candidates, provided_deps,
            b_.loader_api_version, core::ModManifest::current_c_abi_version(), server_is_official);

        for (const auto& rej : plan.rejected_mods) {
            if (b_.logger) {
                b_.logger->log(ARK_LOG_WARN, "HotReload",
                               "Mod '" + rej.id + "' skipped: " + rej.reason);
            }
            for (auto& st : next_states) {
                if (st.id == rej.id) {
                    if (!st.native_active) {
                        st.loaded = false;
                    }
                    st.last_error = rej.reason;
                    break;
                }
            }
        }

        if (plan.offline_sandbox_required) eff_sandbox = ARK_SANDBOX_OFFLINE;
        for (const auto& mod : plan.ordered_mods) {
            if (mod.requires_offline_sandbox(server_is_official, edit_mods_copy.contains(mod.id))) {
                eff_sandbox = ARK_SANDBOX_OFFLINE;
                break;
            }
        }
        if (b_.script_engine) b_.script_engine->set_sandbox_mode(eff_sandbox);
        if (sb_cb) sb_cb(eff_sandbox);

        const uint32_t provided_abi = core::ModManifest::current_c_abi_version();
        std::unordered_map<std::string, std::string> failed_in_pass;

        for (const auto& mod : plan.ordered_mods) {
            const bool native_already_active = active_native.contains(mod.id);
            if (native_already_active && !mod.has_lua_entry()) continue;

            if (b_.crash_guard) b_.crash_guard->set_active_loading_mod(mod.id);
            const bool native_mod = native_candidates.contains(mod.id) && !native_already_active;
            core::CrashBreadcrumb::Scope load_bc(mod.id, native_mod ? "boot.load_native" : "boot.load_script");

            std::string failed_dep_id;
            std::string failed_dep_reason;
            for (const auto& dep : mod.dependencies) {
                if (const auto fit = failed_in_pass.find(dep.id); fit != failed_in_pass.end()) {
                    failed_dep_id = dep.id;
                    failed_dep_reason = fit->second;
                    break;
                }
            }
            bool mod_ok = failed_dep_id.empty();
            const bool dependency_failed = !failed_dep_id.empty();
            bool degraded_missing_bindings = false;
            std::string mod_err;
            NativeExtensionPreflightResult native_pre{};
            const bool track_native_cap =
                native_mod && b_.module_registry &&
                (mod.manifest_version >= 3 || !mod.provided_capabilities.empty() ||
                 !mod.required_binding_keys.empty());

            if (mod_ok && native_mod) {
                std::unordered_set<std::string> active_ext_ids;
                active_ext_ids.reserve(active_native.size() + newly_user_mounted.size() + provided_deps.size());
                for (const auto& [nid, _] : active_native) active_ext_ids.insert(nid);
                for (const auto& uid : newly_user_mounted) active_ext_ids.insert(uid);
                for (const auto& pd : provided_deps) {
                    if (pd.active) active_ext_ids.insert(pd.id);
                }

                native_pre = evaluate_native_extension_preflight(
                    mod, provided_abi, b_.loader_api_version, b_.module_registry, active_ext_ids);
                if (!native_pre.ok) {
                    mod_ok = false;
                    mod_err = native_pre.error;
                    degraded_missing_bindings =
                        (native_pre.state == ModuleActivationState::DegradedMissingBindings);
                    if (track_native_cap) {
                        b_.module_registry->record_external_capability_node(
                            make_native_extension_capability_node(mod, native_pre, native_pre.state));
                        cap_graph_dirty = true;
                    }
                }
            }

            bool native_started_this_pass = false;
            bool dcl_awaiting_opt_in = false;
            if (mod_ok) {
                if (b_.main_thread) b_.main_thread->begin_mod_generation(mod.id);
                mount_mod_assets(mod);
                if (native_mod) {
                    if (b_.load_native_mod) {
                        mod_ok = b_.load_native_mod(mod, mod_err);
                    } else {
                        mod_ok = false;
                    }
                    if (!mod_ok && b_.supports_private_native_dcl && b_.load_private_dcl_native_mod) {
                        const fs::path priv_dir = b_.private_files_dir.empty()
                                                      ? fs::path(effective_base_files_dir())
                                                      : fs::path(b_.private_files_dir);
                        const bool has_att =
                            !priv_dir.empty() && data::PrivateNativeDclStore::has_attestation(priv_dir, mod.id);
                        if (!allow_unbundled_native) {
                            if (has_att) {
                                dcl_awaiting_opt_in = true;
                                mod_err = "Unbundled signed native extension requires enabling "
                                          "'Allow unbundled signed native extensions (High Risk)' and restarting";
                            } else if (mod_err.empty()) {
                                mod_err = "Unbundled native extension is disabled (opt-in required)";
                            }
                        } else {
                            std::string dcl_err;
                            const auto store = build_trust_store(
                                trusted_pubs_copy, effective_base_files_dir(), dcl_err);
                            if (!store) {
                                mod_err = dcl_err;
                            } else {
                                const auto staged = data::PrivateNativeDclStore::verify_and_stage(
                                    priv_dir, mod, *store, b_.native_abi, b_.loader_api_version, &dcl_err);
                                if (!staged) {
                                    mod_err = dcl_err;
                                } else {
                                    mod_err.clear();
                                    mod_ok = b_.load_private_dcl_native_mod(
                                        mod, staged->staged_path, staged->sha256, mod_err);
                                }
                            }
                        }
                    }
                    native_started_this_pass = mod_ok;
                }
                if (mod_ok) mod_ok = load_script_entries(mod, mod_err);
            } else if (mod_err.empty()) {
                mod_err = failed_dep_reason.empty()
                    ? ("Required dependency '" + failed_dep_id + "' did not start")
                    : ("Required dependency '" + failed_dep_id + "' did not start (" + failed_dep_reason + ")");
                if (track_native_cap) {
                    NativeExtensionPreflightResult dep_pre{};
                    dep_pre.state = ModuleActivationState::DegradedHookFailed;
                    dep_pre.error = mod_err;
                    b_.module_registry->record_external_capability_node(
                        make_native_extension_capability_node(mod, dep_pre, ModuleActivationState::DegradedHookFailed));
                    cap_graph_dirty = true;
                }
            }

            if (b_.crash_guard) b_.crash_guard->clear_active_loading_mod();

            if (!mod_ok) {
                failed_in_pass[mod.id] = mod_err;
                teardown_mod_resources(mod.id);
                bool native_still_active = false;
                if (native_started_this_pass) {
                    const bool revoked = b_.shutdown_native_mod && b_.shutdown_native_mod(mod.id);
                    if (!revoked) {
                        active_native.emplace(mod.id, mod);
                        native_still_active = true;
                        mod_err = "Lua entry failed while native plugin remains active (restart required): " +
                                  mod_err;
                    }
                } else if (native_already_active) {
                    native_still_active = true;
                    mod_err = "Lua entry failed while native plugin remains active (restart required): " + mod_err;
                }
                if (track_native_cap && !degraded_missing_bindings) {
                    b_.module_registry->record_external_capability_node(
                        make_native_extension_capability_node(
                            mod, native_pre, ModuleActivationState::DegradedHookFailed, mod_err));
                    cap_graph_dirty = true;
                }
                const bool should_quarantine =
                    !degraded_missing_bindings && !dependency_failed && !dcl_awaiting_opt_in;
                if (should_quarantine && b_.crash_guard) {
                    b_.crash_guard->record_mod_error(mod.id, mod_err, true);
                }
                for (auto& st : next_states) {
                    if (st.id == mod.id) {
                        if (st.loaded && summary.loaded > 0) --summary.loaded;
                        st.loaded = false;
                        st.native_active = native_still_active;
                        st.requires_restart = native_still_active || dcl_awaiting_opt_in;
                        st.quarantined = should_quarantine;
                        st.last_error = mod_err;
                        if (should_quarantine) ++summary.quarantined;
                        break;
                    }
                }
            } else {
                if (native_mod) {
                    active_native.emplace(mod.id, mod);
                }
                if (track_native_cap) {
                    b_.module_registry->record_external_capability_node(
                        make_native_extension_capability_node(mod, native_pre, ModuleActivationState::Active));
                    if (!mod.provided_capabilities.empty() && b_.registry_port) {
                        b_.registry_port->add_host_capabilities(mod.provided_capabilities);
                    }
                    cap_graph_dirty = true;
                }
                if (mod.has_lua_entry() || !native_mod) {
                    newly_user_mounted.push_back(mod.id);
                }
                if (!native_already_active) {
                    ++summary.loaded;
                }
                for (auto& st : next_states) {
                    if (st.id == mod.id) {
                        st.loaded = true;
                        st.native_active = (native_mod || native_already_active);
                        st.last_error.clear();
                        break;
                    }
                }
            }
        }
    }

    if (cap_graph_dirty && b_.on_capability_graph_changed) {
        b_.on_capability_graph_changed();
    }

    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    {
        std::lock_guard lock(mutex_);
        mods_ = std::move(next_states);
        known_manifests_ = std::move(scanned_manifest_map);
        mounted_user_mod_ids_ = std::move(newly_user_mounted);
        active_native_mods_ = std::move(active_native);
        if (include_protected_system_mods) {
            mounted_system_mod_ids_ = std::move(newly_sys_mounted);
        }
        eff_sandbox = recompute_all_sandbox_policies_locked();
    }

    if (b_.script_engine) b_.script_engine->set_sandbox_mode(eff_sandbox);
    if (sb_cb) sb_cb(eff_sandbox);
    summary.effective_sandbox = eff_sandbox;
    return summary;
}

SingleReloadResult HotReloadManager::sync_dev_files(std::string_view mod_id, const core::json::JsonArray& changes) {
    SingleReloadResult result;
    if (changes.empty() || changes.size() > 512 || in_safe_mode() || b_.mods_root_dir.empty()) {
        result.error = "Invalid file count or Mod sync unavailable";
        return result;
    }
    const auto valid_path = [](std::string_view text) {
        if (text.empty() || text.size() > 240 || text.back() == '/' || text.find("//") != text.npos ||
            text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./-") != text.npos) {
            return false;
        }
        const fs::path path(text);
        if (path.is_absolute()) return false;
        for (const auto& part : path) {
            const auto name = part.generic_string();
            if (name.empty() || name.front() == '.' || name.back() == '.') return false;
            auto stem = name.substr(0, name.find('.'));
            std::ranges::transform(stem, stem.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
                (stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) &&
                 stem.back() >= '0' && stem.back() <= '9')) return false;
        }
        return text == "mod.json" || path.extension() == ".lua" ||
               path.extension() == ".plist" || path.extension() == ".wasm";
    };
    std::unique_lock install_lock(install_mutex_);
    if (!recover_interrupted_installs_locked()) {
        result.error = "A previous installation needs recovery before Mod sync";
        return result;
    }
    std::error_code ec;
    const auto root = fs::canonical(b_.mods_root_dir, ec);
    if (ec) {
        result.error = "Cannot resolve Mods directory";
        return result;
    }
    fs::path target;
    {
        std::lock_guard lock(mutex_);
        const auto found = std::ranges::find(mods_, mod_id, &ModRuntimeState::id);
        if (found == mods_.end() || found->protected_mod || found->is_native_binary ||
            mod_id == kBuiltinModManagerId || active_native_mods_.contains(std::string(mod_id))) {
            result.error = "Mod sync requires an installed user Lua or WebAssembly Mod";
            return result;
        }
        target = fs::canonical(found->mod_dir, ec);
    }
    if (ec || !is_strictly_inside_root(target, root) || target.filename().generic_string() != mod_id) {
        result.error = "Device Mod directory must be named after its Mod ID";
        return result;
    }
    for (fs::recursive_directory_iterator it(target, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec || (!fs::is_directory(status) && !fs::is_regular_file(status))) {
            result.error = "Mod sync requires a directory of regular files";
            return result;
        }
    }
    if (ec) {
        result.error = "Cannot scan installed Mod directory";
        return result;
    }
    InstallTransaction transaction(root);
    InstallBatchItem item;
    item.id = mod_id;
    item.src_dir = target;
    item.dst_dir = target;
    transaction.items.push_back(std::move(item));
    const auto staged = transaction.stage(b_, [&](const fs::path& stage) -> std::string {
        std::unordered_set<std::string> paths;
        for (const auto& change : changes) {
            const auto* value = change.find("path");
            const std::string path = value ? value->as_str() : std::string{};
            const auto* hex = change.find("hex");
            auto folded_path = path;
            std::ranges::transform(folded_path, folded_path.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (!valid_path(path) || !paths.insert(std::move(folded_path)).second || !hex) return "Invalid file delta";

            const auto dest = stage / path;
            if (hex->is_null() && path != "mod.json") {
                if (fs::is_directory(dest, ec) || (ec && ec != std::errc::no_such_file_or_directory)) {
                    return "Deleted file path is not a file";
                }
                fs::remove(dest, ec);
                if (ec) return "Cannot remove staged file";
                continue;
            }
            if (!hex->is_str()) return "File delta must supply hex data or null";
            const std::string encoded = hex->as_str();
            if (encoded.size() % 2 || encoded.size() > 1536 * 1024) return "Invalid delta size";
            std::string bytes(encoded.size() / 2, '\0');
            if (!core::crypto::hex_decode(encoded, reinterpret_cast<uint8_t*>(bytes.data()), bytes.size())) {
                return "Invalid hex in file delta";
            }
            fs::create_directories(dest.parent_path(), ec);
            if (ec || !data::atomic_write_file(dest, bytes)) return "Cannot write staged file";
        }
        std::string document;
        if (!data::read_file_bytes(stage / "mod.json", document)) return "Cannot read staged mod.json";
        const auto candidate = ModScanner::parse_manifest_json(document, stage.generic_string());
        if (!candidate || candidate->manifest.id != mod_id || candidate->manifest.is_native_entry() ||
            (!candidate->manifest.has_lua_entry() && candidate->manifest.wasm_entry.empty())) {
            return "Staged manifest must describe the same Lua or WebAssembly Mod";
        }
        const auto entry = fs::path(candidate->manifest.entry_script);
        if (candidate->manifest.has_lua_entry() &&
            (!valid_path(entry.lexically_relative(stage).generic_string()) || entry.extension() != ".lua" ||
             !contained_path(entry, stage) || !fs::is_regular_file(entry, ec))) return "Invalid Lua entry script";
        if (const auto& wasm_entry = candidate->manifest.wasm_entry; !wasm_entry.empty()) {
            const auto file = stage / wasm_entry;
            std::array<char, 8> header{};
            constexpr std::array<char, 8> expected{0, 'a', 's', 'm', 1, 0, 0, 0};
            if (!valid_path(wasm_entry) || !contained_path(file, stage) ||
                !fs::is_regular_file(file, ec) || fs::file_size(file, ec) > IWasmHostPort::kMaxBinaryBytes ||
                !std::ifstream(file, std::ios::binary).read(header.data(), header.size()) || header != expected) {
                return "Invalid WebAssembly entry binary";
            }
        }
        const auto assets = fs::weakly_canonical(candidate->manifest.asset_root, ec);
        if (ec || (!assets.empty() && assets != stage && !is_strictly_inside_root(assets, stage))) {
            return "Asset root must stay inside the Mod directory";
        }
        return {};
    });
    if (!staged.ok()) {
        result.error = staged.error().context;
        return result;
    }
    const auto swapped = transaction.swap(b_);
    if (!swapped.ok()) {
        const auto restored = transaction.rollback();
        result.error = restored.ok() ? swapped.error().context : restored.error().context;
        return result;
    }
    (void)transaction.cleanup();
    install_lock.unlock();
    result = reload_mod(mod_id);
    result.files_committed = true;
    return result;
}

SingleReloadResult HotReloadManager::reload_mod(std::string_view mod_id) {
    SingleReloadResult result{};
    if (mod_id.empty()) {
        result.error = "Empty mod_id";
        return result;
    }

    const std::string target_id(mod_id);
    std::vector<std::string> prev_mounted;
    std::vector<std::string> sys_mounted;
    std::unordered_map<std::string, bool> overrides_copy;
    std::unordered_map<std::string, uint32_t> consents_copy;
    std::unordered_map<std::string, core::ModManifest> active_native;
    std::unordered_map<std::string, ModRuntimeState> prev_state_map;
    bool server_is_official = true;
    ArkSandboxMode prev_sandbox = ARK_SANDBOX_STANDARD;
    SandboxChangedCallback sb_cb;

    {
        std::lock_guard lock(mutex_);
        server_is_official = server_is_official_;
        if (target_id == kBuiltinModManagerId) {
            result.error = "Cannot hot-reload protected system mod: " + target_id;
            result.effective_sandbox = sandbox_mode_;
            return result;
        }
        for (const auto& m : mods_) {
            prev_state_map[m.id] = m;
            if (m.id == target_id) {
                if (m.protected_mod) {
                    result.error = "Cannot hot-reload protected system mod: " + target_id;
                    result.effective_sandbox = sandbox_mode_;
                    return result;
                }
                if (m.is_native_binary) {
                    result.requires_restart = true;
                    result.error = "Native binary mods require app restart to reload: " + target_id;
                    result.effective_sandbox = sandbox_mode_;
                    return result;
                }
            }
        }
        if (active_native_mods_.contains(target_id)) {
            result.requires_restart = true;
            result.error = "Native binary mods require app restart to reload: " + target_id;
            result.effective_sandbox = sandbox_mode_;
            return result;
        }
        prev_mounted = mounted_user_mod_ids_;
        sys_mounted = mounted_system_mod_ids_;
        overrides_copy = toggle_overrides_;
        consents_copy = granted_consents_;
        active_native = active_native_mods_;
        prev_sandbox = sandbox_mode_;
        sb_cb = sandbox_cb_;
    }

    if (in_safe_mode()) {
        result.error = "Cannot reload user mods while in Safe Mode";
        result.effective_sandbox = prev_sandbox;
        return result;
    }

    // 1. Fresh scan of mods_root_dir to capture any disk edits to mod.json or entry_script
    std::vector<std::string> warnings;
    auto scanned = b_.mods_root_dir.empty()
                       ? std::vector<core::ModManifest>{}
                       : ModScanner::scan_directory(b_.mods_root_dir, &warnings, /*include_disabled=*/true);
    if (b_.logger) {
        for (const auto& w : warnings) {
            b_.logger->log(ARK_LOG_WARN, "HotReload", w);
        }
    }

    std::unordered_set<std::string> sys_set(sys_mounted.begin(), sys_mounted.end());
    sys_set.insert(std::string(kBuiltinModManagerId));

    std::unordered_map<std::string, core::ModManifest> disk_manifests;
    for (auto& m : scanned) {
        if (sys_set.contains(m.id)) continue;
        disk_manifests.insert_or_assign(m.id, std::move(m));
    }

    const std::unordered_set<std::string> prev_mounted_set(prev_mounted.begin(), prev_mounted.end());
    const bool target_on_disk = disk_manifests.contains(target_id);
    if (!target_on_disk && !prev_mounted_set.contains(target_id) && !prev_state_map.contains(target_id)) {
        result.error = "Mod not found: " + target_id;
        result.effective_sandbox = prev_sandbox;
        return result;
    }
    if (target_on_disk && disk_manifests.at(target_id).is_native_entry()) {
        result.requires_restart = true;
        result.error = "Native binary mods require app restart to reload: " + target_id;
        result.effective_sandbox = prev_sandbox;
        return result;
    }

    auto is_enabled = [&](const std::string& id) -> bool {
        auto it = overrides_copy.find(id);
        if (it != overrides_copy.end()) return it->second;
        auto dit = disk_manifests.find(id);
        return (dit != disk_manifests.end()) ? dit->second.default_enabled : true;
    };
    auto is_quarantined = [&](const std::string& id) -> bool {
        return b_.crash_guard && b_.crash_guard->is_quarantined(id);
    };

    const bool target_will_run = target_on_disk && is_enabled(target_id) && !is_quarantined(target_id);

    // 2. Compute transitive dependent closure of target_id; unrelated running mods stay untouched!
    std::unordered_set<std::string> affected_set;
    affected_set.insert(target_id);
    std::vector<std::string> bfs_queue{target_id};
    for (size_t qi = 0; qi < bfs_queue.size(); ++qi) {
        const std::string cur = bfs_queue[qi];
        const auto cur_it = disk_manifests.find(cur);
        for (const auto& [cand_id, m] : disk_manifests) {
            if (affected_set.contains(cand_id) || m.is_native_entry() || active_native.contains(cand_id)) {
                continue;
            }
            const bool depends_on_cur = std::any_of(
                m.dependencies.begin(), m.dependencies.end(),
                [&](const core::ModDependency& dep) { return dep.id == cur; });
            if (depends_on_cur) {
                if (prev_mounted_set.contains(cand_id) ||
                    (target_will_run && is_enabled(cand_id) && !is_quarantined(cand_id))) {
                    affected_set.insert(cand_id);
                    bfs_queue.push_back(cand_id);
                }
                continue;
            }
            const bool cand_incompat_cur = std::any_of(
                m.incompatibilities.begin(), m.incompatibilities.end(),
                [&](const core::ModIncompatibility& inc) { return inc.id == cur; });
            const bool cur_incompat_cand = cur_it != disk_manifests.end() && std::any_of(
                cur_it->second.incompatibilities.begin(), cur_it->second.incompatibilities.end(),
                [&](const core::ModIncompatibility& inc) { return inc.id == cand_id; });
            if (cand_incompat_cur || cur_incompat_cand) {
                if (prev_mounted_set.contains(cand_id) ||
                    (is_enabled(cand_id) && !is_quarantined(cand_id))) {
                    affected_set.insert(cand_id);
                    bfs_queue.push_back(cand_id);
                }
            }
        }
    }

    std::vector<std::string> unaffected_mounted;
    unaffected_mounted.reserve(prev_mounted.size());
    for (const auto& mid : prev_mounted) {
        if (!affected_set.contains(mid)) {
            unaffected_mounted.push_back(mid);
        }
    }
    result.unaffected_ids = unaffected_mounted;

    // 3. Tear down ONLY mounted mods in affected_set in reverse load order (dependents before dependencies)
    for (auto it = prev_mounted.rbegin(); it != prev_mounted.rend(); ++it) {
        if (affected_set.contains(*it)) {
            teardown_mod_resources(*it);
        }
    }
    if (b_.script_engine) {
        b_.script_engine->collect_garbage();
    }
    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    // 4. Filter enabled/non-quarantined/manifest-gated reload candidates
    std::unordered_set<std::string> reload_candidate_ids;
    std::unordered_map<std::string, std::string> skipped_reason;
    auto consent_for = [&](const std::string& id) -> uint32_t {
        auto it = consents_copy.find(id);
        return (it != consents_copy.end()) ? it->second : ARK_CAP_NONE;
    };
    for (const auto& aid : affected_set) {
        if (!disk_manifests.contains(aid)) continue;
        if (!is_enabled(aid) || is_quarantined(aid)) continue;
        ModRuntimeState gate_probe{};
        evaluate_manifest_gate(disk_manifests.at(aid), consent_for(aid), false, gate_probe);
        if (gate_probe.incompatible_api || gate_probe.awaiting_consent) {
            skipped_reason[aid] = gate_probe.last_error;
            continue;
        }
        reload_candidate_ids.insert(aid);
    }

    // 5. Build shared ProvidedDependency set (host-provided extensions/modules + already-live
    //    unaffected/native mods + inactive disk mods) and run ModResolver::resolve_partial()
    //    so cold boot, full reload, and single-mod reload share identical dependency semantics.
    std::vector<core::ProvidedDependency> provided_deps;
    std::unordered_set<std::string> provided_ids;
    if (b_.query_host_dependencies) {
        for (auto& hd : b_.query_host_dependencies()) {
            if (!hd.id.empty() && provided_ids.insert(hd.id).second) {
                provided_deps.push_back(std::move(hd));
            }
        }
    } else if (b_.module_registry) {
        for (const auto& node : b_.module_registry->capability_graph().modules) {
            if (node.module_id.empty() || !provided_ids.insert(node.module_id).second) continue;
            core::ProvidedDependency dep{};
            dep.id = node.module_id;
            dep.version = b_.loader_api_version;
            dep.active = node.is_active();
            dep.unavailable_reason = node.reason.empty() && !dep.active
                ? std::string(module_activation_state_name(node.state))
                : node.reason;
            provided_deps.push_back(std::move(dep));
        }
    }
    for (const auto& [nid, nm] : active_native) {
        if (reload_candidate_ids.contains(nid) || !provided_ids.insert(nid).second) continue;
        provided_deps.push_back(core::ProvidedDependency{nid, nm.version, true, {}});
    }
    for (const auto& uid : unaffected_mounted) {
        if (reload_candidate_ids.contains(uid) || !provided_ids.insert(uid).second) continue;
        core::SemVer ver{0, 0, 0};
        if (auto dit = disk_manifests.find(uid); dit != disk_manifests.end()) {
            ver = dit->second.version;
        } else if (auto pit = prev_state_map.find(uid); pit != prev_state_map.end()) {
            ver = core::SemVer::parse(pit->second.version).value_or(core::SemVer{0, 0, 0});
        }
        provided_deps.push_back(core::ProvidedDependency{uid, ver, true, {}});
    }
    for (const auto& [did, dm] : disk_manifests) {
        if (reload_candidate_ids.contains(did) || !provided_ids.insert(did).second) continue;
        core::ProvidedDependency dep{};
        dep.id = did;
        dep.version = dm.version;
        dep.active = false;
        if (!is_enabled(did)) {
            dep.unavailable_reason = "Disabled";
        } else if (is_quarantined(did)) {
            const auto q = b_.crash_guard ? b_.crash_guard->quarantine_info(did) : std::nullopt;
            dep.unavailable_reason = (q && !q->reason.empty()) ? ("Quarantined: " + q->reason) : "Quarantined";
        } else if (auto sit = skipped_reason.find(did); sit != skipped_reason.end()) {
            dep.unavailable_reason = sit->second;
        } else {
            dep.unavailable_reason = "Not active";
        }
        provided_deps.push_back(std::move(dep));
    }

    std::vector<core::ModManifest> resolve_candidates;
    resolve_candidates.reserve(reload_candidate_ids.size());
    for (const auto& rid : reload_candidate_ids) {
        resolve_candidates.push_back(disk_manifests.at(rid));
    }

    std::vector<std::string> newly_reloaded;
    std::unordered_map<std::string, std::string> failed_ids;
    std::unordered_map<std::string, std::string> error_by_id = skipped_reason;
    std::unordered_set<std::string> newly_quarantined;

    result.ok = true;
    if (!resolve_candidates.empty()) {
        auto plan = core::ModResolver::resolve_partial(
            resolve_candidates, provided_deps,
            b_.loader_api_version, core::ModManifest::current_c_abi_version(), server_is_official);

        for (const auto& rej : plan.rejected_mods) {
            failed_ids[rej.id] = rej.reason;
            error_by_id[rej.id] = rej.reason;
            if (rej.id == target_id) {
                result.ok = false;
                result.error = rej.reason;
            }
        }

        const ArkSandboxMode pre_sandbox =
            plan.offline_sandbox_required ? ARK_SANDBOX_OFFLINE : ARK_SANDBOX_STANDARD;
        if (pre_sandbox == ARK_SANDBOX_OFFLINE && prev_sandbox != ARK_SANDBOX_OFFLINE) {
            if (b_.script_engine) b_.script_engine->set_sandbox_mode(pre_sandbox);
            if (sb_cb) sb_cb(pre_sandbox);
        }

        for (const auto& mod : plan.ordered_mods) {
            if (!reload_candidate_ids.contains(mod.id)) continue;

            std::string failed_dep;
            std::string failed_dep_reason;
            for (const auto& dep : mod.dependencies) {
                if (const auto fit = failed_ids.find(dep.id); fit != failed_ids.end()) {
                    failed_dep = dep.id;
                    failed_dep_reason = fit->second;
                    break;
                }
            }
            if (!failed_dep.empty()) {
                const std::string err_msg = failed_dep_reason.empty()
                    ? ("Required dependency '" + failed_dep + "' did not start")
                    : ("Required dependency '" + failed_dep + "' did not start (" + failed_dep_reason + ")");
                failed_ids[mod.id] = err_msg;
                error_by_id[mod.id] = err_msg;
                if (mod.id == target_id) {
                    result.ok = false;
                    result.error = err_msg;
                }
                continue;
            }

            if (b_.crash_guard) b_.crash_guard->set_active_loading_mod(mod.id);
            core::CrashBreadcrumb::Scope reload_bc(mod.id, "reload.load_script");
            bool mod_ok = true;
            std::string mod_err;
            if (b_.main_thread) b_.main_thread->begin_mod_generation(mod.id);
            mount_mod_assets(mod);
            mod_ok = load_script_entries(mod, mod_err);
            if (b_.crash_guard) b_.crash_guard->clear_active_loading_mod();

            if (!mod_ok) {
                teardown_mod_resources(mod.id);
                if (b_.script_engine) b_.script_engine->collect_garbage();
                if (b_.crash_guard) {
                    b_.crash_guard->record_mod_error(mod.id, mod_err, true);
                }
                failed_ids[mod.id] = mod_err;
                newly_quarantined.insert(mod.id);
                error_by_id[mod.id] = mod_err;
                if (mod.id == target_id) {
                    result.ok = false;
                    result.error = mod_err;
                }
            } else {
                newly_reloaded.push_back(mod.id);
                result.reloaded_ids.push_back(mod.id);
            }
        }
    } else if (target_will_run && skipped_reason.contains(target_id)) {
        result.ok = false;
        result.error = skipped_reason.at(target_id);
    }

    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    // 6. Commit updated runtime state & recompute effective sandbox mode across all live mods
    std::unordered_set<std::string> newly_reloaded_set(newly_reloaded.begin(), newly_reloaded.end());
    ArkSandboxMode final_sandbox = ARK_SANDBOX_STANDARD;
    {
        std::lock_guard lock(mutex_);
        // Update or insert ModRuntimeState for every mod in affected_set
        for (const auto& aid : affected_set) {
            auto it = std::find_if(mods_.begin(), mods_.end(),
                                   [&](const ModRuntimeState& s) { return s.id == aid; });
            if (!disk_manifests.contains(aid)) {
                known_manifests_.erase(aid);
                if (it != mods_.end()) mods_.erase(it);
                continue;
            }
            const auto& m = disk_manifests.at(aid);
            known_manifests_.insert_or_assign(aid, m);
            ModRuntimeState st;
            st.id = m.id;
            st.name = m.name.empty() ? m.id : m.name;
            st.version = std::to_string(m.version.major) + "." +
                         std::to_string(m.version.minor) + "." +
                         std::to_string(m.version.patch);
            st.priority = m.priority;
            st.enabled = is_enabled(aid);
            st.loaded = newly_reloaded_set.contains(aid);
            st.quarantined = newly_quarantined.contains(aid) || is_quarantined(aid);
            st.protected_mod = false;
            st.is_native_binary = false;
            st.requires_restart = false;
            st.mod_dir = derive_mod_dir(m);
            st.asset_root = m.asset_root;
            st.entry_script = m.entry_script;
            st.native_entry = m.effective_native_entry();
            st.capabilities = m.capabilities;
            evaluate_manifest_gate(m, consent_for(aid), false, st);
            if (auto eit = error_by_id.find(aid); eit != error_by_id.end()) {
                st.last_error = eit->second;
            } else if (st.quarantined && b_.crash_guard) {
                if (auto q = b_.crash_guard->quarantine_info(aid)) st.last_error = q->reason;
            }
            if (it != mods_.end()) {
                *it = std::move(st);
            } else {
                mods_.push_back(std::move(st));
            }
        }

        mounted_user_mod_ids_ = unaffected_mounted;
        mounted_user_mod_ids_.insert(mounted_user_mod_ids_.end(), newly_reloaded.begin(), newly_reloaded.end());

        final_sandbox = recompute_all_sandbox_policies_locked();
    }

    if (b_.script_engine) b_.script_engine->set_sandbox_mode(final_sandbox);
    if (sb_cb) sb_cb(final_sandbox);
    result.effective_sandbox = final_sandbox;
    return result;
}

bool HotReloadManager::set_mod_enabled(std::string_view mod_id, bool enabled, std::string* out_error) {
    const std::string id(mod_id);
    bool is_native = false;
    {
        std::lock_guard install_lock(install_mutex_);
        if (pending_committed_install_) (void)recover_interrupted_installs_locked();
        std::lock_guard lock(mutex_);
        const auto mod = std::find_if(mods_.begin(), mods_.end(),
                                      [&](const auto& m) { return m.id == id; });
        if (mod == mods_.end() || mod->protected_mod) {
            if (out_error) *out_error = "Mod not found or protected";
            return false;
        }
        if (pending_committed_install_) {
            return report_state_write_error_locked(id, "An installation is waiting for mod state to be saved", out_error);
        }

        const auto before = toggle_overrides_.find(id);
        const auto previous = before == toggle_overrides_.end() ? std::nullopt
                                                                : std::optional<bool>(before->second);
        toggle_overrides_[id] = enabled;
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) {
            if (previous) toggle_overrides_[id] = *previous;
            else toggle_overrides_.erase(id);
            return report_state_write_error_locked(id, saved.error().context, out_error);
        }

        state_write_errors_.erase(id);
        mod->enabled = enabled;
        is_native = mod->is_native_binary;
        if (is_native) mod->requires_restart = true;
    }
    if (enabled && b_.crash_guard) (void)b_.crash_guard->clear_quarantine(id);
    if (!is_native) (void)reload_mod(id);
    return true;
}

bool HotReloadManager::grant_mod_permissions(std::string_view mod_id, uint32_t mask,
                                             bool auto_reload, std::string* out_error) {
    const std::string id(mod_id);
    bool should_reload = false;
    {
        std::lock_guard install_lock(install_mutex_);
        if (pending_committed_install_) (void)recover_interrupted_installs_locked();
        std::lock_guard lock(mutex_);
        const auto mod = std::find_if(mods_.begin(), mods_.end(),
                                      [&](const auto& m) { return m.id == id; });
        if (mod == mods_.end() || mod->protected_mod) {
            if (out_error) *out_error = "Mod not found or protected";
            return false;
        }
        if (pending_committed_install_) {
            return report_state_write_error_locked(id, "An installation is waiting for mod state to be saved", out_error);
        }

        const auto before = granted_consents_.find(id);
        const uint32_t previous = before != granted_consents_.end() ? before->second : ARK_CAP_NONE;
        const uint32_t req = mod->high_risk_capabilities;
        const uint32_t granted = previous | (mask & req);
        granted_consents_[id] = granted;
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) {
            if (previous != ARK_CAP_NONE) granted_consents_[id] = previous;
            else granted_consents_.erase(id);
            return report_state_write_error_locked(id, saved.error().context, out_error);
        }

        state_write_errors_.erase(id);
        mod->granted_capabilities = granted & req;
        const uint32_t remaining = req & ~granted;
        mod->awaiting_consent = b_.enforce_permission_consent && mod->manifest_version >= 2 && remaining != 0;
        mod->pending_permissions = core::ModManifest::capability_names(remaining);
        if (mod->is_native_binary && !mod->awaiting_consent && !mod->incompatible_api && mod->enabled && !mod->loaded) {
            mod->requires_restart = true;
        }
        should_reload = auto_reload && !mod->is_native_binary && mod->enabled && !mod->incompatible_api;
    }
    if (should_reload) (void)reload_mod(id);
    return true;
}

bool HotReloadManager::revoke_mod_permissions(std::string_view mod_id, bool auto_reload,
                                              std::string* out_error) {
    const std::string id(mod_id);
    bool reload_lua = false;
    bool stop_native = false;
    bool downgrade_lua = false;
    uint32_t reduced_capabilities = 0;
    std::vector<std::string> reduced_capability_ids;
    std::string error;
    {
        std::lock_guard install_lock(install_mutex_);
        std::lock_guard lock(mutex_);
        const auto mod = std::find_if(mods_.begin(), mods_.end(),
                                      [&](const auto& m) { return m.id == id; });
        if (mod == mods_.end() || mod->protected_mod) {
            if (out_error) *out_error = "Mod not found or protected";
            return false;
        }

        granted_consents_.erase(id);
        mod->granted_capabilities = 0;
        const uint32_t risk = mod->high_risk_capabilities;
        if (b_.enforce_permission_consent && mod->manifest_version >= 2 && risk != 0) {
            mod->awaiting_consent = true;
            mod->pending_permissions = core::ModManifest::capability_names(risk);
            stop_native = active_native_mods_.contains(id);
            downgrade_lua = mod->loaded && !mod->entry_script.empty();
            reduced_capabilities = mod->capabilities & ~risk;
            if (downgrade_lua) {
                const auto manifest = known_manifests_.find(id);
                if (manifest != known_manifests_.end()) {
                    reduced_capability_ids = manifest->second.effective_capability_ids();
                    std::erase_if(reduced_capability_ids, [&](const auto& cap) {
                        return (core::ModManifest::parse_capability_id_to_flag(cap) & risk) != 0;
                    });
                }
            }
        }
        reload_lua = auto_reload && !mod->is_native_binary;
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) error = "Permission revocation is not saved: " + saved.error().context;
        else state_write_errors_.erase(id);
    }

    // A failed write never reinstates permissions already withdrawn in this process.
    if (downgrade_lua && b_.script_engine) {
        b_.script_engine->set_mod_capabilities(id, reduced_capabilities);
        b_.script_engine->set_mod_capability_ids(id, reduced_capability_ids);
    }
    if (stop_native) {
        const bool stopped = b_.shutdown_native_mod && b_.shutdown_native_mod(id);
        if (stopped) {
            teardown_mod_resources(id);
            {
                std::lock_guard lock(mutex_);
                active_native_mods_.erase(id);
                std::erase(mounted_user_mod_ids_, id);
                for (auto& mod : mods_) {
                    if (mod.id != id) continue;
                    mod.native_active = false;
                    mod.loaded = false;
                    mod.requires_restart = true;
                }
            }
            if (auto_reload) (void)reload_all_mods();
        } else {
            if (!error.empty()) error += ". ";
            error += "Restart required to stop the native Mod";
            std::lock_guard lock(mutex_);
            for (auto& mod : mods_) {
                if (mod.id == id) mod.requires_restart = true;
            }
        }
    }
    if (reload_lua) (void)reload_mod(id);
    if (error.empty()) return true;

    std::lock_guard lock(mutex_);
    return report_state_write_error_locked(id, std::move(error), out_error);
}

uint32_t HotReloadManager::granted_mod_permissions(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    auto it = granted_consents_.find(std::string(mod_id));
    return (it != granted_consents_.end()) ? it->second : ARK_CAP_NONE;
}

bool HotReloadManager::import_mod(std::string_view source_dir, std::string* out_error) {
    if (source_dir.empty() || b_.mods_root_dir.empty()) {
        if (out_error) *out_error = "Invalid import source or mods directory";
        return false;
    }

    const fs::path src(source_dir);
    std::error_code ec;
    if (!fs::is_directory(src, ec)) {
        if (out_error) *out_error = "Import path is not a directory";
        return false;
    }

    const fs::path manifest_path = src / "mod.json";
    if (!fs::is_regular_file(manifest_path, ec)) {
        if (out_error) *out_error = "Missing mod.json in import directory";
        return false;
    }

    std::ifstream ifs(manifest_path, std::ios::binary);
    std::string json((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    std::string parse_err;
    auto parsed = ModScanner::parse_manifest_json(json, src.generic_string(), &parse_err);
    if (!parsed) {
        if (out_error) *out_error = "Invalid mod.json: " + parse_err;
        return false;
    }
    const std::string& mod_id = parsed->manifest.id;
    if (!is_safe_mod_folder_name(mod_id)) {
        if (out_error) *out_error = "Unsafe mod id for installation: " + mod_id;
        return false;
    }

    std::string error;
    if (install_mod_batch({InstallSource{mod_id, src}}, {}, error)) {
        const fs::path priv_dir = b_.private_files_dir.empty()
                                      ? fs::path(effective_base_files_dir())
                                      : fs::path(b_.private_files_dir);
        if (!priv_dir.empty()) {
            data::PrivateNativeDclStore::clear_attestation(priv_dir, mod_id);
        }
        return true;
    }
    if (out_error) *out_error = std::move(error);
    return false;
}

bool HotReloadManager::install_mod_batch(const std::vector<InstallSource>& sources,
                                         std::string_view group, std::string& error) {
    std::unique_lock install_lock(install_mutex_);
    if (!recover_interrupted_installs_locked()) {
        error = "A previous installation needs recovery before another import";
        return false;
    }

    std::error_code ec;
    fs::create_directories(b_.mods_root_dir, ec);
    if (ec) {
        error = "Failed to create mods directory: " + ec.message();
        return false;
    }
    const auto root = fs::weakly_canonical(b_.mods_root_dir, ec);
    if (ec) {
        error = "Failed to resolve mods directory: " + ec.message();
        return false;
    }
    const auto install_base = group.empty() ? root : root / group;

    InstallTransaction transaction(root);
    if (!group.empty()) {
        bool group_exists = false;
        if (!directory_present(install_base, group_exists, error)) return false;
        if (!group_exists) transaction.group_created = install_base;
    }

    {
        std::lock_guard lock(mutex_);
        for (const auto& source : sources) {
            const auto mod = std::find_if(mods_.begin(), mods_.end(),
                [&](const auto& candidate) { return candidate.id == source.id; });
            if (source.id == kBuiltinModManagerId || (mod != mods_.end() && mod->protected_mod)) {
                error = "Cannot overwrite protected system mod: " + source.id;
                return false;
            }
            if (active_native_mods_.contains(source.id)) {
                error = "Disable the running native mod and restart before replacing: " + source.id;
                return false;
            }

            InstallBatchItem item;
            item.id = source.id;
            item.src_dir = source.source_dir;
            item.dst_dir = install_base / source.id;
            if (paths_refer_to_same_dir(item.src_dir, item.dst_dir)) {
                error = "Import source is already the active installation directory";
                return false;
            }
            if (mod != mods_.end() && !mod->mod_dir.empty() && !paths_refer_to_same_dir(mod->mod_dir, item.dst_dir)) {
                const auto previous = fs::weakly_canonical(mod->mod_dir, ec);
                if (ec) {
                    error = "Failed to resolve previous installation of '" + source.id + "': " + ec.message();
                    return false;
                }
                bool previous_exists = false;
                if (is_strictly_inside_root(previous, root)) {
                    if (!directory_present(previous, previous_exists, error)) return false;
                    if (previous_exists) item.orig_dir = previous;
                }
            }
            transaction.items.push_back(std::move(item));
        }
    }

    const auto staged = transaction.stage(b_);
    if (!staged.ok()) {
        error = staged.error().context;
        return false;
    }

    std::vector<std::string> ids;
    for (const auto& item : transaction.items) {
        ids.push_back(item.id);
        teardown_mod_resources(item.id);
    }

    auto installed = transaction.swap(b_);
    if (!installed.ok()) {
        const auto restored = transaction.rollback();
        if (!restored.ok()) error = restored.error().context;
    } else {
        pending_committed_install_ = true;
        installed = enable_installed_mods(ids);
        if (installed.ok()) {
            transaction.prune_previous_group_dirs();
            installed = transaction.cleanup();
            pending_committed_install_ = !installed.ok();
        }
    }

    if (!installed.ok()) {
        const std::string rollback_error = std::move(error);
        error = installed.error().context;
        if (!rollback_error.empty()) error += "; recovery pending: " + rollback_error;
    }
    install_lock.unlock();
    reload_all_mods();
    return installed.ok();
}

ArchiveImportResult HotReloadManager::import_mod_archive(std::string_view zip_path,
                                                         std::string_view display_name) {
    ArchiveImportResult result{};
    if (zip_path.empty() || b_.mods_root_dir.empty()) {
        result.error = "Invalid archive path or mods directory";
        return result;
    }

    std::error_code ec;
    const fs::path src_zip(zip_path);
    if (!fs::is_regular_file(src_zip, ec)) {
        result.error = "Archive file does not exist";
        return result;
    }

    const fs::path stage_parent = !b_.import_dir.empty() ? fs::path(b_.import_dir) : fs::path(b_.mods_root_dir);
    fs::create_directories(stage_parent, ec);
    const uint64_t seq = next_archive_stage_seq();
    const fs::path stage_root = stage_parent / (".ark_zip_stage_" + std::to_string(seq));
    ScopedDirCleanup cleanup{stage_root};

    const fs::path outer_dir = stage_root / "outer";
    bool verified_native_amod = false;
    std::string attested_mod_id;
    std::string attested_pkg_json;
    std::string attested_sig_json;
    if (data::AmodPackageVerifier::has_amod_extension(src_zip)) {
        std::vector<AmodTrustedPublisher> pubs_copy;
        {
            std::lock_guard lock(mutex_);
            pubs_copy = trusted_publishers_;
        }
        const auto store = build_trust_store(pubs_copy, effective_base_files_dir(), result.error);
        if (!store) return result;
        data::AmodVerifyOptions vopts;
        vopts.loader_api_version = b_.loader_api_version;
        vopts.require_trusted_signature = b_.require_trusted_amod_signatures;
        vopts.extract_payload = true;
        const auto vres = data::AmodPackageVerifier::verify_package(src_zip, outer_dir, &*store, vopts);
        if (!vres.ok) {
            result.error = vres.error.empty() ? "Signed .amod verification failed" : vres.error;
            return result;
        }
        // Automatically route signed `package_type: "profile"` .amod packages into profiles_dir.
        if (vres.metadata.package_type == data::AmodPackageType::Profile) {
            const auto pres = install_profile_package(zip_path);
            if (!pres.ok) {
                result.error = pres.error;
                return result;
            }
            result.imported_count = 1;
            result.requires_restart = true;
            result.installed_profile_id = pres.profile_id;
            result.installed_profile_path = pres.installed_path;
            result.imported_ids.push_back(pres.profile_id);
            return result;
        }
        if (vres.contains_native_binary && vres.signed_by_trusted_key) {
            verified_native_amod = true;
            attested_mod_id = vres.metadata.id;
            attested_pkg_json = vres.raw_package_json;
            attested_sig_json = vres.raw_signature_json;
        }
    } else {
        const auto outer_res = SecureZipExtractor::extract(src_zip.string(), outer_dir.string());
        if (!outer_res.ok) {
            result.error = outer_res.error.empty() ? "Failed to extract ZIP archive" : outer_res.error;
            return result;
        }
    }

    std::vector<InstallSource> discovered;
    std::unordered_set<std::string> seen_ids;
    size_t nested_zip_count = 0;
    size_t nested_extract_seq = 0;
    std::string first_err;

    auto register_mod_dir = [&](const fs::path& mod_dir) -> bool {
        const fs::path manifest_path = mod_dir / "mod.json";
        std::ifstream ifs(manifest_path, std::ios::binary);
        if (!ifs) {
            if (first_err.empty()) first_err = "Failed to open mod.json";
            return false;
        }
        std::string json((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        std::string parse_err;
        auto parsed = ModScanner::parse_manifest_json(json, mod_dir.generic_string(), &parse_err);
        if (!parsed) {
            if (first_err.empty()) first_err = "Invalid mod.json: " + parse_err;
            return false;
        }
        const std::string& mod_id = parsed->manifest.id;
        if (!is_safe_mod_folder_name(mod_id)) {
            if (first_err.empty()) first_err = "Unsafe mod id: " + mod_id;
            return false;
        }
        if (seen_ids.insert(mod_id).second) {
            discovered.push_back(InstallSource{mod_id, mod_dir});
        }
        return true;
    };

    constexpr int kMaxDirDepth = 6;
    constexpr int kMaxZipDepth = 2;

    auto collect_from_dir = [&](auto&& self, const fs::path& dir, int dir_depth, int zip_depth) -> void {
        if (dir_depth > kMaxDirDepth) return;
        std::error_code f_ec;
        if (fs::is_regular_file(dir / "mod.json", f_ec)) {
            (void)register_mod_dir(dir);
            return;
        }

        std::vector<fs::path> subdirs;
        std::vector<fs::path> zip_files;
        std::error_code it_ec;
        for (const auto& entry : fs::directory_iterator(dir, it_ec)) {
            std::error_code e_ec;
            if (entry.is_symlink(e_ec)) continue;
            const std::string fname = entry.path().filename().string();
            if (fname.empty() || fname[0] == '.' || fname == "__MACOSX") continue;
            if (entry.is_directory(e_ec)) {
                subdirs.push_back(entry.path());
            } else if (entry.is_regular_file(e_ec) && has_zip_extension(entry.path())) {
                zip_files.push_back(entry.path());
            }
        }
        std::sort(subdirs.begin(), subdirs.end());
        std::sort(zip_files.begin(), zip_files.end());

        for (const auto& sub : subdirs) {
            self(self, sub, dir_depth + 1, zip_depth);
        }

        if (zip_depth < kMaxZipDepth) {
            for (const auto& zf : zip_files) {
                ++nested_zip_count;
                const fs::path inner_dir = stage_root / ("inner_" + std::to_string(++nested_extract_seq));
                const auto inner_res = SecureZipExtractor::extract(zf.string(), inner_dir.string());
                if (!inner_res.ok) {
                    if (first_err.empty()) {
                        first_err = "Nested ZIP error (" + zf.filename().string() + "): " + inner_res.error;
                    }
                    continue;
                }
                self(self, inner_dir, 0, zip_depth + 1);
            }
        }
    };

    collect_from_dir(collect_from_dir, outer_dir, 0, 0);

    if (discovered.empty() || !first_err.empty()) {
        result.error = first_err.empty() ? "No valid mod.json found in ZIP archive" : first_err;
        return result;
    }

    // Nested and multi-Mod archives install into a common group directory.
    std::string group;
    if (discovered.size() > 1 || nested_zip_count > 0) {
        const auto requested = fs::path(display_name).stem().string();
        group = sanitize_group_folder_name(requested.empty() ? src_zip.stem().string() : requested);
    }
    if (!install_mod_batch(discovered, group, result.error)) return result;

    const fs::path priv_dir = b_.private_files_dir.empty()
                                  ? fs::path(effective_base_files_dir())
                                  : fs::path(b_.private_files_dir);
    if (!priv_dir.empty()) {
        for (const auto& mod : discovered) {
            if (verified_native_amod && mod.id == attested_mod_id) {
                std::string att_err;
                if (!data::PrivateNativeDclStore::record_attestation(
                        priv_dir, mod.id, attested_pkg_json, attested_sig_json, &att_err)) {
                    if (b_.logger) {
                        b_.logger->log(ARK_LOG_WARN, "HotReload",
                                       "Failed to record signed native attestation for '" + mod.id + "': " + att_err);
                    }
                }
                result.requires_restart = true;
            } else {
                data::PrivateNativeDclStore::clear_attestation(priv_dir, mod.id);
            }
        }
    }

    result.target_subdir = std::move(group);
    for (const auto& mod : discovered) result.imported_ids.push_back(mod.id);
    result.imported_count = result.imported_ids.size();
    if (b_.logger) {
        b_.logger->log(ARK_LOG_INFO, "HotReload",
                       "Imported " + std::to_string(result.imported_count) + " mod(s) from archive '" +
                           src_zip.filename().string() + "'" +
                           (result.target_subdir.empty() ? " into mods/" : (" into mods/" + result.target_subdir + "/")));
    }
    return result;
}

size_t HotReloadManager::import_pending_mods(std::string* out_error) {
    if (b_.import_dir.empty()) {
        if (out_error) *out_error = "Import staging directory not configured";
        return 0;
    }
    std::error_code ec;
    fs::create_directories(b_.import_dir, ec);
    if (!fs::is_directory(b_.import_dir, ec)) return 0;

    size_t imported = 0;
    std::string last_err;
    std::vector<fs::path> entries;
    for (const auto& entry : fs::directory_iterator(b_.import_dir, ec)) {
        const std::string fname = entry.path().filename().string();
        if (fname.empty() || fname[0] == '.') continue;
        entries.push_back(entry.path());
    }
    std::sort(entries.begin(), entries.end());

    for (const auto& path : entries) {
        std::error_code e_ec;
        if (fs::is_directory(path, e_ec)) {
            std::string err;
            if (import_mod(path.generic_string(), &err)) {
                ++imported;
                std::error_code rm_ec;
                fs::remove_all(path, rm_ec);
            } else if (!err.empty()) {
                last_err = err;
            }
        } else if (fs::is_regular_file(path, e_ec) && has_archive_extension(path)) {
            const auto res = import_mod_archive(path.generic_string());
            if (res.error.empty() && res.imported_count > 0) {
                imported += res.imported_count;
                std::error_code rm_ec;
                fs::remove(path, rm_ec);
            } else if (!res.error.empty()) {
                last_err = res.error;
            }
        }
    }
    if (imported == 0 && out_error) {
        *out_error = last_err.empty() ? "No valid mods found in import folder" : last_err;
    }
    return imported;
}

bool HotReloadManager::delete_mod(std::string_view mod_id, std::string* out_error) {
    if (!is_safe_mod_folder_name(mod_id) || b_.mods_root_dir.empty()) {
        if (out_error) *out_error = "Invalid mod_id";
        return false;
    }

    std::string target_dir;
    {
        std::lock_guard lock(mutex_);
        bool found = false;
        for (const auto& m : mods_) {
            if (m.id == mod_id) {
                if (m.protected_mod) {
                    if (out_error) *out_error = "Cannot delete protected built-in mod";
                    return false;
                }
                if (active_native_mods_.contains(m.id)) {
                    if (out_error) *out_error = "Disable the running native mod and restart before deleting it";
                    return false;
                }
                found = true;
                target_dir = m.mod_dir;
                break;
            }
        }
        if (!found) {
            if (out_error) *out_error = "Mod not found";
            return false;
        }
    }

    // Strict containment check: ONLY allow deleting folders strictly inside mods_root_dir!
    std::error_code ec;
    const fs::path root_canon = fs::weakly_canonical(b_.mods_root_dir, ec);
    const fs::path target_canon = fs::weakly_canonical(target_dir, ec);
    if (!is_strictly_inside_root(target_canon, root_canon)) {
        if (out_error) *out_error = "Refused deletion outside mods directory";
        return false;
    }

    const fs::path parent_dir = target_canon.parent_path();
    bool saved_state = true;
    teardown_mod_resources(mod_id);
    fs::remove_all(target_canon, ec);
    if (ec) {
        if (out_error) *out_error = "Failed to delete mod files: " + ec.message();
        return false;
    }
    prune_empty_ancestors(parent_dir, root_canon);

    {
        std::lock_guard lock(mutex_);
        toggle_overrides_.erase(std::string(mod_id));
        granted_consents_.erase(std::string(mod_id));
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) {
            saved_state = report_state_write_error_locked(
                mod_id, "Mod files deleted, but settings were not saved: " + saved.error().context, out_error);
        } else {
            state_write_errors_.erase(std::string(mod_id));
        }
    }
    if (b_.crash_guard) {
        b_.crash_guard->clear_quarantine(mod_id);
    }
    if (b_.on_mod_deleted) {
        b_.on_mod_deleted(mod_id);
    }

    reload_all_mods();
    const fs::path priv_dir = b_.private_files_dir.empty()
                                  ? fs::path(effective_base_files_dir())
                                  : fs::path(b_.private_files_dir);
    if (!priv_dir.empty()) {
        data::PrivateNativeDclStore::clear_attestation(priv_dir, mod_id);
    }
    if (b_.logger) {
        b_.logger->log(ARK_LOG_INFO, "HotReload", "Deleted user mod '" + std::string(mod_id) + "'");
    }
    return saved_state;
}

bool HotReloadManager::allow_unbundled_native_extensions() const {
    std::lock_guard lock(mutex_);
    return allow_unbundled_native_extensions_;
}

bool HotReloadManager::set_allow_unbundled_native_extensions(bool allowed, std::string* out_error) {
    {
        std::lock_guard lock(mutex_);
        const bool prev = allow_unbundled_native_extensions_;
        allow_unbundled_native_extensions_ = allowed;
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) {
            allow_unbundled_native_extensions_ = prev;
            if (out_error) *out_error = saved.error().context;
            return false;
        }
        for (auto& m : mods_) {
            if (m.is_native_binary && m.enabled) {
                m.requires_restart = true;
            }
        }
    }
    if (b_.logger) {
        b_.logger->log(allowed ? ARK_LOG_WARN : ARK_LOG_INFO, "HotReload",
                       std::string("Unbundled signed native extension DCL opt-in ") +
                           (allowed ? "ENABLED (high-risk, restart required)" : "DISABLED"));
    }
    return true;
}

PlatformSecurityStatus HotReloadManager::platform_security_status() const {
    PlatformSecurityStatus st{};
    if (b_.query_platform_security) {
        st = b_.query_platform_security();
    } else {
        st.platform = b_.platform;
        st.native_abi = b_.native_abi;
        st.private_dcl_available = b_.supports_private_native_dcl;
    }
    {
        std::lock_guard lock(mutex_);
        st.allow_unbundled_native_extensions = allow_unbundled_native_extensions_;
    }
    const fs::path priv_dir = b_.private_files_dir.empty()
                                  ? fs::path(effective_base_files_dir())
                                  : fs::path(b_.private_files_dir);
    if (!priv_dir.empty()) {
        st.staged_dcl_count = static_cast<uint32_t>(
            data::PrivateNativeDclStore::count_staged_libraries(priv_dir));
    }
    return st;
}

bool HotReloadManager::rollback_and_quarantine(std::string_view mod_id, std::string_view reason) {
    if (mod_id.empty()) return false;
    bool had_active_native = false;
    {
        std::lock_guard lock(mutex_);
        for (const auto& m : mods_) {
            if (m.id != mod_id) continue;
            if (m.protected_mod) return false;
            had_active_native = m.native_active || active_native_mods_.contains(m.id);
            break;
        }
        if (!had_active_native) {
            had_active_native = active_native_mods_.contains(std::string(mod_id));
        }
    }

    teardown_mod_resources(mod_id);
    bool native_still_active = false;
    if (had_active_native) {
        const bool revoked = b_.shutdown_native_mod && b_.shutdown_native_mod(mod_id);
        native_still_active = !revoked;
    }
    if (b_.script_engine) {
        b_.script_engine->collect_garbage();
    }
    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }
    const std::string effective_reason = native_still_active
        ? ("Quarantined while native plugin remains active (restart required): " + std::string(reason))
        : std::string(reason);
    if (b_.crash_guard) {
        b_.crash_guard->record_mod_error(mod_id, effective_reason, true);
    }
    ArkSandboxMode next_sandbox = ARK_SANDBOX_STANDARD;
    SandboxChangedCallback sb_cb;
    bool sandbox_changed = false;
    {
        std::lock_guard lock(mutex_);
        if (had_active_native && !native_still_active) {
            active_native_mods_.erase(std::string(mod_id));
        }
        for (auto& m : mods_) {
            if (m.id == mod_id) {
                m.loaded = false;
                m.native_active = native_still_active;
                m.quarantined = true;
                m.requires_restart = native_still_active;
                m.last_error = effective_reason;
                if (native_still_active) {
                    m.enabled = false;
                    toggle_overrides_[m.id] = false;
                    const auto saved = save_toggle_overrides_locked();
                    if (!saved.ok()) {
                        report_state_write_error_locked(
                            m.id, "Quarantined for this session. " + saved.error().context, nullptr);
                    }
                }
                break;
            }
        }
        mounted_user_mod_ids_.erase(
            std::remove(mounted_user_mod_ids_.begin(), mounted_user_mod_ids_.end(), std::string(mod_id)),
            mounted_user_mod_ids_.end());
        const ArkSandboxMode prev_sb = sandbox_mode_;
        next_sandbox = recompute_all_sandbox_policies_locked();
        if (next_sandbox != prev_sb) {
            sandbox_changed = true;
            sb_cb = sandbox_cb_;
        }
    }
    if (sandbox_changed) {
        if (b_.script_engine) b_.script_engine->set_sandbox_mode(next_sandbox);
        if (sb_cb) sb_cb(next_sandbox);
    }
    return true;
}

void HotReloadManager::set_server_environment(bool is_official,
                                              ArkNetworkMode network_mode,
                                              std::string_view connected_url) {
    ArkSandboxMode next_sandbox = ARK_SANDBOX_STANDARD;
    bool sandbox_changed = false;
    SandboxChangedCallback sb_cb;
    {
        std::lock_guard lock(mutex_);
        server_is_official_ = is_official;
        server_network_mode_ = network_mode;
        if (!connected_url.empty()) {
            connected_server_url_ = std::string(connected_url);
        } else if (is_official && network_mode == ARK_NET_MODE_OFFICIAL) {
            connected_server_url_.clear();
        }
        const ArkSandboxMode prev_sb = sandbox_mode_;
        next_sandbox = recompute_all_sandbox_policies_locked();
        if (next_sandbox != prev_sb) {
            sandbox_changed = true;
            sb_cb = sandbox_cb_;
        }
    }
    if (sandbox_changed) {
        if (b_.script_engine) b_.script_engine->set_sandbox_mode(next_sandbox);
        if (sb_cb) sb_cb(next_sandbox);
    }
}

ServerEnvironmentInfo HotReloadManager::server_environment() const {
    std::lock_guard lock(mutex_);
    return ServerEnvironmentInfo{server_is_official_, server_network_mode_, connected_server_url_};
}

void HotReloadManager::report_mod_high_risk_edit(std::string_view mod_id, std::string_view reason) {
    if (mod_id.empty() || mod_id == kBuiltinModManagerId) return;
    ArkSandboxMode next_sandbox = ARK_SANDBOX_STANDARD;
    bool sandbox_changed = false;
    SandboxChangedCallback sb_cb;
    {
        std::lock_guard lock(mutex_);
        high_risk_edit_mods_[std::string(mod_id)] =
            reason.empty() ? "检测到判定或上传数据包高风险修改 (EDIT)" : std::string(reason);
        const ArkSandboxMode prev_sb = sandbox_mode_;
        next_sandbox = recompute_all_sandbox_policies_locked();
        if (next_sandbox != prev_sb) {
            sandbox_changed = true;
            sb_cb = sandbox_cb_;
        }
    }
    if (sandbox_changed) {
        if (b_.script_engine) b_.script_engine->set_sandbox_mode(next_sandbox);
        if (sb_cb) sb_cb(next_sandbox);
    }
}

void HotReloadManager::clear_mod_high_risk_edit(std::string_view mod_id) {
    if (mod_id.empty()) return;
    ArkSandboxMode next_sandbox = ARK_SANDBOX_STANDARD;
    bool sandbox_changed = false;
    SandboxChangedCallback sb_cb;
    {
        std::lock_guard lock(mutex_);
        if (high_risk_edit_mods_.erase(std::string(mod_id)) == 0) return;
        const ArkSandboxMode prev_sb = sandbox_mode_;
        next_sandbox = recompute_all_sandbox_policies_locked();
        if (next_sandbox != prev_sb) {
            sandbox_changed = true;
            sb_cb = sandbox_cb_;
        }
    }
    if (sandbox_changed) {
        if (b_.script_engine) b_.script_engine->set_sandbox_mode(next_sandbox);
        if (sb_cb) sb_cb(next_sandbox);
    }
}

ReloadSummary HotReloadManager::reset_safe_mode_and_reload() {
    const bool was_safe_mode = b_.crash_guard && b_.crash_guard->in_safe_mode();
    if (b_.crash_guard) {
        b_.crash_guard->exit_safe_mode();
    }
    ReloadSummary summary = reload_all_mods();
    if (was_safe_mode) {
        summary.safe_mode = true;
        summary.requires_restart = true;
        summary.safe_mode_exit_scheduled =
            b_.crash_guard && b_.crash_guard->safe_mode_exit_scheduled();
    }
    return summary;
}

std::vector<ModRuntimeState> HotReloadManager::list_mods() const {
    std::lock_guard lock(mutex_);
    auto visible = mods_;
    for (auto& mod : visible) {
        if (const auto error = state_write_errors_.find(mod.id); error != state_write_errors_.end()) {
            mod.last_error = error->second;
        }
    }
    return visible;
}

ArkSandboxMode HotReloadManager::effective_sandbox_mode() const {
    std::lock_guard lock(mutex_);
    return sandbox_mode_;
}

bool HotReloadManager::in_safe_mode() const {
    return b_.crash_guard && b_.crash_guard->in_safe_mode();
}

namespace {

std::string format_utc_stamp_compact() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_utc{};
#ifdef _WIN32
    gmtime_s(&tm_utc, &t);
#else
    gmtime_r(&t, &tm_utc);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_utc, "%Y%m%d_%H%M%S");
    return oss.str();
}

std::string format_utc_iso8601() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_utc{};
#ifdef _WIN32
    gmtime_s(&tm_utc, &t);
#else
    gmtime_r(&t, &tm_utc);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_utc, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

bool copy_file_atomic(const fs::path& src, const fs::path& dst, std::string& out_error) {
    std::error_code ec;
    if (dst.has_parent_path()) {
        fs::create_directories(dst.parent_path(), ec);
        if (ec) {
            out_error = "Failed to create parent dir for '" + dst.generic_string() + "': " + ec.message();
            return false;
        }
    }
    const fs::path tmp = dst.parent_path() / (".ark_copy_" + std::to_string(next_archive_stage_seq()) + ".tmp");
    fs::copy_file(src, tmp, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        out_error = "Failed to stage file '" + dst.generic_string() + "': " + ec.message();
        return false;
    }
    fs::rename(tmp, dst, ec);
    if (ec) {
        std::error_code rm_ec;
        fs::remove(dst, rm_ec);
        ec.clear();
        fs::rename(tmp, dst, ec);
        if (ec) {
            fs::remove(tmp, rm_ec);
            out_error = "Failed to commit file '" + dst.generic_string() + "': " + ec.message();
            return false;
        }
    }
    return true;
}

bool path_contains_protected_manager(const fs::path& dir) {
    std::error_code ec;
    const fs::path manifest = dir / "mod.json";
    if (fs::is_regular_file(manifest, ec)) {
        std::ifstream ifs(manifest, std::ios::binary);
        if (ifs) {
            std::string json((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            auto parsed = ModScanner::parse_manifest_json(json, dir.generic_string(), nullptr);
            if (parsed && parsed->manifest.id == HotReloadManager::kBuiltinModManagerId) {
                return true;
            }
        }
    }
    return dir.filename().string() == HotReloadManager::kBuiltinModManagerId;
}

fs::file_time_type newest_mod_mtime(const fs::path& mod_dir) {
    std::error_code ec;
    fs::file_time_type best = fs::file_time_type::min();
    auto consider = [&](const fs::path& p) {
        std::error_code tec;
        const auto t = fs::last_write_time(p, tec);
        if (!tec && t > best) best = t;
    };
    consider(mod_dir);
    consider(mod_dir / "mod.json");
    size_t visited = 0;
    for (auto it = fs::recursive_directory_iterator(
             mod_dir, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator() && visited < 256u;
         it.increment(ec)) {
        std::error_code e_ec;
        if (it->is_symlink(e_ec)) continue;
        consider(it->path());
        ++visited;
    }
    return best;
}

bool is_backup_excluded_mods_entry(std::string_view rel_posix) {
    if (rel_posix.empty()) return true;
    const size_t slash = rel_posix.find('/');
    const std::string_view top = (slash == std::string_view::npos) ? rel_posix : rel_posix.substr(0, slash);
    if (top.empty() || top[0] == '.' || top == HotReloadManager::kBuiltinModManagerId) {
        return true;
    }
    // Unsigned full backups must never archive executable/native binaries; signed native
    // extensions must be re-imported from their signed .amod packages so Ed25519
    // attestations and 0400 private DCL staging stay cryptographically bound.
    std::string ext = fs::path(rel_posix).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".so" || ext == ".dylib" || ext == ".dll" ||
        ext == ".dex" || ext == ".odex" || ext == ".vdex" ||
        ext == ".apk" || ext == ".jar") {
        return true;
    }
    return false;
}

} // namespace

std::string HotReloadManager::effective_base_files_dir() const {
    if (!b_.base_files_dir.empty()) {
        return b_.base_files_dir;
    }
    if (!b_.mods_root_dir.empty()) {
        const fs::path parent = fs::path(b_.mods_root_dir).parent_path();
        if (!parent.empty()) return parent.generic_string();
    }
    if (!b_.state_file_path.empty()) {
        const fs::path parent = fs::path(b_.state_file_path).parent_path();
        if (!parent.empty()) return parent.generic_string();
    }
    if (!b_.import_dir.empty()) {
        const fs::path parent = fs::path(b_.import_dir).parent_path();
        if (!parent.empty()) return parent.generic_string();
    }
    return {};
}

bool HotReloadManager::disable_most_recent_mod(std::string* out_disabled_id, std::string* out_error) {
    struct Candidate {
        std::string id;
        fs::file_time_type mtime = fs::file_time_type::min();
        bool is_native = false;
    };

    std::unordered_map<std::string, bool> overrides_copy;
    bool had_live_mods = false;
    {
        std::lock_guard lock(mutex_);
        overrides_copy = toggle_overrides_;
        had_live_mods = !mods_.empty();
    }

    auto is_enabled = [&](const std::string& id, bool default_en) -> bool {
        auto it = overrides_copy.find(id);
        return (it != overrides_copy.end()) ? it->second : default_en;
    };

    std::vector<Candidate> candidates;
    if (!b_.mods_root_dir.empty()) {
        auto scanned = ModScanner::scan_directory(b_.mods_root_dir, nullptr, /*include_disabled=*/true);
        for (const auto& m : scanned) {
            if (m.id.empty() || m.id == kBuiltinModManagerId) continue;
            if (!is_enabled(m.id, m.default_enabled)) continue;
            const std::string dir = derive_mod_dir(m);
            const fs::file_time_type mtime =
                dir.empty() ? fs::file_time_type::min() : newest_mod_mtime(fs::path(dir));
            candidates.push_back(Candidate{m.id, mtime, m.is_native_entry()});
        }
    }
    if (candidates.empty()) {
        std::lock_guard lock(mutex_);
        for (const auto& m : mods_) {
            if (m.protected_mod || !m.enabled) continue;
            const fs::file_time_type mtime =
                m.mod_dir.empty() ? fs::file_time_type::min() : newest_mod_mtime(fs::path(m.mod_dir));
            candidates.push_back(Candidate{m.id, mtime, m.is_native_binary});
        }
    }

    if (candidates.empty()) {
        if (out_error) *out_error = "No enabled user mods available to disable";
        return false;
    }

    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.mtime != b.mtime) return a.mtime > b.mtime;
        return a.id < b.id;
    });
    const Candidate winner = candidates.front();

    {
        std::lock_guard install_lock(install_mutex_);
        std::lock_guard lock(mutex_);
        const auto before = toggle_overrides_.find(winner.id);
        const auto previous = before == toggle_overrides_.end()
                                  ? std::nullopt
                                  : std::optional<bool>(before->second);
        toggle_overrides_[winner.id] = false;
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) {
            if (previous) toggle_overrides_[winner.id] = *previous;
            else toggle_overrides_.erase(winner.id);
            return report_state_write_error_locked(winner.id, saved.error().context, out_error);
        }
        state_write_errors_.erase(winner.id);
        for (auto& m : mods_) {
            if (m.id == winner.id) {
                m.enabled = false;
                if (m.is_native_binary) m.requires_restart = true;
                break;
            }
        }
    }

    if (had_live_mods && !winner.is_native) {
        (void)reload_mod(winner.id);
    }
    if (out_disabled_id) *out_disabled_id = winner.id;
    return true;
}

BackupArchiveResult HotReloadManager::export_full_backup(std::string_view dest_zip_path) const {
    BackupArchiveResult out;
    const std::string base_dir_str = effective_base_files_dir();
    if (base_dir_str.empty() && b_.mods_root_dir.empty()) {
        out.error = "Base directory is not configured";
        return out;
    }

    const fs::path base_dir(base_dir_str);
    fs::path out_zip = dest_zip_path.empty()
                           ? (base_dir / "backups" / ("ark_backup_" + format_utc_stamp_compact() + ".zip"))
                           : fs::path(dest_zip_path);

    std::vector<ZipWriteEntry> entries;
    std::vector<std::string> included_mods;

    if (!b_.mods_root_dir.empty()) {
        const fs::path mods_root(b_.mods_root_dir);
        std::error_code ec;
        if (fs::is_directory(mods_root, ec)) {
            auto scanned = ModScanner::scan_directory(b_.mods_root_dir, nullptr, /*include_disabled=*/true);
            for (const auto& m : scanned) {
                if (!m.id.empty() && m.id != kBuiltinModManagerId) {
                    included_mods.push_back(m.id);
                }
            }
            std::sort(included_mods.begin(), included_mods.end());
            included_mods.erase(std::unique(included_mods.begin(), included_mods.end()), included_mods.end());

            SecureZipWriter::collect_directory_entries(
                mods_root, "mods", entries,
                [](std::string_view rel_posix) { return !is_backup_excluded_mods_entry(rel_posix); });
        }
    }

    bool has_mods_state = false;
    if (!b_.state_file_path.empty()) {
        std::error_code ec;
        const fs::path st_path(b_.state_file_path);
        if (fs::is_regular_file(st_path, ec)) {
            ZipWriteEntry e;
            e.archive_path = "state/mods_state.dat";
            e.source_file = st_path;
            entries.push_back(std::move(e));
            has_mods_state = true;
        }
    }

    bool has_settings = false;
    if (!base_dir.empty()) {
        std::error_code ec;
        const fs::path cfg_path = base_dir / "settings.cfg";
        if (fs::is_regular_file(cfg_path, ec)) {
            ZipWriteEntry e;
            e.archive_path = "config/settings.cfg";
            e.source_file = cfg_path;
            entries.push_back(std::move(e));
            has_settings = true;
        }
    }

    bool has_mod_data = false;
    if (!base_dir.empty()) {
        std::error_code ec;
        const fs::path mod_data_dir = base_dir / "mod_data";
        if (fs::is_directory(mod_data_dir, ec)) {
            const size_t before = entries.size();
            SecureZipWriter::collect_directory_entries(mod_data_dir, "mod_data", entries);
            has_mod_data = entries.size() > before;
        }
    }

    bool has_profiles = false;
    const fs::path profiles_dir = !b_.profiles_dir.empty()
                                      ? fs::path(b_.profiles_dir)
                                      : (!base_dir.empty() ? (base_dir / "profiles") : fs::path{});
    if (!profiles_dir.empty()) {
        std::error_code ec;
        if (fs::is_directory(profiles_dir, ec)) {
            const size_t before = entries.size();
            SecureZipWriter::collect_directory_entries(profiles_dir, "profiles", entries);
            has_profiles = entries.size() > before;
        }
    }

    core::json::JsonArray mods_arr;
    for (const auto& id : included_mods) {
        mods_arr.emplace_back(core::json::JsonVal{id});
    }
    core::json::JsonObject manifest;
    manifest.emplace_back("format", core::json::JsonVal{std::string("ark_full_backup")});
    manifest.emplace_back("schema_version", core::json::JsonVal{1.0});
    manifest.emplace_back("created_at_utc", core::json::JsonVal{format_utc_iso8601()});
    manifest.emplace_back("loader_api", core::json::JsonVal{b_.loader_api_version.to_string()});
    manifest.emplace_back("mods", core::json::JsonVal{std::move(mods_arr)});
    manifest.emplace_back("has_mods_state", core::json::JsonVal{has_mods_state});
    manifest.emplace_back("has_settings", core::json::JsonVal{has_settings});
    manifest.emplace_back("has_mod_data", core::json::JsonVal{has_mod_data});
    manifest.emplace_back("has_profiles", core::json::JsonVal{has_profiles});

    ZipWriteEntry manifest_entry;
    manifest_entry.archive_path = "ARK_BACKUP_MANIFEST.json";
    manifest_entry.inline_bytes = core::json::serialize(core::json::JsonVal{std::move(manifest)});
    manifest_entry.is_inline = true;
    entries.insert(entries.begin(), std::move(manifest_entry));

    const auto zres = SecureZipWriter::create_from_entries(out_zip.generic_string(), entries);
    out.ok = zres.ok;
    out.archive_path = out_zip.generic_string();
    out.file_count = zres.file_count;
    out.total_bytes = zres.total_bytes;
    out.included_mods = std::move(included_mods);
    out.error = zres.error;
    if (out.ok && b_.logger) {
        b_.logger->log(ARK_LOG_INFO, "HotReload",
                       "Exported full backup (" + std::to_string(out.file_count) + " files, " +
                           std::to_string(out.included_mods.size()) + " mods) to " + out.archive_path);
    }
    return out;
}

RestoreBackupResult HotReloadManager::restore_full_backup(std::string_view src_zip_path) {
    RestoreBackupResult out;
    if (src_zip_path.empty()) {
        out.error = "Empty backup archive path";
        return out;
    }
    const std::string base_dir_str = effective_base_files_dir();
    if (base_dir_str.empty() && b_.mods_root_dir.empty()) {
        out.error = "Base directory is not configured";
        return out;
    }

    std::error_code ec;
    const fs::path src_zip(src_zip_path);
    if (!fs::is_regular_file(src_zip, ec)) {
        out.error = "Backup archive does not exist";
        return out;
    }

    const fs::path base_dir(base_dir_str);
    const fs::path stage_parent = !b_.import_dir.empty()
                                      ? fs::path(b_.import_dir)
                                      : (!base_dir.empty() ? base_dir : fs::path(b_.mods_root_dir));
    fs::create_directories(stage_parent, ec);
    const fs::path stage_dir = stage_parent / (".ark_restore_stage_" + std::to_string(next_archive_stage_seq()));
    ScopedDirCleanup cleanup{stage_dir};

    const auto xres = SecureZipExtractor::extract(src_zip.generic_string(), stage_dir.generic_string());
    if (!xres.ok) {
        out.error = xres.error.empty() ? "Failed to extract backup archive" : xres.error;
        return out;
    }

    const fs::path manifest_path = stage_dir / "ARK_BACKUP_MANIFEST.json";
    if (!fs::is_regular_file(manifest_path, ec)) {
        out.error = "Not a valid ArkModLoader backup archive (missing ARK_BACKUP_MANIFEST.json)";
        return out;
    }
    {
        std::ifstream ifs(manifest_path, std::ios::binary);
        std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        auto parsed = core::json::parse(raw);
        if (!parsed || !parsed->is_obj()) {
            out.error = "Corrupt ARK_BACKUP_MANIFEST.json";
            return out;
        }
        const auto* fmt = parsed->find("format");
        const auto* sv = parsed->find("schema_version");
        if (!fmt || !fmt->is_str() || fmt->as_str() != "ark_full_backup" ||
            !sv || !sv->is_num() || sv->as_int() != 1) {
            out.error = "Unsupported backup archive format or schema_version";
            return out;
        }
    }

    std::unique_lock install_lock(install_mutex_);
    std::vector<std::string> live_user_mods;
    {
        std::lock_guard lock(mutex_);
        if (!active_native_mods_.empty()) {
            out.error = "Cannot restore backup while native binary mods are active (disable & restart first)";
            return out;
        }
        live_user_mods = mounted_user_mod_ids_;
    }

    for (const auto& mid : live_user_mods) {
        teardown_mod_resources(mid);
    }

    auto copy_tree = [&](const fs::path& src_root, const fs::path& dst_root,
                         bool skip_protected_mods, std::string& err) -> bool {
        std::error_code cec;
        fs::create_directories(dst_root, cec);
        if (cec) {
            err = "Failed to create directory '" + dst_root.generic_string() + "': " + cec.message();
            return false;
        }
        for (auto it = fs::recursive_directory_iterator(src_root, cec);
             !cec && it != fs::recursive_directory_iterator();
             it.increment(cec)) {
            std::error_code e_ec;
            if (it->is_symlink(e_ec) || !it->is_regular_file(e_ec)) continue;
            const fs::path rel = it->path().lexically_relative(src_root);
            const std::string rel_str = rel.generic_string();
            if (!SecureZipExtractor::is_safe_relative_entry_path(rel_str)) continue;
            if (skip_protected_mods && is_backup_excluded_mods_entry(rel_str)) continue;
            const fs::path target = dst_root / rel;
            if (!copy_file_atomic(it->path(), target, err)) return false;
            ++out.restored_files;
        }
        return !cec;
    };

    // 1. Restore user mods directory (preserving built-in protected ark.mod_manager)
    if (!b_.mods_root_dir.empty()) {
        const fs::path mods_root(b_.mods_root_dir);
        fs::create_directories(mods_root, ec);
        const fs::path backup_mods = stage_dir / "mods";
        // Clear existing user mods before copying restored user mods so deleted/old mods don't linger
        for (auto it = fs::directory_iterator(mods_root, ec);
             !ec && it != fs::directory_iterator();
             it.increment(ec)) {
            std::error_code e_ec;
            const std::string fname = it->path().filename().string();
            if (fname.empty() || fname[0] == '.') continue;
            if (it->is_directory(e_ec) && path_contains_protected_manager(it->path())) continue;
            fs::remove_all(it->path(), e_ec);
        }
        if (fs::is_directory(backup_mods, ec)) {
            std::string err;
            if (!copy_tree(backup_mods, mods_root, /*skip_protected_mods=*/true, err)) {
                out.error = err;
                return out;
            }
        }
        auto restored_scan = ModScanner::scan_directory(b_.mods_root_dir, nullptr, /*include_disabled=*/true);
        for (const auto& m : restored_scan) {
            if (!m.id.empty() && m.id != kBuiltinModManagerId) {
                out.restored_mod_ids.push_back(m.id);
            }
        }
        std::sort(out.restored_mod_ids.begin(), out.restored_mod_ids.end());
        out.restored_mod_ids.erase(
            std::unique(out.restored_mod_ids.begin(), out.restored_mod_ids.end()),
            out.restored_mod_ids.end());
        out.restored_mods = static_cast<uint32_t>(out.restored_mod_ids.size());
    }

    // 2. Restore mods_state.dat (enabled toggles & granted consents)
    const fs::path backup_state = stage_dir / "state" / "mods_state.dat";
    if (!b_.state_file_path.empty() && fs::is_regular_file(backup_state, ec)) {
        std::string err;
        if (!copy_file_atomic(backup_state, fs::path(b_.state_file_path), err)) {
            out.error = err;
            return out;
        }
        ++out.restored_files;
    }

    // 3. Restore settings.cfg
    const fs::path backup_cfg = stage_dir / "config" / "settings.cfg";
    if (!base_dir.empty() && fs::is_regular_file(backup_cfg, ec)) {
        std::string err;
        if (!copy_file_atomic(backup_cfg, base_dir / "settings.cfg", err)) {
            out.error = err;
            return out;
        }
        ++out.restored_files;
    }

    // 4. Restore mod_data/
    const fs::path backup_mod_data = stage_dir / "mod_data";
    if (!base_dir.empty() && fs::is_directory(backup_mod_data, ec)) {
        const fs::path dst_mod_data = base_dir / "mod_data";
        std::error_code rm_ec;
        fs::remove_all(dst_mod_data, rm_ec);
        std::string err;
        if (!copy_tree(backup_mod_data, dst_mod_data, /*skip_protected_mods=*/false, err)) {
            out.error = err;
            return out;
        }
    }

    // 5. Restore profiles/
    const fs::path backup_profiles = stage_dir / "profiles";
    const fs::path dst_profiles = !b_.profiles_dir.empty()
                                      ? fs::path(b_.profiles_dir)
                                      : (!base_dir.empty() ? (base_dir / "profiles") : fs::path{});
    if (!dst_profiles.empty() && fs::is_directory(backup_profiles, ec)) {
        std::string err;
        if (!copy_tree(backup_profiles, dst_profiles, /*skip_protected_mods=*/false, err)) {
            out.error = err;
            return out;
        }
    }

    {
        std::lock_guard lock(mutex_);
        const bool local_dcl_opt_in = allow_unbundled_native_extensions_;
        load_toggle_overrides_locked();
        // Never allow an imported backup archive to silently escalate high-risk native DCL opt-in.
        if (allow_unbundled_native_extensions_ && !local_dcl_opt_in) {
            allow_unbundled_native_extensions_ = false;
            (void)save_toggle_overrides_locked();
        }
        state_write_errors_.clear();
    }
    if (!b_.private_files_dir.empty()) {
        for (const auto& mid : out.restored_mod_ids) {
            data::PrivateNativeDclStore::clear_attestation(b_.private_files_dir, mid);
        }
    }
    install_lock.unlock();

    if (b_.on_backup_restored) {
        b_.on_backup_restored();
    }
    (void)reload_all_mods();
    out.ok = true;
    if (b_.logger) {
        b_.logger->log(ARK_LOG_INFO, "HotReload",
                       "Restored full backup from '" + src_zip.generic_string() + "' (" +
                           std::to_string(out.restored_mods) + " mods, " +
                           std::to_string(out.restored_files) + " files)");
    }
    return out;
}

BackupArchiveResult HotReloadManager::export_boot_and_crash_logs(std::string_view dest_zip_path) const {
    BackupArchiveResult out;
    const std::string base_dir_str = effective_base_files_dir();
    if (base_dir_str.empty()) {
        out.error = "Base directory is not configured";
        return out;
    }

    const fs::path base_dir(base_dir_str);
    fs::path out_zip = dest_zip_path.empty()
                           ? (base_dir / "logs" / ("ark_diagnostics_" + format_utc_stamp_compact() + ".zip"))
                           : fs::path(dest_zip_path);

    std::vector<ZipWriteEntry> entries;
    using core::json::JsonArray;
    using core::json::JsonObject;
    using core::json::JsonVal;
    const auto add = [&](std::string name, JsonObject object) {
        entries.push_back(ZipWriteEntry{.archive_path = std::move(name), .source_file = {},
            .inline_bytes = core::json::serialize(JsonVal{std::move(object)}), .is_inline = true});
    };

    std::unordered_map<std::string, size_t> anonymous_ids;
    JsonArray mods;
    {
        std::lock_guard lock(mutex_);
        for (const auto& m : mods_) {
            const size_t index = anonymous_ids.try_emplace(m.id, anonymous_ids.size() + 1).first->second;
            mods.emplace_back(JsonVal{JsonObject{
                {"mod_index", JsonVal{static_cast<double>(index)}}, {"enabled", JsonVal{m.enabled}},
                {"loaded", JsonVal{m.loaded}}, {"quarantined", JsonVal{m.quarantined}},
                {"has_error", JsonVal{!m.last_error.empty()}},
            }});
        }
    }
    add("ARK_DIAGNOSTICS_MANIFEST.json", {{"format", JsonVal{std::string("ark_diagnostics_bundle")}},
        {"schema_version", JsonVal{2.0}}, {"created_at_utc", JsonVal{format_utc_iso8601()}},
        {"loader_api", JsonVal{b_.loader_api_version.to_string()}}, {"mods", JsonVal{std::move(mods)}}});

    const auto crash = b_.crash_guard ? b_.crash_guard->status() : BootGuardStatus{};
    add("boot_and_crash.json", {{"safe_mode", JsonVal{crash.safe_mode}},
        {"consecutive_crashes", JsonVal{static_cast<double>(crash.consecutive_crashes)}},
        {"last_signal", JsonVal{static_cast<double>(crash.last_crash_signal)}},
        {"targeted_quarantine", JsonVal{crash.targeted_quarantine_applied}}});

    const auto snapshot = b_.published_capabilities ? b_.published_capabilities->load() : nullptr;
    const auto graph = snapshot ? *snapshot : (b_.module_registry ? b_.module_registry->capability_graph() : CapabilityGraph{});
    JsonArray modules;
    for (const auto& module : graph.modules) {
        modules.emplace_back(JsonVal{JsonObject{
            {"module", JsonVal{module.module_id}},
            {"state", JsonVal{std::string(module_activation_state_name(module.state))}},
            {"required", JsonVal{static_cast<double>(module.required_bindings_total)}},
            {"satisfied", JsonVal{static_cast<double>(module.required_bindings_satisfied)}},
        }});
    }
    JsonArray capabilities;
    for (const auto& c : graph.capability_statuses) {
        capabilities.emplace_back(JsonVal{JsonObject{{"capability", JsonVal{c.capability}},
            {"module", JsonVal{c.owner_module_id}}, {"active", JsonVal{c.active}},
            {"binding_coverage", JsonVal{c.coverage_ratio()}}}});
    }
    add("capability_graph.json", {{"enforced", JsonVal{graph.binding_enforcement_active}},
        {"binding_coverage", JsonVal{graph.binding_coverage_ratio}}, {"modules", JsonVal{std::move(modules)}},
        {"capabilities", JsonVal{std::move(capabilities)}}});
    add("binding_report.json", b_.binding_diagnostics ? b_.binding_diagnostics() : JsonObject{});

    const auto sec = platform_security_status();
    add("platform_security.json", {
        {"platform", JsonVal{sec.platform}},
        {"native_abi", JsonVal{sec.native_abi}},
        {"private_dcl_available", JsonVal{sec.private_dcl_available}},
        {"allow_unbundled_native_extensions", JsonVal{sec.allow_unbundled_native_extensions}},
        {"staged_dcl_count", JsonVal{static_cast<double>(sec.staged_dcl_count)}},
        {"ios_cs_debugged", JsonVal{sec.ios_cs_debugged}},
        {"ios_cs_flags", JsonVal{static_cast<double>(sec.ios_cs_flags)}},
        {"ios_execution_mode", JsonVal{sec.ios_execution_mode}},
        {"aot_static_bridge", JsonVal{sec.aot_static_bridge}},
    });

    auto metrics = b_.script_engine ? b_.script_engine->list_mod_metrics() : std::vector<ModResourceMetrics>{};
    std::ranges::sort(metrics, [](const auto& a, const auto& b) {
        if (a.max_call_time_us != b.max_call_time_us) return a.max_call_time_us > b.max_call_time_us;
        return a.mod_id < b.mod_id;
    });
    JsonArray top;
    for (const auto& m : metrics) {
        if (top.size() == 5) break;
        if (m.callback_count == 0) continue;
        const size_t index = anonymous_ids.try_emplace(m.mod_id, anonymous_ids.size() + 1).first->second;
        top.emplace_back(JsonVal{JsonObject{{"mod_index", JsonVal{static_cast<double>(index)}},
            {"callback_count", JsonVal{static_cast<double>(m.callback_count)}},
            {"max_call_time_us", JsonVal{static_cast<double>(m.max_call_time_us)}},
            {"total_time_us", JsonVal{static_cast<double>(m.total_time_us)}}}});
    }
    add("mod_callback_metrics.json", {{"top", JsonVal{std::move(top)}}});

    const auto zres = SecureZipWriter::create_from_entries(out_zip.generic_string(), entries);
    out.ok = zres.ok;
    out.archive_path = out_zip.generic_string();
    out.file_count = zres.file_count;
    out.total_bytes = zres.total_bytes;
    out.error = zres.error;
    return out;
}

} // namespace ark::runtime
