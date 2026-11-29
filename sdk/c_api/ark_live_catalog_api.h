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
#define ARK_LIVE_CATALOG_API_VERSION 0x00010002u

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
} ArkLiveCatalogAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_LIVE_CATALOG_API_H */
