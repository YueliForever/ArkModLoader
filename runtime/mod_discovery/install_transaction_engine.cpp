#include "hot_reload_internal.hpp"

#include <algorithm>
#include <chrono>
#include <utility>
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
#include "host/native_extension_lifecycle.hpp"
#include "wasm_host/wasm_host_port.hpp"

namespace ark::runtime {

namespace fs = std::filesystem;
using namespace hot_reload_detail;

namespace {

struct InstallBatchItem {
    std::string id;
    fs::path src_dir;
    fs::path dst_dir;
    fs::path orig_dir;
    fs::path staged_dir;
    fs::path backup_dir;
    fs::path backup_orig_dir;
    std::optional<bool> existed_before;
    std::string revision;
    std::string previous;
    std::string version;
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

} // namespace

namespace hot_reload_detail {

class InstallTransaction {
public:
    explicit InstallTransaction(fs::path root) : root_(std::move(root)) {}
    std::string operation = "install";
    std::string phase;
    std::string key;
    std::string source = "directory";
    std::string package;
    std::string signature;
    std::string detail;
    bool preserve_disabled = false;

    bool unchanged(bool staged) const {
        for (const auto& item : items) {
            if (item.revision.empty()) continue; // Legacy journal.
            const auto& directory = staged ? item.staged_dir : item.dst_dir;
            const auto& old = item.orig_dir.empty() ? item.dst_dir : item.orig_dir;
            if (staged && !item.previous.empty() && core::crypto::sha256_file(
                    core::path_to_generic_utf8(old / "mod.json")) != item.previous) return false;
            if (operation == "delete") {
                std::error_code ec;
                if (!staged && (fs::exists(item.dst_dir, ec) || ec)) return false;
            } else if (core::crypto::sha256_file(core::path_to_generic_utf8(directory / "mod.json")) != item.revision)
                return false;
        }
        return true;
    }


    PersistenceResult stage(const HotReloadConfig& config,
                            const std::function<std::string(const fs::path&)>& prepare = {}) {
        std::error_code ec;
        do {
            dir_ = root_ / (".ark_tx_" + std::to_string(next_archive_stage_seq()));
            if (fs::create_directory(dir_, ec)) break;
            if (ec) return io_failure("Failed to create install transaction: " + ec.message());
        } while (true);
        ScopedDirCleanup cleanup{dir_};
        key = core::path_to_utf8(dir_.filename()) + "-" +
            std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
        for (const auto* name : {"new", "bak_dst", "bak_prior"}) {
            fs::create_directory(dir_ / name, ec);
            if (ec) return io_failure("Failed to prepare staging directory: " + ec.message());
        }
        for (auto& item : items) {
            item.staged_dir = dir_ / "new" / item.id;
            item.backup_dir = dir_ / "bak_dst" / item.id;
            if (!item.orig_dir.empty()) item.backup_orig_dir = dir_ / "bak_prior" / item.id;
            // On iOS a directory copied in by another user can be readable but
            // not writable. Moving it across parents updates ".." and can fail
            // with EACCES. Journal a hidden, same-parent rename before swapping.
            if (config.platform.starts_with("ios")) {
                item.backup_dir = sibling_backup(item.dst_dir, "bak_dst", item.id);
                if (!item.orig_dir.empty())
                    item.backup_orig_dir = sibling_backup(item.orig_dir, "bak_prior", item.id);
                for (const auto& backup : {item.backup_dir, item.backup_orig_dir}) {
                    if (backup.empty()) continue;
                    bool present = false;
                    std::string error;
                    if (!directory_present(backup, present, error)) return io_failure(error);
                    if (present) return io_failure("Backup already exists for '" + item.id + "'");
                }
            }
            if (!valid_member(item)) return io_failure("Invalid install paths for '" + item.id + "'");

            std::string error;
            bool destination_exists = false;
            if (!directory_present(item.dst_dir, destination_exists, error)) return io_failure(error);
            item.existed_before = destination_exists;
            if (operation == "delete") {
                if (!destination_exists) return io_failure("Package directory disappeared");
                continue;
            }
            if (config.stage_mod_dir) {
                if (!config.stage_mod_dir(item.id, core::path_to_generic_utf8(item.src_dir),
                                          core::path_to_generic_utf8(item.staged_dir), error) && error.empty()) {
                    error = "staging callback failed";
                }
            } else {
                auto options = fs::copy_options::recursive;
                options |= fs::copy_options::skip_symlinks;
                fs::copy(item.src_dir, item.staged_dir, options, ec);
                if (ec) error = ec.message();
            }
            if (error.empty() && prepare) error = prepare(item.staged_dir);
            if (!error.empty() || !fs::is_regular_file(item.staged_dir / "mod.json", ec)) {
                return io_failure("Failed to copy mod '" + item.id + "': " +
                                  (error.empty() ? "staged mod.json missing" : error));
            }
        }
        cleanup.dir.clear();
        return PersistenceResult::success({});
    }

    PersistenceResult swap(const HotReloadConfig& config) {
        if (!unchanged(true)) return io_failure("Package changed before swap");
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
            if (operation != "delete" && !rename_step(item, item.staged_dir, item.dst_dir, error))
                return io_failure("Failed to activate mod '" + item.id + "': " + error);
        }
        if (!unchanged(false)) return io_failure("Package changed during swap");
        return save_journal(config, "committed");
    }

    PersistenceResult load(const fs::path& dir) {
        dir_ = dir;
        bool legacy_schema_v1 = false;
        const auto doc = data::load_versioned_document(
            dir_ / "tx_journal.dat",
            "mod_install_tx",
            3,
            [&](uint32_t from_version, core::json::JsonVal& payload) -> bool {
                if ((from_version != 1 && from_version != 2) || !payload.is_obj()) return false;
                legacy_schema_v1 = from_version == 1;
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

        phase = string_field(doc.payload, "state");
        if (phase != "swapping" && phase != "committed" && phase != "configured" &&
            phase != "restart" && phase != "applied" && phase != "failed" &&
            phase != "unconfirmed" && phase != "deferred") return io_failure("Unknown install journal state");
        if (!doc.migrated) {
            key = string_field(doc.payload, "key");
            operation = string_field(doc.payload, "operation");
            source = string_field(doc.payload, "source");
            package = string_field(doc.payload, "package");
            signature = string_field(doc.payload, "signature");
            detail = string_field(doc.payload, "detail");
            if (const auto* keep = doc.payload.find("preserve_disabled")) preserve_disabled = keep->as_bool();
            if (key.empty() || (operation != "install" && operation != "delete" && operation != "sync"))
                return io_failure("Invalid transaction header");
        } else if (phase != "committed" && phase != "swapping") return io_failure("Invalid legacy phase");
        group_created = core::path_from_utf8(string_field(doc.payload, "created_group_dir"));
        if (!group_created.empty() && !live_path(group_created)) return io_failure("Invalid install group path");
        const auto* entries = doc.payload.find("entries");
        if (!entries || !entries->is_arr() || entries->as_arr()->empty()) {
            return io_failure("Missing install journal entries");
        }
        for (const auto& entry : *entries->as_arr()) {
            InstallBatchItem item;
            item.id = string_field(entry, "mod_id");
            if (is_reserved_system_mod_id(item.id) || item.id.find_first_of("/\\:") != item.id.npos ||
                item.id.starts_with('.') || std::ranges::find(items, item.id, &InstallBatchItem::id) != items.end())
                return io_failure("Invalid or protected transaction member");
            item.revision = string_field(entry, "revision");
            item.previous = string_field(entry, "previous");
            item.version = string_field(entry, "version");
            if (!doc.migrated && item.revision.size() != 64) return io_failure("Invalid package revision");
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
        if (ec) return io_failure("Package cleanup deferred: " + ec.message());
        return PersistenceResult::success({});
    }

    void prune_previous_group_dirs() const {
        for (const auto& item : items) {
            if (!item.orig_dir.empty()) prune_empty_ancestors(item.orig_dir.parent_path(), root_);
        }
    }

    std::vector<InstallBatchItem> items;
    fs::path group_created;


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

    fs::path sibling_backup(const fs::path& live, std::string_view kind, const std::string& id) const {
        const auto token = key + "/" + std::string(kind) + "/" + id;
        return live.parent_path() / (".ark_bak_" + core::crypto::sha256_hex(token.data(), token.size()));
    }

    bool valid_member(const InstallBatchItem& item) const {
        std::error_code ec;
        const auto canonical_tx = fs::weakly_canonical(dir_, ec);
        if (ec) return false;
        const auto valid_slot = [&](const fs::path& path, std::string_view kind) {
            return contained_path(path, canonical_tx) &&
                   paths_refer_to_same_dir(path, dir_ / kind / item.id);
        };
        const auto valid_backup = [&](const fs::path& path, const fs::path& live, std::string_view kind) {
            if (valid_slot(path, kind)) return true;
            if (key.empty() || path != sibling_backup(live, kind, item.id)) return false;
            bool present = false;
            std::string error;
            return contained_path(path, root_) && directory_present(path, present, error);
        };
        return !item.id.empty() && (operation == "delete" || core::path_to_utf8(item.dst_dir.filename()) == item.id) &&
               live_path(item.dst_dir) && valid_slot(item.staged_dir, "new") &&
               valid_backup(item.backup_dir, item.dst_dir, "bak_dst") &&
               (item.orig_dir.empty() || (live_path(item.orig_dir) &&
                !paths_refer_to_same_dir(item.dst_dir, item.orig_dir) &&
                valid_backup(item.backup_orig_dir, item.orig_dir, "bak_prior")));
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

public:
    PersistenceResult save_journal(const HotReloadConfig& config, std::string_view state) {
        if (config.allow_install_journal_write && !config.allow_install_journal_write(state)) {
            return io_failure("Install transaction journal write rejected (" + std::string(state) + ")");
        }
        core::json::JsonArray entries;
        entries.reserve(items.size());
        for (const auto& item : items) {
            core::json::JsonObject entry;
            entry.emplace_back("mod_id", core::json::JsonVal{item.id});
            entry.emplace_back("revision", core::json::JsonVal{item.revision});
            entry.emplace_back("previous", core::json::JsonVal{item.previous});
            entry.emplace_back("version", core::json::JsonVal{item.version});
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
        root.emplace_back("preserve_disabled", core::json::JsonVal{preserve_disabled});
        root.emplace_back("operation", core::json::JsonVal{operation});
        root.emplace_back("key", core::json::JsonVal{key});
        root.emplace_back("source", core::json::JsonVal{source});
        root.emplace_back("package", core::json::JsonVal{package});
        root.emplace_back("signature", core::json::JsonVal{signature});
        root.emplace_back("detail", core::json::JsonVal{detail});
        root.emplace_back("created_group_dir", core::json::JsonVal{core::path_to_generic_utf8(group_created)});
        root.emplace_back("entries", core::json::JsonVal{std::move(entries)});
        std::string error;
        if (!data::save_versioned_document(dir_ / "tx_journal.dat", "mod_install_tx", 3,
                                           core::json::JsonVal{std::move(root)}, &error)) {
            return io_failure("Failed to write install transaction journal (" + std::string(state) + "): " + error);
        }
        phase = state;
        return PersistenceResult::success({});
    }

    PersistenceResult finish(const HotReloadConfig& config) const {
        if (config.allow_install_journal_write && !config.allow_install_journal_write("cleanup"))
            return io_failure("Package cleanup deferred");
        // Keep one bounded diagnostic receipt, never use it as runtime authority.
        if (!key.empty()) {
            std::string bytes, error;
            if (!data::read_file_bytes(dir_ / "tx_journal.dat", bytes) ||
                !data::atomic_write_file(root_ / ".ark_last_install.dat", bytes, &error))
                return io_failure("Cannot retain package result: " + error);
        }
        // Keep the first previous copy until a confirmed replacement or explicit uninstall.
        const auto rollback = root_ / ".ark_rollback";
        std::error_code ec;
        bool exists = false;
        std::string error;
        if (!directory_present(rollback, exists, error)) return io_failure(error);
        for (const auto& item : items) {
            const auto saved = rollback / item.id;
            const auto& old = item.orig_dir.empty() ? item.backup_dir : item.backup_orig_dir;
            bool retain_old = false;
            if (phase == "failed" || phase == "unconfirmed") {
                if (!item.previous.empty() && !fs::exists(saved, ec) && !ec) {
                    fs::create_directories(rollback, ec);
                    if (!ec) fs::rename(old, saved, ec);
                    if (old.filename().string().starts_with(".ark_bak_") &&
                        (ec == std::errc::permission_denied || ec == std::errc::operation_not_permitted)) {
                        retain_old = true;
                        if (config.logger) config.logger->log(ARK_LOG_WARN, "HotReload",
                            "Rollback retained at " + core::path_to_generic_utf8(old));
                        ec.clear();
                    }
                }
            } else if (exists && (phase == "applied" || operation == "delete")) {
                fs::remove_all(saved, ec);
            }
            if (ec) return io_failure("Package rollback copy: " + ec.message());
            // A read-only tree may also deny recursive removal. It is already
            // outside discovery. Do not strand a committed transaction on GC.
            const auto discard_sibling = [&](const fs::path& backup, const fs::path& live, std::string_view kind) {
                if (live.empty() || backup != sibling_backup(live, kind, item.id) || (retain_old && backup == old))
                    return;
                fs::remove_all(backup, ec);
                if (ec && config.logger) config.logger->log(ARK_LOG_WARN, "HotReload",
                    "Inactive backup retained at " + core::path_to_generic_utf8(backup) + ": " + ec.message());
                ec.clear();
            };
            discard_sibling(item.backup_dir, item.dst_dir, "bak_dst");
            discard_sibling(item.backup_orig_dir, item.orig_dir, "bak_prior");
        }
        prune_previous_group_dirs();
        if (operation == "delete") prune_empty_ancestors(items.front().dst_dir.parent_path(), root_);
        return cleanup();
    }

private:
    fs::path root_;
    fs::path dir_;
};

} // namespace hot_reload_detail

bool HotReloadManager::recover_interrupted_installs_gated() {
    if (restore_recovery_pending_) return false;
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
            if (entry_ec && b_.logger) b_.logger->log(ARK_LOG_WARN, "HotReload",
                "Package cleanup deferred: " + entry_ec.message());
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
            auto& tx = transaction;
            if (tx.phase.empty() || tx.phase == "swapping") {
                recovered = tx.rollback();
            } else {
                if (tx.phase == "deferred") {
                    if (native_startup_attempted_ || !activations_.empty() || !active_native_mods_.empty())
                        return false; // Only the next process can publish the prepared revision.
                    if (!tx.unchanged(true)) { pending_committed_install_ = true; return false; }
                    recovered = tx.save_journal(b_, "swapping");
                    if (recovered.ok()) recovered = tx.swap(b_);
                    if (!recovered.ok()) {
                        const auto rollback = tx.rollback();
                        if (!rollback.ok()) recovered = rollback;
                    } else tx.phase = "committed";
                }
                if (recovered.ok() && !tx.unchanged(false)) recovered = io_failure("Committed files changed");
                if (recovered.ok() && tx.phase == "committed") {
                    recovered = save_install_state(tx);
                    if (recovered.ok() && !tx.key.empty()) {
                        tx.detail = "Configuration recovered. Re-evaluate on startup";
                        recovered = tx.save_journal(b_, "restart");
                    }
                } else if (recovered.ok() && tx.phase == "configured") {
                    tx.detail = "Activation unconfirmed after interruption. No automatic retry";
                    recovered = tx.save_journal(b_, "unconfirmed");
                }
                if (recovered.ok() && tx.phase == "unconfirmed" && tx.operation != "delete") {
                    std::lock_guard lock(mutex_);
                    for (const auto& item : tx.items)
                        recovery_notes_[item.id] = "Activation unconfirmed. Inspect and enable explicitly";
                    recovered = save_toggle_overrides_locked();
                }
                if (recovered.ok()) {
                    for (const auto& item : tx.items) {
                        if (active_native_mods_.contains(item.id) || activations_.contains(item.id)) {
                            recovered = io_failure("Old package held until restart");
                            break;
                        }
                    }
                    if (recovered.ok()) recovered = tx.finish(b_);
                }
            }
        }
        if (!recovered.ok()) {
            all_recovered = false;
            pending_committed_install_ = true;
            if (b_.logger) {
                b_.logger->log(ARK_LOG_ERROR, "HotReload",
                    "Install transaction " + core::path_to_utf8(dir.filename()) + " pending: " + recovered.error().context);
            }
        }
    }
    return all_recovered;
}


void HotReloadManager::load_toggle_overrides_locked() {
    state_unreadable_ = false;
    install_sources_.clear();
    recovery_notes_.clear();
    configured_transaction_.clear();
    toggle_overrides_.clear();
    granted_consents_.clear();
    allow_unbundled_native_extensions_ = false;
    if (b_.state_file_path.empty()) return;

    const auto state_path = core::path_from_utf8(b_.state_file_path);
    const auto doc = data::load_versioned_document(
        state_path, "mods_state", /*current_schema_version=*/1);
    if (doc.ok() && doc.payload.is_obj()) {
        if (const auto* tx = doc.payload.find("transaction"); tx && tx->is_str())
            configured_transaction_ = tx->as_str();
        if (const auto* notes = doc.payload.find("unconfirmed"); notes && notes->is_obj()) {
            for (const auto& [id, note] : *notes->as_obj())
                if (note.is_str()) recovery_notes_[id] = note.as_str();
        }
        if (const auto* sources = doc.payload.find("sources"); sources && sources->is_obj()) {
            for (const auto& [id, source] : *sources->as_obj())
                if (source.is_str()) install_sources_[id] = source.as_str();
        }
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
    if (doc.status != data::DocumentLoadStatus::LegacyFormat) {
        state_unreadable_ = doc.status != data::DocumentLoadStatus::NotFound;
        return;
    }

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
    return write_preferences(toggle_overrides_, granted_consents_, install_sources_,
                             configured_transaction_, allow_unbundled_native_extensions_, recovery_notes_);
}

PersistenceResult HotReloadManager::write_preferences(const std::unordered_map<std::string, bool>& toggles,
    const std::unordered_map<std::string, uint32_t>& consents,
    const std::unordered_map<std::string, std::string>& origins, const std::string& key, bool native,
    const std::unordered_map<std::string, std::string>& notes) const {
    if (restore_recovery_pending_) return io_failure("Backup recovery pending");
    if (b_.state_file_path.empty()) return PersistenceResult::success({});
    const auto path = core::path_from_utf8(b_.state_file_path);
    std::string reason;
    if (!data::prepare_document_update(path, "mods_state", 1, &reason))
        return io_failure("Failed to save mod state: " + reason);
    std::vector<std::pair<std::string, bool>> sorted_toggles(
        toggles.begin(), toggles.end());
    std::sort(sorted_toggles.begin(), sorted_toggles.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    core::json::JsonObject enabled_obj;
    enabled_obj.reserve(sorted_toggles.size());
    for (const auto& [id, en] : sorted_toggles) {
        enabled_obj.emplace_back(id, core::json::JsonVal{en});
    }

    std::vector<std::pair<std::string, uint32_t>> sorted_consents(
        consents.begin(), consents.end());
    std::sort(sorted_consents.begin(), sorted_consents.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    core::json::JsonObject consents_obj;
    for (const auto& [id, mask] : sorted_consents) {
        if (mask != 0) consents_obj.emplace_back(id, core::json::JsonVal{static_cast<double>(mask)});
    }

    core::json::JsonObject root;
    core::json::JsonObject sources;
    for (const auto& [id, source] : origins) sources.emplace_back(id, core::json::JsonVal{source});
    core::json::JsonObject unresolved;
    for (const auto& [id, message] : notes) unresolved.emplace_back(id, core::json::JsonVal{message});
    root.emplace_back("unconfirmed", core::json::JsonVal{std::move(unresolved)});
    root.emplace_back("sources", core::json::JsonVal{std::move(sources)});
    root.emplace_back("transaction", core::json::JsonVal{key});
    root.emplace_back("enabled", core::json::JsonVal{std::move(enabled_obj)});
    root.emplace_back("consents", core::json::JsonVal{std::move(consents_obj)});
    root.emplace_back("allow_unbundled_native_extensions",
                      core::json::JsonVal{native});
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

PersistenceResult HotReloadManager::save_install_state(const InstallTransaction& tx) {
    if (!tx.key.empty() && configured_transaction_ == tx.key) return PersistenceResult::success({});
    const auto priv = core::path_from_utf8(b_.private_files_dir.empty() ? effective_base_files_dir() : b_.private_files_dir);
    for (const auto& item : tx.items) {
        if (priv.empty()) continue;
        if (!tx.package.empty()) {
            std::string error;
            if (!data::PrivateNativeDclStore::record_attestation(priv, item.id, tx.package, tx.signature, &error))
                return io_failure("Native attestation failed: " + error);
        } else {
            data::PrivateNativeDclStore::clear_attestation(priv, item.id);
            if (data::PrivateNativeDclStore::has_attestation(priv, item.id))
                return io_failure("Cannot retire stale native attestation");
        }
    }
    // The lifecycle gate serializes preference writers. Readers keep the
    // previous snapshot until the atomic document has reached disk.
    auto toggles = toggle_overrides_;
    auto consents = granted_consents_;
    auto sources = install_sources_;
    auto notes = recovery_notes_;
    for (const auto& item : tx.items) {
        if (tx.operation != "sync") {
            if (!tx.key.empty()) consents.erase(item.id);
            if (tx.operation == "delete") toggles.erase(item.id);
            else if (!tx.preserve_disabled || !toggles.contains(item.id)) toggles[item.id] = true;
        }
        if (tx.operation != "sync") notes.erase(item.id);
        if (tx.operation == "delete") sources.erase(item.id);
        else sources[item.id] = tx.source;
    }
    const auto saved = write_preferences(toggles, consents, sources, tx.key, allow_unbundled_native_extensions_, notes);
    {
        std::lock_guard lock(mutex_);
        if (!saved.ok()) {
            for (const auto& item : tx.items) state_write_errors_[item.id] = saved.error().context;
            return saved;
        }
        toggle_overrides_.swap(toggles);
        granted_consents_.swap(consents);
        install_sources_.swap(sources);
        recovery_notes_.swap(notes);
        configured_transaction_ = tx.key;
        for (const auto& item : tx.items) {
            state_write_errors_.erase(item.id);
        }
    }
    if (b_.crash_guard && tx.operation != "sync")
        for (const auto& item : tx.items) (void)b_.crash_guard->clear_quarantine(item.id);
    return PersistenceResult::success({});
}

bool HotReloadManager::can_replace_files(const std::vector<std::string>& ids) const {
    if (b_.scripts_drained && !b_.scripts_drained()) return false;
    std::lock_guard lock(mutex_);
    for (const auto& id : ids) {
        if (active_native_mods_.contains(id)) return false;
        if (auto it = activations_.find(id); it != activations_.end()) {
            const auto& a = it->second;
            if ((a.package && !a.package->drained()) || (a.lua && !a.lua->drained()) ||
                (a.wasm && !a.wasm->drained()) || a.native) return false;
        }
    }
    return true;
}

SingleReloadResult HotReloadManager::commit_package_change(InstallTransaction& tx, const AsyncRequest& request) {
    SingleReloadResult result;
    result.stage = "preflight";
    const auto reject = [&](std::string reason) {
        result.error = std::move(reason);
        const auto cleanup = tx.cleanup();
        if (!cleanup.ok()) result.error += ". " + cleanup.error().context;
        return result;
    };
    std::vector<std::string> ids;
    if (state_unreadable_) return reject("Cannot replace packages with unreadable mod preferences");
    auto disk = scan_users();
    for (auto& item : tx.items) {
        ids.push_back(item.id);
        const auto old = std::ranges::find(disk, item.id, &core::ModManifest::id);
        if (old != disk.end()) {
            item.previous = old->source_sha256;
            const auto& previous = item.orig_dir.empty() ? item.dst_dir : item.orig_dir;
            if (!paths_refer_to_same_dir(core::path_from_utf8(old->mod_directory), previous))
                return reject("Installation path changed: " + item.id);
            disk.erase(old);
        } else if (item.existed_before.value_or(false) || !item.orig_dir.empty()) {
            return reject("Refused to overwrite unknown directory: " + item.id);
        }
        if (tx.operation == "delete") {
            item.revision = item.previous;
            continue;
        }
        std::string raw, error;
        if (!data::read_file_bytes(item.staged_dir / "mod.json", raw)) return reject("Cannot read staged manifest");
        auto staged = ModScanner::parse_manifest_json(raw, core::path_to_generic_utf8(item.dst_dir), &error);
        if (!staged || staged->manifest.id != item.id) return reject("Staged manifest changed: " + error);
        const auto& manifest = staged->manifest;
        const auto entry_present = [&](const fs::path& entry) {
            std::error_code ec;
            return !entry.empty() && contained_path(item.staged_dir / entry, item.staged_dir) &&
                   fs::is_regular_file(item.staged_dir / entry, ec);
        };
        if (manifest.has_lua_entry() &&
            !entry_present(core::path_from_utf8(manifest.entry_script).lexically_relative(item.dst_dir)))
            return reject("Missing staged Lua entry: " + item.id);
        if (!manifest.wasm_entry.empty() && !entry_present(core::path_from_utf8(manifest.wasm_entry)))
            return reject("Missing staged WebAssembly entry: " + item.id);
        item.revision = staged->manifest.source_sha256;
        item.version = staged->manifest.version.to_string();
        disk.push_back(std::move(staged->manifest));
    }
    // LifecycleGate excludes concurrent writers. The worker owns staging and
    // durable writes. Only Main/GL may inspect providers or enter user code.
    const auto on_main = [&](auto fn) {
        if (!request) { fn(); return true; }
        return b_.main_thread->post_and_wait([&](std::string*) {
            fn();
            return true;
        }, std::chrono::seconds(10), {}, &result.error);
    };
    ChangePlan change;
    bool borrowed = false, replacing_live = false;
    if (!on_main([&] {
        change = prepare_change(ids, std::move(disk), false, tx.operation == "install", false, tx.operation == "delete");
        borrowed = !can_replace_files(change.reload.stop);
        std::lock_guard lock(mutex_);
        replacing_live = std::ranges::any_of(ids, [&](const auto& id) { return activations_.contains(id); });
    })) return reject(result.error);
    auto& plan = change.reload;
    if (!plan.error.empty()) return reject(plan.error);
    if (tx.operation == "delete" && plan.requires_restart) return reject("Disable native dependents and restart first");
    const bool deferred = plan.requires_restart && (replacing_live || !plan.stop.empty());
    if (!deferred && borrowed) return reject("Package in use. Retry after callbacks drain");
    // Other consumers in the closure are not part of the directory swap.
    // Recheck those inputs without a second directory traversal or solve.
    const auto consumers_unchanged = [&] {
        for (const auto& mod : plan.activation.ordered_mods) {
            if (std::ranges::find(ids, mod.id) != ids.end()) continue;
            const auto file = core::path_from_utf8(mod.mod_directory) / "mod.json";
            if (core::crypto::sha256_file(core::path_to_generic_utf8(file)) != mod.source_sha256) return false;
        }
        return true;
    };
    if (stopping_ || !tx.unchanged(true) || (deferred && !consumers_unchanged()))
        return reject("Package changed or host stopping");
    if (request && request.phase() != RequestPhase::Committed && !request.commit())
        return reject("Import cancelled before commit");
    if (deferred) {
        tx.preserve_disabled = true;
        const auto journal = tx.save_journal(b_, "deferred");
        if (!journal.ok()) return reject(journal.error().context);
        result.files_committed = result.requires_restart = true;
        result.stage = "restart";
        std::lock_guard lock(mutex_);
        for (const auto& item : tx.items) {
            auto st = std::ranges::find(mods_, item.id, &ModRuntimeState::id);
            if (st == mods_.end()) {
                auto candidate = std::ranges::find(change.states, item.id, &ModRuntimeState::id);
                mods_.push_back(std::move(*candidate));
                st = std::prev(mods_.end());
                st->version = item.version;
            }
            st->source = tx.source;
            st->installed_version = item.version;
            st->staged = st->requires_restart = true;
            st->blocked_stage = "restart";
            st->last_error = "Update staged. Restart to replace the resident package";
        }
        return result;
    }
    result.stage = "swap";
    const auto journal = tx.save_journal(b_, "swapping");
    if (!journal.ok()) return reject(journal.error().context);
    auto step = consumers_unchanged() ? tx.swap(b_) : io_failure("Dependent changed before swap");
    if (!step.ok()) {
        result.error = step.error().context;
        const auto restored = tx.rollback();
        if (!restored.ok()) {
            pending_committed_install_ = true;
            result.error += ". Recovery pending: " + restored.error().context;
        }
        return result;
    }
    pending_committed_install_ = true;
    result.files_committed = true;
    result.stage = "configuration";
    step = save_install_state(tx);
    result.configuration_saved = step.ok();
    if (step.ok()) step = tx.save_journal(b_, "configured");
    if (!step.ok()) {
        result.error = "Files committed. " + step.error().context;
        result.requires_restart = true;
        std::lock_guard lock(mutex_);
        for (const auto& item : tx.items) {
            auto st = std::ranges::find(mods_, item.id, &ModRuntimeState::id);
            if (st == mods_.end()) {
                mods_.emplace_back();
                st = std::prev(mods_.end());
                st->id = st->name = item.id;
                st->enabled = false;
            }
            st->installed_version = item.version;
            st->mod_dir = core::path_to_generic_utf8(item.dst_dir);
            st->blocked_stage = "configuration";
            st->last_error = result.error;
            st->requires_restart = true;
        }
        return result;
    }
    change.committed = true;
    if (!tx.unchanged(false) || !consumers_unchanged()) {
        result.error = "Files changed after configuration. Activation unconfirmed";
        result.unconfirmed = true;
    } else if (!on_main([&] { result = apply_change(change); })) {
        result.unconfirmed = true;
        if (result.error.empty()) result.error = "No Main/GL confirmation";
    }
    result.files_committed = result.configuration_saved = true;
    tx.detail = result.error;
    const auto phase = result.unconfirmed ? "unconfirmed" : !result.error.empty() ? "failed" :
                       result.requires_restart ? "restart" : "applied";
    step = tx.save_journal(b_, phase);
    const bool recorded = step.ok();
    if (step.ok() && !pending_ && !result.unconfirmed) step = tx.finish(b_);
    if (!step.ok() || result.unconfirmed) {
        result.ok = false;
        result.unconfirmed |= !recorded;
        result.requires_restart = true;
        result.stage = result.unconfirmed ? "unconfirmed" : "cleanup";
        if (!step.ok()) {
            if (!result.error.empty()) result.error += ". ";
            result.error += "Files and configuration committed. " + step.error().context;
        }
        std::lock_guard lock(mutex_);
        for (auto& st : mods_) {
            const auto item = std::ranges::find(tx.items, st.id, &InstallBatchItem::id);
            if (item == tx.items.end()) continue;
            st.installed_version = item->version;
            st.last_error = result.error;
            st.blocked_stage = result.stage;
            st.requires_restart = true;
        }
    }
    pending_committed_install_ = !step.ok() || pending_ || result.unconfirmed;
    return result;
}

SingleReloadResult HotReloadManager::sync_dev_files(std::string_view mod_id, const core::json::JsonArray& changes) {
    SingleReloadResult result;
    LifecycleGate gate(*this, LifecycleOp::Install, &result.error);
    if (!gate) {
        result.effective_sandbox = effective_sandbox_mode();
        return result;
    }
    return sync_gated(mod_id, changes, {});
}

SingleReloadResult HotReloadManager::sync_gated(std::string_view mod_id, const core::json::JsonArray& changes,
                                                const AsyncRequest& request) {
    SingleReloadResult result;
    result.stage = "staging";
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
        auto ext = core::path_to_generic_utf8(path.extension());
        std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text == "mod.json" || ext == ".lua" || ext == ".plist" || ext == ".wasm" ||
               ext == ".html" || ext == ".htm" || ext == ".css" || ext == ".js" ||
               ext == ".mjs" || ext == ".json" || ext == ".svg";
    };
    if (!recover_interrupted_installs_gated()) {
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
    transaction.operation = "sync";
    transaction.source = "developer";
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
    return commit_package_change(transaction, request);
}

SingleReloadResult HotReloadManager::install_mod_batch(const std::vector<InstallSource>& sources,
    std::string_view group, std::string source_type, const AsyncRequest& request, std::string package, std::string signature) {
    SingleReloadResult result;
    result.stage = "staging";
    auto& error = result.error;
    if (!recover_interrupted_installs_gated()) {
        error = "A previous installation needs recovery before another import";
        return result;
    }

    std::error_code ec;
    const fs::path mods_root_fs = core::path_from_utf8(b_.mods_root_dir);
    fs::create_directories(mods_root_fs, ec);
    if (ec) {
        error = "Failed to create mods directory: " + ec.message();
        return result;
    }
    const auto root = fs::weakly_canonical(mods_root_fs, ec);
    if (ec) {
        error = "Failed to resolve mods directory: " + ec.message();
        return result;
    }
    const auto install_base = group.empty() ? root : root / core::path_from_utf8(group);

    InstallTransaction transaction(root);
    transaction.source = std::move(source_type);
    transaction.package = std::move(package);
    transaction.signature = std::move(signature);
    if (!group.empty()) {
        if (is_reserved_system_mod_id(group) || fs::exists(install_base / "mod.json", ec)) {
            error = "Cannot install inside a package or protected folder";
            return result;
        }
        bool group_exists = false;
        if (!directory_present(install_base, group_exists, error)) return result;
        if (!group_exists) transaction.group_created = install_base;
    }

    {
        std::lock_guard lock(mutex_);
        for (const auto& source : sources) {
            const auto mod = std::find_if(mods_.begin(), mods_.end(),
                [&](const auto& candidate) { return candidate.id == source.id; });
            if (is_reserved_system_mod_id(source.id) || (mod != mods_.end() && mod->protected_mod)) {
                error = "Cannot overwrite protected system mod: " + source.id;
                return result;
            }
            if (active_native_mods_.contains(source.id) && (mod == mods_.end() || !mod->loaded)) {
                error = "Disable the running native mod and restart before replacing: " + source.id;
                return result;
            }

            InstallBatchItem item;
            item.id = source.id;
            item.src_dir = source.source_dir;
            item.dst_dir = install_base / source.id;
            if (paths_refer_to_same_dir(item.src_dir, item.dst_dir)) {
                error = "Import source is already the active installation directory";
                return result;
            }
            if (mod != mods_.end() && !mod->mod_dir.empty() &&
                !paths_refer_to_same_dir(core::path_from_utf8(mod->mod_dir), item.dst_dir)) {
                const auto previous = fs::weakly_canonical(core::path_from_utf8(mod->mod_dir), ec);
                if (ec) {
                    error = "Failed to resolve previous installation of '" + source.id + "': " + ec.message();
                    return result;
                }
                bool previous_exists = false;
                if (is_strictly_inside_root(previous, root)) {
                    if (!directory_present(previous, previous_exists, error)) return result;
                    if (previous_exists) item.orig_dir = previous;
                }
            }
            transaction.items.push_back(std::move(item));
        }
    }

    const auto staged = transaction.stage(b_);
    if (!staged.ok()) {
        result.error = staged.error().context;
        return result;
    }
    return commit_package_change(transaction, request);
}

bool HotReloadManager::delete_mod(std::string_view mod_id, std::string* out_error) {
    if (!is_safe_mod_folder_name(mod_id) || b_.mods_root_dir.empty()) {
        if (out_error) *out_error = "Invalid mod_id";
        return false;
    }

    LifecycleGate gate(*this, LifecycleOp::Delete, out_error);
    if (!gate) return false;
    if (!recover_interrupted_installs_gated()) {
        if (out_error) *out_error = "A previous installation needs recovery before deletion";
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
    if (ec || target_dir.empty()) {
        if (out_error) *out_error = "Cannot resolve mod directory";
        return false;
    }
    const fs::path target_canon = fs::weakly_canonical(core::path_from_utf8(target_dir), ec);
    if (ec || !is_strictly_inside_root(target_canon, root_canon)) {
        if (out_error) *out_error = "Refused deletion outside mods directory";
        return false;
    }

    InstallTransaction tx(root_canon);
    tx.operation = "delete";
    InstallBatchItem item;
    item.id = mod_id;
    item.dst_dir = target_canon;
    tx.items.push_back(std::move(item));
    const auto staged = tx.stage(b_);
    if (!staged.ok()) {
        if (out_error) *out_error = staged.error().context;
        return false;
    }
    const auto result = commit_package_change(tx);
    if (out_error) *out_error = result.error;
    return result.ok;
}

bool HotReloadManager::clear_mod_data(std::string_view mod_id, std::string* out_error) {
    LifecycleGate gate(*this, LifecycleOp::Delete, out_error);
    if (!gate) return false;
    const auto fail = [&](std::string message) {
        if (out_error) *out_error = std::move(message);
        return false;
    };
    const std::string id(mod_id);
    auto bucket = id;
    std::ranges::transform(bucket, bucket.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!is_safe_mod_folder_name(id) || is_reserved_system_mod_id(bucket) ||
        id.starts_with('.') || id.ends_with('.') || b_.base_files_dir.empty() ||
        bucket == "offline_history" || bucket == "score_purge_queue" || bucket == "local_score_song_ids")
        return fail("Invalid or protected storage namespace");
    const auto states = list_mods();
    const auto state = std::ranges::find(states, id, &ModRuntimeState::id);
    bool is_live_or_native = false;
    {
        std::lock_guard lock(mutex_);
        is_live_or_native = active_native_mods_.contains(id) || activations_.contains(id);
    }
    if (state == states.end() || state->enabled || state->protected_mod || state->requires_restart ||
        state->loaded || is_live_or_native ||
        !recover_interrupted_installs_gated()) return fail("Disable the installed package before clearing its data");
    if (b_.on_backup_prepare && !b_.on_backup_prepare()) return fail("Cannot flush user data");
    const auto root = core::path_from_utf8(b_.base_files_dir) / "mod_data";
    const auto kv = root / (id + ".dat");
    const auto files = root / id / "files";
    std::error_code ec;
    for (const auto& path : {root, kv, root / id, files}) {
        if (fs::is_symlink(path, ec) || (ec && ec != std::errc::no_such_file_or_directory))
            return fail("Unsafe storage path");
    }
    const auto doc = data::load_versioned_document(kv, "mod_storage." + id, 1);
    if (!doc.ok() && doc.status != data::DocumentLoadStatus::NotFound &&
        doc.status != data::DocumentLoadStatus::LegacyFormat) return fail("Unknown storage format. Original retained");
    if (b_.set_backup_writes_paused) b_.set_backup_writes_paused(true);
    fs::remove(kv, ec);
    if (!ec) fs::remove_all(files, ec);
    if (b_.on_backup_restored) b_.on_backup_restored();
    if (b_.set_backup_writes_paused) b_.set_backup_writes_paused(false);
    if (ec) return fail("Data cleanup incomplete: " + ec.message());
    return true;
}

} // namespace ark::runtime
