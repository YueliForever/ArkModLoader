# ArkModLoaderDev AI 开发执行路线图（v1.3.2 → v3.0.0）

> **文档定位**：本文档面向后续参与本仓库迭代的 AI 编码代理（Coding Agents），提供按版本拆解的可执行工作包、兼容契约、目标文件清单、关键设计约束与自动化验收门禁。\
> **架构背景**：请参阅 [ARCHITECTURE_REVIEW_AND_GEODE_ROADMAP.md](ARCHITECTURE_REVIEW_AND_GEODE_ROADMAP.md) 与 [WORKSPACE_CODE_REVIEW.md](WORKSPACE_CODE_REVIEW.md)。\
> **当前基线**：`1.5.0-alpha`（已完成交付 `WP-1.3.2`、`WP-1.4.0` 与 `WP-1.5.0` 全量工作包；按需求保留 `ark.mod_manager` 现用字体不做字体瘦身）。

---

## 0. AI Agent 执行总则与不可妥协红线（修改代码前必读）

任何自动化修改均必须严格遵守以下四条硬红线（Hard Invariants）：

### 1. 非 Root / 非越狱手游系统边界
- **禁止**假设目标设备拥有 Root 权限、越狱环境或常驻 JIT。
- **禁止**在非越狱 iOS 上设计从可写目录（如 `Documents/`）通过 `dlopen` 加载外部 `.dylib` 的方案（参见 [ios_native_plugins.mm](../platforms/ios/ios_native_plugins.mm#L81-L97)）。
- **禁止**在运行时申请或修改同时具备 `PROT_WRITE | PROT_EXEC`（`RWX`）的内存页，也禁止把已冻结为 `R-X` 且承载活跃跳板的页面再次 `mprotect` 回可写。
- **不设计**任何中心化在线商店、账号体系或云端分发后端；聚焦于端侧架构解耦、触屏可用性与跨版本适配性。

### 2. 商业合规与官方服隔离红线
- **严禁**绕过官方付费曲包、搭档、剧情、体力、DRM 或 IAP 校验。
- **严禁**通过 VFS 或曲库接口修改、覆写或删除官方 `songs/songlist`、`songs/packlist` 与官方成绩库。
- 凡涉及时间轴控制、判定修改、倍速调整、通用引擎对象反射或任意虚表动态 Hook 的能力，**必须**强制门控于 `ARK_SANDBOX_OFFLINE`、自动锁存 `NOT SAVED`，并由 [online_sync_isolator.hpp](../runtime/sandbox_service/include/sandbox_service/online_sync_isolator.hpp) 硬阻断对 `*.lowiro.com` 的连接或成绩提交。

### 3. 单源生成物一致性协议（严禁手改 `generated/`）
- 修改任意 `runtime/**/module.yaml` 后，必须运行 `python tools/gen_module_topology.py`。
- 修改任意 `sdk/idl/*.yaml` 后，必须运行 `python tools/sdk_idl.py` 与 `python wiki/scripts/sync_api_docs.py`。
- 修改绑定定义、清单或统计相关文件后，按需运行 `tools/gen_binding_profile.py`、`tools/gen_binding_facts_snapshot.py`、`tools/pack_extension_manifests.py`、`tools/gen_repo_stats.py`、`tools/gen_api_binding_cost_graph.py`。
- 禁止直接手工修改任何 `**/generated/**` 目录或文件。

### 4. 标准验证门禁（Every PR Must Pass）
每次完成一个工作包（WP）后，必须执行并确认通过以下检查：
```powershell
python -B tools/audit_sdk_static.py
python -B tools/check_generated_artifacts.py
python -B -m unittest discover -s tools -p test_tools_suite.py
cmake --build --preset host-win64 --parallel 8
ctest --preset host-win64 --parallel 8 --output-on-failure
```
若改动涉及 `platforms/`、`core/` 或 `CMakeLists.txt` 构建拓扑，还必须验证 `android-arm64` 与 `ios-arm64-cross`（或 `ios-arm64`）编译以及 `python tools/patcher/ark_patcher.py verify-loader`。

---

## 1. 既有代码与 6 个 `examples/` Lua Mod 的兼容性策略矩阵

当前仓库包含 6 个已写好的示例 Lua Mod：
- [ark.arctap_sfx_patch](../examples/ark.arctap_sfx_patch/main.lua)
- [ark.custom_importer](../examples/ark.custom_importer/main.lua)
- [ark.practice](../examples/ark.practice/main.lua)
- [ark.theme.gemini_hakimi](../examples/ark.theme.gemini_hakimi/main.lua)
- [hitbox_visualizer_mod](../examples/hitbox_visualizer_mod/main.lua)
- [judgement_bar_mod](../examples/judgement_bar_mod/main.lua)

AI 代理在各版本迭代中必须遵守下表定义的兼容契约：

| 目标版本阶段 | 6 个 `examples/` Lua Mod 兼容性 | `BindingProfile` 逆向资产 | C-ABI 与内部扩展 |
| :--- | :--- | :--- | :--- |
| **`v1.3.2` → `v1.5.0`** | **100% 零改动向后兼容**。新增的声明式 `mod.json` `settings` 与原有 `ark.settings` / `ark.mod_settings` 命令式注册双轨共存；`ark.ui.add_pause_button` 等入口在底层透明接入 `AxisLayout` | 100% 兼容 Schema v2 | 严格遵循 C-ABI v2.0 append-only（仅表尾追加） |
| **`v2.0.0` → `v2.1.0`** | **100% 兼容**。外部 `ark.*` Lua 命名空间接口保持不变 | 提供无损转换脚本自动迁移至 Schema v3（全部现有符号/虚槽/偏移 100% 保留） | 允许在 `v2.0.0` 执行一次受控 C-ABI 收敛（v3.0），同仓同步更新 8 个 `extensions/*` |
| **`v2.2.0` → `v3.0.0`** | **默认保持老接口兼容（`ark_stdlib` 门面）**，同时在本仓内将 6 个 `examples/` 示范性迁移至新范式（声明式 `settings` + `AxisLayout` + `.plist` 图集），并保留 [test_legacy_mods.cpp](../tests/test_legacy_mods.cpp) 持续回归旧写法 | Schema v3 + `ArkBind` 单源驱动 | 瘦身冗余业务 C 表，保留核心机制表与 Wasm Host Imports |

---

## 2. 分版本详细开发路线（v1.3.2 → v3.0.0）

```mermaid
flowchart LR
    V132["v1.3.2<br/>可靠性止血 · 去 RWX · 单库聚合"] --> V140["v1.4.0<br/>主动逃生门 · node-ids · AxisLayout · SettingV3"]
    V140 --> V150["v1.5.0<br/>Patch-Time Auto-Adapt · 离线 ark CLI · 图集合批"]
    V150 --> V200["v2.0.0<br/>双端统一 AOT 静态桥接 · ArkBind DSL"]
    V200 --> V210["v2.1.0<br/>Shadow VTable · m_fields · Event v2"]
    V210 --> V220["v2.2.0<br/>薄机制内核 · 受控反射 · ark_stdlib"]
    V220 --> V250["v2.5.0–v3.0.0<br/>纯解释态 Wasm · Android 0400 DCL"]
```

---

### Milestone `v1.3.2`：可靠性止血、Android 去 RWX 加固与单二进制聚合
- **目标**：消除 [WORKSPACE_CODE_REVIEW.md](WORKSPACE_CODE_REVIEW.md) 中全部已知 P1/P2 数据损坏与异步调度缺陷；修复非 Root Android 的 Hook 内存安全隐患；新增面向非越狱 iOS 友好的单二进制聚合构建模式。
- **兼容性**：100% 兼容现有 Lua Mod、C-ABI v2.0 与 Schema v2 Profile。

#### 2026-12-02 交付状态（已并入 `1.4.0-alpha` 发布）

原计划 `WP-1.3.2`（A–E 全部 5 个工作包）与原计划 `WP-1.5.0`（A–B 全部 2 个工作包）已合并完成并以 **`1.4.0-alpha`** 发布；原 `WP-1.4.0`（主动 Safe Mode 逃生门、`ark.node-ids`、`AxisLayout`/`AnchorLayout`、声明式 Settings 与 21MB 字体瘦身）顺延至 **`v1.5.0`** 交付。

| 工作包 | 进度 |
| --- | --- |
| WP-1.3.2-A | 已完成并合入 `1.4.0-alpha`。`.gitattributes` 锁定 `third_party/{miniz,monocypher,lua54}` 为 `-text`，Windows/Linux SBOM 与 SDK 静态审计全量通过。 |
| WP-1.3.2-B | 已完成并合入 `1.4.0-alpha`。`Result<T, E>`、`ModStorageService` 损坏/未知版本保护与原子文件替换、单一幂等 `InstallTransaction`（v2 日志 + v1 安全兼容恢复）、启停/授权错误传播及 Replay 落盘重试与 `song_id`(256B)/`modifier_id`(128B) 上限统一全部就绪。 |
| WP-1.3.2-C | 已完成并合入 `1.4.0-alpha`。`MainThreadDispatcher` 代次取消与未绑定默认拒绝、`NetService`/`FmodAudioService` 有界预留完成槽、单一 `CapabilitySnapshot` 发布源、`process_image` `UNSUPPORTED` 契约及 `ArkPlatformBridge.java` Window 弱引用重建保护全部就绪。 |
| WP-1.3.2-D | 已完成并合入 `1.4.0-alpha`。`platforms/android/android_hal.cpp` 彻底消除全部 `RWX`（跳板页两阶段 `RW -> RX` 单向冻结，永不重改已冻结活跃跳板页）并补齐 `PF_R`/xOM 只读文件段映射；`audit_sdk_static.py` 强制门控 `platforms/` 零 RWX。 |
| WP-1.3.2-E | 已完成并合入 `1.4.0-alpha`。新增 `ARK_MONOLITHIC_BUNDLE`（iOS presets 默认 `ON`）、内置静态扩展注册表与 `macho_ipa.py` 单包自动跳过逻辑。 |
| WP-1.5.0-A（已并入 `1.4.0-alpha`） | 已完成并合入 `1.4.0-alpha`。`ark_patcher.py` / `macho_ipa.py` `--auto-adapt` 自动重定位与 iOS AOT 静态桥接同步注入 + C++ 运行时 `BindingProfileLoader` 捆绑 `ark_profiles/auto-*.profile.json` 加载。 |
| WP-1.5.0-B（已并入 `1.4.0-alpha`） | 已完成并合入 `1.4.0-alpha`。新增统一 `ark` CLI (`tools/ark_cli.py`)、纯 Python `.plist + .png` 图集打包器 (`tools/sprite_atlas.py`)、`mod.manifest.schema.json` `spritesheets` 契约、`<mod_id>/...` VFS 私有前缀与 `CocosBridge` 精灵帧自动预注册。 |

工作区审查第 12 项的搭档世界步数倍率尚无对应工作包，待确认该字段的公开契约后排期。

#### `WP-1.3.2-A`：供应链换行符锁定
- **涉及文件**：新增根目录 `.gitattributes`；验证脚本 [validate_schemas.py](../tools/validate_schemas.py)。
- **实现要求**：
  - 在 `.gitattributes` 中对 `third_party/miniz/**`、`third_party/monocypher/**`、`third_party/lua54/**` 设置 `-text`（或锁定为仓库原始行尾字节），防止 Windows Git `core.autocrlf=true` 检出将 LF 转为 CRLF。
  - 在 Windows 启用换行转换的新检出环境下确认 `validate_schemas.py --check` 与 `audit_sdk_static.py` 对 `third_party/SBOM.json` 全量通过，同时用临时篡改字节样本确认真实校验失败仍会被拒绝。

#### `WP-1.3.2-B`：引入 `ark::Result<T, Error>` 与修复事务/存储落盘缺陷
- **涉及文件**：
  - 新增 `core/include/ark/core/result.hpp`
  - 修改 [hot_reload_manager.cpp](../runtime/mod_discovery/hot_reload_manager.cpp#L205-L250)
  - 修改 [mod_storage_service.cpp](../runtime/storage_service/mod_storage_service.cpp#L77-L110) 与 [atomic_document_store.cpp](../runtime/data/atomic_document_store.cpp)
  - 修改 [extensions/replay/plugin.cpp](../extensions/replay/plugin.cpp)
- **实现要求**：
  1. **定义 `[[nodiscard]] ark::core::Result<T, E>`**：提供标准错误码枚举（`IoError`, `UnsupportedSchema`, `CorruptCrc`, `InvalidArg`, `QueueFull`, `Unavailable`）与错误上下文文本，淘汰静默忽略持久化结果的 `void` 写盘方法。
  2. **抽取单一幂等 `InstallTransaction`**：
     - 合并 `hot_reload_manager.cpp` 中的单目录导入、归档批量导入与启动恢复 `recover_interrupted_installs` 状态机；
     - 在首个 `rename` 动作前持久化每个成员的 `existed_before`、`orig_dir`、`dst_dir`、`staged_dir`、`backup_dir`；恢复阶段依据 `existed_before` 决定是否删除或还原，避免备份迁回后再次中断时误删用户原有 Mod；
     - 检查 `committed` 标记写入及启停/授权设置落盘返回值，失败时向 `ark.manager` 明确传播错误并保留可重试状态。
  3. **修复 `ModStorageService` 数据覆盖漏洞**：
     - 在 `ensure_loaded_locked` 中先校验 `load_versioned_document` 返回状态，仅在确认文件不存在（`NotFound`）时初始化空桶；遇到 `UnsupportedSchema`、`CorruptCrc` 或读取错误时记录 `load_failed = true`，向上层返回失败并阻断普通 `save` 与退出自动落盘覆盖原文件；
     - `write_file` 统一复用 `data::atomic_write_file`（使用同目录唯一临时文件并检查替换结果），禁止复用同一 `std::error_code` 删除临时文件掩盖复制失败。
  4. **修复 `Replay` 落盘与字符串上限不一致**：
     - `stop_recording(true)` 必须确认 `save_replay` 提交成功后才更新持久 PB 索引，失败时允许从内存缓存重试；
     - 统一录制入口、二进制写入器与读取器的 `song_id`（256B）和 `modifier_id`（128B）校验上限，超限在开始录制时即显式报错。

#### `WP-1.3.2-C`：`MainThreadDispatcher` 代次取消、队列拥塞保底与跨模块视图收拢
- **涉及文件**：
  - [main_thread_dispatcher.hpp](../runtime/host/base/include/host/main_thread_dispatcher.hpp) & [main_thread_dispatcher.cpp](../runtime/host/main_thread_dispatcher.cpp#L180-L230)
  - [net_service.cpp](../runtime/net_service/net_service.cpp) & [fmod_audio_service.cpp](../runtime/audio_service/fmod_audio_service.cpp)
  - [first_party_extension_loader.cpp](../runtime/host/first_party_extension_loader.cpp) & [registry_service.cpp](../runtime/registry_service/registry_service.cpp)
  - [platform_bridge_service.cpp](../runtime/platform_bridge/platform_bridge_service.cpp)
  - [ArkPlatformBridge.java](../platforms/android/java/org/arkmodloader/bridge/ArkPlatformBridge.java)
- **实现要求**：
  1. **代次感知任务调度**：为每次 Mod 加载/重载分配单调递增 `ModGenerationId`；`drain()` 不再盲目跑完整批局部数组，而是每次执行 `task.fn()` 前锁外原子检查 `task.cancelled` 与所属 Mod 的当前活跃代次，确保同帧卸载 Mod 后同批次后续待执行回调 **0 次执行**。区分生产环境与单测注入，禁止 `post_and_wait` 在首次绑定 GL 主线程前在调用线程直接执行。
  2. **队列满完成事件保底**：`NetService` 与 `FmodAudioService` 在 `dispatcher->post(...) == 0` 时保留有界待交付终态列表，在下一帧 `drain` 窗口重新投递，防止网络或波形异步回调永久丢失。
  3. **单一 `CapabilitySnapshot` 发布源**：由宿主统一合成平台能力、模块能力与派生能力（如 `world_play`）并原子发布给摘要、`HostProfile` 与查询接口，避免三处拷贝失步。
  4. **修补平台后备契约与 Android Window 重建**：`PlatformBridgeService::process_image` 在缺少真实编解码后端时显式返回 `UNSUPPORTED` 错误（严禁填充纯色 PNG 冒充缩放结果）；`ArkPlatformBridge.java` 改用当前 `Window` 及其 `Callback` 实例追踪代理状态，修复 `Activity` 重建后丢失按键/弹层触摸拦截的问题。
- **避坑提示**：核对 [live_catalog_service.cpp](../runtime/chart_service/live_catalog_service.cpp) 中 `post_and_wait` 的栈引用捕获，若引入异步拒绝路径必须同步调整相关结果所有权。

#### `WP-1.3.2-D`：Android Hook 后端去 `RWX` 与 xOM 防护
- **涉及文件**：[android_hal.cpp](../platforms/android/android_hal.cpp#L195-L253) & [android_hal.cpp](../platforms/android/android_hal.cpp#L481-L529)
- **实现要求**：
  - **彻底消除 `PROT_READ | PROT_WRITE | PROT_EXEC`**：跳板槽分配拆分为两阶段——新匿名页以 `PROT_READ | PROT_WRITE` 写入完整跳板字节并 `__builtin___clear_cache`，再单向 `mprotect` 为 `PROT_READ | PROT_EXEC` 冻结；后续新增 Hook 槽不得改写已冻结的活跃 `RX` 跳板页（可按单槽预占或只对尚未激活的页写入后再激活，内联链头指针 `head_slot` 始终留在独立 `RW` 堆/数据页）。
  - **xOM 防护**：在 `AndroidElfBinaryImage` 解析 `PT_LOAD` 时记录 `PF_R` 可读标志；`read_bytes` / 序言校验遇到无 `PF_R` 的仅执行段时，优先尝试从 APK 内原始 `libcocos2dcpp.so` 只读映射读取原始字节，而非直接裸指针 `memcpy` 触发 `SEGV_ACCERR`。

#### `WP-1.3.2-E`：单二进制静态聚合构建模式（`-DARK_MONOLITHIC_BUNDLE=ON`）
- **涉及文件**：[CMakeLists.txt](../CMakeLists.txt)、[first_party_extension_loader.cpp](../runtime/host/first_party_extension_loader.cpp)、[ios_native_plugins.mm](../platforms/ios/ios_native_plugins.mm)、[android_native_plugins.cpp](../platforms/android/android_native_plugins.cpp)、[macho_ipa.py](../tools/patcher/macho_ipa.py)、[CMakePresets.json](../CMakePresets.json)。
- **实现要求**：
  - 源码层与头文件检查**维持零变动**：8 个 `extensions/*` 依然只允许 `#include "sdk/c_api/*.h"` 与 `"sdk/cpp/ark_sdk.hpp"`（保留 `audit_sdk_static.py` 强制隔离）。
  - 在构建期新增选项 `ARK_MONOLITHIC_BUNDLE`（iOS presets 默认 `ON`，Android 可选 `ON`/`OFF`）：开启时，通过编译宏将各扩展的 3 个导出函数重命名为内部唯一符号（如 `ark_ext_<name>_min_api_version`、`ark_ext_<name>_init`、`ark_ext_<name>_shutdown`），以静态库形式链接进 `libarkloader` 的内置扩展注册表；运行时仍受 `Safe Mode` 与管理器内第一方扩展启停/显示开关控制。
  - 更新 `macho_ipa.py`：若检测到单包模式（仅存在 `libarkloader.dylib`），自动跳过额外 8 个 `.dylib` 校验与拷贝，仅向 `Frameworks/` 注入单一 `libarkloader.dylib`。

---

### Milestone `v1.5.0`（原规划 `v1.4.0`，已于 `1.5.0-alpha` 交付）：触屏可用性升级、`ark.node-ids` + 自动布局与声明式 Settings
- **目标**：补齐非 Root/非越狱手机端自救逃生、流式 UI 防重叠、异形屏适配与声明式配置体验。
- **兼容性**：100% 兼容既有 6 个 `examples/` Lua Mod。

#### 2026-12-02 交付状态（已作为 `1.5.0-alpha` 发布）

| 工作包 | 进度 |
| --- | --- |
| WP-1.4.0-A | 已完成并合入 `1.5.0-alpha`。Android/iOS 原生视图层 3 秒逃生手势与三操作急救弹层、`CrashGuard` 一次性 `force_safe_mode.flag` / `disable_recent_mod.flag`、iOS `CFBundleDocumentTypes` + `Inbox/` 与 Android `ACTION_SEND`/`ACTION_VIEW` 文件流转、`SecureZipWriter` 整机备份/恢复与诊断日志导出全部就绪。 |
| WP-1.4.0-B | 已完成并合入 `1.5.0-alpha`。`UiTreeService` 语义 ID 注入（覆盖 6 大核心场景与 `.csb`）、`ArkUiTreeAPI` v1.3、`ark.ui.{get_by_id,set_node_id,get_node_id,list_node_ids,hit_test_node}` 与内置管理器跨场景实时 Node Inspector 浮窗全部就绪。 |
| WP-1.4.0-C | 已完成并合入 `1.5.0-alpha`。新增 `LayoutEngine`（`AxisLayout` 含幂等 `auto_scale` + `AnchorLayout`）、`ArkPlatformBridgeAPI` v1.4 `get_safe_area_insets`（Android `DisplayCutout` / iOS `UIWindow.safeAreaInsets`）、`ark:main-menu/bottom-actions` 共享容器与暂停按钮弹性排布，并补充多 Mod 零重叠 CTest 回归。 |
| WP-1.4.0-D | 已完成并合入 `1.5.0-alpha`（**字体瘦身项按决策跳过**）。完成 `mod.manifest.schema.json` 声明式 `settings`（7 类控件 + `requires_restart`）与 SemVer `incompatibilities` 互斥拦截、统一 `SettingsRegistry` 支持禁用态 Mod 提前预配置，以及每 Mod 沙盒化 `require()` 与 `ark.mod_manager` 6 模块拆分；因高版本游戏字体不全且需维持统一字体风格，保留现用 `L2-Regular.ttf` / `L2-Semibold.ttf`。 |

#### `WP-1.4.0-A`：原生视图层主动 Safe Mode 逃生门与本地流转/备份
- **涉及文件**：[ios_platform_bridge.mm](../platforms/ios/ios_platform_bridge.mm)、[ArkPlatformBridge.java](../platforms/android/java/org/arkmodloader/bridge/ArkPlatformBridge.java)、[runtime_host.cpp](../runtime/host/runtime_host.cpp)、[ark.mod_manager/main.lua](../mods_builtin/ark.mod_manager/main.lua)。
- **实现要求**：
  - 在原生平台窗口/Root View 层（不依赖 Cocos2d-x `Director` 或 Lua 引擎存活）注入启动期前 3 秒手势监听器（三指长按 1.2 秒，或左上角安全区内快速 5 连击）：触发后立即弹出系统原生 `UIAlertController` / `AlertDialog`，提供三个原子操作：**“本次以安全模式重启”、“禁用最近安装/修改的 Mod 并重启”、“导出崩溃与启动日志”**。
  - 完善 iOS `CFBundleDocumentTypes`（`.amod`/`.zip` 系统“用 Arcaea 打开”直投 `import/`）与 Android `Intent` 文件接收；在内置管理器增加**“一键打包备份/恢复全部 Mod、启用状态与存档数据”**，便于 iOS 7 天续签或覆盖重装迁移。

#### `WP-1.4.0-B`：`ark.node-ids` 标准语义节点标识层 + 场景树 Inspector
- **涉及文件**：[ui_tree_service.hpp](../runtime/ui_service/ui_bridge/include/ui_service/ui_tree_service.hpp)、[ui_tree_service.cpp](../runtime/ui_service/ui_tree_service.cpp)、[scene_lifecycle_service.cpp](../runtime/ui_service/scene_lifecycle_service.cpp)、[sdk/idl/ui_tree.yaml](../sdk/idl/ui_tree.yaml)。
- **实现要求**：
  - 建立场景/CSB 语义 ID 规则表，在 `MainMenuScene`、`TopBar`、`SongSelectScene`、`PauseLayer`、`SettingsLayerV2`、`NormalGameResultScene` 初始化与关键 `.csb` 加载后，自动为无名核心容器注入稳定语义名称（例如 `"ark:top-bar/right-actions"`、`"ark:pause/button-column"`、`"ark:song-select/info-panel"`），并在多版本 Profile 下通过字段偏移或特征路径做冗余定位。
  - 暴露 `ark.ui.get_by_id(id)` / `ark.ui.set_node_id(node, id)` 至 IDL；在内置管理器调试菜单新增可视化节点树 Inspector 开关，点击屏幕元素即可实时查看 `node_id`、RTTI 类名与包围盒。

#### `WP-1.4.0-C`：Cocos2d-x `AxisLayout` / `AnchorLayout` + 异形屏 `Safe Area`
- **涉及文件**：
  - 新增 `runtime/ui_service/ui_bridge/include/ui_service/layout_engine.hpp` 与 `runtime/ui_service/layout_engine.cpp`
  - 修改 [ui_tree_service.cpp](../runtime/ui_service/ui_tree_service.cpp)、[cocos_bridge.cpp](../runtime/ui_service/cocos_bridge.cpp)、[ios_platform_bridge.mm](../platforms/ios/ios_platform_bridge.mm)、[ArkPlatformBridge.java](../platforms/android/java/org/arkmodloader/bridge/ArkPlatformBridge.java)
  - 修改 [sdk/idl/ui_tree.yaml](../sdk/idl/ui_tree.yaml) 与 [sdk/idl/platform_bridge.yaml](../sdk/idl/platform_bridge.yaml)
- **实现要求**：
  - 实现轻量排版器：`AxisLayout`（水平/垂直主轴、主副轴对齐、固定间距 `gap`、边界自动缩放 `auto_scale`、可选自动换行 `auto_grow`）与 `AnchorLayout`（9 宫格相对锚点 + 边距偏移），并在节点增删子项或手动调用 `update_layout(container)` 时按 Cocos2d-x `Node` 虚表自动更新坐标与缩放。
  - 暴露 `ark.platform.get_safe_area_insets()`（Android 读取 `DisplayCutout`，iOS 读取 `UIWindow.safeAreaInsets`，宿主机测试可注入模拟值）。
  - 将内置 `ark.mod_manager` 主菜单入口按钮与 `ark.ui.add_pause_button` 迁移挂载至对应 `ark.node-ids` 共享布局容器，增加多 Mod 同时向同一容器插入按钮零重叠的 CTest 回归。

#### `WP-1.4.0-D`：声明式 `mod.json` Settings（对标 `SettingV3`）、`incompatibilities` 与 21MB 字体瘦身
- **涉及文件**：[mod.manifest.schema.json](../schemas/mod.manifest.schema.json)、[manifest.cpp](../core/src/manifest.cpp)、[mod_scanner.cpp](../runtime/mod_discovery/mod_scanner.cpp)、[settings_registry.hpp](../runtime/storage_service/include/storage_service/settings_registry.hpp)、[settings_registry.cpp](../runtime/storage_service/settings_registry.cpp)、[ui_font_fallback.hpp](../runtime/ui_service/ui_bridge/include/ui_service/ui_font_fallback.hpp)、[ark.mod_manager/main.lua](../mods_builtin/ark.mod_manager/main.lua)。
- **实现要求**：
  - 扩展 `mod.manifest.schema.json`：新增 `settings`（支持 `bool`/`toggle`、`int`/`float` slider、`string`、`enum`/`choice`、`file`、`title`/`header` 分组、默认值、范围校验与 `requires_restart` 提示）与 `incompatibilities`（互斥 Mod ID 与 SemVer 范围，存在已启用互斥项时阻止加载并给出明确冲突提示）。
  - 重构 `SettingsRegistry`：合并冗余的全局与 Mod 双轨存储结构，在扫描阶段即解析 `mod.json.settings` 注册配置项（使未启用/禁用态 Mod 也能在管理器中查看并预配置参数），同时保留原有 `ark.mod_settings.*` / `ark.settings.*` 命令式接口向后兼容。
  - 删除 `mods_builtin/ark.mod_manager/assets/Fonts/` 下的 21.1 MB 双 TTF 字体文件，改由 `ui_font_fallback.hpp` 自动选择游戏内嵌字体或平台系统 CJK 字体，将 `ark.mod_manager` 面板改为结合 `AxisLayout` 与 `get_safe_area_insets()` 自适应宽屏/全面屏。

---

### Milestone `v1.4.0`（原规划 `v1.5.0`，已与 `WP-1.3.2` 合并提前交付）：打包即自适应（`--auto-adapt`）、统一离线 `ark` CLI 与图集合批
- **目标**：打通未知新游戏版本的打包期自动适配闭环（含非越狱 iOS 静态桥接同步注入），降低重资产主题 Mod 在移动端引发的纹理峰值内存。
- **兼容性**：100% 兼容既有 Lua Mod 与 C-ABI v2.0。

#### `WP-1.5.0-A`：将自动版本重定位合入 `ark_patcher`（`--auto-adapt`）
- **涉及文件**：[upgrade_game_version.py](../tools/upgrade_game_version.py)、[ark_patcher.py](../tools/patcher/ark_patcher.py)、[macho_ipa.py](../tools/patcher/macho_ipa.py)、[binding_profile.cpp](../core/src/binding_profile.cpp)。
- **实现要求**：
  - 将 `upgrade_game_version.py` 的核心重定位引擎抽象为可复用 Python 模块，消除仅支持 CLI 文件落盘的耦合。
  - 在 `ark_patcher.py patch` 与 `patch-ipa` 新增 `--auto-adapt`（默认开启提示或自动回退）：当目标 `libcocos2dcpp.so` / `Arc-mobile` 的 Build-ID / `LC_UUID` 未命中内置 `bindings/profiles/` 时：
    1. 自动以同平台最近版本 Profile 为基线扫描 RTTI 虚表、恢复 `Node`/`Widget` 偏移与非虚函数指令指纹；
    2. 对高置信度唯一匹配项生成 `auto-<short_id>.profile.json` 并打包进 APK `assets/` 或 IPA `Frameworks/` 配套资源目录（或嵌入加载器配置目录），低置信度/歧义项强制标为 `"disabled": true`；
    3. **在 iOS `patch-ipa` 阶段直接消费该自动生成的 Profile 注入 `__ARK_TEXT` + `__ARK_DATA` 静态桥接段**，解决“外部 Profile 到了真机但缺少静态桩导致内联全灭”的断层。

#### `WP-1.5.0-B`：统一离线 `ark` CLI 与构建期 `.plist` 精灵图集合批
- **涉及文件**：新增 `tools/ark_cli.py`（并在 `pyproject.toml` 注册 console script）；修改 [amod_packager.py](../tools/amod_packager.py)、[vfs_hook_service.cpp](../runtime/vfs_service/vfs_hook_service.cpp)、[cocos_bridge.cpp](../runtime/ui_service/cocos_bridge.cpp)。
- **实现要求**：
  - 统一对外 CLI：`ark new [--lua | --cpp]`、`ark pack`、`ark verify`、`ark patch-apk`、`ark patch-ipa`、`ark upgrade-profile`、`ark dev`（整合现有 [ark_dev_cli.py](../tools/ipc_client/ark_dev_cli.py) 与 [ark_dap_adapter.py](../tools/ipc_client/ark_dap_adapter.py)）。
  - `ark pack` 资源优化管线：支持在 `mod.json` 中声明 `spritesheets`（或自动扫描私有小散图），构建期将其打包为 Cocos2d-x `.plist + .png` 图集；自动将 Mod 私有图片映射到 `<mod_id>/...` 虚拟路径前缀防止多 Mod 同名贴图冲突，并在加载器激活 Mod 时自动预注册精灵帧表。

---

### Milestone `v2.0.0`：双端统一 AOT 静态桥接 + `ArkBind` 声明式绑定编译链
- **目标**：消灭 `bindings/` 逾 200 KB 四重手写胶水代码，实现 Android 与 iOS 一致的离线 AOT 静态桥接底座。
- **兼容性**：提供 `BindingProfile` Schema v2 → v3 无损自动迁移工具；外部 Lua API 100% 兼容；若执行 C-ABI v3.0 收敛，同步迁移本仓 `extensions/*`。

#### `WP-2.0.0-A`：Android ELF 离线 AOT 静态桥接
- **涉及文件**：重构 [ios_static_bridge.hpp](../core/include/ark/core/ios_static_bridge.hpp) 为跨平台 `core/include/ark/core/aot_static_bridge.hpp`；修改 `tools/patcher/`、[android_hal.cpp](../platforms/android/android_hal.cpp)。
- **实现要求**：
  - 在 `ark_patcher.py patch` 中新增对 `libcocos2dcpp.so` 的离线 ELF 静态桥接注入（追加 `PT_LOAD` RX 跳板段与 RW 控制槽段），使 Android 端默认同样走 **零运行时代码页改写、纯 `__ARK_DATA` 原子指针切换**；保留运行时 `RX` 跳板模式仅作为未静态注入 APK 的降级回退。
  - 彻底解决 PC 模拟器（Houdini/NDK Translation）JIT 缓存失步及高版本 Android ROM 的动态改码限制。

#### `WP-2.0.0-B`：`ArkBind` DSL 编译器（跨版本动态偏移版 Broma）
- **涉及文件**：新增 `bindings/arkbind/*.arkbind`、`tools/arkbind_codegen.py`；重构或替换 [targets.hpp](../bindings/game/targets.hpp)、[node_abi.hpp](../bindings/cocos312/node_abi.hpp)、[resolved_bindings.hpp](../bindings/game/resolved_bindings.hpp)、[resolved_bindings.cpp](../bindings/game/resolved_bindings.cpp)、[cocos_views.hpp](../bindings/game/views/cocos_views.hpp)。
- **实现要求**：
  - 设计 `.arkbind` 声明语法（支持类继承、Android/iOS `libc++` 布局规则表达式、虚表槽索引、成员字段偏移、已核验非虚函数签名与静态桥接标记）。
  - 单源生成：① 宿主只读 `ResolvedBindings` 与 `BindingProfile` Schema v3 校验表；② 类型安全的跨端 C++ View / 代理类（统一导出至公共 SDK）；③ `STATIC_BRIDGE_INLINE_SYMBOLS` 与 `upgrade_game_version.py` 所需的声明元数据。
  - 提供迁移脚本把现有 `bindings/profiles/*.profile.json` 自动校验转换为新格式，确保既有符号与偏移零丢失。

---

### Milestone `v2.1.0`：Shadow VTable 通用动态挂钩、节点 `m_fields` 与 `Event v2`
- **目标**：消除固定容量编译期跳板槽限制，补齐实例级扩展存储与可拦截事件系统。

#### `WP-2.1.0-A`：Shadow VTable 通用动态挂钩引擎
- **涉及文件**：[hook_chain.hpp](../core/include/ark/core/hook_chain.hpp)、[native_hook_registry.hpp](../core/include/ark/core/native_hook_registry.hpp)、[native_hook_registry.cpp](../core/src/native_hook_registry.cpp)，逐步淘汰 [trampoline_slot_pool.hpp](../core/include/ark/core/trampoline_slot_pool.hpp) 的容量硬限制。
- **实现要求**：
  - 基于 `ArkBind` 虚表长度与签名元数据，实现堆上克隆虚表（Shadow VTable）与实例 `vptr` 原子切换，以及按签名分发的通用虚函数转发器（纯数据内存，双端免 JIT），支持无限槽位动态链式挂钩与卸载还原。

#### `WP-2.1.0-B`：节点与引擎对象 `m_fields` 容器
- **涉及文件**：[scene_handle_table.hpp](../core/loader/include/ark/core/scene_handle_table.hpp)、[ui_tree_service.cpp](../runtime/ui_service/ui_tree_service.cpp)、[sdk/idl/ui_tree.yaml](../sdk/idl/ui_tree.yaml)。
- **实现要求**：
  - 挂载 `cocos2d::Node::cleanup` / 析构链钩子，建立与 `Node*`（配合代次句柄校验防指针复用悬垂）同生命周期的每实例字段存储表：C++ 侧提供类型化 `Fields<T>` 包装，Lua 侧提供 `ark.ui.fields(node, mod_id)`，节点销毁或 Mod 卸载时自动回收内存。

#### `WP-2.1.0-C`：统一可拦截 `Event v2` 与零头文件跨 Mod `Dispatch`
- **涉及文件**：[typed_event_bus.hpp](../runtime/host/base/include/host/typed_event_bus.hpp)、[mod_bus.hpp](../core/include/ark/core/mod_bus.hpp)、[lua_event_dispatcher.cpp](../runtime/script_host/lua_event_dispatcher.cpp)。
- **实现要求**：
  - 统一事件分发契约：支持显式整数 `priority`、返回值 `Propagate` / `Stop`（拦截后续低优先级监听者及默认行为）与轻量过滤键（如 `scene_name`、`node_id`）。
  - 提供基于命名主题与类型标签哈希的轻量 `Dispatch` 请求/响应通道，允许 Mod 在不强依赖彼此头文件的前提下安全互调。

---

### Milestone `v2.2.0`：薄机制内核转型、受控引擎反射与 `ark_stdlib` 下沉
- **目标**：打破“胖内核业务天花板”，让免重签脚本拥有动态扩展游戏玩法与界面的能力，同时保持老代码可平滑运行。

#### `WP-2.2.0-A`：离线沙箱态通用引擎反射层（`ark.reflect`）
- **涉及文件**：新增 `runtime/lua_projection/reflect_lua_bind.cpp` 与 `sdk/idl/reflect.yaml`。
- **实现要求**：
  - 将 `ArkBind` 导出的类元数据、成员字段读写与 Shadow VTable 虚函数 Hook 投影为受控反射 API（例如绑定指定对象的虚槽前置/后置钩子、读写特定视图字段）。
  - **强制安全门控**：任何写入游戏状态或挂载游戏对象虚表 Hook 的反射操作，必须在加载期校验 `ARK_SANDBOX_OFFLINE` 权限并强制锁存 `NOT SAVED`；仅允许操作白名单内的已核验 `ArkBind` 描述符，禁止任意裸内存指针偏移读写以防止越界破坏进程。

#### `WP-2.2.0-B`：业务标准库化（`ark_stdlib`）与 `examples/` 示范演进
- **涉及文件**：新增 `runtime/lua_stdlib/`（内嵌或随宿主加载的标准 Lua 库）；`examples/*` 与 [test_legacy_mods.cpp](../tests/test_legacy_mods.cpp)。
- **实现要求**：
  - 冻结 `runtime/` 新增游戏业务逻辑模块；将高层便捷封装（如快捷主题包装、部分 UI 组合件、非底层必须的辅助规则）逐步用建立在 `ark.node-ids`、`AxisLayout`、`Event v2` 与 `ark.reflect` 之上的 `ark_stdlib` 实现，**保持原有 `ark.*` 接口签名不变**，确保既有用户 Mod 零成本运行。
  - 将仓库内的 6 个 `examples/` 示例迁移或补充新范式写法（声明式 `mod.json` `settings`、`AxisLayout`、`.plist` 图集），同时保留 `test_legacy_mods.cpp` 验证旧 API 门面依然通过。

---

### Milestone `v2.5.0 → v3.0.0`：纯解释态 `Wasm` 算力层与 Android `0400` 免重签原生层
- **目标**：为 C++20/Rust 作者提供双端免重签的高性能载体，并在技术许可的 Android 端解禁免重打包本地原生加载。

#### `WP-2.5.0-A`：内嵌纯解释态 WebAssembly 宿主（W^X 安全）
- **涉及文件**：新增 `third_party/wasm3/`（或无 JIT 配置的 `wamr`）、同步更新 `third_party/SBOM.json`；新增 `runtime/wasm_host/`。
- **实现要求**：
  - 编译选项严格禁用 JIT/AOT 与任何 `PROT_EXEC` 分配，仅使用纯解释模式执行 `mod.wasm`；
  - 实现燃料计数（Fuel Metering）防死循环看门狗（对应 Lua 的 50 万指令上限）；
  - 将核心 `ArkHostAPI` 与 `ArkBind` 机制表绑定为 Wasm Host Imports，让作者基于 [ark_sdk.hpp](../sdk/cpp/ark_sdk.hpp) 编译出的 `.wasm` 打入 `.amod` 后可在 Android 与非越狱 iOS 双端免重签热重载。

#### `WP-3.0.0-A`：Android `0400` 只读私有 DCL 与 iOS `CS_DEBUGGED` 自适应
- **涉及文件**：[android_native_plugins.cpp](../platforms/android/android_native_plugins.cpp)、[ios_hal.mm](../platforms/ios/ios_hal.mm)、[hot_reload_manager.cpp](../runtime/mod_discovery/hot_reload_manager.cpp)。
- **实现要求**：
  - **非 Root Android 免重签原生加载**：在用户显式开启“允许未内置签名原生扩展（高风险）”授权且通过 `.amod` 完整性校验后，将包内 `lib*.so` 写入应用私有目录 `/data/user/0/<pkg>/files/native_cache/<sha256>.so`，完成 `fsync` 与 `close` 后立即调用 `chmod(path, 0400)` 锁定严格只读权限（严守 Android 14+ Safer DCL 不变量），再调用 `dlopen` 加载。
  - **非越狱 iOS 运行时探测**：通过 `csops` 探测进程是否处于 `CS_DEBUGGED` 调试态（如 SideStore JIT / StikDebug / LiveContainer 环境），默认无 JIT 时保持全静态桥接 + Shadow VTable 模式；处于调试态时可选择性解锁扩展动态能力。
  - 完成全平台（Host MSVC / Host Clang ASan+UBSan / Host Fuzz / Android arm64 / iOS arm64）集成验收并发布 `v3.0.0`。

---

## 3. AI 代理每阶段通用验收清单

每完成一个 Milestone，AI 代理在交付前必须按序核对：
1. [ ] 新增/修改的第三方源码已录入 `third_party/SBOM.json` 与 `third_party/VENDOR_LEDGER.md`，Windows 与 Linux 字节哈希一致。
2. [ ] `python -B tools/check_generated_artifacts.py` 全部 9 项门禁输出 `[PASS]`。
3. [ ] `python -B tools/audit_sdk_static.py` 返回 `0`（无越层 include、无裸偏移、无断裂文档链接）。
4. [ ] `python -B -m unittest discover -s tools -p test_tools_suite.py` 全部通过。
5. [ ] `ctest --preset host-win64 --parallel 8 --output-on-failure` 全部通过，且新增功能或修复缺陷均附带**可独立触发原 Bug 的回归测试用例**。
6. [ ] 若修改了平台层、内核连接或打包器，`android-arm64` 与 `ios-arm64-cross` 编译零错误，且真机或模拟包验证步骤已记录在提交说明或对应测试报告中。
