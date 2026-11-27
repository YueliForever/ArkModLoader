# 统一领域事件目录

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成。当前共定义 **23 个领域事件**。

ArkModLoader 使用 `TypedEventBus` 与 `CAbiEventProjection`（ModBus 二进制事件通道）在 C++ 运行时模块、独立原生扩展与 Lua 5.4 Mod 之间分发事件。

## 频率分类说明

- `frame_hot`：每帧触发（60–120fps），运行于 `main_gl` 线程，回调务必极简且避免大量临时分配。
- `high`：高频玩法事件（如每次音符判定、异常更新），运行于 `main_gl` 线程。
- `lifecycle`：低频生命周期事件（场景切换、沙箱变化、Mod 卸载、谱面就绪等）。

## 全量事件一览表

| 事件 ID | 契约域 | 频率 | 线程 | C++ 类型 | C ModBus 结构体 / 主题 | Lua 钩子 | 说明 |
| :--- | :---: | :---: | :---: | :--- | :--- | :--- | :--- |
| `pre_frame` | `core` | `frame_hot` | `main_gl` | `PreFrameEvent` | - | - | Fired at the start of every Cocos2d-x director frame before main-thread drain and module ticks |
| `post_frame` | `core` | `frame_hot` | `main_gl` | `PostFrameEvent` | - | - | Fired at the end of every Cocos2d-x director frame after module, Lua, and native frame ticks |
| `gl_ready` | `core` | `lifecycle` | `main_gl` | - | - | `ark.events.on_gl_ready` | Fired once when the Cocos2d-x OpenGL / AppDelegate context finishes launching |
| `scene_pre_init` | `core` | `lifecycle` | `main_gl` | `ScenePreInitEvent` | - | - | Fired right before a tracked native scene finishes initialization |
| `scene_init` | `core` | `lifecycle` | `main_gl` | `SceneInitEvent` | - | `ark.events.on_scene_init` | Fired after a tracked native scene completes init() |
| `scene_enter` | `core` | `lifecycle` | `main_gl` | `SceneEnterEvent` | - | `ark.events.on_scene_enter` | Fired when a tracked native scene enters onEnter() |
| `post_scene_enter` | `core` | `lifecycle` | `main_gl` | `PostSceneEnterEvent` | - | - | Fired after core modules finish handling SceneEnterEvent |
| `scene_exit_pre` | `core` | `lifecycle` | `main_gl` | `SceneExitPreEvent` | - | - | Fired right before a tracked native scene tears down onExit() |
| `scene_exit` | `core` | `lifecycle` | `main_gl` | `SceneExitEvent` | - | `ark.events.on_scene_exit` | Fired when a tracked native scene exits onExit() |
| `frame_tick` | `core` | `frame_hot` | `main_gl` | `FrameTickEvent` | - | `ark.events.on_frame` | Per-frame 60-120fps update callback delivered over TypedEventBus to runtime modules, Lua mods, and C-ABI frame subscribers |
| `sandbox_changed` | `core` | `lifecycle` | `any` | `SandboxChangedEvent` | `ArkSandboxChangedEvent` (`ARK_EVENT_TOPIC_SANDBOX_CHANGED`) | - | Broadcast over TypedEventBus and ModBus binary channel when Offline Sandbox mode changes |
| `network_mode_changed` | `core` | `lifecycle` | `any` | `NetworkModeChangedEvent` | - | - | Broadcast over TypedEventBus when ArkNetworkMode switches between Official, Community, and Offline |
| `mod_unloaded` | `core` | `lifecycle` | `main_gl` | `ModUnloadEvent` | `ArkModUnloadedEvent` (`ARK_EVENT_TOPIC_MOD_UNLOADED`) | - | Broadcast over TypedEventBus (reverse topological priority) and ModBus binary channel when a mod is unloaded or hot-reloaded |
| `gameplay_active_enter` | `gameplay` | `lifecycle` | `main_gl` | - | `ArkGameplayActiveSceneEvent` (`ARK_GAMEPLAY_TOPIC_ACTIVE_ENTER`) | - | Broadcast over ModBus binary channel when an active GameScene enters |
| `gameplay_active_exit` | `gameplay` | `lifecycle` | `main_gl` | - | `ArkGameplayActiveSceneEvent` (`ARK_GAMEPLAY_TOPIC_ACTIVE_EXIT`) | - | Broadcast over ModBus binary channel when an active GameScene exits |
| `chart_ready` | `gameplay` | `lifecycle` | `main_gl` | `ChartReadyEvent` | `ArkGameplayChartReadyEvent` (`ARK_GAMEPLAY_TOPIC_CHART_READY`) | - | Fired when a gameplay chart finishes loading and compiling |
| `gameplay_frame` | `gameplay` | `frame_hot` | `main_gl` | `GameplayFrameEvent` | `ArkGameplayFrameEvent` (`ARK_GAMEPLAY_TOPIC_FRAME`) | - | Per-frame live gameplay snapshot broadcast during active play |
| `note_judged` | `gameplay` | `high` | `main_gl` | `NoteJudgedBusEvent` | `ArkGameplayNoteJudgedEvent` (`ARK_GAMEPLAY_TOPIC_NOTE_JUDGED`) | `ark.events.on_note_judged` | Fired on every settled note judgement with timing delta and telemetry |
| `touch_sample` | `gameplay` | `frame_hot` | `main_gl` | `TouchSampleEvent` | `ArkGameplayTouchSampleEvent` (`ARK_GAMEPLAY_TOPIC_TOUCH_SAMPLE`) | - | High-frequency track touch sample delivered during gameplay |
| `gameplay_exit` | `gameplay` | `lifecycle` | `main_gl` | `GameplayExitEvent` | `ArkGameplayExitEvent` (`ARK_GAMEPLAY_TOPIC_EXIT`) | - | Fired when exiting an active gameplay session with final snapshot and telemetry |
| `gameplay_settle` | `gameplay` | `lifecycle` | `main_gl` | `SettleGameplayEvent` | `ArkGameplaySettleEvent` (`ARK_GAMEPLAY_TOPIC_SETTLE`) | - | Fired to settle gameplay results (courses, replays, offline history) |
| `anomaly_event` | `gameplay` | `high` | `main_gl` | - | - | `ark.anomaly.on_event` | Vetoable SpecialScene anomaly update hook dispatched to Lua mods |
| `specialscene_action` | `gameplay` | `high` | `main_gl` | - | - | `ark.anomaly.on_specialscene_action` | Custom SpecialScene timeline action callback dispatched to Lua mods |

