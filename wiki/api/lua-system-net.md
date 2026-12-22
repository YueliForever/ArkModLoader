# Lua SDK：平台、网络、更新诊断、IPC 与管理器

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，接口细节仍可能调整）。本页包含 **6 个命名空间 / 125 个 Lua 函数**。

涵盖 Android/iOS 原生弹窗/多字段表单/SAF 文件选择与安全 ZIP（`ark.platform`）、沙箱 HTTP/流式下载/社区服路由与官方服实时检测（`ark.net`）、可选第一方诊断日志与崩溃上报（`ark.diagnostics`）、可选第一方 Ed25519 签名社区自更新（`ark.updater`）、回环 JSON-RPC 2.0 IPC 调试服务（`ark.ipc`）以及内置 Mod 管理器控制与崩溃诊断接口（`ark.manager`）。

## 本页命名空间速览

| 命名空间 | 函数数 | 引入版本 | 功能简介 |
| :--- | :---: | :---: | :--- |
| [`ark.platform`](#arkplatform) | 35 | `0.5` | Capability-gated native dialogs, SAF file pickers, ZIP, and asset store |
| [`ark.net`](#arknet) | 22 | `0.3` | Sandboxed HTTP client, streaming downloads, community server routing, and official/community server detection |
| [`ark.diagnostics`](#arkdiagnostics) | 9 | `1.2` | First-party launch diagnostics, crash log export & resumable HTTPS report uploader |
| [`ark.updater`](#arkupdater) | 7 | `1.2` | First-party Ed25519-verified community updater (L1 hot-updates + L2 Android APK / iOS IPA repacking) |
| [`ark.ipc`](#arkipc) | 18 | `0.2` | Capability-gated 127.0.0.1 loopback TCP/WebSocket IPC bridge |
| [`ark.manager`](#arkmanager) | 34 | `0.1` | Built-in Mod Manager control, single-mod reload, and diagnostics |

## 常用代码示例

```lua
-- 检测当前连接的服务器类型（official / community / offline）
local srv = ark.net.server_info()
ark.log("info", "Server mode=" .. tostring(srv.mode) .. " official=" .. tostring(srv.is_official))

-- 弹出原生多字段配置表单
ark.platform.show_form("连接社区服", {
    { key = "url", label = "服务器地址", kind = "text", default_value = "https://example.org" },
    { key = "remember", label = "记住配置", kind = "toggle", default_value = "1" }
}, function(ok, values)
    if ok and values then
        ark.log("info", "Submitted URL: " .. tostring(values.url))
    end
end)
```

---

## `ark.platform`

Capability-gated native dialogs, SAF file pickers, ZIP, and asset store *（引入版本：`0.5`，所属契约域：`platform_bridge`，共 35 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.platform.import_entries` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `main_gl` | - | - |
| `ark.platform.read_import_text` | `(directory: string, relative: string) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `main_gl` | - | Read authorized text. UTF-16 LE/BE with BOM is converted to UTF-8. NUL is rejected. Input and output limit: 2 MiB, or 16 MiB for .aff, .json, songlist, packlist, and slst. |
| `ark.platform.validate_import_media` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `main_gl` | - | - |
| `ark.platform.ensure_import_dropzone` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `main_gl` | - | - |
| `ark.platform.release_import_stage` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `main_gl` | - | - |
| `ark.platform.verify_assets` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `main_gl` | - | - |
| `ark.platform.status` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | - | - |
| `ark.platform.show_alert` | `(title: string, message: string, ok?: string, callback?: ArkDialogCallback) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkPlatformBridgeAPI.show_alert` | - |
| `ark.platform.show_confirm` | `(title: string, message: string, ok?: string, cancel?: string, callback?: ArkDialogCallback) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkPlatformBridgeAPI.show_confirm` | - |
| `ark.platform.show_input` | `(title: string, hint?: string, initial?: string, ok?: string, cancel?: string, callback?: ArkDialogCallback) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | - | - |
| `ark.platform.show_form` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkPlatformBridgeAPI.show_form` | - |
| `ark.platform.pick_directory` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkPlatformBridgeAPI.pick_directory` | - |
| `ark.platform.pick_file` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkPlatformBridgeAPI.pick_file` | - |
| `ark.platform.extract_zip_secure` | `(zip_path: string, dest_dir: string, opts?: ArkZipExtractOptions) -> boolean, integer\|string, integer?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkPlatformBridgeAPI.extract_zip_secure` | Extract a ZIP archive safely into staging or mod private data. Default max_entries is 16384 (optional opts.max_entries up to 32768). |
| `ark.platform.create_zip_secure` | `(src_dir: string, zip_path: string) -> boolean, integer\|string, integer?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `main_gl` | `ArkPlatformBridgeAPI.create_zip_secure` | Atomically archive a confined directory into a ZIP file, rejecting symlinks and executable payloads. |
| `ark.platform.sha256_file` | `(path: string) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkPlatformBridgeAPI.sha256_file` | Compute the lowercase hex SHA-256 digest of a confined file |
| `ark.platform.store_commit` | `(namespace: string, item_id: string, staged_dir: string) -> ArkAssetStoreRecord?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkPlatformBridgeAPI.store_commit` | Atomically commit a staged directory into the SHA-256 revisioned private asset store |
| `ark.platform.store_commit_async` | `(namespace: string, item_id: string, staged_dir: string, callback: ArkStoreCommitCallback) -> integer?, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `main_gl` | - | Commit a staged directory on a worker. Keep the source unchanged until callback(record_or_nil, error, request_id) on Main/GL. A returned ID means accepted. Check store_get before taking further action on an unconfirmed result. |
| `ark.platform.copy_import_file_async` | `(src: string, dst: string, callback: ArkImportCountCallback) -> integer?, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `main_gl` | - | Copy one confined import file on a worker. Keep the paths reserved until callback(file_count_or_nil, error, request_id) on Main/GL. An unconfirmed write may still be running. |
| `ark.platform.extract_zip_secure_async` | `(zip: string, dir: string, max_entries: integer, callback: ArkImportCountCallback) -> integer?, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `main_gl` | - | Extract a confined archive into a fresh staging directory on a worker. Keep the paths reserved until callback(file_count_or_nil, error, request_id) on Main/GL. An unconfirmed write may still be running. |
| `ark.platform.copy_import_file` | `(src_path: string, dst_path: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `main_gl` | - | Safely copy a non-executable binary file from staging, asset store, or mod private data into staging or mod private data (max 256 MiB, atomic write) |
| `ark.platform.store_patch_file` | `(namespace: string, item_id: string, rel_path: string, src_path?: string) -> ArkAssetStoreRecord?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `main_gl` | - | Atomically add, replace, or remove (when src_path is nil/empty) a single file in an existing asset store item, creating a new SHA-256 verified revision |
| `ark.platform.store_get` | `(namespace: string, item_id: string) -> ArkAssetStoreRecord?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkPlatformBridgeAPI.store_get` | Look up the current committed asset store record for namespace and item_id |
| `ark.platform.store_list` | `(namespace: string) -> ArkAssetStoreRecord[]` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | - | List all committed asset store records in a mod's namespace |
| `ark.platform.store_delete` | `(namespace: string, item_id: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkPlatformBridgeAPI.store_delete` | Delete a private asset store item (deferring removal of pinned revision directories until active runs finish) |
| `ark.platform.store_gc` | `(namespace: string, item_id: string) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkPlatformBridgeAPI.store_gc` | Garbage-collect old unpinned revisions of an asset store item and return removed directory count |
| `ark.platform.show_toast` | `(message: string, duration?: 'short' \| 'long') -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkPlatformBridgeAPI.show_toast` | Display a non-blocking OS Toast message (Android native Toast) |
| `ark.platform.process_image` | `(src_path: string, dst_path: string, opts: table, callback?: function) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `main_gl` | `ArkPlatformBridgeAPI.process_image` | Asynchronously decode, resize/crop, and encode a cover or background image inside mod-confined directories |
| `ark.platform.render_placeholder_cover` | `(dst_path: string, spec: table, callback?: function) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `main_gl` | `ArkPlatformBridgeAPI.render_placeholder_cover` | Asynchronously render a placeholder pack/song cover PNG with gradient, accent frame, and localized title |
| `ark.platform.get_safe_area_insets` | `() -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkPlatformBridgeAPI.get_safe_area_insets` | Query display cutout / notch / Dynamic Island safe area insets (top, bottom, left, right) mapped to Cocos2d-x design coordinates |
| `ark.platform.export_file_to_directory` | `(src_path: string, suggested_name?: string, mime_type?: string, callback: function) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkPlatformBridgeAPI.export_file_to_directory` | Open the OS directory picker (Android SAF / iOS Files) and export a local file into the user-selected directory |
| `ark.platform.watch_store` | `(opts_or_cb: table\|function, callback?: function) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `file_import` | `main_gl` | - | Observe coalesced external file additions, modifications, and removals within the caller mod's authorized store, staging, or data scope; automatically unregisters on mod unload and deduplicates on hot reload |
| `ark.platform.unwatch_store` | `(watch_id: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `file_import` | `main_gl` | - | Cancel an active store watch registered by the caller mod |
| `ark.platform.poll_store_watches` | `(watch_id?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `file_import` | `main_gl` | - | Force an immediate coalesced scan of active store watches owned by the caller mod and return how many watches detected changes |
| `ark.platform.capabilities` | `() -> ArkPlatformCapabilities` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkPlatformBridgeAPI.get_capabilities` | Query explicit per-feature platform capability support across file storage, system UI, lifecycle/focus, and background tasks (experimental, ADR-003) |

---

## `ark.net`

Sandboxed HTTP client, streaming downloads, community server routing, and official/community server detection *（引入版本：`0.3`，所属契约域：`net`，共 22 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.net.register_mock` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | - | - |
| `ark.net.request` | `(spec: ArkHttpOptions, on_complete?: fun(resp: ArkHttpResponse, req_id: integer), on_progress?: fun(received: integer, total: integer, req_id: integer)) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | `ArkNetAPI.request` | Submit an async HTTP request (named endpoint, 'community', or dynamic non-official CDN url) with optional headers, redirects, timeouts, or disk streaming |
| `ark.net.download` | `(spec: ArkHttpOptions, on_complete?: fun(resp: ArkHttpResponse, req_id: integer), on_progress?: fun(received: integer, total: integer, req_id: integer)) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | `ArkNetAPI.request` | Stream an async HTTP download directly to disk with atomic rename, optional SHA-256 verification, and progress callback |
| `ark.net.cancel` | `(request_id: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | `ArkNetAPI.cancel_request` | Cancel an in-flight or queued HTTP request or download |
| `ark.net.poll` | `(request_id: integer) -> ArkHttpResponse?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | - | Poll for completion of an async HTTP request or download submitted without a completion callback |
| `ark.net.progress` | `(request_id: integer) -> ArkNetProgress?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | - | Inspect a queued or active operation without consuming the response. Stops being available after delivery, poll or cancel. |
| `ark.net.credential` | `(spec: ArkNetCredentialSpec, on_complete?: fun(resp: ArkHttpResponse, req_id: integer)) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | - | Asynchronously access device credentials. Load returns status 200 and body or 404 if absent. Save and clear return 204. No network access or plaintext fallback. |
| `ark.net.unix_time` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | - | Unix time in seconds for token and cookie expiry checks. |
| `ark.net.diagnostics` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | - | - |
| `ark.net.native_diagnostics` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | - | - |
| `ark.net.has_native_observer` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | - | - |
| `ark.net.has_native_router` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | - | - |
| `ark.net.register_backend_route` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | `ArkNetAPI.register_backend_route` | - |
| `ark.net.clear_backend_routes` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | `ArkNetAPI.clear_backend_routes` | - |
| `ark.net.list_backend_routes` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | - | - |
| `ark.net.get_mode` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | `ArkNetAPI.get_mode` | - |
| `ark.net.set_mode` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | `ArkNetAPI.set_mode` | - |
| `ark.net.server_info` | `() -> table` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkNetAPI.get_server_info` | Query detected official vs. community server status based on actual connected URL and active profile |
| `ark.net.set_community_profile` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | `ArkNetAPI.configure_community_server` | - |
| `ark.net.get_community_profile` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | `ArkNetAPI.get_community_server` | - |
| `ark.net.clear_community_profile` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | `ArkNetAPI.clear_community_server` | - |
| `ark.net.is_official_url` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `main_gl` | `ArkNetAPI.is_official_url` | - |

---

## `ark.diagnostics`

First-party launch diagnostics, crash log export & resumable HTTPS report uploader *（引入版本：`1.2`，所属契约域：`diagnostics`，共 9 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.diagnostics.status` | `() -> ArkDiagnosticsStatus` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkDiagnosticsAPI.get_status` | Returns current diagnostics session, crash detection, pending queue count, and upload state. |
| `ark.diagnostics.record` | `ark.diagnostics.record(section: string, text: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkDiagnosticsAPI.record_section` | Appends or writes a diagnostic section log into the active launch session. |
| `ark.diagnostics.export_logs` | `ark.diagnostics.export_logs(dest_dir?: string) -> boolean, string, string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `platform_ui` | `any` | `ArkDiagnosticsAPI.export_logs_to_dir` | Exports previous and current launch logs atomically to dest_dir (or configured/default directory) and copies/notifies the exported file. |
| `ark.diagnostics.configure` | `ark.diagnostics.configure(server_url: string, upload_token?: string, auto_upload?: boolean) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `any` | `ArkDiagnosticsAPI.configure_uploader` | Configures HTTPS crash report receiver URL, Bearer upload token, and auto-upload flag. |
| `ark.diagnostics.upload_now` | `ark.diagnostics.upload_now() -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `net_route` | `any` | `ArkDiagnosticsAPI.trigger_upload_now` | Triggers an immediate upload attempt for pending crash reports. |
| `ark.diagnostics.queue_report` | `ark.diagnostics.queue_report(reason?: string) -> string\|nil, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkDiagnosticsAPI.queue_crash_report` | Snapshots current and previous launch sessions into the pending crash report queue. |
| `ark.diagnostics.set_export_dir` | `ark.diagnostics.set_export_dir(dest_dir: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `any` | `ArkDiagnosticsAPI.set_export_dir` | Configures a persistent custom directory for diagnostic log exports (empty string resets to OS directory picker/default). |
| `ark.diagnostics.get_export_dir` | `ark.diagnostics.get_export_dir() -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkDiagnosticsAPI.get_export_dir` | Returns the configured custom diagnostic log export directory (empty string if using OS directory picker/default). |
| `ark.diagnostics.export_logs_to_picked_dir` | `ark.diagnostics.export_logs_to_picked_dir() -> boolean, string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `platform_ui` | `any` | - | Snapshots logs and opens the OS directory picker (Android SAF / iOS Files) so the user can choose an accessible export folder. |

---

## `ark.updater`

First-party Ed25519-verified community updater (L1 hot-updates + L2 Android APK / iOS IPA repacking) *（引入版本：`1.2`，所属契约域：`updater`，共 7 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.updater.status` | `() -> ArkUpdaterStatus` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkUpdaterAPI.get_status` | Returns current updater state, available release metadata, progress, and last status message. |
| `ark.updater.configure` | `ark.updater.configure(manifest_url: string, pubkey_hex?: string, mirror_url?: string, ios_handoff?: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `any` | `ArkUpdaterAPI.configure` | Configures release manifest URL, Ed25519 publisher public key, optional mirror prefix, and iOS handoff mode. |
| `ark.updater.configure_android_signing` | `ark.updater.configure_android_signing(keystore_path: string, alias?: string, password?: string, skip_sign?: boolean) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `file_import` | `any` | `ArkUpdaterAPI.configure_android_signing` | Configures Android APK signing keystore or unsigned export mode for L2 self-updates. |
| `ark.updater.check` | `ark.updater.check() -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `net_route` | `any` | `ArkUpdaterAPI.check_for_updates` | Fetches the release manifest and its Ed25519 signature, verifies authenticity, and evaluates available updates. |
| `ark.updater.verify_manifest` | `ark.updater.verify_manifest(manifest_json: string, signature_hex: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkUpdaterAPI.verify_manifest_blob` | Verifies a raw release-manifest.json blob against its Ed25519 signature and stages it as the active update candidate. |
| `ark.updater.apply` | `ark.updater.apply(allow_downgrade?: boolean) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `net_route` | `any` | `ArkUpdaterAPI.apply_update` | Downloads verified artifacts and applies L1 hot-updates and/or L2 on-device APK/IPA repackaging. |
| `ark.updater.cleanup` | `ark.updater.cleanup() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `any` | `ArkUpdaterAPI.cleanup_temp_packages` | Deletes temporary staged downloads and exported update packages, returning the number of removed files. |

---

## `ark.ipc`

Capability-gated 127.0.0.1 loopback TCP/WebSocket IPC bridge *（引入版本：`0.2`，所属契约域：`lua_services`，共 18 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.ipc.start_server` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `local_ipc` | `main_gl` | - | - |
| `ark.ipc.stop_server` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `local_ipc` | `main_gl` | - | - |
| `ark.ipc.is_running` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `local_ipc` | `main_gl` | - | - |
| `ark.ipc.port` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `local_ipc` | `main_gl` | - | - |
| `ark.ipc.client_count` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `local_ipc` | `main_gl` | - | - |
| `ark.ipc.send` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `local_ipc` | `main_gl` | - | - |
| `ark.ipc.broadcast` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `local_ipc` | `main_gl` | - | - |
| `ark.ipc.on_message` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `local_ipc` | `main_gl` | - | - |
| `ark.ipc.on_client` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `local_ipc` | `main_gl` | - | - |
| `ark.ipc.off` | `(...)` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `local_ipc` | `main_gl` | - | - |
| `ark.ipc.protocol_version` | `() -> string` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `local_ipc` | `any` | - | Return active IPC JSON-RPC 2.0 protocol version ('1.0') |
| `ark.ipc.register_rpc` | `(method: string, handler: function) -> boolean, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `local_ipc` | `main_gl` | - | Register a mod-scoped custom JSON-RPC 2.0 method handler on the loopback IPC router |
| `ark.ipc.unregister_rpc` | `(method: string) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `local_ipc` | `main_gl` | - | Unregister a previously registered custom JSON-RPC 2.0 method owned by the calling mod |
| `ark.ipc.notify` | `(method: string, params?: any, client_id?: integer) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `local_ipc` | `main_gl` | - | Send a JSON-RPC 2.0 notification to a specific client or broadcast to all connected clients |
| `ark.ipc.pairing_info` | `() -> table?, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Return active IPC session pairing token, file path, developer mode, and authorized mod scopes (restricted to ark.mod_manager or server owner) |
| `ark.ipc.rotate_token` | `() -> string?, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Rotate the random IPC session pairing token and revoke all existing paired sessions (restricted to ark.mod_manager or server owner) |
| `ark.ipc.set_developer_mode` | `(enabled: boolean) -> boolean, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Explicitly enable or disable IPC developer mode gating ark.eval and dap.* (restricted to ark.mod_manager or server owner) |
| `ark.ipc.set_dev_mod_scope` | `(mod_ids: string[] \| string) -> boolean, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Configure mod IDs authorized for IPC REPL/DAP debugging (server owner limited to self+ark.repl; ark.mod_manager may authorize user mods) |

---

## `ark.manager`

Built-in Mod Manager control, single-mod reload, and diagnostics *（引入版本：`0.1`，所属契约域：`core`，共 34 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.manager.list_mods` | `() -> ArkModInfo[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | List all discovered and loaded mods along with version, lifecycle, consent, and sandbox state. |
| `ark.manager.set_enabled` | `(mod_id: string, enabled: boolean) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Enable or disable a user mod and trigger transactional activation or retirement (ark.mod_manager only). |
| `ark.manager.reload_all` | `() -> ArkReloadSummary` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | `ArkRuntimeServicesAPI.manager_reload_all` | Reload all enabled user mods and return the reload summary (ark.mod_manager only). |
| `ark.manager.reload_mod` | `(mod_id: string) -> ArkSingleReloadResult` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Reload a single mod and its transitive dependents without disturbing unrelated mods (ark.mod_manager only). |
| `ark.manager.vm_memory_bytes` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return current Lua VM memory usage in bytes. |
| `ark.manager.import_mod` | `(source_dir: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Import a mod from an extracted directory into the managed mods root (ark.mod_manager only). |
| `ark.manager.import_archive` | `(archive_path: string, display_name?: string) -> integer, string, string[], string` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | `ArkRuntimeServicesAPI.manager_import_mod_archive` | Import a .amod or .zip package archive synchronously (ark.mod_manager only). |
| `ark.manager.import_pending` | `() -> integer, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Import all pending archives from the inbox directory (ark.mod_manager only). |
| `ark.manager.import_async` | `(path: string, callback: ArkImportAsyncCallback) -> integer, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkRuntimeServicesAPI.manager_import_async` | Import a staged archive or the inbox for an empty path. Callback receives count, error, restart and stage (ark.mod_manager only). |
| `ark.manager.clear_mod_data` | `(mod_id: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Clear a mod's persistent storage and user data files while preserving settings (ark.mod_manager only). |
| `ark.manager.delete_mod` | `(mod_id: string) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Unload and delete a user mod from disk (ark.mod_manager only). |
| `ark.manager.in_safe_mode` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return true if the current boot is running in CrashGuard Safe Mode. |
| `ark.manager.exit_safe_mode` | `() -> ArkReloadSummary` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Clear Safe Mode latches and schedule normal startup or reload (ark.mod_manager only). |
| `ark.manager.clear_quarantine` | `(mod_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Remove a mod from CrashGuard quarantine (ark.mod_manager only). |
| `ark.manager.get_mods_dir` | `() -> string` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Return the managed mods root directory path (ark.mod_manager only). |
| `ark.manager.get_import_dir` | `() -> string` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Return the package import inbox directory path (ark.mod_manager only). |
| `ark.manager.mark_boot_stable` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Mark the current boot session as healthy in CrashGuard (ark.mod_manager only). |
| `ark.manager.grant_permissions` | `(mod_id: string, mask?: integer, auto_reload?: boolean) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Persist user consent for a Manifest v2 mod's high-risk permissions (ark.mod_manager only) |
| `ark.manager.revoke_permissions` | `(mod_id: string, auto_reload?: boolean) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Revoke persisted permission consent for a mod (ark.mod_manager only) |
| `ark.manager.get_granted_permissions` | `(mod_id: string) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Query persisted granted high-risk permission bitmask for a mod |
| `ark.manager.mod_metrics` | `(mod_id?: string) -> ArkModMetrics\|ArkModMetrics[]\|nil` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Query per-mod callback timing, call count, error count, and approximate Lua allocation deltas |
| `ark.manager.reset_mod_metrics` | `(mod_id?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `any` | - | Reset accumulated per-mod resource accounting metrics for one mod or all mods (ark.mod_manager only) |
| `ark.manager.crash_status` | `() -> ArkCrashStatus` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkRuntimeServicesAPI.manager_get_crash_status` | - |
| `ark.manager.server_info` | `() -> ArkServerInfo` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Query detected official vs. community server environment used for fine-grained sandbox & risk policy |
| `ark.manager.verify_amod` | `(path: string, require_trusted?: boolean) -> ArkAmodVerifyResult` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Verify a signed .amod package archive (mod or profile: Ed25519 signature, SHA-256 inventory, Manifest v2 / BindingProfile & loader_api compatibility) |
| `ark.manager.install_profile` | `(path: string, expected_platform?: string, expected_arch?: string, expected_build_id?: string) -> ArkProfileInstallResult` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | `ArkRuntimeServicesAPI.manager_install_profile_package` | Verify and atomically install a signed package_type='profile' .amod binding profile into profiles_dir for next-boot activation without rebuilding the loader |
| `ark.manager.export_backup` | `(dest_zip_path?: string) -> ArkBackupArchiveResult` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Package all user mods, enable state, settings.cfg, mod_data, and binding profiles into a portable backup ZIP (ark.mod_manager only) |
| `ark.manager.restore_backup` | `(src_zip_path: string) -> ArkRestoreBackupResult` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Validate and restore a portable ArkModLoader backup ZIP (mods, enable state, settings, mod_data, profiles) and hot-reload (ark.mod_manager only) |
| `ark.manager.export_logs` | `(dest_zip_path?: string) -> ArkExportLogsResult` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Export loader logs, CrashGuard sentinels, and active mod status into a diagnostic ZIP archive (ark.mod_manager only) |
| `ark.manager.disable_recent_mod` | `() -> boolean, string, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Disable the most recently installed or modified enabled user mod (ark.mod_manager only) |
| `ark.manager.schedule_safe_mode` | `(reason?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Schedule a one-shot Safe Mode launch on the next app boot (ark.mod_manager only) |
| `ark.manager.allow_unbundled_native_extensions` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Query whether high-risk unbundled signed native extensions (Android 0400 read-only private DCL) are explicitly authorized (ark.mod_manager only) |
| `ark.manager.set_allow_unbundled_native_extensions` | `(allowed: boolean) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Persist explicit user opt-in for high-risk unbundled Ed25519-signed native extensions via Android 0400 private DCL (restart required, ark.mod_manager only) |
| `ark.manager.platform_security_status` | `() -> ArkPlatformSecurityStatus` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | - | `main_gl` | - | Inspect platform runtime security boundaries: Android 0400 private DCL opt-in/cache count and iOS CS_DEBUGGED adaptive execution mode (ark.mod_manager only) |

