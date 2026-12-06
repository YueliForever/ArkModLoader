# Lua SDK：剧情、世界、搭档、段位与回放

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，接口细节仍可能调整）。本页包含 **5 个命名空间 / 144 个 Lua 函数**。

由 5 个独立第一方 C-ABI 扩展通过 `ark:lua_bridge` 暴露的高级内容域：自定义剧情路线与 VN 命令钩子（`ark.story`）、离线自定义 World 章节与地图（`ark.world`）、自定义搭档与多态技能（`ark.partners`）、自定义段位与可组合修饰符（`ark.modes`）、自动回放录制与 Ghost 竞速（`ark.replay`）。

## 本页命名空间速览

| 命名空间 | 函数数 | 引入版本 | 功能简介 |
| :--- | :---: | :---: | :--- |
| [`ark.story`](#arkstory) | 44 | `0.3` | Custom story routes, VN playback, and native VN asset hooks |
| [`ark.world`](#arkworld) | 18 | `0.3` | Offline custom World Mode chapters, maps, step formulas, and rewards |
| [`ark.partners`](#arkpartners) | 19 | `0.6` | Custom partners, stat overrides, and polymorphic CharacterAbility hooks |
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
| `ark.world.register_chapter` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.register_map` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.list_chapters` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.list_maps` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.get_map` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.select_chapter` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.select_map` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.select_step` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.get_progress` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.reset_progress` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.compute_step` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.start_attempt` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.cancel_pending_attempt` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.render_map_overlay` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.clear_map_overlay` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.play_step_animation` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.set_native_map_hidden` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.world.get_presentation_state` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

---

## `ark.partners`

Custom partners, stat overrides, and polymorphic CharacterAbility hooks *（引入版本：`0.6`，所属契约域：`partners`，共 19 个函数）*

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

---

## `ark.modes`

Custom courses and composable gameplay modifiers *（引入版本：`0.6`，所属契约域：`modes`，共 33 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.modes.is_ready` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | `ArkModesAPI.is_ready` | - |
| `ark.modes.register_course` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.unregister_course` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.list_courses` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.get_course` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.select_course` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.get_selected_course` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.get_course_progress` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.reset_course_progress` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.start_course` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | `ArkModesAPI.start_course` | - |
| `ark.modes.advance_stage` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.abort_course` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | `ArkModesAPI.abort_course` | - |
| `ark.modes.get_active_course` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.get_last_course` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.render_course_overlay` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.clear_course_overlay` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.set_native_course_ui_hidden` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.get_course_presentation` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.register_modifier` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.unregister_modifier` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.list_modifiers` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.get_modifier` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.get_active_modifiers` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.set_modifier_enabled` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | `ArkModesAPI.set_modifier_enabled` | - |
| `ark.modes.is_modifier_enabled` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | `ArkModesAPI.is_modifier_enabled` | - |
| `ark.modes.has_gameplay_modifiers` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.list_conflicts` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.set_modifier_config` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | `ArkModesAPI.set_modifier_config` | - |
| `ark.modes.get_modifier_config` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | `ArkModesAPI.get_modifier_config` | - |
| `ark.modes.on_modifiers_changed` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.off_modifiers_changed` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.on_course_event` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |
| `ark.modes.off_course_event` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `custom_chart` | `main_gl` | - | - |

---

## `ark.replay`

Replay recording, playback, rewind, and ghost pace comparison *（引入版本：`0.6`，所属契约域：`replay`，共 30 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.replay.is_ready` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.is_ready` | - |
| `ark.replay.set_auto_record` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.set_auto_record` | - |
| `ark.replay.is_auto_record` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.is_auto_record_enabled` | - |
| `ark.replay.is_recording` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.is_recording` | - |
| `ark.replay.start_recording` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.start_recording` | - |
| `ark.replay.stop_recording` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.stop_and_save_recording` | - |
| `ark.replay.list` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.get` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.delete` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.get_pb` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.get_pb_replay_id` | - |
| `ark.replay.start_playback` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.start_playback` | - |
| `ark.replay.stop_playback` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.stop_playback` | - |
| `ark.replay.seek_playback` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.seek_playback` | - |
| `ark.replay.set_free_camera` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.set_free_camera` | - |
| `ark.replay.set_free_camera_pose` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.get_playback_state` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.get_playback_snapshot` | - |
| `ark.replay.get_judgement_counts` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.set_judgement_hud_enabled` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.is_judgement_hud_enabled` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.set_auto_pb_ghost` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.set_auto_pb_ghost` | - |
| `ark.replay.is_auto_pb_ghost` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.set_ghost_hud_enabled` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.set_ghost_hud_enabled` | - |
| `ark.replay.is_ghost_hud_enabled` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.load_ghost` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.load_ghost` | - |
| `ark.replay.clear_ghost` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.clear_ghost` | - |
| `ark.replay.get_ghost_pace` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkReplayAPI.get_ghost_pace` | - |
| `ark.replay.on_ghost_update` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.off_ghost_update` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.on_replay_recorded` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.replay.off_replay_recorded` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

