#include "ark/core/vfs.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <mutex>
#include <set>

namespace ark::core {

namespace {

constexpr std::string_view kAndroidAssetPrefix = "///android_asset/";
constexpr std::string_view kAndroidAssetShortPrefix = "android_asset/";
constexpr std::string_view kAssetsPrefix = "assets/";
constexpr std::string_view kVfsScheme = "vfs://";
constexpr size_t kMaxListAssetsLimit = 8192;

std::string trim_trailing_slashes(std::string s) {
    while (!s.empty() && (s.back() == '/' || s.back() == '\\')) {
        s.pop_back();
    }
    return s;
}

std::string to_lower_ascii(std::string_view sv) {
    std::string out(sv);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool ends_with_ci(std::string_view text, std::string_view suffix) noexcept {
    if (suffix.size() > text.size()) return false;
    const size_t offset = text.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[offset + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

bool match_segment(std::string_view pat, std::string_view seg) noexcept {
    size_t pi = 0, si = 0;
    size_t star_p = std::string_view::npos;
    size_t star_s = 0;
    while (si < seg.size()) {
        if (pi < pat.size() && (pat[pi] == '?' || pat[pi] == seg[si])) {
            ++pi;
            ++si;
        } else if (pi < pat.size() && pat[pi] == '*') {
            star_p = pi++;
            star_s = si;
        } else if (star_p != std::string_view::npos) {
            pi = star_p + 1;
            si = ++star_s;
        } else {
            return false;
        }
    }
    while (pi < pat.size() && pat[pi] == '*') ++pi;
    return pi == pat.size();
}

std::vector<std::string_view> split_slash(std::string_view s) {
    std::vector<std::string_view> parts;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t slash = s.find('/', pos);
        if (slash == std::string_view::npos) slash = s.size();
        if (slash > pos) parts.push_back(s.substr(pos, slash - pos));
        pos = (slash == s.size()) ? slash : slash + 1;
    }
    return parts;
}

bool matches_prefix_scope(std::string_view path, std::string_view norm_prefix, bool recursive) noexcept {
    std::string_view rel = path;
    if (!norm_prefix.empty()) {
        if (path.size() <= norm_prefix.size() || !path.starts_with(norm_prefix) ||
            path[norm_prefix.size()] != '/') {
            return false;
        }
        rel = path.substr(norm_prefix.size() + 1);
    }
    if (rel.empty()) return false;
    if (!recursive && rel.find('/') != std::string_view::npos) return false;
    return true;
}

bool matches_extensions(std::string_view path, const std::vector<std::string>& norm_exts) noexcept {
    if (norm_exts.empty()) return true;
    for (const auto& ext : norm_exts) {
        if (ends_with_ci(path, ext)) return true;
    }
    return false;
}

} // namespace

VirtualFileSystem::VirtualFileSystem(const IStorageProvider* storage) : storage_(storage) {}

std::optional<std::string> VirtualFileSystem::normalize_virtual_path(std::string_view raw_path) {
    if (raw_path.empty()) return std::nullopt;

    // Convert backslashes to forward slashes first
    std::string work;
    work.reserve(raw_path.size());
    for (char c : raw_path) {
        work.push_back(c == '\\' ? '/' : c);
    }

    // Strip known platform asset prefixes
    std::string_view view(work);
    if (view.rfind(kVfsScheme, 0) == 0) {
        view.remove_prefix(kVfsScheme.size());
    } else if (view.rfind(kAndroidAssetPrefix, 0) == 0) {
        view.remove_prefix(kAndroidAssetPrefix.size());
    } else if (view.rfind(kAndroidAssetShortPrefix, 0) == 0) {
        view.remove_prefix(kAndroidAssetShortPrefix.size());
    }

    while (!view.empty() && view.front() == '/') {
        view.remove_prefix(1);
    }

    if (view.rfind(kAssetsPrefix, 0) == 0) {
        view.remove_prefix(kAssetsPrefix.size());
    }

    // Split segments, drop empty / ".", reject ".."
    std::vector<std::string_view> segments;
    size_t pos = 0;
    while (pos < view.size()) {
        size_t slash = view.find('/', pos);
        if (slash == std::string_view::npos) slash = view.size();
        std::string_view seg = view.substr(pos, slash - pos);
        pos = (slash == view.size()) ? slash : slash + 1;

        if (seg.empty() || seg == ".") continue;
        if (seg == "..") return std::nullopt; // Block path traversal
        segments.push_back(seg);
    }

    if (segments.empty()) return std::nullopt;

    std::string out;
    for (size_t i = 0; i < segments.size(); ++i) {
        if (i > 0) out.push_back('/');
        out.append(segments[i]);
    }
    return out;
}

bool VirtualFileSystem::is_protected_rewrite_path(std::string_view canonical_path) noexcept {
    if (canonical_path.empty()) return true;
    const std::string lower = to_lower_ascii(canonical_path);
    if (lower == "songs/songlist" || lower == "songs/packlist" ||
        lower == "songs/unlocks" || lower == "songs/dl_songlist") {
        return true;
    }
    if (ends_with_ci(lower, ".db") || ends_with_ci(lower, ".sqlite") ||
        ends_with_ci(lower, ".sqlite3") || ends_with_ci(lower, ".db-wal") ||
        ends_with_ci(lower, ".db-shm")) {
        return true;
    }
    return false;
}

bool VirtualFileSystem::glob_match(std::string_view pattern, std::string_view text) noexcept {
    const auto p_segs = split_slash(pattern);
    const auto t_segs = split_slash(text);
    const size_t pn = p_segs.size();
    const size_t tn = t_segs.size();

    // Dynamic programming over path segments avoids worst-case backtracking on multiple '**'.
    std::vector<uint8_t> prev(tn + 1, 0), curr(tn + 1, 0);
    prev[0] = 1;
    for (size_t i = 0; i < pn; ++i) {
        std::fill(curr.begin(), curr.end(), uint8_t{0});
        if (p_segs[i] == "**") {
            uint8_t seen = 0;
            for (size_t j = 0; j <= tn; ++j) {
                seen = static_cast<uint8_t>(seen | prev[j]);
                curr[j] = seen;
            }
        } else {
            for (size_t j = 0; j < tn; ++j) {
                if (prev[j] && match_segment(p_segs[i], t_segs[j])) {
                    curr[j + 1] = 1;
                }
            }
        }
        prev.swap(curr);
    }
    return prev[tn] != 0;
}

bool VirtualFileSystem::entry_beats(const MountEntry& a, const MountEntry& b) noexcept {
    if (a.priority != b.priority) return a.priority > b.priority;
    // Exact file mounts win over directory mounts at equal priority
    if (a.is_directory != b.is_directory) return !a.is_directory;
    return a.sequence > b.sequence;
}

void VirtualFileSystem::insert_sorted_locked(std::vector<MountEntry>& bucket, MountEntry entry) {
    auto it = std::lower_bound(bucket.begin(), bucket.end(), entry,
                               [](const MountEntry& a, const MountEntry& b) { return entry_beats(a, b); });
    bucket.insert(it, std::move(entry));
}

bool VirtualFileSystem::rule_matches_path(const RewriteRuleEntry& rule, std::string_view canonical_path) noexcept {
    bool matched = false;
    switch (rule.match_mode) {
        case VfsRewriteMatchMode::Exact:
            matched = (canonical_path == rule.pattern);
            break;
        case VfsRewriteMatchMode::Prefix:
            matched = (canonical_path == rule.pattern) ||
                      (canonical_path.size() > rule.pattern.size() &&
                       canonical_path.starts_with(rule.pattern) &&
                       canonical_path[rule.pattern.size()] == '/');
            break;
        case VfsRewriteMatchMode::Glob:
            matched = glob_match(rule.pattern, canonical_path);
            break;
    }
    if (!matched) return false;
    for (const auto& ex : rule.excludes) {
        if (ex == canonical_path || glob_match(ex, canonical_path)) {
            return false;
        }
    }
    return true;
}

bool VirtualFileSystem::owner_matches_scope(std::string_view entry_owner, std::string_view target_owner) noexcept {
    if (entry_owner == target_owner) return true;
    if (target_owner.find(':') == std::string_view::npos &&
        entry_owner.size() > target_owner.size() &&
        entry_owner.starts_with(target_owner) &&
        entry_owner[target_owner.size()] == ':') {
        return true;
    }
    return false;
}

bool VirtualFileSystem::is_valid_scope(std::string_view scope) noexcept {
    if (scope.empty() || scope.size() > 64) return false;
    for (unsigned char c : scope) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

void VirtualFileSystem::set_mutation_callback(std::function<void()> cb) {
    std::unique_lock lock(mutex_);
    on_mutated_ = std::move(cb);
}

void VirtualFileSystem::notify_mutated() const {
    std::function<void()> cb;
    {
        std::shared_lock lock(mutex_);
        cb = on_mutated_;
    }
    if (cb) cb();
}

bool VirtualFileSystem::mount_file_scoped(std::string_view mod_id, std::string_view scope, int32_t priority,
                                          std::string_view virtual_path, std::string host_file_path) {
    if (mod_id.empty() || !is_valid_scope(scope)) return false;
    return mount_file(std::string(mod_id) + ":" + std::string(scope), priority, virtual_path, std::move(host_file_path));
}

bool VirtualFileSystem::mount_dir_scoped(std::string_view mod_id, std::string_view scope, int32_t priority,
                                         std::string_view virtual_prefix, std::string host_dir_path) {
    if (mod_id.empty() || !is_valid_scope(scope)) return false;
    return mount_directory(std::string(mod_id) + ":" + std::string(scope), priority, virtual_prefix, std::move(host_dir_path));
}

bool VirtualFileSystem::unmount_scoped(std::string_view mod_id, std::string_view scope) {
    if (mod_id.empty() || !is_valid_scope(scope)) return false;
    unmount_mod(std::string(mod_id) + ":" + std::string(scope));
    return true;
}

std::optional<uint64_t> VirtualFileSystem::add_rewrite_rule_scoped(std::string_view mod_id, std::string_view scope,
                                                                   VfsRewriteRuleSpec spec, std::string* out_error) {
    if (mod_id.empty()) {
        if (out_error) *out_error = "VFS service unavailable";
        return std::nullopt;
    }
    if (!is_valid_scope(scope)) {
        if (out_error) *out_error = "Invalid VFS rewrite scope";
        return std::nullopt;
    }
    spec.mod_id = std::string(mod_id) + ":" + std::string(scope);
    const uint64_t id = add_rewrite_rule(std::move(spec), out_error);
    if (id == 0) return std::nullopt;
    return id;
}

size_t VirtualFileSystem::clear_rewrite_scope_for_mod(std::string_view mod_id, std::string_view scope) {
    if (mod_id.empty()) return 0;
    std::string owner(mod_id);
    if (!scope.empty()) {
        if (!is_valid_scope(scope)) return 0;
        owner += ":";
        owner += scope;
    }
    return clear_rewrite_scope(owner);
}

bool VirtualFileSystem::mount_file(std::string mod_id, int32_t priority,
                                   std::string_view virtual_path, std::string host_file_path) {
    if (mod_id.empty() || host_file_path.empty()) return false;
    auto norm = normalize_virtual_path(virtual_path);
    if (!norm) return false;

    bool is_alias = false;
    std::string target_path = std::move(host_file_path);
    if (std::string_view(target_path).starts_with(kVfsScheme)) {
        auto norm_target = normalize_virtual_path(target_path);
        if (!norm_target || *norm_target == *norm) return false;
        target_path = std::move(*norm_target);
        is_alias = true;
    }

    {
        std::unique_lock lock(mutex_);
        const std::string key = *norm;
        owner_mounts_[mod_id].push_back(OwnerKey{false, key});
        insert_sorted_locked(exact_files_[key], MountEntry{
            std::move(mod_id),
            priority,
            next_seq_++,
            false,
            is_alias,
            std::move(*norm),
            std::move(target_path),
        });
        ++total_mounts_;
    }
    notify_mutated();
    return true;
}

bool VirtualFileSystem::mount_directory(std::string mod_id, int32_t priority,
                                        std::string_view virtual_prefix, std::string host_dir_path) {
    if (mod_id.empty() || host_dir_path.empty()) return false;

    std::string norm_prefix;
    if (!virtual_prefix.empty() && virtual_prefix != "/" && virtual_prefix != ".") {
        auto norm = normalize_virtual_path(virtual_prefix);
        if (!norm) return false;
        norm_prefix = std::move(*norm);
    }

    {
        std::unique_lock lock(mutex_);
        const std::string key = norm_prefix;
        owner_mounts_[mod_id].push_back(OwnerKey{true, key});
        insert_sorted_locked(dir_mounts_[key], MountEntry{
            std::move(mod_id),
            priority,
            next_seq_++,
            true,
            false,
            std::move(norm_prefix),
            trim_trailing_slashes(std::move(host_dir_path)),
        });
        ++total_mounts_;
    }
    notify_mutated();
    return true;
}

bool VirtualFileSystem::unmount_directory(std::string_view mod_id, std::string_view virtual_prefix) {
    if (mod_id.empty()) return false;
    std::string norm_prefix;
    if (!virtual_prefix.empty() && virtual_prefix != "/" && virtual_prefix != ".") {
        auto norm = normalize_virtual_path(virtual_prefix);
        if (!norm) return false;
        norm_prefix = std::move(*norm);
    }

    {
        std::unique_lock lock(mutex_);
        auto bit = dir_mounts_.find(norm_prefix);
        if (bit == dir_mounts_.end()) return false;
        auto& bucket = bit->second;
        const size_t before = bucket.size();
        bucket.erase(
            std::remove_if(bucket.begin(), bucket.end(),
                           [&](const MountEntry& e) { return e.mod_id == mod_id; }),
            bucket.end());
        const size_t removed = before - bucket.size();
        if (removed == 0) return false;
        total_mounts_ -= removed;
        if (bucket.empty()) dir_mounts_.erase(bit);

        if (auto oit = owner_mounts_.find(std::string(mod_id)); oit != owner_mounts_.end()) {
            auto& keys = oit->second;
            keys.erase(
                std::remove_if(keys.begin(), keys.end(),
                               [&](const OwnerKey& k) { return k.is_directory && k.key == norm_prefix; }),
                keys.end());
            if (keys.empty()) owner_mounts_.erase(oit);
        }
    }
    notify_mutated();
    return true;
}

uint64_t VirtualFileSystem::add_rewrite_rule(VfsRewriteRuleSpec spec, std::string* out_error) {
    if (spec.mod_id.empty() || spec.pattern.empty() || spec.target.empty()) {
        if (out_error) *out_error = "Rewrite rule requires non-empty owner, pattern, and target";
        return 0;
    }

    auto norm_pattern = normalize_virtual_path(spec.pattern);
    if (!norm_pattern) {
        if (out_error) *out_error = "Invalid or escaping rewrite pattern";
        return 0;
    }

    if (is_protected_rewrite_path(*norm_pattern)) {
        if (out_error) *out_error = "Rewrite rule cannot target protected catalog or database paths";
        return 0;
    }

    bool is_alias = false;
    std::string target_path = std::move(spec.target);
    if (std::string_view(target_path).starts_with(kVfsScheme)) {
        auto norm_target = normalize_virtual_path(target_path);
        if (!norm_target) {
            if (out_error) *out_error = "Invalid vfs:// rewrite target path";
            return 0;
        }
        if (is_protected_rewrite_path(*norm_target)) {
            if (out_error) *out_error = "Rewrite target cannot reference protected catalog or database paths";
            return 0;
        }
        if (spec.match_mode == VfsRewriteMatchMode::Exact && *norm_target == *norm_pattern) {
            if (out_error) *out_error = "Rewrite rule cannot self-alias identical virtual path";
            return 0;
        }
        target_path = std::move(*norm_target);
        is_alias = true;
    }

    std::vector<std::string> norm_excludes;
    norm_excludes.reserve(spec.excludes.size());
    for (const auto& ex : spec.excludes) {
        if (auto ne = normalize_virtual_path(ex)) {
            norm_excludes.push_back(std::move(*ne));
        }
    }

    std::vector<std::string> scenes;
    scenes.reserve(spec.scene_filters.size());
    for (const auto& sc : spec.scene_filters) {
        if (!sc.empty()) scenes.push_back(sc);
    }

    uint64_t rule_id = 0;
    {
        std::unique_lock lock(mutex_);
        RewriteRuleEntry entry;
        entry.id = next_rule_id_++;
        entry.mod_id = std::move(spec.mod_id);
        entry.priority = spec.priority;
        entry.sequence = next_seq_++;
        entry.match_mode = spec.match_mode;
        entry.is_virtual_alias = is_alias;
        entry.pattern = std::move(*norm_pattern);
        entry.target = std::move(target_path);
        entry.excludes = std::move(norm_excludes);
        entry.scene_filters = std::move(scenes);

        rule_id = entry.id;
        auto it = std::lower_bound(
            rewrite_rules_.begin(), rewrite_rules_.end(), entry,
            [](const RewriteRuleEntry& a, const RewriteRuleEntry& b) {
                if (a.priority != b.priority) return a.priority > b.priority;
                return a.sequence > b.sequence;
            });
        rewrite_rules_.insert(it, std::move(entry));
    }
    notify_mutated();
    return rule_id;
}

bool VirtualFileSystem::remove_rewrite_rule(std::string_view mod_id, uint64_t rule_id) {
    if (mod_id.empty() || rule_id == 0) return false;
    {
        std::unique_lock lock(mutex_);
        auto it = std::find_if(rewrite_rules_.begin(), rewrite_rules_.end(),
                               [&](const RewriteRuleEntry& r) {
                                   return r.id == rule_id && owner_matches_scope(r.mod_id, mod_id);
                               });
        if (it == rewrite_rules_.end()) return false;
        rewrite_rules_.erase(it);
    }
    notify_mutated();
    return true;
}

size_t VirtualFileSystem::clear_rewrite_scope(std::string_view owner_or_mod_id) {
    if (owner_or_mod_id.empty()) return 0;
    size_t removed = 0;
    {
        std::unique_lock lock(mutex_);
        const size_t before = rewrite_rules_.size();
        rewrite_rules_.erase(
            std::remove_if(rewrite_rules_.begin(), rewrite_rules_.end(),
                           [&](const RewriteRuleEntry& r) {
                               return owner_matches_scope(r.mod_id, owner_or_mod_id);
                           }),
            rewrite_rules_.end());
        removed = before - rewrite_rules_.size();
    }
    if (removed > 0) notify_mutated();
    return removed;
}

void VirtualFileSystem::set_active_scene(std::string_view scene_name) {
    std::unique_lock lock(mutex_);
    active_scene_.assign(scene_name);
}

std::string VirtualFileSystem::active_scene() const {
    std::shared_lock lock(mutex_);
    return active_scene_;
}

void VirtualFileSystem::set_apk_asset_lister(VfsApkAssetLister lister) {
    std::unique_lock lock(mutex_);
    apk_asset_lister_ = std::move(lister);
}

std::vector<std::string> VirtualFileSystem::list_assets(std::string_view virtual_prefix,
                                                        const VfsListOptions& opts) const {
    std::string norm_prefix;
    if (!virtual_prefix.empty() && virtual_prefix != "/" && virtual_prefix != ".") {
        auto norm = normalize_virtual_path(virtual_prefix);
        if (!norm) return {};
        norm_prefix = std::move(*norm);
    }

    const size_t cap = std::clamp<size_t>(opts.limit == 0 ? 2048 : opts.limit, 1, kMaxListAssetsLimit);
    std::vector<std::string> norm_exts;
    norm_exts.reserve(opts.extensions.size());
    for (const auto& raw_ext : opts.extensions) {
        if (raw_ext.empty()) continue;
        std::string e = to_lower_ascii(raw_ext);
        if (e.front() != '.') e.insert(e.begin(), '.');
        norm_exts.push_back(std::move(e));
    }

    VfsApkAssetLister apk_lister;
    std::vector<std::string> exact_candidates;
    std::vector<std::pair<std::string, std::string>> dir_snapshots;
    {
        std::shared_lock lock(mutex_);
        if (opts.include_apk) apk_lister = apk_asset_lister_;
        if (opts.include_vfs) {
            for (const auto& [vpath, bucket] : exact_files_) {
                if (!bucket.empty() && matches_prefix_scope(vpath, norm_prefix, opts.recursive)) {
                    exact_candidates.push_back(vpath);
                }
            }
            for (const auto& [prefix, bucket] : dir_mounts_) {
                for (const auto& e : bucket) {
                    dir_snapshots.emplace_back(prefix, e.host_path);
                }
            }
        }
    }

    std::set<std::string> results;
    auto push_candidate = [&](std::string_view raw_vpath) -> bool {
        if (results.size() >= cap) return false;
        auto canon = normalize_virtual_path(raw_vpath);
        if (!canon) return true;
        if (!matches_prefix_scope(*canon, norm_prefix, opts.recursive)) return true;
        if (!matches_extensions(*canon, norm_exts)) return true;
        results.insert(std::move(*canon));
        return results.size() < cap;
    };

    if (opts.include_apk && apk_lister) {
        apk_lister(norm_prefix, opts.recursive, push_candidate);
    }

    if (opts.include_vfs) {
        for (const auto& p : exact_candidates) {
            if (!push_candidate(p)) break;
        }

        namespace fs = std::filesystem;
        std::error_code ec;
        for (const auto& [mount_prefix, host_root] : dir_snapshots) {
            if (results.size() >= cap) break;
            if (host_root.empty()) continue;

            fs::path scan_dir = fs::path(host_root);
            std::string base_vprefix = mount_prefix;

            if (!norm_prefix.empty()) {
                if (mount_prefix.empty()) {
                    scan_dir /= fs::path(norm_prefix);
                    base_vprefix = norm_prefix;
                } else if (norm_prefix == mount_prefix) {
                    // Scan entire mounted directory.
                } else if (norm_prefix.starts_with(mount_prefix) &&
                           norm_prefix.size() > mount_prefix.size() &&
                           norm_prefix[mount_prefix.size()] == '/') {
                    const std::string sub = norm_prefix.substr(mount_prefix.size() + 1);
                    scan_dir /= fs::path(sub);
                    base_vprefix = norm_prefix;
                } else if (mount_prefix.starts_with(norm_prefix) &&
                           mount_prefix.size() > norm_prefix.size() &&
                           mount_prefix[norm_prefix.size()] == '/') {
                    if (!opts.recursive) continue;
                } else {
                    continue;
                }
            }

            if (!fs::is_directory(scan_dir, ec)) continue;

            auto emit_file = [&](const fs::path& file_path) -> bool {
                std::error_code rel_ec;
                const fs::path rel = fs::relative(file_path, scan_dir, rel_ec);
                if (rel_ec || rel.empty()) return true;
                std::string rel_str = rel.generic_string();
                std::string full_vpath = base_vprefix.empty() ? std::move(rel_str) : (base_vprefix + "/" + rel_str);
                return push_candidate(full_vpath);
            };

            if (opts.recursive) {
                for (fs::recursive_directory_iterator it(scan_dir, fs::directory_options::skip_permission_denied, ec),
                     end;
                     !ec && it != end; it.increment(ec)) {
                    if (it->is_regular_file(ec) && !emit_file(it->path())) break;
                }
            } else {
                for (fs::directory_iterator it(scan_dir, fs::directory_options::skip_permission_denied, ec), end;
                     !ec && it != end; it.increment(ec)) {
                    if (it->is_regular_file(ec) && !emit_file(it->path())) break;
                }
            }
        }
    }

    return std::vector<std::string>(results.begin(), results.end());
}

void VirtualFileSystem::unmount_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    {
        std::unique_lock lock(mutex_);

    auto erase_exact_owner = [&](const std::string& owner_key) {
        auto oit = owner_mounts_.find(owner_key);
        if (oit == owner_mounts_.end()) return;
        auto erase_from = [&](auto& table, const std::string& key) {
            auto bit = table.find(key);
            if (bit == table.end()) return;
            auto& bucket = bit->second;
            const size_t before = bucket.size();
            bucket.erase(
                std::remove_if(bucket.begin(), bucket.end(),
                               [&](const MountEntry& e) { return e.mod_id == owner_key; }),
                bucket.end());
            total_mounts_ -= (before - bucket.size());
            if (bucket.empty()) table.erase(bit);
        };
        for (const auto& ok : oit->second) {
            if (ok.is_directory) {
                erase_from(dir_mounts_, ok.key);
            } else {
                erase_from(exact_files_, ok.key);
            }
        }
        owner_mounts_.erase(oit);
    };

    const std::string base(mod_id);
    const std::string scope_prefix = base + ":";
    std::vector<std::string> targets;
    if (owner_mounts_.contains(base)) targets.push_back(base);
    if (base.find(':') == std::string::npos) {
        for (const auto& [k, _] : owner_mounts_) {
            if (k.starts_with(scope_prefix)) targets.push_back(k);
        }
    }
    for (const auto& t : targets) {
        erase_exact_owner(t);
    }

    rewrite_rules_.erase(
        std::remove_if(rewrite_rules_.begin(), rewrite_rules_.end(),
                       [&](const RewriteRuleEntry& r) { return owner_matches_scope(r.mod_id, mod_id); }),
        rewrite_rules_.end());
    }
    notify_mutated();
}

void VirtualFileSystem::clear() {
    {
        std::unique_lock lock(mutex_);
        exact_files_.clear();
        dir_mounts_.clear();
        owner_mounts_.clear();
        rewrite_rules_.clear();
        total_mounts_ = 0;
    }
    notify_mutated();
}

std::optional<VfsResolution> VirtualFileSystem::resolve(std::string_view raw_game_path,
                                                        bool allow_rewrite_rules) const {
    const auto norm = normalize_virtual_path(raw_game_path);
    if (!norm) return std::nullopt;

    std::shared_lock lock(mutex_);
    const MountEntry* best_entry = nullptr;
    std::string best_host_path;

    // 1. Check exact file mounts for *norm (O(1) hash lookup)
    if (auto it = exact_files_.find(*norm); it != exact_files_.end()) {
        for (const auto& e : it->second) {
            if (e.is_virtual_alias || !storage_ || storage_->file_exists(e.host_path)) {
                best_entry = &e;
                best_host_path = e.host_path;
                break;
            }
        }
    }

    // 2. Check directory mounts along every prefix boundary of *norm (O(path depth))
    auto check_dir_bucket = [&](const std::string& prefix, std::string_view rel) {
        auto it = dir_mounts_.find(prefix);
        if (it == dir_mounts_.end()) return;
        for (const auto& e : it->second) {
            if (best_entry && !entry_beats(e, *best_entry)) break;
            std::string candidate;
            candidate.reserve(e.host_path.size() + 1 + rel.size());
            candidate.append(e.host_path);
            candidate.push_back('/');
            candidate.append(rel);
            if (!storage_ || storage_->file_exists(candidate)) {
                best_entry = &e;
                best_host_path = std::move(candidate);
                break;
            }
        }
    };

    if (!dir_mounts_.empty()) {
        // Walk non-empty prefixes at every '/' boundary
        size_t pos = norm->rfind('/');
        while (pos != std::string::npos) {
            std::string prefix = norm->substr(0, pos);
            std::string_view rel = std::string_view(*norm).substr(pos + 1);
            check_dir_bucket(prefix, rel);
            if (pos == 0) break;
            pos = norm->rfind('/', pos - 1);
        }
        // Check root directory overlay (empty virtual prefix)
        check_dir_bucket(std::string{}, *norm);
    }

    // 3. Check pattern/prefix rewrite rules (strictly skipped on protected paths or alias hops)
    if (allow_rewrite_rules && !rewrite_rules_.empty() && !is_protected_rewrite_path(*norm)) {
        for (const auto& rule : rewrite_rules_) {
            // At equal priority, exact/directory mounts beat wildcard rewrite rules.
            if (best_entry && rule.priority <= best_entry->priority) break;
            if (!rule.scene_filters.empty()) {
                if (active_scene_.empty() ||
                    std::find(rule.scene_filters.begin(), rule.scene_filters.end(), active_scene_) ==
                        rule.scene_filters.end()) {
                    continue;
                }
            }
            if (!rule_matches_path(rule, *norm)) continue;
            if (rule.is_virtual_alias && rule.target == *norm) continue;
            if (!rule.is_virtual_alias && storage_ && !storage_->file_exists(rule.target)) continue;
            return VfsResolution{rule.target, rule.mod_id, rule.priority, rule.is_virtual_alias};
        }
    }

    if (!best_entry) return std::nullopt;
    return VfsResolution{std::move(best_host_path), best_entry->mod_id, best_entry->priority,
                         best_entry->is_virtual_alias};
}

size_t VirtualFileSystem::mount_count() const {
    std::shared_lock lock(mutex_);
    return total_mounts_;
}

size_t VirtualFileSystem::rewrite_rule_count() const {
    std::shared_lock lock(mutex_);
    return rewrite_rules_.size();
}

} // namespace ark::core
