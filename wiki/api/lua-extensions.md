# Lua SDK：场控、剧情、世界、搭档、段位与回放

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，接口细节仍可能调整）。本页包含 **6 个命名空间 / 178 个 Lua 函数**。

由 6 个独立第一方 C-ABI 扩展通过 `ark:lua_bridge` 提供场控导入（`ark.scenecontrol`）、自定义剧情路线与 VN 命令钩子（`ark.story`）、离线自定义 World 章节与地图（`ark.world`）、自定义搭档与多态技能（`ark.partners`）、自定义段位与可组合修饰符（`ark.modes`）、自动回放录制与 Ghost 竞速（`ark.replay`）。

## 本页命名空间速览

| 命名空间 | 函数数 | 引入版本 | 功能简介 |
| :--- | :---: | :---: | :--- |
| [`ark.scenecontrol`](#arkscenecontrol) | 11 | `1.3` | ArcCreate .arcpkg import, AFF dialect lowering, ScGraph IR evaluation & load-time Lua compiler |
| [`ark.story`](#arkstory) | 44 | `0.3` | Custom story routes, VN playback, and native VN asset hooks |
| [`ark.world`](#arkworld) | 18 | `0.3` | Offline custom World Mode chapters, maps, step formulas, and rewards |
| [`ark.partners`](#arkpartners) | 42 | `0.6` | Custom partners, stat overrides, and polymorphic CharacterAbility hooks |
| [`ark.modes`](#arkmodes) | 33 | `0.6` | Custom courses and composable gameplay modifiers |
| [`ark.replay`](#arkreplay) | 30 | `0.6` | Replay recording, playback, rewind, and ghost pace comparison |

## 常用代码示例

```lua
-- 注册离线自定义段位（需 ark.modes 扩展处于激活状态）
if ark.modes and ark.get_sandbox_mode() == "offline" then
    ark.modes.register_course({
        id = "demo:dan_1",
        title = "Custom Trial I",
        songs = { { song_id = "sayonarahatsukoi", difficulty = 2 } }
    })
end
```

---

## `ark.scenecontrol`

ArcCreate .arcpkg import, AFF dialect lowering, ScGraph IR evaluation & load-time Lua compiler *（引入版本：`1.3`，所属契约域：`scenecontrol`，共 11 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.scenecontrol.is_ready` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkScenecontrolAPI.is_ready` | Returns true when the standalone ark.scenecontrol extension is active. |
| `ark.scenecontrol.get_status` | `() -> ArkScenecontrolStatus` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkScenecontrolAPI.get_status` | Returns active ScGraph IR statistics, capability degradation counts, and source identifier. |
| `ark.scenecontrol.is_arcpkg` | `(archive_path: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkScenecontrolAPI.is_arcpkg_file` | Probes whether a ZIP archive contains a root index.yml identifying an ArcCreate .arcpkg package. |
| `ark.scenecontrol.import_arcpkg` | `(archive_path: string, output_root: string) -> ArkArcpkgImportSummary?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `file_import` | `any` | `ArkScenecontrolAPI.import_arcpkg` | Imports an ArcCreate .arcpkg package via the extension pipeline, preserving .source AFF, .sc.json, and Scenecontrol assets. |
| `ark.scenecontrol.import_arcpkg_manifest` | `(archive_path: string, output_root: string, options_json?: string) -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `file_import` | `any` | - | Imports an ArcCreate .arcpkg package (optionally filtered by level_identifiers JSON option) into output_root and returns a full JSON manifest with levels, difficulties, packs, warnings, and failures. |
| `ark.scenecontrol.lower_arccreate_aff` | `(aff_text: string, song_dir?: string) -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `any` | `ArkScenecontrolAPI.lower_arccreate_aff` | Lowers an ArcCreate dialect AFF chart (comma attributes, include/fragment, arcresolution, wide arctap) into native AFF. |
| `ark.scenecontrol.load_sc_json` | `(source_id: string, json_utf8: string, available_context?: integer) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `any` | `ArkScenecontrolAPI.load_sc_json` | Parses, validates, constant-folds, and activates a compiled ArcCreate .sc.json ScGraph. |
| `ark.scenecontrol.compile_lua_dir` | `(source_id: string, scenecontrol_dir: string, chart_stem?: string, aff_text?: string, available_context?: integer) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `any` | `ArkScenecontrolAPI.compile_lua_dir` | Compiles Scenecontrol/init.lua + &lt;chart_stem&gt;.lua + AFF scenecontrol events in a short-lived sandboxed Lua 5.4.7 VM into an immutable ScGraph. |
| `ark.scenecontrol.sample` | `(timing_ms: number, score?: number, combo?: number, bpm?: number, is_mirror_on?: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkScenecontrolAPI.sample_active` | Evaluates the active ScGraph at the specified timing and context using zero-allocation native C++20 evaluation. |
| `ark.scenecontrol.reset` | `(reset_random?: boolean) -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkScenecontrolAPI.reset_active` | Resets trigger state (and optionally deterministic random streams) on the active ScGraph. |
| `ark.scenecontrol.clear` | `() -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkScenecontrolAPI.clear_active` | Releases the active compiled ScGraph. |

---

## `ark.story`

Custom story routes, VN playback, and native VN asset hooks *（引入版本：`0.3`，所属契约域：`story_vn`，共 44 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.story.register_route` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.register_act` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.register_entry` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.register_command` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.parse_script` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.list_routes` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.list_acts` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.list_entries` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.get_entry` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.is_unlocked` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.is_completed` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.mark_completed` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.select_route` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.select_act` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.select_entry` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.start_entry` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.advance` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.choose` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.stop` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.get_playback_state` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.on_segment` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.on_native_vn_command` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.unregister_native_vn_command` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.register_dialogue_override` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | `ArkStoryVnAPI.register_dialogue_override` | - |
| `ark.story.set_var` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | `ArkStoryVnAPI.set_var` | - |
| `ark.story.get_var` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | `ArkStoryVnAPI.get_var` | - |
| `ark.story.eval_condition` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.set_post_game_return` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.clear_post_game_return` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | `ArkStoryVnAPI.clear_post_game_return` | - |
| `ark.story.native_vn_status` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.mount_vn_asset` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.mount_vn_audio` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.mount_vn_script` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.mount_vn_script_text` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.register_vn_script_override` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | `ArkStoryVnAPI.register_vn_script_override` | - |
| `ark.story.list_vn_assets` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.register_character_tab` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.list_character_tabs` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.select_character_tab` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.set_graph_layout` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.render_graph_overlay` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.clear_graph_overlay` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.set_hide_locked_progress_entries` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |
| `ark.story.get_hide_locked_progress_entries` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `story_script` | `main_gl` | - | - |

---

## `ark.world`

Offline custom World Mode chapters, maps, step formulas, and rewards *（引入版本：`0.3`，所属契约域：`story_vn`，共 18 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.world.register_chapter` | `(spec: ArkWorldChapterInput) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.register_map` | `(spec: ArkWorldMapInput) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.list_chapters` | `() -> ArkWorldChapter[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.list_maps` | `(chapter_id?: string) -> ArkWorldMap[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.get_map` | `(map_id: string) -> ArkWorldMap?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.select_chapter` | `(chapter_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.select_map` | `(map_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.select_step` | `(step_index: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.get_progress` | `(map_id: string) -> ArkWorldProgress?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.reset_progress` | `(map_id: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.compute_step` | `(ctx: ArkWorldStepFormulaInput) -> number?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.start_attempt` | `(map_id: string, song_id: string, difficulty: integer) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.cancel_pending_attempt` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.render_map_overlay` | `(opts?: ArkWorldMapOverlayOptions) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.clear_map_overlay` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.play_step_animation` | `(from_step: integer, to_step: integer, duration_sec?: number, reverse?: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.set_native_map_hidden` | `(hidden?: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.get_presentation_state` | `() -> ArkWorldPresentationState` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

---

## `ark.partners`

Custom partners, stat overrides, and polymorphic CharacterAbility hooks *（引入版本：`0.6`，所属契约域：`partners`，共 42 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.partners.register_override` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.register_override` | - |
| `ark.partners.unregister_override` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.unregister_override` | - |
| `ark.partners.register_custom` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.partners.unregister_custom` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.partners.list_custom` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.partners.get_custom` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.partners.select_custom` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.select_custom_partner` | - |
| `ark.partners.get_selected_custom` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.partners.register_skill` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.register_skill` | - |
| `ark.partners.unregister_skill` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.unregister_skill` | - |
| `ark.partners.list_skills` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.partners.set_active_skill` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.set_active_skill` | - |
| `ark.partners.get_active_skill` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.partners.trigger_cutin` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.trigger_cutin` | - |
| `ark.partners.status` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.get_status` | - |
| `ark.partners.get_world_step_multiplier` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.get_active_world_step_multiplier` | Return the active custom partner skill world step multiplier (strictly 1.0 in Standard mode or with no active skill). |
| `ark.partners.get_active_display` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Query compliant active partner display metadata (display_name, flavor_quote, skill_description, and offline-only custom 3D stats). |
| `ark.partners.apply_native_display` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Apply compliant partner display metadata to a native PartnerSelect or SongSelect UI root handle, snapshotting original labels for 100% restoration. |
| `ark.partners.restore_native_display` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Restore all native UI labels patched by the partner display bridge back to their original text. |
| `ark.partners.create_partner_json` | `(partner_json: string) -> string?, integer\|string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.create_partner_json` | Create and persist a new custom partner from a Schema v1 JSON string. Returns (partner_id, native_id) or (nil, err). |
| `ark.partners.update_partner_json` | `(partner_id: string, patch_json: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.update_partner_json` | Update a persisted custom partner using a Schema v1 JSON patch string. Returns (ok, err). |
| `ark.partners.delete_partner` | `(partner_id: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.delete_partner` | Delete a persisted custom partner and its local asset directory. Returns (ok, err). |
| `ark.partners.duplicate_partner` | `(source_partner_id: string, new_name?: string) -> string?, integer\|string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.duplicate_partner` | Duplicate an existing persisted partner and its assets. Returns (new_id, native_id) or (nil, err). |
| `ark.partners.get_partner_json` | `(partner_id: string) -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.get_partner_json` | Get a persisted custom partner record serialized as Schema v1 JSON. |
| `ark.partners.list_partners_json` | `() -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.list_partners_json` | List all persisted custom partner records serialized as a Schema v1 JSON array. |
| `ark.partners.set_partner_asset` | `(partner_id: string, asset_slot: string, src_file_path: string) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.set_partner_asset` | Import an image, Spine JSON/atlas/texture, or voice clip into a partner slot. Returns (rel_path) or (nil, err). |
| `ark.partners.set_partner_transform` | `(partner_id: string, scene_key?: string, spec: ArkPartnerTransform) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.set_partner_transform` | Persist position/scale/rotation transform for a partner globally ('default') or per scene key. |
| `ark.partners.get_partner_transform` | `(partner_id: string, scene_key?: string) -> ArkPartnerTransform` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.get_partner_transform` | Get effective transform table &#123;offset_x, offset_y, scale, rotation&#125; for a partner and scene key. |
| `ark.partners.set_global_toggles` | `(toggles: ArkPartnerGlobalToggles) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.set_global_toggles` | Update persisted global switches &#123;spine_enabled, interaction_enabled, voice_enabled, lip_sync_enabled, native_catalog_enabled&#125;. |
| `ark.partners.get_global_toggles` | `() -> ArkPartnerGlobalToggles` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.get_global_toggles` | Read persisted global switches for custom partner features. |
| `ark.partners.reload_native_catalog` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.reload_native_catalog` | Re-synthesize char/characters.json and remount partner VFS assets and Spine bindings. |
| `ark.partners.trigger_interaction` | `(partner_id?: string, zone_id?: string, scene_name?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.trigger_interaction` | Trigger a hit-zone interaction (Spine motion, voice pool, and bound skill on_interact). |
| `ark.partners.play_voice` | `(partner_id?: string, voice_group: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.play_partner_voice` | Play a clip from a partner's voice group via the exclusive voice channel. |
| `ark.partners.stop_voice` | `() -> nil` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.stop_partner_voice` | Stop and unload any active partner voice clip. |
| `ark.partners.begin_drag_calibration` | `(partner_id: string, scene_key?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.begin_drag_calibration` | Begin real-time scene drag-calibration mode for a partner. |
| `ark.partners.end_drag_calibration` | `(commit?: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.end_drag_calibration` | End drag-calibration mode, committing (true) or reverting (false). |
| `ark.partners.preview_partner_transform` | `(partner_id: string, scene_key?: string, spec: ArkPartnerTransform) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.preview_partner_transform` | Preview a non-persisted transform on the live mounted partner art. |
| `ark.partners.set_partner_skill_binding` | `(partner_id: string, mod_id?: string, skill_id: string, enabled?: boolean, config_json?: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.set_partner_skill_binding` | Bind/enable/disable a skill mod on a custom partner and optionally set its config JSON. |
| `ark.partners.get_skill_mod_status` | `(mod_id: string) -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.get_skill_mod_status_json` | Read-only query of an external skill mod's consent and activation status as JSON. |
| `ark.partners.request_manager_consent` | `(mod_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.request_manager_consent` | Ask ark.mod_manager to open the mod's detail/consent panel via ModBus (never grants permissions itself). |
| `ark.partners.export_partner_archive` | `(partner_id: string, dst_zip_path: string) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.export_partner_archive` | Export a partner to a data-only .arkpartner.zip archive. Returns (report_json) or (nil, err). |
| `ark.partners.import_partner_archive` | `(src_zip_path: string, conflict_policy?: string) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPartnerSkillAPI.import_partner_archive` | Securely import a .arkpartner.zip archive with conflict policy ('reject'\|'rename'\|'overwrite'). Returns (report_json) or (nil, err). |

---

## `ark.modes`

Custom courses and composable gameplay modifiers *（引入版本：`0.6`，所属契约域：`modes`，共 33 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.modes.is_ready` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | `ArkModesAPI.is_ready` | - |
| `ark.modes.register_course` | `(spec: ArkCourseInput) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.unregister_course` | `(course_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.list_courses` | `() -> ArkCourseSpec[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.get_course` | `(course_id: string) -> ArkCourseSpec?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.select_course` | `(course_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.get_selected_course` | `() -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.get_course_progress` | `(course_id: string) -> ArkCourseProgress?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.reset_course_progress` | `(course_id: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.start_course` | `(course_id: string, opts?: ArkCourseStartOptions) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | `ArkModesAPI.start_course` | - |
| `ark.modes.advance_stage` | `() -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.abort_course` | `(reason?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | `ArkModesAPI.abort_course` | - |
| `ark.modes.get_active_course` | `() -> ArkCourseRun?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.get_last_course` | `() -> ArkCourseRun?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.render_course_overlay` | `(opts?: ArkCourseOverlayOptions) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.clear_course_overlay` | `() -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.set_native_course_ui_hidden` | `(hidden?: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.get_course_presentation` | `() -> ArkCoursePresentationState` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.register_modifier` | `(spec: ArkModifierInput) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.unregister_modifier` | `(modifier_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.list_modifiers` | `(category?: string) -> ArkModifierState[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.get_modifier` | `(modifier_id: string) -> ArkModifierState?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.get_active_modifiers` | `() -> string[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.set_modifier_enabled` | `(modifier_id: string, enabled?: boolean, auto_resolve_conflicts?: boolean) -> boolean, ArkModifierToggleDetails\|string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | `ArkModesAPI.set_modifier_enabled` | - |
| `ark.modes.is_modifier_enabled` | `(modifier_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | `ArkModesAPI.is_modifier_enabled` | - |
| `ark.modes.has_gameplay_modifiers` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.list_conflicts` | `(modifier_id: string) -> string[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.set_modifier_config` | `(modifier_id: string, key: string, value: string\|number\|boolean) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | `ArkModesAPI.set_modifier_config` | - |
| `ark.modes.get_modifier_config` | `(modifier_id: string, key: string) -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | `ArkModesAPI.get_modifier_config` | - |
| `ark.modes.on_modifiers_changed` | `(callback: ArkModifiersChangedCallback) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.off_modifiers_changed` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.on_course_event` | `(callback: ArkCourseEventCallback) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.off_course_event` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |

---

## `ark.replay`

Replay recording, playback, rewind, and ghost pace comparison *（引入版本：`0.6`，所属契约域：`replay`，共 30 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.replay.is_ready` | `() -> boolean?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.is_ready` | Provider presence only. After unload a captured closure returns nil and an error. |
| `ark.replay.set_auto_record` | `(enabled?: boolean) -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.set_auto_record` | - |
| `ark.replay.is_auto_record` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.is_auto_record_enabled` | - |
| `ark.replay.is_recording` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.is_recording` | - |
| `ark.replay.start_recording` | `(song_id: string, difficulty?: integer, chart_revision?: integer) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.start_recording` | - |
| `ark.replay.stop_recording` | `(save?: boolean) -> ArkReplaySummary?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.stop_and_save_recording` | - |
| `ark.replay.list` | `(song_id?: string, difficulty?: integer) -> ArkReplaySummary[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.get` | `(replay_id: string) -> ArkReplayRecord?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.delete` | `(replay_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.get_pb` | `(song_id: string, difficulty?: integer) -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.get_pb_replay_id` | - |
| `ark.replay.start_playback` | `(replay_id: string, opts?: ArkReplayPlaybackOptions) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.start_playback` | - |
| `ark.replay.stop_playback` | `() -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.stop_playback` | No results while live. Resolve ark.replay again after unload. |
| `ark.replay.seek_playback` | `(target_ms: integer) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.seek_playback` | - |
| `ark.replay.set_free_camera` | `(enabled?: boolean) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.set_free_camera` | - |
| `ark.replay.set_free_camera_pose` | `(pose: ArkFreeCameraPose) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.get_playback_state` | `() -> ArkReplayPlaybackState` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.get_playback_snapshot` | - |
| `ark.replay.get_judgement_counts` | `() -> ArkReplayJudgementCounts` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.set_judgement_hud_enabled` | `(enabled?: boolean) -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.is_judgement_hud_enabled` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.set_auto_pb_ghost` | `(enabled?: boolean) -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.set_auto_pb_ghost` | - |
| `ark.replay.is_auto_pb_ghost` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.set_ghost_hud_enabled` | `(enabled?: boolean) -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.set_ghost_hud_enabled` | - |
| `ark.replay.is_ghost_hud_enabled` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.load_ghost` | `(replay_id: string, label?: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.load_ghost` | - |
| `ark.replay.clear_ghost` | `() -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.clear_ghost` | - |
| `ark.replay.get_ghost_pace` | `() -> ArkGhostPaceSnapshot` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.get_ghost_pace` | - |
| `ark.replay.on_ghost_update` | `(callback: ArkGhostUpdateCallback) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.off_ghost_update` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.on_replay_recorded` | `(callback: ArkReplayRecordedCallback) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.off_replay_recorded` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

