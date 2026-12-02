# Lua SDK：曲库、谱面与自定义音符

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，接口细节仍可能调整）。本页包含 **7 个命名空间 / 83 个 Lua 函数**。

涵盖曲库/曲包查询与热注册（`ark.catalog`）、自制曲注册（`ark.charts`）、AFF 谱面 AST 解析与序列化（`ark.aff`）、4 阶段谱面编译钩子（`ark.chart_pipeline`）、自定义音符管线（`ark.notes`）、选曲视图控制（`ark.song_select`）及自制曲解锁规则（`ark.unlocks`）。

## 本页命名空间速览

| 命名空间 | 函数数 | 引入版本 | 功能简介 |
| :--- | :---: | :---: | :--- |
| [`ark.catalog`](#arkcatalog) | 34 | `0.1` | Song/pack catalog lookup and hot registration |
| [`ark.charts`](#arkcharts) | 1 | `0.1` | Custom chart registration and offline isolation |
| [`ark.aff`](#arkaff) | 2 | `0.1` | AFF chart parsing, mutation, and serialization |
| [`ark.chart_pipeline`](#arkchart_pipeline) | 13 | `0.5` | 4-stage native chart compilation pipeline hooks |
| [`ark.notes`](#arknotes) | 5 | `0.4` | Composable custom AFF keywords, note types, and render transforms |
| [`ark.song_select`](#arksong_select) | 23 | `0.1` | SongSelect view model, sorting, filtering, and presentation takeover |
| [`ark.unlocks`](#arkunlocks) | 5 | `0.1` | Custom song unlock rules (never bypasses official DRM) |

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

Song/pack catalog lookup and hot registration *（引入版本：`0.1`，所属契约域：`live_catalog`，共 34 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.catalog.reload` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkRuntimeServicesAPI.catalog_reload` | - |
| `ark.catalog.list_packs` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.get_pack` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.list_songs` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.get_song` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.get_chart_path` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.get_jacket_path` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.get_audio_path` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.read_aff` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.resolve_bg_path` | `(song_id: string, difficulty?: integer, opts?: table) -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Resolve final canonical background VFS path honoring difficulty bg, bg_daynight, bg_inverse, and song bg |
| `ark.catalog.define_custom_category` | `(category_id: string, spec: table) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Define or update a custom category metadata record for custom packs |
| `ark.catalog.remove_custom_category` | `(category_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Remove a custom category owned by this mod |
| `ark.catalog.list_custom_categories` | `() -> table[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | List all defined custom categories sorted by order and id |
| `ark.catalog.set_custom_score_policy` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.get_custom_score_policy` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.purge_custom_scores` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.hot_register_pack` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.hot_register_pack` | - |
| `ark.catalog.hot_unregister_pack` | `(pack_id: string, opts?: table) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.hot_unregister_pack` | Hot-unregister a mod-owned custom pack (optionally cascading its custom songs) |
| `ark.catalog.hot_update_pack` | `(pack_id: string, patch: table) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.hot_update_pack` | Hot-update a mod-owned custom pack's JSON metadata, cover, custom category, or ordering |
| `ark.catalog.move_custom_song` | `(song_id: string, target_pack_id: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.move_custom_song` | Move a mod-owned custom song between custom packs (refuses official songs and packs) |
| `ark.catalog.set_pack_cover` | `(pack_id: string, host_image_path: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.set_pack_cover` | Attach or replace a custom pack's cover image via scoped VFS routing |
| `ark.catalog.hot_register_song` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.hot_register_song` | - |
| `ark.catalog.hot_register_songs` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.hot_unregister_song` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.hot_unregister_song` | - |
| `ark.catalog.hot_unregister_songs` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.refresh_song_list` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.refresh_song_list` | - |
| `ark.catalog.check_official_collisions` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.on_custom_favorite` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.unregister_custom_favorite` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.on_custom_cell_update` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.on_custom_cell_update` | - |
| `ark.catalog.unregister_custom_cell_update` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.catalog.on_collision_notice` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.on_collision_notice` | - |
| `ark.catalog.unregister_collision_notice` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkLiveCatalogAPI.unregister_collision_notice` | - |
| `ark.catalog.live_status` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

---

## `ark.charts`

Custom chart registration and offline isolation *（引入版本：`0.1`，所属契约域：`chart_pipeline`，共 1 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.charts.register` | `(spec: table) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | 在离线沙箱下注册自制曲并自动受保护不上传官方服 |

---

## `ark.aff`

AFF chart parsing, mutation, and serialization *（引入版本：`0.1`，所属契约域：`chart_pipeline`，共 2 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.aff.parse` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.aff.serialize` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

---

## `ark.chart_pipeline`

4-stage native chart compilation pipeline hooks *（引入版本：`0.5`，所属契约域：`chart_pipeline`，共 13 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.chart_pipeline.is_ready` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkChartPipelineAPI.is_ready` | - |
| `ark.chart_pipeline.status` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.chart_pipeline.set_extended_ast_mode` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkChartPipelineAPI.set_extended_ast_mode` | - |
| `ark.chart_pipeline.set_authored_arctap_spans` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.chart_pipeline.set_extended_chart_rules` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.chart_pipeline.get_extended_chart_rules` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.chart_pipeline.register_directive` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkChartPipelineAPI.register_directive` | - |
| `ark.chart_pipeline.on_timinggroup_attrs` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.chart_pipeline.on_chart_build` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | - |
| `ark.chart_pipeline.on_aff_preprocess` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkChartPipelineAPI.register_aff_preprocessor` | - |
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

SongSelect view model, sorting, filtering, and presentation takeover *（引入版本：`0.1`，所属契约域：`lua_services`，共 23 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.song_select.is_active` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.get_selection` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.select_pack` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.get_selected_pack` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.select_song` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.set_difficulty` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.set_partner` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.get_partner` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.get_layer` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.set_native_ui_visible` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.is_native_ui_visible` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.set_pack_list_visible` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.is_pack_list_visible` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.set_filter` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.get_filter` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.clear_filter` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.set_sort` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.get_sort` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.get_visible_packs` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.get_visible_songs` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.set_display_override` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.clear_display_override` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.song_select.on_selection_changed` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |

---

## `ark.unlocks`

Custom song unlock rules (never bypasses official DRM) *（引入版本：`0.1`，所属契约域：`chart_pipeline`，共 5 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.unlocks.register_rule` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.unlocks.evaluate` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.unlocks.set_unlocked` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.unlocks.record_progress` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.unlocks.list_rules` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

