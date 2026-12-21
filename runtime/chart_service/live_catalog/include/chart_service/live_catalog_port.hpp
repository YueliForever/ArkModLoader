#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ark::runtime {

enum class CatalogSongOrigin : uint8_t {
    Unknown = 0,
    Official = 1,
    Custom = 2,
};

enum class CatalogNativeApplyState : uint8_t {
    NotApplicable = 0,
    Pending = 1,
    Applied = 2,
    Failed = 3,
};

enum class CatalogPublishStage : uint8_t {
    None = 0,
    Parsed = 1,
    PreflightFailed = 2,
    Staged = 3,
    Committed = 4,
    NativePending = 5,
    NativeApplied = 6,
    NativeFailed = 7,
    RolledBack = 8,
};

enum class CatalogAssetSupportStatus : uint8_t {
    Supported = 0,
    OptionalMissing = 1,
    OptionalIgnored = 2,
    RequiredMissing = 3,
    UnsupportedFormat = 4,
};

struct CatalogAssetEntry {
    std::string purpose; /* aff, audio, preview_audio, jacket, small_jacket, background, bg_day, bg_night, sfx, extra */
    int32_t difficulty = -1;
    std::string relative_path;
    std::string host_path;
    std::string vfs_path;
    std::string digest;
    bool required = false;
    CatalogAssetSupportStatus status = CatalogAssetSupportStatus::Supported;
    std::string detail;
};

struct LogicalSongRef {
    std::string song_id;
    std::string provider_mod_id; /* Optional ownership filter */
    std::string asset_revision;  /* Optional exact revision lookup */
    int32_t difficulty = 2;
};

struct ResolvedSongSnapshot {
    bool found = false;
    CatalogSongOrigin origin = CatalogSongOrigin::Unknown;
    std::string song_id;
    std::string provider_mod_id;
    std::string pack_id;
    uint64_t catalog_revision = 0;
    std::string asset_revision;
    uint64_t asset_epoch = 0;
    std::string content_digest;
    CatalogNativeApplyState native_state = CatalogNativeApplyState::NotApplicable;
    std::string native_diagnostic;
    bool playable = false;
    bool deactivated = false;
    uint32_t pinned_count = 0;
    int32_t difficulty = 2;
    int32_t rating_class = 2;
    uint32_t declared_class_mask = 0;
    std::string directory;
    std::string aff_path;
    std::string aff_vfs_path;
    std::string audio_path;
    std::string audio_vfs_path;
    std::string preview_audio_path;
    std::string preview_audio_vfs_path;
    std::string jacket_path;
    std::string jacket_vfs_path;
    std::string small_jacket_path;
    std::string small_jacket_vfs_path;
    std::string background_path;
    std::string background_vfs_path;
    std::string bg_day_path;
    std::string bg_night_path;
    std::vector<CatalogAssetEntry> assets;
};

struct SongSnapshotPinRequest {
    std::string owner_mod_id;
    std::string song_id;
    int32_t difficulty = 2;
    uint64_t run_id = 0;
    uint64_t scene_generation = 0;
    uint64_t chart_revision = 0;
};

struct CatalogPublishOptions {
    bool atomic_batch = true;
    bool verify_assets = true;
    bool stage_files = false;
    std::optional<uint64_t> expected_catalog_revision;
};

struct CatalogPublishItemReceipt {
    std::string song_id;
    std::string provider_mod_id;
    std::string asset_revision;
    std::string content_digest;
    uint64_t catalog_revision = 0;
    CatalogPublishStage stage = CatalogPublishStage::None;
    CatalogNativeApplyState native_state = CatalogNativeApplyState::NotApplicable;
    bool committed = false;
    bool idempotent_reuse = false;
    bool rejected = false;
    bool playable = false;
    std::string diagnostic_code;
    std::string error;
    std::vector<CatalogAssetEntry> assets;
};

struct CatalogPublishReceipt {
    uint64_t receipt_id = 0;
    std::string owner_mod_id;
    bool atomic_batch = true;
    bool ok = false;
    uint64_t previous_catalog_revision = 0;
    uint64_t catalog_revision = 0;
    CatalogPublishStage stage = CatalogPublishStage::None;
    CatalogNativeApplyState native_state = CatalogNativeApplyState::NotApplicable;
    bool playable = false;
    uint32_t committed_count = 0;
    uint32_t idempotent_count = 0;
    uint32_t failed_count = 0;
    uint32_t native_pending_count = 0;
    uint32_t native_applied_count = 0;
    uint32_t native_failed_count = 0;
    std::string diagnostic_code;
    std::string error;
    std::vector<CatalogPublishItemReceipt> items;
};

struct CatalogReclaimReport {
    uint32_t reclaimed_snapshots = 0;
    uint32_t reclaimed_dirs = 0;
    uint32_t reclaimed_index_buffers = 0;
    uint32_t deferred_pinned_snapshots = 0;
    uint64_t reclaimed_index_bytes = 0;
    uint64_t remaining_retired_index_bytes = 0;
};

struct LiveCatalogDiagnosticsSummary {
    uint64_t catalog_revision = 0;
    uint32_t active_custom_songs = 0;
    uint32_t active_custom_packs = 0;
    uint32_t pinned_snapshot_count = 0;
    uint32_t deferred_retired_count = 0;
    uint64_t retired_index_bytes = 0;
    uint32_t collision_count = 0;
    uint32_t index_swaps = 0;
    bool truncated = false;
    std::vector<CatalogPublishReceipt> recent_receipts;
};

/**
 * Narrow pure-virtual port for unified F08 read-only song resolution,
 * monotonic catalog revisions, and pinned gameplay resource leases (`live_catalog`).
 */
class ILiveCatalogPort {
public:
    static constexpr std::string_view kPortName = "ILiveCatalogPort";

    virtual ~ILiveCatalogPort() = default;

    [[nodiscard]] virtual uint64_t catalog_revision() const = 0;
    [[nodiscard]] virtual ResolvedSongSnapshot resolve_song_ref(const LogicalSongRef& ref) const = 0;
    [[nodiscard]] virtual std::optional<CatalogPublishReceipt> get_publish_receipt(uint64_t receipt_id) const = 0;

    virtual uint64_t pin_song_snapshot(const SongSnapshotPinRequest& req,
                                       ResolvedSongSnapshot* out_snapshot = nullptr) = 0;
    virtual bool release_song_snapshot(uint64_t pin_handle) = 0;
    [[nodiscard]] virtual bool is_path_pinned(std::string_view path) const = 0;
    virtual CatalogReclaimReport reclaim_retired_resources() = 0;
    [[nodiscard]] virtual LiveCatalogDiagnosticsSummary diagnostics_summary(size_t max_receipts = 8) const {
        (void)max_receipts;
        return {};
    }
};

} // namespace ark::runtime
