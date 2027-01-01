# ArkModLoader Dual SDK API Reference (Lua + C-ABI)

> **Auto-generated** from the single-source contract IDL (`sdk/idl/*.yaml`) via `python tools/sdk_idl.py` (M8.6).
> Runtime reflection is also available directly inside Lua via `ark.registry.api_metadata([namespace], [stability])`.
> For Lua ↔ C-ABI parity coverage, see [`docs/SDK_PARITY_REPORT.md`](SDK_PARITY_REPORT.md); for Lua stability guarantees, see [`ADR-003`](adr/ADR-003-lua-api-stability-policy.md).

- **C-ABI Version**: `v2.2` (frozen) — `40` versioned tables, `746` C functions
- **Lua SDK**: `50` namespaces (including root `ark`), `960` functions (`827` stable / `133` experimental / `0` deprecated), `17` root constants

## C-ABI Tables (`sdk/c_api/`)

| Table | Header | ModBus ID | Version | Methods |
|---|---|---|---|---:|
| `ArkShadowVTableAPI` | [`ark_api.h`](../sdk/c_api/ark_api.h) | `ark:shadow_vtable` | `1.2` | 6 |
| `ArkHostAPI` | [`ark_api.h`](../sdk/c_api/ark_api.h) | `core` | `2.2` | 18 |
| `ArkDispatchAPI` | [`ark_api.h`](../sdk/c_api/ark_api.h) | `ark:dispatch` | `1.0` | 3 |
| `ArkEventV2API` | [`ark_api.h`](../sdk/c_api/ark_api.h) | `ark:event_v2` | `1.0` | 3 |
| `ArkHostVfsAPI` | [`ark_host_vfs_api.h`](../sdk/c_api/ark_host_vfs_api.h) | `ark:vfs` | `1.2` | 11 |
| `ArkHostLifecycleAPI` | [`ark_host_lifecycle_api.h`](../sdk/c_api/ark_host_lifecycle_api.h) | `ark:lifecycle` | `1.1` | 9 |
| `ArkHostHookAPI` | [`ark_host_hook_api.h`](../sdk/c_api/ark_host_hook_api.h) | `ark:hook` | `1.1` | 16 |
| `ArkHostBindingAPI` | [`ark_host_binding_api.h`](../sdk/c_api/ark_host_binding_api.h) | `ark:binding` | `1.1` | 8 |
| `ArkHostBindingMetaAPI` | [`ark_host_binding_meta_api.h`](../sdk/c_api/ark_host_binding_meta_api.h) | `ark:binding_meta` | `1.0` | 2 |
| `ArkHostLuaBridgeAPI` | [`ark_host_lua_bridge_api.h`](../sdk/c_api/ark_host_lua_bridge_api.h) | `ark:lua_bridge` | `1.0` | 19 |
| `ArkHostJsonAPI` | [`ark_host_json_api.h`](../sdk/c_api/ark_host_json_api.h) | `ark:json` | `1.0` | 12 |
| `ArkCapabilitiesAPI` | [`ark_capabilities_api.h`](../sdk/c_api/ark_capabilities_api.h) | `ark:capabilities` | `1.0` | 8 |
| `ArkAudioAPI` | [`ark_audio_api.h`](../sdk/c_api/ark_audio_api.h) | `ark:audio` | `1.1` | 20 |
| `ArkTimingAPI` | [`ark_timing_api.h`](../sdk/c_api/ark_timing_api.h) | `ark:timing` | `1.0` | 12 |
| `ArkGameplayAPI` | [`ark_gameplay_api.h`](../sdk/c_api/ark_gameplay_api.h) | `ark:gameplay` | `1.6` | 32 |
| `ArkGameplayVisualsAPI` | [`ark_gameplay_visuals_api.h`](../sdk/c_api/ark_gameplay_visuals_api.h) | `ark:gameplay_visuals` | `1.2` | 21 |
| `ArkNoteGroupRenderAPI` | [`ark_note_group_render_api.h`](../sdk/c_api/ark_note_group_render_api.h) | `ark:note_group_render` | `1.1` | 9 |
| `ArkSceneAPI` | [`ark_scene_api.h`](../sdk/c_api/ark_scene_api.h) | `ark:scene` | `1.0` | 12 |
| `ArkSongSelectAPI` | [`ark_song_select_api.h`](../sdk/c_api/ark_song_select_api.h) | `ark:song_select` | `1.0` | 18 |
| `ArkGeometryAPI` | [`ark_geometry_api.h`](../sdk/c_api/ark_geometry_api.h) | `ark:geometry` | `1.1` | 21 |
| `ArkChartPipelineAPI` | [`ark_chart_pipeline_api.h`](../sdk/c_api/ark_chart_pipeline_api.h) | `ark:chart_pipeline` | `1.4` | 29 |
| `ArkLiveCatalogAPI` | [`ark_live_catalog_api.h`](../sdk/c_api/ark_live_catalog_api.h) | `ark:live_catalog` | `1.3` | 28 |
| `ArkInputPipelineAPI` | [`ark_input_pipeline_api.h`](../sdk/c_api/ark_input_pipeline_api.h) | `ark:input_pipeline` | `1.3` | 20 |
| `ArkInputJudgeExtAPI` | [`ark_input_judge_ext_api.h`](../sdk/c_api/ark_input_judge_ext_api.h) | `ark:input_judge_ext` | `1.0` | 10 |
| `ArkUiTreeAPI` | [`ark_ui_tree_api.h`](../sdk/c_api/ark_ui_tree_api.h) | `ark:ui_tree` | `1.8` | 80 |
| `ArkGraphicsMediaAPI` | [`ark_graphics_media_api.h`](../sdk/c_api/ark_graphics_media_api.h) | `ark:graphics_media` | `1.1` | 25 |
| `ArkGraphicsPostAPI` | [`ark_graphics_post_api.h`](../sdk/c_api/ark_graphics_post_api.h) | `ark:graphics_post` | `1.3` | 30 |
| `ArkPlatformBridgeAPI` | [`ark_platform_bridge_api.h`](../sdk/c_api/ark_platform_bridge_api.h) | `ark:platform_bridge` | `1.7` | 28 |
| `ArkWebViewAPI` | [`ark_webview_api.h`](../sdk/c_api/ark_webview_api.h) | `ark:webview` | `1.1` | 12 |
| `ArkI18nThemeAPI` | [`ark_i18n_theme_api.h`](../sdk/c_api/ark_i18n_theme_api.h) | `ark:i18n_theme` | `1.0` | 11 |
| `ArkRuntimeServicesAPI` | [`ark_runtime_services_api.h`](../sdk/c_api/ark_runtime_services_api.h) | `ark:runtime_services` | `1.12` | 68 |
| `ArkLiveArtAPI` | [`ark_live_art_api.h`](../sdk/c_api/ark_live_art_api.h) | `ark:live_art` | `1.3` | 22 |
| `ArkPartnerSkillAPI` | [`ark_partner_api.h`](../sdk/c_api/ark_partner_api.h) | `ark:partners` | `1.2` | 38 |
| `ArkStoryVnAPI` | [`ark_story_vn_api.h`](../sdk/c_api/ark_story_vn_api.h) | `ark:story_vn` | `1.1` | 12 |
| `ArkModesAPI` | [`ark_modes_api.h`](../sdk/c_api/ark_modes_api.h) | `ark:modes` | `1.0` | 16 |
| `ArkReplayAPI` | [`ark_replay_api.h`](../sdk/c_api/ark_replay_api.h) | `ark:replay` | `1.0` | 18 |
| `ArkNetAPI` | [`ark_net_api.h`](../sdk/c_api/ark_net_api.h) | `ark:net` | `1.0` | 12 |
| `ArkDiagnosticsAPI` | [`ark_diagnostics_api.h`](../sdk/c_api/ark_diagnostics_api.h) | `ark:diagnostics` | `1.1` | 9 |
| `ArkUpdaterAPI` | [`ark_updater_api.h`](../sdk/c_api/ark_updater_api.h) | `ark:updater` | `1.0` | 7 |
| `ArkScenecontrolAPI` | [`ark_scenecontrol_api.h`](../sdk/c_api/ark_scenecontrol_api.h) | `ark:scenecontrol` | `1.0` | 11 |

## Domain Event Catalog (`sdk/idl/*.yaml`)

| Event ID | Domain | Frequency | Thread | C++ Type | C ModBus Struct / Topic | Lua Hook |
|---|---|---|---|---|---|---|
| `pre_frame` | `core` | `frame_hot` | `main_gl` | `PreFrameEvent` | - | - |
| `post_frame` | `core` | `frame_hot` | `main_gl` | `PostFrameEvent` | - | - |
| `gl_ready` | `core` | `lifecycle` | `main_gl` | - | - | `ark.events.on_gl_ready` |
| `scene_pre_init` | `core` | `lifecycle` | `main_gl` | `ScenePreInitEvent` | - | - |
| `scene_init` | `core` | `lifecycle` | `main_gl` | `SceneInitEvent` | - | `ark.events.on_scene_init` |
| `scene_enter` | `core` | `lifecycle` | `main_gl` | `SceneEnterEvent` | - | `ark.events.on_scene_enter` |
| `post_scene_enter` | `core` | `lifecycle` | `main_gl` | `PostSceneEnterEvent` | - | - |
| `scene_exit_pre` | `core` | `lifecycle` | `main_gl` | `SceneExitPreEvent` | - | - |
| `scene_exit` | `core` | `lifecycle` | `main_gl` | `SceneExitEvent` | - | `ark.events.on_scene_exit` |
| `frame_tick` | `core` | `frame_hot` | `main_gl` | `FrameTickEvent` | - | `ark.events.on_frame` |
| `sandbox_changed` | `core` | `lifecycle` | `any` | `SandboxChangedEvent` | `ArkSandboxChangedEvent` (`ARK_EVENT_TOPIC_SANDBOX_CHANGED`) | - |
| `network_mode_changed` | `core` | `lifecycle` | `any` | `NetworkModeChangedEvent` | - | - |
| `mod_unloaded` | `core` | `lifecycle` | `main_gl` | `ModUnloadEvent` | `ArkModUnloadedEvent` (`ARK_EVENT_TOPIC_MOD_UNLOADED`) | - |
| `gameplay_active_enter` | `gameplay` | `lifecycle` | `main_gl` | - | `ArkGameplayActiveSceneEvent` (`ARK_GAMEPLAY_TOPIC_ACTIVE_ENTER`) | - |
| `gameplay_active_exit` | `gameplay` | `lifecycle` | `main_gl` | - | `ArkGameplayActiveSceneEvent` (`ARK_GAMEPLAY_TOPIC_ACTIVE_EXIT`) | - |
| `chart_ready` | `gameplay` | `lifecycle` | `main_gl` | `ChartReadyEvent` | `ArkGameplayChartReadyEvent` (`ARK_GAMEPLAY_TOPIC_CHART_READY`) | - |
| `gameplay_frame` | `gameplay` | `frame_hot` | `main_gl` | `GameplayFrameEvent` | `ArkGameplayFrameEvent` (`ARK_GAMEPLAY_TOPIC_FRAME`) | - |
| `note_judged` | `gameplay` | `high` | `main_gl` | `NoteJudgedBusEvent` | `ArkGameplayNoteJudgedEvent` (`ARK_GAMEPLAY_TOPIC_NOTE_JUDGED`) | `ark.events.on_note_judged` |
| `touch_sample` | `gameplay` | `frame_hot` | `main_gl` | `TouchSampleEvent` | `ArkGameplayTouchSampleEvent` (`ARK_GAMEPLAY_TOPIC_TOUCH_SAMPLE`) | - |
| `gameplay_exit` | `gameplay` | `lifecycle` | `main_gl` | `GameplayExitEvent` | `ArkGameplayExitEvent` (`ARK_GAMEPLAY_TOPIC_EXIT`) | - |
| `gameplay_settle` | `gameplay` | `lifecycle` | `main_gl` | `SettleGameplayEvent` | `ArkGameplaySettleEvent` (`ARK_GAMEPLAY_TOPIC_SETTLE`) | - |
| `anomaly_event` | `gameplay` | `high` | `main_gl` | - | - | `ark.anomaly.on_event` |
| `specialscene_action` | `gameplay` | `high` | `main_gl` | - | - | `ark.anomaly.on_specialscene_action` |

## Lua SDK Namespaces

| Namespace | Functions | Since | Description |
|---|---:|---|---|
| [`ark`](#ark) | 4 | `0.1` | Core ArkModLoader runtime info, logging, and constants |
| [`ark.aff`](#arkaff) | 2 | `0.1` | AFF chart parsing, mutation, and serialization |
| [`ark.anomaly`](#arkanomaly) | 5 | `0.1` | SpecialSceneModifier policies and timeline events |
| [`ark.audio`](#arkaudio) | 32 | `0.1` | FMOD BGM/SFX playback, rate control, and SFX resolvers |
| [`ark.catalog`](#arkcatalog) | 57 | `0.1` | Song/pack catalog lookup and hot registration |
| [`ark.chart_pipeline`](#arkchart_pipeline) | 13 | `0.5` | 4-stage native chart compilation pipeline hooks |
| [`ark.charts`](#arkcharts) | 1 | `0.1` | Custom chart registration and offline isolation |
| [`ark.diagnostics`](#arkdiagnostics) | 9 | `1.2` | First-party launch diagnostics, crash log export & resumable HTTPS report uploader |
| [`ark.dispatch`](#arkdispatch) | 2 | `2.1` | Synchronous JSON request and response between Mods |
| [`ark.events`](#arkevents) | 6 | `0.1` | Lifecycle, scene, note judgement, and per-frame event hooks |
| [`ark.fx`](#arkfx) | 11 | `0.1` | Frame-driven tween and visual effect presets |
| [`ark.game`](#arkgame) | 88 | `0.1` | Live GameScene state, telemetry, timeline seek/rewind, and 3D tracks |
| [`ark.gfx`](#arkgfx) | 21 | `0.5` | Dynamic GLSL shaders, screen FX, 3D quads, video, and presentation masks |
| [`ark.history`](#arkhistory) | 10 | `0.2` | Offline play history, best scores, and clear lamps |
| [`ark.hooks`](#arkhooks) | 10 | `0.2` | Observer, modifier, and exclusive replacement hook arbitration |
| [`ark.i18n`](#arki18n) | 11 | `0.6` | Gettext .mo localization and string lookup overrides |
| [`ark.input_pipeline`](#arkinput_pipeline) | 14 | `0.5` | Multi-touch gesture recognizers and dynamic hitboxes |
| [`ark.ipc`](#arkipc) | 18 | `0.2` | Capability-gated 127.0.0.1 loopback TCP/WebSocket IPC bridge |
| [`ark.json`](#arkjson) | 3 | `0.6` | Safe bounded JSON encoder and decoder |
| [`ark.live_art`](#arklive_art) | 19 | `0.6` | Dynamic Live-Art sprites, flipbooks, and Sprite3D backends |
| [`ark.manager`](#arkmanager) | 34 | `0.1` | Built-in Mod Manager control, single-mod reload, and diagnostics |
| [`ark.modes`](#arkmodes) | 33 | `0.6` | Custom courses and composable gameplay modifiers |
| [`ark.net`](#arknet) | 22 | `0.3` | Sandboxed HTTP client, streaming downloads, community server routing, and official/community server detection |
| [`ark.notes`](#arknotes) | 5 | `0.4` | Composable custom AFF keywords, note types, and render transforms |
| [`ark.object`](#arkobject) | 8 | `1.3` | Controlled managed/native object handle lifecycle (create, get/set field, construct, validate, atomic publish, release, inspect) |
| [`ark.parser`](#arkparser) | 24 | `1.3` | Universal parser takeover (observe/transform/extend/replace), Unified IR, extension fields, validators & diagnostics |
| [`ark.partners`](#arkpartners) | 42 | `0.6` | Custom partners, stat overrides, and polymorphic CharacterAbility hooks |
| [`ark.platform`](#arkplatform) | 35 | `0.5` | Capability-gated native dialogs, SAF file pickers, ZIP, and asset store |
| [`ark.play`](#arkplay) | 10 | `0.1` | Programmatic play launch, intro cutscene hooks, and result listeners |
| [`ark.profile`](#arkprofile) | 4 | `0.2` | Offline player profile display state |
| [`ark.reflect`](#arkreflect) | 5 | `2.2` | Whitelist-driven controlled engine reflection (ark.reflect). Read-only inspection requires engine_reflect; field writes, mutating calls, and virtual method hooks strictly require ARK_SANDBOX_OFFLINE + NOT SAVED + OnlineSyncIsolator isolation. |
| [`ark.registry`](#arkregistry) | 11 | `0.2` | Typed descriptor registry, HostProfile, and API metadata introspection |
| [`ark.replay`](#arkreplay) | 30 | `0.6` | Replay recording, playback, rewind, and ghost pace comparison |
| [`ark.results`](#arkresults) | 5 | `0.2` | Independent Results scene snapshot and return routing |
| [`ark.scenecontrol`](#arkscenecontrol) | 11 | `1.3` | ArcCreate .arcpkg import, AFF dialect lowering, ScGraph IR evaluation & load-time Lua compiler |
| [`ark.scenes`](#arkscenes) | 34 | `0.2` | Active scene stack inspection, custom scene types, and scene/cache lifecycle controls |
| [`ark.settings`](#arksettings) | 30 | `0.1` | Unified per-mod declarative & imperative configuration API (replaces legacy dual settings/mod_settings) |
| [`ark.song_select`](#arksong_select) | 24 | `0.1` | SongSelect view model, sorting, filtering, and presentation takeover |
| [`ark.storage`](#arkstorage) | 16 | `0.1` | Per-mod sandboxed persistent key-value storage |
| [`ark.story`](#arkstory) | 44 | `0.3` | Custom story routes, VN playback, and native VN asset hooks |
| [`ark.theme`](#arktheme) | 10 | `0.6` | Multi-mod UI theme tokens and asset overrides |
| [`ark.ui`](#arkui) | 95 | `0.1` | Managed Cocos2d-x nodes, overlays, buttons, modals, and vector drawing |
| [`ark.ui.csb`](#arkuicsb) | 4 | `0.6` | CSB load interception and declarative node patching |
| [`ark.ui.tree`](#arkuitree) | 26 | `0.6` | Universal Cocos2d-x scene graph inspection and widget surgery |
| [`ark.unlocks`](#arkunlocks) | 6 | `0.1` | Custom song unlock rules (never bypasses official DRM) |
| [`ark.updater`](#arkupdater) | 7 | `1.2` | First-party Ed25519-verified community updater (L1 hot-updates + L2 Android APK / iOS IPA repacking) |
| [`ark.vfs`](#arkvfs) | 16 | `0.1` | Virtual file system asset mounting and resolution |
| [`ark.wasm`](#arkwasm) | 1 | `2.5` | Call a metered export in this Mod's WebAssembly instance with an optional binary payload |
| [`ark.webview`](#arkwebview) | 14 | `1.2` | Sandboxed offline OS WebView surfaces for Mod popups, config UIs, and custom scenes |
| [`ark.world`](#arkworld) | 18 | `0.3` | Offline custom World Mode chapters, maps, step formulas, and rewards |

## Root Constants

| Constant | Type |
|---|---|
| `ark.JUDGE_MAX_PURE` | `integer` |
| `ark.JUDGE_PURE` | `integer` |
| `ark.JUDGE_FAR` | `integer` |
| `ark.JUDGE_LOST` | `integer` |
| `ark.EARLY_LATE_NONE` | `integer` |
| `ark.EARLY_LATE_EARLY` | `integer` |
| `ark.EARLY_LATE_LATE` | `integer` |
| `ark.CAP_LOCAL_IPC` | `integer` |
| `ark.CAP_AUDIO_CONTROL` | `integer` |
| `ark.CAP_SONG_SELECT` | `integer` |
| `ark.CAP_NET_ROUTE` | `integer` |
| `ark.CAP_NATIVE_HOOK` | `integer` |
| `ark.CAP_PLATFORM_UI` | `integer` |
| `ark.CAP_FILE_IMPORT` | `integer` |
| `ark.CAP_TIMELINE_CONTROL` | `integer` |
| `ark.CAP_COMMUNITY_SERVER` | `integer` |
| `ark.CAP_ENGINE_REFLECT` | `integer` |

## Lua value types

### `ArkNode`

Borrowed node handle. Zero means invalid. Recheck with ark.ui.is_valid before use and discard on scene exit.

`integer`

### `ArkEventFilter`



- `scene_name?` (`string`)
- `node_id?` (`string`)
- `topic_prefix?` (`string`)
- `song_id?` (`string`)

### `ArkEventOptions`

A second table enables interception. Signed 32-bit priority defaults to zero.

- `priority?` (`integer`)
- `filter?` (`ArkEventFilter`)

### `ArkEventResult`

With interception, false cancels default and integers 0..3 are ArkEventResult flags. Nil propagates.

`boolean|0|1|2|3|nil`

### `ArkSceneCallback`

Main/GL callback. The root belongs to the scene. A scene event alone does not confirm a launch.

`fun(scene_name: string, root: ArkNode): ArkEventResult`

### `ArkFrameCallback`

Delta in seconds and a copied snapshot. Registration lasts until instance teardown.

`fun(dt: number, state: ArkFrameState): ArkEventResult`

### `ArkJudgementCallback`



`fun(judge_type: integer, early_late: integer, stats: ArkEventTelemetry, detail: ArkEventJudgement): ArkEventResult`

### `ArkDispatchOptions`

Unsigned 32-bit hash. Absent or zero disables signature matching.

- `signature_hash?` (`integer`)

### `ArkBudgetCounter`



- `current` (`integer`)
- `peak` (`integer`)
- `limit` (`integer`)
- `rejections` (`integer`)

### `ArkInstanceResourceBudget`



- `mod_id` (`string`)
- `instance_id` (`integer`)
- `posture` (`"active"|"throttled"|"paused"`)
- `strikes` (`integer`)
- `throttle_divisor` (`integer`)
- `last_reject` (`string`)
- `buckets` (`table<string, ArkBudgetCounter>`)

### `ArkGlobalResourceBudget`



- `total_throttled_events` (`integer`)
- `total_paused_events` (`integer`)
- `native_heap_unbounded_caveat` (`boolean`)
- `native_heap_boundary` (`string`)
- `buckets` (`table<string, ArkBudgetCounter>`)

### `ArkResourceBudgetSnapshot`



- `instance` (`ArkInstanceResourceBudget`)
- `global` (`ArkGlobalResourceBudget`)

### `ArkVfsRewriteOptions`



- `priority?` (`integer`)
- `match_mode?` (`'exact'|'prefix'|'glob'`)
- `exclude?` (`string|string[]`)
- `excludes?` (`string|string[]`)
- `scenes?` (`string|string[]`)

### `ArkVfsListOptions`



- `recursive?` (`boolean`)
- `include_apk?` (`boolean`)
- `include_vfs?` (`boolean`)
- `limit?` (`integer`)
- `ext?` (`string|string[]`)

### `ArkVfsAssetInfo`



- `exists` (`boolean`)
- `virtual_path` (`string`)
- `source` (`'exact_file'|'dir_mount'|'rewrite_rule'|'apk_or_base'|'missing'`)
- `is_override` (`boolean`)
- `is_virtual_alias` (`boolean`)
- `owned_by_caller` (`boolean`)
- `authorized` (`boolean`)
- `priority` (`integer`)
- `layer_count` (`integer`)
- `mount_generation` (`integer`)
- `size_bytes` (`integer`)
- `mtime_ms` (`integer`)
- `active_scene` (`string`)
- `virtual_target?` (`string`)
- `owner_mod_id?` (`string`)
- `scope?` (`string`)
- `host_path?` (`string`)

### `ArkVfsInvalidateOptions`



- `unmount?` (`boolean`)
- `clear_rewrites?` (`boolean`)
- `purge_textures?` (`boolean`)
- `purge_path_cache?` (`boolean`)

### `ArkVfsInvalidateResult`



- `ok` (`boolean`)
- `scope` (`string`)
- `removed_entries` (`integer`)
- `mount_generation` (`integer`)
- `path_cache_purged` (`boolean`)
- `texture_cache_purged` (`boolean`)

### `ArkDispatchHandler`

Synchronous JSON request and one JSON response. Encode opaque identifiers as decimal strings for JS consumers.

`fun(payload: any): any`

### `ArkModInfo`

Discovered or running mod state returned by ark.manager.list_mods.

- `id` (`string`)
- `name` (`string`)
- `version` (`string`)
- `installed_version` (`string`)
- `desired_version` (`string`)
- `running_version` (`string`)
- `resident_version` (`string`)
- `instance_id` (`integer`)
- `source` (`string`)
- `integrity` (`string`)
- `blocked_stage` (`string`)
- `manifest_version` (`integer`)
- `loader_api` (`string`)
- `priority` (`integer`)
- `enabled` (`boolean`)
- `loaded` (`boolean`)
- `quarantined` (`boolean`)
- `protected` (`boolean`)
- `is_native` (`boolean`)
- `native_active` (`boolean`)
- `requires_restart` (`boolean`)
- `incompatible_api` (`boolean`)
- `awaiting_consent` (`boolean`)
- `last_error` (`string`)
- `capabilities` (`integer`)
- `high_risk_capabilities` (`integer`)
- `granted_capabilities` (`integer`)
- `pending_permissions` (`string[]`)
- `declared_type` (`string`)
- `display_type` (`string`)
- `sandbox_declared` (`boolean`)
- `sandbox_enforced` (`boolean`)
- `risk_warning` (`boolean`)
- `high_risk_edit` (`boolean`)
- `risk_reason` (`string`)
- `server_is_official` (`boolean`)

### `ArkReloadSummary`

Summary returned by ark.manager.reload_all and ark.manager.exit_safe_mode.

- `safe_mode` (`boolean`)
- `requires_restart` (`boolean`)
- `safe_mode_exit_scheduled` (`boolean`)
- `error` (`string`)
- `busy` (`boolean`)
- `discovered` (`integer`)
- `loaded` (`integer`)
- `quarantined` (`integer`)
- `sandbox` (`string`)

### `ArkSingleReloadResult`

Single-mod reload outcome and affected dependency lists.

- `ok` (`boolean`)
- `stage` (`string`)
- `unconfirmed` (`boolean`)
- `requires_restart` (`boolean`)
- `sandbox` (`string`)
- `error` (`string`)
- `reloaded_ids` (`string[]`)
- `unaffected_ids` (`string[]`)

### `ArkImportAsyncCallback`

Completion callback for ark.manager.import_async.

`fun(imported_count: integer, error: string, requires_restart: boolean, stage: string)`

### `ArkModMetrics`

Per-mod callback timing, error counts, and Lua allocator deltas.

- `mod_id` (`string`)
- `callback_count` (`integer`)
- `frame_callback_count` (`integer`)
- `error_count` (`integer`)
- `total_time_us` (`integer`)
- `max_call_time_us` (`integer`)
- `max_frame_time_us` (`integer`)
- `last_frame_time_us` (`integer`)
- `frame_budget_overruns` (`integer`)
- `last_frame_time_ms` (`number`)
- `avg_frame_time_ms` (`number`)
- `total_alloc_bytes` (`integer`)
- `net_alloc_bytes` (`integer`)
- `last_phase` (`string`)

### `ArkCrashStatus`

CrashGuard boot sentinel, culprit attribution, and quarantine state.

- `safe_mode` (`boolean`)
- `safe_mode_exit_scheduled` (`boolean`)
- `consecutive_crashes` (`integer`)
- `last_culprit_mod` (`string`)
- `last_crash_phase` (`string`)
- `last_crash_signal` (`integer`)
- `targeted_quarantine_applied` (`boolean`)
- `safe_mode_reason` (`string`)
- `quarantined_count` (`integer`)

### `ArkServerInfo`

Detected official vs. community server environment.

- `is_official` (`boolean`)
- `mode` (`string`)
- `connected_url` (`string`)

### `ArkAmodVerifyResult`

Verification report for a signed .amod mod or profile archive.

- `ok` (`boolean`)
- `signature_valid` (`boolean`)
- `signed_by_trusted_key` (`boolean`)
- `contains_native_binary` (`boolean`)
- `loader_api_compatible` (`boolean`)
- `package_type` (`string`)
- `id` (`string`)
- `name` (`string`)
- `version` (`string`)
- `loader_api` (`string`)
- `publisher` (`string`)
- `key_id` (`string`)
- `native_abi` (`string`)
- `package_sha256` (`string`)
- `target_platform` (`string`)
- `target_arch` (`string`)
- `target_build_id` (`string`)
- `target_profile_id` (`string`)
- `target_game_version` (`string`)
- `error` (`string`)
- `permissions` (`string[]`)
- `high_risk_permissions` (`string[]`)

### `ArkProfileInstallResult`

Installation receipt for a signed binding profile package.

- `ok` (`boolean`)
- `requires_restart` (`boolean`)
- `profile_id` (`string`)
- `platform` (`string`)
- `arch` (`string`)
- `build_id` (`string`)
- `game_version` (`string`)
- `installed_path` (`string`)
- `publisher` (`string`)
- `key_id` (`string`)
- `error` (`string`)

### `ArkBackupArchiveResult`

Portable backup export archive receipt.

- `ok` (`boolean`)
- `archive_path` (`string`)
- `file_count` (`integer`)
- `total_bytes` (`integer`)
- `included_mods` (`string[]`)
- `error` (`string`)

### `ArkRestoreBackupResult`

Portable backup restore outcome.

- `ok` (`boolean`)
- `files_committed` (`boolean`)
- `requires_restart` (`boolean`)
- `activation_error` (`string`)
- `restored_files` (`integer`)
- `restored_mods` (`integer`)
- `restored_mod_ids` (`string[]`)
- `error` (`string`)

### `ArkExportLogsResult`

Diagnostic boot and crash log bundle export receipt.

- `ok` (`boolean`)
- `archive_path` (`string`)
- `file_count` (`integer`)
- `total_bytes` (`integer`)
- `error` (`string`)

### `ArkPlatformSecurityStatus`

Android 0400 DCL and iOS CS_DEBUGGED / AOT bridge security posture.

- `platform` (`string`)
- `native_abi` (`string`)
- `private_dcl_available` (`boolean`)
- `allow_unbundled_native_extensions` (`boolean`)
- `staged_dcl_count` (`integer`)
- `ios_cs_debugged` (`boolean`)
- `ios_cs_flags` (`integer`)
- `ios_execution_mode` (`string`)
- `aot_static_bridge` (`boolean`)

### `ArkDescriptorInput`

Descriptor specification accepted by ark.registry.register.

- `base?` (`string`)
- `base_id?` (`string`)
- `version?` (`string`)
- `description?` (`string`)
- `access_tier?` (`'standard'|'offline'|'capability'`)
- `capability?` (`string`)
- `required_capability?` (`string`)
- `attributes?` (`table<string, string>`)

### `ArkTypeDescriptor`

Registered descriptor entry returned by ark.registry.get and ark.registry.list.

- `kind` (`string`)
- `id` (`string`)
- `owner_mod_id` (`string`)
- `base_id` (`string`)
- `version` (`string`)
- `description` (`string`)
- `access_tier` (`string`)
- `required_capability` (`string`)
- `builtin` (`boolean`)
- `attributes` (`table<string, string>`)

### `ArkCapabilityStatus`

Capability binding coverage and activation status.

- `capability` (`string`)
- `owner_module` (`string`)
- `supported` (`boolean`)
- `ready` (`boolean`)
- `active` (`boolean`)
- `reason` (`string`)
- `required_bindings` (`integer`)
- `satisfied_bindings` (`integer`)
- `coverage_ratio` (`number`)
- `missing_bindings` (`string[]`)
- `missing_prerequisites` (`string[]`)

### `ArkModuleCapability`

Per-module capability and lifecycle stage summary.

- `state` (`string`)
- `stage` (`string`)
- `active` (`boolean`)
- `reason` (`string`)
- `required_bindings` (`integer`)
- `satisfied_bindings` (`integer`)
- `coverage_ratio` (`number`)
- `missing_bindings` (`string[]`)
- `active_capabilities` (`string[]`)
- `degraded_capabilities` (`string[]`)
- `capability_statuses` (`table<string, ArkCapabilityStatus>`)

### `ArkHostProfile`

Host capability, binding profile, and environment profile.

- `capability_version` (`integer`)
- `scene_generation` (`integer`)
- `scene_active` (`boolean`)
- `platform` (`string`)
- `build_id` (`string`)
- `loader_version` (`string`)
- `api_version` (`integer`)
- `native_bridge` (`boolean`)
- `inline_hooks_available` (`boolean`)
- `safe_mode` (`boolean`)
- `sandbox_mode` (`string`)
- `network_mode` (`string`)
- `community_server_id?` (`string`)
- `binding_profile_id` (`string`)
- `binding_profile_source` (`string`)
- `binding_enforcement_active` (`boolean`)
- `binding_coverage_ratio` (`number`)
- `required_bindings_total` (`integer`)
- `required_bindings_satisfied` (`integer`)
- `capabilities` (`string[]`)
- `degraded_capabilities` (`string[]`)
- `degraded_modules` (`string[]`)
- `module_capabilities` (`table<string, ArkModuleCapability>`)
- `capability_statuses` (`table<string, ArkCapabilityStatus>`)

### `ArkApiMetadataEntry`

Declarative Lua API binding metadata entry.

- `namespace` (`string`)
- `name` (`string`)
- `full_name` (`string`)
- `capability` (`integer`)
- `tier` (`string`)
- `thread` (`string`)
- `stability` (`string`)
- `signature` (`string`)
- `since` (`string`)
- `doc` (`string`)

### `ArkDiagnosticsSnapshotOptions`

Optional view mode for ark.registry.diagnostics_snapshot (non-manager callers always receive shareable redacted snapshots).

- `shareable?` (`boolean`)

### `ArkDiagHostInfo`



- `build_id` (`string`)
- `binding_profile_id` (`string`)
- `binding_profile_source` (`string`)
- `healthy` (`boolean`)
- `safe_mode` (`boolean`)
- `sandbox_mode` (`string`)
- `network_mode` (`string`)
- `server_is_official` (`boolean`)
- `native_bridge` (`boolean`)
- `inline_hooks_ok` (`boolean`)
- `requires_restart` (`boolean`)
- `restart_reasons` (`string[]`)

### `ArkDiagCrashGuard`



- `safe_mode` (`boolean`)
- `safe_mode_exit_scheduled` (`boolean`)
- `consecutive_crashes` (`integer`)
- `last_crash_signal` (`integer`)
- `targeted_quarantine_applied` (`boolean`)
- `quarantined_count` (`integer`)
- `last_culprit_mod` (`string`)
- `last_crash_phase` (`string`)
- `safe_mode_reason` (`string`)

### `ArkDiagPlatformSecurity`



- `platform` (`string`)
- `native_abi` (`string`)
- `private_dcl_available` (`boolean`)
- `allow_unbundled_native_extensions` (`boolean`)
- `staged_dcl_count` (`integer`)
- `ios_cs_debugged` (`boolean`)
- `ios_execution_mode` (`string`)
- `aot_static_bridge` (`boolean`)

### `ArkDiagInstanceEntry`



- `mod_id` (`string`)
- `instance_id` (`integer`)
- `stage` (`string`)
- `enabled` (`boolean`)
- `loaded` (`boolean`)
- `protected` (`boolean`)
- `quarantined?` (`boolean`)
- `is_native` (`boolean`)
- `native_active` (`boolean`)
- `staged?` (`boolean`)
- `requires_restart` (`boolean`)
- `cleanup_failures?` (`integer`)
- `installed_version?` (`string`)
- `desired_version?` (`string`)
- `running_version?` (`string`)
- `resident_version?` (`string`)
- `blocked_stage?` (`string`)
- `blocking_reason?` (`string`)
- `posture?` (`string`)
- `strikes?` (`integer`)
- `last_budget_reject?` (`string`)

### `ArkDiagMainThreadStats`



- `pending` (`integer`)
- `posted_total` (`integer`)
- `executed_total` (`integer`)
- `cancelled_total` (`integer`)
- `dropped_total` (`integer`)
- `exceptions_caught` (`integer`)

### `ArkDiagAsyncRequestEntry`



- `id` (`integer`)
- `domain` (`string`)
- `mod_id` (`string`)
- `phase` (`string`)
- `retryable` (`boolean`)
- `error` (`string`)

### `ArkDiagAsyncRequests`



- `active_count` (`integer`)
- `terminal_retained_count` (`integer`)
- `preparing` (`integer`)
- `committed` (`integer`)
- `awaiting_confirmation` (`integer`)
- `succeeded` (`integer`)
- `failed` (`integer`)
- `cancelled` (`integer`)
- `timed_out` (`integer`)
- `unconfirmed` (`integer`)
- `truncated` (`boolean`)
- `recent` (`ArkDiagAsyncRequestEntry[]`)

### `ArkDiagAsyncState`



- `main_thread` (`ArkDiagMainThreadStats`)
- `requests` (`ArkDiagAsyncRequests`)

### `ArkDiagSceneState`



- `name` (`string`)
- `top_name` (`string`)
- `phase` (`string`)
- `sequence` (`integer`)
- `scene_generation` (`integer`)
- `top_generation` (`integer`)
- `initialized` (`boolean`)
- `mounted` (`boolean`)
- `visible` (`boolean`)
- `paused` (`boolean`)
- `interactive` (`boolean`)
- `blocked_reason` (`string`)
- `transition_state` (`string`)
- `transition_id` (`integer`)

### `ArkDiagGameplayState`



- `active` (`boolean`)
- `run_id` (`integer`)
- `game_generation` (`integer`)
- `scene_generation` (`integer`)
- `phase` (`string`)
- `song_id` (`string`)
- `difficulty` (`integer`)
- `chart_revision` (`integer`)
- `catalog_revision` (`integer`)
- `asset_revision` (`string`)
- `provider_mod_id` (`string`)
- `asset_epoch` (`integer`)
- `snapshot_pinned` (`boolean`)
- `settled` (`boolean`)
- `isolation_ready` (`boolean`)
- `not_saved_latched` (`boolean`)
- `offline` (`boolean`)
- `mode_name` (`string`)
- `deny_code` (`string`)
- `deny_reason` (`string`)

### `ArkDiagSongSelectState`



- `active` (`boolean`)
- `song_id` (`string`)
- `pack_id` (`string`)
- `difficulty` (`integer`)
- `scene_generation` (`integer`)
- `selection_seq` (`integer`)
- `catalog_revision` (`integer`)
- `asset_revision` (`integer`)
- `launch_in_progress` (`boolean`)
- `last_launch_request_id` (`integer`)

### `ArkDiagSessionState`



- `scene` (`ArkDiagSceneState`)
- `gameplay` (`ArkDiagGameplayState`)
- `song_select` (`ArkDiagSongSelectState`)

### `ArkDiagPublishReceipt`



- `receipt_id` (`integer`)
- `owner_mod_id` (`string`)
- `ok` (`boolean`)
- `catalog_revision` (`integer`)
- `stage` (`string`)
- `native_state` (`string`)
- `committed_count` (`integer`)
- `failed_count` (`integer`)
- `diagnostic_code` (`string`)
- `error` (`string`)

### `ArkDiagCatalogState`



- `catalog_revision` (`integer`)
- `vfs_mount_count` (`integer`)
- `active_custom_songs` (`integer`)
- `active_custom_packs` (`integer`)
- `pinned_snapshot_count` (`integer`)
- `deferred_retired_count` (`integer`)
- `retired_index_bytes` (`integer`)
- `collision_count` (`integer`)
- `index_swaps` (`integer`)
- `recent_publish_receipts` (`ArkDiagPublishReceipt[]`)

### `ArkDiagCapabilityItem`



- `capability` (`string`)
- `owner_module` (`string`)
- `active` (`boolean`)
- `supported` (`boolean`)
- `ready` (`boolean`)
- `permitted?` (`boolean`)
- `eligible?` (`boolean`)
- `busy?` (`boolean`)
- `reason` (`string`)
- `binding_coverage` (`number`)
- `missing_bindings` (`string[]`)
- `missing_prerequisites` (`string[]`)

### `ArkDiagCapabilitiesState`



- `version` (`integer`)
- `scene_generation` (`integer`)
- `scene_active` (`boolean`)
- `binding_enforcement_active` (`boolean`)
- `binding_coverage_ratio` (`number`)
- `total_count` (`integer`)
- `degraded_count` (`integer`)
- `items` (`ArkDiagCapabilityItem[]`)

### `ArkDiagHookClaim`



- `point_id` (`string`)
- `owner_mod_id` (`string`)
- `priority` (`integer`)
- `reason` (`string`)

### `ArkDiagResourceOwners`



- `timeline_preview` (`string`)
- `gameplay_no_fail` (`string`)
- `gameplay_pause` (`string`)
- `gameplay_finish` (`string`)
- `gameplay_gates` (`string`)
- `gameplay_blank` (`string`)
- `gameplay_gauge` (`string`)
- `audio_bgm_control` (`string`)
- `audio_song_control` (`string`)
- `audio_scope` (`string`)
- `audio_interrupted` (`boolean`)
- `modal_input_id` (`string`)
- `modal_input_owner` (`string`)
- `game_input_blocked` (`boolean`)
- `external_focus` (`boolean`)
- `hook_replacements` (`ArkDiagHookClaim[]`)

### `ArkDiagConstrainedInstance`



- `mod_id` (`string`)
- `instance_id` (`integer`)
- `posture` (`string`)
- `strikes` (`integer`)
- `throttle_divisor` (`integer`)
- `last_reject` (`string`)
- `total_rejections` (`integer`)

### `ArkDiagResourceBudget`



- `total_throttled_events` (`integer`)
- `total_paused_events` (`integer`)
- `native_heap_unbounded_caveat` (`boolean`)
- `native_heap_boundary` (`string`)
- `buckets` (`table<string, ArkBudgetCounter>`)
- `constrained_instances` (`ArkDiagConstrainedInstance[]`)

### `ArkHostDiagnosticsSnapshot`

Unified bounded redacted read-only host diagnostic snapshot aggregating A01-A14 state.

- `schema_version` (`integer`)
- `shareable_redacted` (`boolean`)
- `truncated` (`boolean`)
- `max_json_bytes` (`integer`)
- `host?` (`ArkDiagHostInfo`)
- `crash_guard?` (`ArkDiagCrashGuard`)
- `platform_security?` (`ArkDiagPlatformSecurity`)
- `instances?` (`ArkDiagInstanceEntry[]`)
- `async?` (`ArkDiagAsyncState`)
- `session?` (`ArkDiagSessionState`)
- `catalog?` (`ArkDiagCatalogState`)
- `capabilities?` (`ArkDiagCapabilitiesState`)
- `owners?` (`ArkDiagResourceOwners`)
- `resource_budget?` (`ArkDiagResourceBudget`)

### `ArkHookPayload`

Payload forwarded through hook observers, modifiers, and replacements.

`table<string, unknown>|string|number|boolean|nil`

### `ArkHookObserverCallback`



`fun(payload: ArkHookPayload)`

### `ArkHookModifierCallback`



`fun(payload: ArkHookPayload): ArkHookPayload`

### `ArkHookReplaceCallback`



`fun(payload: ArkHookPayload): ArkHookPayload`

### `ArkHookReleaseCallback`



`fun(reason: string)`

### `ArkHookModes`



- `observe` (`boolean`)
- `modify` (`boolean`)
- `replace` (`boolean`)

### `ArkHookActiveClaim`

Active exclusive replacement claim on a hook point.

- `handle` (`integer`)
- `point_id` (`string`)
- `owner_mod_id` (`string`)
- `priority` (`integer`)
- `reason` (`string`)

### `ArkHookPointStatus`

Hook arbitration point metadata, listener counts, and active replacement claim.

- `id` (`string`)
- `description` (`string`)
- `default_provider` (`string`)
- `access_tier` (`string`)
- `required_capability` (`string`)
- `modes` (`ArkHookModes`)
- `observer_count` (`integer`)
- `modifier_count` (`integer`)
- `active_claim?` (`ArkHookActiveClaim`)

### `ArkHookClaimOptions`

Options for ark.hooks.claim_replace.

- `priority?` (`integer`)
- `conflict?` (`'reject'|'priority'`)
- `reason?` (`string`)
- `on_release?` (`ArkHookReleaseCallback`)

### `ArkHookClaimResult`

Claim outcome returned by ark.hooks.claim_replace.

- `ok` (`boolean`)
- `handle?` (`integer`)
- `active_owner?` (`string`)
- `superseded_owner?` (`string`)
- `reason?` (`string`)

### `ArkClockSample`

Copy of the last sample. All *_ms fields are milliseconds. Sequence is local to the clock history.

- `sequence` (`integer`)
- `monotonic_ms` (`integer`) Process monotonic time, never a wall clock.
- `chart_ms` (`integer`) Signed chart position including pre-roll.
- `audio_ms` (`integer`)
- `audio_origin_ms` (`integer`)
- `drift_ms` (`integer`)
- `correction_ms` (`integer`)
- `rejected` (`boolean`) A rejected observation is not evidence of an applied correction.

### `ArkAvailability`

Diagnostic snapshot only. The domain rechecks the current instance and resource ownership before mutation.

- `supported` (`boolean`)
- `ready` (`boolean`)
- `permitted` (`boolean`)
- `eligible` (`boolean`)
- `busy` (`boolean`)
- `reason` (`string`)
- `retryable` (`boolean`)

### `ArkEligibility`

Scene and chart identifiers are process-local. Busy and permission failures are distinct.

- `active` (`boolean`)
- `mode` (`string`)
- `offline_sandbox` (`boolean`)
- `isolation_ready` (`boolean`)
- `timeline_ready` (`boolean`)
- `practice_eligible` (`boolean`)
- `preview_eligible` (`boolean`)
- `scene_generation` (`integer`)
- `chart_revision` (`integer`)
- `deny_code` (`string`)
- `deny_reason` (`string`)
- `capability_version` (`integer`)
- `preview` (`ArkAvailability`)
- `practice` (`ArkAvailability`)
- `no_fail` (`ArkAvailability`)

### `ArkGameState`



- `active` (`boolean`)
- `time_ms` (`integer`)
- `hp` (`number`)
- `score` (`integer`)
- `combo` (`integer`)
- `max_pure` (`integer`)
- `pure` (`integer`)
- `far` (`integer`)
- `lost` (`integer`)
- `paused` (`boolean`)
- `finished` (`boolean`)

### `ArkFrameState`

Only paused and finished are guaranteed without a gameplay payload provider.

- `active?` (`boolean`)
- `time_ms?` (`integer`)
- `hp?` (`number`)
- `score?` (`integer`)
- `combo?` (`integer`)
- `max_pure?` (`integer`)
- `pure?` (`integer`)
- `far?` (`integer`)
- `lost?` (`integer`)
- `paused` (`boolean`)
- `finished` (`boolean`)

### `ArkTelemetry`

Copied counters and timing in milliseconds. Check available before using counters.

- `max_pure` (`integer`)
- `pure` (`integer`)
- `far` (`integer`)
- `lost` (`integer`)
- `early` (`integer`)
- `late` (`integer`)
- `combo` (`integer`)
- `max_combo` (`integer`)
- `elapsed_ms` (`number`)
- `paused` (`boolean`)
- `timed_hits` (`integer`)
- `last_delta_ms` (`integer`)
- `mean_delta_ms` (`number`)
- `unstable_rate` (`number`)
- `available` (`boolean`)
- `run_id` (`integer`)
- `sequence` (`integer`)
- `source` (`'unavailable'|'delegate'|'scene'`)

### `ArkEventTelemetry`

Empty without a gameplay payload provider.

- `max_pure?` (`integer`)
- `pure?` (`integer`)
- `far?` (`integer`)
- `lost?` (`integer`)
- `early?` (`integer`)
- `late?` (`integer`)
- `combo?` (`integer`)
- `max_combo?` (`integer`)
- `elapsed_ms?` (`number`)
- `paused?` (`boolean`)
- `timed_hits?` (`integer`)
- `last_delta_ms?` (`integer`)
- `mean_delta_ms?` (`number`)
- `unstable_rate?` (`number`)
- `available?` (`boolean`)
- `run_id?` (`integer`)
- `sequence?` (`integer`)
- `source?` (`'unavailable'|'delegate'|'scene'`)

### `ArkNoteJudgement`



- `note_kind` (`string`)
- `note_id` (`integer`)
- `timing_group` (`integer`)
- `note_time_ms` (`integer`)
- `note_end_ms` (`integer`)
- `hit_time_ms` (`integer`)
- `delta_ms` (`integer`)
- `has_timing_delta` (`boolean`)
- `lane` (`number`)
- `x` (`number`)
- `y` (`number`)
- `judge_type` (`integer`)
- `early_late` (`integer`)

### `ArkEventJudgement`

Empty without a gameplay payload provider.

- `note_kind?` (`string`)
- `note_id?` (`integer`)
- `timing_group?` (`integer`)
- `note_time_ms?` (`integer`)
- `note_end_ms?` (`integer`)
- `hit_time_ms?` (`integer`)
- `delta_ms?` (`integer`)
- `has_timing_delta?` (`boolean`)
- `lane?` (`number`)
- `x?` (`number`)
- `y?` (`number`)
- `judge_type?` (`integer`)
- `early_late?` (`integer`)

### `ArkChartIdentity`



- `difficulty` (`integer`)
- `mirror` (`boolean`)
- `song_id?` (`string`)
- `bpm_base?` (`number`)

### `ArkGameScene`



- `root` (`ArkNode`)
- `hud` (`ArkNode`)
- `track` (`ArkNode`)
- `background` (`ArkNode`)
- `hp_bar` (`ArkNode`)
- `state` (`ArkGameState`)
- `chart` (`ArkChartIdentity`)

### `ArkPreviewOptions`

Signed 32-bit target in ms, default zero. Both flags default to true. Positive IDs are process-local.

- `target_ms?` (`integer`)
- `preview_id?` (`integer`)
- `scene_generation?` (`integer`)
- `chart_revision?` (`integer`)
- `keep_audio_paused?` (`boolean`)
- `reset_notes?` (`boolean`)

### `ArkPreviewResult`



- `ok` (`boolean`)
- `stale_rejected` (`boolean`)
- `rolled_back` (`boolean`)
- `audio_paused` (`boolean`)
- `not_saved_latched` (`boolean`)
- `preview_id` (`integer`)
- `settled_ms` (`integer`)
- `scene_generation` (`integer`)
- `chart_revision` (`integer`)
- `error_code` (`string`)
- `error` (`string`)

### `ArkTimingPolicy`



- `scale_device_offset` (`boolean`)
- `smooth_audio_sync` (`boolean`)
- `sample_interval_ms` (`integer`)
- `deadband_ms` (`integer`)
- `max_step_ms` (`integer`)
- `hard_sync_ms` (`integer`)
- `reject_drift_ms` (`integer`)
- `sample_at_unity` (`boolean`)

### `ArkTimingPatch`

Only specified options change. Durations and thresholds are milliseconds.

- `scale_device_offset?` (`boolean`)
- `smooth_audio_sync?` (`boolean`)
- `sample_interval_ms?` (`integer`)
- `deadband_ms?` (`integer`)
- `max_step_ms?` (`integer`)
- `hard_sync_ms?` (`integer`)
- `reject_drift_ms?` (`integer`)
- `sample_at_unity?` (`boolean`)

### `ArkSandboxOptions`



- `song_id?` (`string`)
- `difficulty?` (`integer`)
- `side?` (`integer`)
- `track_texture?` (`string`)
- `background?` (`string`)
- `title?` (`string`)
- `artist?` (`string`)
- `difficulty_text?` (`string`)
- `jacket?` (`string`)
- `blank?` (`boolean`)
- `suppress_finish?` (`boolean`)
- `frozen_ms?` (`integer`)

### `ArkSegmentOptions`



- `lead_real_ms?` (`integer`)
- `freeze_enwiden?` (`boolean`)
- `suppress_until_start?` (`boolean`)
- `pause_after?` (`boolean`)
- `keep_combo?` (`boolean`)
- `strict_end_ms?` (`integer`)

### `ArkScorePolicy`

Legacy local_only never grants permission to write official scores.

`'not_saved'|'local_only'|'isolated_native'`

### `ArkDestination`

Unknown means no confirmation. Planned is pending or eligible. Written only confirms the named local destination.

`'unknown'|'planned'|'blocked'|'memory_only'|'written'|'failed'|'unchanged'`

### `ArkResultReceipt`

Copied, read-only evidence for one run in this process. Active run plus up to 100 prior runs. Re-query to observe completion.

- `run_id` (`integer`) Opaque 64-bit identifier carried as a Lua integer. Do not round-trip via floating point.
- `profile_scope` (`integer`) Profile epoch, zero if unknown. Not a user ID.
- `scene_generation` (`integer`) Gameplay scene generation, independent of song and chart revision.
- `progress_saved` (`integer`) Count of confirmed progress saves.
- `progress_failed` (`integer`) Count of failed progress saves, including partial failure.
- `ended` (`boolean`)
- `modified` (`boolean`)
- `isolation_ready` (`boolean`)
- `custom` (`boolean`)
- `policy` (`ArkScorePolicy`)
- `aggregate` (`ArkDestination`) Independent aggregate may be written, failed, memory_only, blocked or unknown.
- `difficulty` (`integer`) Signed 32-bit rating class, -1 if unknown.
- `chart_revision` (`integer`) Parsed chart revision, zero if unconfirmed.
- `first_protection_us` (`integer`) Monotonic process microseconds, zero if protection has not latched.
- `request_id?` (`integer`) Present only with correlated launch evidence.
- `catalog_revision?` (`integer`) Confirmed list revision, independent of chart revision.
- `asset_revision?` (`integer`) Host resource epoch, not a native file version.
- `song_id` (`string`) Logical song ID.
- `reason` (`string`) Protection reason or profile_changed or profile_unknown. Empty when unspecified.
- `generated` (`boolean`) Result claimed once, no evidence of persistence or submission.
- `not_saved` (`boolean`)
- `native` (`ArkDestination`) Blocked or unknown. UI display does not confirm a native save.
- `history` (`ArkDestination`) Recent record in memory, planned, blocked or unknown.
- `best` (`ArkDestination`) Independent best may also be planned or unchanged.
- `progress` (`ArkDestination`) Independent progress may be planned, written, unchanged, memory_only, failed, blocked or unknown.
- `official_sync` (`ArkDestination`) Policy only, blocked, planned or unknown.
- `submitted` (`ArkDestination`) Unknown without a confirmed remote receipt.

### `ArkNotSavedState`

Current status even when querying an older run. Without isolation only not_saved=false is present.

- `custom_score_policy?` (`string`) Legacy two-way summary. Use receipt.policy for the run or catalog.get_score_isolation_status for current three-way policy.
- `builders_hooked?` (`integer`)
- `online_eligible_hooked?` (`boolean`)
- `normal_submit_hooked?` (`boolean`)
- `result_submits_hooked?` (`integer`)
- `http_send_guard_hooked?` (`boolean`)
- `sqlite_ready?` (`boolean`)
- `pending_purge_count?` (`integer`)
- `not_saved` (`boolean`)
- `session_modified?` (`boolean`)
- `active_song_id?` (`string`)
- `online_submit_blocked?` (`boolean`)
- `cloud_filter_active?` (`boolean`)
- `reasons?` (`string[]`)
- `receipt?` (`ArkResultReceipt`) Absent for no matching run, eviction or unavailable isolation. Reading never settles or replays a result.

### `ArkJudgementSuppressOptions`

Independent toggles for judgement settlement, visual burst, and hit SFX suppression.

- `suppress_judge?` (`boolean`)
- `suppress_burst?` (`boolean`)
- `suppress_hit_sfx?` (`boolean`)

### `ArkTrackVec3`

3D track-space point or vector.

- `x` (`number`)
- `y` (`number`)
- `z` (`number`)

### `ArkTrackLaneSpec`

Track lane geometry specification registered on an active track node.

- `origin` (`ArkTrackVec3`)
- `width` (`number`)
- `tilt_deg?` (`number`)
- `min_z` (`number`)
- `max_z` (`number`)

### `ArkTrackMeshVertex`

2D track lane mesh triangle vertex (color channels default to 255).

- `x` (`number`)
- `z` (`number`)
- `r?` (`integer`)
- `g?` (`integer`)
- `b?` (`integer`)
- `a?` (`integer`)

### `ArkTrackMesh3DVertex`

3D track mesh triangle vertex (color channels default to 255).

- `x` (`number`)
- `y` (`number`)
- `z` (`number`)
- `r?` (`integer`)
- `g?` (`integer`)
- `b?` (`integer`)
- `a?` (`integer`)

### `ArkTrackHit`

Track lane raycast hit.

- `lane` (`integer`)
- `world` (`ArkTrackVec3`)
- `lane_x` (`number`)
- `lane_z` (`number`)
- `distance` (`number`)

### `ArkTrackTouch`

Track-space touch sample with optional lane intersection.

- `sequence` (`integer`)
- `touch_id` (`integer`)
- `phase` (`integer`)
- `x` (`number`)
- `y` (`number`)
- `hit?` (`ArkTrackHit`)

### `ArkNoteHitbox`

Active note collision volume.

- `plane` (`'xz'|'xy'`)
- `min_x` (`number`)
- `max_x` (`number`)
- `min_v` (`number`)
- `max_v` (`number`)
- `depth` (`number`)

### `ArkActiveNote`

Snapshot of a live note inside the active query window.

- `note_id` (`integer`)
- `handle?` (`integer`)
- `kind` (`string`)
- `timing_group` (`integer`)
- `timing_group_index` (`integer`)
- `start_time_ms` (`integer`)
- `end_time_ms` (`integer`)
- `lane` (`number`)
- `sky_x` (`number`)
- `sky_y` (`number`)
- `end_sky_x` (`number`)
- `end_sky_y` (`number`)
- `world_x` (`number`)
- `world_y` (`number`)
- `world_z` (`number`)
- `arc_color` (`integer`)
- `is_skyline` (`boolean`)
- `judged` (`boolean`)
- `missed` (`boolean`)
- `active` (`boolean`)
- `held` (`boolean`)
- `hitbox_visible` (`boolean`)
- `hitbox?` (`ArkNoteHitbox`)
- `track_lane?` (`string`)
- `hitbox_screen` (`ArkPoint[]`)
- `owner_mod_id?` (`string`)
- `custom_type?` (`string`)

### `ArkAffSourceRange`



- `source_line?` (`integer`)
- `source_start?` (`integer`)
- `source_end?` (`integer`)

### `ArkAffHeaderEntry`



- `key` (`string`)
- `value` (`string`)
- `source_line?` (`integer`)
- `source_start?` (`integer`)
- `source_end?` (`integer`)

### `ArkAffTimingGroup`



- `id` (`integer`)
- `attributes` (`string`)
- `source_line?` (`integer`)
- `source_start?` (`integer`)
- `source_end?` (`integer`)

### `ArkAffEvent`



- `type` (`'timing'|'tap'|'hold'|'arc'|'camera'|'scenecontrol'|'custom'`)
- `timing_group?` (`integer`)
- `time_ms` (`integer`)
- `end_time_ms?` (`integer`)
- `bpm?` (`number`)
- `beats?` (`number`)
- `lane?` (`number`)
- `x1?` (`number`)
- `x2?` (`number`)
- `y1?` (`number`)
- `y2?` (`number`)
- `easing?` (`string`)
- `color?` (`integer`)
- `fx?` (`string`)
- `arctype?` (`string`)
- `source_arctype?` (`string`)
- `is_skyline?` (`boolean`)
- `arctaps?` (`integer[]`)
- `tx?` (`number`)
- `ty?` (`number`)
- `tz?` (`number`)
- `rx?` (`number`)
- `ry?` (`number`)
- `rz?` (`number`)
- `duration_ms?` (`integer`)
- `sc_type?` (`string`)
- `params?` (`string[]`)
- `keyword?` (`string`)
- `raw?` (`string`)
- `args?` (`string[]`)
- `source_line?` (`integer`)
- `source_start?` (`integer`)
- `source_end?` (`integer`)

### `ArkAffDocument`

Parsed live AFF chart document snapshot.

- `audio_offset` (`integer`)
- `density_factor?` (`number`)
- `headers` (`table<string, string>`)
- `source_headers` (`ArkAffHeaderEntry[]`)
- `timing_groups` (`ArkAffTimingGroup[]`)
- `events` (`ArkAffEvent[]`)
- `revision?` (`integer`)
- `source_audio_offset?` (`ArkAffSourceRange`)
- `source_density_factor?` (`ArkAffSourceRange`)

### `ArkChartEditOptions`

Optional revision and timestamp preservation guards for live chart edits.

- `preserve_time_ms?` (`integer`)
- `expected_revision?` (`integer`)
- `root?` (`ArkNode`)

### `ArkChartMutationOp`

Single atomic mutation entry for ark.game.edit_chart.

- `op` (`'add'|'update'|'remove'|'set_header'|'replace_all'`)
- `index?` (`integer`)
- `event?` (`ArkAffEvent`)
- `key?` (`string`)
- `value?` (`string`)
- `aff?` (`string`)

### `ArkPlaybackPlanState`



`'none'|'rejected'|'accepted'|'applying'|'active'|'degraded'|'failed'|'cancelled'|'timed_out'|'unconfirmed'|'held_failure'`

### `ArkPlaybackAction`



`'apply'|'seek'|'prepare_segment'|'restart'`

### `ArkPlaybackRangeSpec`

Paired A-B chart millisecond bounds (strictly a_ms < b_ms when both bounded).

- `a_ms?` (`integer`)
- `b_ms?` (`integer`)

### `ArkPlaybackPlanSpec`

Unified single-commit recoverable playback plan specification (experimental, ADR-003).

- `action?` (`ArkPlaybackAction`)
- `rate?` (`number|'clear'`)
- `preserve_scroll?` (`boolean|'clear'`)
- `pitch_preserve?` (`boolean|'clear'`)
- `range?` (`ArkPlaybackRangeSpec|'clear'`)
- `target_ms?` (`integer`)
- `preroll_real_ms?` (`integer`)
- `timeout_ms?` (`integer`)
- `expected_scene_generation?` (`integer`)
- `expected_run_id?` (`integer`)
- `expected_chart_revision?` (`integer`)
- `expected_source_generation?` (`integer`)
- `allow_degrade?` (`boolean`)
- `pause_after?` (`boolean`)
- `keep_combo?` (`boolean`)
- `suppress_until_start?` (`boolean`)
- `freeze_enwiden?` (`boolean`)
- `with_audio?` (`boolean`)

### `ArkPlaybackPlanReceipt`

Terminal or pending receipt for a unified playback plan or restart request.

- `plan_id` (`integer`)
- `request_id` (`integer`)
- `state` (`ArkPlaybackPlanState`)
- `status_code` (`integer`)
- `settled_ms` (`integer`)
- `scene_generation` (`integer`)
- `run_id` (`integer`)
- `chart_revision` (`integer`)
- `source_generation` (`integer`)
- `write_version` (`integer`)
- `requested_rate` (`number`)
- `applied_rate` (`number`)
- `measured_rate?` (`number`)
- `ok` (`boolean`)
- `terminal` (`boolean`)
- `degraded` (`boolean`)
- `rolled_back` (`boolean`)
- `held_failure` (`boolean`)
- `not_saved_latched` (`boolean`)
- `error_code` (`string`)
- `diagnostic_code` (`string`)

### `ArkRestartOptions`



- `expected_scene_generation?` (`integer`)
- `timeout_ms?` (`integer`)

### `ArkTimelineStatus`

Read-only snapshot of timeline state, A/B bounds, generations, write version, control ownership, and held_failure status.

- `active` (`boolean`)
- `clock_hooked` (`boolean`)
- `scroll_speed_hooked` (`boolean`)
- `clock_rate` (`number`)
- `preserve_scroll_speed` (`boolean`)
- `chart_time_ms` (`integer`)
- `has_range_a` (`boolean`)
- `has_range_b` (`boolean`)
- `range_a_ms?` (`integer`)
- `range_b_ms?` (`integer`)
- `relaunching` (`boolean`)
- `restart_pending` (`boolean`)
- `held_failure` (`boolean`)
- `held_failure_reason` (`string`)
- `control_busy` (`boolean`)
- `control_owned_by_caller` (`boolean`)
- `control_lease_id` (`integer`)
- `scene_generation` (`integer`)
- `run_id` (`integer`)
- `chart_revision` (`integer`)
- `source_generation` (`integer`)
- `write_version` (`integer`)
- `active_plan_id` (`integer`)
- `active_plan_state` (`ArkPlaybackPlanState`)

### `ArkFrameGeometrySafeArea`

Safe-area insets in Cocos2d-x design units matching the frame snapshot.

- `top` (`number`)
- `bottom` (`number`)
- `left` (`number`)
- `right` (`number`)

### `ArkFrameGeometrySnapshot`

Per-frame read-only unified geometry snapshot shared by layout, hit-test, drag, overlay draw, gameplay, input pipeline, and WebView (experimental, ADR-003).

- `frame_id` (`integer`)
- `run_id` (`integer`)
- `scene_generation` (`integer`)
- `viewport_generation` (`integer`)
- `geometry_revision` (`integer`)
- `timing_group_transform_version` (`integer`)
- `surface_width` (`number`)
- `surface_height` (`number`)
- `viewport_x` (`number`)
- `viewport_y` (`number`)
- `viewport_width` (`number`)
- `viewport_height` (`number`)
- `design_width` (`number`)
- `design_height` (`number`)
- `visible_origin_x` (`number`)
- `visible_origin_y` (`number`)
- `visible_width` (`number`)
- `visible_height` (`number`)
- `pixel_ratio` (`number`)
- `scale_x` (`number`)
- `scale_y` (`number`)
- `safe_area` (`ArkFrameGeometrySafeArea`)
- `mirrored` (`boolean`)
- `custom_mirror` (`boolean`)
- `flipped_sky_plane` (`boolean`)
- `camera_valid` (`boolean`)
- `inv_vp_valid` (`boolean`)
- `cam_z` (`number`)
- `z_reference` (`number`)
- `cam_scale` (`number`)
- `track_camera_mask` (`integer`)
- `matrix_convention` (`string`)
- `design_coord_origin` (`string`)
- `surface_coord_origin` (`string`)
- `view_proj` (`number[]`)
- `inv_view_proj` (`number[]`)

### `ArkProjectedPoint`

Projected design-space screen coordinate from world 3D space.

- `x` (`number`)
- `y` (`number`)
- `ndc_z` (`number`)
- `clip_w` (`number`)
- `visible` (`boolean`)

### `ArkWorldRay`

Unprojected 3D world ray from design-space screen coordinate.

- `origin` (`ArkTrackVec3`)
- `direction` (`ArkTrackVec3`)

### `ArkViewportChangedCallback`

Main/GL callback invoked when viewport size, pixel ratio, orientation, or safe-area insets change.

`fun(snapshot: ArkFrameGeometrySnapshot, prev_viewport_generation: integer)`

### `ArkLiveCatalog`

Empty table when unavailable. Revision describes the list, independent of asset and parsed chart epochs.

- `hooks_installed?` (`boolean`)
- `file_utils_hooked?` (`boolean`)
- `catalogue_ready?` (`boolean`)
- `has_active_list_view?` (`boolean`)
- `active_custom_songs?` (`integer`)
- `active_custom_packs?` (`integer`)
- `live_song_count?` (`integer`)
- `live_pack_count?` (`integer`)
- `retired_index_bytes?` (`integer`)
- `collision_count?` (`integer`)
- `index_swaps?` (`integer`)
- `revision?` (`integer`)
- `custom_songs?` (`string[]`)
- `custom_packs?` (`string[]`)
- `hidden_packs?` (`string[]`)

### `ArkScoreIsolation`



- `policy` (`ArkScorePolicy`)
- `native_isolated_scores_hooked` (`boolean`)
- `isolated_score_count` (`integer`)
- `sqlite_ready` (`boolean`)
- `custom_st3_song_count` (`integer`)
- `get_score_hooked?` (`boolean`)
- `get_clear_hooked?` (`boolean`)
- `save_score_hooked?` (`boolean`)
- `save_clear_hooked?` (`boolean`)

### `ArkCatalogRecordKind`



`'song'|'pack'`

### `ArkCatalogSongOrigin`



`'unknown'|'official'|'custom'`

### `ArkCatalogNativeApplyState`



`'not_applicable'|'pending'|'applied'|'failed'`

### `ArkCatalogPublishStage`



`'none'|'parsed'|'preflight_failed'|'staged'|'committed'|'native_pending'|'native_applied'|'native_failed'|'rolled_back'`

### `ArkCatalogAssetStatus`



`'supported'|'optional_missing'|'optional_ignored'|'required_missing'|'unsupported_format'`

### `ArkCatalogSongFilter`



- `pack_id?` (`string`)
- `side?` (`integer`)
- `min_rating?` (`integer`)
- `max_rating?` (`integer`)
- `query?` (`string`)
- `custom_only?` (`boolean`)

### `ArkCatalogBgResolveOptions`



- `prefer_inverse?` (`boolean`)
- `time_of_day?` (`'day'|'night'`)
- `resolution?` (`'1080'|'720'`)

### `ArkCatalogCustomCategorySpec`



- `order?` (`integer`)
- `accent_color?` (`string`)
- `icon_path?` (`string`)
- `title_localized?` (`table<string, string>`)
- `title?` (`string`)

### `ArkCatalogCustomCategory`



- `id` (`string`)
- `owner_mod_id` (`string`)
- `title_localized` (`table<string, string>`)
- `order` (`integer`)
- `accent_color` (`string`)
- `icon_path` (`string`)

### `ArkLivePackSpec`



- `pack_id?` (`string`)
- `id?` (`string`)
- `pack_json?` (`string`)
- `json?` (`string`)
- `after_pack_id?` (`string`)
- `before_pack_id?` (`string`)
- `cover_path?` (`string`)
- `custom_category?` (`string`)

### `ArkLivePackUnregisterOptions`



- `cascade_songs?` (`boolean`)

### `ArkLivePackUpdateSpec`



- `pack_json?` (`string|table<string, unknown>`)
- `json?` (`string|table<string, unknown>`)
- `cover_path?` (`string`)
- `after_pack_id?` (`string`)
- `before_pack_id?` (`string`)
- `custom_category?` (`string`)

### `ArkDifficultyFileMap`



`table<integer|string, string>`

### `ArkLiveSongSpec`



- `song_id?` (`string`)
- `id?` (`string`)
- `pack_id?` (`string`)
- `set?` (`string`)
- `song_json?` (`string|table<string, unknown>`)
- `json?` (`string|table<string, unknown>`)
- `directory?` (`string`)
- `aff_filename?` (`string`)
- `jacket_filename?` (`string`)
- `small_jacket_filename?` (`string`)
- `audio_filename?` (`string`)
- `preview_audio_filename?` (`string`)
- `background_filename?` (`string`)
- `revision?` (`string`)
- `rating_class?` (`integer`)
- `declared_class_mask?` (`integer`)
- `keep_local_scores?` (`boolean`)
- `aff_files?` (`ArkDifficultyFileMap`)
- `jacket_files?` (`ArkDifficultyFileMap`)
- `small_jacket_files?` (`ArkDifficultyFileMap`)
- `audio_files?` (`ArkDifficultyFileMap`)
- `background_files?` (`ArkDifficultyFileMap`)

### `ArkLiveSongUpdateSpec`



- `pack_id?` (`string`)
- `set?` (`string`)
- `song_json?` (`string|table<string, unknown>`)
- `json?` (`string|table<string, unknown>`)
- `directory?` (`string`)
- `aff_filename?` (`string`)
- `jacket_filename?` (`string`)
- `small_jacket_filename?` (`string`)
- `audio_filename?` (`string`)
- `preview_audio_filename?` (`string`)
- `background_filename?` (`string`)
- `revision?` (`string`)
- `rating_class?` (`integer`)
- `declared_class_mask?` (`integer`)
- `keep_local_scores?` (`boolean`)
- `aff_files?` (`ArkDifficultyFileMap`)
- `jacket_files?` (`ArkDifficultyFileMap`)
- `small_jacket_files?` (`ArkDifficultyFileMap`)
- `audio_files?` (`ArkDifficultyFileMap`)
- `background_files?` (`ArkDifficultyFileMap`)

### `ArkCatalogBatchFailure`



- `song_id` (`string`)
- `error` (`string`)

### `ArkCatalogBatchRegisterResult`



- `registered` (`string[]`)
- `failed` (`ArkCatalogBatchFailure[]`)
- `index_swaps` (`integer`)
- `request_id?` (`integer`)
- `receipt_id?` (`integer`)
- `catalog_revision?` (`integer`)

### `ArkCatalogBatchUnregisterResult`



- `unregistered` (`string[]`)
- `failed` (`ArkCatalogBatchFailure[]`)
- `index_swaps` (`integer`)

### `ArkCatalogCollisionReport`



- `collided` (`string[]`)
- `summary` (`string`)

### `ArkCatalogInvalidateOptions`



- `metadata?` (`boolean`)
- `covers?` (`boolean`)
- `assets?` (`boolean`)
- `song_select?` (`boolean`)
- `song_ids?` (`string[]`)
- `pack_ids?` (`string[]`)

### `ArkCatalogInvalidateResult`



- `ok` (`boolean`)
- `revision` (`integer`)
- `refreshed_list` (`boolean`)

### `ArkCatalogJsonPatchOp`



- `op` (`'set'|'delete'|'remove'|'merge'`)
- `path` (`string|(string|integer)[]`)
- `value?` (`unknown`)
- `value_json?` (`string`)

### `ArkCatalogChangeOp`



- `kind?` (`ArkCatalogRecordKind`)
- `op?` (`'insert'|'update'|'patch'|'remove'|'delete'`)
- `id?` (`string`)
- `spec?` (`ArkLiveSongSpec|ArkLivePackSpec`)
- `patch?` (`ArkLiveSongUpdateSpec|ArkLivePackUpdateSpec`)
- `json_ops?` (`ArkCatalogJsonPatchOp[]`)
- `policy?` (`'reject'|'cascade'|'reassign'`)
- `cascade_songs?` (`boolean`)
- `reassign_pack_id?` (`string`)
- `retain_assets?` (`boolean`)

### `ArkCatalogTransactionRequest`



- `expected_revision?` (`integer`)
- `verify_media?` (`boolean`)
- `strict_refs?` (`boolean`)
- `ops?` (`ArkCatalogChangeOp[]`)
- `changes?` (`ArkCatalogChangeOp[]`)

### `ArkCatalogValidationIssue`



- `code` (`string`)
- `severity` (`string`)
- `record_kind` (`string`)
- `record_id` (`string`)
- `field_path` (`string`)
- `message` (`string`)
- `op_index?` (`integer`)

### `ArkCatalogTransactionResult`



- `ok` (`boolean`)
- `previous_revision` (`integer`)
- `revision` (`integer`)
- `rolled_back` (`boolean`)
- `conflict` (`boolean`)
- `error?` (`string`)
- `affected_song_ids` (`string[]`)
- `affected_pack_ids` (`string[]`)
- `issues` (`ArkCatalogValidationIssue[]`)

### `ArkCatalogUndoOptions`



- `revision?` (`integer`)

### `ArkCatalogDifficultyUnlocks`

Per-difficulty unlock query result. Integer keys 0..4 hold unlock booleans for difficulties present on the song.

- `valid` (`boolean`)
- `song_unlocked` (`boolean`)

### `ArkCatalogFavoriteCallback`



`fun(song_id: string, pack_id: string, cell: nil, is_active: boolean): boolean?`

### `ArkCatalogCellUpdateCallback`



`fun(song_id: string, rating_class: integer, cell: ArkNode)`

### `ArkCatalogCollisionCallback`



`fun(report: ArkCatalogCollisionReport)`

### `ArkSongRef`



- `song_id` (`string`)
- `provider_mod_id?` (`string`)
- `provider?` (`string`)
- `asset_revision?` (`string`)
- `difficulty?` (`integer`)

### `ArkCatalogAssetEntry`



- `purpose` (`string`)
- `difficulty` (`integer`)
- `relative_path` (`string`)
- `host_path` (`string`)
- `vfs_path` (`string`)
- `digest` (`string`)
- `required` (`boolean`)
- `status` (`ArkCatalogAssetStatus`)
- `detail?` (`string`)

### `ArkResolvedSong`



- `found` (`boolean`)
- `origin` (`ArkCatalogSongOrigin`)
- `song_id` (`string`)
- `provider_mod_id` (`string`)
- `pack_id` (`string`)
- `catalog_revision` (`integer`)
- `asset_revision` (`string`)
- `asset_epoch` (`integer`)
- `content_digest` (`string`)
- `native_state` (`ArkCatalogNativeApplyState`)
- `native_diagnostic` (`string`)
- `playable` (`boolean`)
- `deactivated` (`boolean`)
- `pinned_count` (`integer`)
- `difficulty` (`integer`)
- `rating_class` (`integer`)
- `declared_class_mask` (`integer`)
- `directory` (`string`)
- `aff_path` (`string`)
- `aff_vfs_path` (`string`)
- `audio_path` (`string`)
- `audio_vfs_path` (`string`)
- `preview_audio_path` (`string`)
- `preview_audio_vfs_path` (`string`)
- `jacket_path` (`string`)
- `jacket_vfs_path` (`string`)
- `small_jacket_path` (`string`)
- `small_jacket_vfs_path` (`string`)
- `background_path` (`string`)
- `background_vfs_path` (`string`)
- `bg_day_path` (`string`)
- `bg_night_path` (`string`)
- `assets` (`ArkCatalogAssetEntry[]`)

### `ArkCatalogPublishOptions`



- `atomic?` (`boolean`)
- `verify_assets?` (`boolean`)
- `stage_files?` (`boolean`)
- `expected_catalog_revision?` (`integer`)

### `ArkCatalogPublishItemReceipt`



- `song_id` (`string`)
- `provider_mod_id` (`string`)
- `asset_revision` (`string`)
- `content_digest` (`string`)
- `catalog_revision` (`integer`)
- `stage` (`ArkCatalogPublishStage`)
- `native_state` (`ArkCatalogNativeApplyState`)
- `committed` (`boolean`)
- `idempotent_reuse` (`boolean`)
- `rejected` (`boolean`)
- `playable` (`boolean`)
- `diagnostic_code` (`string`)
- `error?` (`string`)
- `assets` (`ArkCatalogAssetEntry[]`)

### `ArkCatalogPublishReceipt`



- `receipt_id` (`integer`)
- `owner_mod_id` (`string`)
- `atomic_batch` (`boolean`)
- `ok` (`boolean`)
- `previous_catalog_revision` (`integer`)
- `catalog_revision` (`integer`)
- `stage` (`ArkCatalogPublishStage`)
- `native_state` (`ArkCatalogNativeApplyState`)
- `playable` (`boolean`)
- `committed_count` (`integer`)
- `idempotent_count` (`integer`)
- `failed_count` (`integer`)
- `native_pending_count` (`integer`)
- `native_applied_count` (`integer`)
- `native_failed_count` (`integer`)
- `diagnostic_code` (`string`)
- `error?` (`string`)
- `items` (`ArkCatalogPublishItemReceipt[]`)

### `ArkCatalogRevisionEvent`



- `revision` (`integer`)
- `song_ids` (`string[]`)
- `pack_ids` (`string[]`)
- `song_asset_revisions` (`table<string, string>`)
- `metadata` (`boolean`)
- `covers` (`boolean`)
- `assets` (`boolean`)
- `song_select` (`boolean`)

### `ArkCatalogRevisionCallback`



`fun(event: ArkCatalogRevisionEvent)`

### `ArkCatalogReclaimReport`



- `reclaimed_snapshots` (`integer`)
- `reclaimed_dirs` (`integer`)
- `reclaimed_index_buffers` (`integer`)
- `deferred_pinned_snapshots` (`integer`)
- `reclaimed_index_bytes` (`integer`)
- `remaining_retired_index_bytes` (`integer`)

### `ArkCatalogDeleteOptions`



- `delete_assets?` (`boolean`)
- `confined_root?` (`string`)

### `ArkInputPipelineStatus`

Read-only advanced gameplay input hook and override counts.

- `installed` (`boolean`)
- `touch_move_hooked` (`boolean`)
- `continuous_hooked` (`boolean`)
- `arctap_hit_hooked` (`boolean`)
- `autoplay_active` (`boolean`)
- `replay_playback_active` (`boolean`)
- `timing_override_active` (`boolean`)
- `gesture_rule_count` (`integer`)
- `dynamic_area_count` (`integer`)
- `touch_move_hook_count` (`integer`)
- `continuous_hook_count` (`integer`)

### `ArkActiveFinger`

Live projected touch contact in screen, sky, and ground spaces.

- `touch_id` (`integer`)
- `screen_x` (`number`)
- `screen_y` (`number`)
- `has_sky` (`boolean`)
- `sky_x?` (`number`)
- `sky_y?` (`number`)
- `has_ground` (`boolean`)
- `ground_x?` (`number`)
- `ground_z?` (`number`)

### `ArkGestureRuleSpec`



- `timing_ms?` (`integer`)
- `early_ms?` (`integer`)
- `late_ms?` (`integer`)
- `min_x?` (`number`)
- `max_x?` (`number`)
- `min_y?` (`number`)
- `max_y?` (`number`)
- `dir_x?` (`number`)
- `dir_y?` (`number`)
- `max_angle_deg?` (`number`)
- `min_displacement?` (`number`)
- `note_handle?` (`integer`)
- `judge_type?` (`integer`)

### `ArkGestureTriggerCallback`



`fun(touch_id: integer, clock_ms: integer, delta_ms: integer)`

### `ArkDynamicAreaBounds`



- `active?` (`boolean`)
- `plane?` (`"xy"|"xz"`)
- `min_x` (`number`)
- `max_x` (`number`)
- `min_v` (`number`)
- `max_v` (`number`)

### `ArkDynamicAreaEvaluator`



`fun(clock_ms: integer): ArkDynamicAreaBounds?`

### `ArkTouchMoveCallback`



`fun(clock_ms: integer, fingers: ArkActiveFinger[])`

### `ArkContinuousTickCallback`



`fun(clock_ms: integer)`

### `ArkTimingWindowOverride`



- `max_pure_ms?` (`integer`)
- `pure_ms?` (`integer`)
- `far_ms?` (`integer`)
- `lost_ms?` (`integer`)

### `ArkGameInputBlockOptions`



- `block_touch?` (`boolean`)
- `block_back_key?` (`boolean`)
- `block_keyboard?` (`boolean`)
- `allow_ui_overlays?` (`boolean`)

### `ArkDragCallback`

Design coordinates and deltas. Only false explicitly declines.

`fun(phase: integer, x: number, y: number, dx: number, dy: number): boolean?`

### `ArkModalOptions`

Scene-owned focus. At most 128 allowed nodes. Back key blocked by default.

- `owner?` (`ArkNode`)
- `block_back_key?` (`boolean`)
- `allow_nodes?` (`ArkNode[]`)
- `on_back_key?` (`fun()`)

### `ArkPoint`



- `x` (`number`)
- `y` (`number`)

### `ArkSettingCallback`

Main/GL notification, retained until off_change or removal of its owner.

`fun(id: string, option: integer, value: number)`

### `ArkCategory`



- `id` (`string`)
- `label` (`string`)
- `order` (`integer`)

### `ArkSetting`



- `id` (`string`)
- `owner_mod_id` (`string`)
- `category` (`string`)
- `title` (`string`)
- `description` (`string`)
- `type` (`string`)
- `option` (`integer`)
- `value` (`number`)
- `min` (`number`)
- `max` (`number`)
- `text` (`string`)
- `submenu_id` (`string`)
- `target_submenu_id` (`string`)
- `is_integer` (`boolean`)
- `step` (`number`)
- `requires_restart` (`boolean`)
- `declarative` (`boolean`)
- `file_mime` (`string`)
- `options` (`string[]`)

### `ArkSettingsPage`



- `hooked?` (`boolean`)
- `enabled?` (`boolean`)
- `extra_tabs?` (`integer`)

### `ArkColorRgb`



- `r?` (`integer`)
- `g?` (`integer`)
- `b?` (`integer`)

### `ArkPlatformKeyEvent`

Keyboard/back-key event dispatched to global key listeners.

- `key_code` (`integer`)
- `key_name` (`string`)
- `action` (`string`)
- `ctrl` (`boolean`)
- `shift` (`boolean`)
- `alt` (`boolean`)

### `ArkKeyEventOptions`



- `priority?` (`integer`)
- `scene_filter?` (`string|string[]`)
- `scenes?` (`string|string[]`)

### `ArkToastOptions`



- `duration?` (`number`)
- `position?` (`"top"|"bottom"`)
- `parent?` (`ArkNode`)

### `ArkPersistentOverlayOptions`



- `z_order?` (`integer`)
- `visible?` (`boolean`)
- `scenes?` (`string|string[]`)

### `ArkModTextureStats`



- `mod_id` (`string`)
- `estimated_bytes` (`integer`)
- `peak_bytes` (`integer`)
- `texture_count` (`integer`)
- `atlas_count` (`integer`)
- `active_ref_textures` (`integer`)
- `rejections` (`integer`)

### `ArkTextureMemoryStats`



- `total_bytes` (`integer`)
- `peak_bytes` (`integer`)
- `budget_bytes` (`integer`)
- `texture_count` (`integer`)
- `atlas_count` (`integer`)
- `active_ref_textures` (`integer`)
- `evictions` (`integer`)
- `gc_runs` (`integer`)
- `rejections` (`integer`)
- `per_mod` (`ArkModTextureStats[]`)

### `ArkSliderSpec`



- `x?` (`number`)
- `y?` (`number`)
- `width?` (`number`)
- `height?` (`number`)
- `min?` (`number`)
- `max?` (`number`)
- `value?` (`number`)
- `step?` (`number`)
- `z_order?` (`integer`)
- `track_color?` (`integer[]`)
- `fill_color?` (`integer[]`)
- `thumb_color?` (`integer[]`)
- `modal_only?` (`boolean`)

### `ArkNodeIdEntry`



- `handle` (`ArkNode`)
- `node_id` (`string`)
- `name` (`string`)
- `rtti` (`string`)

### `ArkNodeHitResult`



- `handle` (`ArkNode`)
- `node_id` (`string`)
- `name` (`string`)
- `rtti` (`string`)
- `z_order` (`integer`)
- `depth` (`integer`)
- `cx` (`number`)
- `cy` (`number`)
- `width` (`number`)
- `height` (`number`)
- `visible` (`boolean`)

### `ArkAxisLayoutOptions`



- `axis?` (`"row"|"column"|"horizontal"|"vertical"`)
- `direction?` (`"row"|"column"|"horizontal"|"vertical"`)
- `align?` (`"start"|"center"|"end"|"even"|"between"`)
- `main_align?` (`"start"|"center"|"end"|"even"|"between"`)
- `cross_align?` (`"start"|"center"|"end"|"even"|"between"`)
- `gap?` (`number`)
- `padding?` (`number`)
- `padding_left?` (`number`)
- `padding_right?` (`number`)
- `padding_top?` (`number`)
- `padding_bottom?` (`number`)
- `auto_scale?` (`boolean`)
- `auto_grow?` (`boolean`)
- `wrap?` (`boolean`)
- `reverse?` (`boolean`)
- `ignore_invisible?` (`boolean`)
- `respect_safe_area?` (`boolean`)
- `max_extent?` (`number`)
- `default_child_w?` (`number`)
- `default_child_h?` (`number`)

### `ArkAnchorLayoutOptions`



- `anchor?` (`string`)
- `default_anchor?` (`string`)
- `margin?` (`number`)
- `margin_top?` (`number`)
- `margin_bottom?` (`number`)
- `margin_left?` (`number`)
- `margin_right?` (`number`)
- `respect_safe_area?` (`boolean`)
- `ignore_invisible?` (`boolean`)

### `ArkUiTreeStatus`



- `bound` (`boolean`)
- `csb_hook_installed` (`boolean`)
- `factories_ready` (`boolean`)
- `indexed_rtti_vtables` (`integer`)
- `active_csb_patches` (`integer`)
- `total_csb_loads` (`integer`)

### `ArkUiNodeInspect`



- `handle` (`ArkNode`)
- `rtti` (`string`)
- `name` (`string`)
- `node_id` (`string`)
- `tag` (`integer`)
- `local_z` (`integer`)
- `child_count` (`integer`)
- `x` (`number`)
- `y` (`number`)
- `z` (`number`)
- `scale_x` (`number`)
- `scale_y` (`number`)
- `scale_z` (`number`)
- `rotation` (`number`)
- `skew_x` (`number`)
- `skew_y` (`number`)
- `anchor_x` (`number`)
- `anchor_y` (`number`)
- `width` (`number`)
- `height` (`number`)
- `opacity` (`integer`)
- `r` (`integer`)
- `g` (`integer`)
- `b` (`integer`)
- `visible` (`boolean`)
- `is_widget` (`boolean`)
- `is_layout` (`boolean`)
- `touch_enabled` (`boolean`)
- `text?` (`string`)

### `ArkUiTreeDumpEntry`



- `handle` (`ArkNode`)
- `depth` (`integer`)
- `path` (`string`)
- `name` (`string`)
- `node_id` (`string`)
- `rtti` (`string`)
- `tag` (`integer`)
- `visible` (`boolean`)
- `x` (`number`)
- `y` (`number`)
- `width` (`number`)
- `height` (`number`)

### `ArkUiTreeQuery`



- `name?` (`string`)
- `name_contains?` (`string`)
- `rtti?` (`string`)
- `rtti_contains?` (`string`)
- `tag?` (`integer`)
- `max_depth?` (`integer`)
- `limit?` (`integer`)

### `ArkCsbPatchOp`



- `path` (`string`)
- `visible?` (`boolean`)
- `x?` (`number`)
- `y?` (`number`)
- `offset_x?` (`number`)
- `offset_y?` (`number`)
- `scale_x?` (`number`)
- `scale_y?` (`number`)
- `rotation?` (`number`)
- `skew_x?` (`number`)
- `skew_y?` (`number`)
- `anchor_x?` (`number`)
- `anchor_y?` (`number`)
- `width?` (`number`)
- `height?` (`number`)
- `opacity?` (`integer`)
- `color?` (`ArkColorRgb|integer[]`)
- `z_order?` (`integer`)
- `tag?` (`integer`)
- `rename?` (`string`)
- `text?` (`string`)
- `texture?` (`string`)
- `widget_enabled?` (`boolean`)
- `touch_enabled?` (`boolean`)
- `clipping?` (`boolean`)
- `remove?` (`boolean`)

### `ArkSettingItemUpdate`



- `id` (`string`)
- `category?` (`string`)
- `title?` (`string`)
- `description?` (`string`)
- `text?` (`string`)
- `hint?` (`string`)
- `submenu_id?` (`string`)
- `target_submenu_id?` (`string`)
- `options?` (`string[]`)
- `button_label?` (`string`)
- `on_action?` (`fun()`)

### `ArkGfxStatus`

Read-only shader, screen FX, video, and presentation capability status.

- `bound` (`boolean`)
- `shader_ready` (`boolean`)
- `screen_fx_ready` (`boolean`)
- `video_ready` (`boolean`)
- `presentation_ready` (`boolean`)
- `compiled_shader_count` (`integer`)
- `render_pass_count` (`integer`)

### `ArkQuadVertex3D`

Single vertex of a Cocos2d-x Sprite 3D quad (position, RGBA8 color, UV).

- `x` (`number`)
- `y` (`number`)
- `z` (`number`)
- `r` (`integer`)
- `g` (`integer`)
- `b` (`integer`)
- `a` (`integer`)
- `u` (`number`)
- `v` (`number`)

### `ArkQuadVertex3DInput`

Partial vertex patch applied over an existing Sprite quad vertex.

- `x?` (`number`)
- `y?` (`number`)
- `z?` (`number`)
- `r?` (`integer`)
- `g?` (`integer`)
- `b?` (`integer`)
- `a?` (`integer`)
- `u?` (`number`)
- `v?` (`number`)

### `ArkShaderTarget`

Either a sprite/node handle or the literal string "screen" for the active post-process pass.

`ArkNode|"screen"`

### `ArkDialogCallback`

Main/GL completion for this instance. A request ID alone does not indicate user confirmation.

`fun(accepted: boolean, text: string, request_id: integer)`

### `ArkDirectoryStats`



- `file_count` (`integer`)
- `total_bytes` (`integer`)

### `ArkStorageFile`

Relative path and size in bytes.

- `path` (`string`)
- `size` (`integer`)
- `is_dir` (`boolean`)

### `ArkAssetStoreRecord`



- `namespace` (`string`)
- `item_id` (`string`)
- `revision` (`string`)
- `sha256` (`string`)
- `root_dir` (`string`)
- `file_count` (`integer`)
- `total_bytes` (`integer`)

### `ArkZipExtractOptions`



- `max_entries?` (`integer`)

### `ArkStoreCommitCallback`



`fun(record: ArkAssetStoreRecord?, err: string?, request_id: integer)`

### `ArkPlatformCapabilities`

Explicit per-platform capability support matrix across the four PlatformBridgeService domains (experimental, ADR-003).

- `platform` (`string`)
- `supported_mask` (`integer`)
- `file_storage_mask` (`integer`)
- `system_ui_mask` (`integer`)
- `lifecycle_input_mask` (`integer`)
- `background_task_mask` (`integer`)
- `file_picker` (`boolean`)
- `directory_picker` (`boolean`)
- `file_export` (`boolean`)
- `asset_store` (`boolean`)
- `secure_zip` (`boolean`)
- `zlib_deflate` (`boolean`)
- `alert_dialog` (`boolean`)
- `confirm_dialog` (`boolean`)
- `text_input_dialog` (`boolean`)
- `form_dialog` (`boolean`)
- `toast` (`boolean`)
- `clipboard` (`boolean`)
- `share_file` (`boolean`)
- `open_url` (`boolean`)
- `safe_area` (`boolean`)
- `window_input_block` (`boolean`)
- `key_forwarding` (`boolean`)
- `host_app_info` (`boolean`)
- `diagnostics` (`boolean`)
- `image_process` (`boolean`)
- `placeholder_cover` (`boolean`)
- `package_updater` (`boolean`)

### `ArkImportCountCallback`



`fun(file_count: integer?, err: string?, request_id: integer)`

### `ArkWebViewMode`



`"modal"|"fullscreen"|"panel"|"scene"|"hybrid_scene"|"hybrid"`

### `ArkWebViewJsonValue`

JSON-serializable Lua scalar, array, or object value exchanged across the WebView bridge.

`boolean|number|string|table<string, unknown>|unknown[]`

### `ArkWebViewStatus`



- `backend_available` (`boolean`)
- `in_gameplay` (`boolean`)
- `safe_mode` (`boolean`)
- `active_count` (`integer`)
- `max_concurrent` (`integer`)

### `ArkWebViewReplyFn`



`fun(ok: boolean, payload?: ArkWebViewJsonValue): boolean`

### `ArkWebViewMessageCallback`



`fun(event_name: string, payload: ArkWebViewJsonValue?, handle: integer)`

### `ArkWebViewInvokeCallback`



`fun(method: string, payload: ArkWebViewJsonValue?, reply: ArkWebViewReplyFn, handle: integer, req_id: integer): ArkWebViewJsonValue?, string?`

### `ArkWebViewCloseCallback`



`fun(reason: string, handle: integer)`

### `ArkWebViewReadyCallback`



`fun(handle: integer)`

### `ArkWebViewCaptureOptions`

Snapshot capture encoding and resolution scaling options.

- `format?` (`'jpg'|'png'`)
- `quality?` (`integer`)
- `scale?` (`number`)

### `ArkWebViewCaptureCallback`

Main/GL thread completion callback receiving either a local cache image path loadable by ark.ui.create_sprite or an error string.

`fun(ok: boolean, path_or_error: string, width: integer, height: integer)`

### `ArkWebViewOpenOptions`



- `entry?` (`string`)
- `entry_path?` (`string`)
- `html?` (`string`)
- `inline_html?` (`string`)
- `title?` (`string`)
- `scene_id?` (`string`)
- `scene_root?` (`ArkNode`)
- `mode?` (`ArkWebViewMode`)
- `hybrid?` (`boolean`)
- `width_ratio?` (`number`)
- `height_ratio?` (`number`)
- `transparent?` (`boolean`)
- `hidden?` (`boolean`)
- `backdrop_dismiss?` (`boolean`)
- `close_on_back?` (`boolean`)
- `close_on_gameplay?` (`boolean`)
- `gameplay_exit_grace_ms?` (`integer`)
- `allow_vfs_assets?` (`boolean`)
- `push?` (`boolean`)
- `persist_across_scenes?` (`boolean`)
- `allowed_events?` (`string[]`)
- `allowed_methods?` (`string[]`)
- `initial_data?` (`ArkWebViewJsonValue`)
- `on_message?` (`ArkWebViewMessageCallback`)
- `on_invoke?` (`ArkWebViewInvokeCallback`)
- `on_close?` (`ArkWebViewCloseCallback`)
- `on_ready?` (`ArkWebViewReadyCallback`)

### `ArkWebViewSettingsOptions`



- `category?` (`string`)
- `theme?` (`string`)
- `on_close?` (`fun()`)

### `ArkI18nStatus`

Read-only localization, active theme, and font override diagnostics.

- `mo_hooked` (`boolean`)
- `bin_loc_hooked` (`boolean`)
- `locale` (`string`)
- `translation_entries` (`integer`)
- `registered_themes` (`integer`)
- `active_theme` (`string`)
- `scoped_theme` (`string`)
- `font_overrides` (`integer`)
- `lookup_hits` (`integer`)

### `ArkThemeRewriteRule`



- `pattern` (`string`)
- `target` (`string`)
- `priority?` (`integer`)
- `match_mode?` (`"glob"|"exact"|"prefix"`)
- `exclude?` (`string|string[]`)
- `excludes?` (`string|string[]`)
- `scenes?` (`string|string[]`)

### `ArkThemeSpec`



- `name?` (`string`)
- `author?` (`string`)
- `menu_bgm?` (`string`)
- `song_select_bgm?` (`string`)
- `priority?` (`integer`)
- `assets?` (`table<string, string>`)
- `sfx?` (`table<string, string>`)
- `i18n?` (`table<string, string>`)
- `rewrite_rules?` (`ArkThemeRewriteRule[]`)

### `ArkThemeSummary`



- `id` (`string`)
- `name` (`string`)
- `author` (`string`)
- `priority` (`integer`)
- `asset_count` (`integer`)

### `ArkThemeRestoreOptions`



- `clear_base?` (`boolean`)
- `clear_scoped?` (`boolean`)
- `purge_textures?` (`boolean`)
- `scope?` (`string|string[]`)
- `scopes?` (`string|string[]`)
- `verify_paths?` (`string|string[]`)

### `ArkThemeSyncedAsset`



- `path` (`string`)
- `overridden` (`boolean`)
- `owner_mod_id` (`string`)
- `source` (`string`)

### `ArkThemeRestoreReport`



- `restored` (`boolean`)
- `had_base_theme` (`boolean`)
- `had_scoped_theme` (`boolean`)
- `path_cache_purged` (`boolean`)
- `texture_cache_purged` (`boolean`)
- `cleared_vfs_entries` (`integer`)
- `vfs_mount_generation` (`integer`)
- `synced_assets` (`ArkThemeSyncedAsset[]`)

### `ArkPartnerTransform`



- `offset_x?` (`number`)
- `offset_y?` (`number`)
- `scale?` (`number`)
- `rotation?` (`number`)

### `ArkPartnerGlobalToggles`



- `spine_enabled?` (`boolean`)
- `interaction_enabled?` (`boolean`)
- `voice_enabled?` (`boolean`)
- `lip_sync_enabled?` (`boolean`)
- `native_catalog_enabled?` (`boolean`)

### `ArkWorldReward`

Reward attached to a World Mode map step.

- `id` (`string`)
- `kind` (`string`)
- `target_id` (`string`)
- `label` (`string`)
- `amount` (`integer`)

### `ArkWorldChapterInput`

Chapter registration specification passed to ark.world.register_chapter.

- `id` (`string`)
- `title?` (`string`)
- `subtitle?` (`string`)
- `banner_path?` (`string`)
- `order?` (`integer`)

### `ArkWorldChapter`

Registered offline World Mode chapter metadata.

- `id` (`string`)
- `owner_mod_id` (`string`)
- `title` (`string`)
- `subtitle` (`string`)
- `banner_path` (`string`)
- `order` (`integer`)

### `ArkWorldStepRewardInput`

Step reward specification inside ArkWorldStepInput.

- `id` (`string`)
- `kind?` (`string`)
- `target_id?` (`string`)
- `label?` (`string`)
- `amount?` (`integer`)

### `ArkWorldStepInput`

Single step definition inside ArkWorldMapInput.

- `required_steps?` (`number`)
- `restrict_song_id?` (`string`)
- `restrict_pack_id?` (`string`)
- `restrict_difficulty?` (`integer`)
- `random_pool?` (`string[]`)
- `reward?` (`ArkWorldStepRewardInput`)

### `ArkWorldMapInput`

Map registration specification passed to ark.world.register_map.

- `id` (`string`)
- `chapter_id?` (`string`)
- `title?` (`string`)
- `description?` (`string`)
- `is_beyond?` (`boolean`)
- `repeatable?` (`boolean`)
- `steps` (`ArkWorldStepInput[]`)

### `ArkWorldStep`

Resolved World Mode step definition.

- `index` (`integer`)
- `required_steps` (`number`)
- `restrict_song_id` (`string`)
- `restrict_pack_id` (`string`)
- `restrict_difficulty` (`integer`)
- `random_pool` (`string[]`)
- `reward?` (`ArkWorldReward`)

### `ArkWorldMap`

Registered offline World Mode map definition.

- `id` (`string`)
- `chapter_id` (`string`)
- `owner_mod_id` (`string`)
- `title` (`string`)
- `description` (`string`)
- `is_beyond` (`boolean`)
- `repeatable` (`boolean`)
- `steps` (`ArkWorldStep[]`)

### `ArkWorldProgress`

Persisted offline step progress and claimed rewards for a World Mode map.

- `map_id` (`string`)
- `current_step` (`integer`)
- `step_progress` (`number`)
- `total_steps` (`number`)
- `completed` (`boolean`)
- `claimed_reward_ids` (`string[]`)

### `ArkWorldStepFormulaInput`

Input context for simulating step progress via ark.world.compute_step.

- `map_id` (`string`)
- `step_index?` (`integer`)
- `song_id?` (`string`)
- `difficulty?` (`integer`)
- `score?` (`integer`)
- `cleared?` (`boolean`)
- `partner_step_stat?` (`number`)

### `ArkWorldMapOverlayOptions`

Layout options for ark.world.render_map_overlay.

- `map_id?` (`string`)
- `origin_x?` (`number`)
- `origin_y?` (`number`)
- `tile_width?` (`number`)
- `tile_height?` (`number`)
- `tile_spacing?` (`number`)
- `max_visible_tiles?` (`integer`)
- `z_order?` (`integer`)
- `hide_native_map?` (`boolean`)

### `ArkWorldPresentationState`

Active World Mode map overlay presentation and animation state.

- `active` (`boolean`)
- `native_map_hidden` (`boolean`)
- `map_id` (`string`)
- `window_start_step` (`integer`)
- `visible_tiles` (`integer`)
- `marker_step` (`integer`)
- `animating` (`boolean`)
- `root` (`integer`)
- `marker` (`integer`)

### `ArkCourseStageSpec`

Resolved stage definition inside a registered course.

- `song_id` (`string`)
- `difficulty` (`integer`)
- `title_override?` (`string`)
- `scroll_speed` (`number?`)
- `random_pool_count` (`integer`)

### `ArkCourseSpec`

Registered custom course descriptor.

- `id` (`string`)
- `owner_mod_id` (`string`)
- `title` (`string`)
- `subtitle` (`string`)
- `badge_label` (`string`)
- `banner_path` (`string`)
- `tier` (`integer`)
- `gauge_mode` (`string`)
- `initial_hp` (`number`)
- `min_hp_clear` (`number`)
- `carryover_hp` (`boolean`)
- `min_total_score` (`integer`)
- `stages` (`ArkCourseStageSpec[]`)

### `ArkCourseStagePoolEntry`

Random stage pool entry selecting a song and optional difficulty.

- `song_id` (`string`)
- `difficulty?` (`integer`)

### `ArkCourseStageInput`

Stage specification accepted by ark.modes.register_course.

- `song_id?` (`string`)
- `difficulty?` (`integer`)
- `title_override?` (`string`)
- `aff_override?` (`string`)
- `scroll_speed?` (`number`)
- `random_pool?` (`(string|ArkCourseStagePoolEntry)[]`)

### `ArkCourseInput`

Course registration table passed to ark.modes.register_course.

- `id` (`string`)
- `title?` (`string`)
- `subtitle?` (`string`)
- `badge_label?` (`string`)
- `banner_path?` (`string`)
- `tier?` (`integer`)
- `gauge_mode?` (`string`)
- `initial_hp?` (`number`)
- `min_hp_clear?` (`number`)
- `carryover_hp?` (`boolean`)
- `min_total_score?` (`integer`)
- `stages` (`ArkCourseStageInput[]`)

### `ArkCourseProgress`

Persisted best score, HP, badge, and clear status for a course.

- `course_id` (`string`)
- `cleared` (`boolean`)
- `attempts` (`integer`)
- `best_total_score` (`integer`)
- `best_remaining_hp` (`number`)
- `best_grade` (`string`)
- `badge_earned` (`string`)
- `last_played_at` (`integer`)

### `ArkCourseResolvedStage`



- `song_id` (`string`)
- `difficulty` (`integer`)

### `ArkCourseStageResult`



- `stage_index` (`integer`)
- `song_id` (`string`)
- `difficulty` (`integer`)
- `score` (`integer`)
- `hp` (`number`)
- `max_combo` (`integer`)
- `max_pure` (`integer`)
- `pure` (`integer`)
- `far` (`integer`)
- `lost` (`integer`)
- `cleared` (`boolean`)

### `ArkCourseRun`

Active or last-completed multi-stage course run state.

- `active` (`boolean`)
- `completed` (`boolean`)
- `failed` (`boolean`)
- `awaiting_next_stage` (`boolean`)
- `run_id` (`integer`)
- `course_id` (`string`)
- `title` (`string`)
- `badge_label` (`string`)
- `gauge_mode` (`string`)
- `stage_index` (`integer`)
- `stage_count` (`integer`)
- `current_hp` (`number`)
- `total_score` (`integer`)
- `max_combo` (`integer`)
- `total_max_pure` (`integer`)
- `total_pure` (`integer`)
- `total_far` (`integer`)
- `total_lost` (`integer`)
- `grade` (`string`)
- `resolved_stages` (`ArkCourseResolvedStage[]`)
- `stage_results` (`ArkCourseStageResult[]`)

### `ArkCourseStartOptions`

Optional RNG seed and auto-launch toggle for ark.modes.start_course.

- `seed?` (`integer`)
- `auto_launch?` (`boolean`)

### `ArkCourseOverlayOptions`

Layout options for ark.modes.render_course_overlay.

- `width?` (`number`)
- `height?` (`number`)
- `z_order?` (`integer`)
- `max_visible_cards?` (`integer`)
- `hide_native_ui?` (`boolean`)

### `ArkCoursePresentationState`

Active course overlay node and selection state.

- `active` (`boolean`)
- `native_ui_hidden` (`boolean`)
- `visible_courses` (`integer`)
- `selected_course_id` (`string`)
- `root` (`integer`)

### `ArkModifierInput`

Modifier registration table passed to ark.modes.register_modifier.

- `id` (`string`)
- `name?` (`string`)
- `description?` (`string`)
- `category?` (`string`)
- `affects_gameplay?` (`boolean`)
- `conflict_group?` (`string`)
- `conflicts_with?` (`string[]`)
- `requires?` (`string[]`)
- `priority?` (`integer`)
- `expose_in_settings?` (`boolean`)
- `config?` (`table<string, string>`)

### `ArkModifierState`

Registered gameplay or visual modifier state and config.

- `id` (`string`)
- `owner_mod_id` (`string`)
- `name` (`string`)
- `description` (`string`)
- `category` (`string`)
- `affects_gameplay` (`boolean`)
- `builtin` (`boolean`)
- `enabled` (`boolean`)
- `conflict_group` (`string`)
- `conflicts_with` (`string[]`)
- `requires` (`string[]`)
- `priority` (`integer`)
- `config` (`table<string, string>`)

### `ArkModifierToggleDetails`

Lists of conflicting or dependent modifiers disabled when toggling a modifier.

- `disabled_conflicts` (`string[]`)
- `disabled_dependents` (`string[]`)

### `ArkModifiersChangedCallback`

Callback invoked when active modifier selection changes.

`fun(active_ids: string[])`

### `ArkCourseEventCallback`

Callback invoked on course lifecycle events (started, stage_cleared, completed, failed, aborted).

`fun(event: string, run: ArkCourseRun)`

### `ArkReplaySummary`

Summary metadata and score/judgement statistics for a recorded replay.

- `format_version` (`integer`)
- `replay_id` (`string`)
- `song_id` (`string`)
- `difficulty` (`integer`)
- `recorded_at` (`integer`)
- `duration_ms` (`integer`)
- `chart_revision` (`integer`)
- `active_modifiers` (`string[]`)
- `not_saved` (`boolean`)
- `total_score` (`integer`)
- `ex_score` (`integer`)
- `max_combo` (`integer`)
- `max_pure` (`integer`)
- `pure` (`integer`)
- `far` (`integer`)
- `lost` (`integer`)
- `final_hp` (`number`)
- `cleared` (`boolean`)
- `mean_delta_ms` (`number`)
- `unstable_rate` (`number`)
- `touch_count` (`integer`)
- `judge_count` (`integer`)

### `ArkReplayRecord`

Loaded replay summary and event stream counts.

- `summary` (`ArkReplaySummary`)
- `touch_count` (`integer`)
- `judge_count` (`integer`)
- `checkpoint_count` (`integer`)

### `ArkReplayPlaybackOptions`

Optional replay playback startup configuration.

- `launch_song?` (`boolean`)
- `free_camera?` (`boolean`)
- `start_ms?` (`integer`)

### `ArkFreeCameraPose`

Free-camera position and rotation offsets during replay playback.

- `pos_x?` (`number`)
- `pos_y?` (`number`)
- `pos_z?` (`number`)
- `rot_x?` (`number`)
- `rot_y?` (`number`)
- `rot_z?` (`number`)

### `ArkReplayActiveTouch`



- `id` (`integer`)
- `x` (`number`)
- `y` (`number`)

### `ArkReplayPlaybackState`

Live replay playback timeline, expected score/HP/combo, and active touches.

- `active` (`boolean`)
- `free_camera` (`boolean`)
- `replay_id` (`string`)
- `song_id` (`string`)
- `difficulty` (`integer`)
- `time_ms` (`integer`)
- `duration_ms` (`integer`)
- `expected_score` (`integer`)
- `expected_combo` (`integer`)
- `expected_hp` (`number`)
- `touch_cursor` (`integer`)
- `judge_cursor` (`integer`)
- `active_touches` (`ArkReplayActiveTouch[]`)

### `ArkReplayJudgementCounts`

Live early/late judgement breakdown for active play or replay playback.

- `active` (`boolean`)
- `playback` (`boolean`)
- `time_ms` (`integer`)
- `late_lost` (`integer`)
- `late_far` (`integer`)
- `late_pure` (`integer`)
- `pure` (`integer`)
- `early_pure` (`integer`)
- `early_far` (`integer`)
- `early_lost` (`integer`)

### `ArkGhostPaceSnapshot`

Live score, EX score, combo, and HP pace comparison against the active ghost.

- `active` (`boolean`)
- `ghost_id` (`string`)
- `ghost_label` (`string`)
- `time_ms` (`integer`)
- `live_score` (`integer`)
- `ghost_score` (`integer`)
- `score_delta` (`integer`)
- `live_ex_score` (`integer`)
- `ghost_ex_score` (`integer`)
- `ex_delta` (`integer`)
- `live_combo` (`integer`)
- `ghost_combo` (`integer`)
- `combo_delta` (`integer`)
- `ghost_hp` (`number`)
- `progress_ratio` (`number`)
- `pace_sign` (`integer`)
- `pace_status` (`string`)
- `ghost_max_pure` (`integer`)
- `ghost_pure` (`integer`)
- `ghost_far` (`integer`)
- `ghost_lost` (`integer`)

### `ArkGhostUpdateCallback`

Callback invoked when ghost pace updates during gameplay.

`fun(pace: ArkGhostPaceSnapshot)`

### `ArkReplayRecordedCallback`

Callback invoked when a replay finishes recording and is saved.

`fun(summary: ArkReplaySummary)`

### `ArkNetProgress`

Per-attempt progress. Unknown total_bytes, fraction or eta_ms is -1. Completion requires the final response.

- `state` (`'queued'|'running'|'retrying'|'finishing'|'completed'|'failed'`)
- `bytes_received` (`integer`)
- `total_bytes` (`integer`)
- `fraction` (`number`)
- `bytes_per_second` (`number`)
- `eta_ms` (`integer`)
- `attempt` (`integer`)
- `max_attempts` (`integer`)
- `retry_in_ms` (`integer`)

### `ArkNetCredentialSpec`

An opaque secret of up to 32768 bytes, scoped by caller, HTTPS origin and slot. Only save accepts a value.

- `op` (`'save'|'load'|'clear'`)
- `origin` (`string`)
- `slot` (`string`)
- `value?` (`string`)

### `ArkHttpResponse`



- `status` (`integer`)
- `body` (`string`)
- `error?` (`string`)
- `headers?` (`table<string, string>`)
- `set_cookies` (`string[]`)
- `final_url?` (`string`)
- `downloaded_path?` (`string`)
- `sha256?` (`string`)
- `bytes_received` (`integer`)
- `attempts` (`integer`)

### `ArkHttpOptions`

Set url or endpoint plus path. GET and HEAD permit 0 to 3 retries. For disk transfers supply download_path and optionally the exact expected_bytes.

- `url?` (`string`)
- `endpoint?` (`string`)
- `path?` (`string`)
- `method?` (`string`)
- `body?` (`string`)
- `headers?` (`table<string, string>`)
- `download_path?` (`string`)
- `dest_path?` (`string`)
- `expected_sha256?` (`string`)
- `expected_bytes?` (`integer`)
- `max_body_bytes?` (`integer`)
- `max_retries?` (`integer`)
- `follow_redirects?` (`boolean`)
- `max_redirects?` (`integer`)
- `connect_timeout_ms?` (`integer`)
- `read_timeout_ms?` (`integer`)
- `total_timeout_ms?` (`integer`)

### `ArkDiagnosticsStatus`

Current first-party diagnostics session, crash detection, pending queue, and uploader status.

- `pending_count` (`integer`)
- `auto_upload` (`boolean`)
- `previous_crash_detected` (`boolean`)
- `safe_mode` (`boolean`)
- `upload_in_flight` (`boolean`)
- `session_id` (`string`)
- `previous_session_id` (`string`)
- `server_url` (`string`)
- `upload_state` (`string`)
- `last_export_path` (`string`)

### `ArkUpdaterStatus`

Current first-party updater state, release metadata, progress, and last message.

- `progress_percent` (`integer`)
- `current_version_code` (`integer`)
- `available_version_code` (`integer`)
- `update_available` (`boolean`)
- `busy` (`boolean`)
- `requires_native_repack` (`boolean`)
- `safe_mode` (`boolean`)
- `state` (`string`)
- `platform` (`string`)
- `current_version` (`string`)
- `available_version` (`string`)
- `manifest_url` (`string`)
- `mirror_url` (`string`)
- `ios_handoff` (`string`)
- `last_message` (`string`)
- `last_output_path` (`string`)

### `ArkScenecontrolStatus`

Active ScGraph IR status, capability degradation summary, and Lua compiler availability.

- `ready` (`boolean`)
- `has_active_graph` (`boolean`)
- `lua_compiler_available` (`boolean`)
- `feature_flags` (`integer`)
- `required_context` (`integer`)
- `node_count` (`integer`)
- `controller_count` (`integer`)
- `runnable_controllers` (`integer`)
- `degraded_controllers` (`integer`)
- `active_source_id` (`string`)

### `ArkArcpkgImportSummary`

Summary of imported levels, packs, and scenecontrol assets from an ArcCreate .arcpkg archive.

- `level_count` (`integer`)
- `pack_count` (`integer`)
- `difficulty_count` (`integer`)
- `has_lua_scenecontrol` (`boolean`)
- `has_compiled_scenecontrol` (`boolean`)
- `first_song_id` (`string`)
- `first_output_dir` (`string`)

### `ArkActiveScene`

Primary scene snapshot or a live custom proxy. A retired proxy loses its root. No launch confirmation.

- `name` (`string`)
- `custom` (`boolean`)
- `valid` (`boolean`)
- `root?` (`ArkNode`)

### `ArkAudioRate`

Requested, applied, and measured multipliers stay distinct. Check has_applied_rate, fallback_active, interrupted, and diagnostic_code.

- `requested_rate` (`number`)
- `applied_rate` (`number`)
- `has_applied_rate` (`boolean`)
- `measured_rate?` (`number`)
- `source_rate` (`number`)
- `source_override` (`boolean`)
- `pitch_dsp_stages` (`integer`)
- `pitch_preserve` (`boolean`)
- `fallback_active` (`boolean`)
- `channel_resolved` (`boolean`)
- `interrupted` (`boolean`)
- `source_generation` (`integer`)
- `write_version` (`integer`)
- `diagnostic_code` (`string`)

### `ArkAudioScope`

Logical audio source scope.

`'unknown'|'menu_bgm'|'gameplay_song'|'preview'|'ui_sfx'`

### `ArkAudioStatus`

Read-only snapshot of active audio backend readiness, source generation, scope, playback position/length, and control ownership.

- `scope` (`ArkAudioScope`)
- `source_generation` (`integer`)
- `monotonic_ms` (`integer`)
- `position_ms` (`integer`)
- `length_ms` (`integer`)
- `active_bgm_channel` (`integer`)
- `mixer_resume_swallowed` (`integer`)
- `backend_ready` (`boolean`)
- `provider_ready` (`boolean`)
- `channel_resolved` (`boolean`)
- `interrupted` (`boolean`)
- `playing` (`boolean`)
- `paused` (`boolean`)
- `bgm_control_busy` (`boolean`)
- `bgm_control_owned` (`boolean`)
- `song_control_busy` (`boolean`)
- `song_control_owned` (`boolean`)

### `ArkAudioStateEventKind`



`'none'|'source_changed'|'channel_rebuilt'|'interrupted'|'recovered'|'rate_changed'|'degraded'|'control_changed'`

### `ArkAudioStateEvent`

Main-thread deduplicated audio state notification delivered outside internal locks.

- `kind` (`ArkAudioStateEventKind`)
- `sequence` (`integer`)
- `source_generation` (`integer`)
- `monotonic_ms` (`integer`)
- `scope` (`ArkAudioScope`)
- `applied_rate` (`number`)
- `measured_rate?` (`number`)
- `interrupted` (`boolean`)
- `fallback_active` (`boolean`)
- `channel_resolved` (`boolean`)
- `diagnostic_code` (`string`)

### `ArkAudioStateCallback`

Main-thread audio state change listener. Safe to unsubscribe inside the callback.

`fun(event: ArkAudioStateEvent)`

### `ArkWaveformState`



`'unknown'|'queued'|'decoding'|'succeeded'|'failed'|'cancelled'|'timed_out'`

### `ArkWaveformStatus`

Current lifecycle status for a bounded async waveform extraction request.

- `request_id` (`integer`)
- `state` (`ArkWaveformState`)
- `duration_ms` (`integer`)
- `ok` (`boolean`)
- `cache_hit` (`boolean`)
- `terminal` (`boolean`)
- `error` (`string`)

### `ArkWaveSource`

Supply a logical song ID or a resolvable path. Difficulty defaults to -1.

- `song_id?` (`string`)
- `difficulty?` (`integer`)
- `path?` (`string`)

### `ArkWaveOptions`

256 bins clamped to 16..4096. Default window starts at 0 ms and ends at -1 (entire source).

- `bins?` (`integer`)
- `start_ms?` (`integer`)
- `end_ms?` (`integer`)
- `mode?` (`'peak'|'rms'`)

### `ArkWaveResult`



- `ok` (`boolean`)
- `duration_ms?` (`integer`)
- `sample_rate?` (`integer`)
- `channels?` (`integer`)
- `cache_hit?` (`boolean`)
- `bins` (`number[]`)
- `error?` (`string`)

### `ArkWaveCallback`

Main-thread completion for a live owner. Discard stale requests when changing songs.

`fun(result: ArkWaveResult)`

### `ArkSongSelection`

Copied model, not launch evidence. No service yields active=false, empty IDs and difficulty=2. Sequence and revisions are independent.

- `active` (`boolean`)
- `song_id` (`string`) Logical ID, never a visible row index.
- `pack_id` (`string`)
- `difficulty` (`integer`) Rating class 0..4. Check active and song_id before interpreting it.
- `partner_id` (`integer`)
- `native_ui_hidden` (`boolean`)
- `selection_seq` (`integer`)
- `scene_generation` (`integer`)
- `model_revision` (`integer`)
- `catalog_revision` (`integer`)
- `catalog_loaded` (`boolean`)
- `programmatic` (`boolean`)

### `ArkSongFilter`

Side and difficulty use -1 for any. Rating bounds default to 0 and 99.

- `pack_id` (`string`)
- `query` (`string`)
- `side` (`integer`)
- `min_rating` (`integer`)
- `max_rating` (`integer`)
- `difficulty` (`integer`)
- `custom_only` (`boolean`)
- `cleared_only` (`boolean`)
- `uncleared_only` (`boolean`)

### `ArkSongFilterOptions`

Omitted fields use new filter defaults. Invalid integer fields are ignored.

- `pack_id?` (`string`)
- `query?` (`string`)
- `side?` (`integer`)
- `min_rating?` (`integer`)
- `max_rating?` (`integer`)
- `difficulty?` (`integer`)
- `custom_only?` (`boolean`)
- `cleared_only?` (`boolean`)
- `uncleared_only?` (`boolean`)

### `ArkSongSortKey`



`'default'|'title'|'artist'|'rating'|'date'|'score'|'clear_lamp'`

### `ArkSongSort`



- `key` (`ArkSongSortKey`)
- `ascending` (`boolean`)

### `ArkDisplayOverride`



- `title?` (`string`)
- `artist?` (`string`)
- `difficulty_text?` (`string`)
- `jacket?` (`string`)

### `ArkVisibleSong`



- `id` (`string`)
- `title_localized` (`table<string, string>`)
- `artist` (`string`)
- `bpm` (`string`)
- `bpm_base` (`number`)
- `pack_id` (`string`)
- `side` (`integer`)
- `bg` (`string`)
- `bg_inverse` (`string`)
- `source_localized` (`table<string, string>`)
- `remote_dl` (`boolean`)
- `world_unlock` (`boolean`)
- `byd_local_unlock` (`boolean`)
- `no_stream` (`boolean`)
- `date` (`integer`)
- `version` (`string`)
- `audio_preview` (`integer`)
- `audio_preview_end` (`integer`)
- `is_custom` (`boolean`)
- `difficulties` (`ArkSongDifficulty[]`)
- `display_title` (`string`)
- `display_artist` (`string`)
- `display_jacket` (`string`)
- `best_score` (`integer`)
- `best_lamp` (`string`)
- `best_grade` (`string`)
- `play_count` (`integer`)
- `unlocked` (`boolean`)
- `lock_hint` (`string`)
- `title` (`string`)

### `ArkSongDifficulty`



- `rating_class` (`integer`)
- `chart_designer` (`string`)
- `jacket_designer` (`string`)
- `rating` (`integer`)
- `rating_plus` (`boolean`)
- `jacket_override` (`boolean`)
- `audio_override` (`boolean`)
- `title_override` (`string`)
- `bpm_override` (`string`)
- `bg` (`string`)
- `bg_inverse` (`string`)
- `title_localized` (`table<string, string>`)
- `artist` (`string`)
- `jacket_night` (`string`)
- `date` (`integer`)
- `version` (`string`)
- `hidden_until` (`string`)
- `rating_class_alias?` (`integer`)

### `ArkVisiblePack`



- `id` (`string`)
- `name_localized` (`table<string, string>`)
- `description_localized` (`table<string, string>`)
- `pack_parent` (`string`)
- `section` (`string`)
- `img` (`string`)
- `cutout_pack_image` (`boolean`)
- `is_extend_pack` (`boolean`)
- `plus_character` (`integer`)
- `custom_category` (`string`)
- `custom_banner` (`boolean`)
- `is_custom` (`boolean`)
- `song_ids` (`string[]`)
- `visible_song_count` (`integer`)
- `cleared_song_count` (`integer`)
- `name` (`string`)

### `ArkSelectionCallback`

Main/GL model notification. Owned by the registering instance. Use off_selection_changed when available.

`fun(selection: ArkSongSelection)`

### `ArkLaunchOptions`

Mode defaults to 0. Gameplay overrides also require offline eligibility and timeline_control.

- `game_mode?` (`integer`)
- `partner_id?` (`integer`)
- `side?` (`integer`)
- `scroll_speed?` (`number`)
- `aff_override?` (`string`)
- `track_texture?` (`string`)
- `background?` (`string`)
- `title?` (`string`)
- `artist?` (`string`)
- `difficulty_text?` (`string`)
- `jacket?` (`string`)
- `transition?` (`ArkSceneTransitionKind`)
- `song_banner?` (`boolean`)
- `shutter_style?` (`integer`)

### `ArkLaunchSpec`

Normal mode. Zero or omitted timeout uses 15000 ms. Reuse a key only with identical input.

- `game_mode?` (`integer`)
- `partner_id?` (`integer`)
- `side?` (`integer`)
- `scroll_speed?` (`number`)
- `aff_override?` (`string`)
- `track_texture?` (`string`)
- `background?` (`string`)
- `title?` (`string`)
- `artist?` (`string`)
- `difficulty_text?` (`string`)
- `jacket?` (`string`)
- `transition?` (`ArkSceneTransitionKind`)
- `song_banner?` (`boolean`)
- `shutter_style?` (`integer`)
- `provider?` (`string`)
- `asset_revision?` (`string`)
- `expected_scene_generation?` (`integer`)
- `expected_catalog_revision?` (`integer`)
- `idempotency_key?` (`string`)
- `timeout_ms?` (`integer`)

### `ArkLaunchRequest`



- `song_id` (`string`)
- `difficulty` (`integer`)
- `game_mode` (`integer`)
- `programmatic` (`boolean`)
- `partner_id` (`integer`)
- `has_aff_override` (`boolean`)
- `scroll_speed` (`number`)

### `ArkLastLaunch`

Default-initialized record if unavailable. Does not provide a run ID or final outcome.

- `song_id` (`string`)
- `difficulty` (`integer`)
- `game_mode` (`integer`)
- `programmatic` (`boolean`)
- `partner_id` (`integer`)
- `has_aff_override` (`boolean`)
- `scroll_speed` (`number`)

### `ArkPlayResult`

Generated play result, without confirmation of saving or delivery.

- `song_id` (`string`)
- `difficulty` (`integer`)
- `score` (`integer`)
- `hp` (`number`)
- `combo` (`integer`)
- `max_pure` (`integer`)
- `pure` (`integer`)
- `far` (`integer`)
- `lost` (`integer`)
- `cleared` (`boolean`)
- `track_lost` (`boolean`)

### `ArkIntro`



- `layer` (`string`)
- `root` (`ArkNode`)
- `song_id` (`string`)
- `difficulty` (`integer`)

### `ArkCompletedRun`



- `song_id` (`string`)
- `pack_id` (`string`)
- `difficulty` (`integer`)
- `game_mode` (`integer`)
- `partner_id` (`integer`)
- `score` (`integer`)
- `max_pure` (`integer`)
- `pure` (`integer`)
- `far` (`integer`)
- `lost` (`integer`)
- `max_combo` (`integer`)
- `hp` (`number`)
- `clear_lamp` (`string`)
- `grade` (`string`)
- `is_new_best` (`boolean`)
- `is_new_lamp` (`boolean`)
- `not_saved` (`boolean`)
- `is_custom_song` (`boolean`)
- `timestamp` (`integer`)
- `run_id` (`integer`)
- `request_id` (`integer`)
- `scene_generation` (`integer`)
- `catalog_revision` (`integer`)
- `asset_revision` (`string`)

### `ArkHistoryBest`



- `song_id` (`string`)
- `difficulty` (`integer`)
- `best_score` (`integer`)
- `best_lamp` (`string`)
- `best_grade` (`string`)
- `max_pure` (`integer`)
- `pure` (`integer`)
- `far` (`integer`)
- `lost` (`integer`)
- `max_combo` (`integer`)
- `play_count` (`integer`)
- `clear_count` (`integer`)
- `updated_epoch` (`integer`)

### `ArkOfflineProfile`



- `display_name` (`string`)
- `selected_partner_id` (`integer`)
- `total_plays` (`integer`)
- `total_clears` (`integer`)
- `total_full_recalls` (`integer`)
- `total_pure_memories` (`integer`)
- `unique_charts_played` (`integer`)

### `ArkSceneStateListener`



`fun(snapshot: ArkSceneState)`

### `ArkReceiptPhase`



`'preparing'|'committed'|'awaiting_confirmation'|'succeeded'|'failed'|'cancelled'|'timed_out'|'unconfirmed'`

### `ArkTransitionState`



`'none'|'pending'|'completed'|'cancelled'|'superseded'`

### `ArkSceneTransitionKind`

Scene transition presentation mode: 'none' swaps immediately (for custom Cocos/shader/WebView transitions); 'shutter' wraps with vanilla TransitionShutter.

`'none'|'shutter'`

### `ArkSceneRole`

Structural role of a scene or layer (main scenes vs overlay layers like PauseLayer vs embedded children like TopBar).

`'main'|'overlay'|'embedded'`

### `ArkSceneOpenOptions`

Presentation options for ark.scenes.open.

- `mode?` (`'push'|'replace'`)
- `transition?` (`ArkSceneTransitionKind`)
- `shutter_style?` (`integer`)

### `ArkNativeSceneOpenOptions`

Presentation options for ark.scenes.open_native.

- `transition?` (`ArkSceneTransitionKind`)
- `shutter_style?` (`integer`)

### `ArkNativeTransitionPhase`



`'idle'|'closing'|'midpoint'|'opening'|'custom'`

### `ArkNativeTransitionState`

Live state of the kernel single-flight scene transition lock (vanilla shutter or mod-owned custom transition).

- `active` (`boolean`)
- `phase` (`ArkNativeTransitionPhase`)
- `from_scene` (`string`)
- `to_scene` (`string`)
- `transition_id` (`integer`)
- `shutter_style` (`integer`)
- `used_shutter` (`boolean`)
- `redirected` (`boolean`)
- `custom_owned` (`boolean`)
- `custom_owner_mod` (`string`)

### `ArkSceneTransitionCapabilities`

Runtime-probed scene and transition primitives supported on the current game binary.

- `custom_scenes` (`boolean`)
- `shutter_transition` (`boolean`)
- `song_banner_shutter` (`boolean`)
- `return_route_redirect` (`boolean`)
- `persistent_overlay` (`boolean`)
- `native_start_scene` (`boolean`)
- `native_main_menu` (`boolean`)
- `native_song_select` (`boolean`)

### `ArkReturnRouteInterceptContext`

Context passed to ArkReturnRouteSpec.on_intercept when deferring a native Director::replaceScene.

- `route_id` (`integer`)
- `from` (`string`)
- `intercepted` (`string`)
- `target` (`string`)
- `transition` (`ArkSceneTransitionKind`)
- `params?` (`unknown`)

### `ArkReturnRouteSpec`

Declarative kernel return route rule intercepting Director::replaceScene; set on_intercept to defer switching until a custom transition finishes.

- `intercept` (`string|string[]`)
- `from?` (`string|string[]`)
- `keep_across?` (`string|string[]`)
- `target?` (`string`)
- `params?` (`unknown`)
- `transition?` (`ArkSceneTransitionKind`)
- `shutter_style?` (`integer`)
- `once?` (`boolean`)
- `on_intercept?` (`fun(ctx: ArkReturnRouteInterceptContext): boolean?`)

### `ArkReturnRouteInfo`



- `id` (`integer`)
- `owner_mod_id` (`string`)
- `intercept` (`string[]`)
- `from` (`string[]`)
- `keep_across` (`string[]`)
- `target` (`string`)
- `transition` (`ArkSceneTransitionKind`)
- `shutter_style` (`integer`)
- `once` (`boolean`)
- `deferred?` (`boolean`)

### `ArkSceneState`



- `name` (`string`)
- `top_name` (`string`)
- `generation` (`integer`)
- `top_generation` (`integer`)
- `sequence` (`integer`)
- `main_root` (`integer`)
- `top_root` (`integer`)
- `phase` (`string`)
- `ready` (`boolean`)
- `interactive` (`boolean`)
- `paused` (`boolean`)
- `blocked` (`string`)
- `transition_id` (`integer`)
- `transition_state` (`ArkTransitionState`)
- `from_root` (`integer`)
- `to_root` (`integer`)

### `ArkBorrowedMount`



- `token` (`integer`)
- `root` (`ArkNode`)
- `generation` (`integer`)

### `ArkSceneTypeInfo`



- `id` (`string`)
- `owner_mod_id` (`string`)
- `description` (`string`)
- `objects` (`string[]`)

### `ArkSceneTypeSpec`



- `description?` (`string`)
- `objects?` (`table<string, table<string, unknown>>`)
- `on_create?` (`fun(scene: ArkActiveScene, params: unknown)`)
- `on_enter?` (`fun(scene: ArkActiveScene, params: unknown)`)
- `on_update?` (`fun(scene: ArkActiveScene, dt: number)`)
- `on_exit?` (`fun(scene: ArkActiveScene)`)

### `ArkHistoryInput`



- `song_id` (`string`)
- `pack_id?` (`string`)
- `difficulty?` (`integer`)
- `game_mode?` (`integer`)
- `partner_id?` (`integer`)
- `score?` (`integer`)
- `max_pure?` (`integer`)
- `pure?` (`integer`)
- `far?` (`integer`)
- `lost?` (`integer`)
- `max_combo?` (`integer`)
- `hp?` (`number`)
- `clear_lamp?` (`string`)
- `is_custom_song?` (`boolean`)

### `ArkNativeBest`



- `song_id` (`string`)
- `difficulty` (`integer`)
- `best_score` (`integer`)
- `score` (`integer`)
- `clear_type` (`integer`)
- `best_lamp` (`string`)
- `best_grade` (`string`)
- `max_pure` (`integer`)
- `pure` (`integer`)
- `far` (`integer`)
- `lost` (`integer`)
- `updated_epoch` (`integer`)

### `ArkMigrationOptions`



- `dry_run?` (`boolean`)
- `purge_st3?` (`boolean`)
- `backup?` (`boolean`)
- `song_ids?` (`string[]`)

### `ArkMigrationResult`



- `ok` (`boolean`)
- `dry_run?` (`boolean`)
- `purged?` (`boolean`)
- `backup_path?` (`string`)
- `error?` (`string`)
- `song_ids?` (`string[]`)
- `matched_records?` (`integer`)
- `matched_songs?` (`integer`)
- `merged_records?` (`integer`)

### `ArkLaunchReceipt`



- `request_id` (`integer`)
- `phase` (`ArkReceiptPhase`)
- `run_id` (`integer`)
- `scene_generation` (`integer`)
- `game_generation` (`integer`)
- `source_generation` (`integer`)
- `catalog_revision` (`integer`)
- `asset_epoch` (`integer`)
- `asset_revision` (`string`)
- `provider` (`string`)
- `song_id` (`string`)
- `difficulty` (`integer`)
- `diagnostic` (`string`)
- `retryable` (`boolean`)

### `ArkRunSnapshot`



- `run_id` (`integer`)
- `scene_generation` (`integer`)
- `game_generation` (`integer`)
- `chart_revision` (`integer`)
- `song_id` (`string`)
- `difficulty` (`integer`)
- `catalog_revision` (`integer`)
- `asset_revision` (`string`)
- `request_id` (`integer`)
- `attributed` (`boolean`)
- `settled` (`boolean`)

## `ark`

Core ArkModLoader runtime info, logging, and constants *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.log` | `stable` | `standard` | - | `any` | `0.1` | `ArkHostAPI.log` | `(level_or_msg: string, msg?: string)` — Write a message to the ArkModLoader log |
| `ark.get_sandbox_mode` | `stable` | `standard` | - | `any` | `0.1` | `ArkHostAPI.get_sandbox_mode` | `() -> 'standard' \| 'offline'` — Query active sandbox mode |
| `ark.get_build_id` | `stable` | `standard` | - | `any` | `0.1` | - | `() -> string` — Query detected target game ELF Build-ID |
| `ark.get_version` | `stable` | `standard` | - | `any` | `0.1` | - | `() -> string` — Query ArkModLoader runtime version |

## `ark.aff`

AFF chart parsing, mutation, and serialization *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.aff.parse` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(text: string) -> ArkAffDocument` — Parse AFF with warnings, source_line and inclusive one-based byte ranges source_start..source_end for headers, group declarations and events, raw arc arctype and editable headers. Keep source_headers and source_arctype intact for round trips. |
| `ark.aff.serialize` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(doc: ArkAffDocument) -> string` — Serialize normalized AFF. Edited arctype takes precedence over is_skyline. Editing headers updates the last occurrence, removing a key removes all its occurrences. |

## `ark.anomaly`

SpecialSceneModifier policies and timeline events *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.anomaly.set_policy` | `stable` | `offline` | `ARK_CAP_ANOMALY_VISUAL` | `main_gl` | `0.1` | - |  |
| `ark.anomaly.on_event` | `stable` | `offline` | `ARK_CAP_ANOMALY_VISUAL` | `main_gl` | `0.1` | - |  |
| `ark.anomaly.load_specialscene_json` | `stable` | `offline` | `ARK_CAP_ANOMALY_VISUAL` | `main_gl` | `0.1` | - |  |
| `ark.anomaly.unregister_specialscene` | `stable` | `offline` | `ARK_CAP_ANOMALY_VISUAL` | `main_gl` | `0.1` | - |  |
| `ark.anomaly.on_specialscene_action` | `stable` | `offline` | `ARK_CAP_ANOMALY_VISUAL` | `main_gl` | `0.1` | - |  |

## `ark.audio`

FMOD BGM/SFX playback, rate control, and SFX resolvers *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.audio.is_ready` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `() -> boolean` — True if the native backend or provider is ready. False without a service. Read-only, no automatic gate. |
| `ark.audio.play_sfx` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | `ArkGameplayAPI.play_sfx` | `(id?: integer) -> boolean` — Defaults id=13. |
| `ark.audio.play_sfx_file` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(path: string, loop?: boolean, volume?: number) -> boolean` |
| `ark.audio.stop_sfx_file` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(path: string) -> boolean` |
| `ark.audio.preload_sfx_file` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(path: string) -> boolean` |
| `ark.audio.set_sfx_volume` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(path: string, volume: number) -> boolean` |
| `ark.audio.load_bgm` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(path: string, channel?: integer) -> boolean` — Defaults channel=0. |
| `ark.audio.play_bgm` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(loop?: boolean, start_ms?: integer, channel?: integer) -> boolean` — Defaults loop=true, start_ms=0, channel=0. |
| `ark.audio.unload_bgm` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(channel?: integer) -> boolean` — Defaults channel=0. |
| `ark.audio.set_bgm_volume` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(volume: number, channel?: integer) -> boolean` — Defaults channel=0. |
| `ark.audio.set_bgm_paused` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(paused: boolean, channel?: integer) -> boolean` — Defaults channel=0. |
| `ark.audio.get_bgm_position` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(channel?: integer) -> integer` — Channel defaults to 0. Position in milliseconds, zero also represents missing service. — Defaults channel=0. |
| `ark.audio.set_bgm_position` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(position_ms: integer, channel?: integer) -> boolean` — Defaults channel=0. |
| `ark.audio.set_rate` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(rate: number) -> boolean` — Active BGM only. Requires audio_control, rechecked before mutation. Not a chart rate setter. |
| `ark.audio.get_length_ms` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(song_id?: string) -> integer` — Active BGM without ID or loaded custom song with ID. Zero when unavailable. |
| `ark.audio.get_song_length_ms` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(song_id?: string) -> integer` — Same source selection and millisecond fallback as get_length_ms. |
| `ark.audio.add_sfx_resolver` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(callback: fun(path: string): string?, priority?: integer) -> integer` |
| `ark.audio.remove_sfx_resolver` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `(token: integer) -> boolean` |
| `ark.audio.has_sfx_hook` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `0.1` | - | `() -> boolean` |
| `ark.audio.set_pitch_preserve` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `1.1` | - | `(enabled: boolean) -> boolean` — Enable or disable FMOD PitchShift DSP pitch preservation (auto-cascades dual DSP below 0.5x and above 2.0x up to 2.50x) |
| `ark.audio.is_pitch_preserve` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `1.1` | - | `() -> boolean` — Return whether pitch preservation is currently enabled |
| `ark.audio.get_rate_status` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `2.3` | - | `() -> ArkAudioRate` — Return requested and applied timeline rates, source_override, source_rate (source ms per media ms), PitchShift stages and fallback diagnostics |
| `ark.audio.extract_waveform` | `stable` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `1.1` | - | `(source: ArkWaveSource, opts: ArkWaveOptions\|nil, callback: ArkWaveCallback) -> integer?, string?` — Returns a request ID on acceptance or nil and an error. No public cancel method. Owner teardown invalidates delivery. — Overload fun(source: ArkWaveSource, callback: ArkWaveCallback): integer?, string? |
| `ark.audio.set_bgm_source_override` | `experimental` | `offline` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `1.1` | `ArkRuntimeServicesAPI.audio_set_bgm_source_override` | `(song_id: string, difficulty: integer, rate: number, host_audio_path?: string) -> boolean` — Register or clear a pre-rendered local BGM asset on the original source timeline for a song, difficulty, and playback rate |
| `ark.audio.acquire_bgm_control` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `() -> boolean` — Acquire exclusive BGM control, suppressing native menu/song-select BGM overlaps until released |
| `ark.audio.release_bgm_control` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `() -> boolean` — Release exclusive BGM control held by the calling mod |
| `ark.audio.stop_all_bgm` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `() -> boolean` — Pause and mute all native FMOD BGM slots cleanly without invalidating AudioManager handles |
| `ark.audio.get_status` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkAudioAPI.get_status` | `() -> ArkAudioStatus` — Read-only audio backend, scope, source generation, position/length, interruption, and control ownership snapshot (experimental, ADR-003) |
| `ark.audio.cancel_waveform` | `experimental` | `standard` | `ARK_CAP_AUDIO_CONTROL` | `main_gl` | `1.1` | `ArkAudioAPI.cancel_waveform` | `(request_id: integer) -> boolean` — Cancel an in-flight waveform extraction owned by this mod (experimental, ADR-003) |
| `ark.audio.get_waveform_status` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkAudioAPI.get_waveform_status` | `(request_id: integer) -> ArkWaveformStatus?` — Query the lifecycle status of a waveform extraction request owned by this mod (experimental, ADR-003) |
| `ark.audio.on_state_changed` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkAudioAPI.subscribe_audio_state` | `(callback: ArkAudioStateCallback) -> integer` — Subscribe to main-thread deduplicated audio state changes (source/channel/interrupt/recovery/rate/degrade). Returns non-zero token or 0 on failure (experimental, ADR-003) |
| `ark.audio.off_state_changed` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkAudioAPI.unsubscribe_audio_state` | `(token: integer) -> boolean` — Unsubscribe a previously registered audio state listener; safe inside the callback (experimental, ADR-003) |

## `ark.catalog`

Song/pack catalog lookup and hot registration *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.catalog.reload` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `() -> boolean` — Reload and re-index the song and pack catalog from VFS and live overlays |
| `ark.catalog.list_packs` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `() -> ArkVisiblePack[]` — List all indexed official and custom packs |
| `ark.catalog.get_pack` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(pack_id: string) -> ArkVisiblePack?` — Look up a single pack by pack_id |
| `ark.catalog.list_songs` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(filter?: ArkCatalogSongFilter) -> ArkVisibleSong[]` — List indexed songs matching an optional filter |
| `ark.catalog.get_song` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(song_id: string) -> ArkVisibleSong?` — Look up a single indexed song by song_id |
| `ark.catalog.get_chart_path` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(song_id: string, rating_class?: integer) -> string` — Return the canonical VFS chart .aff path for a song and difficulty (default 2) |
| `ark.catalog.get_jacket_path` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(song_id: string, rating_class?: integer) -> string` — Return the canonical VFS jacket image path for a song and optional difficulty |
| `ark.catalog.get_audio_path` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(song_id: string, rating_class?: integer) -> string` — Return the canonical VFS audio path for a song and optional difficulty |
| `ark.catalog.read_record_json` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(kind: ArkCatalogRecordKind, id: string) -> string?` — Read a complete normalized song or pack JSON object, including extension fields. Live registrations take precedence over the indexed catalog. |
| `ark.catalog.read_aff` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(song_id: string, rating_class?: integer) -> string?` — Read the raw .aff chart text for a song and difficulty (default 2) |
| `ark.catalog.resolve_bg_path` | `stable` | `standard` | - | `main_gl` | `2.2` | - | `(song_id: string, difficulty?: integer\|ArkCatalogBgResolveOptions, opts?: ArkCatalogBgResolveOptions) -> string?` — Resolve final canonical background VFS path honoring difficulty bg, bg_daynight, bg_inverse, and song bg |
| `ark.catalog.define_custom_category` | `stable` | `standard` | - | `main_gl` | `2.2` | - | `(category_id: string, spec: ArkCatalogCustomCategorySpec) -> boolean, string?` — Define or update a custom category metadata record for custom packs |
| `ark.catalog.remove_custom_category` | `stable` | `standard` | - | `main_gl` | `2.2` | - | `(category_id: string) -> boolean` — Remove a custom category owned by this mod |
| `ark.catalog.list_custom_categories` | `stable` | `standard` | - | `main_gl` | `2.2` | - | `() -> ArkCatalogCustomCategory[]` — List all defined custom categories sorted by order and id |
| `ark.catalog.set_custom_score_policy` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(policy: ArkScorePolicy) -> boolean, string?` — Set the score storage isolation policy for custom songs |
| `ark.catalog.get_custom_score_policy` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `() -> ArkScorePolicy` — Return the active score storage isolation policy for custom songs |
| `ark.catalog.get_score_isolation_status` | `stable` | `standard` | - | `main_gl` | `3.2.1` | - | `() -> ArkScoreIsolation` — Inspect native ScoreManager isolated-score hook status, active policy, and st3 custom-row diagnostics |
| `ark.catalog.purge_custom_scores` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(song_ids: string\|string[]) -> boolean, string?` — Purge isolated or stray custom song scores for one or more custom song IDs |
| `ark.catalog.hot_register_pack` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkLiveCatalogAPI.hot_register_pack` | `(spec: ArkLivePackSpec) -> boolean, string?` — Hot-register a custom pack into the live catalog |
| `ark.catalog.hot_unregister_pack` | `stable` | `standard` | - | `main_gl` | `2.2` | `ArkLiveCatalogAPI.hot_unregister_pack` | `(pack_id: string, opts?: boolean\|ArkLivePackUnregisterOptions) -> boolean, string?` — Hot-unregister a mod-owned custom pack (optionally cascading its custom songs) |
| `ark.catalog.hot_update_pack` | `stable` | `standard` | - | `main_gl` | `2.2` | `ArkLiveCatalogAPI.hot_update_pack` | `(pack_id: string, patch: ArkLivePackUpdateSpec) -> boolean, string?` — Hot-update a mod-owned custom pack's JSON metadata, cover, custom category, or ordering |
| `ark.catalog.move_custom_song` | `stable` | `standard` | - | `main_gl` | `2.2` | `ArkLiveCatalogAPI.move_custom_song` | `(song_id: string, target_pack_id: string) -> boolean, string?` — Move a mod-owned custom song between custom packs (refuses official songs and packs) |
| `ark.catalog.set_pack_cover` | `stable` | `standard` | - | `main_gl` | `2.2` | `ArkLiveCatalogAPI.set_pack_cover` | `(pack_id: string, host_image_path: string) -> boolean, string?` — Attach or replace a custom pack's cover image via scoped VFS routing |
| `ark.catalog.set_pack_hidden` | `stable` | `standard` | - | `main_gl` | `3.1` | - | `(pack_id: string, hidden: boolean) -> boolean, string?` — Hide or restore a pack in the live native pack list without mutating packs_by_id or official unlocks; automatically restored when the calling mod unloads |
| `ark.catalog.is_pack_hidden` | `stable` | `standard` | - | `main_gl` | `3.1` | - | `(pack_id: string) -> boolean` — Return true if the given pack_id is currently hidden from the live native pack list by any active mod |
| `ark.catalog.list_hidden_packs` | `stable` | `standard` | - | `main_gl` | `3.1` | - | `() -> string[]` — Return sorted pack IDs currently hidden from the live native pack list |
| `ark.catalog.hot_register_song` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkLiveCatalogAPI.hot_register_song` | `(spec: ArkLiveSongSpec) -> boolean, string?` — Hot-register a custom song into the live catalog (idempotent on identical provider, song_id, revision, and content) |
| `ark.catalog.hot_update_song` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(song_id: string, patch: ArkLiveSongUpdateSpec) -> boolean, string?` — Atomically update a hot-registered custom song's JSON metadata, pack assignment, or mounted assets in place, preserving prior state on failure. |
| `ark.catalog.get_revision` | `stable` | `standard` | - | `main_gl` | `1.3` | `ArkLiveCatalogAPI.get_catalog_revision` | `() -> integer` — Return the current monotonic catalog revision for optimistic concurrency checks. |
| `ark.catalog.invalidate` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(opts?: ArkCatalogInvalidateOptions) -> ArkCatalogInvalidateResult` — Invalidate catalog metadata, cover texture caches, mounted assets, and song-select pointer/list caches by dependency scope. |
| `ark.catalog.validate_changes` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(request: ArkCatalogTransactionRequest) -> ArkCatalogTransactionResult` — Dry-run validate a batch of catalog insert/update/patch/remove operations, reporting duplicate IDs, difficulty errors, pack_parent cycles, dangling refs, media checks, and JSON pointer paths without mutating state. |
| `ark.catalog.apply_changes` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(request: ArkCatalogTransactionRequest) -> ArkCatalogTransactionResult` — Atomically validate and commit multi-record custom song/pack changes with optimistic revision conflict detection, automatic rollback on failure, and undo journal recording. |
| `ark.catalog.undo_changes` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(opts?: integer\|ArkCatalogUndoOptions) -> ArkCatalogTransactionResult` — Undo the caller's most recent committed catalog transaction (or a specific committed revision), publishing a new monotonic revision and restoring prior records and VFS mounts atomically. |
| `ark.catalog.hot_register_songs` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(specs: ArkLiveSongSpec[]) -> ArkCatalogBatchRegisterResult?, string?` — Hot-register a batch of custom songs into the live catalog |
| `ark.catalog.hot_unregister_song` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkLiveCatalogAPI.hot_unregister_song` | `(song_id: string) -> boolean, string?` — Hot-unregister a single custom song from the live catalog |
| `ark.catalog.hot_unregister_songs` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(song_ids: string[]) -> ArkCatalogBatchUnregisterResult?, string?` — Hot-unregister a batch of custom songs from the live catalog |
| `ark.catalog.refresh_song_list` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkLiveCatalogAPI.refresh_song_list` | `() -> boolean` — Trigger an immediate SongListLayer refresh if SongSelectScene is active |
| `ark.catalog.check_official_collisions` | `experimental` | `standard` | - | `main_gl` | `0.1` | - | `(candidate_ids?: string\|string[]) -> ArkCatalogCollisionReport` — Check candidate (or all custom) song IDs against official catalog and evict collisions |
| `ark.catalog.on_custom_favorite` | `experimental` | `standard` | - | `main_gl` | `0.1` | - | `(cb: ArkCatalogFavoriteCallback, priority?: integer) -> integer` — Subscribe to favorite button clicks on custom songs |
| `ark.catalog.unregister_custom_favorite` | `experimental` | `standard` | - | `main_gl` | `0.1` | - | `(handle: integer) -> boolean` — Unregister a custom favorite click listener |
| `ark.catalog.on_custom_cell_update` | `experimental` | `standard` | - | `main_gl` | `0.1` | `ArkLiveCatalogAPI.on_custom_cell_update` | `(cb: ArkCatalogCellUpdateCallback, priority?: integer) -> integer` — Subscribe to SongSelectionCell updates for custom songs |
| `ark.catalog.unregister_custom_cell_update` | `experimental` | `standard` | - | `main_gl` | `0.1` | - | `(handle: integer) -> boolean` — Unregister a custom cell update listener |
| `ark.catalog.on_collision_notice` | `experimental` | `standard` | - | `main_gl` | `0.1` | `ArkLiveCatalogAPI.on_collision_notice` | `(cb: ArkCatalogCollisionCallback) -> integer` — Subscribe to official song ID collision eviction notices |
| `ark.catalog.unregister_collision_notice` | `experimental` | `standard` | - | `main_gl` | `0.1` | `ArkLiveCatalogAPI.unregister_collision_notice` | `(handle: integer) -> boolean` — Unregister a collision notice listener |
| `ark.catalog.live_status` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `() -> ArkLiveCatalog` |
| `ark.catalog.set_pack_order` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `(pack_ids: string[]) -> boolean, string?` — Reorder the live native Arcaea pack list to match a custom pack ID sequence |
| `ark.catalog.get_pack_order` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `() -> string[]` — Return the currently active custom pack ID order override |
| `ark.catalog.get_difficulty_unlocks` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `(song_id: string) -> ArkCatalogDifficultyUnlocks` — Query live native per-difficulty unlock state (0..4) for a song via SongDifficulty::isUnlocked |
| `ark.catalog.resolve_song` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkLiveCatalogAPI.resolve_song_ref` | `(ref: string\|ArkSongRef, difficulty?: integer) -> ArkResolvedSong?` — F08 unified read-only song resolution returning logical identity, catalog/asset revisions, decoupled native visibility, and canonical asset paths |
| `ark.catalog.publish_batch` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkLiveCatalogAPI.publish_songs_batch_v2` | `(specs: ArkLiveSongSpec[], opts?: ArkCatalogPublishOptions) -> ArkCatalogPublishReceipt` — Run the 6-stage catalog publish pipeline (parse, preflight, stage, atomic commit, decoupled native apply, deferred reclaim) with structured per-item receipts |
| `ark.catalog.publish_status` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkLiveCatalogAPI.get_publish_receipt` | `(receipt_id: integer) -> ArkCatalogPublishReceipt?` — Query the latest native-apply and visibility status for a previous publish receipt |
| `ark.catalog.on_revision_changed` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkLiveCatalogAPI.subscribe_catalog_changed` | `(cb: ArkCatalogRevisionCallback) -> integer` — Subscribe to monotonic catalog revision change notifications (delivered out of lock and auto-cleaned on mod unload) |
| `ark.catalog.off_revision_changed` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkLiveCatalogAPI.unsubscribe_catalog_changed` | `(handle: integer) -> boolean` — Unsubscribe from catalog revision change notifications |
| `ark.catalog.pin_song` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkLiveCatalogAPI.pin_song_snapshot` | `(song_id: string, difficulty?: integer) -> integer?, ArkResolvedSong?` — Acquire an immutable pinned song snapshot lease protecting its revision assets from mid-run deletion or VFS teardown |
| `ark.catalog.release_song_pin` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkLiveCatalogAPI.release_song_snapshot` | `(pin_handle: integer) -> boolean` — Release a previously acquired pinned song snapshot lease and trigger deferred reclamation when unpinned |
| `ark.catalog.reclaim_retired` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkLiveCatalogAPI.reclaim_retired_resources` | `() -> ArkCatalogReclaimReport` — Reclaim unpinned retired song snapshots, deferred asset directories, and retired native index buffers |
| `ark.catalog.delete_song` | `experimental` | `standard` | - | `main_gl` | `1.1` | - | `(song_id: string, opts?: ArkCatalogDeleteOptions) -> boolean, string?` — Explicitly delete a mod-owned custom song (distinguished from mod-unload deactivation), deferring asset directory removal while active runs hold pins |

## `ark.chart_pipeline`

4-stage native chart compilation pipeline hooks *(since `0.5`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.chart_pipeline.is_ready` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkChartPipelineAPI.is_ready` |  |
| `ark.chart_pipeline.status` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - | `() -> table` — Inspect installed stages, aff_parse_hooked, ast_parse_hooked, arc_mesh_hooked, arc_material_hooked and scene_control/camera_control/authored_arctap gate availability independently of requested rules. |
| `ark.chart_pipeline.set_extended_ast_mode` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkChartPipelineAPI.set_extended_ast_mode` |  |
| `ark.chart_pipeline.set_authored_arctap_spans` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.chart_pipeline.set_extended_chart_rules` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.chart_pipeline.get_extended_chart_rules` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.chart_pipeline.register_directive` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkChartPipelineAPI.register_directive` |  |
| `ark.chart_pipeline.on_timinggroup_attrs` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.chart_pipeline.on_chart_build` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.chart_pipeline.on_aff_preprocess` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - | `(fn: function, priority?: integer) -> integer` — Register fn(text, context) returning replacement text or nil. Context has origin and pass_id. song_id, difficulty, scene_generation, revision and parse_mode are present only when known. |
| `ark.chart_pipeline.sky_ranges` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.chart_pipeline.parse_timinggroup_attrs` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |
| `ark.chart_pipeline.unregister` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - |  |

## `ark.charts`

Custom chart registration and offline isolation *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.charts.register` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.1` | - | `(song_id: string, song_json: string, pack_id?: string, pack_json?: string, chart_dir?: string) -> boolean, string?` — Register a static custom chart entry with offline score isolation |

## `ark.diagnostics`

First-party launch diagnostics, crash log export & resumable HTTPS report uploader *(since `1.2`)*

Requires the optional extension/diagnostics provider. Check the namespace before use. Captured functions return nil and an error after unload. Resolve again after reload.

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.diagnostics.status` | `stable` | `standard` | - | `any` | `1.2` | `ArkDiagnosticsAPI.get_status` | `() -> ArkDiagnosticsStatus` — Returns current diagnostics session, crash detection, pending queue count, and upload state. |
| `ark.diagnostics.record` | `stable` | `standard` | - | `any` | `1.2` | `ArkDiagnosticsAPI.record_section` | `ark.diagnostics.record(section: string, text: string) -> boolean, string?` — Appends or writes a diagnostic section log into the active launch session. |
| `ark.diagnostics.export_logs` | `stable` | `standard` | `ARK_CAP_PLATFORM_UI` | `any` | `1.2` | `ArkDiagnosticsAPI.export_logs_to_dir` | `ark.diagnostics.export_logs(dest_dir?: string) -> boolean, string, string` — Exports previous and current launch logs atomically to dest_dir (or configured/default directory) and copies/notifies the exported file. — Capability gate returns nil and an error on denial. |
| `ark.diagnostics.configure` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `any` | `1.2` | `ArkDiagnosticsAPI.configure_uploader` | `ark.diagnostics.configure(server_url: string, upload_token?: string, auto_upload?: boolean) -> boolean, string?` — Configures HTTPS crash report receiver URL, Bearer upload token, and auto-upload flag. — Capability gate returns nil and an error on denial. |
| `ark.diagnostics.upload_now` | `stable` | `standard` | `ARK_CAP_NET_ROUTE` | `any` | `1.2` | `ArkDiagnosticsAPI.trigger_upload_now` | `ark.diagnostics.upload_now() -> boolean, string?` — Triggers an immediate upload attempt for pending crash reports. — Capability gate returns nil and an error on denial. |
| `ark.diagnostics.queue_report` | `stable` | `standard` | - | `any` | `1.2` | `ArkDiagnosticsAPI.queue_crash_report` | `ark.diagnostics.queue_report(reason?: string) -> string\|nil, string?` — Snapshots current and previous launch sessions into the pending crash report queue. |
| `ark.diagnostics.set_export_dir` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `any` | `1.3` | `ArkDiagnosticsAPI.set_export_dir` | `ark.diagnostics.set_export_dir(dest_dir: string) -> boolean, string?` — Configures a persistent custom directory for diagnostic log exports (empty string resets to OS directory picker/default). — Capability gate returns nil and an error on denial. |
| `ark.diagnostics.get_export_dir` | `stable` | `standard` | - | `any` | `1.3` | `ArkDiagnosticsAPI.get_export_dir` | `ark.diagnostics.get_export_dir() -> string` — Returns the configured custom diagnostic log export directory (empty string if using OS directory picker/default). |
| `ark.diagnostics.export_logs_to_picked_dir` | `stable` | `standard` | `ARK_CAP_PLATFORM_UI` | `any` | `1.3` | - | `ark.diagnostics.export_logs_to_picked_dir() -> boolean, string` — Snapshots logs and opens the OS directory picker (Android SAF / iOS Files) so the user can choose an accessible export folder. — Capability gate returns nil and an error on denial. |

## `ark.dispatch`

Synchronous JSON request and response between Mods *(since `2.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.dispatch.register` | `stable` | `standard` | - | `main_gl` | `2.1` | `ArkDispatchAPI.register_handler` | `(channel: string, handler: ArkDispatchHandler, opts?: ArkDispatchOptions) -> boolean` — Channel owners choose the JSON schema. The handler is retained until owner teardown. |
| `ark.dispatch.call` | `stable` | `standard` | - | `main_gl` | `2.1` | `ArkDispatchAPI.call` | `(channel: string, payload: any, opts?: ArkDispatchOptions) -> any, string?` — Channel-specific JSON values. Success returns one value, including nil for null. Failure returns nil and a code. |

## `ark.events`

Lifecycle, scene, note judgement, and per-frame event hooks *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.events.on_note_judged` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkGameplayAPI.subscribe_note_judged` | `(callback: ArkJudgementCallback, options?: ArkEventOptions) -> void` — Registers an instance-owned callback. No token or return values. With options, callback flags control propagation. |
| `ark.events.on_gl_ready` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(callback: fun(): ArkEventResult, options?: ArkEventOptions) -> void` — Registers an instance-owned callback. No token or return values. With options, callback flags control propagation. |
| `ark.events.on_scene_init` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(callback: ArkSceneCallback, options?: ArkEventOptions) -> void` — Registers an instance-owned callback. No token or return values. With options, callback flags control propagation. |
| `ark.events.on_scene_enter` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkHostLifecycleAPI.subscribe_scene_enter` | `(callback: ArkSceneCallback, options?: ArkEventOptions) -> void` — Registers an instance-owned callback. No token or return values. With options, callback flags control propagation. |
| `ark.events.on_scene_exit` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkHostLifecycleAPI.subscribe_scene_exit` | `(callback: ArkSceneCallback, options?: ArkEventOptions) -> void` — Registers an instance-owned callback. No token or return values. With options, callback flags control propagation. |
| `ark.events.on_frame` | `stable` | `standard` | - | `main_gl` | `0.1` | `ArkHostLifecycleAPI.subscribe_frame_tick` | `(callback: ArkFrameCallback, options?: ArkEventOptions) -> void` — Registers an instance-owned callback. No token or return values. With options, callback flags control propagation. |

## `ark.fx`

Frame-driven tween and visual effect presets *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.fx.fade` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, from_alpha: integer, to_alpha: integer, duration_sec: number, ease?: string, delay_sec?: number) -> integer` |
| `ark.fx.move` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, to_x: number, to_y: number, duration_sec: number, ease?: string, delay_sec?: number) -> integer` |
| `ark.fx.scale` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, to_sx: number, to_sy: number, duration_sec: number, ease?: string, delay_sec?: number) -> integer` |
| `ark.fx.rotate` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, from_deg: number, to_deg: number, duration_sec: number, ease?: string, delay_sec?: number) -> integer` |
| `ark.fx.shake` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, intensity_px: number, duration_sec: number) -> integer` |
| `ark.fx.flash` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, peak_opacity: integer, duration_sec: number) -> integer` |
| `ark.fx.pulse` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, min_scale: number, max_scale: number, half_period_sec: number) -> integer` |
| `ark.fx.bar_to` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(bar: ArkNode, to_progress: number, duration_sec: number, ease?: string) -> integer` |
| `ark.fx.shader_float` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, uniform: string, from_val: number, to_val: number, duration_sec: number, ease?: string) -> integer` |
| `ark.fx.cancel` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(tween_id: integer) -> boolean` |
| `ark.fx.cancel_node` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode) -> integer` |

## `ark.game`

Live GameScene state, telemetry, timeline seek/rewind, and 3D tracks *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.game.is_active` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> boolean` |
| `ark.game.get_time_ms` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> integer` |
| `ark.game.get_hp` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> number` |
| `ark.game.get_state` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGameplayAPI.get_gameplay_snapshot` | `() -> ArkGameState` |
| `ark.game.set_hp` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(hp: number) -> boolean` |
| `ark.game.add_hp` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(delta: number) -> boolean` |
| `ark.game.end_game` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(track_lost: boolean) -> boolean` |
| `ark.game.set_not_saved` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(enabled: boolean) -> boolean` — Cannot release already latched run protection. |
| `ark.game.get_not_saved_state` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(run_id?: integer) -> ArkNotSavedState` — Read-only. No automatic capability gate. Absent, zero and non-integer values select the current run. An unknown integer omits receipt. Top-level fields always describe current state. |
| `ark.game.get_ui_layer` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> integer` — Borrowed handle, zero if unavailable. |
| `ark.game.get_hp_bar` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> integer` |
| `ark.game.get_track_layer` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> integer` |
| `ark.game.get_track_camera_mask` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> integer` |
| `ark.game.register_track_lane` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGeometryAPI.register_track_lane` | `(track: ArkNode, id: string, spec: ArkTrackLaneSpec) -> integer` |
| `ark.game.unregister_track_lane` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGeometryAPI.unregister_track_lane` | `(lane: integer) -> boolean` |
| `ark.game.set_track_lane_mesh` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGeometryAPI.set_track_lane_mesh` | `(lane: integer, vertices: ArkTrackMeshVertex[]) -> boolean` |
| `ark.game.register_mesh_3d` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(track: ArkNode, id: string) -> integer` |
| `ark.game.set_mesh_3d` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(mesh: integer, vertices: ArkTrackMesh3DVertex[]) -> boolean` |
| `ark.game.unregister_mesh_3d` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(mesh: integer) -> boolean` |
| `ark.game.pick_track_lane` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGeometryAPI.pick_track_lane` | `(x: number, y: number) -> ArkTrackHit?` |
| `ark.game.get_track_lane_quad` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGeometryAPI.get_track_lane_quad` | `(lane: integer) -> ArkTrackVec3[]?` |
| `ark.game.read_track_touches` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGeometryAPI.read_track_touches` | `(after?: integer) -> ArkTrackTouch[]` |
| `ark.game.project_world_to_screen` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGeometryAPI.project_world_to_screen` | `(x: number, y: number, z: number) -> number, number, boolean, number` |
| `ark.game.get_active_notes` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(past_ms?: integer, future_ms?: integer, include_judged?: boolean, include_screen_hitbox?: boolean) -> ArkActiveNote[]` |
| `ark.game.get_scene` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(root?: ArkNode) -> ArkGameScene?` — Nil for an absent scene or mismatched root. |
| `ark.game.draw_hitboxes` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(draw_node: ArkNode, past_ms?: integer, future_ms?: integer, line_width?: number, include_sky?: boolean) -> integer` |
| `ark.game.seek` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGameplayAPI.seek_to_ms` | `(target_ms: integer, reset_notes?: boolean, reset_score?: boolean) -> boolean` — Bidirectional GameScene seek in chart ms. reset_notes defaults to true; reset_score defaults to false. |
| `ark.game.set_time_frozen` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(frozen: boolean, frozen_ms?: integer) -> boolean` — Defaults frozen_ms=-1. |
| `ark.game.is_time_frozen` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> boolean` |
| `ark.game.set_finish_suppressed` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(suppressed: boolean) -> boolean` |
| `ark.game.is_finish_suppressed` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> boolean` |
| `ark.game.set_blank_sandbox` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(enabled: boolean) -> boolean` |
| `ark.game.is_blank_sandbox` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> boolean` |
| `ark.game.exit_sandbox` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> boolean` |
| `ark.game.spawn_sandbox` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(options?: ArkSandboxOptions) -> boolean, string?` |
| `ark.game.has_pending_sandbox` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> boolean` |
| `ark.game.set_side` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(side: integer, track_texture?: string, background_texture?: string, root?: ArkNode) -> boolean` |
| `ark.game.set_background` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(texture_path: string, root?: ArkNode) -> boolean` |
| `ark.game.set_metadata` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(title?: string, artist?: string, difficulty_text?: string, jacket_path?: string, root?: ArkNode) -> boolean` |
| `ark.game.get_chart_revision` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(root?: ArkNode) -> integer` |
| `ark.game.get_chart_aff` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(root?: ArkNode) -> string?` |
| `ark.game.get_chart_doc` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(root?: ArkNode) -> ArkAffDocument?` |
| `ark.game.apply_chart_aff` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | `ArkGameplayAPI.apply_chart_aff` | `(aff_text: string, opts?: ArkChartEditOptions) -> boolean, integer\|string` |
| `ark.game.edit_chart` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(ops: ArkChartMutationOp[], opts?: ArkChartEditOptions) -> boolean, integer\|string` |
| `ark.game.add_note` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(event: ArkAffEvent, opts?: ArkChartEditOptions) -> boolean, integer\|string` |
| `ark.game.update_note` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(index: integer, event: ArkAffEvent, opts?: ArkChartEditOptions) -> boolean, integer\|string` |
| `ark.game.remove_note` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(index: integer, opts?: ArkChartEditOptions) -> boolean, integer\|string` |
| `ark.game.get_scroll_speed` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(root?: ArkNode) -> number?, number?, number?, number?` |
| `ark.game.get_track_depth_at` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(time_ms: integer, timing_group: integer, reference_ms: integer) -> number?` |
| `ark.game.set_scroll_speed` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(speed: number, opts?: ArkChartEditOptions) -> boolean, integer\|string` |
| `ark.game.set_bpm_base` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(bpm?: number, opts?: ArkChartEditOptions) -> boolean, integer\|string` |
| `ark.game.has_hot_rebuild` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> boolean` |
| `ark.game.timeline_ready` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> boolean` — Timing availability only. Does not acquire control. |
| `ark.game.get_telemetry` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> ArkTelemetry` |
| `ark.game.set_clock_rate` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(rate: number) -> boolean` — Finite rates clamp to 0.25 through 2.50. Bad argument types raise. Missing service, denial or joint control conflict returns false. |
| `ark.game.get_clock_rate` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> number` — Logical chart multiplier, 1.0 without timing. Audio fallback can limit the effective rate. |
| `ark.game.set_preserve_scroll_speed` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(enabled: boolean) -> boolean` |
| `ark.game.get_preserve_scroll_speed` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> boolean` |
| `ark.game.get_chart_time_ms` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> integer` — Chart milliseconds from timing or gameplay, zero if neither exists. |
| `ark.game.set_note_hide_before_ms` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(cutoff_ms?: integer) -> boolean` — Signed 32-bit chart ms. Omit to clear the lower cutoff. — Defaults cutoff_ms=INT32_MIN. |
| `ark.game.seek_to` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(target_ms: integer, with_audio?: boolean) -> boolean` — Signed 32-bit chart ms. Audio synchronization defaults to true. — Defaults with_audio=true. |
| `ark.game.restart_at` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `(target_ms: integer) -> boolean` — Signed 32-bit chart ms. Acceptance is not confirmation of a new scene. |
| `ark.game.is_relaunching` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `0.1` | - | `() -> boolean` — Polling state cannot confirm successful entry. |
| `ark.game.prepare_segment` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `1.1` | `ArkGameplayAPI.prepare_segment` | `(start_ms: integer, opts?: ArkSegmentOptions) -> boolean` — Prepare a practice segment with real-time wall-clock lead-in, 6K enwiden freeze, in-place pre-A suppression, and optional strict_end_ms B cutoff |
| `ark.game.set_timing_policy` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `1.1` | `ArkGameplayAPI.set_timing_policy` | `(opts: ArkTimingPatch) -> boolean` — Patch clock policy: sample_interval_ms (-1 auto, 0 every tick), deadband_ms, max_step_ms, hard_sync_ms, reject_drift_ms (0 disabled), sample_at_unity (read-only at 1x), scale_device_offset and smooth_audio_sync. |
| `ark.game.set_no_fail` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.2` | `ArkGameplayAPI.set_no_fail` | `(enabled: boolean) -> boolean` — Override the active offline game's native No-Fail flag or restore its original value |
| `ark.game.is_no_fail` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.2` | `ArkGameplayAPI.is_no_fail` | `() -> boolean` — Read the active offline game's native No-Fail flag |
| `ark.game.quit_to_song_select` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.2` | `ArkGameplayAPI.quit_to_song_select` | `() -> boolean` — Exit an active offline game through the native quit route and latch NOT SAVED |
| `ark.game.set_judgement_suppressed` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.2` | `ArkGameplayAPI.set_judgement_suppressed` | `(enabled: boolean, opts?: ArkJudgementSuppressOptions) -> boolean` — Independently suppress judgement settlement, visual feedback, and hit sounds in an offline session |
| `ark.game.get_clock_sample` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `1.3` | - | `() -> ArkClockSample?` — Read the last cached audio clock observation without polling. Reports sequence, monotonic_ms, chart_ms, audio_ms, audio_origin_ms, drift_ms, correction_ms and rejected. Nil until sampled or after reset. |
| `ark.game.get_timing_policy` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `1.1` | - | `() -> ArkTimingPolicy` — Query the active GameplayTimingService offset scaling and smooth audio sync policy |
| `ark.game.set_note_hide_after_ms` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.3` | - | `(cutoff_ms?: integer) -> boolean` — Signed 32-bit chart ms. Omit to clear the upper cutoff. — Defaults cutoff_ms=INT32_MAX. |
| `ark.game.get_note_hide_after_ms` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.3` | - | `() -> integer` — Return the active strict B upper-bound cutoff timestamp in milliseconds (INT32_MAX when disabled) |
| `ark.game.get_scene_generation` | `stable` | `standard` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.3` | - | `() -> integer` — Return the monotonic GameScene generation counter incremented on each scene attach |
| `ark.game.get_eligibility` | `stable` | `standard` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.3` | `ArkGameplayAPI.get_eligibility` | `() -> ArkEligibility` — Read session eligibility and capability_version. The preview, practice and no_fail records report supported, ready, permitted, eligible, busy, reason and retryable for this caller. Writes check again. |
| `ark.game.preview_seek` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.3` | `ArkGameplayAPI.execute_preview_transaction` | `(req: ArkPreviewOptions\|integer, preview_id?: integer) -> ArkPreviewResult` — Execute a confirmable paused preview seek transaction with stale-ID rejection, atomic rollback, and irreversible NOT SAVED latch |
| `ark.game.cancel_preview` | `stable` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `2.3` | `ArkGameplayAPI.cancel_preview` | `(restore_ms?: integer) -> ArkPreviewResult` — Cancel an active preview session, restoring timeline to the original anchor while keeping BGM paused and NOT SAVED latched |
| `ark.game.apply_playback` | `experimental` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `1.1` | `ArkTimingAPI.apply_playback_plan` | `(plan: ArkPlaybackPlanSpec) -> ArkPlaybackPlanReceipt` — Submit a unified single-commit recoverable playback plan with pre-write protection and reverse compensation on partial failure (experimental, ADR-003) |
| `ark.game.get_playback_status` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkTimingAPI.get_playback_plan_status` | `(plan_id?: integer) -> ArkPlaybackPlanReceipt?` — Query the current or named playback plan receipt without mutating state (experimental, ADR-003) |
| `ark.game.cancel_playback` | `experimental` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `1.1` | `ArkTimingAPI.cancel_playback_plan` | `(plan_id?: integer) -> ArkPlaybackPlanReceipt` — Cancel an in-flight asynchronous playback plan; returns existing terminal receipt if already settled (experimental, ADR-003) |
| `ark.game.recover_playback` | `experimental` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `1.1` | `ArkTimingAPI.recover_playback` | `(force_clear?: boolean) -> ArkPlaybackPlanReceipt` — Explicitly recover from held_failure and optionally clear active timeline controls owned by this mod (experimental, ADR-003) |
| `ark.game.request_restart` | `experimental` | `offline` | `ARK_CAP_TIMELINE_CONTROL` | `main_gl` | `1.1` | `ArkTimingAPI.request_restart` | `(start_ms: integer, opts?: ArkRestartOptions) -> ArkPlaybackPlanReceipt` — Request an asynchronously confirmed GameScene restart awaiting next generation plus valid clock and audio evidence (experimental, ADR-003) |
| `ark.game.get_timeline_status` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkTimingAPI.get_timeline_status` | `() -> ArkTimelineStatus` — Read-only timeline status snapshot including A/B bounds, generations, write version, control lease, and held_failure state (experimental, ADR-003) |
| `ark.game.frame_geometry` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkGeometryAPI.get_frame_geometry` | `() -> ArkFrameGeometrySnapshot` — Read-only per-frame unified geometry snapshot shared by layout, hit-test, drag, overlay draw, gameplay, and WebView (experimental, ADR-003) |
| `ark.game.project_points` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkGeometryAPI.project_batch` | `(points: ArkTrackVec3[], expected_scene_generation?: integer) -> ArkProjectedPoint[]?, string?` — Batch-project 3D world points to design-space screen coordinates using the current frame geometry snapshot (experimental, ADR-003) |
| `ark.game.unproject_points` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkGeometryAPI.unproject_batch` | `(points: ArkPoint[], expected_scene_generation?: integer) -> ArkWorldRay[]?, string?` — Batch-unproject design-space screen points to 3D world rays using the cached inverse view-projection matrix (experimental, ADR-003) |
| `ark.game.on_viewport_changed` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkGeometryAPI.subscribe_viewport_changed` | `(cb: ArkViewportChangedCallback) -> integer` — Subscribe to viewport, rotation, pixel-ratio, or safe-area changes; auto-released on mod unload (experimental, ADR-003) |
| `ark.game.off_viewport_changed` | `experimental` | `standard` | - | `main_gl` | `1.1` | `ArkGeometryAPI.unsubscribe_viewport_changed` | `(token: integer) -> boolean` — Unsubscribe a viewport-changed listener by token (experimental, ADR-003) |

## `ark.gfx`

Dynamic GLSL shaders, screen FX, 3D quads, video, and presentation masks *(since `0.5`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.gfx.is_ready` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | `ArkGraphicsMediaAPI.is_ready` | `() -> boolean` — Return true when the graphics/media subsystem is bound and ready. |
| `ark.gfx.status` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `() -> ArkGfxStatus` — Query shader, screen FX, video, presentation readiness, and active shader/pass counts. |
| `ark.gfx.compile_shader` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(key: string, fragment_source: string) -> boolean` — Compile and cache a fragment GLSL shader under key. |
| `ark.gfx.compile_shader_file` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(key: string, vfs_path: string) -> boolean` — Load and compile a fragment GLSL shader from VFS under key. |
| `ark.gfx.apply_node_shader` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(node: ArkNode, key: string) -> boolean` — Attach a compiled shader program to a managed UI/sprite node handle. |
| `ark.gfx.apply_screen_shader` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | `ArkGraphicsMediaAPI.apply_screen_shader` | `(key: string) -> boolean` — Activate a compiled full-screen post-processing shader pass. |
| `ark.gfx.clear_screen_shader` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | `ArkGraphicsMediaAPI.clear_screen_shader` | `() -> boolean` — Remove any active full-screen post-processing shader pass. |
| `ark.gfx.set_shader_float` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(target: ArkShaderTarget, uniform: string, value: number) -> boolean` — Set a float GLSL uniform on a node handle or the active screen pass. |
| `ark.gfx.set_shader_vec2` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(target: ArkShaderTarget, uniform: string, x: number, y: number) -> boolean` — Set a vec2 GLSL uniform on a node handle or the active screen pass. |
| `ark.gfx.set_shader_vec4` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(target: ArkShaderTarget, uniform: string, x: number, y: number, z: number, w: number) -> boolean` — Set a vec4 GLSL uniform on a node handle or the active screen pass. |
| `ark.gfx.set_shader_texture` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(target: ArkShaderTarget, uniform: string, vfs_path: string) -> boolean` — Bind a VFS texture path to a sampler2D uniform on a node handle or the active screen pass. |
| `ark.gfx.set_sprite_quad_3d` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(sprite: ArkNode, verts: ArkQuadVertex3DInput[]) -> boolean` — Update the four 3D quad vertices (1..4) of a Cocos Sprite node. |
| `ark.gfx.get_sprite_quad_3d` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(sprite: ArkNode) -> ArkQuadVertex3D[]?` — Read the four 3D quad vertices of a Cocos Sprite node, or nil if unavailable. |
| `ark.gfx.play_video` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | `ArkGraphicsMediaAPI.play_video` | `(resource_id: string, offset_ms?: integer) -> boolean` — Start background video playback, or attach a video node under parent when parent is provided (returns ArkNode handle). — Overload fun(resource_id: string, offset_ms: integer\|nil, parent: ArkNode, z_order?: integer): ArkNode |
| `ark.gfx.set_hud_visible` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(visible: boolean) -> boolean` — Toggle gameplay HUD visibility. |
| `ark.gfx.set_health_visible` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(visible: boolean) -> boolean` — Toggle gameplay recall gauge visibility. |
| `ark.gfx.set_track_visible` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(visible: boolean) -> boolean` — Toggle gameplay track visibility. |
| `ark.gfx.set_track_display` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | `ArkGraphicsMediaAPI.set_track_display` | `(visible: boolean) -> boolean` — Toggle native gameplay track display state. |
| `ark.gfx.set_jacket_visible` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(visible: boolean) -> boolean` — Toggle gameplay song jacket visibility. |
| `ark.gfx.mask_song_info` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | `ArkGraphicsMediaAPI.mask_song_info` | `(masked: boolean) -> boolean` — Mask or unmask song title/artist display during gameplay presentation. |
| `ark.gfx.set_ui_group_opacity` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | `ArkGraphicsMediaAPI.set_ui_group_opacity` | `(node: ArkNode, opacity: integer) -> boolean` — Set cascading opacity (0..255) for a managed UI subtree. |

## `ark.history`

Offline play history, best scores, and clear lamps *(since `0.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.history.get_best` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(song_id: string, difficulty?: integer) -> ArkHistoryBest?` |
| `ark.history.list_bests` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(song_id?: string) -> ArkHistoryBest[]` |
| `ark.history.recent_runs` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(limit?: integer) -> ArkCompletedRun[]` |
| `ark.history.last_run` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `() -> ArkCompletedRun?` |
| `ark.history.record_run` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(run: ArkHistoryInput, gauge_type?: integer) -> ArkCompletedRun?` |
| `ark.history.clear_chart` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(song_id: string, difficulty?: integer) -> boolean` |
| `ark.history.compute_grade` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(score: integer) -> string` |
| `ark.history.compute_clear_lamp` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(max_pure: integer, pure: integer, far: integer, lost: integer, hp: number, gauge_type?: integer) -> string` |
| `ark.history.list_native_bests` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `() -> ArkNativeBest[]` — Read native Arcaea local best scores and clear types from ScoreManager SQLite storage |
| `ark.history.migrate_custom_st3_to_offline` | `stable` | `standard` | - | `main_gl` | `3.2.1` | - | `(opts?: ArkMigrationOptions) -> ArkMigrationResult` — Inspect or migrate registered custom-song scores from native st3 into offline_history.dat with optional automatic st3 backup and cleanup |

## `ark.hooks`

Observer, modifier, and exclusive replacement hook arbitration *(since `0.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.hooks.list_points` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `() -> ArkHookPointStatus[]` — List all registered hook arbitration points and their active claims. |
| `ark.hooks.describe` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(point_id: string) -> ArkHookPointStatus?` — Describe a single hook arbitration point by id. |
| `ark.hooks.active_claim` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(point_id: string) -> ArkHookActiveClaim?` — Return the active exclusive replacement claim on a hook point, if any. |
| `ark.hooks.observe` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(point_id: string, callback: ArkHookObserverCallback, priority?: integer) -> integer?, string?` — Register a read-only observer callback on a hook point. |
| `ark.hooks.modify` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(point_id: string, callback: ArkHookModifierCallback, priority?: integer) -> integer?, string?` — Register a payload modifier callback on a hook point. |
| `ark.hooks.claim_replace` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(point_id: string, callback: ArkHookReplaceCallback, opts?: ArkHookClaimOptions) -> ArkHookClaimResult` — Claim exclusive replacement ownership for a hook point. |
| `ark.hooks.release` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(handle: integer) -> boolean` — Release a previously registered observer, modifier, or replacement hook handle. |
| `ark.hooks.dispatch_observers` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(point_id: string, payload?: ArkHookPayload) -> integer` — Dispatch all observers registered on a hook point and return invocation count. |
| `ark.hooks.run_modifiers` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(point_id: string, payload?: ArkHookPayload) -> ArkHookPayload, integer` — Run modifier callbacks on a payload and return the transformed payload and modifier count. |
| `ark.hooks.invoke_replacement` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(point_id: string, payload?: ArkHookPayload) -> boolean, ArkHookPayload` — Invoke the active exclusive replacement handler on a hook point. |

## `ark.i18n`

Gettext .mo localization and string lookup overrides *(since `0.6`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.i18n.is_ready` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkI18nThemeAPI.is_ready` | `() -> boolean` — Return true when the localization/theme service is available. |
| `ark.i18n.status` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `() -> ArkI18nStatus` — Return active locale, hook state, theme status, font override count, and lookup hits. |
| `ark.i18n.set_locale` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkI18nThemeAPI.set_locale` | `(locale: string) -> nil` — Set the active locale code (e.g. "zh-Hans", "en", "ja", or "*"). |
| `ark.i18n.get_locale` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `() -> string` — Return the active locale code (defaults to "*"). |
| `ark.i18n.set` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkI18nThemeAPI.set_translation` | `(key: string, value: string, locale?: string, priority?: integer) -> boolean` — Register or update a single translation override owned by this mod. — Defaults locale="*", priority=0. |
| `ark.i18n.load_table` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `(entries: table<string, string>, locale?: string, priority?: integer) -> integer` — Bulk-load string key-value translation overrides; returns number of entries applied. |
| `ark.i18n.load_mo` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkI18nThemeAPI.load_mo_bytes` | `(vfs_path: string, locale?: string, priority?: integer) -> integer` — Load a gettext .mo binary catalog from VFS; returns number of entries loaded. — Defaults locale="*", priority=0. |
| `ark.i18n.remove` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `(key: string, locale?: string) -> boolean` — Remove a translation override previously registered by this mod. — Defaults locale="". |
| `ark.i18n.clear` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `() -> integer` — Clear all translation overrides owned by this mod and return the count removed. |
| `ark.i18n.lookup` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `(key: string, fallback?: string) -> string?` — Resolve a localized string for key, returning fallback (or nil) when absent. |
| `ark.i18n.recent_keys` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `() -> string[]` — Return recently looked-up localization keys for diagnostics. |

## `ark.input_pipeline`

Multi-touch gesture recognizers and dynamic hitboxes *(since `0.5`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.input_pipeline.is_ready` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkInputPipelineAPI.is_ready` | `() -> boolean` — Return true when the advanced gameplay input pipeline hooks are installed. |
| `ark.input_pipeline.status` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - | `() -> ArkInputPipelineStatus` — Query installed input hook flags, active modes, and registered callback counts. |
| `ark.input_pipeline.register_gesture_rule` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkInputPipelineAPI.register_gesture_rule` | `(spec: ArkGestureRuleSpec, on_trigger?: ArkGestureTriggerCallback) -> integer` — Register a directional gesture recognizer rule; returns non-zero handle or 0 on failure. |
| `ark.input_pipeline.register_dynamic_area` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkInputPipelineAPI.register_dynamic_area` | `(note_handle: integer, evaluator: ArkDynamicAreaEvaluator) -> integer` — Bind a dynamic hitbox evaluator to a live note handle; returns non-zero handle or 0. |
| `ark.input_pipeline.set_arctap_horizontal_span` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkInputPipelineAPI.set_arctap_horizontal_span` | `(note_handle: integer, center_x: number, half_width_px: number) -> boolean` — Override the horizontal hit span of a live ArcTap note in offline sandbox mode. |
| `ark.input_pipeline.on_touch_move` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - | `(callback: ArkTouchMoveCallback) -> integer` — Subscribe to active finger samples on touch move updates; returns non-zero token. |
| `ark.input_pipeline.get_active_fingers` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - | `() -> ArkActiveFinger[]` — Return a snapshot of currently tracked active fingers in screen, sky, and ground coordinates. |
| `ark.input_pipeline.on_continuous_tick` | `experimental` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - | `(callback: ArkContinuousTickCallback) -> integer` — Subscribe to continuous per-tick gameplay input updates; returns non-zero token. |
| `ark.input_pipeline.set_autoplay` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | `ArkInputPipelineAPI.set_autoplay` | `(enabled: boolean, target_delta_ms?: integer) -> boolean` — Enable or disable offline sandbox autoplay with optional timing offset in milliseconds. — Defaults target_delta_ms=0. |
| `ark.input_pipeline.set_timing_windows` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - | `(windows: ArkTimingWindowOverride) -> boolean` — Override judgement timing windows (max_pure_ms, pure_ms, far_ms, lost_ms) in offline mode. |
| `ark.input_pipeline.clear_timing_windows` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - | `() -> boolean` — Clear this mod's judgement timing window override. |
| `ark.input_pipeline.unregister` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.5` | - | `(handle: integer) -> boolean` — Unregister a gesture rule, dynamic area, touch-move, or continuous-tick handle owned by this mod. |
| `ark.input_pipeline.set_game_input_blocked` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | `ArkInputPipelineAPI.set_game_input_blocked` | `(blocked: boolean, opts?: ArkGameInputBlockOptions) -> boolean` — Block or unblock underlying game touch, back key, and keyboard input (scoped per mod_id) |
| `ark.input_pipeline.is_game_input_blocked` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `() -> boolean` — Return whether any mod is currently blocking underlying game input |

## `ark.ipc`

Capability-gated 127.0.0.1 loopback TCP/WebSocket IPC bridge *(since `0.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.ipc.start_server` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.stop_server` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.is_running` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.port` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.client_count` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.send` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.broadcast` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.on_message` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.on_client` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.off` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `0.2` | - |  |
| `ark.ipc.protocol_version` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `any` | `1.0` | - | `() -> string` — Return active IPC JSON-RPC 2.0 protocol version ('1.0') |
| `ark.ipc.register_rpc` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `1.0` | - | `(method: string, handler: function) -> boolean, string?` — Register a mod-scoped custom JSON-RPC 2.0 method handler on the loopback IPC router |
| `ark.ipc.unregister_rpc` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `1.0` | - | `(method: string) -> boolean` — Unregister a previously registered custom JSON-RPC 2.0 method owned by the calling mod |
| `ark.ipc.notify` | `experimental` | `privileged` | `ARK_CAP_LOCAL_IPC` | `main_gl` | `1.0` | - | `(method: string, params?: any, client_id?: integer) -> integer` — Send a JSON-RPC 2.0 notification to a specific client or broadcast to all connected clients — The RPC method defines its serialized payload. |
| `ark.ipc.pairing_info` | `experimental` | `privileged` | - | `main_gl` | `1.1` | - | `() -> table?, string?` — Return active IPC session pairing token, file path, developer mode, and authorized mod scopes (restricted to ark.mod_manager or server owner) |
| `ark.ipc.rotate_token` | `experimental` | `privileged` | - | `main_gl` | `1.1` | - | `() -> string?, string?` — Rotate the random IPC session pairing token and revoke all existing paired sessions (restricted to ark.mod_manager or server owner) |
| `ark.ipc.set_developer_mode` | `experimental` | `privileged` | - | `main_gl` | `1.1` | - | `(enabled: boolean) -> boolean, string?` — Explicitly enable or disable IPC developer mode gating ark.eval and dap.* (restricted to ark.mod_manager or server owner) |
| `ark.ipc.set_dev_mod_scope` | `experimental` | `privileged` | - | `main_gl` | `1.1` | - | `(mod_ids: string[] \| string) -> boolean, string?` — Configure mod IDs authorized for IPC REPL/DAP debugging (server owner limited to self+ark.repl; ark.mod_manager may authorize user mods) |

## `ark.json`

Safe bounded JSON encoder and decoder *(since `0.6`)*

**Fields**:

- `ark.json.null` (`lightuserdata`): Sentinel userdata representing JSON `null`
- `ark.json.array` (`table`): Metatable tag forcing empty tables to encode as JSON `[]`

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.json.decode` | `stable` | `standard` | - | `any` | `0.6` | - | `(json_text: string) -> any, string?` — Parse a JSON string (up to 16 MiB) into Lua values — The JSON document determines the value shape. |
| `ark.json.decode_lenient` | `stable` | `standard` | - | `any` | `1.3` | - | `(json_text: string, opts?: table) -> any, table\|string?` — Parse a JSON string (up to 16 MiB) tolerating BOM, C/JS comments, trailing commas, and optional array item salvaging — The JSON document determines the value shape. |
| `ark.json.encode` | `stable` | `standard` | - | `any` | `0.6` | - | `(value: any) -> string?, string?` — Serialize a JSON-compatible Lua value to a JSON string — The JSON document determines the value shape. |

## `ark.live_art`

Dynamic Live-Art sprites, flipbooks, and Sprite3D backends *(since `0.6`)*

Requires the optional extension/live_art provider. Check the namespace before use. Captured functions return nil and an error after unload. Resolve again after reload.

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.live_art.is_ready` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkLiveArtAPI.is_ready` |  |
| `ark.live_art.status` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.spawn` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.destroy` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.get_root` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.set_expression` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.trigger_motion` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.set_paused` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.set_speed` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.set_transform` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.bind_background_character` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.unbind_background_character` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.get_tilt` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkLiveArtAPI.get_tilt` |  |
| `ark.live_art.set_synthetic_tilt` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkLiveArtAPI.set_synthetic_tilt` |  |
| `ark.live_art.list_backends` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - |  |
| `ark.live_art.is_spine_ready` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `2.4` | `ArkLiveArtAPI.is_spine_ready` | `() -> boolean` — Return true if Arcaea 7.3.1 built-in Spine 4.2.43 symbols are verified and available. |
| `ark.live_art.spine_set_animation` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `2.4` | `ArkLiveArtAPI.spine_set_animation` | `(art_handle: integer, track_index?: integer, anim_name: string, loop?: boolean) -> boolean` — Play a Spine animation on the given track (track_index default 0, loop default true). |
| `ark.live_art.spine_add_animation` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `2.4` | `ArkLiveArtAPI.spine_add_animation` | `(art_handle: integer, track_index?: integer, anim_name: string, loop?: boolean, delay_sec?: number) -> boolean` — Queue a follow-up Spine animation on the given track after delay_sec. |
| `ark.live_art.spine_set_skin` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `2.4` | `ArkLiveArtAPI.spine_set_skin` | `(art_handle: integer, skin_name: string) -> boolean` — Set the active skin name on a Spine live-art instance. |

## `ark.manager`

Built-in Mod Manager control, single-mod reload, and diagnostics *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.manager.list_mods` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `() -> ArkModInfo[]` — List all discovered and loaded mods along with version, lifecycle, consent, and sandbox state. |
| `ark.manager.set_enabled` | `stable` | `privileged` | - | `main_gl` | `0.1` | - | `(mod_id: string, enabled: boolean) -> boolean, string?` — Enable or disable a user mod and trigger transactional activation or retirement (ark.mod_manager only). |
| `ark.manager.reload_all` | `stable` | `privileged` | - | `main_gl` | `0.1` | - | `() -> ArkReloadSummary` — Reload all enabled user mods and return the reload summary (ark.mod_manager only). |
| `ark.manager.reload_mod` | `stable` | `privileged` | - | `main_gl` | `0.1` | - | `(mod_id: string) -> ArkSingleReloadResult` — Reload a single mod and its transitive dependents without disturbing unrelated mods (ark.mod_manager only). |
| `ark.manager.vm_memory_bytes` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `() -> integer` — Return current Lua VM memory usage in bytes. |
| `ark.manager.import_mod` | `stable` | `privileged` | - | `main_gl` | `0.1` | - | `(source_dir: string) -> boolean, string?` — Import a mod from an extracted directory into the managed mods root (ark.mod_manager only). |
| `ark.manager.import_archive` | `stable` | `privileged` | - | `main_gl` | `0.1` | - | `(archive_path: string, display_name?: string) -> integer, string, string[], string` — Import a .amod or .zip package archive synchronously (ark.mod_manager only). |
| `ark.manager.import_pending` | `stable` | `privileged` | - | `main_gl` | `0.1` | - | `() -> integer, string?` — Import all pending archives from the inbox directory (ark.mod_manager only). |
| `ark.manager.import_async` | `stable` | `manager` | - | `main_gl` | `3.3` | - | `(path: string, callback: ArkImportAsyncCallback) -> integer, string?` — Import a staged archive or the inbox for an empty path. Callback receives count, error, restart and stage (ark.mod_manager only). |
| `ark.manager.clear_mod_data` | `stable` | `manager` | - | `main_gl` | `3.3` | - | `(mod_id: string) -> boolean, string?` — Clear a mod's persistent storage and user data files while preserving settings (ark.mod_manager only). |
| `ark.manager.delete_mod` | `stable` | `privileged` | - | `main_gl` | `0.1` | - | `(mod_id: string) -> boolean, string?` — Unload and delete a user mod from disk (ark.mod_manager only). |
| `ark.manager.in_safe_mode` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `() -> boolean` — Return true if the current boot is running in CrashGuard Safe Mode. |
| `ark.manager.exit_safe_mode` | `stable` | `privileged` | - | `main_gl` | `0.1` | - | `() -> ArkReloadSummary` — Clear Safe Mode latches and schedule normal startup or reload (ark.mod_manager only). |
| `ark.manager.clear_quarantine` | `stable` | `privileged` | - | `main_gl` | `0.1` | - | `(mod_id: string) -> boolean` — Remove a mod from CrashGuard quarantine (ark.mod_manager only). |
| `ark.manager.get_mods_dir` | `stable` | `privileged` | - | `main_gl` | `0.1` | - | `() -> string` — Return the managed mods root directory path (ark.mod_manager only). |
| `ark.manager.get_import_dir` | `stable` | `privileged` | - | `main_gl` | `0.1` | - | `() -> string` — Return the package import inbox directory path (ark.mod_manager only). |
| `ark.manager.mark_boot_stable` | `stable` | `privileged` | - | `main_gl` | `0.1` | - | `() -> boolean` — Mark the current boot session as healthy in CrashGuard (ark.mod_manager only). |
| `ark.manager.grant_permissions` | `stable` | `privileged` | - | `main_gl` | `0.7` | - | `(mod_id: string, mask?: integer, auto_reload?: boolean) -> boolean, string?` — Persist user consent for a Manifest v2 mod's high-risk permissions (ark.mod_manager only) |
| `ark.manager.revoke_permissions` | `stable` | `privileged` | - | `main_gl` | `0.7` | - | `(mod_id: string, auto_reload?: boolean) -> boolean, string?` — Revoke persisted permission consent for a mod (ark.mod_manager only) |
| `ark.manager.get_granted_permissions` | `stable` | `standard` | - | `any` | `0.7` | - | `(mod_id: string) -> integer` — Query persisted granted high-risk permission bitmask for a mod |
| `ark.manager.mod_metrics` | `stable` | `standard` | - | `any` | `1.0` | - | `(mod_id?: string) -> ArkModMetrics\|ArkModMetrics[]\|nil` — Query per-mod callback timing, call count, error count, and approximate Lua allocation deltas |
| `ark.manager.reset_mod_metrics` | `stable` | `privileged` | - | `any` | `1.0` | - | `(mod_id?: string) -> boolean` — Reset accumulated per-mod resource accounting metrics for one mod or all mods (ark.mod_manager only) |
| `ark.manager.crash_status` | `stable` | `standard` | - | `any` | `1.0` | - | `() -> ArkCrashStatus` |
| `ark.manager.server_info` | `stable` | `standard` | - | `any` | `1.2` | - | `() -> ArkServerInfo` — Query detected official vs. community server environment used for fine-grained sandbox & risk policy |
| `ark.manager.verify_amod` | `stable` | `standard` | - | `main_gl` | `1.0` | - | `(path: string, require_trusted?: boolean) -> ArkAmodVerifyResult` — Verify a signed .amod package archive (mod or profile: Ed25519 signature, SHA-256 inventory, Manifest v2 / BindingProfile & loader_api compatibility) |
| `ark.manager.install_profile` | `stable` | `privileged` | - | `main_gl` | `1.0` | - | `(path: string, expected_platform?: string, expected_arch?: string, expected_build_id?: string) -> ArkProfileInstallResult` — Verify and atomically install a signed package_type='profile' .amod binding profile into profiles_dir for next-boot activation without rebuilding the loader |
| `ark.manager.export_backup` | `stable` | `privileged` | - | `main_gl` | `1.5` | - | `(dest_zip_path?: string) -> ArkBackupArchiveResult` — Package all user mods, enable state, settings.cfg, mod_data, and binding profiles into a portable backup ZIP (ark.mod_manager only) |
| `ark.manager.restore_backup` | `stable` | `privileged` | - | `main_gl` | `1.5` | - | `(src_zip_path: string) -> ArkRestoreBackupResult` — Validate and restore a portable ArkModLoader backup ZIP (mods, enable state, settings, mod_data, profiles) and hot-reload (ark.mod_manager only) |
| `ark.manager.export_logs` | `stable` | `privileged` | - | `main_gl` | `1.5` | - | `(dest_zip_path?: string) -> ArkExportLogsResult` — Export loader logs, CrashGuard sentinels, and active mod status into a diagnostic ZIP archive (ark.mod_manager only) |
| `ark.manager.disable_recent_mod` | `stable` | `privileged` | - | `main_gl` | `1.5` | - | `() -> boolean, string, string?` — Disable the most recently installed or modified enabled user mod (ark.mod_manager only) |
| `ark.manager.schedule_safe_mode` | `stable` | `privileged` | - | `main_gl` | `1.5` | - | `(reason?: string) -> boolean` — Schedule a one-shot Safe Mode launch on the next app boot (ark.mod_manager only) |
| `ark.manager.allow_unbundled_native_extensions` | `stable` | `privileged` | - | `main_gl` | `2.6` | - | `() -> boolean` — Query whether high-risk unbundled signed native extensions (Android 0400 read-only private DCL) are explicitly authorized (ark.mod_manager only) |
| `ark.manager.set_allow_unbundled_native_extensions` | `stable` | `privileged` | - | `main_gl` | `2.6` | - | `(allowed: boolean) -> boolean, string?` — Persist explicit user opt-in for high-risk unbundled Ed25519-signed native extensions via Android 0400 private DCL (restart required, ark.mod_manager only) |
| `ark.manager.platform_security_status` | `stable` | `privileged` | - | `main_gl` | `2.6` | - | `() -> ArkPlatformSecurityStatus` — Inspect platform runtime security boundaries: Android 0400 private DCL opt-in/cache count and iOS CS_DEBUGGED adaptive execution mode (ark.mod_manager only) |

## `ark.modes`

Custom courses and composable gameplay modifiers *(since `0.6`)*

Requires the optional extension/modes provider. Check the namespace before use. Captured functions return nil and an error after unload. Resolve again after reload.

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.modes.is_ready` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | `ArkModesAPI.is_ready` | `() -> boolean` |
| `ark.modes.register_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(spec: ArkCourseInput) -> boolean, string?` |
| `ark.modes.unregister_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(course_id: string) -> boolean` |
| `ark.modes.list_courses` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `() -> ArkCourseSpec[]` |
| `ark.modes.get_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(course_id: string) -> ArkCourseSpec?` |
| `ark.modes.select_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(course_id: string) -> boolean` |
| `ark.modes.get_selected_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `() -> string` |
| `ark.modes.get_course_progress` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(course_id: string) -> ArkCourseProgress?` |
| `ark.modes.reset_course_progress` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(course_id: string) -> boolean, string?` |
| `ark.modes.start_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | `ArkModesAPI.start_course` | `(course_id: string, opts?: ArkCourseStartOptions) -> boolean, string?` |
| `ark.modes.advance_stage` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `() -> boolean, string?` |
| `ark.modes.abort_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | `ArkModesAPI.abort_course` | `(reason?: string) -> boolean` |
| `ark.modes.get_active_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `() -> ArkCourseRun?` |
| `ark.modes.get_last_course` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `() -> ArkCourseRun?` |
| `ark.modes.render_course_overlay` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(opts?: ArkCourseOverlayOptions) -> boolean, string?` |
| `ark.modes.clear_course_overlay` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `() -> void` |
| `ark.modes.set_native_course_ui_hidden` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(hidden?: boolean) -> boolean` |
| `ark.modes.get_course_presentation` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `() -> ArkCoursePresentationState` |
| `ark.modes.register_modifier` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(spec: ArkModifierInput) -> boolean, string?` |
| `ark.modes.unregister_modifier` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(modifier_id: string) -> boolean` |
| `ark.modes.list_modifiers` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(category?: string) -> ArkModifierState[]` |
| `ark.modes.get_modifier` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(modifier_id: string) -> ArkModifierState?` |
| `ark.modes.get_active_modifiers` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `() -> string[]` |
| `ark.modes.set_modifier_enabled` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | `ArkModesAPI.set_modifier_enabled` | `(modifier_id: string, enabled?: boolean, auto_resolve_conflicts?: boolean) -> boolean, ArkModifierToggleDetails\|string` |
| `ark.modes.is_modifier_enabled` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | `ArkModesAPI.is_modifier_enabled` | `(modifier_id: string) -> boolean` |
| `ark.modes.has_gameplay_modifiers` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `() -> boolean` |
| `ark.modes.list_conflicts` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(modifier_id: string) -> string[]` |
| `ark.modes.set_modifier_config` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | `ArkModesAPI.set_modifier_config` | `(modifier_id: string, key: string, value: string\|number\|boolean) -> boolean, string?` |
| `ark.modes.get_modifier_config` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | `ArkModesAPI.get_modifier_config` | `(modifier_id: string, key: string) -> string?` |
| `ark.modes.on_modifiers_changed` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(callback: ArkModifiersChangedCallback) -> integer` |
| `ark.modes.off_modifiers_changed` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(handle: integer) -> boolean` |
| `ark.modes.on_course_event` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(callback: ArkCourseEventCallback) -> integer` |
| `ark.modes.off_course_event` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.6` | - | `(handle: integer) -> boolean` |

## `ark.net`

Sandboxed HTTP client, streaming downloads, community server routing, and official/community server detection *(since `0.3`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.net.register_mock` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | - |  |
| `ark.net.request` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.request` | `(spec: ArkHttpOptions, on_complete?: fun(resp: ArkHttpResponse, req_id: integer), on_progress?: fun(received: integer, total: integer, req_id: integer)) -> integer?, string?` — Submit an async HTTP request (named endpoint, 'community', or dynamic non-official CDN url) with optional headers, redirects, timeouts, or disk streaming |
| `ark.net.download` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `1.2` | `ArkNetAPI.request` | `(spec: ArkHttpOptions, on_complete?: fun(resp: ArkHttpResponse, req_id: integer), on_progress?: fun(received: integer, total: integer, req_id: integer)) -> integer?, string?` — Stream an async HTTP download directly to disk with atomic rename, optional SHA-256 verification, and progress callback |
| `ark.net.cancel` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `1.2` | `ArkNetAPI.cancel_request` | `(request_id: integer) -> boolean` — Cancel an in-flight or queued HTTP request or download |
| `ark.net.poll` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | - | `(request_id: integer) -> ArkHttpResponse?, string?` — Poll for completion of an async HTTP request or download submitted without a completion callback |
| `ark.net.progress` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `3.2.1` | - | `(request_id: integer) -> ArkNetProgress?, string?` — Inspect a queued or active operation without consuming the response. Stops being available after delivery, poll or cancel. |
| `ark.net.credential` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `3.2.1` | - | `(spec: ArkNetCredentialSpec, on_complete?: fun(resp: ArkHttpResponse, req_id: integer)) -> integer?, string?` — Asynchronously access device credentials. Load returns status 200 and body or 404 if absent. Save and clear return 204. No network access or plaintext fallback. |
| `ark.net.unix_time` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `3.2.1` | - | `() -> integer` — Unix time in seconds for token and cookie expiry checks. |
| `ark.net.diagnostics` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | - |  |
| `ark.net.native_diagnostics` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | - |  |
| `ark.net.has_native_observer` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | - |  |
| `ark.net.has_native_router` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | - |  |
| `ark.net.register_backend_route` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.register_backend_route` |  |
| `ark.net.clear_backend_routes` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.clear_backend_routes` |  |
| `ark.net.list_backend_routes` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | - |  |
| `ark.net.get_mode` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.get_mode` |  |
| `ark.net.set_mode` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.set_mode` |  |
| `ark.net.server_info` | `stable` | `standard` | - | `any` | `1.2` | `ArkNetAPI.get_server_info` | `() -> table` — Query detected official vs. community server status based on actual connected URL and active profile |
| `ark.net.set_community_profile` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.configure_community_server` |  |
| `ark.net.get_community_profile` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.get_community_server` |  |
| `ark.net.clear_community_profile` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.clear_community_server` |  |
| `ark.net.is_official_url` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `main_gl` | `0.3` | `ArkNetAPI.is_official_url` |  |

## `ark.notes`

Composable custom AFF keywords, note types, and render transforms *(since `0.4`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.notes.register_aff_keyword` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.4` | - |  |
| `ark.notes.register_type` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.4` | - |  |
| `ark.notes.add_render_transform` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.4` | - |  |
| `ark.notes.remove_render_transform` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.4` | - |  |
| `ark.notes.is_live` | `stable` | `offline` | `ARK_CAP_CUSTOM_CHART` | `main_gl` | `0.4` | - |  |

## `ark.object`

Controlled managed/native object handle lifecycle (create, get/set field, construct, validate, atomic publish, release, inspect) *(since `1.3`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.object.create` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(kind: string, opts?: table) -> integer?, string?` — Create a managed draft object handle (song, pack, aff, or unlock_rule) from fields or Unified IR without raw pointers. |
| `ark.object.get_field` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer, path: string\|string[]) -> any?, string?` — Read a field or nested path from a valid managed object handle, honoring registered field defaults. — The caller selects the field path and its JSON value. |
| `ark.object.set_field` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer, path: string\|string[], value: any) -> boolean, string?` — Write a validated field value on a caller-owned draft/constructed object handle (published handles are read-only). — The caller selects the field path and its JSON value. |
| `ark.object.construct` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer) -> boolean, string?` — Build and normalize Unified IR and explicit refs directly from the object's fields without re-parsing native text. |
| `ark.object.validate` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer) -> table` — Validate a managed object handle against schema rules, registered validators, and target backend checks. |
| `ark.object.publish` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer, opts?: table) -> table` — Atomically publish a constructed object into runtime services with rollback on failure and invalidation of prior handles. |
| `ark.object.release` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer) -> boolean` — Release an unpublished draft/constructed object handle owned by the caller. |
| `ark.object.inspect` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer) -> table` — Inspect handle validity, lifecycle state (draft/constructed/published/invalidated/released), generation, revision, fields, and IR. |

## `ark.parser`

Universal parser takeover (observe/transform/extend/replace), Unified IR, extension fields, validators & diagnostics *(since `1.3`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.parser.list` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target?: string) -> table` — List supported parser targets, active handlers, decoders, grammars, fields, and registered types. |
| `ark.parser.describe` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string) -> table?, string?` — Return the 7-layer capability matrix, supported input formats, replaceability, and honest limitations for a target. |
| `ark.parser.register` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target_or_spec: string\|table, mode_or_cb?: string\|function, cb?: function, opts?: table\|integer) -> integer?, string?` — Register a parser handler in observe, transform, extend, or replace mode. |
| `ark.parser.replace` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target_or_spec: string\|table, cb?: function, opts?: table\|integer) -> integer?, string?` — Explicitly register a replace-mode parser for a target; refuses unsupported targets instead of silently downgrading. |
| `ark.parser.call_original` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(pass_id_or_ctx: integer\|table, override_input?: string) -> table` — Explicitly invoke the built-in/native parser inside an active pass (recursion-guarded). |
| `ark.parser.call_next` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(pass_id_or_ctx: integer\|table, override_input?: string) -> table` — Delegate to the next lower-priority handler in the active chain (duplicate-call guarded; never falls back to native silently in replace mode). |
| `ark.parser.restore` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle_or_target: integer\|string) -> boolean, integer?` — Restore one parser handler by handle or all caller-owned handlers for a target. |
| `ark.parser.unregister` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(handle: integer) -> boolean` — Unregister any caller-owned parser hook, decoder, grammar, validator, or consumer by handle. |
| `ark.parser.parse` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, input: string, opts?: table) -> table` — Run the full parser pipeline (decoders, before_parse, mode dispatch, field migration, after_parse, validators, observe) returning Unified IR and diagnostics. |
| `ark.parser.validate` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, ir: table\|string, opts?: table) -> table` — Run registered validators against a Unified IR table or JSON string. |
| `ark.parser.register_decoder` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(format_or_spec: string\|table, cb?: function, opts?: table\|string) -> integer?, string?` — Register a pre-lex format decoder that converts alternative source formats into normalized text or Unified IR. |
| `ark.parser.on_tokenize` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Register a tokenization hook executed during extend-mode parsing. |
| `ark.parser.on_statement` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Register a statement-level hook for custom AFF statements in extend mode. |
| `ark.parser.on_unknown` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Register an explicit disposition hook (keep/transform/reject/delegate) for unknown fields or statements. |
| `ark.parser.on_error` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Subscribe to structured parser diagnostics (stage, line, path, message) without silent swallowing. |
| `ark.parser.register_grammar` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(spec: table) -> integer?, string?` — Register custom syntax keywords with explicit conflict policy (reject, override, or priority). |
| `ark.parser.on_before_parse` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Register a pre-parse source transform hook with safe fallback on callback error. |
| `ark.parser.on_after_parse` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Register a post-parse Unified IR transform hook with automatic re-validation and rollback on invalid mutations. |
| `ark.parser.register_field` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target_or_spec: string\|table, key?: string, spec?: table) -> boolean, string?` — Register an extension field schema with default value, constraints, rename_from migration, and optional migrate callback. |
| `ark.parser.register_type` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target_or_spec: string\|table, name?: string, spec?: table) -> boolean, string?` — Register a semantic extension type declaring required host capabilities and consumer stage. |
| `ark.parser.register_validator` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Register a composable IR validator returning structured diagnostics. |
| `ark.parser.on_object_created` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target: string, cb: function, priority?: integer) -> integer` — Subscribe to managed object publish/creation events with generation-tracked handles. |
| `ark.parser.on_field_apply` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(target_or_spec: string\|table, key?: string, stage?: string, cb?: function, priority?: integer) -> integer` — Attach a real runtime consumer callback (song_select_display, before_launch, song_cell_update, chart_build) for an extension field. |
| `ark.parser.get_diagnostics` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `() -> table` — Return parser diagnostics: native_parse_calls, replace_bypass_calls, 7-layer targets, conflicts, unconsumed_fields, unmet_types, and recent failures. |

## `ark.partners`

Custom partners, stat overrides, and polymorphic CharacterAbility hooks *(since `0.6`)*

Requires the optional extension/partners provider. Check the namespace before use. Captured functions return nil and an error after unload. Resolve again after reload.

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.partners.register_override` | `experimental` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.register_override` |  |
| `ark.partners.unregister_override` | `experimental` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.unregister_override` |  |
| `ark.partners.register_custom` | `experimental` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.partners.unregister_custom` | `experimental` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.partners.list_custom` | `experimental` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.partners.get_custom` | `experimental` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.partners.select_custom` | `experimental` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.select_custom_partner` |  |
| `ark.partners.get_selected_custom` | `experimental` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.partners.register_skill` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.register_skill` |  |
| `ark.partners.unregister_skill` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.unregister_skill` |  |
| `ark.partners.list_skills` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.partners.set_active_skill` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.set_active_skill` |  |
| `ark.partners.get_active_skill` | `stable` | `standard` | - | `main_gl` | `0.6` | - |  |
| `ark.partners.trigger_cutin` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.trigger_cutin` |  |
| `ark.partners.status` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkPartnerSkillAPI.get_status` |  |
| `ark.partners.get_world_step_multiplier` | `stable` | `standard` | - | `main_gl` | `2.3` | `ArkPartnerSkillAPI.get_active_world_step_multiplier` | Return the active custom partner skill world step multiplier (strictly 1.0 in Standard mode or with no active skill). |
| `ark.partners.get_active_display` | `stable` | `standard` | - | `main_gl` | `2.3` | - | Query compliant active partner display metadata (display_name, flavor_quote, skill_description, and offline-only custom 3D stats). |
| `ark.partners.apply_native_display` | `stable` | `standard` | - | `main_gl` | `2.3` | - | Apply compliant partner display metadata to a native PartnerSelect or SongSelect UI root handle, snapshotting original labels for 100% restoration. |
| `ark.partners.restore_native_display` | `stable` | `standard` | - | `main_gl` | `2.3` | - | Restore all native UI labels patched by the partner display bridge back to their original text. |
| `ark.partners.create_partner_json` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.create_partner_json` | `(partner_json: string) -> string?, integer\|string` — Create and persist a new custom partner from a Schema v1 JSON string. Returns (partner_id, native_id) or (nil, err). |
| `ark.partners.update_partner_json` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.update_partner_json` | `(partner_id: string, patch_json: string) -> boolean, string?` — Update a persisted custom partner using a Schema v1 JSON patch string. Returns (ok, err). |
| `ark.partners.delete_partner` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.delete_partner` | `(partner_id: string) -> boolean, string?` — Delete a persisted custom partner and its local asset directory. Returns (ok, err). |
| `ark.partners.duplicate_partner` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.duplicate_partner` | `(source_partner_id: string, new_name?: string) -> string?, integer\|string` — Duplicate an existing persisted partner and its assets. Returns (new_id, native_id) or (nil, err). |
| `ark.partners.get_partner_json` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.get_partner_json` | `(partner_id: string) -> string?` — Get a persisted custom partner record serialized as Schema v1 JSON. |
| `ark.partners.list_partners_json` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.list_partners_json` | `() -> string` — List all persisted custom partner records serialized as a Schema v1 JSON array. |
| `ark.partners.set_partner_asset` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.set_partner_asset` | `(partner_id: string, asset_slot: string, src_file_path: string) -> string?, string?` — Import an image, Spine JSON/atlas/texture, or voice clip into a partner slot. Returns (rel_path) or (nil, err). |
| `ark.partners.set_partner_transform` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.set_partner_transform` | `(partner_id: string, scene_key?: string, spec: ArkPartnerTransform) -> boolean` — Persist position/scale/rotation transform for a partner globally ('default') or per scene key. |
| `ark.partners.get_partner_transform` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.get_partner_transform` | `(partner_id: string, scene_key?: string) -> ArkPartnerTransform` — Get effective transform table {offset_x, offset_y, scale, rotation} for a partner and scene key. |
| `ark.partners.set_global_toggles` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.set_global_toggles` | `(toggles: ArkPartnerGlobalToggles) -> boolean` — Update persisted global switches {spine_enabled, interaction_enabled, voice_enabled, lip_sync_enabled, native_catalog_enabled}. |
| `ark.partners.get_global_toggles` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.get_global_toggles` | `() -> ArkPartnerGlobalToggles` — Read persisted global switches for custom partner features. |
| `ark.partners.reload_native_catalog` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.reload_native_catalog` | `() -> boolean` — Re-synthesize char/characters.json and remount partner VFS assets and Spine bindings. |
| `ark.partners.trigger_interaction` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.trigger_interaction` | `(partner_id?: string, zone_id?: string, scene_name?: string) -> boolean` — Trigger a hit-zone interaction (Spine motion, voice pool, and bound skill on_interact). |
| `ark.partners.play_voice` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.play_partner_voice` | `(partner_id?: string, voice_group: string) -> boolean` — Play a clip from a partner's voice group via the exclusive voice channel. |
| `ark.partners.stop_voice` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.stop_partner_voice` | `() -> nil` — Stop and unload any active partner voice clip. |
| `ark.partners.begin_drag_calibration` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.begin_drag_calibration` | `(partner_id: string, scene_key?: string) -> boolean` — Begin real-time scene drag-calibration mode for a partner. |
| `ark.partners.end_drag_calibration` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.end_drag_calibration` | `(commit?: boolean) -> boolean` — End drag-calibration mode, committing (true) or reverting (false). |
| `ark.partners.preview_partner_transform` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.preview_partner_transform` | `(partner_id: string, scene_key?: string, spec: ArkPartnerTransform) -> boolean` — Preview a non-persisted transform on the live mounted partner art. |
| `ark.partners.set_partner_skill_binding` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.set_partner_skill_binding` | `(partner_id: string, mod_id?: string, skill_id: string, enabled?: boolean, config_json?: string) -> boolean, string?` — Bind/enable/disable a skill mod on a custom partner and optionally set its config JSON. |
| `ark.partners.get_skill_mod_status` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.get_skill_mod_status_json` | `(mod_id: string) -> string` — Read-only query of an external skill mod's consent and activation status as JSON. |
| `ark.partners.request_manager_consent` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.request_manager_consent` | `(mod_id: string) -> boolean` — Ask ark.mod_manager to open the mod's detail/consent panel via ModBus (never grants permissions itself). |
| `ark.partners.export_partner_archive` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.export_partner_archive` | `(partner_id: string, dst_zip_path: string) -> string?, string?` — Export a partner to a data-only .arkpartner.zip archive. Returns (report_json) or (nil, err). |
| `ark.partners.import_partner_archive` | `stable` | `standard` | - | `main_gl` | `2.4` | `ArkPartnerSkillAPI.import_partner_archive` | `(src_zip_path: string, conflict_policy?: string) -> string?, string?` — Securely import a .arkpartner.zip archive with conflict policy ('reject'\|'rename'\|'overwrite'). Returns (report_json) or (nil, err). |

## `ark.platform`

Capability-gated native dialogs, SAF file pickers, ZIP, and asset store *(since `0.5`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.platform.import_entries` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `0.6` | - |  |
| `ark.platform.read_import_text` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `0.6` | - | `(directory: string, relative: string) -> string?, string?` — Read authorized text. UTF-16 LE/BE with BOM is converted to UTF-8. NUL is rejected. Input and output limit: 2 MiB, or 16 MiB for .aff, .json, songlist, packlist, and slst. |
| `ark.platform.validate_import_media` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `0.6` | - |  |
| `ark.platform.ensure_import_dropzone` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `0.6` | - |  |
| `ark.platform.release_import_stage` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `0.6` | - |  |
| `ark.platform.verify_assets` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `0.6` | - |  |
| `ark.platform.status` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | - |  |
| `ark.platform.show_alert` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.show_alert` | `(title: string, message: string, ok?: string, callback?: ArkDialogCallback) -> integer?, string?` |
| `ark.platform.show_confirm` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.show_confirm` | `(title: string, message: string, ok?: string, cancel?: string, callback?: ArkDialogCallback) -> integer?, string?` |
| `ark.platform.show_input` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | - | `(title: string, hint?: string, initial?: string, ok?: string, cancel?: string, callback?: ArkDialogCallback) -> integer?, string?` |
| `ark.platform.show_form` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `2.1` | `ArkPlatformBridgeAPI.show_form` |  |
| `ark.platform.pick_directory` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.pick_directory` |  |
| `ark.platform.pick_file` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.pick_file` |  |
| `ark.platform.extract_zip_secure` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.extract_zip_secure` | `(zip_path: string, dest_dir: string, opts?: ArkZipExtractOptions) -> boolean, integer\|string, integer?` — Extract a ZIP archive safely into staging or mod private data. Default max_entries is 16384 (optional opts.max_entries up to 32768). |
| `ark.platform.create_zip_secure` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `2.4` | `ArkPlatformBridgeAPI.create_zip_secure` | `(src_dir: string, zip_path: string) -> boolean, integer\|string, integer?` — Atomically archive a confined directory into a ZIP file, rejecting symlinks and executable payloads. |
| `ark.platform.sha256_file` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.sha256_file` | `(path: string) -> string?, string?` — Compute the lowercase hex SHA-256 digest of a confined file |
| `ark.platform.store_commit` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.store_commit` | `(namespace: string, item_id: string, staged_dir: string) -> ArkAssetStoreRecord?, string?` — Atomically commit a staged directory into the SHA-256 revisioned private asset store |
| `ark.platform.store_commit_async` | `experimental` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `3.3` | - | `(namespace: string, item_id: string, staged_dir: string, callback: ArkStoreCommitCallback) -> integer?, string?` — Commit a staged directory on a worker. Keep the source unchanged until callback(record_or_nil, error, request_id) on Main/GL. A returned ID means accepted. Check store_get before taking further action on an unconfirmed result. |
| `ark.platform.copy_import_file_async` | `experimental` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `3.3` | - | `(src: string, dst: string, callback: ArkImportCountCallback) -> integer?, string?` — Copy one confined import file on a worker. Keep the paths reserved until callback(file_count_or_nil, error, request_id) on Main/GL. An unconfirmed write may still be running. |
| `ark.platform.extract_zip_secure_async` | `experimental` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `3.3` | - | `(zip: string, dir: string, max_entries: integer, callback: ArkImportCountCallback) -> integer?, string?` — Extract a confined archive into a fresh staging directory on a worker. Keep the paths reserved until callback(file_count_or_nil, error, request_id) on Main/GL. An unconfirmed write may still be running. |
| `ark.platform.copy_import_file` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `3.1` | - | `(src_path: string, dst_path: string) -> boolean, string?` — Safely copy a non-executable binary file from staging, asset store, or mod private data into staging or mod private data (max 256 MiB, atomic write) |
| `ark.platform.store_patch_file` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `3.1` | - | `(namespace: string, item_id: string, rel_path: string, src_path?: string) -> ArkAssetStoreRecord?, string?` — Atomically add, replace, or remove (when src_path is nil/empty) a single file in an existing asset store item, creating a new SHA-256 verified revision |
| `ark.platform.store_get` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.store_get` | `(namespace: string, item_id: string) -> ArkAssetStoreRecord?` — Look up the current committed asset store record for namespace and item_id |
| `ark.platform.store_list` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | - | `(namespace: string) -> ArkAssetStoreRecord[]` — List all committed asset store records in a mod's namespace |
| `ark.platform.store_delete` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.store_delete` | `(namespace: string, item_id: string) -> boolean, string?` — Delete a private asset store item (deferring removal of pinned revision directories until active runs finish) |
| `ark.platform.store_gc` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `0.5` | `ArkPlatformBridgeAPI.store_gc` | `(namespace: string, item_id: string) -> integer` — Garbage-collect old unpinned revisions of an asset store item and return removed directory count |
| `ark.platform.show_toast` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `2.2` | `ArkPlatformBridgeAPI.show_toast` | `(message: string, duration?: 'short' \| 'long') -> boolean` — Display a non-blocking OS Toast message (Android native Toast) |
| `ark.platform.process_image` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `2.2` | `ArkPlatformBridgeAPI.process_image` | `(src_path: string, dst_path: string, opts: table, callback?: function) -> integer?, string?` — Asynchronously decode, resize/crop, and encode a cover or background image inside mod-confined directories |
| `ark.platform.render_placeholder_cover` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `2.2` | `ArkPlatformBridgeAPI.render_placeholder_cover` | `(dst_path: string, spec: table, callback?: function) -> integer?, string?` — Asynchronously render a placeholder pack/song cover PNG with gradient, accent frame, and localized title |
| `ark.platform.get_safe_area_insets` | `stable` | `standard` | - | `main_gl` | `1.5` | `ArkPlatformBridgeAPI.get_safe_area_insets` | `() -> table` — Query display cutout / notch / Dynamic Island safe area insets (top, bottom, left, right) mapped to Cocos2d-x design coordinates |
| `ark.platform.export_file_to_directory` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.3` | `ArkPlatformBridgeAPI.export_file_to_directory` | `(src_path: string, suggested_name?: string, mime_type?: string, callback: function) -> integer?, string?` — Open the OS directory picker (Android SAF / iOS Files) and export a local file into the user-selected directory |
| `ark.platform.watch_store` | `stable` | `standard` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `1.3` | - | `(opts_or_cb: table\|function, callback?: function) -> integer?, string?` — Observe coalesced external file additions, modifications, and removals within the caller mod's authorized store, staging, or data scope; automatically unregisters on mod unload and deduplicates on hot reload |
| `ark.platform.unwatch_store` | `stable` | `standard` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `1.3` | - | `(watch_id: integer) -> boolean` — Cancel an active store watch registered by the caller mod |
| `ark.platform.poll_store_watches` | `stable` | `standard` | `ARK_CAP_FILE_IMPORT` | `main_gl` | `1.3` | - | `(watch_id?: integer) -> integer` — Force an immediate coalesced scan of active store watches owned by the caller mod and return how many watches detected changes |
| `ark.platform.capabilities` | `experimental` | `standard` | - | `main_gl` | `1.6` | `ArkPlatformBridgeAPI.get_capabilities` | `() -> ArkPlatformCapabilities` — Query explicit per-feature platform capability support across file storage, system UI, lifecycle/focus, and background tasks (experimental, ADR-003) |

## `ark.play`

Programmatic play launch, intro cutscene hooks, and result listeners *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.play.launch` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | `ArkGameplayAPI.launch_song` | `(song_id: string, difficulty?: integer, options?: ArkLaunchOptions\|integer) -> boolean, string?` — Acceptance returns true alone. Rejection returns false and an error. Default difficulty 2. Legacy integer mode accepted. Entry, cancellation and expiry are separate internal facts. |
| `ark.play.retry` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `() -> boolean, string?` — One true on acceptance. False and an error on rejection. |
| `ark.play.on_before_launch` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(callback: fun(request: ArkLaunchRequest): boolean?) -> integer` — Return false to veto. Token expires at owner teardown. |
| `ark.play.on_intro_cutscene` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(callback: fun(intro: ArkIntro): boolean?) -> integer` |
| `ark.play.on_result` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(callback: fun(result: ArkPlayResult)) -> integer` — Observes the result once. Does not write or confirm persistence. |
| `ark.play.get_last_session` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `() -> ArkLastLaunch` |
| `ark.play.request_launch` | `experimental` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `3.2.1` | - | `(song_id: string, difficulty?: integer, options?: ArkLaunchSpec) -> integer?, string?` |
| `ark.play.cancel_launch` | `experimental` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `3.2.1` | - | `(request_id: integer) -> boolean, string?` |
| `ark.play.get_launch_status` | `experimental` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `3.2.1` | - | `(request_id: integer) -> ArkLaunchReceipt?` |
| `ark.play.current_run` | `experimental` | `standard` | - | `main_gl` | `3.2.1` | - | `() -> ArkRunSnapshot?` |

## `ark.profile`

Offline player profile display state *(since `0.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.profile.get` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `() -> ArkOfflineProfile` |
| `ark.profile.set_display_name` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(name: string) -> boolean` |
| `ark.profile.get_partner` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `() -> integer` |
| `ark.profile.set_partner` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(partner_id: integer) -> boolean` |

## `ark.reflect`

Whitelist-driven controlled engine reflection (ark.reflect). Read-only inspection requires engine_reflect; field writes, mutating calls, and virtual method hooks strictly require ARK_SANDBOX_OFFLINE + NOT SAVED + OnlineSyncIsolator isolation. *(since `2.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.reflect.classes` | `stable` | `standard` | `ARK_CAP_ENGINE_REFLECT` | `any` | `2.2` | - | `() -> string[]` — List all compile-time whitelisted engine classes available for reflection (security-sensitive classes are omitted at compile time) — Capability gate returns nil and an error on denial. |
| `ark.reflect.describe` | `stable` | `standard` | `ARK_CAP_ENGINE_REFLECT` | `any` | `2.2` | - | `(class_name: string) -> table?, string?` — Inspect whitelisted reflection metadata (fields, methods, access tiers, base chain) for a class by C++ or RTTI name — Capability gate returns nil and an error on denial. |
| `ark.reflect.wrap` | `stable` | `standard` | `ARK_CAP_ENGINE_REFLECT` | `main_gl` | `2.2` | - | `(handle: integer, expected_class?: string) -> userdata?, string?` — Wrap a live generation-checked node handle into a managed ReflectRef userdata (zero raw pointer exposure; exposes :is_valid, :class_name, :rtti, :get, :set, :call) — Capability gate returns nil and an error on denial. |
| `ark.reflect.hook_vmethod` | `stable` | `offline` | `ARK_CAP_ENGINE_REFLECT` | `main_gl` | `2.2` | - | `(target: userdata\|integer, method_name: string, opts_or_cb: table\|function, cb?: function) -> integer?, string?` — Install a Shadow VTable hook on a whitelisted virtual method in Offline Sandbox (latches NOT SAVED, hard-blocks *.lowiro.com, auto-restores vptr on mod unload) — Capability gate returns nil and an error on denial. |
| `ark.reflect.unhook` | `stable` | `offline` | `ARK_CAP_ENGINE_REFLECT` | `main_gl` | `2.2` | - | `(handle: integer) -> boolean` — Remove a previously installed ark.reflect.hook_vmethod hook owned by the calling mod and restore the original vtable when no hooks remain — Capability gate returns nil and an error on denial. |

## `ark.registry`

Typed descriptor registry, HostProfile, and API metadata introspection *(since `0.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.registry.register` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(kind: string, id: string, spec?: ArkDescriptorInput) -> string?, string?` — Register a typed descriptor owned by the calling mod. |
| `ark.registry.unregister` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(kind: string, id: string) -> boolean` — Unregister a descriptor owned by the calling mod. |
| `ark.registry.get` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(kind: string, id: string) -> ArkTypeDescriptor?` — Look up a registered descriptor by kind and id. |
| `ark.registry.describe` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(kind: string, id: string) -> ArkTypeDescriptor?` — Alias for ark.registry.get. |
| `ark.registry.has` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(kind: string, id: string) -> boolean` — Return true if a descriptor with the given kind and id exists. |
| `ark.registry.list` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(kind?: string) -> ArkTypeDescriptor[]` — List all registered descriptors, optionally filtered by kind. |
| `ark.registry.kinds` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `() -> string[]` — List all descriptor kinds currently registered. |
| `ark.registry.host_profile` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `() -> ArkHostProfile` — Return host diagnostics, binding_profile_id/source, binding_coverage_ratio, active capabilities, degraded_capabilities, degraded_modules, and per-module module_capabilities |
| `ark.registry.api_metadata` | `stable` | `standard` | - | `any` | `0.7` | - | `(namespace?: string, stability?: string) -> ArkApiMetadataEntry[]?, string?` — List declarative Lua API binding metadata entries (filterable by namespace and stability tier) |
| `ark.registry.resource_budget` | `experimental` | `standard` | - | `any` | `2.3` | - | `() -> ArkResourceBudgetSnapshot` — Read-only snapshot of tiered per-instance and global resource budgets, peak usage, rejections, throttling posture, and native heap boundary disclosure (ADR-003 experimental). |
| `ark.registry.diagnostics_snapshot` | `experimental` | `standard` | - | `any` | `2.4` | `ArkRuntimeServicesAPI.diagnostics_get_snapshot_json` | `(opts?: ArkDiagnosticsSnapshotOptions) -> ArkHostDiagnosticsSnapshot` — Read-only bounded redacted unified host diagnostic snapshot aggregating instances, async requests, scene/run state, catalog revisions, capability statuses, exclusive resource owners, and tiered budgets (ADR-003 experimental). |

## `ark.replay`

Replay recording, playback, rewind, and ghost pace comparison *(since `0.6`)*

Requires the optional extension/replay provider. Check the namespace before use. Captured functions return nil and an error after unload. Resolve again after reload.

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.replay.is_ready` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.is_ready` | `() -> boolean?, string?` — Provider presence only. After unload a captured closure returns nil and an error. |
| `ark.replay.set_auto_record` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.set_auto_record` | `(enabled?: boolean) -> void` |
| `ark.replay.is_auto_record` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.is_auto_record_enabled` | `() -> boolean` |
| `ark.replay.is_recording` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.is_recording` | `() -> boolean` |
| `ark.replay.start_recording` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.start_recording` | `(song_id: string, difficulty?: integer, chart_revision?: integer) -> boolean, string?` |
| `ark.replay.stop_recording` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.stop_and_save_recording` | `(save?: boolean) -> ArkReplaySummary?` |
| `ark.replay.list` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `(song_id?: string, difficulty?: integer) -> ArkReplaySummary[]` |
| `ark.replay.get` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `(replay_id: string) -> ArkReplayRecord?` |
| `ark.replay.delete` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `(replay_id: string) -> boolean` |
| `ark.replay.get_pb` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.get_pb_replay_id` | `(song_id: string, difficulty?: integer) -> string?` |
| `ark.replay.start_playback` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.start_playback` | `(replay_id: string, opts?: ArkReplayPlaybackOptions) -> boolean, string?` |
| `ark.replay.stop_playback` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.stop_playback` | `() -> void` — No results while live. Resolve ark.replay again after unload. |
| `ark.replay.seek_playback` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.seek_playback` | `(target_ms: integer) -> boolean, string?` |
| `ark.replay.set_free_camera` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.set_free_camera` | `(enabled?: boolean) -> boolean, string?` |
| `ark.replay.set_free_camera_pose` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `(pose: ArkFreeCameraPose) -> boolean, string?` |
| `ark.replay.get_playback_state` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.get_playback_snapshot` | `() -> ArkReplayPlaybackState` |
| `ark.replay.get_judgement_counts` | `stable` | `standard` | - | `main_gl` | `1.2` | - | `() -> ArkReplayJudgementCounts` |
| `ark.replay.set_judgement_hud_enabled` | `stable` | `standard` | - | `main_gl` | `1.2` | - | `(enabled?: boolean) -> void` |
| `ark.replay.is_judgement_hud_enabled` | `stable` | `standard` | - | `main_gl` | `1.2` | - | `() -> boolean` |
| `ark.replay.set_auto_pb_ghost` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.set_auto_pb_ghost` | `(enabled?: boolean) -> void` |
| `ark.replay.is_auto_pb_ghost` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `() -> boolean` |
| `ark.replay.set_ghost_hud_enabled` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.set_ghost_hud_enabled` | `(enabled?: boolean) -> void` |
| `ark.replay.is_ghost_hud_enabled` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `() -> boolean` |
| `ark.replay.load_ghost` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.load_ghost` | `(replay_id: string, label?: string) -> boolean, string?` |
| `ark.replay.clear_ghost` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.clear_ghost` | `() -> void` |
| `ark.replay.get_ghost_pace` | `stable` | `standard` | - | `main_gl` | `0.6` | `ArkReplayAPI.get_ghost_pace` | `() -> ArkGhostPaceSnapshot` |
| `ark.replay.on_ghost_update` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `(callback: ArkGhostUpdateCallback) -> integer` |
| `ark.replay.off_ghost_update` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `(handle: integer) -> boolean` |
| `ark.replay.on_replay_recorded` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `(callback: ArkReplayRecordedCallback) -> integer` |
| `ark.replay.off_replay_recorded` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `(handle: integer) -> boolean` |

## `ark.results`

Independent Results scene snapshot and return routing *(since `0.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.results.is_active` | `experimental` | `standard` | - | `main_gl` | `0.2` | - | `() -> boolean` |
| `ark.results.get_last_run` | `experimental` | `standard` | - | `main_gl` | `0.2` | - | `() -> ArkCompletedRun?` |
| `ark.results.retry` | `experimental` | `standard` | - | `main_gl` | `0.2` | - | `() -> boolean, string?` |
| `ark.results.set_return_route` | `experimental` | `standard` | - | `main_gl` | `0.2` | - | `(route: string) -> boolean` |
| `ark.results.get_return_route` | `experimental` | `standard` | - | `main_gl` | `0.2` | - | `() -> string` |

## `ark.scenecontrol`

ArcCreate .arcpkg import, AFF dialect lowering, ScGraph IR evaluation & load-time Lua compiler *(since `1.3`)*

Requires the optional extension/scenecontrol provider. Check the namespace before use. Captured functions return nil and an error after unload. Resolve again after reload.

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.scenecontrol.is_ready` | `stable` | `standard` | - | `any` | `1.3` | `ArkScenecontrolAPI.is_ready` | `() -> boolean` — Returns true when the standalone ark.scenecontrol extension is active. |
| `ark.scenecontrol.get_status` | `stable` | `standard` | - | `any` | `1.3` | `ArkScenecontrolAPI.get_status` | `() -> ArkScenecontrolStatus` — Returns active ScGraph IR statistics, capability degradation counts, and source identifier. |
| `ark.scenecontrol.is_arcpkg` | `stable` | `standard` | - | `any` | `1.3` | `ArkScenecontrolAPI.is_arcpkg_file` | `(archive_path: string) -> boolean` — Probes whether a ZIP archive contains a root index.yml identifying an ArcCreate .arcpkg package. |
| `ark.scenecontrol.import_arcpkg` | `stable` | `standard` | `ARK_CAP_FILE_IMPORT` | `any` | `1.3` | `ArkScenecontrolAPI.import_arcpkg` | `(archive_path: string, output_root: string) -> ArkArcpkgImportSummary?` — Imports an ArcCreate .arcpkg package via the extension pipeline, preserving .source AFF, .sc.json, and Scenecontrol assets. — Capability gate returns nil and an error on denial. |
| `ark.scenecontrol.import_arcpkg_manifest` | `stable` | `standard` | `ARK_CAP_FILE_IMPORT` | `any` | `1.3` | - | `(archive_path: string, output_root: string, options_json?: string) -> string` — Imports an ArcCreate .arcpkg package (optionally filtered by level_identifiers JSON option) into output_root and returns a full JSON manifest with levels, difficulties, packs, warnings, and failures. — Capability gate returns nil and an error on denial. |
| `ark.scenecontrol.lower_arccreate_aff` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `any` | `1.3` | `ArkScenecontrolAPI.lower_arccreate_aff` | `(aff_text: string, song_dir?: string) -> string?` — Lowers an ArcCreate dialect AFF chart (comma attributes, include/fragment, arcresolution, wide arctap) into native AFF. — Capability gate returns nil and an error on denial. |
| `ark.scenecontrol.load_sc_json` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `any` | `1.3` | `ArkScenecontrolAPI.load_sc_json` | `(source_id: string, json_utf8: string, available_context?: integer) -> boolean, string?` — Parses, validates, constant-folds, and activates a compiled ArcCreate .sc.json ScGraph. — Capability gate returns nil and an error on denial. |
| `ark.scenecontrol.compile_lua_dir` | `stable` | `standard` | `ARK_CAP_CUSTOM_CHART` | `any` | `1.3` | `ArkScenecontrolAPI.compile_lua_dir` | `(source_id: string, scenecontrol_dir: string, chart_stem?: string, aff_text?: string, available_context?: integer) -> boolean, string?` — Compiles Scenecontrol/init.lua + <chart_stem>.lua + AFF scenecontrol events in a short-lived sandboxed Lua 5.4.7 VM into an immutable ScGraph. — Capability gate returns nil and an error on denial. |
| `ark.scenecontrol.sample` | `stable` | `standard` | - | `any` | `1.3` | `ArkScenecontrolAPI.sample_active` | `(timing_ms: number, score?: number, combo?: number, bpm?: number, is_mirror_on?: boolean) -> boolean` — Evaluates the active ScGraph at the specified timing and context using zero-allocation native C++20 evaluation. |
| `ark.scenecontrol.reset` | `stable` | `standard` | - | `any` | `1.3` | `ArkScenecontrolAPI.reset_active` | `(reset_random?: boolean) -> void` — Resets trigger state (and optionally deterministic random streams) on the active ScGraph. |
| `ark.scenecontrol.clear` | `stable` | `standard` | - | `any` | `1.3` | `ArkScenecontrolAPI.clear_active` | `() -> void` — Releases the active compiled ScGraph. |

## `ark.scenes`

Active scene stack inspection, custom scene types, and scene/cache lifecycle controls *(since `0.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.scenes.of` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(root_handle: integer) -> ArkActiveScene?` — Inspect an active scene handle (returns lightweight scene metadata or custom scene proxy) |
| `ark.scenes.current` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `() -> ArkActiveScene?` — Inspect the currently active top scene (returns scene info table or custom scene proxy) |
| `ark.scenes.list` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `() -> ArkActiveScene[]` — List active primary and custom scenes |
| `ark.scenes.register_type` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(local_name: string, spec: ArkSceneTypeSpec) -> string?, string?` — Register a mod-owned custom scene type |
| `ark.scenes.unregister_type` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(type_id: string) -> boolean` — Unregister a mod-owned custom scene type |
| `ark.scenes.list_types` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `() -> ArkSceneTypeInfo[]` — List all registered custom scene types |
| `ark.scenes.open` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(type_id: string, params?: any, mode_or_opts?: 'push' \| 'replace' \| ArkSceneOpenOptions) -> table?, string?` — Instantiate and present a custom scene (direct or wrapped in vanilla TransitionShutter) — The registered scene type defines its initialization data. |
| `ark.scenes.open_native` | `stable` | `standard` | - | `main_gl` | `3.3` | - | `(scene_name: 'MainMenuScene'\|'SongSelectScene'\|'StartScene', opts?: ArkNativeSceneOpenOptions) -> boolean, string?` — Transition to a native Arcaea scene (MainMenuScene, SongSelectScene, or StartScene) directly or via vanilla TransitionShutter |
| `ark.scenes.close` | `stable` | `standard` | - | `main_gl` | `0.2` | - | `(scene_or_root?: ArkActiveScene \| integer) -> boolean` — Dismiss an active custom scene |
| `ark.scenes.return_to_start` | `stable` | `standard` | - | `main_gl` | `2.1` | `ArkRuntimeServicesAPI.lifecycle_return_to_start_scene` | `(purge_caches?: boolean) -> boolean` — Safely transition to StartScene via verified Director::replaceScene |
| `ark.scenes.purge_caches` | `stable` | `standard` | - | `main_gl` | `2.1` | `ArkRuntimeServicesAPI.lifecycle_purge_caches` | `() -> boolean` — Purge FileUtils VFS path cache and unused Cocos2d-x GPU textures |
| `ark.scenes.snapshot` | `experimental` | `standard` | - | `main_gl` | `3.2.1` | - | `() -> ArkSceneState?` |
| `ark.scenes.is_ready` | `experimental` | `standard` | - | `main_gl` | `3.2.1` | - | `() -> boolean` |
| `ark.scenes.is_interactive` | `experimental` | `standard` | - | `main_gl` | `3.2.1` | - | `() -> boolean` |
| `ark.scenes.generation` | `experimental` | `standard` | - | `main_gl` | `3.2.1` | - | `(root?: integer) -> integer` |
| `ark.scenes.on_ready` | `experimental` | `standard` | - | `main_gl` | `3.2.1` | - | `(cb: ArkSceneStateListener) -> integer` |
| `ark.scenes.on_transition_begin` | `experimental` | `standard` | - | `main_gl` | `3.2.1` | - | `(cb: ArkSceneStateListener) -> integer` |
| `ark.scenes.on_transition_end` | `experimental` | `standard` | - | `main_gl` | `3.2.1` | - | `(cb: ArkSceneStateListener) -> integer` |
| `ark.scenes.on_interactivity_changed` | `experimental` | `standard` | - | `main_gl` | `3.2.1` | - | `(cb: ArkSceneStateListener) -> integer` |
| `ark.scenes.on_mount_lost` | `experimental` | `standard` | - | `main_gl` | `3.2.1` | - | `(cb: ArkSceneStateListener) -> integer` |
| `ark.scenes.unsubscribe` | `experimental` | `standard` | - | `main_gl` | `3.2.1` | - | `(token: integer) -> boolean` |
| `ark.scenes.resolve_mount` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `3.2.1` | - | `(slot: 'home'\|'song_select'\|'pause'\|'hud'\|'results') -> ArkBorrowedMount?, string?` |
| `ark.scenes.release_mount` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `3.2.1` | - | `(token: integer) -> boolean` |
| `ark.scenes.is_transitioning` | `stable` | `standard` | - | `main_gl` | `3.3` | - | `() -> boolean` — True while a native TransitionShutter, Director scene swap, or mod-owned custom transition lock is active |
| `ark.scenes.transition_state` | `stable` | `standard` | - | `main_gl` | `3.3` | - | `() -> ArkNativeTransitionState` — Inspect the kernel single-flight scene transition FSM (active, phase, from_scene, to_scene, used_shutter, redirected, custom_owned) |
| `ark.scenes.begin_custom_transition` | `stable` | `standard` | - | `main_gl` | `3.3` | - | `(to_scene?: string) -> integer?, string?` — Acquire the single-flight transition lock for a mod-drawn Cocos/shader/WebView transition (auto-released on mod unload or watchdog) |
| `ark.scenes.end_custom_transition` | `stable` | `standard` | - | `main_gl` | `3.3` | - | `(token?: integer) -> boolean` — Release a custom transition lock previously acquired by begin_custom_transition |
| `ark.scenes.on_transition_midpoint` | `stable` | `standard` | - | `main_gl` | `3.3` | - | `(cb: ArkSceneStateListener) -> integer` — Subscribe to the closed-door midpoint of a native TransitionShutter (after outgoing scene exit, before doors open) |
| `ark.scenes.overlay_root` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `3.3` | - | `() -> ArkNode?` — Return the persistent cross-scene Cocos overlay root (Director::_notificationNode) that survives Director::replaceScene for custom Cocos/shader transitions |
| `ark.scenes.capabilities` | `stable` | `standard` | - | `main_gl` | `3.3` | - | `() -> ArkSceneTransitionCapabilities` — Query which native scene factories, vanilla shutters, return route redirection, and overlay primitives are available on this game binary |
| `ark.scenes.role` | `stable` | `standard` | - | `any` | `3.3` | - | `(scene_name: string) -> ArkSceneRole` — Classify a scene or layer name as 'main', 'overlay' (e.g. PauseLayer), or 'embedded' (e.g. TopBar) |
| `ark.scenes.set_return_route` | `stable` | `standard` | - | `main_gl` | `3.3` | - | `(spec: ArkReturnRouteSpec) -> integer?, string?` — Register a declarative kernel return route rule that redirects Director::replaceScene (e.g. intercepting SongSelectScene on GameScene/ResultsScene exit) |
| `ark.scenes.clear_return_route` | `stable` | `standard` | - | `main_gl` | `3.3` | - | `(route_id?: integer) -> boolean` — Clear one return route owned by the calling mod, or all of its routes when route_id is omitted |
| `ark.scenes.get_return_routes` | `stable` | `standard` | - | `main_gl` | `3.3` | - | `(all?: boolean) -> ArkReturnRouteInfo[]` — List active return routes owned by the calling mod (or all mods when all is true) |

## `ark.settings`

Unified per-mod declarative & imperative configuration API (replaces legacy dual settings/mod_settings) *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.settings.add_category` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(id: string, label: string, order?: integer) -> boolean` — Default order 100. Outside signed 32-bit range returns false without registering. |
| `ark.settings.add_toggle` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(id: string, category: string, title: string, description?: string, options?: string[], default_option?: integer, submenu?: string) -> boolean` — Zero-based selection, default 0. Outside signed 32-bit range returns false without registering. |
| `ark.settings.add_slider` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(id: string, category: string, title: string, description: string\|nil, minimum: number, maximum: number, initial?: number, submenu?: string) -> boolean` — Initial value defaults to minimum. |
| `ark.settings.add_action` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(id: string, category: string, title: string, description?: string, callback?: fun(), button_label?: string, submenu?: string) -> boolean` |
| `ark.settings.add_text` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(id: string, category: string, title: string, description?: string, text?: string, submenu?: string) -> boolean` |
| `ark.settings.add_text_input` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(id: string, category: string, title: string, description?: string, text?: string, callback?: fun(value: string), hint?: string, submenu?: string) -> boolean` |
| `ark.settings.add_submenu` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(id: string, category: string, title: string, description: string\|nil, target: string, callback?: fun(), label?: string, submenu?: string) -> boolean` |
| `ark.settings.remove_item` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(id: string, owner?: string) -> boolean` |
| `ark.settings.update_item` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(spec: ArkSettingItemUpdate, owner?: string) -> boolean` — Update title, description, options, text, hint, or action callback of an existing mod setting item. |
| `ark.settings.clear_items` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(category?: string, submenu?: string, owner?: string) -> integer` |
| `ark.settings.refresh` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `() -> void` |
| `ark.settings.open_submenu` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(id: string, submenu?: string) -> boolean` |
| `ark.settings.go_back` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `() -> boolean` |
| `ark.settings.get_text` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(id: string, owner?: string) -> string?` |
| `ark.settings.set_text` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(id: string, text: string, owner?: string) -> boolean` |
| `ark.settings.get_option` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(id: string, owner?: string) -> integer?` — Missing option returns nil. Zero is a valid option. |
| `ark.settings.set_option` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(id: string, option: integer, owner?: string) -> boolean` |
| `ark.settings.get_float` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(id: string, owner?: string) -> number?` |
| `ark.settings.set_float` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(id: string, value: number, owner?: string) -> boolean` |
| `ark.settings.on_change` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(id: string, callback: ArkSettingCallback) -> integer` — Zero if unavailable. |
| `ark.settings.off_change` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(token: integer) -> boolean` — True indicates a removal call on a live service. Zero or a negative token returns false. |
| `ark.settings.trigger_action` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(id: string, owner?: string) -> boolean` |
| `ark.settings.has_config` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `(owner?: string) -> boolean` |
| `ark.settings.list_categories` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(owner?: string) -> ArkCategory[]` |
| `ark.settings.list_items` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(owner?: string, category?: string) -> ArkSetting[]` |
| `ark.settings.open_config` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `(owner: string, parent: ArkNode, submenu?: string, on_close?: fun()) -> boolean` |
| `ark.settings.close_config` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `(apply?: boolean) -> void` |
| `ark.settings.is_config_open` | `stable` | `standard` | - | `main_gl` | `0.6` | - | `() -> boolean, string?` |
| `ark.settings.enable_native_page_injection` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(enabled: boolean) -> boolean` |
| `ark.settings.native_page_status` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `() -> ArkSettingsPage` |

## `ark.song_select`

SongSelect view model, sorting, filtering, and presentation takeover *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.song_select.is_active` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `() -> boolean` |
| `ark.song_select.get_selection` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `() -> ArkSongSelection` |
| `ark.song_select.select_pack` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(pack_id: string) -> boolean` — Requests a logical pack. A true return alone does not prove presentation. |
| `ark.song_select.get_selected_pack` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `() -> string` — Empty if unavailable. |
| `ark.song_select.select_song` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(song_id: string, difficulty?: integer, play_preview?: boolean) -> boolean` — Logical ID, difficulty defaults to 2 and clamps to 0..4. Preview defaults to true. No launch. — Defaults difficulty=2, play_preview=true. |
| `ark.song_select.set_difficulty` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(difficulty: integer) -> boolean` — Signed 32-bit rating class clamped to 0..4. |
| `ark.song_select.set_partner` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(partner_id: integer) -> boolean` |
| `ark.song_select.get_partner` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `() -> integer` — Zero if unavailable. |
| `ark.song_select.get_layer` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(layer: string) -> ArkNode` — Borrowed from the current scene. Zero if unavailable. |
| `ark.song_select.set_native_ui_visible` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(visible: boolean) -> boolean` |
| `ark.song_select.is_native_ui_visible` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `() -> boolean` — Defaults to true without a service. |
| `ark.song_select.set_pack_list_visible` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(visible: boolean) -> boolean` |
| `ark.song_select.is_pack_list_visible` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `() -> boolean` — Defaults to true without a service. |
| `ark.song_select.set_filter` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(filter?: ArkSongFilterOptions) -> boolean` — Replaces the model filter. Failed service lookup returns false. |
| `ark.song_select.get_filter` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `() -> ArkSongFilter` |
| `ark.song_select.clear_filter` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `() -> boolean` — Idempotent. True even without a service. |
| `ark.song_select.set_sort` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(key: ArkSongSortKey, ascending?: boolean) -> boolean` — Ascending by default. Unrecognized strings select default order. |
| `ark.song_select.get_sort` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `() -> ArkSongSort` — Default ascending sort without a service. |
| `ark.song_select.get_visible_packs` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `() -> ArkVisiblePack[]` — Fresh array. Empty on unavailable service. No cursor. |
| `ark.song_select.get_visible_songs` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(pack_id?: string, difficulty_for_score?: integer) -> ArkVisibleSong[]` — Fresh array. Empty pack uses the model filter, score difficulty defaults to -1. |
| `ark.song_select.set_display_override` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(song_id: string, display: ArkDisplayOverride) -> boolean` |
| `ark.song_select.clear_display_override` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(song_id?: string) -> boolean` — Empty ID clears caller overrides. True even without a service. |
| `ark.song_select.on_selection_changed` | `stable` | `standard` | `ARK_CAP_SONG_SELECT` | `main_gl` | `0.1` | - | `(callback: ArkSelectionCallback) -> integer` — Subscription token, zero without a service. Removed with the instance. |
| `ark.song_select.off_selection_changed` | `experimental` | `standard` | - | `main_gl` | `3.2.1` | - | `(token: integer) -> boolean` |

## `ark.storage`

Per-mod sandboxed persistent key-value storage *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.storage.get` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(key: string, default?: string) -> string?` — On a missing key or unavailable service returns the actual second argument unchanged, even a different type, or nil. — Overload fun(key: string, default: any): any |
| `ark.storage.set` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(key: string, value: string) -> boolean` — Changes the owner store in memory. Use save to request persistence. |
| `ark.storage.get_num` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(key: string, default?: number) -> number?` — On a missing key or unavailable service returns the actual second argument unchanged, even a different type, or nil. — Overload fun(key: string, default: any): any |
| `ark.storage.set_num` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(key: string, value: number) -> boolean` — Changes the owner store in memory. Use save to request persistence. |
| `ark.storage.get_bool` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(key: string, default?: boolean) -> boolean?` — On a missing key or unavailable service returns the actual second argument unchanged, even a different type, or nil. — Overload fun(key: string, default: any): any |
| `ark.storage.set_bool` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(key: string, value: boolean) -> boolean` — Changes the owner store in memory. Use save to request persistence. |
| `ark.storage.remove` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(key: string) -> boolean` |
| `ark.storage.save` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `() -> boolean` — Explicit persistence result for the caller store. False without a service. |
| `ark.storage.data_dir` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `() -> string?` |
| `ark.storage.dir_stats` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(path?: string) -> ArkDirectoryStats?` |
| `ark.storage.list_files` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(path?: string) -> ArkStorageFile[]` |
| `ark.storage.read_file` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(path: string, max_bytes?: integer) -> string?, string?` — Byte string, default limit 16777216 bytes. Nil and error on failure. |
| `ark.storage.write_file` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(path: string, data: string) -> boolean, string?` |
| `ark.storage.decode_base64` | `stable` | `standard` | - | `main_gl` | `3.2` | - | `(encoded: string) -> string?, string?` — Decode a padded RFC 4648 Base64 byte string (up to 8 MiB encoded). Whitespace is ignored. |
| `ark.storage.delete_file` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(path: string) -> boolean, string?` |
| `ark.storage.clear_dir` | `stable` | `standard` | - | `main_gl` | `2.1` | - | `(path?: string) -> boolean, string?` |

## `ark.story`

Custom story routes, VN playback, and native VN asset hooks *(since `0.3`)*

Requires the optional extension/story provider. Check the namespace before use. Captured functions return nil and an error after unload. Resolve again after reload.

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.story.register_route` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.register_act` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.register_entry` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.register_command` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.parse_script` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.list_routes` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.list_acts` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.list_entries` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.get_entry` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.is_unlocked` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.is_completed` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.mark_completed` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.select_route` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.select_act` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.select_entry` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.start_entry` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.advance` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.choose` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.stop` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.get_playback_state` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.on_segment` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.on_native_vn_command` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.unregister_native_vn_command` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.register_dialogue_override` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | `ArkStoryVnAPI.register_dialogue_override` |  |
| `ark.story.set_var` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | `ArkStoryVnAPI.set_var` |  |
| `ark.story.get_var` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | `ArkStoryVnAPI.get_var` |  |
| `ark.story.eval_condition` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.set_post_game_return` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.clear_post_game_return` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | `ArkStoryVnAPI.clear_post_game_return` |  |
| `ark.story.native_vn_status` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.mount_vn_asset` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.mount_vn_audio` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.mount_vn_script` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.mount_vn_script_text` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.register_vn_script_override` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | `ArkStoryVnAPI.register_vn_script_override` |  |
| `ark.story.list_vn_assets` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.register_character_tab` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.list_character_tabs` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.select_character_tab` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.set_graph_layout` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.render_graph_overlay` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.clear_graph_overlay` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.set_hide_locked_progress_entries` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |
| `ark.story.get_hide_locked_progress_entries` | `stable` | `standard` | `ARK_CAP_STORY_SCRIPT` | `main_gl` | `0.3` | - |  |

## `ark.theme`

Multi-mod UI theme tokens and asset overrides *(since `0.6`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.theme.register_font` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(target_vfs_path: string, host_file_path: string, priority?: integer) -> boolean` — Register a scoped font file override for target_vfs_path. — Defaults priority=250. |
| `ark.theme.register` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(id: string, spec: ArkThemeSpec) -> boolean` — Register a named UI/audio/asset theme owned by this mod. |
| `ark.theme.unregister` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(id: string) -> boolean` — Unregister a theme previously registered by this mod. |
| `ark.theme.activate` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkI18nThemeAPI.activate_theme` | `(id: string) -> boolean` — Activate a registered theme as the active base theme. |
| `ark.theme.deactivate` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkI18nThemeAPI.deactivate_theme` | `() -> boolean` — Deactivate the currently active base theme. |
| `ark.theme.get_active` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `() -> string` — Return the active base theme ID (empty string if none). |
| `ark.theme.list` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `() -> ArkThemeSummary[]` — List all registered themes. |
| `ark.theme.bind_song` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(song_id: string, theme_id: string) -> boolean` — Bind a scoped theme to a specific song_id. |
| `ark.theme.unbind_song` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(song_id: string) -> boolean` — Remove a song-scoped theme binding owned by this mod. |
| `ark.theme.restore` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.3` | - | `(opts?: ArkThemeRestoreOptions\|string) -> ArkThemeRestoreReport?, string?` — Restore base/scoped theme mounts and rewrite rules, purge VFS and TextureCache, clear optional caller VFS scopes, and report synchronized 4K/6K extra lane and judgement line asset states |

## `ark.ui`

Managed Cocos2d-x nodes, overlays, buttons, modals, and vector drawing *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.ui.on_pause_overlay` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(callback: fun(root: ArkNode)) -> integer` — Callback receives a borrowed overlay root only. Unregister or release with owner. |
| `ark.ui.unregister_pause_overlay` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(token: integer) -> boolean` |
| `ark.ui.add_pause_button` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(id: string, label: string, callback: fun(clicked_id: string)) -> integer` — Instance-owned token, zero without a service. Remove with remove_pause_button. |
| `ark.ui.remove_pause_button` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.5` | - | `(token: integer) -> boolean` |
| `ark.ui.find_child` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(parent: ArkNode, name: string) -> ArkNode` |
| `ark.ui.find_child_recursive` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(parent: ArkNode, name: string, max_depth?: integer) -> ArkNode` |
| `ark.ui.get_parent` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode) -> ArkNode` |
| `ark.ui.get_customize_button` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(main_menu_root: ArkNode) -> ArkNode` |
| `ark.ui.get_dialog_content_container` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(dialog_root: ArkNode) -> ArkNode` |
| `ark.ui.get_visible_size` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `() -> number, number` — Design width and height, fallback 1280 and 720. |
| `ark.ui.get_visible_rect` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.get_visible_rect` | `() -> number, number, number, number` — Origin x and y, width and height in design coordinates. |
| `ark.ui.play_sfx` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(sfx_id?: integer) -> boolean` — Defaults sfx_id=13. |
| `ark.ui.get_content_size` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode) -> number?, number?` |
| `ark.ui.get_scale` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode) -> number?, number?` |
| `ark.ui.get_anchor` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode) -> number?, number?` |
| `ark.ui.get_design_bounds` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode) -> number?, number?, number?, number?` |
| `ark.ui.size_sprite` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, width: number, height: number) -> boolean` |
| `ark.ui.register_button` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, modal_only: boolean, on_click: fun(), on_press?: fun(pressed: boolean)) -> integer` |
| `ark.ui.unregister_button` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(token: integer) -> boolean` |
| `ark.ui.register_scroll_area` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, modal_only: boolean, on_scroll: fun(dy: number)) -> integer` |
| `ark.ui.register_scroll_rect` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(owner_node: ArkNode, x: number, y: number, width: number, height: number, modal_only: boolean, on_scroll: fun(dy: number)) -> integer` |
| `ark.ui.register_drag_rect` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, x: number, y: number, width: number, height: number, modal_only: boolean, callback: ArkDragCallback) -> integer` |
| `ark.ui.unregister_scroll_area` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(token: integer) -> boolean` |
| `ark.ui.unregister_drag_area` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(token: integer) -> boolean` |
| `ark.ui.create_sprite` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(parent: ArkNode, path: string, z?: integer) -> ArkNode` |
| `ark.ui.load_csb` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(parent: ArkNode, csb_path: string, z?: integer) -> ArkNode` |
| `ark.ui.create_label` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.create_label` | `(parent: ArkNode, text: string, scale?: number, z?: integer) -> ArkNode` — Scale defaults to 1 and z to 10. Returns zero on failure. |
| `ark.ui.set_text` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.set_handle_text` | `(node: ArkNode, text: string) -> boolean` |
| `ark.ui.set_font` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `3.1` | - | `(node: integer, font_path: string) -> boolean` — Set TTF/OTF font asset path (game Fonts/* or VFS mod font) on a label node |
| `ark.ui.set_sprite_texture` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(sprite: ArkNode, texture_path: string) -> boolean` |
| `ark.ui.create_dialog_panel` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(parent: ArkNode, title: string, z?: integer) -> ArkNode` |
| `ark.ui.create_button` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(parent: ArkNode, texture: string, label: string, x: number, y: number, width: number, height: number, z: integer\|nil, callback: fun(), modal_only?: boolean) -> ArkNode` — Nil z selects 20. Zero on failure. |
| `ark.ui.create_native_button` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(parent: ArkNode, normal_tex: string, pressed_tex?: string, z?: integer, on_click?: fun()) -> ArkNode` |
| `ark.ui.push_modal` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(id: string, owner_or_options?: ArkNode\|ArkModalOptions) -> boolean` |
| `ark.ui.pop_modal` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(id: string) -> void` |
| `ark.ui.create_bar` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(parent: ArkNode, bg_texture: string, fill_texture: string, width: number, height: number, horizontal?: boolean, z?: integer) -> ArkNode` |
| `ark.ui.set_bar_progress` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(bar: ArkNode, progress: number) -> boolean` |
| `ark.ui.get_bar_progress` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(bar: ArkNode) -> number?` |
| `ark.ui.remove` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.remove_handle_node` | `(node: ArkNode) -> boolean` |
| `ark.ui.is_valid` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.is_handle_valid` | `(node: ArkNode) -> boolean` |
| `ark.ui.fields` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `2.1` | - | `(node: integer) -> table\|nil` — Get the calling Mod's state table for a live node handle. The host releases its reference when the node is invalidated or the Mod unloads. — Caller-defined fields are associated with the node lifetime. |
| `ark.ui.set_pos` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, x: number, y: number) -> boolean` |
| `ark.ui.get_pos` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode) -> number?, number?` |
| `ark.ui.set_scale` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, sx: number, sy?: number) -> boolean` |
| `ark.ui.set_rotation` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, degrees: number) -> boolean` |
| `ark.ui.set_position_3d` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, x: number, y: number, z: number) -> boolean` |
| `ark.ui.set_rotation_3d` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, x: number, y: number, z: number) -> boolean` |
| `ark.ui.set_scale_3d` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, x: number, y: number, z: number) -> boolean` |
| `ark.ui.set_anchor` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, x: number, y: number) -> boolean` |
| `ark.ui.set_size` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, width: number, height: number) -> boolean` |
| `ark.ui.set_visible` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, visible: boolean) -> boolean` |
| `ark.ui.set_opacity` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, alpha: integer) -> boolean` — Integer alpha clamps to 0..255 before byte conversion. |
| `ark.ui.set_cascade_opacity` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, enabled: boolean) -> boolean` |
| `ark.ui.set_color` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, red: integer, green: integer, blue: integer) -> boolean` — RGB bytes in 0..255. |
| `ark.ui.set_z` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, z_order: integer) -> boolean` |
| `ark.ui.get_z` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode) -> integer?` |
| `ark.ui.set_camera_mask` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, mask: integer, apply_children?: boolean) -> boolean` |
| `ark.ui.get_camera_mask` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode) -> integer?` |
| `ark.ui.set_shader_float` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, uniform: string, value: number) -> boolean` |
| `ark.ui.create_draw_node` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.create_draw_node` | `(parent: ArkNode, z?: integer) -> ArkNode` |
| `ark.ui.draw_clear` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode) -> boolean` |
| `ark.ui.draw_solid_rect` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.draw_solid_rect` | `(node: ArkNode, x1: number, y1: number, x2: number, y2: number, r: integer, g: integer, b: integer, a?: integer) -> boolean` |
| `ark.ui.draw_rect` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | `ArkUiTreeAPI.draw_rect` | `(node: ArkNode, x1: number, y1: number, x2: number, y2: number, width: number, r: integer, g: integer, b: integer, a?: integer) -> boolean` |
| `ark.ui.draw_line` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, x1: number, y1: number, x2: number, y2: number, width: number, r: integer, g: integer, b: integer, a?: integer) -> boolean` |
| `ark.ui.draw_circle` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, cx: number, cy: number, radius: number, r: integer, g: integer, b: integer, a?: integer, segments?: integer) -> boolean` |
| `ark.ui.draw_poly` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, points: ArkPoint[]\|number[][], r: integer, g: integer, b: integer, a?: integer) -> boolean` |
| `ark.ui.draw_poly_outline` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.1` | - | `(node: ArkNode, points: ArkPoint[]\|number[][], thickness: number, r: integer, g: integer, b: integer, a?: integer, closed?: boolean) -> boolean` |
| `ark.ui.on_key_event` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(handler: fun(ev: ArkPlatformKeyEvent): boolean?, opts?: ArkKeyEventOptions\|integer) -> integer` — Register a global back-key/keyboard listener (hardware volume and power keys always pass through) |
| `ark.ui.unregister_key_event` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(handle: integer) -> boolean` — Unregister a previously registered key event listener |
| `ark.ui.show_toast` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(message: string, duration_or_opts?: number\|ArkToastOptions) -> boolean` — Show a non-blocking in-game overlay toast banner on the active scene |
| `ark.ui.create_persistent_overlay` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(overlay_id: string, opts?: ArkPersistentOverlayOptions) -> ArkNode?, string?` — Create or update a cross-scene persistent overlay root retained across scene transitions |
| `ark.ui.set_persistent_overlay_scenes` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(overlay_id: string, scenes: string[]\|'all') -> boolean` — Update the scene visibility filter for a persistent overlay |
| `ark.ui.destroy_persistent_overlay` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(overlay_id: string) -> boolean` — Destroy a mod-owned persistent overlay container and all of its children |
| `ark.ui.get_texture_stats` | `stable` | `standard` | - | `main_gl` | `2.3` | `ArkUiTreeAPI.get_texture_memory_stats` | `(mod_id?: string) -> ArkTextureMemoryStats` — Query estimated GPU VRAM bytes, peak usage, rejections, atlas counts, active texture references, and per-mod texture breakdown |
| `ark.ui.set_texture_memory_budget` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `2.3` | `ArkUiTreeAPI.set_texture_memory_budget` | `(budget_bytes: integer) -> boolean` — Set the mobile soft texture VRAM budget in bytes (256 KiB to 1 GiB) and trigger LRU eviction if over budget |
| `ark.ui.purge_unused_textures` | `stable` | `standard` | - | `main_gl` | `2.3` | `ArkUiTreeAPI.purge_unused_textures` | `() -> integer` — Actively reclaim unreferenced mod textures and trigger Cocos TextureCache::removeUnusedTextures |
| `ark.ui.create_slider` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(parent: ArkNode, spec: ArkSliderSpec, on_change?: fun(value: number, phase: string)) -> ArkNode?` — Create an interactive DrawNode + TouchRouter slider widget |
| `ark.ui.set_slider_value` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(slider_handle: integer, value: number) -> boolean` — Set the current value of a slider widget and redraw its thumb/fill |
| `ark.ui.get_slider_value` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.1` | - | `(slider_handle: integer) -> number?` — Query the current value of a slider widget |
| `ark.ui.get_by_id` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.get_by_id` | `(node_id: string, root?: integer) -> integer` — Find a Cocos2d-x node by its semantic ark.node-ids identifier (e.g. 'ark:main-menu/bottom-actions') |
| `ark.ui.set_node_id` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.set_node_id` | `(node: integer, node_id: string) -> boolean` — Assign a semantic node ID to a managed or borrowed Cocos2d-x node |
| `ark.ui.get_node_id` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.get_node_id` | `(node: integer) -> string` — Query the semantic node ID assigned to a Cocos2d-x node |
| `ark.ui.list_node_ids` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | - | `(root?: ArkNode) -> ArkNodeIdEntry[]` — List all semantic node IDs registered in the active scene or under an optional root handle |
| `ark.ui.hit_test_node` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | - | `(design_x: number, design_y: number, root?: ArkNode) -> ArkNodeHitResult?` — Hit-test the live scene graph at Cocos design coordinates for the interactive Node Tree Inspector |
| `ark.ui.set_axis_layout` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.set_axis_layout` | `(container: ArkNode, opts?: ArkAxisLayoutOptions) -> boolean` — Attach a horizontal/vertical AxisLayout with alignment, gap, padding, wrap, auto_grow, and idempotent auto_scale |
| `ark.ui.set_anchor_layout` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.set_anchor_layout` | `(container: ArkNode, opts?: ArkAnchorLayoutOptions) -> boolean` — Attach a 9-point Safe-Area-aware AnchorLayout to a container node |
| `ark.ui.set_anchor_layout_child` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.set_anchor_layout_child` | `(container: integer, child: integer, anchor: string, offset_x?: number, offset_y?: number) -> boolean` — Set a per-child 9-point anchor and offset constraint within an AnchorLayout container |
| `ark.ui.clear_layout` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.clear_layout` | `(container: integer) -> boolean` — Detach any AxisLayout or AnchorLayout managed on a container node |
| `ark.ui.update_layout` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `1.5` | `ArkUiTreeAPI.update_layout` | `(container: integer) -> boolean` — Recompute child layout positions and scales for a layout-managed container |
| `ark.ui.tap_node` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `3.2` | - | `(node: integer) -> boolean` — Synthesize a native touch tap at the center of a Cocos2d-x node |
| `ark.ui.intercept_node_tap` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `3.2` | - | `(node: integer, on_tap: fun()) -> integer` — Redirect a node tap with a native child button. Removing the interceptor restores the original listener. |
| `ark.ui.create_touch_region` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `3.2` | `ArkUiTreeAPI.create_touch_region` | `(anchor: ArkNode, cx: number, cy: number, width: number, height: number, on_tap: fun()) -> ArkNode` — Native hit region in anchor-local fractions, origin bottom left. Remove the returned node with ark.ui.remove. |
| `ark.ui.remove_node_interceptor` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `3.2` | - | `(id: integer) -> boolean` — Unregister a node tap interceptor created by ark.ui.intercept_node_tap |
| `ark.ui.register_button_redirect` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `3.3` | `ArkUiTreeAPI.register_button_redirect` | `(node: ArkNode, on_click: fun(node: ArkNode): boolean?, priority?: integer) -> integer` — Hook a native Cocos ui::Widget/Button click in descending priority order while preserving vanilla press animation. Return true to consume the click, or false/nil to fall through to lower priorities and vanilla behavior. |
| `ark.ui.unregister_button_redirect` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `3.3` | `ArkUiTreeAPI.unregister_button_redirect` | `(redirect_id: integer) -> boolean` — Unregister a prioritized button redirect created by ark.ui.register_button_redirect |

## `ark.ui.csb`

CSB load interception and declarative node patching *(since `0.6`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.ui.csb.on_load` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.register_csb_callback` | `(csb_pattern: string, callback: fun(csb_path: string, root: ArkNode), priority?: integer) -> integer` |
| `ark.ui.csb.add_patch` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(csb_pattern: string, ops: ArkCsbPatchOp[], priority?: integer) -> integer` |
| `ark.ui.csb.remove_patch` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(patch_id: integer) -> boolean` |
| `ark.ui.csb.recent_loads` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `() -> string[]` |

## `ark.ui.tree`

Universal Cocos2d-x scene graph inspection and widget surgery *(since `0.6`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.ui.tree.is_ready` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.is_ready` | `() -> boolean` |
| `ark.ui.tree.status` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `() -> ArkUiTreeStatus` |
| `ark.ui.tree.running_scene` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `() -> ArkNode` |
| `ark.ui.tree.inspect` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(node: ArkNode) -> ArkUiNodeInspect?` |
| `ark.ui.tree.children` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(parent: ArkNode) -> ArkNode[]` |
| `ark.ui.tree.dump` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(root: ArkNode, max_depth?: integer) -> ArkUiTreeDumpEntry[]` |
| `ark.ui.tree.find_path` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(root: ArkNode, path: string) -> ArkNode` |
| `ark.ui.tree.find_all` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(root: ArkNode, query: ArkUiTreeQuery) -> ArkNode[]` |
| `ark.ui.tree.reparent` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(node: ArkNode, new_parent: ArkNode, z_order?: integer) -> boolean` |
| `ark.ui.tree.clone_widget` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.clone_widget` | `(source_widget: ArkNode, target_parent: ArkNode, z_order?: integer) -> ArkNode` |
| `ark.ui.tree.on_widget_click` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(widget: ArkNode, on_click: fun(widget: ArkNode)) -> boolean` |
| `ark.ui.tree.create_container` | `stable` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(parent: ArkNode, z_order?: integer) -> ArkNode` |
| `ark.ui.tree.create_layout` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.create_layout` | `(parent: ArkNode, width?: number, height?: number, clipping?: boolean, z_order?: integer) -> ArkNode` |
| `ark.ui.tree.create_clipping_node` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.create_clipping_node` | `(parent: ArkNode, stencil?: ArkNode, z_order?: integer) -> ArkNode` |
| `ark.ui.tree.create_scale9_sprite` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.create_scale9_sprite` | `(parent: ArkNode, z_order?: integer) -> ArkNode` |
| `ark.ui.tree.set_name` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.set_name` | `(node: ArkNode, name: string) -> boolean` |
| `ark.ui.tree.set_tag` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.set_tag` | `(node: ArkNode, tag: integer) -> boolean` |
| `ark.ui.tree.set_skew` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.set_skew` | `(node: ArkNode, skew_x: number, skew_y: number) -> boolean` |
| `ark.ui.tree.set_cascade_color` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(node: ArkNode, enabled: boolean) -> boolean` |
| `ark.ui.tree.remove_all_children` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(node: ArkNode, cleanup?: boolean) -> boolean` |
| `ark.ui.tree.set_widget_enabled` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.set_widget_enabled` | `(widget: ArkNode, enabled: boolean) -> boolean` |
| `ark.ui.tree.set_widget_touch_enabled` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.set_widget_touch_enabled` | `(widget: ArkNode, enabled: boolean) -> boolean` |
| `ark.ui.tree.set_widget_swallow_touches` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(widget: ArkNode, swallow: boolean) -> boolean` |
| `ark.ui.tree.set_layout_clipping` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | `ArkUiTreeAPI.set_layout_clipping` | `(layout: ArkNode, clipping: boolean) -> boolean` |
| `ark.ui.tree.set_layout_type` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(layout: ArkNode, layout_type: integer) -> boolean` |
| `ark.ui.tree.force_do_layout` | `experimental` | `standard` | `ARK_CAP_HUD_OVERLAY` | `main_gl` | `0.6` | - | `(layout: ArkNode) -> boolean` |

## `ark.unlocks`

Custom song unlock rules (never bypasses official DRM) *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.unlocks.register_rule` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(rule: table) -> boolean, string?` — Register a custom content rule. Optional rating_class gates one difficulty, target_rating_class filters progress. Both default to -1 (any). |
| `ark.unlocks.evaluate` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(song_id: string, difficulty?: integer) -> boolean, string?` — Evaluate song-wide rules and rules for the specified difficulty. Omitting difficulty checks only song-wide rules. |
| `ark.unlocks.remove_rule` | `stable` | `standard` | - | `main_gl` | `1.3` | - | `(id: string) -> boolean` — Unregister one rule owned by this mod. Retain its saved unlock flag for later registration. |
| `ark.unlocks.set_unlocked` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(id: string, unlocked: boolean) -> boolean` — Update a registered custom rule owned by the caller. |
| `ark.unlocks.record_progress` | `stable` | `standard` | - | `main_gl` | `0.1` | - | `(song_id: string, score: integer, cleared: boolean, difficulty?: integer) -> boolean` — Apply progress to the caller's rules. A difficulty-specific condition requires a matching difficulty. |
| `ark.unlocks.list_rules` | `stable` | `standard` | - | `main_gl` | `0.1` | - |  |

## `ark.updater`

First-party Ed25519-verified community updater (L1 hot-updates + L2 Android APK / iOS IPA repacking) *(since `1.2`)*

Requires the optional extension/updater provider. Check the namespace before use. Captured functions return nil and an error after unload. Resolve again after reload.

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.updater.status` | `stable` | `standard` | - | `any` | `1.2` | `ArkUpdaterAPI.get_status` | `() -> ArkUpdaterStatus` — Returns current updater state, available release metadata, progress, and last status message. |
| `ark.updater.configure` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `any` | `1.2` | `ArkUpdaterAPI.configure` | `ark.updater.configure(manifest_url: string, pubkey_hex?: string, mirror_url?: string, ios_handoff?: string) -> boolean, string?` — Configures release manifest URL, Ed25519 publisher public key, optional mirror prefix, and iOS handoff mode. — Capability gate returns nil and an error on denial. |
| `ark.updater.configure_android_signing` | `stable` | `privileged` | `ARK_CAP_FILE_IMPORT` | `any` | `1.2` | `ArkUpdaterAPI.configure_android_signing` | `ark.updater.configure_android_signing(keystore_path: string, alias?: string, password?: string, skip_sign?: boolean) -> boolean, string?` — Configures Android APK signing keystore or unsigned export mode for L2 self-updates. — Capability gate returns nil and an error on denial. |
| `ark.updater.check` | `stable` | `standard` | `ARK_CAP_NET_ROUTE` | `any` | `1.2` | `ArkUpdaterAPI.check_for_updates` | `ark.updater.check() -> boolean, string?` — Fetches the release manifest and its Ed25519 signature, verifies authenticity, and evaluates available updates. — Capability gate returns nil and an error on denial. |
| `ark.updater.verify_manifest` | `stable` | `standard` | - | `any` | `1.2` | `ArkUpdaterAPI.verify_manifest_blob` | `ark.updater.verify_manifest(manifest_json: string, signature_hex: string) -> boolean, string?` — Verifies a raw release-manifest.json blob against its Ed25519 signature and stages it as the active update candidate. |
| `ark.updater.apply` | `stable` | `privileged` | `ARK_CAP_NET_ROUTE` | `any` | `1.2` | `ArkUpdaterAPI.apply_update` | `ark.updater.apply(allow_downgrade?: boolean) -> boolean, string?` — Downloads verified artifacts and applies L1 hot-updates and/or L2 on-device APK/IPA repackaging. — Capability gate returns nil and an error on denial. |
| `ark.updater.cleanup` | `stable` | `privileged` | - | `any` | `1.2` | `ArkUpdaterAPI.cleanup_temp_packages` | `ark.updater.cleanup() -> integer` — Deletes temporary staged downloads and exported update packages, returning the number of removed files. |

## `ark.vfs`

Virtual file system asset mounting and resolution *(since `0.1`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.vfs.mount_file` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `0.1` | `ArkHostVfsAPI.mount_file` | `(virtual_path: string, file: string) -> boolean` |
| `ark.vfs.mount_dir` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `0.1` | `ArkHostVfsAPI.mount_directory` | `(virtual_prefix: string, host_dir_path: string) -> boolean` — Mount a host directory under a virtual VFS prefix for this mod |
| `ark.vfs.mount_file_scoped` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `1.2` | `ArkHostVfsAPI.mount_file_scoped` | `(scope: string, virtual_path: string, host_file_path: string) -> boolean` — Mount a single file under a named sub-scope so it can be unmounted independently via unmount_scoped |
| `ark.vfs.mount_dir_scoped` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `1.2` | `ArkHostVfsAPI.mount_directory_scoped` | `(scope: string, virtual_prefix: string, host_dir_path: string) -> boolean` — Mount a directory under a named sub-scope so it can be unmounted independently via unmount_scoped |
| `ark.vfs.unmount_scoped` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `1.2` | `ArkHostVfsAPI.unmount_scoped` | `(scope: string) -> boolean` — Unmount all file and directory mounts owned by the given sub-scope |
| `ark.vfs.unmount_dir` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `1.2` | `ArkHostVfsAPI.unmount_directory` | `(virtual_prefix: string) -> boolean` — Unmount a single directory mount registered by this mod at virtual_prefix |
| `ark.vfs.resolve_host_path` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `0.1` | - | `(virtual_path: string) -> string?` — Resolve a canonical virtual path to a host filesystem path when mounted or overlaid |
| `ark.vfs.read_song_text` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `0.6` | - | `(song_id: string, filename: string) -> string?, string?` — Read authorized text. UTF-16 LE/BE with BOM is converted to UTF-8. NUL is rejected. Input and output limit: 2 MiB. |
| `ark.vfs.find_song_asset` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `0.6` | - | `(song_id: string, filename: string) -> string?, string?` — Resolve an authorized mounted custom song asset path for song_id and relative filename |
| `ark.vfs.add_rewrite_rule` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `2.2` | `ArkHostVfsAPI.add_rewrite_rule` | `(scope: string, pattern: string, target: string, opts?: ArkVfsRewriteOptions) -> integer?, string?` — Register a scoped glob/prefix/exact VFS rewrite rule (rejects protected catalog/database paths) |
| `ark.vfs.remove_rewrite_rule` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `2.2` | `ArkHostVfsAPI.remove_rewrite_rule` | `(rule_id: integer) -> boolean` — Remove a previously registered VFS rewrite rule owned by this mod and purge path caches |
| `ark.vfs.clear_rewrite_scope` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `2.2` | `ArkHostVfsAPI.clear_rewrite_scope` | `(scope?: string) -> integer` — Remove all VFS rewrite rules under a named scope (or all scopes owned by this mod when omitted) |
| `ark.vfs.list_assets` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `2.2` | `ArkHostVfsAPI.list_assets` | `(virtual_prefix: string, opts?: ArkVfsListOptions) -> string[]` — List available canonical virtual asset paths under virtual_prefix from APK and mounted VFS layers |
| `ark.vfs.exists` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `1.3` | - | `(virtual_path: string) -> boolean` — O(1) check whether a canonical virtual asset exists in VFS overlays, native FileUtils search paths (including cb/active), or bundle assets |
| `ark.vfs.describe_asset` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `1.3` | - | `(virtual_path: string) -> ArkVfsAssetInfo?, string?` — Query canonical provenance, source layer, file metadata, and authorized host path for a virtual asset path |
| `ark.vfs.invalidate_scope` | `stable` | `standard` | `ARK_CAP_VFS_OVERLAY` | `main_gl` | `1.3` | - | `(scope?: string\|ArkVfsInvalidateOptions, opts?: ArkVfsInvalidateOptions) -> ArkVfsInvalidateResult?, string?` — Invalidate VFS resolution caches, optional scoped mounts/rewrites, FileUtils path cache, and Cocos2d-x TextureCache for the caller mod |

## `ark.wasm`

Call a metered export in this Mod's WebAssembly instance with an optional binary payload *(since `2.5`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.wasm.call` | `stable` | `standard` | - | `main_gl` | `2.5` | - | `(export: string, payload?: string, ...: integer) -> integer?, string` |

## `ark.webview`

Sandboxed offline OS WebView surfaces for Mod popups, config UIs, and custom scenes *(since `1.2`)*

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.webview.is_available` | `stable` | `standard` | - | `any` | `1.2` | - | `() -> boolean` — Returns true when the OS WebView platform backend is available on this device. |
| `ark.webview.status` | `stable` | `standard` | - | `any` | `1.2` | `ArkWebViewAPI.get_status` | `() -> ArkWebViewStatus` — Returns current WebView subsystem status (backend_available, active_count, max_concurrent, in_gameplay, safe_mode). |
| `ark.webview.open` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | `ArkWebViewAPI.open` | `(opts: ArkWebViewOpenOptions) -> integer?, string?` — Opens a sandboxed offline WebView modal, panel, or fullscreen overlay owned by the calling Mod. |
| `ark.webview.open_scene` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | - | `(opts: ArkWebViewOpenOptions) -> integer?, ArkNode\|string?` — Opens a WebView bound to a pushed/replaced custom Cocos host scene (pure or transparent hybrid_scene). Returns handle and Cocos scene root on success. |
| `ark.webview.open_settings` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | - | `(mod_id?: string, title?: string, opts?: ArkWebViewSettingsOptions) -> integer?, string?` — Opens the built-in offline WebView settings renderer for a Mod's registered ark.settings / mod.json settings (or global native settings when mod_id is omitted). |
| `ark.webview.close` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | `ArkWebViewAPI.close` | `(handle: integer, reason?: string) -> boolean` — Closes an open WebView owned by the calling Mod. |
| `ark.webview.post_message` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | `ArkWebViewAPI.post_message` | `(handle: integer, event_name: string, payload?: any) -> boolean, string?` — Sends a JSON-encoded event message to a WebView owned by the calling Mod. — The page and mod agree on the JSON message shape. |
| `ark.webview.reply` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | `ArkWebViewAPI.reply` | `(handle: integer, req_id: integer, ok: boolean, payload?: any) -> boolean, string?` — Resolves or rejects an in-flight window.arkWeb.invoke() Promise on a WebView owned by the calling Mod. — The page and mod agree on the JSON message shape. |
| `ark.webview.set_visible` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | `ArkWebViewAPI.set_visible` | `(handle: integer, visible: boolean) -> boolean` — Shows or hides an open WebView owned by the calling Mod. |
| `ark.webview.reload` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | `ArkWebViewAPI.reload` | `(handle: integer) -> boolean` — Reloads an open WebView's local entry document (useful during ark dev --watch hot reload). |
| `ark.webview.is_open` | `stable` | `standard` | - | `any` | `1.2` | `ArkWebViewAPI.is_open` | `(handle: integer) -> boolean` — Returns true if the given WebView handle is currently open. |
| `ark.webview.close_all` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `1.2` | `ArkWebViewAPI.close_all_for_mod` | `(reason?: string) -> integer` — Closes all open WebViews owned by the calling Mod and returns the count closed. |
| `ark.webview.capture` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `3.3` | - | `(handle: integer, opts_or_cb: ArkWebViewCaptureOptions\|ArkWebViewCaptureCallback, cb?: ArkWebViewCaptureCallback) -> boolean, string?` — Asynchronously captures the current rendered frame of an open WebView (visible via PixelCopy or hidden via offscreen draw) to a local image file loadable by ark.ui.create_sprite. |
| `ark.webview.release_snapshot` | `stable` | `privileged` | `ARK_CAP_PLATFORM_UI` | `main_gl` | `3.3` | - | `(path: string) -> boolean` — Deletes a temporary snapshot image previously returned by ark.webview.capture. |

## `ark.world`

Offline custom World Mode chapters, maps, step formulas, and rewards *(since `0.3`)*

Requires the optional extension/world provider. Check the namespace before use. Captured functions return nil and an error after unload. Resolve again after reload.

| Function | Stability | Tier | Capability | Thread | Since | C-ABI Equiv | Notes |
|---|---|---|---|---|---|---|---|
| `ark.world.register_chapter` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `(spec: ArkWorldChapterInput) -> boolean, string?` |
| `ark.world.register_map` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `(spec: ArkWorldMapInput) -> boolean, string?` |
| `ark.world.list_chapters` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `() -> ArkWorldChapter[]` |
| `ark.world.list_maps` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `(chapter_id?: string) -> ArkWorldMap[]` |
| `ark.world.get_map` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `(map_id: string) -> ArkWorldMap?` |
| `ark.world.select_chapter` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `(chapter_id: string) -> boolean` |
| `ark.world.select_map` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `(map_id: string) -> boolean` |
| `ark.world.select_step` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `(step_index: integer) -> boolean` |
| `ark.world.get_progress` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `(map_id: string) -> ArkWorldProgress?` |
| `ark.world.reset_progress` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `(map_id: string) -> boolean, string?` |
| `ark.world.compute_step` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `(ctx: ArkWorldStepFormulaInput) -> number?` |
| `ark.world.start_attempt` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `(map_id: string, song_id: string, difficulty: integer) -> boolean, string?` |
| `ark.world.cancel_pending_attempt` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `() -> boolean` |
| `ark.world.render_map_overlay` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `(opts?: ArkWorldMapOverlayOptions) -> boolean, string?` |
| `ark.world.clear_map_overlay` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `() -> boolean` |
| `ark.world.play_step_animation` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `(from_step: integer, to_step: integer, duration_sec?: number, reverse?: boolean) -> boolean` |
| `ark.world.set_native_map_hidden` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `(hidden?: boolean) -> boolean` |
| `ark.world.get_presentation_state` | `stable` | `standard` | - | `main_gl` | `0.3` | - | `() -> ArkWorldPresentationState` |
