#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/hal.hpp"

namespace ark::core {

struct VfsResolution {
    std::string host_path;
    std::string owner_mod_id;
    int32_t priority = 0;
    bool is_virtual_alias = false;
};

enum class VfsRewriteMatchMode : uint8_t {
    Exact  = 0,
    Prefix = 1,
    Glob   = 2,
};

struct VfsRewriteRuleSpec {
    std::string mod_id;
    int32_t priority = 0;
    VfsRewriteMatchMode match_mode = VfsRewriteMatchMode::Glob;
    std::string pattern;
    std::string target;
    std::vector<std::string> excludes;
    std::vector<std::string> scene_filters;
};

struct VfsListOptions {
    bool recursive = false;
    bool include_apk = true;
    bool include_vfs = true;
    std::vector<std::string> extensions;
    size_t limit = 2048;
};

using VfsApkAssetLister = std::function<void(
    std::string_view prefix,
    bool recursive,
    const std::function<bool(std::string_view)>& visitor)>;

/**
 * Thread-safe, priority-layered Virtual File System for asset/texture/chart/audio/locale overlays.
 *
 * Normalizes platform asset paths into canonical forward-slash paths:
 *  - "///android_asset/img/bg.jpg" -> "img/bg.jpg"
 *  - "assets/songs/packlist"       -> "songs/packlist"
 *  - "/audio/calibrate.ogg"        -> "audio/calibrate.ogg"
 *
 * Rejects path traversal ("..") to keep mod overlays strictly sandboxed.
 */
class VirtualFileSystem {
public:
    explicit VirtualFileSystem(const IStorageProvider* storage = nullptr);

    /**
     * Normalizes a raw game asset path into a canonical virtual path.
     * Returns std::nullopt if the path is empty or contains traversal components ("..").
     */
    [[nodiscard]] static std::optional<std::string> normalize_virtual_path(std::string_view raw_path);

    /**
     * Returns true if the canonical virtual path is a protected core asset
     * (official songlist/packlist/unlocks or SQLite database files) that rewrite
     * rules are strictly prohibited from intercepting.
     */
    [[nodiscard]] static bool is_protected_rewrite_path(std::string_view canonical_path) noexcept;

    /**
     * Glob matcher supporting '*' (single segment), '?' (single non-slash char),
     * and '**' (zero or more segments across '/').
     */
    [[nodiscard]] static bool glob_match(std::string_view pattern, std::string_view text) noexcept;
    [[nodiscard]] static bool is_valid_scope(std::string_view scope) noexcept;

    void set_mutation_callback(std::function<void()> cb);

    bool mount_file(std::string mod_id, int32_t priority,
                    std::string_view virtual_path, std::string host_file_path);

    bool mount_directory(std::string mod_id, int32_t priority,
                         std::string_view virtual_prefix, std::string host_dir_path);

    bool mount_file_scoped(std::string_view mod_id, std::string_view scope, int32_t priority,
                           std::string_view virtual_path, std::string host_file_path);
    bool mount_dir_scoped(std::string_view mod_id, std::string_view scope, int32_t priority,
                          std::string_view virtual_prefix, std::string host_dir_path);
    bool unmount_scoped(std::string_view mod_id, std::string_view scope);

    bool unmount_directory(std::string_view mod_id, std::string_view virtual_prefix);

    uint64_t add_rewrite_rule(VfsRewriteRuleSpec spec, std::string* out_error = nullptr);
    std::optional<uint64_t> add_rewrite_rule_scoped(std::string_view mod_id, std::string_view scope,
                                                    VfsRewriteRuleSpec spec, std::string* out_error = nullptr);
    bool remove_rewrite_rule(std::string_view mod_id, uint64_t rule_id);
    size_t clear_rewrite_scope(std::string_view owner_or_mod_id);
    size_t clear_rewrite_scope_for_mod(std::string_view mod_id, std::string_view scope = {});

    void set_active_scene(std::string_view scene_name);
    [[nodiscard]] std::string active_scene() const;

    void set_apk_asset_lister(VfsApkAssetLister lister);
    [[nodiscard]] std::vector<std::string> list_assets(std::string_view virtual_prefix,
                                                       const VfsListOptions& opts = {}) const;

    void unmount_mod(std::string_view mod_id);
    void clear();
    void invalidate_caches() const;

    /**
     * Resolves a raw game asset path against mounted mod layers (highest priority wins).
     * For directory overlays, checks file existence via IStorageProvider when available.
     * Set `allow_rewrite_rules = false` when resolving the target of a `vfs://` alias hop
     * to prevent rule chaining or recursive loops.
     */
    [[nodiscard]] std::optional<VfsResolution> resolve(std::string_view raw_game_path,
                                                       bool allow_rewrite_rules = true) const;
    [[nodiscard]] std::optional<VfsResolution> resolve_normalized(const std::string& canonical_path,
                                                                  bool allow_rewrite_rules = true) const;

    [[nodiscard]] size_t mount_count() const;
    [[nodiscard]] size_t rewrite_rule_count() const;

private:
    struct MountEntry {
        std::string mod_id;
        int32_t priority = 0;
        uint64_t sequence = 0; /* Tie-breaker: newer mount wins at equal priority */
        bool is_directory = false;
        bool is_virtual_alias = false;
        bool host_dir_exists_on_disk = false;
        std::string virtual_path;
        std::string host_path;
    };

    struct RewriteRuleEntry {
        uint64_t id = 0;
        std::string mod_id;
        int32_t priority = 0;
        uint64_t sequence = 0;
        VfsRewriteMatchMode match_mode = VfsRewriteMatchMode::Glob;
        bool is_virtual_alias = false;
        bool is_double_star_suffix = false;
        std::string pattern;
        std::string suffix_literal;
        std::string target;
        std::vector<std::string> excludes;
        std::vector<std::string> scene_filters;
    };

    struct DirIndexEntry {
        bool exists = false;
        std::unordered_set<std::string> files;
    };

    struct OwnerKey {
        bool is_directory = false;
        std::string key;
    };

    static bool entry_beats(const MountEntry& a, const MountEntry& b) noexcept;
    static void insert_sorted_locked(std::vector<MountEntry>& bucket, MountEntry entry);
    static bool rule_matches_path(const RewriteRuleEntry& rule, std::string_view canonical_path) noexcept;
    static bool owner_matches_scope(std::string_view entry_owner, std::string_view target_owner) noexcept;

    bool dir_mount_has_file(const MountEntry& entry, std::string_view rel, std::string& out_candidate) const;
    void recompute_scene_filter_flag_locked() noexcept;
    void clear_caches_locked() const;
    void notify_mutated() const;

    const IStorageProvider* storage_ = nullptr;
    mutable std::shared_mutex mutex_;
    std::function<void()> on_mutated_;
    std::unordered_map<std::string, std::vector<MountEntry>> exact_files_;
    std::unordered_map<std::string, std::vector<MountEntry>> dir_mounts_;
    std::unordered_map<std::string, std::vector<OwnerKey>> owner_mounts_;
    std::vector<RewriteRuleEntry> rewrite_rules_;
    std::string active_scene_;
    bool has_scene_filtered_rules_ = false;
    VfsApkAssetLister apk_asset_lister_;
    size_t total_mounts_ = 0;
    uint64_t next_seq_ = 1;
    uint64_t next_rule_id_ = 1;

    mutable std::shared_mutex cache_mutex_;
    mutable std::unordered_map<std::string, DirIndexEntry> dir_index_cache_;
    mutable std::unordered_map<std::string, std::optional<VfsResolution>> resolve_cache_rewrites_;
    mutable std::unordered_map<std::string, std::optional<VfsResolution>> resolve_cache_direct_;
};

} // namespace ark::core
