# Lua SDK：曲库、谱面、解析器扩展与自定义音符

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，接口细节仍可能调整）。本页包含 **9 个命名空间 / 140 个 Lua 函数**。

涵盖曲库/曲包查询与热注册（`ark.catalog`）、自制曲注册（`ark.charts`）、AFF 谱面 AST 解析与序列化（`ark.aff`）、通用解析器接管与统一 IR（`ark.parser`）、受控对象生命周期（`ark.object`）、4 阶段谱面编译钩子（`ark.chart_pipeline`）、自定义音符管线（`ark.notes`）、选曲视图控制（`ark.song_select`）及自制曲解锁规则（`ark.unlocks`）。

## 本页命名空间速览

| 命名空间 | 函数数 | 引入版本 | 功能简介 |
| :--- | :---: | :---: | :--- |
| [`ark.catalog`](#arkcatalog) | 57 | `0.1` | Song/pack catalog lookup and hot registration |
| [`ark.charts`](#arkcharts) | 1 | `0.1` | Custom chart registration and offline isolation |
| [`ark.aff`](#arkaff) | 2 | `0.1` | AFF chart parsing, mutation, and serialization |
| [`ark.parser`](#arkparser) | 24 | `1.3` | Universal parser takeover (observe/transform/extend/replace), Unified IR, extension fields, validators & diagnostics |
| [`ark.object`](#arkobject) | 8 | `1.3` | Controlled managed/native object handle lifecycle (create, get/set field, construct, validate, atomic publish, release, inspect) |
| [`ark.chart_pipeline`](#arkchart_pipeline) | 13 | `0.5` | 4-stage native chart compilation pipeline hooks |
| [`ark.notes`](#arknotes) | 5 | `0.4` | Composable custom AFF keywords, note types, and render transforms |
| [`ark.song_select`](#arksong_select) | 24 | `0.1` | SongSelect view model, sorting, filtering, and presentation takeover |
| [`ark.unlocks`](#arkunlocks) | 6 | `0.1` | Custom song unlock rules (never bypasses official DRM) |

## 常用代码示例

```lua
-- 解析并检查 AFF 谱面 AST
local doc = ark.aff.parse("AudioOffset:0\n-\ntiming(0,180.00,4.00);\n(1000,1);\n")
if doc then
    local serialized = ark.aff.serialize(doc)
    ark.log("info", "AFF serialized bytes: " .. tostring(#serialized))
end

-- 查询曲库曲目列表
local songs = ark.catalog.list_songs()
ark.log("info", "Loaded songs: " .. tostring(songs and #songs or 0))
```

---

## `ark.catalog`

Song/pack catalog lookup and hot registration *（引入版本：`0.1`，所属契约域：`live_catalog`，共 57 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.catalog.reload` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkRuntimeServicesAPI.catalog_reload` | Reload and re-index the song and pack catalog from VFS and live overlays |
| `ark.catalog.list_packs` | `() -> ArkVisiblePack[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | List all indexed official and custom packs |
| `ark.catalog.get_pack` | `(pack_id: string) -> ArkVisiblePack?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Look up a single pack by pack_id |
| `ark.catalog.list_songs` | `(filter?: ArkCatalogSongFilter) -> ArkVisibleSong[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | List indexed songs matching an optional filter |
| `ark.catalog.get_song` | `(song_id: string) -> ArkVisibleSong?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Look up a single indexed song by song_id |
| `ark.catalog.get_chart_path` | `(song_id: string, rating_class?: integer) -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return the canonical VFS chart .aff path for a song and difficulty (default 2) |
| `ark.catalog.get_jacket_path` | `(song_id: string, rating_class?: integer) -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return the canonical VFS jacket image path for a song and optional difficulty |
| `ark.catalog.get_audio_path` | `(song_id: string, rating_class?: integer) -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return the canonical VFS audio path for a song and optional difficulty |
| `ark.catalog.read_record_json` | `(kind: ArkCatalogRecordKind, id: string) -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Read a complete normalized song or pack JSON object, including extension fields. Live registrations take precedence over the indexed catalog. |
| `ark.catalog.read_aff` | `(song_id: string, rating_class?: integer) -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Read the raw .aff chart text for a song and difficulty (default 2) |
| `ark.catalog.resolve_bg_path` | `(song_id: string, difficulty?: integer\|ArkCatalogBgResolveOptions, opts?: ArkCatalogBgResolveOptions) -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Resolve final canonical background VFS path honoring difficulty bg, bg_daynight, bg_inverse, and song bg |
| `ark.catalog.define_custom_category` | `(category_id: string, spec: ArkCatalogCustomCategorySpec) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Define or update a custom category metadata record for custom packs |
| `ark.catalog.remove_custom_category` | `(category_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Remove a custom category owned by this mod |
| `ark.catalog.list_custom_categories` | `() -> ArkCatalogCustomCategory[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | List all defined custom categories sorted by order and id |
| `ark.catalog.set_custom_score_policy` | `(policy: ArkScorePolicy) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Set the score storage isolation policy for custom songs |
| `ark.catalog.get_custom_score_policy` | `() -> ArkScorePolicy` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return the active score storage isolation policy for custom songs |
| `ark.catalog.get_score_isolation_status` | `() -> ArkScoreIsolation` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Inspect native ScoreManager isolated-score hook status, active policy, and st3 custom-row diagnostics |
| `ark.catalog.purge_custom_scores` | `(song_ids: string\|string[]) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Purge isolated or stray custom song scores for one or more custom song IDs |
| `ark.catalog.hot_register_pack` | `(spec: ArkLivePackSpec) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.hot_register_pack` | Hot-register a custom pack into the live catalog |
| `ark.catalog.hot_unregister_pack` | `(pack_id: string, opts?: boolean\|ArkLivePackUnregisterOptions) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.hot_unregister_pack` | Hot-unregister a mod-owned custom pack (optionally cascading its custom songs) |
| `ark.catalog.hot_update_pack` | `(pack_id: string, patch: ArkLivePackUpdateSpec) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.hot_update_pack` | Hot-update a mod-owned custom pack's JSON metadata, cover, custom category, or ordering |
| `ark.catalog.move_custom_song` | `(song_id: string, target_pack_id: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.move_custom_song` | Move a mod-owned custom song between custom packs (refuses official songs and packs) |
| `ark.catalog.set_pack_cover` | `(pack_id: string, host_image_path: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.set_pack_cover` | Attach or replace a custom pack's cover image via scoped VFS routing |
| `ark.catalog.set_pack_hidden` | `(pack_id: string, hidden: boolean) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Hide or restore a pack in the live native pack list without mutating packs_by_id or official unlocks; automatically restored when the calling mod unloads |
| `ark.catalog.is_pack_hidden` | `(pack_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return true if the given pack_id is currently hidden from the live native pack list by any active mod |
| `ark.catalog.list_hidden_packs` | `() -> string[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return sorted pack IDs currently hidden from the live native pack list |
| `ark.catalog.hot_register_song` | `(spec: ArkLiveSongSpec) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.hot_register_song` | Hot-register a custom song into the live catalog (idempotent on identical provider, song_id, revision, and content) |
| `ark.catalog.hot_update_song` | `(song_id: string, patch: ArkLiveSongUpdateSpec) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Atomically update a hot-registered custom song's JSON metadata, pack assignment, or mounted assets in place, preserving prior state on failure. |
| `ark.catalog.get_revision` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.get_catalog_revision` | Return the current monotonic catalog revision for optimistic concurrency checks. |
| `ark.catalog.invalidate` | `(opts?: ArkCatalogInvalidateOptions) -> ArkCatalogInvalidateResult` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Invalidate catalog metadata, cover texture caches, mounted assets, and song-select pointer/list caches by dependency scope. |
| `ark.catalog.validate_changes` | `(request: ArkCatalogTransactionRequest) -> ArkCatalogTransactionResult` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Dry-run validate a batch of catalog insert/update/patch/remove operations, reporting duplicate IDs, difficulty errors, pack_parent cycles, dangling refs, media checks, and JSON pointer paths without mutating state. |
| `ark.catalog.apply_changes` | `(request: ArkCatalogTransactionRequest) -> ArkCatalogTransactionResult` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Atomically validate and commit multi-record custom song/pack changes with optimistic revision conflict detection, automatic rollback on failure, and undo journal recording. |
| `ark.catalog.undo_changes` | `(opts?: integer\|ArkCatalogUndoOptions) -> ArkCatalogTransactionResult` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Undo the caller's most recent committed catalog transaction (or a specific committed revision), publishing a new monotonic revision and restoring prior records and VFS mounts atomically. |
| `ark.catalog.hot_register_songs` | `(specs: ArkLiveSongSpec[]) -> ArkCatalogBatchRegisterResult?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Hot-register a batch of custom songs into the live catalog |
| `ark.catalog.hot_unregister_song` | `(song_id: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.hot_unregister_song` | Hot-unregister a single custom song from the live catalog |
| `ark.catalog.hot_unregister_songs` | `(song_ids: string[]) -> ArkCatalogBatchUnregisterResult?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Hot-unregister a batch of custom songs from the live catalog |
| `ark.catalog.refresh_song_list` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.refresh_song_list` | Trigger an immediate SongListLayer refresh if SongSelectScene is active |
| `ark.catalog.check_official_collisions` | `(candidate_ids?: string\|string[]) -> ArkCatalogCollisionReport` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | Check candidate (or all custom) song IDs against official catalog and evict collisions |
| `ark.catalog.on_custom_favorite` | `(cb: ArkCatalogFavoriteCallback, priority?: integer) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | Subscribe to favorite button clicks on custom songs |
| `ark.catalog.unregister_custom_favorite` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | Unregister a custom favorite click listener |
| `ark.catalog.on_custom_cell_update` | `(cb: ArkCatalogCellUpdateCallback, priority?: integer) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.on_custom_cell_update` | Subscribe to SongSelectionCell updates for custom songs |
| `ark.catalog.unregister_custom_cell_update` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | Unregister a custom cell update listener |
| `ark.catalog.on_collision_notice` | `(cb: ArkCatalogCollisionCallback) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.on_collision_notice` | Subscribe to official song ID collision eviction notices |
| `ark.catalog.unregister_collision_notice` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.unregister_collision_notice` | Unregister a collision notice listener |
| `ark.catalog.live_status` | `() -> ArkLiveCatalog` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.set_pack_order` | `(pack_ids: string[]) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Reorder the live native Arcaea pack list to match a custom pack ID sequence |
| `ark.catalog.get_pack_order` | `() -> string[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return the currently active custom pack ID order override |
| `ark.catalog.get_difficulty_unlocks` | `(song_id: string) -> ArkCatalogDifficultyUnlocks` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Query live native per-difficulty unlock state (0..4) for a song via SongDifficulty::isUnlocked |
| `ark.catalog.resolve_song` | `(ref: string\|ArkSongRef, difficulty?: integer) -> ArkResolvedSong?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.resolve_song_ref` | F08 unified read-only song resolution returning logical identity, catalog/asset revisions, decoupled native visibility, and canonical asset paths |
| `ark.catalog.publish_batch` | `(specs: ArkLiveSongSpec[], opts?: ArkCatalogPublishOptions) -> ArkCatalogPublishReceipt` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.publish_songs_batch_v2` | Run the 6-stage catalog publish pipeline (parse, preflight, stage, atomic commit, decoupled native apply, deferred reclaim) with structured per-item receipts |
| `ark.catalog.publish_status` | `(receipt_id: integer) -> ArkCatalogPublishReceipt?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.get_publish_receipt` | Query the latest native-apply and visibility status for a previous publish receipt |
| `ark.catalog.on_revision_changed` | `(cb: ArkCatalogRevisionCallback) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.subscribe_catalog_changed` | Subscribe to monotonic catalog revision change notifications (delivered out of lock and auto-cleaned on mod unload) |
| `ark.catalog.off_revision_changed` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.unsubscribe_catalog_changed` | Unsubscribe from catalog revision change notifications |
| `ark.catalog.pin_song` | `(song_id: string, difficulty?: integer) -> integer?, ArkResolvedSong?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.pin_song_snapshot` | Acquire an immutable pinned song snapshot lease protecting its revision assets from mid-run deletion or VFS teardown |
| `ark.catalog.release_song_pin` | `(pin_handle: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.release_song_snapshot` | Release a previously acquired pinned song snapshot lease and trigger deferred reclamation when unpinned |
| `ark.catalog.reclaim_retired` | `() -> ArkCatalogReclaimReport` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.reclaim_retired_resources` | Reclaim unpinned retired song snapshots, deferred asset directories, and retired native index buffers |
| `ark.catalog.delete_song` | `(song_id: string, opts?: ArkCatalogDeleteOptions) -> boolean, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | Explicitly delete a mod-owned custom song (distinguished from mod-unload deactivation), deferring asset directory removal while active runs hold pins |

---

## `ark.charts`

Custom chart registration and offline isolation *（引入版本：`0.1`，所属契约域：`chart_pipeline`，共 1 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.charts.register` | `(song_id: string, song_json: string, pack_id?: string, pack_json?: string, chart_dir?: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | Register a static custom chart entry with offline score isolation |

---

## `ark.aff`

AFF chart parsing, mutation, and serialization *（引入版本：`0.1`，所属契约域：`chart_pipeline`，共 2 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.aff.parse` | `(text: string) -> ArkAffDocument` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Parse AFF with warnings, source_line and inclusive one-based byte ranges source_start..source_end for headers, group declarations and events, raw arc arctype and editable headers. Keep source_headers and source_arctype intact for round trips. |
| `ark.aff.serialize` | `(doc: ArkAffDocument) -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Serialize normalized AFF. Edited arctype takes precedence over is_skyline. Editing headers updates the last occurrence, removing a key removes all its occurrences. |

---

## `ark.parser`

Universal parser takeover (observe/transform/extend/replace), Unified IR, extension fields, validators & diagnostics *（引入版本：`1.3`，所属契约域：`chart_pipeline`，共 24 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.parser.list` | `(target?: string) -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | List supported parser targets, active handlers, decoders, grammars, fields, and registered types. |
| `ark.parser.describe` | `(target: string) -> table?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return the 7-layer capability matrix, supported input formats, replaceability, and honest limitations for a target. |
| `ark.parser.register` | `(target_or_spec: string\|table, mode_or_cb?: string\|function, cb?: function, opts?: table\|integer) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a parser handler in observe, transform, extend, or replace mode. |
| `ark.parser.replace` | `(target_or_spec: string\|table, cb?: function, opts?: table\|integer) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Explicitly register a replace-mode parser for a target; refuses unsupported targets instead of silently downgrading. |
| `ark.parser.call_original` | `(pass_id_or_ctx: integer\|table, override_input?: string) -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Explicitly invoke the built-in/native parser inside an active pass (recursion-guarded). |
| `ark.parser.call_next` | `(pass_id_or_ctx: integer\|table, override_input?: string) -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Delegate to the next lower-priority handler in the active chain (duplicate-call guarded; never falls back to native silently in replace mode). |
| `ark.parser.restore` | `(handle_or_target: integer\|string) -> boolean, integer?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Restore one parser handler by handle or all caller-owned handlers for a target. |
| `ark.parser.unregister` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Unregister any caller-owned parser hook, decoder, grammar, validator, or consumer by handle. |
| `ark.parser.parse` | `(target: string, input: string, opts?: table) -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Run the full parser pipeline (decoders, before_parse, mode dispatch, field migration, after_parse, validators, observe) returning Unified IR and diagnostics. |
| `ark.parser.validate` | `(target: string, ir: table\|string, opts?: table) -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Run registered validators against a Unified IR table or JSON string. |
| `ark.parser.register_decoder` | `(format_or_spec: string\|table, cb?: function, opts?: table\|string) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a pre-lex format decoder that converts alternative source formats into normalized text or Unified IR. |
| `ark.parser.on_tokenize` | `(target: string, cb: function, priority?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a tokenization hook executed during extend-mode parsing. |
| `ark.parser.on_statement` | `(target: string, cb: function, priority?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a statement-level hook for custom AFF statements in extend mode. |
| `ark.parser.on_unknown` | `(target: string, cb: function, priority?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register an explicit disposition hook (keep/transform/reject/delegate) for unknown fields or statements. |
| `ark.parser.on_error` | `(target: string, cb: function, priority?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Subscribe to structured parser diagnostics (stage, line, path, message) without silent swallowing. |
| `ark.parser.register_grammar` | `(spec: table) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register custom syntax keywords with explicit conflict policy (reject, override, or priority). |
| `ark.parser.on_before_parse` | `(target: string, cb: function, priority?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a pre-parse source transform hook with safe fallback on callback error. |
| `ark.parser.on_after_parse` | `(target: string, cb: function, priority?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a post-parse Unified IR transform hook with automatic re-validation and rollback on invalid mutations. |
| `ark.parser.register_field` | `(target_or_spec: string\|table, key?: string, spec?: table) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register an extension field schema with default value, constraints, rename_from migration, and optional migrate callback. |
| `ark.parser.register_type` | `(target_or_spec: string\|table, name?: string, spec?: table) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a semantic extension type declaring required host capabilities and consumer stage. |
| `ark.parser.register_validator` | `(target: string, cb: function, priority?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a composable IR validator returning structured diagnostics. |
| `ark.parser.on_object_created` | `(target: string, cb: function, priority?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Subscribe to managed object publish/creation events with generation-tracked handles. |
| `ark.parser.on_field_apply` | `(target_or_spec: string\|table, key?: string, stage?: string, cb?: function, priority?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Attach a real runtime consumer callback (song_select_display, before_launch, song_cell_update, chart_build) for an extension field. |
| `ark.parser.get_diagnostics` | `() -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return parser diagnostics: native_parse_calls, replace_bypass_calls, 7-layer targets, conflicts, unconsumed_fields, unmet_types, and recent failures. |

---

## `ark.object`

Controlled managed/native object handle lifecycle (create, get/set field, construct, validate, atomic publish, release, inspect) *（引入版本：`1.3`，所属契约域：`chart_pipeline`，共 8 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.object.create` | `(kind: string, opts?: table) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Create a managed draft object handle (song, pack, aff, or unlock_rule) from fields or Unified IR without raw pointers. |
| `ark.object.get_field` | `(handle: integer, path: string\|string[]) -> any?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Read a field or nested path from a valid managed object handle, honoring registered field defaults. |
| `ark.object.set_field` | `(handle: integer, path: string\|string[], value: any) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Write a validated field value on a caller-owned draft/constructed object handle (published handles are read-only). |
| `ark.object.construct` | `(handle: integer) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Build and normalize Unified IR and explicit refs directly from the object's fields without re-parsing native text. |
| `ark.object.validate` | `(handle: integer) -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Validate a managed object handle against schema rules, registered validators, and target backend checks. |
| `ark.object.publish` | `(handle: integer, opts?: table) -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Atomically publish a constructed object into runtime services with rollback on failure and invalidation of prior handles. |
| `ark.object.release` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Release an unpublished draft/constructed object handle owned by the caller. |
| `ark.object.inspect` | `(handle: integer) -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Inspect handle validity, lifecycle state (draft/constructed/published/invalidated/released), generation, revision, fields, and IR. |

---

## `ark.chart_pipeline`

4-stage native chart compilation pipeline hooks *（引入版本：`0.5`，所属契约域：`chart_pipeline`，共 13 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.chart_pipeline.is_ready` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkChartPipelineAPI.is_ready` | - |
| `ark.chart_pipeline.status` | `() -> table` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | Inspect installed stages, aff_parse_hooked, ast_parse_hooked, arc_mesh_hooked, arc_material_hooked and scene_control/camera_control/authored_arctap gate availability independently of requested rules. |
| `ark.chart_pipeline.set_extended_ast_mode` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkChartPipelineAPI.set_extended_ast_mode` | - |
| `ark.chart_pipeline.set_authored_arctap_spans` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.chart_pipeline.set_extended_chart_rules` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.chart_pipeline.get_extended_chart_rules` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.chart_pipeline.register_directive` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkChartPipelineAPI.register_directive` | - |
| `ark.chart_pipeline.on_timinggroup_attrs` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.chart_pipeline.on_chart_build` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.chart_pipeline.on_aff_preprocess` | `(fn: function, priority?: integer) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkChartPipelineAPI.register_aff_preprocessor` | Register fn(text, context) returning replacement text or nil. Context has origin and pass_id. song_id, difficulty, scene_generation, revision and parse_mode are present only when known. |
| `ark.chart_pipeline.sky_ranges` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkChartPipelineAPI.register_sky_ranges` | - |
| `ark.chart_pipeline.parse_timinggroup_attrs` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.chart_pipeline.unregister` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |

---

## `ark.notes`

Composable custom AFF keywords, note types, and render transforms *（引入版本：`0.4`，所属契约域：`gameplay`，共 5 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.notes.register_aff_keyword` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.notes.register_type` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.notes.add_render_transform` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkGameplayAPI.add_note_render_transform` | - |
| `ark.notes.remove_render_transform` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkGameplayAPI.remove_note_render_transform` | - |
| `ark.notes.is_live` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |

---

## `ark.song_select`

SongSelect view model, sorting, filtering, and presentation takeover *（引入版本：`0.1`，所属契约域：`lua_services`，共 24 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.song_select.is_active` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.get_selection` | `() -> ArkSongSelection` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.get_selection` | - |
| `ark.song_select.select_pack` | `(pack_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.select_pack` | Requests a logical pack. A true return alone does not prove presentation. |
| `ark.song_select.get_selected_pack` | `() -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | Empty if unavailable. |
| `ark.song_select.select_song` | `(song_id: string, difficulty?: integer, play_preview?: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.select_song` | Logical ID, difficulty defaults to 2 and clamps to 0..4. Preview defaults to true. No launch. |
| `ark.song_select.set_difficulty` | `(difficulty: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.set_difficulty` | Signed 32-bit rating class clamped to 0..4. |
| `ark.song_select.set_partner` | `(partner_id: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.get_partner` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | Zero if unavailable. |
| `ark.song_select.get_layer` | `(layer: string) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | Borrowed from the current scene. Zero if unavailable. |
| `ark.song_select.set_native_ui_visible` | `(visible: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.is_native_ui_visible` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | Defaults to true without a service. |
| `ark.song_select.set_pack_list_visible` | `(visible: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.is_pack_list_visible` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | Defaults to true without a service. |
| `ark.song_select.set_filter` | `(filter?: ArkSongFilterOptions) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.set_filter` | Replaces the model filter. Failed service lookup returns false. |
| `ark.song_select.get_filter` | `() -> ArkSongFilter` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.get_filter` | - |
| `ark.song_select.clear_filter` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.clear_filter` | Idempotent. True even without a service. |
| `ark.song_select.set_sort` | `(key: ArkSongSortKey, ascending?: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.set_sort` | Ascending by default. Unrecognized strings select default order. |
| `ark.song_select.get_sort` | `() -> ArkSongSort` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.get_sort` | Default ascending sort without a service. |
| `ark.song_select.get_visible_packs` | `() -> ArkVisiblePack[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.get_visible_packs` | Fresh array. Empty on unavailable service. No cursor. |
| `ark.song_select.get_visible_songs` | `(pack_id?: string, difficulty_for_score?: integer) -> ArkVisibleSong[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.get_visible_songs` | Fresh array. Empty pack uses the model filter, score difficulty defaults to -1. |
| `ark.song_select.set_display_override` | `(song_id: string, display: ArkDisplayOverride) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.clear_display_override` | `(song_id?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | Empty ID clears caller overrides. True even without a service. |
| `ark.song_select.on_selection_changed` | `(callback: ArkSelectionCallback) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.subscribe_selection_changed` | Subscription token, zero without a service. Removed with the instance. |
| `ark.song_select.off_selection_changed` | `(token: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkSongSelectAPI.unsubscribe_selection_changed` | - |

---

## `ark.unlocks`

Custom song unlock rules (never bypasses official DRM) *（引入版本：`0.1`，所属契约域：`chart_pipeline`，共 6 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.unlocks.register_rule` | `(rule: table) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a custom content rule. Optional rating_class gates one difficulty, target_rating_class filters progress. Both default to -1 (any). |
| `ark.unlocks.evaluate` | `(song_id: string, difficulty?: integer) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Evaluate song-wide rules and rules for the specified difficulty. Omitting difficulty checks only song-wide rules. |
| `ark.unlocks.remove_rule` | `(id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Unregister one rule owned by this mod. Retain its saved unlock flag for later registration. |
| `ark.unlocks.set_unlocked` | `(id: string, unlocked: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Update a registered custom rule owned by the caller. |
| `ark.unlocks.record_progress` | `(song_id: string, score: integer, cleared: boolean, difficulty?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Apply progress to the caller's rules. A difficulty-specific condition requires a matching difficulty. |
| `ark.unlocks.list_rules` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

