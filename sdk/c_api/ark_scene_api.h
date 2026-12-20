#ifndef ARK_SCENE_API_H
#define ARK_SCENE_API_H

/* AUTO-GENERATED from sdk/idl/scene.yaml via tools/sdk_idl.py (M8.6). */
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
 * Root zero selects main. Events describe logical changes, with no animation
 * timing guarantee. Mount slots home, song_select, pause, hud and results
 * require hud_overlay. Borrow only while the generation is live. Release
 * never destroys a node. Never delete a borrowed root.
 */

#define ARK_SCENE_API_MOD_ID "ark"
#define ARK_SCENE_API_NAME "scene"
#define ARK_SCENE_API_VERSION 0x00010000u

typedef enum ArkSceneStatusCode {
    ARK_SCENE_OK = 0,
    ARK_SCENE_INVALID_ARGUMENT = 1,
    ARK_SCENE_UNAUTHORIZED = 2,
    ARK_SCENE_WRONG_THREAD = 3,
    ARK_SCENE_UNAVAILABLE = 4,
    ARK_SCENE_DENIED = 5,
    ARK_SCENE_BUSY = 6,
    ARK_SCENE_UNSUPPORTED = 7,
    ARK_SCENE_STALE_REVISION = 8,
    ARK_SCENE_TOO_LATE = 9,
    ARK_SCENE_NOT_FOUND = 10,
    ARK_SCENE_REJECTED = 11
} ArkSceneStatusCode;

typedef enum ArkScenePhase {
    ARK_SCENE_ABSENT = 0,
    ARK_SCENE_ENTERED = 1,
    ARK_SCENE_POSTED = 2,
    ARK_SCENE_VISIBLE = 3,
    ARK_SCENE_READY = 4,
    ARK_SCENE_EXITED = 5
} ArkScenePhase;

typedef enum ArkSceneTransitionState {
    ARK_SCENE_NONE = 0,
    ARK_SCENE_PENDING = 1,
    ARK_SCENE_COMPLETED = 2,
    ARK_SCENE_CANCELLED = 3,
    ARK_SCENE_SUPERSEDED = 4
} ArkSceneTransitionState;

typedef enum ArkSceneFocusBlock {
    ARK_SCENE_FOCUS_NONE = 0,
    ARK_SCENE_FOCUS_UNKNOWN = 1,
    ARK_SCENE_BACKGROUND = 2,
    ARK_SCENE_PICKER = 3,
    ARK_SCENE_WEBVIEW = 4,
    ARK_SCENE_MODAL = 5,
    ARK_SCENE_LAYER = 6,
    ARK_SCENE_NOT_READY = 7
} ArkSceneFocusBlock;

typedef struct ArkSceneSnapshot {
    uint32_t struct_size;
    uint64_t sequence;
    uint64_t generation;
    uint64_t top_generation;
    uint64_t main_root;
    uint64_t top_root;
    uint64_t transition_id;
    uint64_t from_root;
    uint64_t to_root;
    uint32_t phase;
    uint32_t transition_state;
    uint32_t blocked;
    uint8_t ready;
    uint8_t interactive;
    uint8_t paused;
    char name[160];
    char top_name[160];
} ArkSceneSnapshot;

typedef struct ArkSceneMount {
    uint32_t struct_size;
    uint64_t token;
    uint64_t root;
    uint64_t generation;
} ArkSceneMount;

typedef void (*ArkSceneObserver)(const ArkSceneSnapshot* value, void* user_data);

typedef struct ArkSceneAPI {
    uint32_t api_version;
    uint32_t struct_size;

    int32_t (*get_current_scene)(const ArkModContext* ctx, ArkSceneSnapshot* out);
    int32_t (*is_scene_ready)(const ArkModContext* ctx, bool* out);
    int32_t (*is_scene_interactive)(const ArkModContext* ctx, bool* out);
    int32_t (*subscribe_scene_ready)(const ArkModContext* ctx, ArkSceneObserver cb, void* user_data, uint64_t* token);
    int32_t (*subscribe_transition_begin)(const ArkModContext* ctx, ArkSceneObserver cb, void* user_data, uint64_t* token);
    int32_t (*subscribe_transition_end)(const ArkModContext* ctx, ArkSceneObserver cb, void* user_data, uint64_t* token);
    int32_t (*get_scene_generation)(const ArkModContext* ctx, uint64_t root, uint64_t* generation);
    int32_t (*subscribe_interactivity_changed)(const ArkModContext* ctx, ArkSceneObserver cb, void* user_data, uint64_t* token);
    int32_t (*unsubscribe)(const ArkModContext* ctx, uint64_t token);
    int32_t (*resolve_mount)(const ArkModContext* ctx, const char* slot, ArkSceneMount* out);
    int32_t (*release_mount)(const ArkModContext* ctx, uint64_t token);
    int32_t (*subscribe_mount_lost)(const ArkModContext* ctx, ArkSceneObserver cb, void* user_data, uint64_t* token);
} ArkSceneAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_SCENE_API_H */
