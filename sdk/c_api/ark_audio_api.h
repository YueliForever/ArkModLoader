#ifndef ARK_AUDIO_API_H
#define ARK_AUDIO_API_H

/* AUTO-GENERATED from sdk/idl/audio.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Independent Audio domain ModBus service (`"ark"`, `"audio"`), exported directly
 * by the `audio` kernel module.
 * Discovered via `host->import_mod_api("ark", "audio", ARK_AUDIO_API_VERSION, &exp)`.
 * Provides read-only source/rate/scope introspection, authorized BGM/song playback
 * control, SFX commands & resolvers, bounded async waveform extraction with cancel/status,
 * and main-thread audio state change subscriptions. Never exposes FMOD handles or C++ types.
 */

#define ARK_AUDIO_API_MOD_ID "ark"
#define ARK_AUDIO_API_NAME "audio"
#define ARK_AUDIO_API_VERSION 0x00010001u
#define ARK_AUDIO_BGM_FLAG_LOOP 0x0001u
#define ARK_AUDIO_RATE_FLAG_PITCH_PRESERVE 0x0001u
#define ARK_AUDIO_RATE_FLAG_ALLOW_DEGRADE 0x0002u
#define ARK_AUDIO_RATE_FLAG_SYNC_NOW 0x0004u
#define ARK_AUDIO_WAVEFORM_FLAG_RMS 0x0001u

typedef enum ArkAudioStatusCode {
    ARK_AUDIO_OK = 0,
    ARK_AUDIO_DEGRADED = 1,
    ARK_AUDIO_PENDING = 2,
    ARK_AUDIO_ERR_INVALID_ARG = -1,
    ARK_AUDIO_ERR_UNAUTHORIZED = -2,
    ARK_AUDIO_ERR_PERMISSION_DENIED = -3,
    ARK_AUDIO_ERR_UNAVAILABLE = -4,
    ARK_AUDIO_ERR_NOT_OFFLINE = -5,
    ARK_AUDIO_ERR_CONFLICT = -6,
    ARK_AUDIO_ERR_STALE_GENERATION = -7,
    ARK_AUDIO_ERR_NOT_FOUND = -8,
    ARK_AUDIO_ERR_FAILED = -9,
    ARK_AUDIO_ERR_CANCELLED = -10,
    ARK_AUDIO_ERR_TIMED_OUT = -11,
    ARK_AUDIO_ERR_BUFFER_TOO_SMALL = -12,
    ARK_AUDIO_ERR_WRONG_THREAD = -13,
    ARK_AUDIO_ERR_QUEUE_FULL = -14,
    ARK_AUDIO_ERR_INTERRUPTED = -15
} ArkAudioStatusCode;

typedef enum ArkAudioScope {
    ARK_AUDIO_SCOPE_UNKNOWN = 0,
    ARK_AUDIO_SCOPE_MENU_BGM = 1,
    ARK_AUDIO_SCOPE_GAMEPLAY_SONG = 2,
    ARK_AUDIO_SCOPE_PREVIEW = 3,
    ARK_AUDIO_SCOPE_UI_SFX = 4
} ArkAudioScope;

typedef enum ArkAudioStateEventKind {
    ARK_AUDIO_EVENT_NONE = 0,
    ARK_AUDIO_EVENT_SOURCE_CHANGED = 1,
    ARK_AUDIO_EVENT_CHANNEL_REBUILT = 2,
    ARK_AUDIO_EVENT_INTERRUPTED = 3,
    ARK_AUDIO_EVENT_RECOVERED = 4,
    ARK_AUDIO_EVENT_RATE_CHANGED = 5,
    ARK_AUDIO_EVENT_DEGRADED = 6,
    ARK_AUDIO_EVENT_CONTROL_CHANGED = 7
} ArkAudioStateEventKind;

typedef enum ArkAudioBgmOp {
    ARK_AUDIO_BGM_LOAD = 0,
    ARK_AUDIO_BGM_PLAY = 1,
    ARK_AUDIO_BGM_PAUSE = 2,
    ARK_AUDIO_BGM_RESUME = 3,
    ARK_AUDIO_BGM_UNLOAD = 4,
    ARK_AUDIO_BGM_SEEK = 5,
    ARK_AUDIO_BGM_SET_VOLUME = 6,
    ARK_AUDIO_BGM_GET_POSITION = 7
} ArkAudioBgmOp;

typedef enum ArkAudioSfxOp {
    ARK_AUDIO_SFX_UI_ID = 0,
    ARK_AUDIO_SFX_PRELOAD_FILE = 1,
    ARK_AUDIO_SFX_PLAY_FILE = 2,
    ARK_AUDIO_SFX_STOP_FILE = 3,
    ARK_AUDIO_SFX_SET_FILE_VOLUME = 4
} ArkAudioSfxOp;

typedef enum ArkAudioWaveformState {
    ARK_AUDIO_WAVEFORM_UNKNOWN = 0,
    ARK_AUDIO_WAVEFORM_QUEUED = 1,
    ARK_AUDIO_WAVEFORM_DECODING = 2,
    ARK_AUDIO_WAVEFORM_SUCCEEDED = 3,
    ARK_AUDIO_WAVEFORM_FAILED = 4,
    ARK_AUDIO_WAVEFORM_CANCELLED = 5,
    ARK_AUDIO_WAVEFORM_TIMED_OUT = 6
} ArkAudioWaveformState;

typedef struct ArkAudioStatus {
    uint32_t struct_size;
    uint32_t scope;
    uint64_t source_generation;
    int64_t monotonic_ms;
    int32_t position_ms;
    int32_t length_ms;
    int32_t active_bgm_channel;
    uint32_t mixer_resume_swallowed;
    uint8_t backend_ready;
    uint8_t provider_ready;
    uint8_t channel_resolved;
    uint8_t interrupted;
    uint8_t playing;
    uint8_t paused;
    uint8_t bgm_control_busy;
    uint8_t bgm_control_owned;
    uint8_t song_control_busy;
    uint8_t song_control_owned;
    uint8_t _pad0[6];
} ArkAudioStatus;

typedef struct ArkAudioRateStatus {
    uint32_t struct_size;
    uint32_t pitch_dsp_stages;
    uint64_t source_generation;
    uint64_t write_version;
    float requested_rate;
    float applied_rate;
    float measured_rate;
    float source_rate;
    uint8_t has_applied_rate;
    uint8_t has_measured_rate;
    uint8_t source_override;
    uint8_t pitch_preserve;
    uint8_t fallback_active;
    uint8_t interrupted;
    uint8_t channel_resolved;
    uint8_t _pad0;
    char diagnostic_code[64];
} ArkAudioRateStatus;

typedef struct ArkAudioBgmCommand {
    uint32_t struct_size;
    uint32_t op;
    int32_t channel;
    int32_t position_ms;
    float volume;
    uint32_t flags;
    const char* path;
    size_t path_len;
} ArkAudioBgmCommand;

typedef struct ArkAudioBgmReceipt {
    uint32_t struct_size;
    int32_t status_code;
    uint64_t source_generation;
    int32_t position_ms;
    int32_t length_ms;
    uint8_t paused;
    uint8_t playing;
    uint8_t _pad0[6];
} ArkAudioBgmReceipt;

typedef struct ArkAudioRateRequest {
    uint32_t struct_size;
    uint32_t flags;
    float rate;
    uint32_t _pad0;
    uint64_t expected_source_generation;
} ArkAudioRateRequest;

typedef struct ArkAudioSfxCommand {
    uint32_t struct_size;
    uint32_t op;
    int32_t sfx_id;
    float volume;
    uint8_t loop;
    uint8_t _pad0[7];
    const char* path;
    size_t path_len;
} ArkAudioSfxCommand;

typedef struct ArkAudioSourceOverrideSpec {
    uint32_t struct_size;
    int32_t difficulty;
    float rate;
    uint32_t _pad0;
    const char* song_id;
    size_t song_id_len;
    const char* host_audio_path;
    size_t host_audio_path_len;
} ArkAudioSourceOverrideSpec;

typedef struct ArkAudioWaveformRequest {
    uint32_t struct_size;
    uint32_t flags;
    int32_t difficulty;
    int32_t bins;
    int32_t start_ms;
    int32_t end_ms;
    uint32_t timeout_ms;
    uint32_t _pad0;
    const char* song_id;
    size_t song_id_len;
    const char* explicit_path;
    size_t explicit_path_len;
    const char* cache_key_hint;
    size_t cache_key_hint_len;
} ArkAudioWaveformRequest;

typedef struct ArkAudioWaveformResult {
    uint32_t struct_size;
    uint32_t state;
    uint64_t request_id;
    int32_t status_code;
    int32_t duration_ms;
    int32_t sample_rate;
    int32_t channels;
    uint8_t ok;
    uint8_t cache_hit;
    uint8_t _pad0[6];
    const float* bins;
    size_t bin_count;
    char error[128];
} ArkAudioWaveformResult;

typedef struct ArkAudioWaveformStatus {
    uint32_t struct_size;
    uint32_t state;
    uint64_t request_id;
    int32_t status_code;
    int32_t duration_ms;
    uint8_t ok;
    uint8_t cache_hit;
    uint8_t terminal;
    uint8_t _pad0[5];
    char error[128];
} ArkAudioWaveformStatus;

typedef struct ArkAudioStateEvent {
    uint32_t struct_size;
    uint32_t event_kind;
    uint64_t sequence;
    uint64_t source_generation;
    int64_t monotonic_ms;
    uint32_t scope;
    uint32_t _pad0;
    float applied_rate;
    float measured_rate;
    uint8_t has_measured_rate;
    uint8_t interrupted;
    uint8_t fallback_active;
    uint8_t channel_resolved;
    uint8_t _pad1[4];
    char diagnostic_code[64];
} ArkAudioStateEvent;

typedef bool (*ArkAudioSfxResolverFn)(const char* raw_path, size_t raw_path_len, char* out_path, size_t out_cap, size_t* out_len, void* user_data);
typedef void (*ArkAudioWaveformCallback)(const ArkAudioWaveformResult* result, void* user_data);
typedef void (*ArkAudioStateCallback)(const ArkAudioStateEvent* event, void* user_data);

typedef struct ArkAudioAPI {
    uint32_t api_version;
    uint32_t struct_size;

    int32_t (*get_status)(const ArkModContext* ctx, ArkAudioStatus* out_status);
    int32_t (*get_rate_status)(const ArkModContext* ctx, ArkAudioRateStatus* out_status);
    int32_t (*acquire_bgm_control)(const ArkModContext* ctx, uint32_t flags);
    int32_t (*release_bgm_control)(const ArkModContext* ctx);
    int32_t (*control_bgm)(const ArkModContext* ctx, const ArkAudioBgmCommand* cmd, ArkAudioBgmReceipt* out_receipt);
    int32_t (*set_song_rate_policy)(const ArkModContext* ctx, const ArkAudioRateRequest* req, ArkAudioRateStatus* out_status);
    int32_t (*play_sfx)(const ArkModContext* ctx, const ArkAudioSfxCommand* cmd);
    int32_t (*register_bgm_source_override)(const ArkModContext* ctx, const ArkAudioSourceOverrideSpec* spec);
    int32_t (*clear_bgm_source_override)(const ArkModContext* ctx, const char* song_id, size_t song_id_len, int32_t difficulty);
    int32_t (*register_sfx_resolver)(const ArkModContext* ctx, ArkAudioSfxResolverFn cb, void* user_data, int32_t priority, uint64_t* out_handle);
    int32_t (*unregister_sfx_resolver)(const ArkModContext* ctx, uint64_t handle);
    int32_t (*request_waveform)(const ArkModContext* ctx, const ArkAudioWaveformRequest* req, ArkAudioWaveformCallback cb, void* user_data, uint64_t* out_request_id);
    int32_t (*cancel_waveform)(const ArkModContext* ctx, uint64_t request_id);
    int32_t (*get_waveform_status)(const ArkModContext* ctx, uint64_t request_id, ArkAudioWaveformStatus* out_status);
    int32_t (*subscribe_audio_state)(const ArkModContext* ctx, ArkAudioStateCallback cb, void* user_data, uint64_t* out_handle);
    int32_t (*unsubscribe_audio_state)(const ArkModContext* ctx, uint64_t handle);
    int32_t (*acquire_bgm_fft)(const ArkModContext* ctx, uint64_t* out_lease_id);
    int32_t (*release_bgm_fft)(const ArkModContext* ctx, uint64_t lease_id);
    int32_t (*sample_bgm_fft_band)(const ArkModContext* ctx, int32_t band_min, int32_t band_max, float* out_amp);
    int32_t (*get_bgm_dsp_time_ms)(const ArkModContext* ctx, double* out_time_ms);
} ArkAudioAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_AUDIO_API_H */
