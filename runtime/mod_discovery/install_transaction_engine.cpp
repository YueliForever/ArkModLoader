#include "mod_discovery/hot_reload_internal.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_set>

#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "data/amod_package.hpp"
#include "data/atomic_document_store.hpp"
#include "data/private_native_dcl.hpp"
#include "data/zip_archive.hpp"
#include "host/native_extension_lifecycle.hpp"
#include "wasm_host/wasm_host_port.hpp"

namespace ark::runtime {

namespace fs = std::filesystem;
using namespace hot_reload_detail;

namespace {

bool has_zip_extension(const fs::path& p) {
    std::string ext = core::path_to_utf8(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".zip";
}

bool has_archive_extension(const fs::path& p) {
    return has_zip_extension(p) || data::AmodPackageVerifier::has_amod_extension(p);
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

bool directory_present(const fs::path& path, bool& present, std::string& error) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    present = false;
    if (status.type() == fs::file_type::not_found &&
        (!ec || ec == std::errc::no_such_file_or_directory)) return true;
    if (ec || !fs::is_directory(status)) {
        error = "Cannot use mod directory '" + core::path_to_generic_utf8(path) + "': " +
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
                if (!config.stage_mod_dir(item.id, core::path_to_generic_utf8(item.src_dir),
                                          core::path_to_generic_utf8(item.staged_dir), error) && error.empty()) {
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
                return config.rename_mod_dir(item.id, core::path_to_generic_utf8(from),
                                             core::path_to_generic_utf8(to), error);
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
        group_created = core::path_from_utf8(string_field(doc.payload, "created_group_dir"));
        if (!group_created.empty() && !live_path(group_created)) return io_failure("Invalid install group path");
        const auto* entries = doc.payload.find("entries");
        if (!entries || !entries->is_arr() || entries->as_arr()->empty()) {
            return io_failure("Missing install journal entries");
        }
        for (const auto& entry : *entries->as_arr()) {
            InstallBatchItem item;
            item.id = string_field(entry, "mod_id");
            item.dst_dir = core::path_from_utf8(string_field(entry, "dst_dir"));
            item.staged_dir = core::path_from_utf8(string_field(entry, "staged_dir"));
            if (legacy_schema_v1) {
                item.orig_dir = core::path_from_utf8(string_field(entry, "prior_dir"));
                item.backup_dir = core::path_from_utf8(string_field(entry, "backup_dst_dir"));
                item.backup_orig_dir = core::path_from_utf8(string_field(entry, "backup_prior_dir"));
            } else {
                item.orig_dir = core::path_from_utf8(string_field(entry, "orig_dir"));
                item.backup_dir = core::path_from_utf8(string_field(entry, "backup_dir"));
                item.backup_orig_dir = core::path_from_utf8(string_field(entry, "backup_orig_dir"));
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
        const auto retired = root_ / core::path_from_utf8(".ark_install_gc_" + core::path_to_utf8(dir_.filename()));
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
        return !relative.empty() && !core::path_to_generic_utf8(*relative.begin()).starts_with(".ark_");
    }

    bool valid_member(const InstallBatchItem& item) const {
        std::error_code ec;
        const auto canonical_tx = fs::weakly_canonical(dir_, ec);
        if (ec) return false;
        const auto valid_slot = [&](const fs::path& path, std::string_view kind) {
            return contained_path(path, canonical_tx) &&
                   paths_refer_to_same_dir(path, dir_ / kind / item.id);
        };
        return !item.id.empty() && core::path_to_utf8(item.dst_dir.filename()) == item.id &&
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
        error = "Cannot rename '" + core::path_to_generic_utf8(from) + "' to '" + core::path_to_generic_utf8(to) + "': " + ec.message();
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
            error = "Ambiguous legacy install destination '" + core::path_to_generic_utf8(item.dst_dir) + "'";
            return false;
        }
        if (item.existed_before.value_or(false) && !destination) {
            error = "Missing original install destination '" + core::path_to_generic_utf8(item.dst_dir) + "'";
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
            entry.emplace_back("dst_dir", core::json::JsonVal{core::path_to_generic_utf8(item.dst_dir)});
            const auto& original = item.orig_dir.empty() && item.existed_before.value()
                ? item.dst_dir : item.orig_dir;
            entry.emplace_back("orig_dir", core::json::JsonVal{core::path_to_generic_utf8(original)});
            entry.emplace_back("backup_dir", core::json::JsonVal{core::path_to_generic_utf8(item.backup_dir)});
            entry.emplace_back("backup_orig_dir", core::json::JsonVal{core::path_to_generic_utf8(item.backup_orig_dir)});
            entry.emplace_back("staged_dir", core::json::JsonVal{core::path_to_generic_utf8(item.staged_dir)});
            entry.emplace_back("existed_before", core::json::JsonVal{item.existed_before.value()});
            entries.emplace_back(core::json::JsonVal{std::move(entry)});
        }
        core::json::JsonObject root;
        root.emplace_back("state", core::json::JsonVal{std::string(state)});
        root.emplace_back("created_group_dir", core::json::JsonVal{core::path_to_generic_utf8(group_created)});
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


bool path_contains_protected_manager(const fs::path& dir) {
    std::error_code ec;
    const fs::path manifest = dir / "mod.json";
    if (fs::is_regular_file(manifest, ec)) {
        std::ifstream ifs(manifest, std::ios::binary);
        if (ifs) {
            std::string json((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            auto parsed = ModScanner::parse_manifest_json(json, core::path_to_generic_utf8(dir), nullptr);
            if (parsed && parsed->manifest.id == HotReloadManager::kBuiltinModManagerId) {
                return true;
            }
        }
    }
    return core::path_to_utf8(dir.filename()) == HotReloadManager::kBuiltinModManagerId;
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
    std::string ext = core::path_to_utf8(core::path_from_utf8(rel_posix).extension());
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

void HotReloadManager::recover_interrupted_installs() {
    std::lock_guard install_lock(install_mutex_);
    (void)recover_interrupted_installs_locked();
}

bool HotReloadManager::recover_interrupted_installs_locked() {
    if (b_.mods_root_dir.empty()) return true;
    const fs::path root = core::path_from_utf8(b_.mods_root_dir);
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
        const std::string name = core::path_to_utf8(entry.path().filename());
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
                    "Install transaction " + core::path_to_utf8(dir.filename()) + " pending: " + recovered.error().context);
            }
        }
    }
    return all_recovered;
}


void HotReloadManager::load_toggle_overrides_locked() {
    toggle_overrides_.clear();
    granted_consents_.clear();
    allow_unbundled_native_extensions_ = false;
    if (b_.state_file_path.empty()) return;

    const auto state_path = core::path_from_utf8(b_.state_file_path);
    const auto doc = data::load_versioned_document(
        state_path, "mods_state", /*current_schema_version=*/1);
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
    std::ifstream ifs(state_path);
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
            core::path_from_utf8(b_.state_file_path), "mods_state", /*schema_version=*/1,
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
        const fs::path path = core::path_from_utf8(text);
        if (path.is_absolute()) return false;
        for (const auto& part : path) {
            const auto name = core::path_to_generic_utf8(part);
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
    const auto root = fs::canonical(core::path_from_utf8(b_.mods_root_dir), ec);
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
        target = fs::canonical(core::path_from_utf8(found->mod_dir), ec);
    }
    if (ec || !is_strictly_inside_root(target, root) || core::path_to_generic_utf8(target.filename()) != mod_id) {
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
        const auto candidate = ModScanner::parse_manifest_json(document, core::path_to_generic_utf8(stage));
        if (!candidate || candidate->manifest.id != mod_id || candidate->manifest.is_native_entry() ||
            (!candidate->manifest.has_lua_entry() && candidate->manifest.wasm_entry.empty())) {
            return "Staged manifest must describe the same Lua or WebAssembly Mod";
        }
        const auto entry = core::path_from_utf8(candidate->manifest.entry_script);
        if (candidate->manifest.has_lua_entry() &&
            (!valid_path(core::path_to_generic_utf8(entry.lexically_relative(stage))) || entry.extension() != ".lua" ||
             !contained_path(entry, stage) || !fs::is_regular_file(entry, ec))) return "Invalid Lua entry script";
        if (const auto& wasm_entry = candidate->manifest.wasm_entry; !wasm_entry.empty()) {
            const auto file = stage / core::path_from_utf8(wasm_entry);
            std::array<char, 8> header{};
            constexpr std::array<char, 8> expected{0, 'a', 's', 'm', 1, 0, 0, 0};
            if (!valid_path(wasm_entry) || !contained_path(file, stage) ||
                !fs::is_regular_file(file, ec) || fs::file_size(file, ec) > IWasmHostPort::kMaxBinaryBytes ||
                !std::ifstream(file, std::ios::binary).read(header.data(), header.size()) || header != expected) {
                return "Invalid WebAssembly entry binary";
            }
        }
        const auto assets = fs::weakly_canonical(core::path_from_utf8(candidate->manifest.asset_root), ec);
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


bool HotReloadManager::import_mod(std::string_view source_dir, std::string* out_error) {
    if (source_dir.empty() || b_.mods_root_dir.empty()) {
        if (out_error) *out_error = "Invalid import source or mods directory";
        return false;
    }

    const fs::path src = core::path_from_utf8(source_dir);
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
    auto parsed = ModScanner::parse_manifest_json(json, core::path_to_generic_utf8(src), &parse_err);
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
                                      ? core::path_from_utf8(effective_base_files_dir())
                                      : core::path_from_utf8(b_.private_files_dir);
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
    const fs::path mods_root_fs = core::path_from_utf8(b_.mods_root_dir);
    fs::create_directories(mods_root_fs, ec);
    if (ec) {
        error = "Failed to create mods directory: " + ec.message();
        return false;
    }
    const auto root = fs::weakly_canonical(mods_root_fs, ec);
    if (ec) {
        error = "Failed to resolve mods directory: " + ec.message();
        return false;
    }
    const auto install_base = group.empty() ? root : root / core::path_from_utf8(group);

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
            if (is_reserved_system_mod_id(source.id) || (mod != mods_.end() && mod->protected_mod)) {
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
            if (mod != mods_.end() && !mod->mod_dir.empty() &&
                !paths_refer_to_same_dir(core::path_from_utf8(mod->mod_dir), item.dst_dir)) {
                const auto previous = fs::weakly_canonical(core::path_from_utf8(mod->mod_dir), ec);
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
    const fs::path src_zip = core::path_from_utf8(zip_path);
    if (!fs::is_regular_file(src_zip, ec)) {
        result.error = "Archive file does not exist";
        return result;
    }

    const fs::path stage_parent = !b_.import_dir.empty() ? core::path_from_utf8(b_.import_dir)
                                                         : core::path_from_utf8(b_.mods_root_dir);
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
        const auto outer_res = SecureZipExtractor::extract(core::path_to_utf8(src_zip), core::path_to_utf8(outer_dir));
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
        auto parsed = ModScanner::parse_manifest_json(json, core::path_to_generic_utf8(mod_dir), &parse_err);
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
            const std::string fname = core::path_to_utf8(entry.path().filename());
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
                const auto inner_res = SecureZipExtractor::extract(core::path_to_utf8(zf), core::path_to_utf8(inner_dir));
                if (!inner_res.ok) {
                    if (first_err.empty()) {
                        first_err = "Nested ZIP error (" + core::path_to_utf8(zf.filename()) + "): " + inner_res.error;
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
        const auto requested = core::path_to_utf8(core::path_from_utf8(display_name).stem());
        group = sanitize_group_folder_name(requested.empty() ? core::path_to_utf8(src_zip.stem()) : requested);
    }
    if (!install_mod_batch(discovered, group, result.error)) return result;

    const fs::path priv_dir = b_.private_files_dir.empty()
                                  ? core::path_from_utf8(effective_base_files_dir())
                                  : core::path_from_utf8(b_.private_files_dir);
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
                           core::path_to_utf8(src_zip.filename()) + "'" +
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
    const fs::path import_dir_fs = core::path_from_utf8(b_.import_dir);
    fs::create_directories(import_dir_fs, ec);
    if (!fs::is_directory(import_dir_fs, ec)) return 0;

    size_t imported = 0;
    std::string last_err;
    std::vector<fs::path> entries;
    for (const auto& entry : fs::directory_iterator(import_dir_fs, ec)) {
        const std::string fname = core::path_to_utf8(entry.path().filename());
        if (fname.empty() || fname[0] == '.') continue;
        entries.push_back(entry.path());
    }
    std::sort(entries.begin(), entries.end());

    for (const auto& path : entries) {
        std::error_code e_ec;
        if (fs::is_directory(path, e_ec)) {
            std::string err;
            if (import_mod(core::path_to_generic_utf8(path), &err)) {
                ++imported;
                std::error_code rm_ec;
                fs::remove_all(path, rm_ec);
            } else if (!err.empty()) {
                last_err = err;
            }
        } else if (fs::is_regular_file(path, e_ec) && has_archive_extension(path)) {
            const auto res = import_mod_archive(core::path_to_generic_utf8(path));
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
    const fs::path root_canon = fs::weakly_canonical(core::path_from_utf8(b_.mods_root_dir), ec);
    const fs::path target_canon = fs::weakly_canonical(core::path_from_utf8(target_dir), ec);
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
                                  ? core::path_from_utf8(effective_base_files_dir())
                                  : core::path_from_utf8(b_.private_files_dir);
    if (!priv_dir.empty()) {
        data::PrivateNativeDclStore::clear_attestation(priv_dir, mod_id);
    }
    if (b_.logger) {
        b_.logger->log(ARK_LOG_INFO, "HotReload", "Deleted user mod '" + std::string(mod_id) + "'");
    }
    return saved_state;
}


BackupArchiveResult HotReloadManager::export_full_backup(std::string_view dest_zip_path) const {
    BackupArchiveResult out;
    const std::string base_dir_str = effective_base_files_dir();
    if (base_dir_str.empty() && b_.mods_root_dir.empty()) {
        out.error = "Base directory is not configured";
        return out;
    }

    const fs::path base_dir = core::path_from_utf8(base_dir_str);
    fs::path out_zip = dest_zip_path.empty()
                           ? (base_dir / "backups" / ("ark_backup_" + format_utc_stamp_compact() + ".zip"))
                           : core::path_from_utf8(dest_zip_path);

    std::vector<ZipWriteEntry> entries;
    std::vector<std::string> included_mods;

    if (!b_.mods_root_dir.empty()) {
        const fs::path mods_root = core::path_from_utf8(b_.mods_root_dir);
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
        const fs::path st_path = core::path_from_utf8(b_.state_file_path);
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
                                      ? core::path_from_utf8(b_.profiles_dir)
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

    const std::string out_zip_utf8 = core::path_to_generic_utf8(out_zip);
    const auto zres = SecureZipWriter::create_from_entries(out_zip_utf8, entries);
    out.ok = zres.ok;
    out.archive_path = out_zip_utf8;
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
    const fs::path src_zip = core::path_from_utf8(src_zip_path);
    if (!fs::is_regular_file(src_zip, ec)) {
        out.error = "Backup archive does not exist";
        return out;
    }

    const fs::path base_dir = core::path_from_utf8(base_dir_str);
    const fs::path stage_parent = !b_.import_dir.empty()
                                      ? core::path_from_utf8(b_.import_dir)
                                      : (!base_dir.empty() ? base_dir : core::path_from_utf8(b_.mods_root_dir));
    fs::create_directories(stage_parent, ec);
    const fs::path stage_dir = stage_parent / (".ark_restore_stage_" + std::to_string(next_archive_stage_seq()));
    ScopedDirCleanup cleanup{stage_dir};

    const auto xres = SecureZipExtractor::extract(core::path_to_generic_utf8(src_zip), core::path_to_generic_utf8(stage_dir));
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

    for (auto it = live_user_mods.rbegin(); it != live_user_mods.rend(); ++it) {
        teardown_mod_resources(*it);
    }

    auto copy_tree = [&](const fs::path& src_root, const fs::path& dst_root,
                         bool skip_protected_mods, std::string& err) -> bool {
        std::error_code cec;
        fs::create_directories(dst_root, cec);
        if (cec) {
            err = "Failed to create directory '" + core::path_to_generic_utf8(dst_root) + "': " + cec.message();
            return false;
        }
        for (auto it = fs::recursive_directory_iterator(src_root, cec);
             !cec && it != fs::recursive_directory_iterator();
             it.increment(cec)) {
            std::error_code e_ec;
            if (it->is_symlink(e_ec) || !it->is_regular_file(e_ec)) continue;
            const fs::path rel = it->path().lexically_relative(src_root);
            const std::string rel_str = core::path_to_generic_utf8(rel);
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
        const fs::path mods_root = core::path_from_utf8(b_.mods_root_dir);
        fs::create_directories(mods_root, ec);
        const fs::path backup_mods = stage_dir / "mods";
        // Clear existing user mods before copying restored user mods so deleted/old mods don't linger
        for (auto it = fs::directory_iterator(mods_root, ec);
             !ec && it != fs::directory_iterator();
             it.increment(ec)) {
            std::error_code e_ec;
            const std::string fname = core::path_to_utf8(it->path().filename());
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
        if (!copy_file_atomic(backup_state, core::path_from_utf8(b_.state_file_path), err)) {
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
                                      ? core::path_from_utf8(b_.profiles_dir)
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
        const fs::path priv_dir_fs = core::path_from_utf8(b_.private_files_dir);
        for (const auto& mid : out.restored_mod_ids) {
            data::PrivateNativeDclStore::clear_attestation(priv_dir_fs, mid);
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
                       "Restored full backup from '" + core::path_to_generic_utf8(src_zip) + "' (" +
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

    const fs::path base_dir = core::path_from_utf8(base_dir_str);
    fs::path out_zip = dest_zip_path.empty()
                           ? (base_dir / "logs" / ("ark_diagnostics_" + format_utc_stamp_compact() + ".zip"))
                           : core::path_from_utf8(dest_zip_path);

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

    const std::string out_zip_utf8 = core::path_to_generic_utf8(out_zip);
    const auto zres = SecureZipWriter::create_from_entries(out_zip_utf8, entries);
    out.ok = zres.ok;
    out.archive_path = out_zip_utf8;
    out.file_count = zres.file_count;
    out.total_bytes = zres.total_bytes;
    out.error = zres.error;
    return out;
}

} // namespace ark::runtime
