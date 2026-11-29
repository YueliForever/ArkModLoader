# 示例 Mod 说明

仓库 `examples/` 目录保留了 **5 个示例 Mod**，可用于测试加载器基础能力或作为编写 Lua Mod 的代码参考。

> 提示：这些示例 Mod 与加载器同样处于 `1.1.0-alpha` 内部测试状态，在不同设备分辨率或新版本游戏上可能仍存在 UI 适配或功能边界问题。

| 序号 | 目录名 | Mod ID | 类型 | 所需权限 | 沙箱模式 |
| :-: | :--- | :--- | :-: | :--- | :---: |
| 1 | `judgement_bar_mod` | `demo.judgement_bar` | `VIS` | `hud_overlay` | 标准模式 |
| 2 | `hitbox_visualizer_mod` | `demo.hitbox_visualizer` | `VIS` | `hud_overlay` | 标准模式 |
| 3 | `ark.arctap_sfx_patch` | `ark.arctap_sfx_patch` | `FIX` | `audio_control`, `vfs_overlay` | 标准模式 |
| 4 | `ark.practice` | `ark.practice` | `FUN` | `timeline_control`, `platform_ui`, `hud_overlay`, `audio_control` | 离线模式 |
| 5 | `ark.custom_importer` | `ark.custom_importer` | `FUN` | `custom_chart`, `platform_ui`, `file_import`, `vfs_overlay`, `hud_overlay` | 离线模式 |

---

## 1. 判定条 (`judgement_bar_mod`)

**功能简介**：在打歌界面绘制 osu! 风格判定误差条（MAX PURE `±25ms` / PURE `±50ms` / FAR `±100ms`），底部显示 Unstable Rate（UR）与平均偏移毫秒数，支持在空白校准界面拖拽调整位置并保存。

**主要参考点**：
- **矢量绘制**：使用 `ark.ui.create_draw_node()` 与 `ark.ui.draw_solid_rect()` 绘制底板、判定区间和最近击打刻度。
- **判定事件**：监听 `ark.events.on_note_judged(function(event, stats) ... end)` 获取 `event.delta_ms`、`event.judge_type` 与 `stats.unstable_rate`。
- **拖拽校准**：通过 `ark.game.spawn_sandbox({ blank = true, suppress_finish = true })` 与 `ark.ui.register_drag_rect()` 实现位置拖拽，写入 `ark.storage` 持久化。
- **配置入口**：同时演示了原生设置页注入（`ark.settings`）和 Mod 管理器配置页（`ark.mod_settings`）。

---

## 2. 判定框 (`hitbox_visualizer_mod`)

**功能简介**：打歌期间以 3D 透视投影实时绘制活跃 Tap、Hold、Arc 与 ArcTap 的逻辑判定盒，并可选绘制 4K / 6K 地面触控区。

**主要参考点**：
- **C++ 批量绘制接口**：挂载 `DrawNode` 到 `ark.game.get_ui_layer()`，每帧调用 `ark.game.draw_hitboxes(draw_node, 100, lookahead, 1.5, show_lanes)` 减少 Lua 端逐帧分配。
- **配置同步**：演示了 `ark.settings` 与 `ark.mod_settings` 之间带防重入标志的双向同步，支持开关判定盒、轨道区以及调整 0–200ms 预览窗口。
- **生命周期清理**：使用 `ark.ui.is_valid()` 检查句柄并在 `on_scene_exit` 清空引用。

---

## 3. 修复特殊天键音频 (`ark.arctap_sfx_patch`)

**功能简介**：原版 Arcaea 通过 FMOD 加载曲目内自定义天键音效时，部分路径固定指向 APK 内的 `file:///android_asset/songs/<song_id>/<sfx>.ogg`，导致热更新目录（`cb/active/`）、VFS 覆写或导入自制曲中的天键音效无法播放。本 Mod 通过音频路径解析回调修正该行为。

**主要参考点**：
- 调用 `ark.audio.add_sfx_resolver(fn, 50)` 注册音效路径解析器。
- 查找顺序：剥离 `file:///android_asset/` 或 `assets/` 前缀后，通过 `ark.vfs.resolve_host_path(vpath)` 依次检查 VFS 挂载与宿主 `FileUtils` 搜索路径；找到则返回宿主路径，否则返回 `nil` 回退原包资源。

---

## 4. 练习模式 (`ark.practice`)

**功能简介**：为离线打歌提供练习工具，支持设置 A–B 循环区间、3 秒进场预滚、0.25×–2.00× 倍速与流速保持（按倍速反比补偿谱面流速），以及暂停界面的交互调节面板。

**主要参考点**：
- **离线沙箱与 `NOT SAVED`**：时间轴和变速功能仅在离线沙箱下工作，启用后锁存 `NOT SAVED`。
- **时间轴 API**。示例使用 `ark.game.set_clock_rate()`、`ark.game.set_preserve_scroll_speed()`、`ark.game.set_note_hide_before_ms()`、`ark.game.restart_at()` 与 `ark.game.seek_to()`。
- **暂停界面面板**。示例通过 `ark.ui.push_modal()`、`ark.ui.register_drag_rect()` 和 `ark.ui.add_pause_button()` 管理交互，默认关闭音高补偿。
- **新增 SDK 接口**。其他离线练习器可按需调用 `ark.game.prepare_segment()`、`ark.game.set_no_fail()`、`ark.game.set_judgement_suppressed()` 或 `ark.game.quit_to_song_select()`，也可用 `ark.audio.extract_waveform()` 异步绘制波形，并用 `ark.audio.set_pitch_preserve()` 手动开启保调。[玩法、时间轴与输入](/api/lua-gameplay)

---

## 5. 自制曲导入 (`ark.custom_importer`)

**功能简介**：支持通过 Android 系统文件选择器（SAF）或外部暂存目录导入自制曲目录/ZIP，校验媒体文件与 `songlist` / `slst` 描述后热注册到默认自定义曲包（ID 与显示名称均为 `custom`），并保留本地独立成绩。旧版 `ArkPlatformBridge` DEX 可以继续打开系统文件选择器。缺少桥接时，暂存导入会显示游戏内弹窗，按钮的完整可见区域均可点击。从主菜单完成导入后，再打开选曲即可查看新曲目。

导入目录可同时包含多个 `0.aff` 至 `4.aff`。每个谱面编号须有对应的难度声明。对应编号的曲绘和 `.ogg` 可分别覆盖共享曲绘和 `base.ogg`，`preview.ogg` 可用于选曲试听。[曲库、谱面与自定义音符](/api/lua-charts-notes)

**默认曲包行为与配置项**：
- **曲包位置与免登录游玩**：默认曲包 ID 与显示名称均为 `custom`，配置 `after_pack_id = "base"` 且 `is_extend_pack = false`，默认固定排在 **Arcaea（`base`）曲包之后**；配合运行时对非官方自定义曲包/曲目的 `UserData::isPackOwned`、`UserData::isPackOwnedByPtr` 与 `UserData::isSongOwned` 判定，曲包与曲目均无锁图标、**无需登录即可直接游玩**（与官方付费内容严格隔离）。
- **自定义曲包图片导入**。在设置页或 Mod 管理器中选择 PNG/JPG 后，示例优先调用 `ark.catalog.set_pack_cover()` 更新封面，旧版宿主可通过 VFS 挂载。选择「恢复默认曲包图片」会清除当前封面并复用 `base` 封面。
- **收藏功能删除曲目开关**：配置项「使用收藏功能删除曲目」（`ark.custom_importer.favorite_delete`，**默认关闭**）开启后，在自定义曲包（`custom`）内点击收藏按钮将弹出删除确认框，关闭时恢复普通收藏行为。
