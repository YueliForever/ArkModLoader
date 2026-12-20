#ifndef ARK_LIVE_CATALOG_API_H
#define ARK_LIVE_CATALOG_API_H

/* AUTO-GENERATED from sdk/idl/live_catalog.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_LIVE_CATALOG_API_MOD_ID "ark"
#define ARK_LIVE_CATALOG_API_NAME "live_catalog"
#define ARK_LIVE_CATALOG_API_VERSION 0x00010003u
#define ARK_CATALOG_PUBLISH_FLAG_ATOMIC 0x0001u
#define ARK_CATALOG_PUBLISH_FLAG_VERIFY_ASSETS 0x0002u
#define ARK_CATALOG_PUBLISH_FLAG_STAGE_FILES 0x0004u

typedef enum ArkCatalogStatusCode {
    ARK_CATALOG_OK = 0,
    ARK_CATALOG_PENDING = 1,
    ARK_CATALOG_IDEMPOTENT = 2,
    ARK_CATALOG_ERR_INVALID_ARG = -1,
    ARK_CATALOG_ERR_NOT_FOUND = -2,
    ARK_CATALOG_ERR_CONFLICT = -3,
    ARK_CATALOG_ERR_COLLISION = -4,
    ARK_CATALOG_ERR_STALE_REVISION = -5,
    ARK_CATALOG_ERR_UNAUTHORIZED = -6,
    ARK_CATALOG_ERR_UNAVAILABLE = -7,
    ARK_CATALOG_ERR_PREFLIGHT = -8,
    ARK_CATALOG_ERR_STAGE_FAILED = -9,
    ARK_CATALOG_ERR_NATIVE_FAILED = -10
} ArkCatalogStatusCode;

typedef enum ArkCatalogSongOrigin {
    ARK_CATALOG_ORIGIN_UNKNOWN = 0,
    ARK_CATALOG_ORIGIN_OFFICIAL = 1,
    ARK_CATALOG_ORIGIN_CUSTOM = 2
} ArkCatalogSongOrigin;

typedef enum ArkCatalogNativeApplyState {
    ARK_CATALOG_NATIVE_NOT_APPLICABLE = 0,
    ARK_CATALOG_NATIVE_PENDING = 1,
    ARK_CATALOG_NATIVE_APPLIED = 2,
    ARK_CATALOG_NATIVE_FAILED = 3
} ArkCatalogNativeApplyState;

typedef enum ArkCatalogPublishStage {
    ARK_CATALOG_STAGE_NONE = 0,
    ARK_CATALOG_STAGE_PARSED = 1,
    ARK_CATALOG_STAGE_PREFLIGHT_FAILED = 2,
    ARK_CATALOG_STAGE_STAGED = 3,
    ARK_CATALOG_STAGE_COMMITTED = 4,
    ARK_CATALOG_STAGE_NATIVE_PENDING = 5,
    ARK_CATALOG_STAGE_NATIVE_APPLIED = 6,
    ARK_CATALOG_STAGE_NATIVE_FAILED = 7,
    ARK_CATALOG_STAGE_ROLLED_BACK = 8
} ArkCatalogPublishStage;

typedef struct ArkLivePackSpec {
    const char* pack_id;
    const char* pack_json;
    const char* after_pack_id;
    const char* before_pack_id;
} ArkLivePackSpec;

typedef struct ArkLiveSongSpec {
    const char* song_id;
    const char* pack_id;
    const char* song_json;
    const char* directory;
    const char* aff_filename;
    const char* jacket_filename;
    const char* small_jacket_filename;
    const char* audio_filename;
    const char* background_filename;
    const char* revision;
    int32_t rating_class;
    uint32_t declared_class_mask;
} ArkLiveSongSpec;

typedef struct ArkLiveCatalogStatus {
    int32_t hooks_installed;
    int32_t file_utils_hooked;
    int32_t catalogue_ready;
    int32_t has_active_list_view;
    uint32_t active_custom_songs;
    uint32_t active_custom_packs;
    uint32_t live_song_count;
    uint32_t live_pack_count;
    uint64_t retired_index_bytes;
    uint32_t collision_count;
} ArkLiveCatalogStatus;

typedef int32_t (*ArkCustomFavoriteClickFn)(const char* song_id, const char* pack_id, void* cell_ptr, int32_t is_active, void* user_data);
typedef void (*ArkCustomCellUpdateFn)(const char* song_id, int32_t rating_class, void* cell_ptr, void* user_data);
typedef void (*ArkCollisionNoticeFn)(const char* const* collided_ids, size_t count, const char* summary_utf8, void* user_data);

typedef struct ArkSongRef {
    uint32_t struct_size;
    int32_t difficulty;
    uint32_t flags;
    uint32_t reserved;
    char song_id[128];
    char provider_mod_id[128];
    char asset_revision[64];
} ArkSongRef;

typedef struct ArkResolvedSong {
    uint32_t struct_size;
    int32_t found;
    uint64_t catalog_revision;
    uint64_t asset_epoch;
    uint32_t origin;
    uint32_t native_state;
    int32_t playable;
    int32_t deactivated;
    int32_t difficulty;
    int32_t rating_class;
    uint32_t declared_class_mask;
    uint32_t pinned_count;
    char song_id[128];
    char provider_mod_id[128];
    char pack_id[128];
    char asset_revision[64];
    char content_digest[64];
    char directory[512];
    char aff_path[512];
    char audio_path[512];
    char preview_audio_path[512];
    char jacket_path[512];
    char small_jacket_path[512];
    char background_path[512];
    char native_diagnostic[128];
} ArkResolvedSong;

typedef struct ArkLiveSongSpecV2 {
    uint32_t struct_size;
    uint32_t flags;
    const ArkLiveSongSpec* base;
    const char* preview_audio_filename;
    const char* bg_day_filename;
    const char* bg_night_filename;
    int32_t keep_local_scores;
    uint32_t reserved;
} ArkLiveSongSpecV2;

typedef struct ArkCatalogPublishBatchRequest {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t expected_catalog_revision;
    const char* owner_mod_id;
    const ArkLiveSongSpecV2* specs;
    size_t spec_count;
} ArkCatalogPublishBatchRequest;

typedef struct ArkCatalogPublishReceipt {
    uint32_t struct_size;
    uint32_t stage;
    uint64_t receipt_id;
    uint64_t previous_catalog_revision;
    uint64_t catalog_revision;
    uint32_t native_state;
    uint32_t committed_count;
    uint32_t idempotent_count;
    uint32_t failed_count;
    uint32_t native_pending_count;
    uint32_t native_applied_count;
    uint32_t native_failed_count;
    int32_t ok;
    int32_t playable;
    int32_t atomic_batch;
    uint32_t reserved;
    char diagnostic_code[64];
    char error[256];
} ArkCatalogPublishReceipt;

typedef struct ArkCatalogRevisionEvent {
    uint32_t struct_size;
    uint32_t reserved;
    uint64_t catalog_revision;
    uint32_t song_count;
    uint32_t pack_count;
    int32_t metadata_changed;
    int32_t covers_changed;
    int32_t assets_changed;
    int32_t song_select_changed;
    char first_song_id[128];
    char first_asset_revision[64];
} ArkCatalogRevisionEvent;

typedef struct ArkSongPinRequest {
    uint32_t struct_size;
    int32_t difficulty;
    uint64_t run_id;
    uint64_t scene_generation;
    uint64_t chart_revision;
    char owner_mod_id[128];
    char song_id[128];
} ArkSongPinRequest;

typedef struct ArkCatalogReclaimReport {
    uint32_t struct_size;
    uint32_t reclaimed_snapshots;
    uint32_t reclaimed_dirs;
    uint32_t reclaimed_index_buffers;
    uint32_t deferred_pinned_snapshots;
    uint32_t reserved;
    uint64_t reclaimed_index_bytes;
    uint64_t remaining_retired_index_bytes;
} ArkCatalogReclaimReport;

typedef void (*ArkCatalogRevisionCallbackFn)(const ArkCatalogRevisionEvent* event, void* user_data);

typedef struct ArkLiveCatalogAPI {
    uint32_t api_version;
    uint32_t struct_size;

    void (*get_status)(ArkLiveCatalogStatus* out_status);
    int32_t (*hot_register_pack)(const char* owner_mod_id, const ArkLivePackSpec* spec, char* out_err, size_t out_err_cap);
    int32_t (*hot_register_song)(const char* owner_mod_id, const ArkLiveSongSpec* spec, char* out_err, size_t out_err_cap);
    int32_t (*hot_unregister_song)(const char* song_id, char* out_err, size_t out_err_cap);
    int32_t (*refresh_song_list)(void);
    size_t (*check_and_purge_collisions)(const char* const* candidate_ids, size_t count, char* out_summary, size_t out_summary_cap);
    uint64_t (*on_custom_favorite_click)(const char* owner_mod_id, ArkCustomFavoriteClickFn cb, void* user_data, int32_t priority);
    int32_t (*unregister_favorite_click)(uint64_t handle);
    uint64_t (*on_custom_cell_update)(const char* owner_mod_id, ArkCustomCellUpdateFn cb, void* user_data, int32_t priority);
    int32_t (*unregister_cell_update)(uint64_t handle);
    uint64_t (*on_collision_notice)(const char* owner_mod_id, ArkCollisionNoticeFn cb, void* user_data);
    int32_t (*unregister_collision_notice)(uint64_t handle);
    void (*unregister_mod)(const char* owner_mod_id);
    size_t (*hot_register_songs_batch)(const char* owner_mod_id, const ArkLiveSongSpec* specs, size_t count, char* out_first_err, size_t out_first_err_cap);
    size_t (*hot_unregister_songs_batch)(const char* const* song_ids, size_t count, char* out_first_err, size_t out_first_err_cap);
    int32_t (*hot_unregister_pack)(const char* owner_mod_id, const char* pack_id, int32_t cascade_songs, char* out_err, size_t out_err_cap);
    int32_t (*hot_update_pack)(const char* owner_mod_id, const ArkLivePackSpec* spec, const char* cover_path, const char* custom_category, char* out_err, size_t out_err_cap);
    int32_t (*move_custom_song)(const char* owner_mod_id, const char* song_id, const char* target_pack_id, char* out_err, size_t out_err_cap);
    int32_t (*set_pack_cover)(const char* owner_mod_id, const char* pack_id, const char* host_image_path, char* out_err, size_t out_err_cap);
    uint64_t (*get_catalog_revision)(void);
    int32_t (*resolve_song_ref)(const ArkSongRef* ref, ArkResolvedSong* out_resolved);
    int32_t (*publish_songs_batch_v2)(const ArkCatalogPublishBatchRequest* req, ArkCatalogPublishReceipt* out_receipt);
    int32_t (*get_publish_receipt)(uint64_t receipt_id, ArkCatalogPublishReceipt* out_receipt);
    uint64_t (*subscribe_catalog_changed)(const char* owner_mod_id, ArkCatalogRevisionCallbackFn cb, void* user_data);
    int32_t (*unsubscribe_catalog_changed)(uint64_t handle);
    int32_t (*pin_song_snapshot)(const ArkSongPinRequest* req, uint64_t* out_pin_handle, ArkResolvedSong* out_resolved);
    int32_t (*release_song_snapshot)(uint64_t pin_handle);
    int32_t (*reclaim_retired_resources)(ArkCatalogReclaimReport* out_report);
} ArkLiveCatalogAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_LIVE_CATALOG_API_H */
