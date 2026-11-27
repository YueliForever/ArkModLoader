#include "storage_service/mod_storage_service.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

#include "data/atomic_document_store.hpp"

namespace ark::runtime {

namespace {

std::string unescape_value(std::string_view enc) {
    std::string out;
    out.reserve(enc.size());
    for (size_t i = 0; i < enc.size(); ++i) {
        if (enc[i] == '\\' && i + 1 < enc.size()) {
            char next = enc[++i];
            if (next == 'n') out.push_back('\n');
            else if (next == 'r') out.push_back('\r');
            else out.push_back(next);
        } else {
            out.push_back(enc[i]);
        }
    }
    return out;
}

} // namespace

ModStorageService::ModStorageService(std::string storage_root, core::ILogger* logger)
    : root_(std::move(storage_root)), logger_(logger) {}

bool ModStorageService::is_valid_mod_id(std::string_view mod_id) noexcept {
    if (mod_id.empty() || mod_id.size() > 96) return false;
    if (mod_id == "." || mod_id == ".." || mod_id.find("..") != std::string_view::npos) {
        return false;
    }
    for (unsigned char c : mod_id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

bool ModStorageService::is_valid_key(std::string_view key) noexcept {
    if (key.empty() || key.size() > 128) return false;
    for (unsigned char c : key) {
        if (c < 0x21 || c > 0x7E || c == '=' || c == '\\') return false;
    }
    return true;
}

bool is_valid_storage_mod_id(std::string_view mod_id) noexcept {
    return ModStorageService::is_valid_mod_id(mod_id);
}

bool is_valid_storage_key(std::string_view key) noexcept {
    return ModStorageService::is_valid_key(key);
}

std::string ModStorageService::file_path_for(std::string_view mod_id) const {
    if (!is_valid_mod_id(mod_id) || root_.empty()) return {};
    std::string p = root_;
    if (!p.empty() && p.back() != '/' && p.back() != '\\') {
        p.push_back('/');
    }
    p.append(mod_id);
    p.append(".dat");
    return p;
}

void ModStorageService::ensure_loaded_locked(const std::string& mod_id, ModBucket& bucket) const {
    if (bucket.loaded) return;
    bucket.loaded = true;

    const std::string path = file_path_for(mod_id);
    if (path.empty()) return;

    const std::string ns = "mod_storage." + mod_id;
    const auto doc = data::load_versioned_document(
        std::filesystem::path(path), ns, /*current_schema_version=*/1);
    if (doc.ok() && doc.payload.is_obj()) {
        for (const auto& [k, v] : *doc.payload.as_obj()) {
            if (is_valid_key(k) && v.is_str()) {
                bucket.entries[k] = v.as_str();
            }
        }
        return;
    }
    if (doc.status != data::DocumentLoadStatus::LegacyFormat) return;

    // Seamless fallback for pre- legacy `key=value` files
    std::ifstream ifs(path);
    if (!ifs.is_open()) return;

    std::string line;
    while (std::getline(ifs, line)) {
        if (line.empty() || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        std::string key = line.substr(0, eq);
        if (!is_valid_key(key)) continue;
        bucket.entries[std::move(key)] = unescape_value(std::string_view(line).substr(eq + 1));
    }
}

bool ModStorageService::flush_bucket_locked(const std::string& mod_id, ModBucket& bucket) const {
    const std::string path = file_path_for(mod_id);
    if (path.empty()) return false;

    std::vector<std::pair<std::string, std::string>> sorted(bucket.entries.begin(), bucket.entries.end());
    std::sort(sorted.begin(), sorted.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    core::json::JsonObject obj;
    obj.reserve(sorted.size());
    for (const auto& [k, v] : sorted) {
        obj.emplace_back(k, core::json::JsonVal{v});
    }

    std::string err;
    const std::string ns = "mod_storage." + mod_id;
    if (!data::save_versioned_document(
            std::filesystem::path(path), ns, /*schema_version=*/1,
            core::json::JsonVal{std::move(obj)}, &err)) {
        if (logger_) {
            logger_->log(ARK_LOG_ERROR, "ModStorage",
                         "Failed to persist storage document (" + mod_id + "): " + err);
        }
        return false;
    }
    bucket.dirty = false;
    return true;
}

bool ModStorageService::set_string(std::string_view mod_id, std::string_view key, std::string_view value) {
    if (!is_valid_mod_id(mod_id) || !is_valid_key(key)) return false;
    std::lock_guard lock(mutex_);
    std::string id(mod_id);
    auto& bucket = buckets_[id];
    ensure_loaded_locked(id, bucket);
    bucket.entries[std::string(key)] = std::string(value);
    bucket.dirty = true;
    return true;
}

std::optional<std::string> ModStorageService::get_string(std::string_view mod_id,
                                                         std::string_view key) const {
    if (!is_valid_mod_id(mod_id) || !is_valid_key(key)) return std::nullopt;
    std::lock_guard lock(mutex_);
    std::string id(mod_id);
    auto& bucket = buckets_[id];
    ensure_loaded_locked(id, bucket);
    auto it = bucket.entries.find(std::string(key));
    if (it == bucket.entries.end()) return std::nullopt;
    return it->second;
}

bool ModStorageService::set_number(std::string_view mod_id, std::string_view key, double value) {
    std::ostringstream oss;
    oss << std::setprecision(15) << value;
    return set_string(mod_id, key, oss.str());
}

std::optional<double> ModStorageService::get_number(std::string_view mod_id,
                                                    std::string_view key) const {
    auto s = get_string(mod_id, key);
    if (!s || s->empty()) return std::nullopt;
    try {
        size_t idx = 0;
        double val = std::stod(*s, &idx);
        if (idx != s->size()) return std::nullopt;
        return val;
    } catch (...) {
        return std::nullopt;
    }
}

bool ModStorageService::set_bool(std::string_view mod_id, std::string_view key, bool value) {
    return set_string(mod_id, key, value ? "true" : "false");
}

std::optional<bool> ModStorageService::get_bool(std::string_view mod_id,
                                                std::string_view key) const {
    auto s = get_string(mod_id, key);
    if (!s) return std::nullopt;
    if (*s == "true" || *s == "1") return true;
    if (*s == "false" || *s == "0") return false;
    return std::nullopt;
}

bool ModStorageService::remove_key(std::string_view mod_id, std::string_view key) {
    if (!is_valid_mod_id(mod_id) || !is_valid_key(key)) return false;
    std::lock_guard lock(mutex_);
    std::string id(mod_id);
    auto& bucket = buckets_[id];
    ensure_loaded_locked(id, bucket);
    if (bucket.entries.erase(std::string(key)) > 0) {
        bucket.dirty = true;
        return true;
    }
    return false;
}

bool ModStorageService::clear_mod(std::string_view mod_id) {
    if (!is_valid_mod_id(mod_id)) return false;
    std::lock_guard lock(mutex_);
    std::string id(mod_id);
    auto& bucket = buckets_[id];
    bucket.loaded = true;
    bucket.entries.clear();
    bucket.dirty = true;
    return flush_bucket_locked(id, bucket);
}

std::unordered_map<std::string, std::string> ModStorageService::list_entries(std::string_view mod_id) const {
    if (!is_valid_mod_id(mod_id)) return {};
    std::lock_guard lock(mutex_);
    std::string id(mod_id);
    auto& bucket = buckets_[id];
    ensure_loaded_locked(id, bucket);
    return bucket.entries;
}

bool ModStorageService::save_mod(std::string_view mod_id) {
    if (!is_valid_mod_id(mod_id)) return false;
    std::lock_guard lock(mutex_);
    std::string id(mod_id);
    auto it = buckets_.find(id);
    if (it == buckets_.end()) return true;
    return flush_bucket_locked(id, it->second);
}

bool ModStorageService::load_mod(std::string_view mod_id) {
    if (!is_valid_mod_id(mod_id)) return false;
    std::lock_guard lock(mutex_);
    std::string id(mod_id);
    auto& bucket = buckets_[id];
    bucket.loaded = false;
    bucket.entries.clear();
    ensure_loaded_locked(id, bucket);
    return true;
}

bool ModStorageService::save_all() {
    std::lock_guard lock(mutex_);
    bool ok = true;
    for (auto& [id, bucket] : buckets_) {
        if (bucket.dirty) {
            if (!flush_bucket_locked(id, bucket)) {
                ok = false;
            }
        }
    }
    return ok;
}

namespace {

namespace fs = std::filesystem;

bool is_safe_rel_path(std::string_view rel_path, bool allow_empty) noexcept {
    if (rel_path.empty()) return allow_empty;
    if (rel_path.size() > 512) return false;
    if (rel_path.front() == '/' || rel_path.front() == '\\') return false;
    if (rel_path.find('\0') != std::string_view::npos ||
        rel_path.find('\\') != std::string_view::npos ||
        rel_path.find(':') != std::string_view::npos) {
        return false;
    }
    int depth = 0;
    size_t pos = 0;
    while (pos <= rel_path.size()) {
        size_t slash = rel_path.find('/', pos);
        if (slash == std::string_view::npos) slash = rel_path.size();
        const std::string_view seg = rel_path.substr(pos, slash - pos);
        if (seg.empty() || seg == "." || seg == ".." || seg.size() > 180) return false;
        if (++depth > 10) return false;
        if (slash == rel_path.size()) break;
        pos = slash + 1;
    }
    return true;
}

bool is_blocked_exec_name(std::string_view rel_path) noexcept {
    const size_t slash = rel_path.rfind('/');
    const std::string_view base = (slash == std::string_view::npos) ? rel_path : rel_path.substr(slash + 1);
    std::string lower(base);
    for (char& c : lower) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    static constexpr std::string_view kBlocked[] = {
        ".so", ".dex", ".apk", ".jar", ".elf", ".sh", ".exe", ".dll", ".oat"
    };
    for (auto ext : kBlocked) {
        if (lower.size() >= ext.size() && lower.ends_with(ext)) return true;
    }
    return false;
}

bool has_blocked_magic(std::string_view data) noexcept {
    if (data.size() >= 4 && static_cast<unsigned char>(data[0]) == 0x7Fu &&
        data[1] == 'E' && data[2] == 'L' && data[3] == 'F') {
        return true;
    }
    if (data.size() >= 4 && data[0] == 'd' && data[1] == 'e' && data[2] == 'x' && data[3] == '\n') {
        return true;
    }
    return false;
}

bool is_inside_root(const fs::path& candidate, const fs::path& canon_root) {
    std::error_code ec;
    const fs::path norm = fs::weakly_canonical(candidate, ec);
    if (ec || norm.empty() || canon_root.empty()) return false;
    return std::mismatch(canon_root.begin(), canon_root.end(), norm.begin(), norm.end()).first == canon_root.end();
}

} // namespace

std::string ModStorageService::mod_files_root(std::string_view mod_id) const {
    if (!is_valid_mod_id(mod_id) || root_.empty()) return {};
    const fs::path p = fs::path(root_) / std::string(mod_id) / "files";
    return p.generic_string();
}

std::optional<ModStorageDirStats> ModStorageService::dir_stats(std::string_view mod_id,
                                                               std::string_view rel_dir) const {
    if (!is_valid_mod_id(mod_id) || root_.empty() || !is_safe_rel_path(rel_dir, true)) {
        return std::nullopt;
    }
    const fs::path base = fs::path(root_) / std::string(mod_id) / "files";
    std::error_code ec;
    if (!fs::is_directory(base, ec)) {
        return ModStorageDirStats{0, 0};
    }
    const fs::path canon_root = fs::weakly_canonical(base, ec);
    if (ec) return std::nullopt;
    const fs::path target = rel_dir.empty() ? base : (base / fs::path(std::string(rel_dir)));
    if (!is_inside_root(target, canon_root)) return std::nullopt;
    if (!fs::is_directory(target, ec)) {
        return ModStorageDirStats{0, 0};
    }
    ModStorageDirStats stats{};
    for (auto it = fs::recursive_directory_iterator(target, fs::directory_options::none, ec);
         !ec && it != fs::recursive_directory_iterator(); ++it) {
        if (it.depth() > 10) continue;
        const auto st = it->symlink_status(ec);
        if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) continue;
        const uint64_t sz = fs::file_size(it->path(), ec);
        if (!ec) {
            ++stats.file_count;
            stats.total_bytes += sz;
        }
    }
    return stats;
}

std::vector<ModStorageFileEntry> ModStorageService::list_files(std::string_view mod_id,
                                                               std::string_view rel_dir) const {
    std::vector<ModStorageFileEntry> out;
    if (!is_valid_mod_id(mod_id) || root_.empty() || !is_safe_rel_path(rel_dir, true)) {
        return out;
    }
    const fs::path base = fs::path(root_) / std::string(mod_id) / "files";
    std::error_code ec;
    if (!fs::is_directory(base, ec)) return out;
    const fs::path canon_root = fs::weakly_canonical(base, ec);
    if (ec) return out;
    const fs::path target = rel_dir.empty() ? base : (base / fs::path(std::string(rel_dir)));
    if (!is_inside_root(target, canon_root) || !fs::is_directory(target, ec)) return out;
    for (const auto& ent : fs::directory_iterator(target, ec)) {
        if (ec || out.size() >= 4096) break;
        const auto st = ent.symlink_status(ec);
        if (ec || fs::is_symlink(st)) continue;
        const std::string rel = fs::relative(ent.path(), base, ec).generic_string();
        if (ec || rel.empty()) continue;
        ModStorageFileEntry item;
        item.rel_path = rel;
        item.is_dir = fs::is_directory(st);
        item.size_bytes = item.is_dir ? 0u : fs::file_size(ent.path(), ec);
        out.push_back(std::move(item));
    }
    std::sort(out.begin(), out.end(),
              [](const ModStorageFileEntry& a, const ModStorageFileEntry& b) {
                  return a.rel_path < b.rel_path;
              });
    return out;
}

std::optional<std::string> ModStorageService::read_file(std::string_view mod_id,
                                                        std::string_view rel_path,
                                                        size_t max_bytes,
                                                        std::string* out_error) const {
    if (!is_valid_mod_id(mod_id) || root_.empty() || !is_safe_rel_path(rel_path, false)) {
        if (out_error) *out_error = "Invalid mod_id or relative file path";
        return std::nullopt;
    }
    const size_t limit = std::clamp<size_t>(max_bytes, 1u, 32u * 1024u * 1024u);
    const fs::path base = fs::path(root_) / std::string(mod_id) / "files";
    std::error_code ec;
    const fs::path canon_root = fs::weakly_canonical(base, ec);
    const fs::path target = base / fs::path(std::string(rel_path));
    if (ec || !is_inside_root(target, canon_root)) {
        if (out_error) *out_error = "File path escapes mod private directory";
        return std::nullopt;
    }
    const auto st = fs::symlink_status(target, ec);
    if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) {
        if (out_error) *out_error = "File not found";
        return std::nullopt;
    }
    const uint64_t sz = fs::file_size(target, ec);
    if (ec || sz > limit) {
        if (out_error) *out_error = "File exceeds read_file byte limit";
        return std::nullopt;
    }
    std::ifstream ifs(target, std::ios::binary);
    if (!ifs.is_open()) {
        if (out_error) *out_error = "Failed to open file";
        return std::nullopt;
    }
    std::string out(static_cast<size_t>(sz), '\0');
    if (sz > 0 && !ifs.read(out.data(), static_cast<std::streamsize>(sz))) {
        if (out_error) *out_error = "I/O error reading file";
        return std::nullopt;
    }
    return out;
}

bool ModStorageService::write_file(std::string_view mod_id,
                                   std::string_view rel_path,
                                   std::string_view data,
                                   std::string* out_error) {
    if (!is_valid_mod_id(mod_id) || root_.empty() || !is_safe_rel_path(rel_path, false)) {
        if (out_error) *out_error = "Invalid mod_id or relative file path";
        return false;
    }
    if (is_blocked_exec_name(rel_path) || has_blocked_magic(data)) {
        if (out_error) *out_error = "Executable file extensions and ELF/DEX payloads are blocked";
        return false;
    }
    if (data.size() > 32u * 1024u * 1024u) {
        if (out_error) *out_error = "Payload exceeds 32 MiB write_file limit";
        return false;
    }
    const fs::path base = fs::path(root_) / std::string(mod_id) / "files";
    std::error_code ec;
    fs::create_directories(base, ec);
    if (ec) {
        if (out_error) *out_error = "Failed to create mod private directory";
        return false;
    }
    const fs::path canon_root = fs::weakly_canonical(base, ec);
    const fs::path target = base / fs::path(std::string(rel_path));
    if (ec || !is_inside_root(target, canon_root)) {
        if (out_error) *out_error = "File path escapes mod private directory";
        return false;
    }
    if (fs::exists(target, ec) && fs::is_symlink(fs::symlink_status(target, ec))) {
        if (out_error) *out_error = "Refusing to overwrite symlink";
        return false;
    }
    fs::create_directories(target.parent_path(), ec);
    if (ec) {
        if (out_error) *out_error = "Failed to create parent directory";
        return false;
    }
    const fs::path tmp = target.string() + ".ark_tmp";
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            if (out_error) *out_error = "Failed to open temporary file for writing";
            return false;
        }
        if (!data.empty()) {
            ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
        }
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            fs::remove(tmp, ec);
            if (out_error) *out_error = "I/O error writing file";
            return false;
        }
    }
    fs::rename(tmp, target, ec);
    if (ec) {
        fs::copy_file(tmp, target, fs::copy_options::overwrite_existing, ec);
        fs::remove(tmp, ec);
        if (ec) {
            if (out_error) *out_error = "Failed to commit written file";
            return false;
        }
    }
    return true;
}

bool ModStorageService::delete_file(std::string_view mod_id,
                                    std::string_view rel_path,
                                    std::string* out_error) {
    if (!is_valid_mod_id(mod_id) || root_.empty() || !is_safe_rel_path(rel_path, false)) {
        if (out_error) *out_error = "Invalid mod_id or relative file path";
        return false;
    }
    const fs::path base = fs::path(root_) / std::string(mod_id) / "files";
    std::error_code ec;
    const fs::path canon_root = fs::weakly_canonical(base, ec);
    const fs::path target = base / fs::path(std::string(rel_path));
    if (ec || !is_inside_root(target, canon_root) || target == canon_root) {
        if (out_error) *out_error = "File path escapes mod private directory";
        return false;
    }
    const bool removed = fs::remove(target, ec);
    if (ec || !removed) {
        if (out_error) *out_error = ec ? ec.message() : "File not found";
        return false;
    }
    return true;
}

bool ModStorageService::clear_dir(std::string_view mod_id,
                                  std::string_view rel_dir,
                                  std::string* out_error) {
    if (!is_valid_mod_id(mod_id) || root_.empty() || !is_safe_rel_path(rel_dir, true)) {
        if (out_error) *out_error = "Invalid mod_id or relative directory path";
        return false;
    }
    const fs::path base = fs::path(root_) / std::string(mod_id) / "files";
    std::error_code ec;
    if (!fs::is_directory(base, ec)) return true;
    const fs::path canon_root = fs::weakly_canonical(base, ec);
    const fs::path target = rel_dir.empty() ? base : (base / fs::path(std::string(rel_dir)));
    if (ec || !is_inside_root(target, canon_root)) {
        if (out_error) *out_error = "Directory path escapes mod private directory";
        return false;
    }
    if (!fs::exists(target, ec)) return true;
    if (rel_dir.empty()) {
        for (const auto& ent : fs::directory_iterator(target, ec)) {
            if (ec) break;
            fs::remove_all(ent.path(), ec);
        }
    } else {
        fs::remove_all(target, ec);
    }
    if (ec) {
        if (out_error) *out_error = ec.message();
        return false;
    }
    return true;
}

} // namespace ark::runtime
