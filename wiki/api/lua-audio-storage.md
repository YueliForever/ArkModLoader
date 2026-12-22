# Lua SDK：音频、VFS 与存储设置

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，接口细节仍可能调整）。本页包含 **6 个命名空间 / 108 个 Lua 函数**。

涵盖 FMOD BGM/SFX 播放与音效路径解析器（`ark.audio`）、虚拟文件系统挂载与解析（`ark.vfs`）、每 Mod 沙箱键值与文件存储（`ark.storage`）、统一 Mod/原生配置系统（`ark.settings`，默认当前 Mod 作用域，支持可选 `mod_id` 及 `"@native"` 原生设置页）、离线成绩历史（`ark.history`）及离线玩家档案（`ark.profile`）。

## 本页命名空间速览

| 命名空间 | 函数数 | 引入版本 | 功能简介 |
| :--- | :---: | :---: | :--- |
| [`ark.audio`](#arkaudio) | 32 | `0.1` | FMOD BGM/SFX playback, rate control, and SFX resolvers |
| [`ark.vfs`](#arkvfs) | 16 | `0.1` | Virtual file system asset mounting and resolution |
| [`ark.storage`](#arkstorage) | 16 | `0.1` | Per-mod sandboxed persistent key-value storage |
| [`ark.settings`](#arksettings) | 30 | `0.1` | Unified per-mod declarative & imperative configuration API (replaces legacy dual settings/mod_settings) |
| [`ark.history`](#arkhistory) | 10 | `0.2` | Offline play history, best scores, and clear lamps |
| [`ark.profile`](#arkprofile) | 4 | `0.2` | Offline player profile display state |

## 常用代码示例

```lua
-- 统一 ark.settings 注册当前 Mod 私有 2 级配置项（自动出现在 Mod Manager「配置」界面）
ark.settings.add_category("general", "常规选项", 10)
ark.settings.add_slider("alpha", "general", "不透明度", "调整 HUD 透明度", 0.2, 1.0, 0.8)

-- 注册 FMOD 特殊天键音效解析器
ark.audio.add_sfx_resolver(function(raw_path)
    local vpath = raw_path:gsub("^file:///android_asset/", "")
    return ark.vfs.resolve_host_path(vpath)
end, 50)
```

---

## `ark.audio`

FMOD BGM/SFX playback, rate control, and SFX resolvers *（引入版本：`0.1`，所属契约域：`lua_services`，共 32 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.audio.is_ready` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | True if the native backend or provider is ready. False without a service. Read-only, no automatic gate. |
| `ark.audio.play_sfx` | `(id?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | `ArkGameplayAPI.play_sfx` | - |
| `ark.audio.play_sfx_file` | `(path: string, loop?: boolean, volume?: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | `ArkAudioAPI.play_sfx` | - |
| `ark.audio.stop_sfx_file` | `(path: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.preload_sfx_file` | `(path: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.set_sfx_volume` | `(path: string, volume: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.load_bgm` | `(path: string, channel?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.play_bgm` | `(loop?: boolean, start_ms?: integer, channel?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | `ArkAudioAPI.control_bgm` | - |
| `ark.audio.unload_bgm` | `(channel?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.set_bgm_volume` | `(volume: number, channel?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.set_bgm_paused` | `(paused: boolean, channel?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.get_bgm_position` | `(channel?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | Channel defaults to 0. Position in milliseconds, zero also represents missing service. |
| `ark.audio.set_bgm_position` | `(position_ms: integer, channel?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.set_rate` | `(rate: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | Active BGM only. Requires audio_control, rechecked before mutation. Not a chart rate setter. |
| `ark.audio.get_length_ms` | `(song_id?: string) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | Active BGM without ID or loaded custom song with ID. Zero when unavailable. |
| `ark.audio.get_song_length_ms` | `(song_id?: string) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | Same source selection and millisecond fallback as get_length_ms. |
| `ark.audio.add_sfx_resolver` | `(callback: fun(path: string): string?, priority?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | `ArkAudioAPI.register_sfx_resolver` | - |
| `ark.audio.remove_sfx_resolver` | `(token: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | `ArkAudioAPI.unregister_sfx_resolver` | - |
| `ark.audio.has_sfx_hook` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | - |
| `ark.audio.set_pitch_preserve` | `(enabled: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | `ArkAudioAPI.set_song_rate_policy` | Enable or disable FMOD PitchShift DSP pitch preservation (auto-cascades dual DSP below 0.5x and above 2.0x up to 2.50x) |
| `ark.audio.is_pitch_preserve` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | - | Return whether pitch preservation is currently enabled |
| `ark.audio.get_rate_status` | `() -> ArkAudioRate` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | `ArkAudioAPI.get_rate_status` | Return requested and applied timeline rates, source_override, source_rate (source ms per media ms), PitchShift stages and fallback diagnostics |
| `ark.audio.extract_waveform` | `(source: ArkWaveSource, opts: ArkWaveOptions\|nil, callback: ArkWaveCallback) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `audio_control` | `main_gl` | `ArkAudioAPI.request_waveform` | Returns a request ID on acceptance or nil and an error. No public cancel method. Owner teardown invalidates delivery. |
| `ark.audio.set_bgm_source_override` | `(song_id: string, difficulty: integer, rate: number, host_audio_path?: string) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `audio_control` | `main_gl` | `ArkRuntimeServicesAPI.audio_set_bgm_source_override` | Register or clear a pre-rendered local BGM asset on the original source timeline for a song, difficulty, and playback rate |
| `ark.audio.acquire_bgm_control` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkAudioAPI.acquire_bgm_control` | Acquire exclusive BGM control, suppressing native menu/song-select BGM overlaps until released |
| `ark.audio.release_bgm_control` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkAudioAPI.release_bgm_control` | Release exclusive BGM control held by the calling mod |
| `ark.audio.stop_all_bgm` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Pause and mute all native FMOD BGM slots cleanly without invalidating AudioManager handles |
| `ark.audio.get_status` | `() -> ArkAudioStatus` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkAudioAPI.get_status` | Read-only audio backend, scope, source generation, position/length, interruption, and control ownership snapshot (experimental, ADR-003) |
| `ark.audio.cancel_waveform` | `(request_id: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `audio_control` | `main_gl` | `ArkAudioAPI.cancel_waveform` | Cancel an in-flight waveform extraction owned by this mod (experimental, ADR-003) |
| `ark.audio.get_waveform_status` | `(request_id: integer) -> ArkWaveformStatus?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkAudioAPI.get_waveform_status` | Query the lifecycle status of a waveform extraction request owned by this mod (experimental, ADR-003) |
| `ark.audio.on_state_changed` | `(callback: ArkAudioStateCallback) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkAudioAPI.subscribe_audio_state` | Subscribe to main-thread deduplicated audio state changes (source/channel/interrupt/recovery/rate/degrade). Returns non-zero token or 0 on failure (experimental, ADR-003) |
| `ark.audio.off_state_changed` | `(token: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkAudioAPI.unsubscribe_audio_state` | Unsubscribe a previously registered audio state listener; safe inside the callback (experimental, ADR-003) |

---

## `ark.vfs`

Virtual file system asset mounting and resolution *（引入版本：`0.1`，所属契约域：`core`，共 16 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.vfs.mount_file` | `(virtual_path: string, file: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.mount_file` | 按优先级挂载单个虚拟文件路径覆写 |
| `ark.vfs.mount_dir` | `(virtual_prefix: string, host_dir_path: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.mount_directory` | Mount a host directory under a virtual VFS prefix for this mod |
| `ark.vfs.mount_file_scoped` | `(scope: string, virtual_path: string, host_file_path: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.mount_file_scoped` | Mount a single file under a named sub-scope so it can be unmounted independently via unmount_scoped |
| `ark.vfs.mount_dir_scoped` | `(scope: string, virtual_prefix: string, host_dir_path: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.mount_directory_scoped` | Mount a directory under a named sub-scope so it can be unmounted independently via unmount_scoped |
| `ark.vfs.unmount_scoped` | `(scope: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.unmount_scoped` | Unmount all file and directory mounts owned by the given sub-scope |
| `ark.vfs.unmount_dir` | `(virtual_prefix: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.unmount_directory` | Unmount a single directory mount registered by this mod at virtual_prefix |
| `ark.vfs.resolve_host_path` | `(virtual_path: string) -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | - | Resolve a canonical virtual path to a host filesystem path when mounted or overlaid |
| `ark.vfs.read_song_text` | `(song_id: string, filename: string) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | - | Read authorized text. UTF-16 LE/BE with BOM is converted to UTF-8. NUL is rejected. Input and output limit: 2 MiB. |
| `ark.vfs.find_song_asset` | `(song_id: string, filename: string) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | - | Resolve an authorized mounted custom song asset path for song_id and relative filename |
| `ark.vfs.add_rewrite_rule` | `(scope: string, pattern: string, target: string, opts?: ArkVfsRewriteOptions) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.add_rewrite_rule` | Register a scoped glob/prefix/exact VFS rewrite rule (rejects protected catalog/database paths) |
| `ark.vfs.remove_rewrite_rule` | `(rule_id: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.remove_rewrite_rule` | Remove a previously registered VFS rewrite rule owned by this mod and purge path caches |
| `ark.vfs.clear_rewrite_scope` | `(scope?: string) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.clear_rewrite_scope` | Remove all VFS rewrite rules under a named scope (or all scopes owned by this mod when omitted) |
| `ark.vfs.list_assets` | `(virtual_prefix: string, opts?: ArkVfsListOptions) -> string[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | `ArkHostVfsAPI.list_assets` | List available canonical virtual asset paths under virtual_prefix from APK and mounted VFS layers |
| `ark.vfs.exists` | `(virtual_path: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | - | O(1) check whether a canonical virtual asset exists in VFS overlays, native FileUtils search paths (including cb/active), or bundle assets |
| `ark.vfs.describe_asset` | `(virtual_path: string) -> ArkVfsAssetInfo?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | - | Query canonical provenance, source layer, file metadata, and authorized host path for a virtual asset path |
| `ark.vfs.invalidate_scope` | `(scope?: string\|ArkVfsInvalidateOptions, opts?: ArkVfsInvalidateOptions) -> ArkVfsInvalidateResult?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `vfs_overlay` | `main_gl` | - | Invalidate VFS resolution caches, optional scoped mounts/rewrites, FileUtils path cache, and Cocos2d-x TextureCache for the caller mod |

---

## `ark.storage`

Per-mod sandboxed persistent key-value storage *（引入版本：`0.1`，所属契约域：`platform_bridge`，共 16 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.storage.get` | `(key: string, default?: string) -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.set` | `(key: string, value: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Changes the owner store in memory. Use save to request persistence. |
| `ark.storage.get_num` | `(key: string, default?: number) -> number?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.set_num` | `(key: string, value: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Changes the owner store in memory. Use save to request persistence. |
| `ark.storage.get_bool` | `(key: string, default?: boolean) -> boolean?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.set_bool` | `(key: string, value: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Changes the owner store in memory. Use save to request persistence. |
| `ark.storage.remove` | `(key: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.save` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Explicit persistence result for the caller store. False without a service. |
| `ark.storage.data_dir` | `() -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.dir_stats` | `(path?: string) -> ArkDirectoryStats?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.list_files` | `(path?: string) -> ArkStorageFile[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.read_file` | `(path: string, max_bytes?: integer) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Byte string, default limit 16777216 bytes. Nil and error on failure. |
| `ark.storage.write_file` | `(path: string, data: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.decode_base64` | `(encoded: string) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Decode a padded RFC 4648 Base64 byte string (up to 8 MiB encoded). Whitespace is ignored. |
| `ark.storage.delete_file` | `(path: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.storage.clear_dir` | `(path?: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

---

## `ark.settings`

Unified per-mod declarative & imperative configuration API (replaces legacy dual settings/mod_settings) *（引入版本：`0.1`，所属契约域：`ui_tree`，共 30 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.settings.add_category` | `(id: string, label: string, order?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Default order 100. Outside signed 32-bit range returns false without registering. |
| `ark.settings.add_toggle` | `(id: string, category: string, title: string, description?: string, options?: string[], default_option?: integer, submenu?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Zero-based selection, default 0. Outside signed 32-bit range returns false without registering. |
| `ark.settings.add_slider` | `(id: string, category: string, title: string, description: string\|nil, minimum: number, maximum: number, initial?: number, submenu?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Initial value defaults to minimum. |
| `ark.settings.add_action` | `(id: string, category: string, title: string, description?: string, callback?: fun(), button_label?: string, submenu?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.add_text` | `(id: string, category: string, title: string, description?: string, text?: string, submenu?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.add_text_input` | `(id: string, category: string, title: string, description?: string, text?: string, callback?: fun(value: string), hint?: string, submenu?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.add_submenu` | `(id: string, category: string, title: string, description: string\|nil, target: string, callback?: fun(), label?: string, submenu?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.remove_item` | `(id: string, owner?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.update_item` | `(spec: ArkSettingItemUpdate, owner?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Update title, description, options, text, hint, or action callback of an existing mod setting item. |
| `ark.settings.clear_items` | `(category?: string, submenu?: string, owner?: string) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.refresh` | `() -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.open_submenu` | `(id: string, submenu?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.go_back` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.get_text` | `(id: string, owner?: string) -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.set_text` | `(id: string, text: string, owner?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.get_option` | `(id: string, owner?: string) -> integer?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Missing option returns nil. Zero is a valid option. |
| `ark.settings.set_option` | `(id: string, option: integer, owner?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.get_float` | `(id: string, owner?: string) -> number?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.set_float` | `(id: string, value: number, owner?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.on_change` | `(id: string, callback: ArkSettingCallback) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Zero if unavailable. |
| `ark.settings.off_change` | `(token: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | True indicates a removal call on a live service. Zero or a negative token returns false. |
| `ark.settings.trigger_action` | `(id: string, owner?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.has_config` | `(owner?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.list_categories` | `(owner?: string) -> ArkCategory[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.list_items` | `(owner?: string, category?: string) -> ArkSetting[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.open_config` | `(owner: string, parent: ArkNode, submenu?: string, on_close?: fun()) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.close_config` | `(apply?: boolean) -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.is_config_open` | `() -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.enable_native_page_injection` | `(enabled: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.settings.native_page_status` | `() -> ArkSettingsPage` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

---

## `ark.history`

Offline play history, best scores, and clear lamps *（引入版本：`0.2`，所属契约域：`lua_services`，共 10 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.history.get_best` | `(song_id: string, difficulty?: integer) -> ArkHistoryBest?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.list_bests` | `(song_id?: string) -> ArkHistoryBest[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.recent_runs` | `(limit?: integer) -> ArkCompletedRun[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.last_run` | `() -> ArkCompletedRun?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.record_run` | `(run: ArkHistoryInput, gauge_type?: integer) -> ArkCompletedRun?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.clear_chart` | `(song_id: string, difficulty?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.compute_grade` | `(score: integer) -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.compute_clear_lamp` | `(max_pure: integer, pure: integer, far: integer, lost: integer, hp: number, gauge_type?: integer) -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.history.list_native_bests` | `() -> ArkNativeBest[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Read native Arcaea local best scores and clear types from ScoreManager SQLite storage |
| `ark.history.migrate_custom_st3_to_offline` | `(opts?: ArkMigrationOptions) -> ArkMigrationResult` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Inspect or migrate registered custom-song scores from native st3 into offline_history.dat with optional automatic st3 backup and cleanup |

---

## `ark.profile`

Offline player profile display state *（引入版本：`0.2`，所属契约域：`lua_services`，共 4 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.profile.get` | `() -> ArkOfflineProfile` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.profile.set_display_name` | `(name: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.profile.get_partner` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |
| `ark.profile.set_partner` | `(partner_id: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

