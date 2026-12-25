#include "hot_reload_internal.hpp"
#include "host/native_extension_lifecycle.hpp"
#include "wasm_host/wasm_host_port.hpp"
#include <sstream>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <unordered_set>

#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "data/atomic_document_store.hpp"
#include "data/settings_document.hpp"
#include "data/private_native_dcl.hpp"
#include "data/zip_archive.hpp"

namespace ark::runtime {

namespace fs = std::filesystem;
using namespace hot_reload_detail;

namespace {

using core::json::JsonObject;
using core::json::JsonVal;

bool is_protected_package(const fs::path& dir) {
    std::error_code ec;
    const fs::path manifest = dir / "mod.json";
    if (fs::is_regular_file(manifest, ec)) {
        std::ifstream ifs(manifest, std::ios::binary);
        if (ifs) {
            std::string json((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            auto parsed = ModScanner::parse_manifest_json(json, core::path_to_generic_utf8(dir), nullptr);
            if (parsed && is_reserved_system_mod_id(parsed->manifest.id)) {
                return true;
            }
        }
    }
    return is_reserved_system_mod_id(core::path_to_utf8(dir.filename()));
}

bool is_backup_excluded_mods_entry(std::string_view rel_posix) {
    if (rel_posix.empty()) return true;
    const size_t slash = rel_posix.find('/');
    const std::string_view top = (slash == std::string_view::npos) ? rel_posix : rel_posix.substr(0, slash);
    if (top.empty() || top[0] == '.' || is_reserved_system_mod_id(top)) {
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

std::vector<std::string> backup_mod_ids(const fs::path& root) {
    std::vector<std::string> ids;
    for (const auto& mod : ModScanner::scan_directory(core::path_to_generic_utf8(root), nullptr, true)) {
        if (!mod.id.empty() && !is_reserved_system_mod_id(mod.id)) ids.push_back(mod.id);
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

// Only host configuration selects live paths. Neither a ZIP entry nor a journal
// string is ever used as a destination for a live rename.
struct RestoreItem {
    std::string key;
    std::string entry;
    std::string flag;
    fs::path live;
    bool directory;
    bool had_old = false;
    std::string relative_path{};
};

std::vector<RestoreItem> restore_targets(const HotReloadConfig& cfg) {
    const fs::path base = core::path_from_utf8(cfg.base_files_dir);
    std::vector<RestoreItem> items{
        {"mods", "mods", "", core::path_from_utf8(cfg.mods_root_dir), true},
        {"state", "state/mods_state.dat", "has_mods_state", core::path_from_utf8(cfg.state_file_path), false},
        {"settings", "config/settings.cfg", "has_settings", base / "settings.cfg", false},
        {"mod_data", "mod_data", "has_mod_data", base / "mod_data", true},
        {"profiles", "profiles", "has_profiles",
         cfg.profiles_dir.empty() ? base / "profiles" : core::path_from_utf8(cfg.profiles_dir), true},
    };
    const auto root = fs::canonical(base);
    std::vector<fs::path> used{root / ".ark_restore"};
    for (auto& item : items) {
        if (item.live.empty()) continue;
        if (fs::is_symlink(fs::symlink_status(item.live))) {
            throw std::runtime_error("Restore target is a link: " + item.key);
        }
        item.live = fs::weakly_canonical(item.live);
        if (!is_strictly_inside_root(item.live, root)) {
            throw std::runtime_error("Restore target outside data directory: " + item.key);
        }
        item.relative_path = core::path_to_generic_utf8(item.live.lexically_relative(root));
        for (const auto& path : used) {
            if (item.live == path || is_strictly_inside_root(item.live, path) ||
                is_strictly_inside_root(path, item.live)) {
                throw std::runtime_error("Overlapping restore targets: " + item.key);
            }
        }
        used.push_back(item.live);
    }
    return items;
}

bool present(const fs::path& path, bool directory = true) {
    const auto status = fs::symlink_status(path);
    if (!fs::exists(status)) return false;
    if (directory ? !fs::is_directory(status) : !fs::is_regular_file(status)) {
        throw std::runtime_error("Unexpected restore path type: " + core::path_to_generic_utf8(path));
    }
    return true;
}

bool is_restore_workspace(const fs::path& work) {
    std::string owner;
    return present(work / "owner", false) && data::read_file_bytes(work / "owner", owner) &&
           owner == "ark_full_backup_v1";
}

// The journal is immutable. Each rename leaves exactly one copy of the new
// item in ready/ or live, and (if it existed) one original in live or old/.
void write_plan(const fs::path& stage, const std::vector<RestoreItem>& items) {
    JsonObject plan;
    for (const auto& item : items) {
        plan.emplace_back(item.key, JsonVal{JsonObject{
            {"path", JsonVal{item.relative_path}},
            {"had_old", JsonVal{item.had_old}},
        }});
    }
    std::string error;
    if (!data::save_versioned_document(stage / "plan.json", "backup_restore", 1, JsonVal{std::move(plan)}, &error)) {
        throw std::runtime_error("Cannot persist restore plan: " + error);
    }
}

void rollback_restore(const fs::path& pending, const HotReloadConfig& cfg) {
    const auto doc = data::load_versioned_document(pending / "plan.json", "backup_restore", 1);
    if (!doc.ok() || !doc.payload.is_obj() || doc.payload.as_obj()->empty() ||
        !present(pending / "ready") || !present(pending / "old")) {
        throw std::runtime_error("Invalid pending restore, original files retained for recovery");
    }
    std::vector<RestoreItem> items;
    for (auto& item : restore_targets(cfg)) {
        const auto* record = doc.payload.find(item.key);
        if (!record) continue;
        const auto* path = record->find("path");
        const auto* had_old = record->find("had_old");
        if (item.live.empty() || !path || !path->is_str() || path->as_str() != item.relative_path ||
            !had_old || !had_old->is_bool()) {
            throw std::runtime_error("Restore target changed: " + item.key);
        }
        item.had_old = had_old->as_bool();
        items.push_back(std::move(item));
    }
    if (items.size() != doc.payload.as_obj()->size()) throw std::runtime_error("Unknown restore target");

    for (auto it = items.rbegin(); it != items.rend(); ++it) {
        const auto ready = pending / "ready" / it->key;
        const auto old = pending / "old" / it->key;
        const bool saved = present(old, it->directory);
        const bool staged = present(ready, it->directory);
        const bool live = present(it->live, it->directory);
        if (it->had_old && !saved) {
            if (live && staged) continue; // Untouched or already rolled back.
            throw std::runtime_error("Missing original restore target: " + it->key);
        }
        if (saved != it->had_old || live == staged) {
            throw std::runtime_error("Ambiguous restore state: " + it->key);
        }
        if (live) fs::rename(it->live, ready);
        if (saved) fs::rename(old, it->live);
    }
    fs::rename(pending, pending.parent_path() / "stage");
}

void publish_restore(const fs::path& work, const std::vector<RestoreItem>& items, const HotReloadConfig& cfg) {
    const auto pending = work / "pending";
    write_plan(work / "stage", items);
    fs::rename(work / "stage", pending);
    for (const auto& item : items) {
        if (item.had_old) fs::rename(item.live, pending / "old" / item.key);
        std::error_code dir_ec;
        if (item.live.has_parent_path()) fs::create_directories(item.live.parent_path(), dir_ec);
        fs::rename(pending / "ready" / item.key, item.live);
    }
    if (cfg.allow_install_journal_write && !cfg.allow_install_journal_write("restore_committed")) {
        throw std::runtime_error("Restore commit rejected");
    }
    fs::rename(pending, work / "committed");
}

struct ScopedWritePause {
    const std::function<void(bool)>& toggle;
    bool active = false;

    explicit ScopedWritePause(const std::function<void(bool)>& fn) : toggle(fn) {}
    void pause() {
        if (!active && toggle) {
            toggle(true);
            active = true;
        }
    }
    void resume() {
        if (active) {
            active = false;
            if (toggle) toggle(false);
        }
    }
    ~ScopedWritePause() { resume(); }
};

bool is_allowed_backup_archive_path(std::string_view rel_posix) noexcept {
    if (!SecureZipExtractor::is_safe_relative_entry_path(rel_posix)) return false;
    return rel_posix == "state/mods_state.dat" ||
           rel_posix == "config/settings.cfg" ||
           rel_posix.starts_with("mods/") ||
           rel_posix.starts_with("mod_data/") ||
           rel_posix.starts_with("profiles/");
}

bool is_lower_sha256_hex(std::string_view hex) noexcept {
    if (hex.size() != 64u) return false;
    for (char c : hex) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!ok) return false;
    }
    return true;
}

uint32_t backup_manifest_schema_version(const JsonVal& manifest) {
    const auto* schema = manifest.find("schema_version");
    if (!schema || !schema->is_num()) return 0u;
    const double raw = schema->as_num();
    if (!std::isfinite(raw) || raw < 1.0 || std::floor(raw) != raw) return 0u;
    return static_cast<uint32_t>(raw);
}

JsonVal read_backup_manifest(const fs::path& incoming) {
    std::string bytes;
    if (!data::read_file_bytes(incoming / "ARK_BACKUP_MANIFEST.json", bytes)) {
        throw std::runtime_error("Missing ARK_BACKUP_MANIFEST.json");
    }
    auto manifest = core::json::parse(bytes);
    const auto* format = manifest ? manifest->find("format") : nullptr;
    const auto* mods = manifest ? manifest->find("mods") : nullptr;
    const uint32_t version = manifest ? backup_manifest_schema_version(*manifest) : 0u;
    if (!format || !format->is_str() || format->as_str() != "ark_full_backup" || !mods || !mods->is_arr() ||
        version == 0u) {
        throw std::runtime_error("Invalid or unsupported backup manifest");
    }
    if (version > 2u) {
        throw std::runtime_error("Unsupported future backup schema_version " + std::to_string(version) +
                                 " (supported: 1..2); original files retained");
    }
    return std::move(*manifest);
}

void verify_v2_manifest_files(const fs::path& incoming, const JsonVal& manifest) {
    const auto* files = manifest.find("files");
    if (!files || !files->is_arr()) {
        throw std::runtime_error("Backup v2 manifest missing 'files' inventory");
    }

    std::unordered_set<std::string> declared;
    declared.reserve(files->as_arr()->size());
    for (const auto& entry : *files->as_arr()) {
        if (!entry.is_obj()) throw std::runtime_error("Invalid entry in backup v2 'files' inventory");
        const auto* path_val = entry.find("path");
        const auto* size_val = entry.find("size");
        const auto* sha_val = entry.find("sha256");
        if (!path_val || !path_val->is_str() || !is_allowed_backup_archive_path(path_val->as_str())) {
            throw std::runtime_error("Invalid or disallowed file path in backup v2 manifest");
        }
        if (!size_val || !size_val->is_num() || !std::isfinite(size_val->as_num()) ||
            size_val->as_num() < 0.0 || std::floor(size_val->as_num()) != size_val->as_num()) {
            throw std::runtime_error("Invalid file size in backup v2 manifest: " + path_val->as_str());
        }
        if (!sha_val || !sha_val->is_str() || !is_lower_sha256_hex(sha_val->as_str())) {
            throw std::runtime_error("Invalid SHA-256 digest in backup v2 manifest: " + path_val->as_str());
        }
        if (!declared.insert(path_val->as_str()).second) {
            throw std::runtime_error("Duplicate file entry in backup v2 manifest: " + path_val->as_str());
        }

        const fs::path target = incoming / core::path_from_utf8(path_val->as_str());
        std::error_code ec;
        const auto st = fs::symlink_status(target, ec);
        if (ec || !fs::exists(st) || fs::is_symlink(st) || !fs::is_regular_file(st)) {
            throw std::runtime_error("Backup v2 file missing or invalid: " + path_val->as_str());
        }
        const uint64_t expected_size = static_cast<uint64_t>(size_val->as_num());
        const uint64_t actual_size = fs::file_size(target, ec);
        if (ec || actual_size != expected_size) {
            throw std::runtime_error("Backup v2 file size mismatch: " + path_val->as_str());
        }
        std::string hash_err;
        const auto actual_sha = core::crypto::sha256_file(core::path_to_generic_utf8(target), &hash_err);
        if (!actual_sha || *actual_sha != sha_val->as_str()) {
            throw std::runtime_error("Backup v2 SHA-256 digest mismatch: " + path_val->as_str());
        }
    }

    for (const auto& item : fs::recursive_directory_iterator(incoming)) {
        const auto st = fs::symlink_status(item.path());
        if (fs::is_symlink(st)) {
            throw std::runtime_error("Unexpected symlink in backup v2 payload");
        }
        if (!fs::is_regular_file(st)) continue;
        const std::string rel = core::path_to_generic_utf8(item.path().lexically_relative(incoming));
        if (rel == "ARK_BACKUP_MANIFEST.json") continue;
        if (!declared.contains(rel)) {
            throw std::runtime_error("Backup v2 contains undeclared file: " + rel);
        }
    }
}

// Keep local-only profiles and protected entries. A type conflict or an
// unreadable file must fail preparation, never silently drop the local copy.
void retain_local(const fs::path& source, const fs::path& target) {
    const auto status = fs::symlink_status(source);
    if (fs::is_regular_file(status)) {
        if (!present(target, false)) fs::copy_file(source, target);
    } else if (fs::is_directory(status)) {
        if (!present(target)) fs::create_directory(target);
        for (const auto& child : fs::directory_iterator(source)) {
            retain_local(child.path(), target / child.path().filename());
        }
    } else {
        throw std::runtime_error("Cannot preserve special file: " + core::path_to_generic_utf8(source));
    }
}

void prepare_mods(const RestoreItem& item, const fs::path& ready, const JsonVal& manifest,
                  RestoreBackupResult& result) {
    std::vector<fs::path> excluded;
    for (auto it = fs::recursive_directory_iterator(ready); it != fs::recursive_directory_iterator(); ++it) {
        const auto relative = core::path_to_generic_utf8(it->path().lexically_relative(ready));
        if (is_backup_excluded_mods_entry(relative) || (it->is_directory() && is_protected_package(it->path()))) {
            it.disable_recursion_pending();
            excluded.push_back(it->path());
        } else if (it->is_regular_file()) {
            ++result.restored_files;
        }
    }
    for (const auto& path : excluded) fs::remove_all(path);
    std::vector<std::string> expected;
    for (const auto& id : *manifest.find("mods")->as_arr()) {
        if (!id.is_str()) throw std::runtime_error("Invalid mod ID in backup manifest");
        expected.emplace_back(id.as_str());
    }
    std::sort(expected.begin(), expected.end());
    result.restored_mod_ids = backup_mod_ids(ready);
    if (expected != result.restored_mod_ids) throw std::runtime_error("Backup mod list does not match contents");
    result.restored_mods = static_cast<uint32_t>(expected.size());

    if (!item.had_old) return;
    for (auto it = fs::recursive_directory_iterator(item.live); it != fs::recursive_directory_iterator(); ++it) {
        const auto rel = it->path().lexically_relative(item.live);
        if (!core::path_to_utf8(*rel.begin()).starts_with('.') &&
            !(it->is_directory() && is_protected_package(it->path()))) continue;
        it.disable_recursion_pending();
        if (fs::exists(ready / rel)) throw std::runtime_error("Backup conflicts with a protected mod");
        fs::create_directories((ready / rel).parent_path());
        retain_local(it->path(), ready / rel);
    }
}

bool private_storage(std::string_view relative) {
    auto name = std::string(relative.substr(0, relative.find('/')));
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    // Dotted sibling IDs (e.g. ark.updater.notes) are independent user buckets.
    if (name.ends_with(".legacy.bak")) return true;
    for (const std::string_view owner : {"ark.diagnostics", "ark.updater"}) {
        if (!name.starts_with(owner)) continue;
        const auto suffix = std::string_view(name).substr(owner.size());
        if (suffix.empty() || suffix == ".dat" || suffix.starts_with(".dat.")) return true;
    }
    return false;
}

void prepare_storage(const RestoreItem& item, const fs::path& ready) {
    const auto check = [](const fs::directory_entry& file) {
        if (!file.is_regular_file() || file.path().extension() != ".dat") return;
        const auto id = core::path_to_utf8(file.path().stem());
        const auto doc = data::load_versioned_document(file.path(), "mod_storage." + id, 1);
        if (doc.status == data::DocumentLoadStatus::UnsupportedSchema)
            throw std::runtime_error("Unsupported storage version: " + id);
    };
    for (const auto& file : fs::directory_iterator(ready)) {
        if (private_storage(core::path_to_utf8(file.path().filename()))) fs::remove_all(file.path());
        else check(file);
    }
    if (!item.had_old) return;
    for (const auto& file : fs::directory_iterator(item.live)) {
        const auto name = file.path().filename();
        if (!private_storage(core::path_to_utf8(name))) check(file);
        // Historical snapshots can omit entire user buckets or files.
        retain_local(file.path(), ready / name);
    }
}

// Updater trust settings and the diagnostics endpoint/token are device-local.
// Neither copy may cross the device boundary, including in legacy settings files.
JsonVal portable_settings(const JsonVal& incoming, const JsonVal* local) {
    JsonObject settings;
    for (const auto& [name, value] : *incoming.as_obj()) {
        if (data::device_private_setting(name)) continue;
        if (!value.is_obj()) {
            if (name.starts_with("mod_") || name == "options" || name == "floats" || name == "texts")
                throw std::runtime_error("Invalid settings domain");
            settings.emplace_back(name, value);
            continue;
        }
        JsonObject filtered;
        for (const auto& pair : *value.as_obj())
            if (!data::device_private_setting(pair.first)) filtered.push_back(pair);
        settings.emplace_back(name, JsonVal{std::move(filtered)});
    }
    if (local && local->is_obj()) {
        for (const auto& [name, value] : *local->as_obj()) {
            if (!value.is_obj()) continue;
            auto target = std::ranges::find_if(settings, [&](const auto& p) { return p.first == name; });
            for (const auto& pair : *value.as_obj()) {
                if (!data::device_private_setting(pair.first)) continue;
                if (target == settings.end()) {
                    settings.emplace_back(name, JsonVal{JsonObject{}});
                    target = std::prev(settings.end());
                }
                if (!target->second.is_obj()) throw std::runtime_error("Conflicting settings domain");
                std::get<JsonObject>(target->second.v).push_back(pair);
            }
        }
    }
    return JsonVal{std::move(settings)};
}

JsonVal portable_state(const data::DocumentLoadResult& doc, bool local_opt_in) {
    // Import preferences only. Consent, provenance and transaction IDs belong to this installation.
    JsonObject enabled;
    if (doc.status == data::DocumentLoadStatus::LegacyFormat) {
        std::istringstream lines(doc.legacy_bytes);
        for (std::string line; std::getline(lines, line);) {
            if (line.ends_with('\r')) line.pop_back();
            auto eq = line.find('=');
            if (!eq || eq == std::string::npos || line.starts_with('#') || line.starts_with("consent:")) continue;
            const auto value = line.substr(eq + 1);
            enabled.emplace_back(line.substr(0, eq), JsonVal{value == "1" || value == "true"});
        }
    } else if (const auto* toggles = doc.payload.find("enabled"); toggles && toggles->is_obj()) {
        for (const auto& [id, value] : *toggles->as_obj()) {
            if (value.is_bool() || value.is_num()) enabled.emplace_back(id, value);
        }
    }
    JsonObject prefs;
    prefs.emplace_back("enabled", JsonVal{std::move(enabled)});
    prefs.emplace_back("allow_unbundled_native_extensions", JsonVal{local_opt_in});
    return JsonVal{std::move(prefs)};
}

void prepare_document(const RestoreItem& item, const fs::path& ready, bool local_opt_in) {
    const bool state = item.key == "state";
    const auto ns = state ? "mods_state" : "settings";
    std::string error;
    const auto live_doc = data::load_versioned_document(item.live, ns, 1);
    if (live_doc.status != data::DocumentLoadStatus::Corrupted) {
        if (!data::prepare_document_update(item.live, ns, 1, &error))
            throw std::runtime_error("Cannot replace " + item.entry + ": " + error);
    }
    auto doc = data::load_versioned_document(ready, ns, 1);
    if (doc.status != data::DocumentLoadStatus::LegacyFormat && (!doc.ok() || !doc.payload.is_obj()))
        throw std::runtime_error("Invalid backup document " + item.entry + ": " + doc.error);
    JsonVal content;
    if (state) {
        content = portable_state(doc, local_opt_in);
    } else {
        auto local = data::load_versioned_document(item.live, ns, 1);
        if (local.status == data::DocumentLoadStatus::LegacyFormat)
            local.payload = data::decode_legacy_settings(local.legacy_bytes).payload;
        if (doc.status == data::DocumentLoadStatus::LegacyFormat) {
            auto legacy = data::decode_legacy_settings(doc.legacy_bytes);
            const auto policy = portable_settings(JsonVal{JsonObject{}}, &local.payload);
            if (policy.as_obj()->empty()) {
                if (legacy.has_private && !data::atomic_write_file(ready, legacy.portable_bytes, &error))
                    throw std::runtime_error("Cannot filter legacy settings: " + error);
                return;
            }
            if (legacy.unknown) throw std::runtime_error("Cannot merge unknown settings with local policy");
            doc.payload = std::move(legacy.payload);
        }
        content = portable_settings(doc.payload, &local.payload);
    }
    if (!data::save_versioned_document(ready, ns, 1, content, &error))
        throw std::runtime_error("Cannot stage local policy: " + error);
}


std::vector<RestoreItem> prepare_restore(const fs::path& stage, const HotReloadConfig& cfg,
                                         RestoreBackupResult& result) {
    const auto incoming = stage / "incoming";
    const auto manifest = read_backup_manifest(incoming);
    if (backup_manifest_schema_version(manifest) == 2u) {
        verify_v2_manifest_files(incoming, manifest);
    }
    fs::create_directory(stage / "old");
    fs::create_directory(stage / "ready");
    std::vector<RestoreItem> plan;
    for (auto& item : restore_targets(cfg)) {
        const auto source = incoming / item.entry;
        const bool supplied = present(source, item.directory);
        if (!item.flag.empty()) {
            const auto* flag = manifest.find(item.flag);
            if (!flag || !flag->is_bool() || flag->as_bool() != supplied) {
                throw std::runtime_error("Backup manifest mismatch: " + item.entry);
            }
            if (!supplied && (item.key != "state" || item.live.empty() || !present(item.live, false))) continue;
        }
        if (item.live.empty()) {
            if (supplied) throw std::runtime_error("Unconfigured restore destination: " + item.key);
            continue;
        }
        item.had_old = present(item.live, item.directory);
        const auto ready = stage / "ready" / item.key;
        if (supplied) fs::rename(source, ready);
        else if (item.key == "state") fs::copy_file(item.live, ready);
        else fs::create_directory(ready); // A valid empty mods list replaces all user mods.
        if (item.key == "mods") {
            prepare_mods(item, ready, manifest, result);
        } else if (item.directory) {
            for (const auto& file : fs::recursive_directory_iterator(ready)) {
                if (file.is_regular_file()) ++result.restored_files;
            }
            if (item.key == "mod_data") prepare_storage(item, ready);
            if (item.key == "profiles" && item.had_old) retain_local(item.live, ready);
        } else {
            ++result.restored_files;
        }
        plan.push_back(std::move(item));
    }
    if (plan.empty()) throw std::runtime_error("No restore destinations");
    return plan;
}

bool clear_restored_attestations(const HotReloadConfig& cfg, const std::vector<std::string>& ids) {
    const auto root = core::path_from_utf8(cfg.private_files_dir.empty() ? cfg.base_files_dir : cfg.private_files_dir);
    if (root.empty()) return true;
    for (const auto& id : ids) {
        data::PrivateNativeDclStore::clear_attestation(root, id);
        if (data::PrivateNativeDclStore::has_attestation(root, id)) return false;
    }
    return true;
}

} // namespace

BackupArchiveResult HotReloadManager::export_full_backup(std::string_view dest_zip_path,
                                                         uint32_t schema_version) const {
    BackupArchiveResult out;
    LifecycleGate gate(*this, LifecycleOp::Export, &out.error);
    if (!gate) return out;
    if (schema_version != 1u && schema_version != 2u) {
        out.error = "Unsupported backup schema version: " + std::to_string(schema_version);
        return out;
    }
    if (restore_recovery_pending_) {
        out.error = "Backup recovery pending";
        return out;
    }
    const std::string base_dir_str = effective_base_files_dir();
    if (base_dir_str.empty() && b_.mods_root_dir.empty()) {
        out.error = "Base directory is not configured";
        return out;
    }

    // Pause writes FIRST (draining in-flight file I/O) before flushing frozen in-memory state.
    ScopedWritePause write_pause(b_.set_backup_writes_paused);
    write_pause.pause();

    if (b_.on_backup_prepare && !b_.on_backup_prepare()) {
        out.error = "Failed to flush pending settings or storage before backup export";
        return out;
    }

    const fs::path base_dir = core::path_from_utf8(base_dir_str);
    fs::path out_zip = dest_zip_path.empty()
                           ? (base_dir / "backups" / ("ark_backup_" + format_utc_stamp_compact() + ".zip"))
                           : core::path_from_utf8(dest_zip_path);

    std::vector<ZipWriteEntry> entries;
    std::vector<std::string> included_mods;
    uint32_t total_excluded_entries = 0u;
    uint32_t total_empty_dirs = 0u;

    auto collect_dir = [&](const fs::path& dir, std::string_view prefix,
                           const std::function<bool(std::string_view)>& filter,
                           bool& out_has_files) -> bool {
        const auto collected = SecureZipWriter::collect_directory_entries_checked(dir, prefix, entries, filter);
        if (!collected.ok) {
            out.error = collected.errors.empty()
                            ? ("Failed to collect backup directory: " + std::string(prefix))
                            : collected.errors.front();
            return false;
        }
        total_excluded_entries += collected.excluded_entries;
        total_empty_dirs += collected.empty_directories;
        out_has_files = collected.collected_files > 0u;
        return true;
    };

    ScopedDirCleanup documents;
    auto collect_single_file = [&](const fs::path& src, std::string_view arc_path,
                                   bool& out_present) -> bool {
        std::error_code ec;
        const auto st = fs::symlink_status(src, ec);
        if (st.type() == fs::file_type::not_found) {
            out_present = false;
            return true;
        }
        if (ec) {
            out.error = "Failed to inspect backup source '" + std::string(arc_path) + "': " + ec.message();
            return false;
        }
        if (fs::is_symlink(st) || !fs::is_regular_file(st)) {
            out.error = "Unexpected file type for backup source: " + std::string(arc_path);
            return false;
        }
        ZipWriteEntry e;
        e.archive_path = std::string(arc_path);
        const bool state = arc_path == "state/mods_state.dat";
        const auto ns = state ? "mods_state" : "settings";
        const auto doc = data::load_versioned_document(src, ns, 1);
        if (doc.status != data::DocumentLoadStatus::LegacyFormat && (!doc.ok() || !doc.payload.is_obj())) {
            out.error = "Cannot export unsupported or invalid " + e.archive_path;
            return false;
        }
        if (documents.dir.empty()) {
            const auto stage = src.parent_path() / (".ark_export_" + std::to_string(next_archive_stage_seq()));
            if (!fs::create_directory(stage, ec)) {
                out.error = "Cannot stage portable settings: " + ec.message();
                return false;
            }
            documents.dir = stage;
        }
        e.source_file = documents.dir / ns;
        if (!state && doc.status == data::DocumentLoadStatus::LegacyFormat) {
            const auto legacy = data::decode_legacy_settings(doc.legacy_bytes);
            if (!data::atomic_write_file(e.source_file, legacy.portable_bytes, &out.error)) return false;
        } else {
            const auto content = state ? portable_state(doc, false) : portable_settings(doc.payload, nullptr);
            if (!data::save_versioned_document(e.source_file, ns, 1, content, &out.error)) return false;
        }
        entries.push_back(std::move(e));
        out_present = true;
        return true;
    };

    if (!b_.mods_root_dir.empty()) {
        const fs::path mods_root = core::path_from_utf8(b_.mods_root_dir);
        bool has_mods = false;
        if (!collect_dir(mods_root, "mods",
                         [](std::string_view rel_posix) { return !is_backup_excluded_mods_entry(rel_posix); },
                         has_mods)) {
            return out;
        }
        (void)has_mods;
        std::error_code ec;
        if (fs::is_directory(mods_root, ec)) {
            included_mods = backup_mod_ids(mods_root);
        }
    }

    bool has_mods_state = false;
    if (!b_.state_file_path.empty()) {
        if (!collect_single_file(core::path_from_utf8(b_.state_file_path), "state/mods_state.dat", has_mods_state)) {
            return out;
        }
    }

    bool has_settings = false;
    if (!base_dir.empty()) {
        if (!collect_single_file(base_dir / "settings.cfg", "config/settings.cfg", has_settings)) {
            return out;
        }
    }

    bool has_mod_data = false;
    if (!base_dir.empty()) {
        if (!collect_dir(base_dir / "mod_data", "mod_data",
                         [](std::string_view path) { return !private_storage(path); }, has_mod_data)) {
            return out;
        }
    }

    bool has_profiles = false;
    const fs::path profiles_dir = !b_.profiles_dir.empty()
                                      ? core::path_from_utf8(b_.profiles_dir)
                                      : (!base_dir.empty() ? (base_dir / "profiles") : fs::path{});
    if (!profiles_dir.empty()) {
        if (!collect_dir(profiles_dir, "profiles", {}, has_profiles)) {
            return out;
        }
    }

    std::sort(entries.begin(), entries.end(),
              [](const ZipWriteEntry& a, const ZipWriteEntry& b) { return a.archive_path < b.archive_path; });

    core::json::JsonArray mods_arr;
    for (const auto& id : included_mods) {
        mods_arr.emplace_back(core::json::JsonVal{id});
    }
    core::json::JsonObject manifest;
    manifest.emplace_back("format", core::json::JsonVal{std::string("ark_full_backup")});
    manifest.emplace_back("schema_version", core::json::JsonVal{static_cast<double>(schema_version)});
    manifest.emplace_back("created_at_utc", core::json::JsonVal{format_utc_iso8601()});
    manifest.emplace_back("loader_api", core::json::JsonVal{b_.loader_api_version.to_string()});
    manifest.emplace_back("mods", core::json::JsonVal{std::move(mods_arr)});
    manifest.emplace_back("has_mods_state", core::json::JsonVal{has_mods_state});
    manifest.emplace_back("has_settings", core::json::JsonVal{has_settings});
    manifest.emplace_back("has_mod_data", core::json::JsonVal{has_mod_data});
    manifest.emplace_back("has_profiles", core::json::JsonVal{has_profiles});

    if (schema_version == 2u) {
        core::json::JsonArray files_arr;
        files_arr.reserve(entries.size());
        for (const auto& entry : entries) {
            std::error_code ec;
            const uint64_t fsz = fs::file_size(entry.source_file, ec);
            if (ec) {
                out.error = "Failed to stat backup file '" + entry.archive_path + "': " + ec.message();
                return out;
            }
            std::string hash_err;
            const auto digest = core::crypto::sha256_file(core::path_to_generic_utf8(entry.source_file), &hash_err);
            if (!digest) {
                out.error = "Failed to hash backup file '" + entry.archive_path + "': " + hash_err;
                return out;
            }
            core::json::JsonObject rec;
            rec.emplace_back("path", core::json::JsonVal{entry.archive_path});
            rec.emplace_back("size", core::json::JsonVal{static_cast<double>(fsz)});
            rec.emplace_back("sha256", core::json::JsonVal{*digest});
            files_arr.emplace_back(core::json::JsonVal{std::move(rec)});
        }
        manifest.emplace_back("files", core::json::JsonVal{std::move(files_arr)});
        manifest.emplace_back("excluded_entries", core::json::JsonVal{static_cast<double>(total_excluded_entries)});
        manifest.emplace_back("empty_directories", core::json::JsonVal{static_cast<double>(total_empty_dirs)});
    }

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
                       "Exported full backup v" + std::to_string(schema_version) + " (" +
                           std::to_string(out.file_count) + " files, " +
                           std::to_string(out.included_mods.size()) + " mods) to " + out.archive_path);
    }
    return out;
}

bool HotReloadManager::recover_interrupted_restore(const HotReloadConfig& cfg, std::string& error) {
    error.clear();
    if (cfg.base_files_dir.empty()) return true;
    try {
        const auto work = core::path_from_utf8(cfg.base_files_dir) / ".ark_restore";
        if (!present(work)) return true;
        const bool pending = present(work / "pending");
        const bool committed = present(work / "committed");
        const bool stage = present(work / "stage");
        if (!pending && !committed && !stage) return true;
        if (!is_restore_workspace(work) || (pending && committed) || (stage && (pending || committed))) {
            throw std::runtime_error("Unrecognized or conflicting backup transactions, files retained");
        }
        if (pending) rollback_restore(work / "pending", cfg);
        if (committed) {
            if (!cfg.mods_root_dir.empty()) {
                if (!clear_restored_attestations(cfg, backup_mod_ids(core::path_from_utf8(cfg.mods_root_dir))))
                    throw std::runtime_error("Cannot retire stale native attestations");
            }
            fs::rename(work / "committed", work / "stage");
        }
        // A stale scratch file must not prevent boot once live files are consistent.
        std::error_code ec;
        fs::remove_all(work / "stage", ec);
        return true;
    } catch (const std::exception& ex) {
        error = std::string("Backup recovery failed: ") + ex.what();
        return false;
    }
}

RestoreBackupResult HotReloadManager::restore_full_backup(std::string_view src_zip_path) {
    RestoreBackupResult result;
    LifecycleGate gate(*this, LifecycleOp::Restore, &result.error);
    if (!gate) return result;
    if (b_.base_files_dir.empty() || b_.mods_root_dir.empty() || src_zip_path.empty()) {
        result.error = "Missing backup path or restore directory";
        return result;
    }
    if (!recover_interrupted_installs_gated()) {
        result.error = "Unresolved file transaction, restart before restoring a backup";
        return result;
    }
    fs::path work;
    ScopedWritePause write_pause(b_.set_backup_writes_paused);
    try {
        const auto base = core::path_from_utf8(b_.base_files_dir);
        fs::create_directories(base);
        work = fs::canonical(base) / ".ark_restore";
        if (!present(work)) fs::create_directory(work);
        if (present(work / "stage") || present(work / "pending") || present(work / "committed")) {
            result.error = "Previous restore has not been cleaned up, restart before retrying";
            return result;
        }
        if (fs::is_empty(work)) {
            if (!data::atomic_write_file(work / "owner", "ark_full_backup_v1", &result.error)) return result;
        } else if (!is_restore_workspace(work)) {
            result.error = "Backup workspace is already in use";
            return result;
        }
        const auto stage = work / "stage";
        if (!fs::create_directory(stage)) {
            result.error = "Restore staging directory is busy";
            return result;
        }
        const auto zip = SecureZipExtractor::extract(std::string(src_zip_path), core::path_to_generic_utf8(stage / "incoming"));
        if (!zip.ok) throw std::runtime_error("Cannot extract backup: " + zip.error);

        if (b_.on_backup_prepare && !b_.on_backup_prepare()) throw std::runtime_error("Cannot flush user data");
        write_pause.pause();
        const auto plan = prepare_restore(stage, b_, result);
        bool allow_native_dcl = false;
        std::vector<std::string> mounted_snapshot;
        {
            std::lock_guard lock(mutex_);
            if (!active_native_mods_.empty()) throw std::runtime_error("Disable active native mods and restart first");
            allow_native_dcl = allow_unbundled_native_extensions_;
            mounted_snapshot = mounted_user_mod_ids_;
        }
        for (const auto& item : plan) {
            if (!item.directory) prepare_document(item, stage / "ready" / item.key, allow_native_dcl);
        }
        if (stopping_ || !can_replace_files(mounted_snapshot))
            throw std::runtime_error("Active files in use. Retry when callbacks drain");
        publish_restore(work, plan, b_);
    } catch (const std::exception& ex) {
        result = {};
        result.error = ex.what();
        std::string recovery_error;
        if (!recover_interrupted_restore(b_, recovery_error)) {
            restore_recovery_pending_ = true;
            result.error += "; " + recovery_error;
        }
        write_pause.resume();
        return result;
    }

    // The directory rename above is the commit point. No live VM, VFS mount
    // or settings cache has been touched yet. Reload disk caches while writes
    // remain paused, then resume writes before running user scripts — never
    // holding mutex_ across user callbacks while LifecycleGate keeps the
    // restore serialized until reload completes.
    {
        std::lock_guard lock(mutex_);
        load_toggle_overrides_locked();
        state_write_errors_.clear();
        recovery_notes_.clear();
    }
    result.files_committed = true;
    if (!clear_restored_attestations(b_, result.restored_mod_ids)) {
        restore_recovery_pending_ = result.requires_restart = true;
        result.error = "Files restored, stale native attestations remain. Restart required";
        write_pause.resume();
        return result;
    }
    if (b_.on_backup_restored) b_.on_backup_restored();
    write_pause.resume();
    auto change = prepare_change({}, scan_users(), false, false, true);
    const auto applied = apply_change(change);
    result.requires_restart = applied.requires_restart || applied.unconfirmed;
    result.activation_error = applied.error;
    result.ok = true;
    if (applied.unconfirmed) {
        restore_recovery_pending_ = true;
        return result;
    }
    std::error_code ec;
    fs::rename(work / "committed", work / "stage", ec);
    if (!ec) fs::remove_all(work / "stage", ec);
    if (ec && b_.logger) b_.logger->log(ARK_LOG_WARN, "HotReload", "Restore cleanup deferred: " + ec.message());
    return result;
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
    const auto mod_index = [&](const std::string& id) {
        return anonymous_ids.try_emplace(id, anonymous_ids.size() + 1).first->second;
    };
    JsonArray mods;
    {
        std::lock_guard lock(mutex_);
        for (const auto& m : mods_) {
            const size_t index = mod_index(m.id);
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
    const CapabilityGraph empty;
    const auto& graph = snapshot ? *snapshot : empty;
    // A mod controls its own tags and error text. Preserve the relationship to
    // the bundle's mod_index without exposing names, file paths or script errors.
    std::unordered_map<std::string, std::string> private_providers;
    JsonArray modules;
    for (const auto& module : graph.modules) {
        auto id = module.module_id;
        if (module.user_mod) {
            id = "mod#" + std::to_string(mod_index(module.module_id));
            private_providers.emplace(module.module_id, id);
        }
        modules.emplace_back(JsonVal{JsonObject{
            {"module", JsonVal{id}},
            {"state", JsonVal{std::string(module_activation_state_name(module.state))}},
            {"stage", JsonVal{std::string(module_stage_name(module.stage))}},
            {"reason", JsonVal{module.user_mod ? std::string{} : module.reason}},
            {"required", JsonVal{static_cast<double>(module.required_bindings_total)}},
            {"satisfied", JsonVal{static_cast<double>(module.required_bindings_satisfied)}},
        }});
    }
    JsonArray capabilities;
    size_t private_capability_index = 0;
    for (const auto& c : graph.capability_statuses) {
        const auto owner = private_providers.find(c.owner_module_id);
        const bool redact = owner != private_providers.end();
        const auto name = redact ? "capability#" + std::to_string(++private_capability_index) : c.capability;
        capabilities.emplace_back(JsonVal{JsonObject{{"capability", JsonVal{name}},
            {"module", JsonVal{redact ? owner->second : c.owner_module_id}}, {"active", JsonVal{c.active}},
            {"supported", JsonVal{c.supported}}, {"ready", JsonVal{c.active}},
            {"reason", JsonVal{redact ? std::string{} : c.reason}},
            {"binding_coverage", JsonVal{c.coverage_ratio()}}}});
    }
    add("capability_graph.json", {{"version", JsonVal{static_cast<double>(graph.version)}},
        {"scene_generation", JsonVal{static_cast<double>(graph.scene_generation)}},
        {"scene_active", JsonVal{graph.scene_active}}, {"enforced", JsonVal{graph.binding_enforcement_active}},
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
        const size_t index = mod_index(m.mod_id);
        top.emplace_back(JsonVal{JsonObject{{"mod_index", JsonVal{static_cast<double>(index)}},
            {"callback_count", JsonVal{static_cast<double>(m.callback_count)}},
            {"max_call_time_us", JsonVal{static_cast<double>(m.max_call_time_us)}},
            {"total_time_us", JsonVal{static_cast<double>(m.total_time_us)}}}});
    }
    add("mod_callback_metrics.json", {{"top", JsonVal{std::move(top)}}});

    if (b_.host_diagnostics) {
        const std::string host_diag_json = b_.host_diagnostics(true);
        if (!host_diag_json.empty()) {
            entries.push_back(ZipWriteEntry{
                .archive_path = "host_diagnostics.json",
                .source_file = {},
                .inline_bytes = host_diag_json,
                .is_inline = true,
            });
        }
    }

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
