#ifndef ARK_SONG_SELECT_API_H
#define ARK_SONG_SELECT_API_H

/* AUTO-GENERATED from sdk/idl/song_select.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Pass a live context on Main/GL. Initialize struct_size for inputs and outputs.
 * Strings are NUL terminated UTF-8. Callback arguments are borrowed until return.
 * Tokens belong to one activation and expire on unload.
 * Authenticated observers can read. Writes require song_select. Side and
 * difficulty -1 mean any. Start paging at revision=cursor=0 and return the
 * updated cursor unchanged. Initialize each caller-owned row size.
 * Launch difficulty is 0..4. Mode 0 only. Optional strings can be null.
 * Zero timeout defaults to 15000 ms. Overrides also require timeline_control
 * and offline mode. OK admits work. Poll until a terminal phase.
 * Too late never promises rollback. Unconfirmed does not authorize replay.
 */

#define ARK_SONG_SELECT_API_MOD_ID "ark"
#define ARK_SONG_SELECT_API_NAME "song_select"
#define ARK_SONG_SELECT_API_VERSION 0x00010000u

typedef enum ArkSongSelectStatusCode {
    ARK_SONG_SELECT_OK = 0,
    ARK_SONG_SELECT_INVALID_ARGUMENT = 1,
    ARK_SONG_SELECT_UNAUTHORIZED = 2,
    ARK_SONG_SELECT_WRONG_THREAD = 3,
    ARK_SONG_SELECT_UNAVAILABLE = 4,
    ARK_SONG_SELECT_DENIED = 5,
    ARK_SONG_SELECT_BUSY = 6,
    ARK_SONG_SELECT_UNSUPPORTED = 7,
    ARK_SONG_SELECT_STALE_REVISION = 8,
    ARK_SONG_SELECT_TOO_LATE = 9,
    ARK_SONG_SELECT_NOT_FOUND = 10,
    ARK_SONG_SELECT_REJECTED = 11
} ArkSongSelectStatusCode;

typedef enum ArkSongSelectSortKey {
    ARK_SONG_SELECT_DEFAULT = 0,
    ARK_SONG_SELECT_TITLE = 1,
    ARK_SONG_SELECT_ARTIST = 2,
    ARK_SONG_SELECT_RATING = 3,
    ARK_SONG_SELECT_DATE = 4,
    ARK_SONG_SELECT_SCORE = 5,
    ARK_SONG_SELECT_CLEAR_LAMP = 6
} ArkSongSelectSortKey;

typedef enum ArkSongLaunchPhase {
    ARK_SONG_SELECT_PREPARING = 0,
    ARK_SONG_SELECT_COMMITTED = 1,
    ARK_SONG_SELECT_AWAITING_CONFIRMATION = 2,
    ARK_SONG_SELECT_SUCCEEDED = 3,
    ARK_SONG_SELECT_FAILED = 4,
    ARK_SONG_SELECT_CANCELLED = 5,
    ARK_SONG_SELECT_TIMED_OUT = 6,
    ARK_SONG_SELECT_UNCONFIRMED = 7
} ArkSongLaunchPhase;

typedef struct ArkSongSelection {
    uint32_t struct_size;
    uint64_t scene_generation;
    uint64_t selection_seq;
    uint64_t catalog_revision;
    uint64_t model_revision;
    int32_t difficulty;
    int32_t partner_id;
    uint8_t active;
    uint8_t catalog_loaded;
    uint8_t programmatic;
    char song_id[129];
    char pack_id[129];
} ArkSongSelection;

typedef struct ArkSongSelectFilter {
    uint32_t struct_size;
    char pack_id[129];
    char query[256];
    int32_t side;
    int32_t min_rating;
    int32_t max_rating;
    int32_t difficulty;
    uint8_t custom_only;
    uint8_t cleared_only;
    uint8_t uncleared_only;
} ArkSongSelectFilter;

typedef struct ArkSongSelectSort {
    uint32_t struct_size;
    uint32_t key;
    uint8_t ascending;
} ArkSongSelectSort;

typedef struct ArkSelectionPage {
    uint32_t struct_size;
    uint64_t revision;
    uint64_t cursor;
    uint64_t total;
    uint32_t capacity;
    uint32_t count;
} ArkSelectionPage;

typedef struct ArkSongRow {
    uint32_t struct_size;
    char song_id[129];
    char pack_id[129];
    char title[256];
    char artist[256];
    char jacket[512];
    uint32_t difficulty_mask;
    int32_t best_score;
    uint8_t unlocked;
} ArkSongRow;

typedef struct ArkPackRow {
    uint32_t struct_size;
    char pack_id[129];
    char name[256];
    uint64_t visible_song_count;
    uint64_t cleared_song_count;
} ArkPackRow;

typedef struct ArkSongLaunchSpec {
    uint32_t struct_size;
    const char* song_id;
    int32_t difficulty;
    const char* provider;
    const char* asset_revision;
    const char* idempotency_key;
    uint64_t expected_catalog_revision;
    uint64_t expected_scene_generation;
    uint32_t timeout_ms;
    int32_t game_mode;
    uint8_t has_partner;
    int32_t partner_id;
    uint8_t has_scroll_speed;
    float scroll_speed;
    const char* aff_override;
    const char* title;
} ArkSongLaunchSpec;

typedef struct ArkSongLaunchStatus {
    uint32_t struct_size;
    uint64_t request_id;
    uint64_t run_id;
    uint64_t scene_generation;
    uint64_t game_generation;
    uint64_t source_generation;
    uint64_t catalog_revision;
    uint64_t asset_epoch;
    int32_t difficulty;
    uint32_t phase;
    uint8_t retryable;
    char song_id[129];
    char provider[129];
    char asset_revision[129];
    char diagnostic[128];
} ArkSongLaunchStatus;

typedef void (*ArkSelectionObserver)(const ArkSongSelection* value, void* user_data);

typedef struct ArkSongSelectAPI {
    uint32_t api_version;
    uint32_t struct_size;

    int32_t (*get_selection)(const ArkModContext* ctx, ArkSongSelection* out);
    int32_t (*select_song)(const ArkModContext* ctx, const char* song_id, int32_t difficulty, bool preview);
    int32_t (*select_pack)(const ArkModContext* ctx, const char* pack_id);
    int32_t (*set_difficulty)(const ArkModContext* ctx, int32_t difficulty);
    int32_t (*get_visible_songs)(const ArkModContext* ctx, ArkSelectionPage* page, ArkSongRow* rows);
    int32_t (*get_visible_packs)(const ArkModContext* ctx, ArkSelectionPage* page, ArkPackRow* rows);
    int32_t (*set_filter)(const ArkModContext* ctx, const ArkSongSelectFilter* filter);
    int32_t (*set_sort)(const ArkModContext* ctx, const ArkSongSelectSort* sort);
    int32_t (*subscribe_selection_changed)(const ArkModContext* ctx, ArkSelectionObserver cb, void* user_data, uint64_t* token);
    int32_t (*request_launch)(const ArkModContext* ctx, const ArkSongLaunchSpec* spec, uint64_t* request_id);
    int32_t (*cancel_launch)(const ArkModContext* ctx, uint64_t request_id);
    int32_t (*get_launch_status)(const ArkModContext* ctx, uint64_t request_id, ArkSongLaunchStatus* out);
    int32_t (*get_filter)(const ArkModContext* ctx, ArkSongSelectFilter* out);
    int32_t (*clear_filter)(const ArkModContext* ctx);
    int32_t (*get_sort)(const ArkModContext* ctx, ArkSongSelectSort* out);
    int32_t (*unsubscribe_selection_changed)(const ArkModContext* ctx, uint64_t token);
    int32_t (*clear_sort)(const ArkModContext* ctx);
    int32_t (*get_last_launch_id)(const ArkModContext* ctx, uint64_t* request_id);
} ArkSongSelectAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_SONG_SELECT_API_H */
