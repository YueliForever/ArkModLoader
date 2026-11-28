#pragma once

#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"

namespace ark::core {

struct VfsResolution {
    std::string host_path;
    std::string owner_mod_id;
    int32_t priority = 0;
    bool is_virtual_alias = false;
};

/**
 * Thread-safe, priority-layered Virtual File System for asset/texture/chart/audio/locale overlays.
 *
 * Normalizes platform asset paths into canonical lowercase-normalized forward-slash paths:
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

    bool mount_file(std::string mod_id, int32_t priority,
                    std::string_view virtual_path, std::string host_file_path);

    bool mount_directory(std::string mod_id, int32_t priority,
                         std::string_view virtual_prefix, std::string host_dir_path);

    bool unmount_directory(std::string_view mod_id, std::string_view virtual_prefix);

    void unmount_mod(std::string_view mod_id);
    void clear();

    /**
     * Resolves a raw game asset path against mounted mod layers (highest priority wins).
     * For directory overlays, checks file existence via IStorageProvider when available.
     */
    [[nodiscard]] std::optional<VfsResolution> resolve(std::string_view raw_game_path) const;

    [[nodiscard]] size_t mount_count() const;

private:
    struct MountEntry {
        std::string mod_id;
        int32_t priority = 0;
        uint64_t sequence = 0; /* Tie-breaker: newer mount wins at equal priority */
        bool is_directory = false;
        bool is_virtual_alias = false;
        std::string virtual_path;
        std::string host_path;
    };

    struct OwnerKey {
        bool is_directory = false;
        std::string key;
    };

    static bool entry_beats(const MountEntry& a, const MountEntry& b) noexcept;
    static void insert_sorted_locked(std::vector<MountEntry>& bucket, MountEntry entry);

    const IStorageProvider* storage_ = nullptr;
    mutable std::shared_mutex mutex_;
    std::unordered_map<std::string, std::vector<MountEntry>> exact_files_;
    std::unordered_map<std::string, std::vector<MountEntry>> dir_mounts_;
    std::unordered_map<std::string, std::vector<OwnerKey>> owner_mounts_;
    size_t total_mounts_ = 0;
    uint64_t next_seq_ = 1;
};

} // namespace ark::core
