# Lua SDK：核心、事件与场景

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，接口细节仍可能调整）。本页包含 **9 个命名空间 / 76 个 Lua 函数**。

涵盖运行时基础信息（版本号、Build-ID、沙箱状态）、生命周期与帧事件订阅、场景对象与句柄管理、注册表自省、Hook 仲裁、跨 Mod 通信以及安全 JSON 编解码。

## 本页命名空间速览

| 命名空间 | 函数数 | 引入版本 | 功能简介 |
| :--- | :---: | :---: | :--- |
| [`ark`](#ark) | 4 | `0.1` | Core ArkModLoader runtime info, logging, and constants |
| [`ark.events`](#arkevents) | 6 | `0.1` | Lifecycle, scene, note judgement, and per-frame event hooks |
| [`ark.scenes`](#arkscenes) | 34 | `0.2` | Active scene stack inspection, custom scene types, and scene/cache lifecycle controls |
| [`ark.registry`](#arkregistry) | 11 | `0.2` | Typed descriptor registry, HostProfile, and API metadata introspection |
| [`ark.hooks`](#arkhooks) | 10 | `0.2` | Observer, modifier, and exclusive replacement hook arbitration |
| [`ark.dispatch`](#arkdispatch) | 2 | `2.1` | Synchronous JSON request and response between Mods |
| [`ark.reflect`](#arkreflect) | 5 | `2.2` | Whitelist-driven controlled engine reflection (ark.reflect). Read-only inspection requires engine_reflect; field writes, mutating calls, and virtual method hooks strictly require ARK_SANDBOX_OFFLINE + NOT SAVED + OnlineSyncIsolator isolation. |
| [`ark.json`](#arkjson) | 3 | `0.6` | Safe bounded JSON encoder and decoder |
| [`ark.wasm`](#arkwasm) | 1 | `2.5` | Call a metered export in this Mod's WebAssembly instance with an optional binary payload |

## 常用代码示例

```lua
-- 查询加载器版本与宿主能力状态
ark.log("info", "Loader version: " .. ark.get_version() .. ", build_id: " .. ark.get_build_id())
local hp = ark.registry.host_profile()

-- 订阅场景生命周期事件
ark.events.on_scene_enter(function(scene_name, root)
    ark.log("info", "Entered " .. tostring(scene_name) .. " (root=" .. tostring(root) .. ")")
end)

-- 跨 Mod 同步 Dispatch RPC
ark.dispatch.register("my.mod:greet", function(req)
    return { reply = "Hi, " .. tostring(req and req.name or "world") }
end)
```

---

## `ark`

Core ArkModLoader runtime info, logging, and constants *（引入版本：`0.1`，所属契约域：`core`，共 4 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.log` | `(level_or_msg: string, msg?: string)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkHostAPI.log` | Write a message to the ArkModLoader log |
| `ark.get_sandbox_mode` | `() -> 'standard' \| 'offline'` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkHostAPI.get_sandbox_mode` | Query active sandbox mode |
| `ark.get_build_id` | `() -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Query detected target game ELF Build-ID |
| `ark.get_version` | `() -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Query ArkModLoader runtime version |

---

## `ark.events`

Lifecycle, scene, note judgement, and per-frame event hooks *（引入版本：`0.1`，所属契约域：`core`，共 6 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.events.on_note_judged` | `(callback: ArkJudgementCallback, options?: ArkEventOptions) -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkGameplayAPI.subscribe_note_judged` | Registers an instance-owned callback. No token or return values. With options, callback flags control propagation. |
| `ark.events.on_gl_ready` | `(callback: fun(): ArkEventResult, options?: ArkEventOptions) -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Registers an instance-owned callback. No token or return values. With options, callback flags control propagation. |
| `ark.events.on_scene_init` | `(callback: ArkSceneCallback, options?: ArkEventOptions) -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkHostLifecycleAPI.subscribe_scene_init` | Registers an instance-owned callback. No token or return values. With options, callback flags control propagation. |
| `ark.events.on_scene_enter` | `(callback: ArkSceneCallback, options?: ArkEventOptions) -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkHostLifecycleAPI.subscribe_scene_enter` | Registers an instance-owned callback. No token or return values. With options, callback flags control propagation. |
| `ark.events.on_scene_exit` | `(callback: ArkSceneCallback, options?: ArkEventOptions) -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkHostLifecycleAPI.subscribe_scene_exit` | Registers an instance-owned callback. No token or return values. With options, callback flags control propagation. |
| `ark.events.on_frame` | `(callback: ArkFrameCallback, options?: ArkEventOptions) -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkHostLifecycleAPI.subscribe_frame_tick` | Registers an instance-owned callback. No token or return values. With options, callback flags control propagation. |

---

## `ark.scenes`

Active scene stack inspection, custom scene types, and scene/cache lifecycle controls *（引入版本：`0.2`，所属契约域：`lua_services`，共 34 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.scenes.of` | `(root_handle: integer) -> ArkActiveScene?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Inspect an active scene handle (returns lightweight scene metadata or custom scene proxy) |
| `ark.scenes.current` | `() -> ArkActiveScene?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Inspect the currently active top scene (returns scene info table or custom scene proxy) |
| `ark.scenes.list` | `() -> ArkActiveScene[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | List active primary and custom scenes |
| `ark.scenes.register_type` | `(local_name: string, spec: ArkSceneTypeSpec) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a mod-owned custom scene type |
| `ark.scenes.unregister_type` | `(type_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Unregister a mod-owned custom scene type |
| `ark.scenes.list_types` | `() -> ArkSceneTypeInfo[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | List all registered custom scene types |
| `ark.scenes.open` | `(type_id: string, params?: any, mode_or_opts?: 'push' \| 'replace' \| ArkSceneOpenOptions) -> table?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Instantiate and present a custom scene (direct or wrapped in vanilla TransitionShutter) |
| `ark.scenes.open_native` | `(scene_name: 'MainMenuScene'\|'SongSelectScene'\|'StartScene', opts?: ArkNativeSceneOpenOptions) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Transition to a native Arcaea scene (MainMenuScene, SongSelectScene, or StartScene) directly or via vanilla TransitionShutter |
| `ark.scenes.close` | `(scene_or_root?: ArkActiveScene \| integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Dismiss an active custom scene |
| `ark.scenes.return_to_start` | `(purge_caches?: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkRuntimeServicesAPI.lifecycle_return_to_start_scene` | Safely transition to StartScene via verified Director::replaceScene |
| `ark.scenes.purge_caches` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkRuntimeServicesAPI.lifecycle_purge_caches` | Purge FileUtils VFS path cache and unused Cocos2d-x GPU textures |
| `ark.scenes.snapshot` | `() -> ArkSceneState?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkSceneAPI.get_current_scene` | - |
| `ark.scenes.is_ready` | `() -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkSceneAPI.is_scene_ready` | - |
| `ark.scenes.is_interactive` | `() -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkSceneAPI.is_scene_interactive` | - |
| `ark.scenes.generation` | `(root?: integer) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkSceneAPI.get_scene_generation` | - |
| `ark.scenes.on_ready` | `(cb: ArkSceneStateListener) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkSceneAPI.subscribe_scene_ready` | - |
| `ark.scenes.on_transition_begin` | `(cb: ArkSceneStateListener) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkSceneAPI.subscribe_transition_begin` | - |
| `ark.scenes.on_transition_end` | `(cb: ArkSceneStateListener) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkSceneAPI.subscribe_transition_end` | - |
| `ark.scenes.on_interactivity_changed` | `(cb: ArkSceneStateListener) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkSceneAPI.subscribe_interactivity_changed` | - |
| `ark.scenes.on_mount_lost` | `(cb: ArkSceneStateListener) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkSceneAPI.subscribe_mount_lost` | - |
| `ark.scenes.unsubscribe` | `(token: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkSceneAPI.unsubscribe` | - |
| `ark.scenes.resolve_mount` | `(slot: 'home'\|'song_select'\|'pause'\|'hud'\|'results') -> ArkBorrowedMount?, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkSceneAPI.resolve_mount` | - |
| `ark.scenes.release_mount` | `(token: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkSceneAPI.release_mount` | - |
| `ark.scenes.is_transitioning` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | True while a native TransitionShutter, Director scene swap, or mod-owned custom transition lock is active |
| `ark.scenes.transition_state` | `() -> ArkNativeTransitionState` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Inspect the kernel single-flight scene transition FSM (active, phase, from_scene, to_scene, used_shutter, redirected, custom_owned) |
| `ark.scenes.begin_custom_transition` | `(to_scene?: string) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Acquire the single-flight transition lock for a mod-drawn Cocos/shader/WebView transition (auto-released on mod unload or watchdog) |
| `ark.scenes.end_custom_transition` | `(token?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Release a custom transition lock previously acquired by begin_custom_transition |
| `ark.scenes.on_transition_midpoint` | `(cb: ArkSceneStateListener) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Subscribe to the closed-door midpoint of a native TransitionShutter (after outgoing scene exit, before doors open) |
| `ark.scenes.overlay_root` | `() -> ArkNode?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Return the persistent cross-scene Cocos overlay root (Director::_notificationNode) that survives Director::replaceScene for custom Cocos/shader transitions |
| `ark.scenes.capabilities` | `() -> ArkSceneTransitionCapabilities` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Query which native scene factories, vanilla shutters, return route redirection, and overlay primitives are available on this game binary |
| `ark.scenes.role` | `(scene_name: string) -> ArkSceneRole` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Classify a scene or layer name as 'main', 'overlay' (e.g. PauseLayer), or 'embedded' (e.g. TopBar) |
| `ark.scenes.set_return_route` | `(spec: ArkReturnRouteSpec) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a declarative kernel return route rule that redirects Director::replaceScene (e.g. intercepting SongSelectScene on GameScene/ResultsScene exit) |
| `ark.scenes.clear_return_route` | `(route_id?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Clear one return route owned by the calling mod, or all of its routes when route_id is omitted |
| `ark.scenes.get_return_routes` | `(all?: boolean) -> ArkReturnRouteInfo[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | List active return routes owned by the calling mod (or all mods when all is true) |

---

## `ark.registry`

Typed descriptor registry, HostProfile, and API metadata introspection *（引入版本：`0.2`，所属契约域：`core`，共 11 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.registry.register` | `(kind: string, id: string, spec?: ArkDescriptorInput) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a typed descriptor owned by the calling mod. |
| `ark.registry.unregister` | `(kind: string, id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Unregister a descriptor owned by the calling mod. |
| `ark.registry.get` | `(kind: string, id: string) -> ArkTypeDescriptor?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Look up a registered descriptor by kind and id. |
| `ark.registry.describe` | `(kind: string, id: string) -> ArkTypeDescriptor?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Alias for ark.registry.get. |
| `ark.registry.has` | `(kind: string, id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return true if a descriptor with the given kind and id exists. |
| `ark.registry.list` | `(kind?: string) -> ArkTypeDescriptor[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | List all registered descriptors, optionally filtered by kind. |
| `ark.registry.kinds` | `() -> string[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | List all descriptor kinds currently registered. |
| `ark.registry.host_profile` | `() -> ArkHostProfile` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return host diagnostics, binding_profile_id/source, binding_coverage_ratio, active capabilities, degraded_capabilities, degraded_modules, and per-module module_capabilities |
| `ark.registry.api_metadata` | `(namespace?: string, stability?: string) -> ArkApiMetadataEntry[]?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | List declarative Lua API binding metadata entries (filterable by namespace and stability tier) |
| `ark.registry.resource_budget` | `() -> ArkResourceBudgetSnapshot` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `any` | - | Read-only snapshot of tiered per-instance and global resource budgets, peak usage, rejections, throttling posture, and native heap boundary disclosure (ADR-003 experimental). |
| `ark.registry.diagnostics_snapshot` | `(opts?: ArkDiagnosticsSnapshotOptions) -> ArkHostDiagnosticsSnapshot` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `any` | `ArkRuntimeServicesAPI.diagnostics_get_snapshot_json` | Read-only bounded redacted unified host diagnostic snapshot aggregating instances, async requests, scene/run state, catalog revisions, capability statuses, exclusive resource owners, and tiered budgets (ADR-003 experimental). |

---

## `ark.hooks`

Observer, modifier, and exclusive replacement hook arbitration *（引入版本：`0.2`，所属契约域：`core`，共 10 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.hooks.list_points` | `() -> ArkHookPointStatus[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | List all registered hook arbitration points and their active claims. |
| `ark.hooks.describe` | `(point_id: string) -> ArkHookPointStatus?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Describe a single hook arbitration point by id. |
| `ark.hooks.active_claim` | `(point_id: string) -> ArkHookActiveClaim?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return the active exclusive replacement claim on a hook point, if any. |
| `ark.hooks.observe` | `(point_id: string, callback: ArkHookObserverCallback, priority?: integer) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a read-only observer callback on a hook point. |
| `ark.hooks.modify` | `(point_id: string, callback: ArkHookModifierCallback, priority?: integer) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Register a payload modifier callback on a hook point. |
| `ark.hooks.claim_replace` | `(point_id: string, callback: ArkHookReplaceCallback, opts?: ArkHookClaimOptions) -> ArkHookClaimResult` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Claim exclusive replacement ownership for a hook point. |
| `ark.hooks.release` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Release a previously registered observer, modifier, or replacement hook handle. |
| `ark.hooks.dispatch_observers` | `(point_id: string, payload?: ArkHookPayload) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Dispatch all observers registered on a hook point and return invocation count. |
| `ark.hooks.run_modifiers` | `(point_id: string, payload?: ArkHookPayload) -> ArkHookPayload, integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Run modifier callbacks on a payload and return the transformed payload and modifier count. |
| `ark.hooks.invoke_replacement` | `(point_id: string, payload?: ArkHookPayload) -> boolean, ArkHookPayload` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Invoke the active exclusive replacement handler on a hook point. |

---

## `ark.dispatch`

Synchronous JSON request and response between Mods *（引入版本：`2.1`，所属契约域：`core`，共 2 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.dispatch.register` | `(channel: string, handler: ArkDispatchHandler, opts?: ArkDispatchOptions) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkDispatchAPI.register_handler` | - |
| `ark.dispatch.call` | `(channel: string, payload: any, opts?: ArkDispatchOptions) -> any, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkDispatchAPI.call` | - |

---

## `ark.reflect`

Whitelist-driven controlled engine reflection (ark.reflect). Read-only inspection requires engine_reflect; field writes, mutating calls, and virtual method hooks strictly require ARK_SANDBOX_OFFLINE + NOT SAVED + OnlineSyncIsolator isolation. *（引入版本：`2.2`，所属契约域：`reflect`，共 5 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.reflect.classes` | `() -> string[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `engine_reflect` | `any` | - | List all compile-time whitelisted engine classes available for reflection (security-sensitive classes are omitted at compile time) |
| `ark.reflect.describe` | `(class_name: string) -> table?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `engine_reflect` | `any` | - | Inspect whitelisted reflection metadata (fields, methods, access tiers, base chain) for a class by C++ or RTTI name |
| `ark.reflect.wrap` | `(handle: integer, expected_class?: string) -> userdata?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `engine_reflect` | `main_gl` | - | Wrap a live generation-checked node handle into a managed ReflectRef userdata (zero raw pointer exposure; exposes :is_valid, :class_name, :rtti, :get, :set, :call) |
| `ark.reflect.hook_vmethod` | `(target: userdata\|integer, method_name: string, opts_or_cb: table\|function, cb?: function) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `engine_reflect` | `main_gl` | - | Install a Shadow VTable hook on a whitelisted virtual method in Offline Sandbox (latches NOT SAVED, hard-blocks *.lowiro.com, auto-restores vptr on mod unload) |
| `ark.reflect.unhook` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `engine_reflect` | `main_gl` | - | Remove a previously installed ark.reflect.hook_vmethod hook owned by the calling mod and restore the original vtable when no hooks remain |

---

## `ark.json`

Safe bounded JSON encoder and decoder *（引入版本：`0.6`，所属契约域：`core`，共 3 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.json.decode` | `(json_text: string) -> any, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Parse a JSON string (up to 16 MiB) into Lua values |
| `ark.json.decode_lenient` | `(json_text: string, opts?: table) -> any, table\|string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Parse a JSON string (up to 16 MiB) tolerating BOM, C/JS comments, trailing commas, and optional array item salvaging |
| `ark.json.encode` | `(value: any) -> string?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Serialize a JSON-compatible Lua value to a JSON string |

---

## `ark.wasm`

Call a metered export in this Mod's WebAssembly instance with an optional binary payload *（引入版本：`2.5`，所属契约域：`core`，共 1 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.wasm.call` | `(export: string, payload?: string, ...: integer) -> integer?, string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | - |

