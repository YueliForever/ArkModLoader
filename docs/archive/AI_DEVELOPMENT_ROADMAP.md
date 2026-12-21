# ArkModLoaderDev AI 开发执行路线图（v1.3.2 → v3.0.0）

> **归档说明**：本文档为历史规划/可行性研究记录，已归档至 `docs/archive/`；当前实现与接口请以根目录 `README.md`、`docs/` 及 `wiki/` 为准。


> **文档定位**：本文档面向后续参与本仓库迭代的 AI 编码代理（Coding Agents），提供按版本拆解的可执行工作包、兼容契约、目标文件清单、关键设计约束与自动化验收门禁。\
> **架构背景**：请参阅 [ARCHITECTURE_REVIEW_AND_GEODE_ROADMAP.md](ARCHITECTURE_REVIEW_AND_GEODE_ROADMAP.md) 与 `历史审查记录`。\
> **当前工作区**：`2.7.3-beta`。`WP-2.5.0-A/B/C`（纯解释态 Wasm + CLI + Fuzz）、`WP-3.0.0-A`（Android `0400` 只读私有 DCL + iOS `CS_DEBUGGED` 自适应）、`2.7.0-beta`（便携图形打包器、Mod Manager v1.2.1 与全链路稳定性优化）、`2.7.1-beta`（自制 BYD 离线解锁 / `--no-assets` 权限引导 / 安全模式必要音频重定向 / 默认社区路由前缀剥离）及 `2.7.2–2.7.3`（ABI/生命周期/沙盒信任边界加固）均已完成。

---

## 0. AI Agent 执行总则与不可妥协红线（修改代码前必读）

任何自动化修改均必须严格遵守以下四条硬红线（Hard Invariants）：
### 0. 破坏性更新原则（任何涉及破坏性更新以此为准）
- 现在还处于**早期开发**阶段 对于任何需要**破坏性更新**的内容 只要保证功能能代替原来并且更优更高效即可进行 同时应该对因破坏性更新而失效的代码和文档进行重构和修改。当前开发阶段，兼容性不是首要考虑目标。对于过时的代码和文件类型支持要果断抛弃。
### 1. 非 Root / 非越狱手游系统边界
- **禁止**假设目标设备拥有 Root 权限、越狱环境或常驻 JIT。
- **禁止**在非越狱 iOS 上设计从可写目录（如 `Documents/`）通过 `dlopen` 加载外部 `.dylib` 的方案（参见 [ios_native_plugins.mm](../../platforms/ios/ios_native_plugins.mm#L81-L97)）。
- **禁止**在运行时申请或修改同时具备 `PROT_WRITE | PROT_EXEC`（`RWX`）的内存页，也禁止把已冻结为 `R-X` 且承载活跃跳板的页面再次 `mprotect` 回可写。
- **不设计**任何中心化在线商店、账号体系或云端分发后端；聚焦于端侧架构解耦、触屏可用性与跨版本适配性。

### 2. 商业合规与官方服隔离红线
- **严禁**绕过官方付费曲包、搭档、剧情、体力、DRM 或 IAP 校验。
- **严禁**通过 VFS 或曲库接口修改、覆写或删除官方 `songs/songlist`、`songs/packlist` 与官方成绩库。
- 凡涉及时间轴控制、判定修改、倍速调整、通用引擎对象反射或任意虚表动态 Hook 的能力，**必须**强制门控于 `ARK_SANDBOX_OFFLINE`、自动锁存 `NOT SAVED`，并由 [online_sync_isolator.hpp](../../runtime/sandbox_service/include/sandbox_service/online_sync_isolator.hpp) 硬阻断对 `*.lowiro.com` 的连接或成绩提交。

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
- [ark.arctap_sfx_patch](../../examples/ark.arctap_sfx_patch/main.lua)
- [ark.custom_importer](../../examples/ark.custom_importer/main.lua)
- [ark.practice](../../examples/ark.practice/main.lua)
- [ark.theme.gemini_hakimi](../../examples/ark.theme.gemini_hakimi/main.lua)
- [hitbox_visualizer_mod](../../examples/hitbox_visualizer_mod/main.lua)
- [judgement_bar_mod](../../examples/judgement_bar_mod/main.lua)

AI 代理在各版本迭代中必须遵守下表定义的兼容契约：

| 目标版本阶段 | 6 个 `examples/` Lua Mod 兼容性 | `BindingProfile` 逆向资产 | C-ABI 与内部扩展 |
| :--- | :--- | :--- | :--- |
| **`v1.3.2` → `v1.5.0`（已完成）** | **100% 零改动向后兼容**。声明式 `mod.json` `settings` 与原有 `ark.settings` / `ark.mod_settings` 命令式注册双轨共存；`ark.ui.add_pause_button` 等入口透明接入 `AxisLayout`；按产品决策**永久保留 `ark.mod_manager/assets/Fonts/` 现用字体**，后续版本不得擅自删除 | 100% 兼容 Schema v2（5 份内嵌 Profile 全绿） | 严格遵循 C-ABI v2.0 append-only（仅表尾追加） |
| **`v2.0.0` → `v2.1.0`** | **100% 零改动兼容**。外部 `ark.*` Lua 命名空间与沙盒 `require()` 契约保持不变 | 提供无损转换工具自动迁移至 Schema v3（现有 201 符号 / 169 虚槽 / 346 偏移 / 4 门控 100% 保留），运行时双读 v2/v3 | `v2.0.0` 仅按需执行一次受控 C-ABI 收敛（或保持 v2.x append-only 追加 `ArkBind`/AOT 状态表）；`v2.1.0` 新增 `ArkShadowVTableAPI` / `ArkNodeFieldsAPI` / `ArkEventV2API` / `ArkDispatchAPI`，同仓同步更新 8 个 `extensions/*` |
| **`v2.2.0` → `v2.4.0`** | **默认保持老接口 100% 兼容（`ark_stdlib` 门面）**，同时在 `v2.2.0` 将 6 个 `examples/` 示范性升级至新范式（声明式 `settings` + `ark.node-ids` + `AxisLayout` + `.plist` 图集 + `Event v2` + `m_fields`），保留 [test_legacy_mods.cpp](../../tests/test_legacy_mods.cpp) 持续回归旧写法 | Schema v3 + `ArkBind` 单源驱动 + 语义指纹自动重定位 2.0 | 冻结 `runtime/` 新增重型业务模块（内核模块上限锁定 27），补齐练习/玩法事务、搭档展示桥接、无线热调试与签名轮换能力 |
| **`v2.5.0` → `v3.0.0`** | **100% 兼容 Lua 5.4 Mod**，同时支持纯 Wasm 与 `Lua + Wasm` 混合 Mod（双端免重签热重载） | Schema v3 + `ArkBind` 反射/重定位全链路闭环 | IDL 单源生成 Wasm Host Imports；保留核心机制 C 表，瘦身冗余胶水，并按平台能力分层解锁 Android `0400` 只读 DCL 与 iOS `CS_DEBUGGED` 自适应 |

---

## 2. 分版本详细开发路线（v1.3.2 → v3.0.0）

```mermaid
flowchart LR
    V140["v1.4.0-alpha ✓<br/>WP-1.3.2 + WP-1.5.0<br/>可靠性 · 去 RWX · Auto-Adapt · ark CLI"] --> V150["v1.5.0-alpha ✓<br/>WP-1.4.0<br/>逃生门 · node-ids · 布局 · 声明式设置 · 模块化管理器"]
    V150 --> V200["v2.0.0-alpha ✓<br/>双端统一 AOT 静态桥接<br/>ArkBind DSL + Schema v3"]
    V200 --> V210["v2.1.0-alpha ✓<br/>Shadow VTable 通用挂钩<br/>m_fields · Event v2 · Dispatch"]
    V210 --> V220["v2.2.0-alpha ✓<br/>薄机制内核 · ark.reflect<br/>ark_stdlib · 示例升级"]
    V220 --> V230["v2.3.0-alpha ✓<br/>玩法事务 · 2.5×保调 · 搭档桥接<br/>纹理/帧预算 · Lua内核破坏性瘦身"]
    V230 --> V240["v2.4.0-alpha ✓<br/>ark dev 无线热调 · 远程 Inspector<br/>重定位 2.0 · 信任链轮换"]
    V240 --> V250["v2.5.0-alpha ✓<br/>纯解释态 Wasm (W^X)<br/>C++20/Rust 免重签热重载"]
    V250 --> V300["v2.6.0-alpha ✓<br/>Android 0400 只读 DCL<br/>iOS CS_DEBUGGED 自适应"]
```

---

### Milestone `v1.3.2`：可靠性止血、Android 去 RWX 加固与单二进制聚合
- **目标**：消除 `历史审查记录` 中全部已知 P1/P2 数据损坏与异步调度缺陷；修复非 Root Android 的 Hook 内存安全隐患；新增面向非越狱 iOS 友好的单二进制聚合构建模式。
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

工作区审查第 12 项的搭档世界步数倍率在该阶段暂缓（注：后续已于 `2.3.0-alpha` / `WP-2.3.0-B` 交付完成）。

#### `WP-1.3.2-A`：供应链换行符锁定
- **涉及文件**：新增根目录 `.gitattributes`；验证脚本 [validate_schemas.py](../../tools/validate_schemas.py)。
- **实现要求**：
  - 在 `.gitattributes` 中对 `third_party/miniz/**`、`third_party/monocypher/**`、`third_party/lua54/**` 设置 `-text`（或锁定为仓库原始行尾字节），防止 Windows Git `core.autocrlf=true` 检出将 LF 转为 CRLF。
  - 在 Windows 启用换行转换的新检出环境下确认 `validate_schemas.py --check` 与 `audit_sdk_static.py` 对 `third_party/SBOM.json` 全量通过，同时用临时篡改字节样本确认真实校验失败仍会被拒绝。

#### `WP-1.3.2-B`：引入 `ark::Result<T, Error>` 与修复事务/存储落盘缺陷
- **涉及文件**：
  - 新增 `core/include/ark/core/result.hpp`
  - 修改 [hot_reload_manager.cpp](../../runtime/mod_discovery/hot_reload_manager.cpp#L205-L250)
  - 修改 [mod_storage_service.cpp](../../runtime/storage_service/mod_storage_service.cpp#L77-L110) 与 [atomic_document_store.cpp](../../runtime/data/atomic_document_store.cpp)
  - 修改 [extensions/replay/plugin.cpp](../../extensions/replay/plugin.cpp)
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
  - [main_thread_dispatcher.hpp](../../runtime/host/base/include/host/main_thread_dispatcher.hpp) & [main_thread_dispatcher.cpp](../../runtime/host/main_thread_dispatcher.cpp#L180-L230)
  - [net_service.cpp](../../runtime/net_service/net_service.cpp) & [fmod_audio_service.cpp](../../runtime/audio_service/fmod_audio_service.cpp)
  - [first_party_extension_loader.cpp](../../runtime/host/first_party_extension_loader.cpp) & [registry_service.cpp](../../runtime/registry_service/registry_service.cpp)
  - [platform_bridge_service.cpp](../../runtime/platform_bridge/platform_bridge_service.cpp)
  - [ArkPlatformBridge.java](../../platforms/android/java/org/arkmodloader/bridge/ArkPlatformBridge.java)
- **实现要求**：
  1. **代次感知任务调度**：为每次 Mod 加载/重载分配单调递增 `ModGenerationId`；`drain()` 不再盲目跑完整批局部数组，而是每次执行 `task.fn()` 前锁外原子检查 `task.cancelled` 与所属 Mod 的当前活跃代次，确保同帧卸载 Mod 后同批次后续待执行回调 **0 次执行**。区分生产环境与单测注入，禁止 `post_and_wait` 在首次绑定 GL 主线程前在调用线程直接执行。
  2. **队列满完成事件保底**：`NetService` 与 `FmodAudioService` 在 `dispatcher->post(...) == 0` 时保留有界待交付终态列表，在下一帧 `drain` 窗口重新投递，防止网络或波形异步回调永久丢失。
  3. **单一 `CapabilitySnapshot` 发布源**：由宿主统一合成平台能力、模块能力与派生能力（如 `world_play`）并原子发布给摘要、`HostProfile` 与查询接口，避免三处拷贝失步。
  4. **修补平台后备契约与 Android Window 重建**：`PlatformBridgeService::process_image` 在缺少真实编解码后端时显式返回 `UNSUPPORTED` 错误（严禁填充纯色 PNG 冒充缩放结果）；`ArkPlatformBridge.java` 改用当前 `Window` 及其 `Callback` 实例追踪代理状态，修复 `Activity` 重建后丢失按键/弹层触摸拦截的问题。
- **避坑提示**：核对 [live_catalog_service.cpp](../../runtime/chart_service/live_catalog_service.cpp) 中 `post_and_wait` 的栈引用捕获，若引入异步拒绝路径必须同步调整相关结果所有权。

#### `WP-1.3.2-D`：Android Hook 后端去 `RWX` 与 xOM 防护
- **涉及文件**：[android_hal.cpp](../../platforms/android/android_hal.cpp#L195-L253) & [android_hal.cpp](../../platforms/android/android_hal.cpp#L481-L529)
- **实现要求**：
  - **彻底消除 `PROT_READ | PROT_WRITE | PROT_EXEC`**：跳板槽分配拆分为两阶段——新匿名页以 `PROT_READ | PROT_WRITE` 写入完整跳板字节并 `__builtin___clear_cache`，再单向 `mprotect` 为 `PROT_READ | PROT_EXEC` 冻结；后续新增 Hook 槽不得改写已冻结的活跃 `RX` 跳板页（可按单槽预占或只对尚未激活的页写入后再激活，内联链头指针 `head_slot` 始终留在独立 `RW` 堆/数据页）。
  - **xOM 防护**：在 `AndroidElfBinaryImage` 解析 `PT_LOAD` 时记录 `PF_R` 可读标志；`read_bytes` / 序言校验遇到无 `PF_R` 的仅执行段时，优先尝试从 APK 内原始 `libcocos2dcpp.so` 只读映射读取原始字节，而非直接裸指针 `memcpy` 触发 `SEGV_ACCERR`。

#### `WP-1.3.2-E`：单二进制静态聚合构建模式（`-DARK_MONOLITHIC_BUNDLE=ON`）
- **涉及文件**：[CMakeLists.txt](../../CMakeLists.txt)、[first_party_extension_loader.cpp](../../runtime/host/first_party_extension_loader.cpp)、[ios_native_plugins.mm](../../platforms/ios/ios_native_plugins.mm)、[android_native_plugins.cpp](../../platforms/android/android_native_plugins.cpp)、[macho_ipa.py](../../tools/patcher/macho_ipa.py)、[CMakePresets.json](../../CMakePresets.json)。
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
- **涉及文件**：[ios_platform_bridge.mm](../../platforms/ios/ios_platform_bridge.mm)、[ArkPlatformBridge.java](../../platforms/android/java/org/arkmodloader/bridge/ArkPlatformBridge.java)、[runtime_host.cpp](../../runtime/host/runtime_host.cpp)、[ark.mod_manager/main.lua](../../mods_builtin/ark.mod_manager/main.lua)。
- **实现要求**：
  - 在原生平台窗口/Root View 层（不依赖 Cocos2d-x `Director` 或 Lua 引擎存活）注入启动期前 3 秒手势监听器（三指长按 1.2 秒，或左上角安全区内快速 5 连击）：触发后立即弹出系统原生 `UIAlertController` / `AlertDialog`，提供三个原子操作：**“本次以安全模式重启”、“禁用最近安装/修改的 Mod 并重启”、“导出崩溃与启动日志”**。
  - 完善 iOS `CFBundleDocumentTypes`（`.amod`/`.zip` 系统“用 Arcaea 打开”直投 `import/`）与 Android `Intent` 文件接收；在内置管理器增加**“一键打包备份/恢复全部 Mod、启用状态与存档数据”**，便于 iOS 7 天续签或覆盖重装迁移。

#### `WP-1.4.0-B`：`ark.node-ids` 标准语义节点标识层 + 场景树 Inspector
- **涉及文件**：[ui_tree_service.hpp](../../runtime/ui_service/ui_bridge/include/ui_service/ui_tree_service.hpp)、[ui_tree_service.cpp](../../runtime/ui_service/ui_tree_service.cpp)、[scene_lifecycle_service.cpp](../../runtime/ui_service/scene_lifecycle_service.cpp)、[sdk/idl/ui_tree.yaml](../../sdk/idl/ui_tree.yaml)。
- **实现要求**：
  - 建立场景/CSB 语义 ID 规则表，在 `MainMenuScene`、`TopBar`、`SongSelectScene`、`PauseLayer`、`SettingsLayerV2`、`NormalGameResultScene` 初始化与关键 `.csb` 加载后，自动为无名核心容器注入稳定语义名称（例如 `"ark:top-bar/right-actions"`、`"ark:pause/button-column"`、`"ark:song-select/info-panel"`），并在多版本 Profile 下通过字段偏移或特征路径做冗余定位。
  - 暴露 `ark.ui.get_by_id(id)` / `ark.ui.set_node_id(node, id)` 至 IDL；在内置管理器调试菜单新增可视化节点树 Inspector 开关，点击屏幕元素即可实时查看 `node_id`、RTTI 类名与包围盒。

#### `WP-1.4.0-C`：Cocos2d-x `AxisLayout` / `AnchorLayout` + 异形屏 `Safe Area`
- **涉及文件**：
  - 新增 `runtime/ui_service/ui_bridge/include/ui_service/layout_engine.hpp` 与 `runtime/ui_service/layout_engine.cpp`
  - 修改 [ui_tree_service.cpp](../../runtime/ui_service/ui_tree_service.cpp)、[cocos_bridge.cpp](../../runtime/ui_service/cocos_bridge.cpp)、[ios_platform_bridge.mm](../../platforms/ios/ios_platform_bridge.mm)、[ArkPlatformBridge.java](../../platforms/android/java/org/arkmodloader/bridge/ArkPlatformBridge.java)
  - 修改 [sdk/idl/ui_tree.yaml](../../sdk/idl/ui_tree.yaml) 与 [sdk/idl/platform_bridge.yaml](../../sdk/idl/platform_bridge.yaml)
- **实现要求**：
  - 实现轻量排版器：`AxisLayout`（水平/垂直主轴、主副轴对齐、固定间距 `gap`、边界自动缩放 `auto_scale`、可选自动换行 `auto_grow`）与 `AnchorLayout`（9 宫格相对锚点 + 边距偏移），并在节点增删子项或手动调用 `update_layout(container)` 时按 Cocos2d-x `Node` 虚表自动更新坐标与缩放。
  - 暴露 `ark.platform.get_safe_area_insets()`（Android 读取 `DisplayCutout`，iOS 读取 `UIWindow.safeAreaInsets`，宿主机测试可注入模拟值）。
  - 将内置 `ark.mod_manager` 主菜单入口按钮与 `ark.ui.add_pause_button` 迁移挂载至对应 `ark.node-ids` 共享布局容器，增加多 Mod 同时向同一容器插入按钮零重叠的 CTest 回归。

#### `WP-1.4.0-D`：声明式 `mod.json` Settings（对标 `SettingV3`）、`incompatibilities` 与 21MB 字体瘦身
- **涉及文件**：[mod.manifest.schema.json](../../schemas/mod.manifest.schema.json)、[manifest.cpp](../../core/src/manifest.cpp)、[mod_scanner.cpp](../../runtime/mod_discovery/mod_scanner.cpp)、[settings_registry.hpp](../../runtime/storage_service/include/storage_service/settings_registry.hpp)、[settings_registry.cpp](../../runtime/storage_service/settings_registry.cpp)、[ui_font_fallback.hpp](../../runtime/ui_service/ui_bridge/include/ui_service/ui_font_fallback.hpp)、[ark.mod_manager/main.lua](../../mods_builtin/ark.mod_manager/main.lua)。
- **实现要求**：
  - 扩展 `mod.manifest.schema.json`：新增 `settings`（支持 `bool`/`toggle`、`int`/`float` slider、`string`、`enum`/`choice`、`file`、`title`/`header` 分组、默认值、范围校验与 `requires_restart` 提示）与 `incompatibilities`（互斥 Mod ID 与 SemVer 范围，存在已启用互斥项时阻止加载并给出明确冲突提示）。
  - 重构 `SettingsRegistry`：合并冗余的全局与 Mod 双轨存储结构，在扫描阶段即解析 `mod.json.settings` 注册配置项（使未启用/禁用态 Mod 也能在管理器中查看并预配置参数），同时保留原有 `ark.mod_settings.*` / `ark.settings.*` 命令式接口向后兼容。
  - 删除 `mods_builtin/ark.mod_manager/assets/Fonts/` 下的 21.1 MB 双 TTF 字体文件，改由 `ui_font_fallback.hpp` 自动选择游戏内嵌字体或平台系统 CJK 字体，将 `ark.mod_manager` 面板改为结合 `AxisLayout` 与 `get_safe_area_insets()` 自适应宽屏/全面屏。

---

### Milestone `v1.4.0`（原规划 `v1.5.0`，已与 `WP-1.3.2` 合并提前交付）：打包即自适应（`--auto-adapt`）、统一离线 `ark` CLI 与图集合批
- **目标**：打通未知新游戏版本的打包期自动适配闭环（含非越狱 iOS 静态桥接同步注入），降低重资产主题 Mod 在移动端引发的纹理峰值内存。
- **兼容性**：100% 兼容既有 Lua Mod 与 C-ABI v2.0。

#### `WP-1.5.0-A`：将自动版本重定位合入 `ark_patcher`（`--auto-adapt`）
- **涉及文件**：[upgrade_game_version.py](../../tools/upgrade_game_version.py)、[ark_patcher.py](../../tools/patcher/ark_patcher.py)、[macho_ipa.py](../../tools/patcher/macho_ipa.py)、[binding_profile.cpp](../../core/src/binding_profile.cpp)。
- **实现要求**：
  - 将 `upgrade_game_version.py` 的核心重定位引擎抽象为可复用 Python 模块，消除仅支持 CLI 文件落盘的耦合。
  - 在 `ark_patcher.py patch` 与 `patch-ipa` 新增 `--auto-adapt`（默认开启提示或自动回退）：当目标 `libcocos2dcpp.so` / `Arc-mobile` 的 Build-ID / `LC_UUID` 未命中内置 `bindings/profiles/` 时：
    1. 自动以同平台最近版本 Profile 为基线扫描 RTTI 虚表、恢复 `Node`/`Widget` 偏移与非虚函数指令指纹；
    2. 对高置信度唯一匹配项生成 `auto-<short_id>.profile.json` 并打包进 APK `assets/` 或 IPA `Frameworks/` 配套资源目录（或嵌入加载器配置目录），低置信度/歧义项强制标为 `"disabled": true`；
    3. **在 iOS `patch-ipa` 阶段直接消费该自动生成的 Profile 注入 `__ARK_TEXT` + `__ARK_DATA` 静态桥接段**，解决“外部 Profile 到了真机但缺少静态桩导致内联全灭”的断层。

#### `WP-1.5.0-B`：统一离线 `ark` CLI 与构建期 `.plist` 精灵图集合批
- **涉及文件**：新增 `tools/ark_cli.py`（并在 `pyproject.toml` 注册 console script）；修改 [amod_packager.py](../../tools/amod_packager.py)、[vfs_hook_service.cpp](../../runtime/vfs_service/vfs_hook_service.cpp)、[cocos_bridge.cpp](../../runtime/ui_service/cocos_bridge.cpp)。
- **实现要求**：
  - 统一对外 CLI：`ark new [--lua | --cpp]`、`ark pack`、`ark verify`、`ark patch-apk`、`ark patch-ipa`、`ark upgrade-profile`、`ark dev`（整合现有 [ark_dev_cli.py](../../tools/ipc_client/ark_dev_cli.py) 与 [ark_dap_adapter.py](../../tools/ipc_client/ark_dap_adapter.py)）。
  - `ark pack` 资源优化管线：支持在 `mod.json` 中声明 `spritesheets`（或自动扫描私有小散图），构建期将其打包为 Cocos2d-x `.plist + .png` 图集；自动将 Mod 私有图片映射到 `<mod_id>/...` 虚拟路径前缀防止多 Mod 同名贴图冲突，并在加载器激活 Mod 时自动预注册精灵帧表。

---

## 2.5 远景总览：`v2.0.0 → v2.5.0` 架构演进矩阵与执行依赖

在 `1.5.0-alpha` 完成全部基础可靠性、去 RWX、单库聚合、触屏逃生门、语义节点、自动布局、声明式设置与打包期 `--auto-adapt` 之后，`v2.0.0 → v2.5.0` 的核心主线是：**“双端统一 AOT 静态底座 → 单源声明式绑定 (`ArkBind`) → 无 JIT 动态虚表与事件骨架 → 薄机制内核与受控反射 → 实际玩法/开发体验闭环 → 跨端免重签纯解释态 Wasm 算力层”**。

| 里程碑 | 核心定位 | 工作包拆解 | 直接前置依赖 | 关键红线与门禁变化 |
| :--- | :--- | :--- | :--- | :--- |
| **`v2.0.0`** | 双端统一 AOT 静态桥接 + `ArkBind` 声明式绑定编译链 | `WP-2.0.0-A`（Android ELF 离线 AOT 桥接）<br/>`WP-2.0.0-B`（`ArkBind` DSL 编译器与 Schema v3）<br/>`WP-2.0.0-C`（C-ABI 契约审计与 `ark:binding_meta`） | `1.5.0-alpha` 基线 | ELF 静态段强制 16KB 页对齐（`0x4000`）；`check_generated_artifacts.py` 新增第 10 项 `arkbind` 漂移门禁 |
| **`v2.1.0`** | Shadow VTable 通用动态挂钩、节点 `m_fields` 与 `Event v2` | `WP-2.1.0-A`（签名分发式 Shadow VTable 引擎）<br/>`WP-2.1.0-B`（代次防 ABA 节点 `m_fields` 容器）<br/>`WP-2.1.0-C`（可拦截 `Event v2` 与零头文件 `Dispatch`） | `WP-2.0.0-B`（虚表长度与签名元数据） | 0 JIT / 0 RWX；`TypedEventBus` 热帧零分配且事件槽位仍满足 `<= kFastSlotCapacity(64)` |
| **`v2.2.0`** | 薄机制内核转型、受控反射 (`ark.reflect`) 与 `ark_stdlib` 下沉 | `WP-2.2.0-A`（白名单/离线门控 `ark.reflect`）<br/>`WP-2.2.0-B`（`ark_stdlib` 内置标准库 + 内核业务冻结 + 6 示例升级） | `WP-2.0.0-B` + `WP-2.1.0-A/B/C` | DRM/IAP/成绩提交类编译期标记 `reflect(forbidden)`；任何写状态/虚表 Hook 强锁 `ARK_SANDBOX_OFFLINE` + `NOT SAVED`；内核模块数锁死 `<= 27` |
| **`v2.3.0`** | 玩法/练习/搭档深度闭环、移动端视觉内存治理与 Lua 内核破坏性瘦身 | `WP-2.3.0-A`（资格快照、可确认预览事务、严格 A/B 与 `2.50×` 保调）<br/>`WP-2.3.0-B`（搭档世界步数倍率契约与合规原生展示桥接）<br/>`WP-2.3.0-C`（图集纹理 LRU/GC 与 120Hz 帧预算监控面板）<br/>`WP-2.3.0-D`（Lua 内核破坏性瘦身与冗余代码山清理） | `WP-2.1.0-C` + `WP-2.2.0-A/B` | 官方曲库/成绩/觉醒归属零侵入；练习变更一旦发生即不可逆锁存 `NOT SAVED`；果断移除被新机制取代的冗余 Lua 命名空间、魔术场景代理与重复胶水，同步重构失效代码与文档并收紧静态门禁上限 |
| **`v2.4.0`** | 开发者工具链 2.0、真机无线热调试与重定位 2.0 | `WP-2.4.0-A`（`ark dev` 监听推送、远程 UI Tree/Layout Inspector 与 DAP 2.0）<br/>`WP-2.4.0-B`（`ArkBind` 语义指纹重定位 2.0 与合成变异测试库）<br/>`WP-2.4.0-C`（Ed25519 多公钥轮换/吊销与诊断包 2.0） | `WP-2.0.0-B` + `WP-2.1.0-C` | IPC 强制 256-bit 恒定时间配对令牌 + `dev` 作用域隔离；重定位歧义项零静默误判（必标 `disabled: true`） |
| **`v2.5.0`** | 内嵌纯解释态 WebAssembly（W^X 安全）高算力扩展层 | `WP-2.5.0-A`（无 JIT/AOT Wasm 宿主与燃料/内存/Trap 隔离）<br/>`WP-2.5.0-B`（IDL 单源 Wasm Host Imports + C++20/Rust Guest SDK + Lua/Wasm 混合 Mod）<br/>`WP-2.5.0-C`（`ark` CLI Wasm 构建链、示例基准与 `fuzz_wasm_module`） | `WP-2.1.0-C` + `WP-2.2.0-A` + `WP-2.4.0-A` | 严格禁止 Wasm JIT/AOT 与任何 `PROT_EXEC` 分配；线性内存硬上限防 iOS Jetsam；`third_party/SBOM.json` + `.gitattributes` 字节锁绿 |

---

### Milestone `v2.0.0`：双端统一 AOT 静态桥接 + `ArkBind` 声明式绑定编译链
- **定位与目标**：彻底消除 `bindings/` 逾 200 KB 四重手写胶水（[targets.hpp](../../bindings/game/targets.hpp)、[node_abi.hpp](../../bindings/cocos312/node_abi.hpp)、[resolved_bindings.hpp](../../bindings/game/resolved_bindings.hpp)、[resolved_bindings.cpp](../../bindings/game/resolved_bindings.cpp) 及 `views/*.hpp`），并将已在 iOS 跑通的 4 字节离线 AOT 静态桥接推广至 Android ELF，实现双端一致的零运行时改码底座。
- **前置依赖**：`1.5.0-alpha` 基线（Android 去 RWX、iOS 静态桥接 v1 与 `--auto-adapt` 已就绪）。
- **兼容性契约**：提供 `BindingProfile` Schema v2 → v3 无损自动迁移工具，运行时兼容读取 v2 与 v3；6 个 `examples/` Lua Mod 100% 零改动兼容。

#### 2026-12-03 实施记录

| 工作包 | 实现与证据 |
| --- | --- |
| WP-2.0.0-A | Android 与 iOS 共用 AOT ABI v2 和 ARM64 桩生成器，保留 iOS ABI v1 读取。Android 基线 ELF 通过 `patch --aot-bridge on` 注入 68 个 inline、6 个 gate 位点（4 个 Profile 条目）和 3 个立即数位点。签名测试 APK 通过 `zipalign -c -P 16`，五个 ELF `PT_LOAD` 均为 `0x4000` 对齐。合成 IPA 及本地 iOS 6.15.0、7.3.1 Mach-O 均通过注入验证。 |
| WP-2.0.0-B | ArkBind 输出 26 项产物，含 18 个原生视图的字段访问器。手写 C++ 绑定与视图胶水减少约 202 KB，计入新增声明源后净减少约 107 KB。以 `9da68b8` 为基准，五份 Profile 除版本号与三项新增元数据外，原有 JSON 值全部一致。 |
| WP-2.0.0-C | C-ABI v2.0 继续采用表尾追加。`ark:hook` 和 `ark:binding` 更新到 1.1，新增只读 `ark:binding_meta` 1.0 查询桥接状态与类元数据。现有 ABI 锁兼容检查通过。 |

验收通过 `host-win64`（162 项 CTest）、`host-win64-kernel`（4 项 CTest）、Android/iOS 交叉构建与双端 `verify-loader`、10 项生成门禁、30 项 Python 工具测试、Ruff 与 SDK 静态审计。Android 与 iOS 的真机启动、桥接生效和离线游玩验证仍待执行，流程见 [游戏版本升级 SOP](../GAME_VERSION_UPGRADE_SOP.md#android-aot-静态桥接)。

#### `WP-2.0.0-A`：跨平台 `AotStaticBridge` ABI v2 与 Android ELF 离线静态桥接
- **涉及文件**：
  - 重构 [ios_static_bridge.hpp](../../core/include/ark/core/ios_static_bridge.hpp) → 新增 `core/include/ark/core/aot_static_bridge.hpp`（保留薄兼容转发头防外部 include 断裂）
  - 新增 `tools/patcher/aot_bridge_emitter.py`（从 [macho_ipa.py](../../tools/patcher/macho_ipa.py) 抽离双端共享的 ARM64 4B 分支、单指令重定位、间接原子头槽分发、Gate 与 MOVZ/LDR 立即数桩生成器）
  - 新增 `tools/patcher/elf_aot_bridge.py`，修改 [ark_patcher.py](../../tools/patcher/ark_patcher.py) 与 [macho_ipa.py](../../tools/patcher/macho_ipa.py)
  - 修改 [android_hal.cpp](../../platforms/android/android_hal.cpp) 与 [ios_hal.mm](../../platforms/ios/ios_hal.mm)
  - 新增测试 `tests/test_aot_static_bridge.cpp` 并扩充 [test_tools_suite.py](../../tools/test_tools_suite.py)
- **关键设计与实现要求**：
  1. **头结构升级（ABI v2，向后兼容 v1 读取）**：
     - 现有 `ArkStaticBridgeHeader` 仅存 16 字节 `target_uuid[16]`（适配 Mach-O `LC_UUID`），而 Android ELF GNU Build-ID 为 20 字节 SHA-1。升级 `kStaticBridgeVersion = 2`（`header_size = 80`）：将身份校验字段扩展为 `uint8_t target_build_id[32]` + `uint32_t target_build_id_len` + `uint32_t bridge_flags`；`StaticBridgeTable::bind()` 同时兼容 `version == 1`（现有已打桩 iOS IPA）与 `version == 2`（新打包 Android/iOS）。
  2. **ELF64 AArch64 离线双段注入（`elf_aot_bridge.py`）**：
     - 在 `ark_patcher.py patch` 中新增 `--aot-bridge=auto|on|off`（默认 `auto`，与 `--auto-adapt` 串联）：向 `libcocos2dcpp.so` 追加两个 **16 KB 页对齐**（`p_align = 0x4000`，同时满足 `p_offset % 0x4000 == p_vaddr % 0x4000`）的 `PT_LOAD` 段：
       - `.ark_text`（`PF_R | PF_X`）：存放 68+ 个内联入口间接跳板、4 处代码门控桩与 3 处立即数偏移桩；
       - `.ark_data`（`PF_R | PF_W`）：存放 `ArkStaticBridgeHeader` + 原子 `head_slot_ptr` / `active_flag` / `delta` 表。
     - 当 ELF 头部后空间不足以原地扩展 `Program Header Table` 时，安全将 PHT 搬迁至文件尾新页并同步更新 `e_phoff`、`e_phnum` 与 `PT_PHDR`；附加 `.note.ark.bridge`（或专用魔数标识）供运行时 `dl_iterate_phdr` 在 `O(1)` 内精确定位 `.ark_data`，禁止盲扫未知内存段。
     - 处理超大 `.so` 超过 ARM64 `B imm26`（±128 MB）分支距离的边界：检测距离超限时自动报错或落入中继岛（veneer），绝不静默截断偏移。
  3. **Android 运行时零改码直通（`android_hal.cpp`）**：
     - `AndroidElfBinaryImage` 启动时探测 `.ark_data` 并绑定 `StaticBridgeTable`；`AndroidHookBackend` 对已被 AOT 桥接覆盖的符号和 `replace_code_words`，直接对 `.ark_data` 执行原子读写（**0 次 `mprotect`、0 次裸读 `.text`**，天然免疫 ARM64 xOM 与 Houdini/NDK Translation 转译缓存失步）；未被桥接覆盖的旧包则平滑回退到现有两阶段 `RW -> RX` 跳板逻辑。
- **避坑与红线**：
  - 严禁破坏 `libcocos2dcpp.so` 既有 `PT_DYNAMIC` / `PT_GNU_RELRO` / `.dynsym` 相对偏移；注入后的 `.so` 必须通过 `verify-loader` 级别的 ELF64 + 16KB 对齐校验。
- **量化验收标准**：
  - `ark_patcher.py patch` 对基线 `libcocos2dcpp.so` 注入成功且所有 `PT_LOAD` 保持 `0x4000` 对齐；
  - `test_aot_static_bridge` 覆盖 v1/v2 头解析、Build-ID 错配拒绝、MOVZ/LDR 立即数增量与原子启停切换；
  - `android-arm64`、`ios-arm64-cross` 与 `host-win64` 全量编译测试通过。

#### `WP-2.0.0-B`：`ArkBind` 声明式绑定 DSL 编译器与 `BindingProfile` Schema v3
- **涉及文件**：
  - 新增 `bindings/arkbind/{cocos312,gameplay,ui_game,systems}.arkbind`
  - 新增 `tools/arkbind_codegen.py`（纯标准库 Python，零第三方依赖，延续 `tools/mini_yaml.py` 风格）
  - 新增 `tools/migrate_binding_profile_v3.py` 与更新 [binding_profile.schema.json](../../schemas/binding_profile.schema.json)
  - 生成目录 `bindings/generated/{resolved_bindings.generated.hpp,resolved_bindings.generated.cpp,reflection_descriptors.generated.hpp,views/*.generated.hpp}` 及 `tools/patcher/generated/aot_bridge_manifest.generated.json`
  - 逐步精简 [targets.hpp](../../bindings/game/targets.hpp)、[node_abi.hpp](../../bindings/cocos312/node_abi.hpp)、[resolved_bindings.hpp](../../bindings/game/resolved_bindings.hpp)、[resolved_bindings.cpp](../../bindings/game/resolved_bindings.cpp) 及 `bindings/game/views/*.hpp` 为对生成产物的薄包装或直接替换
  - 修改 [check_generated_artifacts.py](../../tools/check_generated_artifacts.py) 与 [audit_sdk_static.py](../../tools/audit_sdk_static.py)
- **DSL 语法与单源生成规范**：
  1. **`.arkbind` 声明原语**：
     ```text
     class cocos2d::Node [rtti("N7cocos2d4NodeE"), vtable_len(128)] {
         vslot 12 setPosition(float x, float y) -> void;
         vslot 18 getLocalZOrder() -> int32;
         field std::string name @ key("NodeOffsets.Name") [ro];
         field void* parent     @ key("NodeOffsets.Parent") [ro];
     }
     class UserData [rtti("UserData"), reflect(forbidden)] {
         method isPackOwned(void* self, const GameStdString* id) -> bool
             @ symbol("UserData::isPackOwned") [aot_inline];
     }
     ```
     - 支持 `abi_delta(android_libcxx, apple_libcxx)` 表达式自动计算 `std::string`（24B 交替 SSO）与 `std::function`（32B vs 48B）跨平台布局差；
     - 支持 `reflect(ro | rw_offline | forbidden)` 细粒度声明，编译期即封死付费/DRM/成绩提交类被 `v2.2` 反射访问的可能；
     - 支持 `[aot_inline]`、`[code_patch_gate]`、`[imm_reloc(movz_w | ldr64)]` 标注，**彻底取代 `macho_ipa.py` 中手工维护的 68 项 `STATIC_BRIDGE_INLINE_SYMBOLS` 元组**。
  2. **四类单源产物**：
     - `ResolvedBindings` 与全部 `BindingProfile` 键清单；
     - 强类型跨端 Native View 代理类（保持 `memcpy` 严格别名安全与 `verified_layout` 守卫）；
     - 供 `v2.1` Shadow VTable 与 `v2.2` `ark.reflect` 消费的 `constexpr` 反射元数据表 `reflection_descriptors.generated.hpp`（类 ID、父类链、RTTI 名、虚槽签名枚举、字段偏移解析函数指针、访问级别）；
     - `aot_bridge_manifest.generated.json`（供 `macho_ipa.py`、`elf_aot_bridge.py` 与 `upgrade_game_version.py` 共享）。
  3. **Schema v2 → v3 无损迁移**：
     - `migrate_binding_profile_v3.py` 将现有 5 份内嵌 Profile（`android-arm64-{74c3213a,831159a0,bddf7389}`、`ios-arm64-{c2e0da47,e0598f23}`）100% 无损升至 Schema v3（新增 `class_vtable_lengths`、字段类型校验签名与 AOT 桥接需求清单），`BindingProfileLoader` 在 `v2.x` 全周期兼容读取 v2 外部 Profile。
- **量化验收标准**：
  - `check_generated_artifacts.py` 新增第 10 项门禁 `arkbind` 且输出 `[PASS]`；
  - `bindings/` 手写重复代码净减少 `>= 150 KB`；
  - 5 份 Profile 迁移前后全部 201 符号 / 169 虚槽 / 346 偏移 / 4 门控字节级等价校验通过；
  - 现有 161 项 CTest 与全部 `binding_profiles` 测试 100% 通过。

#### `WP-2.0.0-C`：C-ABI 契约审计与 `ark:binding_meta` / AOT 状态导出
- **涉及文件**：[sdk/idl/core.yaml](../../sdk/idl/core.yaml)、[sdk/idl/manifest.yaml](../../sdk/idl/manifest.yaml)、[sdk/c_api/](../../sdk/c_api/ark_api.h)、[tools/check_c_abi.py](../../tools/check_c_abi.py)、`extensions/*`。
- **实现要求**：
  - 评审是否真的需要破坏性升级至 C-ABI v3.0：**默认优先保持 C-ABI v2.x append-only**（通过 `ARK_API_HAS_FIELD` 零破坏追加）；仅当确认存在必须清理的废弃结构时才一次性在 `v2.0.0` 执行受控 v3.0 收敛并同仓迁移全部 8 个 `extensions/*` 及生成 `abi_v3.0.lock.json`。
  - 在 `ArkBindingAPI` / `ArkHookAPI` 追加只读查询接口：`get_aot_bridge_status()`（上报是否激活 ELF/Mach-O 静态桥接、已覆盖 inline/gate/imm 数量）与 `query_class_metadata(rtti_name)`（为 `v2.1` 扩展暴露 `ArkBind` 虚表长度与基类链）。
- **验收标准**：`python -B tools/audit_sdk_static.py`、`python -B tools/check_c_abi.py` 与 `host-win64-kernel` 全通过。

---

### Milestone `v2.1.0`：Shadow VTable 通用动态挂钩、节点 `m_fields` 与 `Event v2`
- **定位与目标**：打破 [trampoline_slot_pool.hpp](../../core/include/ark/core/trampoline_slot_pool.hpp) 编译期固定槽位上限，构建双端 100% 免 JIT 的动态虚函数拦截器、实例级生命周期安全状态容器，以及统一可拦截事件/软依赖通信骨干。
- **前置依赖**：`WP-2.0.0-B`（`ArkBind` 提供类虚表长度与虚槽调用签名元数据）。
- **兼容性契约**：现有 `ArkHookAPI`、`TypedEventBus`、`ModBus` 与全部 Lua `ark.events.*` 接口 100% 向后兼容。

#### 2026-12-03 工作区记录（`2.1.0-alpha`）

| 工作包 | 实现与范围 |
| --- | --- |
| WP-2.1.0-A | `ShadowVTableManager` 保留 ABI 前缀，共享相同虚槽集合的克隆表，按优先级组合实例与类监听，通过静态 ARM64 汇编保存调用寄存器。类挂钩纳入宿主已跟踪的同类 Cocos 实例和新建立句柄的同类实例，静态桩覆盖 0–255 号虚槽。对外 API 要求主 GL 线程、ArkBind 白名单、精确 RTTI 类与离线隔离就绪。 |
| WP-2.1.0-B | `ArkUiTreeAPI` v1.4 / `ark::Fields<T>` / `ark.ui.fields(node)` 使用原生指针与代次句柄，在节点失效、虚析构、场景退出或 Mod 卸载时清理。 |
| WP-2.1.0-C | `TypedEventBus`、JSON ModBus 主题与 Lua 事件支持优先级和拦截。`ark:dispatch` 与 `ark.dispatch` 使用同步 JSON 请求与响应，支持可选签名哈希和提供方卸载清理。 |

验收记录（2026-12-03）

- Windows `host-win64` 构建通过，CTest 共 166 项通过，含 WP-2.1.0 的 4 项专项和既有 Lua Mod 兼容回归。SDK 静态审计、生成物 10 项门禁、Python 工具 30 项单测和 Wiki 构建通过。
- `android-arm64` 与 `ios-arm64-cross` 的交叉构建和 `verify-loader` 通过。移动端记录覆盖构建、静态转发桩和 Loader ABI，真机运行标为待验证。
- Windows x86 Clang 合成虚表专项通过 ASan/UBSan，覆盖克隆表共享、乱序解绑恢复与回调内销毁。
- `ark_bench_frame_hot` 主机样本中，0/4/16 个旧式帧监听器的 p50 分别为 1/22/33 ns，基线为 1/21/30 ns。含 2 个 Lua 和 2 个 C-ABI 监听器的完整帧分发 p50 由 1.200 μs 到 1.225 μs。

#### `WP-2.1.0-A`：签名分发式 Shadow VTable 引擎与通用无 JIT 虚函数转发器
- **涉及文件**：
  - 升级 `core/include/ark/core/hook_chain.hpp` *(历史文件，后续并入 [native_hook_registry.hpp](../../core/include/ark/core/native_hook_registry.hpp))* 与实现 `core/src/shadow_vtable_manager.cpp`
  - 新增 `core/include/ark/core/vcall_dispatcher.hpp`（按签名分桶的编译期通用跳板池 + ARM64 通用寄存器现场捕获桩 `core/src/arm64_vcall_thunk.S`）
  - 修改 [native_hook_registry.hpp](../../core/include/ark/core/native_hook_registry.hpp) 与 `core/src/native_hook_registry.cpp`
  - 新增测试 `tests/test_shadow_vtable_and_events_v2.cpp`
- **关键设计与实现要求**：
  1. **共享式 Shadow VTable 池（`ShadowVTableManager`）**：
     - 保留 Itanium ABI 负偏移前缀 `[-2] offset_to_top` 与 `[-1] typeinfo*`，确保 `dynamic_cast`、`typeid` 与 `RttiResolver` 100% 正常；
     - 对同一原始虚表且挂载同一组钩子键的多个实例**共享同一份堆上克隆虚表**（引用计数管理），避免为大量 `Sprite`/`Node` 实例重复分配 KB 级虚表副本；
     - 实例 `vptr` 切换采用 `std::atomic_ref<void**>` `release/acquire` 语义，支持按实例挂载（`hook_instance_vslot`）与按类全局挂钩（`hook_class_vslot`）并存且优先级可组合。
  2. **无 JIT 通用签名分发器**：
     - 预置高频原生签名分桶（`Void_This`、`Void_This_Float`、`Bool_This`、`Ptr_This`、`Void_This_Ptr`、`Int_This_Ptr`、`Void_This_Ptr_Int`、`Void_This_Float_Float` 等），在 ARM64 端额外提供只读静态汇编通用转发桩（保存 `x0..x7` / `d0..d7` / `x8` 构造标准 `ArkVCallFrame`，分派后按返回值写回寄存器），**彻底解除“每新增一个虚槽就需在 C++ 手写 `TrampolineSlotPool<Tag, Sig, 8>`”的硬限制**，支持同一虚槽挂载任意数量 Mod 的优先级链式回调。
  3. **自动析构解绑与热重载归零**：
     - 挂载虚析构槽 `[0]/[1]`（或 `cocos2d::Node::cleanup`）监控实例销毁，对象释放或所属 Mod 卸载时自动回收 `ShadowVTable` 索引与共享克隆表，防止悬垂指针与内存泄漏。
- **避坑与红线**：严禁在非越狱 iOS 或 Android 上生成动态机器码；必须覆盖“同一实例被多个 Mod 先后 Hook 并乱序卸载后原 `vptr` 精确复原”及“虚析构触发时无 UAF”的 ASan/UBSan 回归。

#### `WP-2.1.0-B`：节点与引擎对象 `m_fields` 生命周期安全容器
- **涉及文件**：
  - 新增 `runtime/ui_service/ui_bridge/include/ui_service/node_fields_store.hpp` 与 `runtime/ui_service/node_fields_store.cpp`
  - 修改 [scene_handle_table.hpp](../../core/loader/include/ark/core/scene_handle_table.hpp)、[cocos_bridge.cpp](../../runtime/ui_service/cocos_bridge.cpp)、[ui_tree_service.cpp](../../runtime/ui_service/ui_tree_service.cpp)、[ui_bridge_module.cpp](../../runtime/ui_service/ui_bridge_module.cpp)
  - 修改 [sdk/idl/ui_tree.yaml](../../sdk/idl/ui_tree.yaml) 与 [sdk/cpp/ark_sdk.hpp](../../sdk/cpp/ark_sdk.hpp)
- **关键设计与实现要求**：
  1. **防 ABA 指针复用键设计**：以 `(raw_ptr, handle_generation)` 联合索引字段槽，同时接入 `cocos2d::Node::cleanup` / 析构链、`CocosBridge::on_node_invalidated`、`SceneExitPreEvent` 与 `ModUnloadEvent` 四重清理入口，杜绝 Cocos 复用同地址新节点读到旧 Mod 状态。
  2. **双语言零冲突隔离**：
     - **C++20 SDK**：提供 `ark::Fields<T>` 包装器（经由 `ArkUiTreeAPI` 新增 `get_or_create_field_blob` / `erase_field_blob` C-ABI，附带析构函数指针以支持非平凡 C++ 类型）；
     - **Lua SDK**：暴露 `ark.ui.fields(node_handle)`（自动绑定 `caller_mod_id(L)` 命名空间，返回该 Mod 专属的可持久化 Lua 表，跨回调稳定返回同一张表；节点失效或 Mod 卸载时自动 `luaL_unref` 释放，杜绝内存泄漏）。
- **验收标准**：CTest 验证节点销毁自动调用 C++ 析构器、Lua 表自动回收、多 Mod 同节点字段互不可见、同地址复用节点返回全新空表。

#### `WP-2.1.0-C`：统一可拦截 `Event v2` 与零头文件跨 Mod `Dispatch`
- **涉及文件**：
  - 升级 [typed_event_bus.hpp](../../runtime/host/base/include/host/typed_event_bus.hpp)、[mod_bus.hpp](../../core/include/ark/core/mod_bus.hpp) 与 `core/src/mod_bus.cpp`
  - 升级 [lua_event_dispatcher.hpp](../../runtime/script_host/include/script_host/lua_event_dispatcher.hpp) 与 [lua_event_dispatcher.cpp](../../runtime/script_host/lua_event_dispatcher.cpp)
  - 修改 [sdk/idl/core.yaml](../../sdk/idl/core.yaml)（新增 `ark.dispatch` / `ArkDispatchAPI` 与 `Event v2` 优先级/过滤器参数）
- **关键设计与实现要求**：
  1. **统一传播与拦截语义（`EventResult`）**：
     - 所有监听者统一按 `int32_t priority` 降序执行（同优先级保持注册顺序 FIFO）；
     - 引入两维语义返回标志：`ARK_EVENT_PROPAGATE (0)`、`ARK_EVENT_STOP (1 << 0)`（中止后续低优先级监听者）、`ARK_EVENT_CANCEL_DEFAULT (1 << 1)`（否决宿主默认行为；`Stop` 亦支持与 `CancelDefault` 组合）；
     - 兼容所有既有 `void` C++ 回调与旧 Lua 回调（旧 Lua 回调返回 `false` 自动映射为 `CANCEL_DEFAULT`，返回 `nil`/`true` 映射为 `PROPAGATE`）。
  2. **前置 `EventFilter` 零分配过滤**：
     - 在进入 Lua 栈封送（`lua_createtable`）前，在 C++ 侧按轻量过滤键（`scene_name`、`node_id`、`topic_prefix`、`song_id`）直接短路不匹配的订阅者；
     - 保持 `TypedEventBus::FastChannel<E>` 热帧（`PreFrameEvent` / `FrameTickEvent` / `PostFrameEvent`）零堆分配、零锁无订阅快路径，且 `audit_sdk_static.py` 中 `<= kFastSlotCapacity(64)` 门禁维持全绿。
  3. **零头文件跨 Mod `Dispatch` RPC**：
     - 提供 `ark.dispatch.register(channel, handler, opts?)` 与 `ark.dispatch.call(channel, payload)`（C-ABI 对应 `ArkDispatchAPI`），支持命名主题（如 `"ark.practice:get_range"`）+ 可选 32-bit FNV-1a 类型签名哈希校验；
     - 支持 C++↔C++、Lua↔Lua 与 C++↔Lua 透明同步请求/响应，目标未注册时返回清晰错误（`NotFound` / `nil, "handler_not_found"`），卸载提供者 Mod 时自动注销通道并防重入死锁。
- **验收标准**：`test_shadow_vtable_and_events_v2` 覆盖优先级排序、`Stop`/`CancelDefault` 拦截、过滤短路计数、C++/Lua 跨语种 `Dispatch` 往返与重入卸载安全；运行 `ark_bench_frame_hot` 确认 120fps 热帧路径无性能回退。

---

### Milestone `v2.2.0`：薄机制内核转型、受控引擎反射（`ark.reflect`）与 `ark_stdlib` 下沉
- **定位与目标**：打破“胖业务内核天花板”，将 `ArkBind` + `Shadow VTable` + `Event v2` 转化为免重签脚本可用的安全机制能力，冻结 `runtime/` 新增业务模块，把高变动 UI/玩法组合层下沉为可覆写的 `ark_stdlib`。
- **前置依赖**：`WP-2.0.0-B` + `WP-2.1.0-A/B/C`。
- **兼容性契约**：既有 `ark.*` Lua 接口签名 100% 保持；6 个 `examples/` 升级示范新范式，[test_legacy_mods.cpp](../../tests/test_legacy_mods.cpp) 持续回归旧写法。

#### 2026-12-03 工作区记录（`2.2.0-alpha`）

| 工作包 | 实现与范围 |
| --- | --- |
| WP-2.2.0-A | 新增 `engine_reflect`（`ARK_CAP_ENGINE_REFLECT = 1u << 15` / `ark.CAP_ENGINE_REFLECT`）与 `sdk/idl/reflect.yaml`（`ark.reflect.{classes,describe,wrap,hook_vmethod,unhook}`，`auto_gate: true`）。`arkbind_codegen.py` 在编译期彻底移除 `Access::Forbidden` 并排除所有 `reflect(forbidden)` 类（`UserData`、`ScorePolicy`、`HttpClient` 等），扩展 `cocos2d::Ref` / `cocos2d::Node` / `GameScene` / `SettingsLayerV2` 白名单字段与虚槽签名（含 `Float_This` 等 5 个新 `VCallSignature`）。`ReflectRef` 锁定 metatable、零裸地址暴露、代次防 ABA 校验；任何 `set`、非只读 `call` 或 `hook_vmethod` 经 `OnlineSyncIsolator::enforce_offline_reflect_guard` 强制要求 `ARK_SANDBOX_OFFLINE`、不可逆锁存 `NOT SAVED` 并物理阻断全部 `*.lowiro.com` 请求；Mod 卸载自动回收 Shadow VTable 并还原原 `vptr`。 |
| WP-2.2.0-B | 新增内嵌纯 Lua 5.4 只读标准库 `runtime/lua_stdlib/`（`init`、`event_helpers`、`layout_presets`、`ui_components`、`theme_kit`、`practice_kit`）及确定性打包脚本 `tools/pack_lua_stdlib.py`（接入 `check_generated_artifacts.py` 第 11 项门禁）；`LuaSandboxEnv` 拦截 `require("ark_stdlib.*")` 仅以纯文本加载并递归加挂只读代理表（禁止写与 `rawset`）。`audit_sdk_static.py` 冻结 `runtime/` 内核模块上限 `<= 27` 并新增反射编译期红线与 `ark_stdlib` 完整性门禁。全部 6 个 `examples/` 示例升级至 `2.0.0` v2.x 范式（声明式 `settings`、`ark_stdlib`、`ark.node-ids`、`Safe Area`、`ark.ui.fields`、`Event v2`、`ark.dispatch` RPC 及 `ark.theme.gemini_hakimi` 声明式 `.plist` 精灵图集），`test_legacy_mods.cpp` 持续全绿。 |

验收记录（2026-12-03）

- Windows `host-win64` 构建与全量 CTest 170 项通过（含 WP-2.2.0 新增 4 项反射/安全隔离/`ark_stdlib`/6 示例专项及全部 `test_legacy_mods` 回归），`host-win64-kernel` 精简内核构建与测试通过。
- `audit_sdk_static.py` 5 域全通过（含内核 `<= 27` 与反射红线门禁）、`check_generated_artifacts.py` 11 项门禁全通过、Python 工具单测 31 项全通过、Wiki VitePress 构建通过。
- `android-arm64` 与 `ios-arm64-cross` 交叉编译及 `verify-loader` 校验通过（真机运行标为待验证）。

#### `WP-2.2.0-A`：白名单驱动的受控引擎反射层（`ark.reflect`）
- **涉及文件**：
  - 新增 `runtime/lua_projection/reflect_lua_bind.cpp` 与 `sdk/idl/reflect.yaml`
  - 修改 [mod.manifest.schema.json](../../schemas/mod.manifest.schema.json)、[manifest.hpp](../../core/include/ark/core/manifest.hpp)、[manifest.cpp](../../core/src/manifest.cpp)（新增权限 `engine_reflect` / `ARK_CAP_ENGINE_REFLECT`）
  - 修改 [online_sync_isolator.hpp](../../runtime/sandbox_service/include/sandbox_service/online_sync_isolator.hpp) 与 [audit_sdk_static.py](../../tools/audit_sdk_static.py)
  - 新增测试 `tests/test_reflect_and_stdlib.cpp`
- **关键设计与实现要求**：
  1. **全量基于 `ArkBind` 白名单描述符，严禁裸地址运算**：
     - 仅允许通过受控对象句柄（`ArkNodeHandle`、`ArkSceneHandle` 或描述符返回的托管反射引用 `ReflectRef`，附带代次校验与强类型类 ID）读写 `reflection_descriptors.generated.hpp` 中声明的字段与方法；禁止暴露裸指针整数或任意偏移 `peek/poke`。
     - 核心 API：`ark.reflect.classes()`、`ark.reflect.describe(class_name)`、`ark.reflect.wrap(handle)`、`ref:get(field)`、`ref:set(field, val)`、`ref:call(method, ...)`、`ark.reflect.hook_vmethod(target, method_name, opts, fn)`（底层直接复用 `WP-2.1.0-A` Shadow VTable 与 `WP-2.1.0-C` `Propagate/Stop`）。
  2. **编译期 + 运行期双重安全合规门控**：
     - `ArkBind` 中标记 `reflect(forbidden)` 的类/成员（`UserData::is*Owned*`、`ScorePolicy::*`、官方登录/付费/IAP 与 `*.lowiro.com` 凭据路径）**根本不会生成进反射元数据表**，并在 `audit_sdk_static.py` 中新增静态红线校验；
     - 仅限白名单只读字段可在显式授权 `engine_reflect` 后于标准模式读取；**任何 `set`、非只读 `call` 或 `hook_vmethod` 均在 C++ 宿主层强制要求 `ARK_SANDBOX_OFFLINE`、立即锁存 `NOT SAVED` 并激活 `OnlineSyncIsolator` 硬阻断**，Lua 侧无法绕过。
- **验收标准**：负面安全测试验证标准模式写入/Hook 被拒、禁止类无法枚举/访问、无效/已销毁句柄拒绝解引用、离线模式反射 Hook 可拦截并改写虚函数行为且卸载后 100% 还原。

#### `WP-2.2.0-B`：`ark_stdlib` 业务标准库化、内核模块冻结与 6 个 `examples/` 升级
- **涉及文件**：
  - 新增 `runtime/lua_stdlib/`（如 `ui_components.lua`、`layout_presets.lua`、`theme_kit.lua`、`practice_kit.lua`、`event_helpers.lua`）及打包嵌入脚本
  - 修改 [lua_sandbox_env.cpp](../../runtime/script_host/lua_sandbox_env.cpp)（允许沙盒 `require("ark_stdlib.<name>")` 加载宿主签名/内嵌的只读标准库模块，独立于模组私有目录隔离边界）
  - 修改 [audit_sdk_static.py](../../tools/audit_sdk_static.py)（冻结 `runtime/` 内核模块数量上限 `<= 27`，阻止新增非底层机制类业务模块）
  - 升级 `examples/*` 6 个示例 Mod，并保持 [test_legacy_mods.cpp](../../tests/test_legacy_mods.cpp) 100% 通过
- **实现要求**：
  - 将可由 `ark.node-ids`、`AxisLayout`、`AnchorLayout`、`Safe Area`、`Event v2`、`m_fields` 与 `ark.reflect` 组合完成的高层 UI/主题/辅助组件沉淀进 `ark_stdlib`，避免继续膨胀 C++ 内核；
  - 6 个 `examples/` 示范使用 `mod.json` 声明式 `settings`、`ark.node-ids`、`AxisLayout`、`.plist` 图集、`m_fields` 与 `Event v2`，成为 v2.x 官方样板工程；
  - `ark.mod_manager` 现用 `L2-Regular.ttf` / `L2-Semibold.ttf` 与字体自愈逻辑保持原样不受影响。
- **验收标准**：6 个示例 Mod 在宿主沙盒回归全绿；`test_legacy_mods.cpp` 全绿；`audit_sdk_static.py` 内核冻结门禁通过。

---

### Milestone `v2.3.0`：玩法/练习/搭档深度闭环、移动端视觉内存治理与 Lua 内核破坏性瘦身
- **定位与目标**：直接解决 [SIX_CHARACTERS_LUA_MOD_FEASIBILITY.md](SIX_CHARACTERS_LUA_MOD_FEASIBILITY.md) 与 `历史审查记录` 中已识别的高价值实际痛点，补齐高刷全面屏手机上的纹理内存与帧耗时治理，并在早期开发阶段执行一次彻底的 Lua 内核破坏性瘦身。
- **前置依赖**：`WP-2.1.0-C` + `WP-2.2.0-A/B`。

#### 2026-12-03 工作区记录（`2.3.0-alpha`）

| 工作包 | 实现与范围 |
| --- | --- |
| WP-2.3.0-A | `ArkGameplayAPI` 升级至 v1.6（`get_eligibility`、`execute_preview_transaction`、`cancel_preview`、`prepare_segment_strict`）；实现只读 `GameplayEligibilitySnapshot`、基于 `(preview_id, scene_generation, chart_revision)` 的可确认暂停预览事务与原子回滚（不可逆锁存 `NOT SAVED`）、原地 A/B 严格截断（含跨 A/B 长条与低 FPS 越界运行时门控），以及 `0.25×–2.50×` 双级 PitchShift DSP 级联与 Stage-2 失败原子回滚至 `2.00×`（`ark.audio.get_rate_status()` 诊断码 `pitch_dsp_stage2_failed`）。`examples/ark.practice` 同步升级。 |
| WP-2.3.0-B | `ArkPartnerSkillAPI` 升级至 v1.1（`get_active_world_step_multiplier`、`get_display_override`、`get_selected_custom_display`、`ArkPartnerDisplayInfo`）；`ark.world` 仅在 `ARK_SANDBOX_OFFLINE` 自定义世界地图结算中按需经 ModBus 应用搭档世界步数倍率（标准模式/无激活技能/卸载后严格为 `1.0×`）；`bindings/arkbind/ui_game.arkbind` 补齐搭档/选曲只读反射元数据（`UserData`/`ScorePolicy`/`HttpClient` 保持 `reflect(forbidden)`）；`UiTreeService` 注入 `ark:partner/*` 语义 ID，原生标签桥接支持 `display_name`/`flavor_quote`/`skill_description` 与离线专属自定义三维数值，卸载/切换模式/场景退出时 100% 还原原文本。 |
| WP-2.3.0-C | `CocosBridge` 按 Mod 追踪图集与独立贴图估算 RGBA8888 显存及活跃引用计数、支持 64 MiB 软预算 LRU 淘汰与场景退出/Mod 卸载自动调用 `TextureCache::removeUnusedTextures()`；`ArkUiTreeAPI` 升级至 v1.5 新增句柄文本/查找与纹理治理方法；`ModResourceMetrics` 新增 `last_frame_time_us` / `frame_budget_overruns`（单 Mod `> 2.0 ms` 触发 `ark.perf.frame_budget_overrun:<mod_id>` `TraceMarker`）；内置管理器新增 `ui/perf_monitor.lua` 120Hz 性能与显存监控浮窗及工具箱纹理清理入口。 |
| WP-2.3.0-D | 破坏性拆除废弃 `ark.anim.*`（15 函数）、重复 `ark.mod_settings.*`（28 函数，统一至单轨 `ark.settings.*`）、遗留 `ark.mods.*`（9 函数 + `mods_lua_bind.cpp`）、10 个顶层魔术场景代理对象（24 闭包代理）+ 4 个历史场景别名 + `ark.Now` + `ark.scenes.{bind,pop}` + `LuaSceneRoleSpec`；消除 `ipc_lua_bind.cpp` 重复 JSON 编解码与工作区确认死代码（`partners`/`modes`/`history_service`/`song_select_service`）。手写 Lua 编组代码由 `8,196 LOC` 降至 `7,101 LOC`（`audit_sdk_static.py` 门禁收紧至 `<= 7,500`），Lua SDK 收敛至 45 命名空间 / 760 函数，全量示例/内置管理器/标准库/CTest 同步重构。 |

验收记录（2026-12-03）

- Windows `host-win64` 全量构建与 CTest 177/177 项通过（含 WP-2.3.0 新增 7 项资格/预览事务/2.50×保调/搭档步数与展示还原/纹理显存 LRU 与自动 GC/120Hz 帧预算与浮窗专项回归），`host-win64-kernel` 精简内核构建与 4/4 项测试通过。
- `audit_sdk_static.py` 5/5 域 0 失败（手写 Lua 编组 `7,101 LOC <= 7,500`、内核模块冻结 `27 <= 27`、反射编译期红线全绿）、`check_generated_artifacts.py` 11/11 项门禁全通过、Python 工具单测 31/31 项全通过、Wiki VitePress (`2.3.0-alpha`) 构建通过。
- `android-arm64` 与 `ios-arm64-cross` 交叉编译及双端 `ark_patcher.py verify-loader` 校验通过（真机实测标为待验证）。

#### `WP-2.3.0-A`：玩法资格快照、可确认预览事务、严格 A/B 区间与 `2.50×` 保调管线
- **涉及文件**：[gameplay_timing_service.cpp](../../runtime/gameplay_service/gameplay_timing_service.cpp)、[gameplay_seek.cpp](../../runtime/gameplay_service/gameplay_seek.cpp)、[gameplay_chart.cpp](../../runtime/gameplay_service/gameplay_chart.cpp)、[fmod_audio_service.cpp](../../runtime/audio_service/fmod_audio_service.cpp)、[sdk/idl/gameplay.yaml](../../sdk/idl/gameplay.yaml)、[sdk/idl/lua_services.yaml](../../sdk/idl/lua_services.yaml)。
- **实现要求**：
  1. **只读 `GameplayEligibilitySnapshot`**：统一上报当前局模式（`normal_single` / `world` / `course` / `linkplay` / `special_scene` / `challenge` / `degraded`）及拒绝原因，消除 Mod 靠脆弱场景名猜测可练习资格的问题。
  2. **可确认的暂停预览事务**：为热换谱、原地 `prepare_segment` 与 `seek` 引入 `(preview_id, scene_generation, chart_revision)` 事务语义：返回明确确认结果（停稳在目标毫秒且音频保持暂停），失败时原子回滚预览状态；一旦发生游玩态变更即不可逆维持 `NOT SAVED`。
  3. **原地 A 前判定跳过与可选 B 严格边界**：让原地 `prepare_segment` 复用编译期 A 前判定截止处理（含跨 A 的 Hold/Arc 仅跳过 A 前判定点），并支持可选的严格 B 截止策略（B 之后不产生 Tap/ArcTap/Hold/Arc 结算）。
  4. **统一 `0.25×–2.50×` 变速保调管线**：协同放开逻辑时钟、流速补偿、FMOD 双级 PitchShift DSP、预排程音效与 BGM 替换的 `2.01×–2.50×` 区间，并在双级 DSP 创建失败时自动安全回滚至 `2.00×` 并返回诊断错误码。
- **验收标准**：新增专项 CTest 覆盖 6K、负 `AudioOffset`、跨 A/B 长条、快速拖动取消回滚、`2.50×` 音画倍率校验与 `NOT SAVED` 不可逆锁存。

#### `WP-2.3.0-B`：搭档世界步数倍率与合规原生展示桥接
- **涉及文件**：[extensions/partners/plugin.cpp](../../extensions/partners/plugin.cpp)、[extensions/world/plugin.cpp](../../extensions/world/plugin.cpp)、[sdk/idl/partners.yaml](../../sdk/idl/partners.yaml)、`bindings/arkbind/systems.arkbind`。
- **实现要求**：
  - 明确并落地工作区审查第 12 项（搭档世界步数倍率契约）：仅在离线/自定义规则沙箱下生效，严禁篡改官方服世界模式结算或绕过官方搭档所有权/觉醒校验；
  - 基于 `ArkBind` 补齐原生选曲/搭档界面元数据展示桥接（`display_name`、`flavor_quote` 与离线自定义三维数值展示），Mod 卸载时 100% 恢复原生外观与状态。

#### `WP-2.3.0-C`：移动端纹理内存治理与 120Hz 帧预算监控
- **涉及文件**：[cocos_bridge.cpp](../../runtime/ui_service/cocos_bridge.cpp)、[ui_tree_service.cpp](../../runtime/ui_service/ui_tree_service.cpp)、[mods_builtin/ark.mod_manager/ui/toolbox.lua](../../mods_builtin/ark.mod_manager/ui/toolbox.lua)。
- **实现要求**：
  - 为每个 Mod 的图集/贴图加载记录估算显存占用与活跃纹理数，在场景切换与 Mod 卸载时主动释放未引用精灵帧缓存（降低 iOS Jetsam 与 Android LMK 杀后台风险）；
  - 在内置管理器工具箱新增轻量性能监控浮窗（复用 `mod_metrics` + `TraceMarker`），按 120Hz（8.33 ms/帧）给出单 Mod 帧回调超预算（`> 2.0 ms`）实时告警。

#### `WP-2.3.0-D`：Lua 内核破坏性瘦身与冗余代码山清理
- **涉及文件**：`runtime/lua_projection/*`、`runtime/script_host/*`、`sdk/idl/{core,live_art,lua_services,ui_tree}.yaml`、`extensions/{live_art,modes,partners,story,world}/*`、`runtime/{history_service,song_select_service}/*`、`examples/*`、`mods_builtin/ark.mod_manager/*`、`runtime/lua_stdlib/*`、`tests/*`、`tools/audit_sdk_static.py`。
- **实现要求（严格遵循破坏性更新原则：用更优新机制替代旧包袱，同步重构所有受影响代码、测试与文档）**：
  1. **拆除已废弃 `ark.anim.*` 别名命名空间**：彻底移除 `live_art.yaml` 与 `extensions/live_art` 中的 15 个废弃 `ark.anim.*` 函数，统一收归 `ark.live_art.*`。
  2. **破坏性瘦身 `scenes_lua_bind.cpp` 与 `LuaSceneRegistry`**：移除 10 个顶层魔术场景代理对象（`ark.GameScene`/`ark.SongSelect`/`ark.Results` 等 24 个重复 `SceneObject` 属性闭包代理）、4 个顶层历史别名（`StartScene`/`MainMenuScene`/`SongSelectScene`/`NormalGameResultScene`）、`ark.Now`、`ark.scenes.bind`/`pop`、扩展 `LuaSceneRoleSpec` 桥接以及 `LuaSandboxEnv` 的每 Mod 场景延迟物化钩子；精简 `ark.scenes` 仅保留核心场景栈与自定义场景原语（`current`/`of`/`list`/`register_type`/`unregister_type`/`list_types`/`open`/`close`/`return_to_start`/`purge_caches`），业务数据统一走直连域 API（`ark.game.*`/`ark.song_select.*`/`ark.results.*`/`ark.ui.get_by_id`/`ark.reflect.*`）。
  3. **统一 `ark.settings` 与 `ark.mod_settings`**：彻底删除重复的 28 函数 `ark.mod_settings.*` 命名空间与双轨同步样板，将配置面板与声明式/命令式 Mod 设置统一收口至单一 `ark.settings.*`（默认面向当前 Mod 作用域并支持可选 `mod_id` 及 `"@native"` 原生设置页目标），清除 6 个 `examples/` 中全部冗余双向同步胶水。
  4. **移除被 `ark.dispatch` / `ark.events` / `ark.manager` / 沙盒 `require()` 取代的 `ark.mods.*` 遗留命名空间**：删除 `mods_lua_bind.cpp` 及 `LuaModInteropRegistry` 中冗余的全局表导出与独立事件总线，仅保留 `ark.dispatch` 端点生命周期追踪。
  5. **消灭重复 JSON 编解码与工作区死代码**：清除 `ipc_lua_bind.cpp` 与 `mods_lua_bind.cpp` 各自手写的重复 JSON↔Lua 编解码器，复用单一 `lua_json_codec`；同步清理工作区审查中确认的无效死代码（`partners` 空 `BackgroundCharacter` 回调与非必要前置键、`modes` 空 `on_results_enter`、`history_service` 死 `escape_field`、`song_select_service` 死 `read_song_id_from_ptr`）。
  6. **收紧静态门禁并重构测试与文档**：大幅下调 `tools/audit_sdk_static.py` 手写 Lua 编组 LOC 上限，同步升级 `examples/`、`mods_builtin/`、`runtime/lua_stdlib/`、受影响 CTest 与 Wiki/README/API 文档。

---

### Milestone `v2.4.0`：开发者工具链 2.0、真机无线热调试与跨版本重定位 2.0
- **定位与目标**：在引入 Wasm 之前将端到端开发、真机调试、自动跨版本适配与签名供应链升级到工业级成熟度，让 Lua / C++ / 未来 Wasm 作者共享同一套零摩擦工具链。
- **前置依赖**：`WP-2.0.0-B` + `WP-2.1.0-C`。

#### 2026-12-03 工作区记录（`2.4.0-alpha`）

| 工作包 | 实现与验收证据 |
| --- | --- |
| `WP-2.4.0-A` | `ark dev --watch` 通过配对会话提交 Lua、清单和 `.plist` 增量，设备端复用安装事务与 `reload_mod`。内置管理器授权指定 Mod，远程 Inspector 与 DAP 使用该会话。操作步骤见 [真机 Lua 调试指南](../VSCODE_DEBUGGING.md)。 |
| `WP-2.4.0-B` | 联合评分接入 ArkBind RTTI 继承元数据、虚表邻居、字符串与浮点引用和 ARM64 控制流。合成 ELF 数据集正确恢复 24/24 项，6/6 个双候选项均被禁用。迁移报告保留 `disabled_reason`。 |
| `WP-2.4.0-C` | 包检查、导入与 Profile 安装读取本地 [Ed25519 信任锚与吊销列表](../AMOD_PACKAGE_SPEC.md#本地信任锚轮换与吊销)。诊断 ZIP v2 导出结构化启动/崩溃状态、CapabilityGraph 快照、ArkBind Profile 与 AOT 覆盖报告以及前五个耗时 Mod 的匿名回调统计。 |

自动化验收覆盖 SDK 静态审计、11 项生成物门禁、31 项 Python 工具测试、7 项离线工具链测试、Windows Release 的 177 项 CTest，以及 Android arm64 和 iOS arm64 交叉构建与双端 `verify-loader`。Wiki 渲染构建通过。

Windows 验收中复现了旧版 120Hz 性能用例的偶发失败。该用例改用可控耗时的测试回调，保留对超预算计数、TraceMarker 和 HUD 的检查。定向用例连续 12 次通过，随后全套 Host CTest 通过。

真机验收待执行，范围包括 Android 无线 ADB 与 iOS 开发转发、增量推送后的 Lua 模块断点、节点命中及高亮。

#### `WP-2.4.0-A`：`ark dev` 无线实时热重载、远程节点检查器与 DAP 2.0
- **涉及文件**：[ark_cli.py](../../tools/ark_cli.py)、[ark_dev_cli.py](../../tools/ipc_client/ark_dev_cli.py)、[ark_dap_adapter.py](../../tools/ipc_client/ark_dap_adapter.py)、`runtime/ipc_service/`。
- **实现要求**：
  - `ark dev --watch`：监听本地模组目录（`.lua`、`mod.json`、`.plist`），先在电脑端执行 `mod.json` Schema + Lua 语法预检，再通过配对令牌认证的 JSON-RPC 2.0 增量推送至真机并触发 `reload_mod`；
  - 新增远程 UI 调试 RPC（`dev` 作用域强门控）：`ui.dump_tree`、`ui.hit_test`、`ui.highlight_node`、`events.trace_snapshot`，支持在 PC 终端或 VS Code 中实时查看手机端 `ark.node-ids`、布局包围盒与 `Event v2` 监听链；
  - 升级 Lua DAP 支持模块化 `require()` 子文件精确断点映射与热重载后断点自动重绑。

#### `WP-2.4.0-B`：基于 `ArkBind` 语义指纹的跨版本重定位 2.0
- **涉及文件**：[upgrade_game_version.py](../../tools/upgrade_game_version.py)、[ark_patcher.py](../../tools/patcher/ark_patcher.py)、[test_offline_toolchain.py](../../tools/test_offline_toolchain.py)。
- **实现要求**：
  - 将 `upgrade_game_version.py` 的匹配器从固定字节窗口升级为多信号联合评分：消费 `ArkBind` 语义元数据（RTTI 继承图 + 虚表邻域槽位指纹 + 常量字符串/浮点字面量交叉引用 + 规范化 ARM64 CFG 哈希）；
  - 在 `test_offline_toolchain.py` 中建立**合成编译器变异测试集**（模拟寄存器重分配、结构体插入 8B/16B 填充、函数内联边界变化）：要求高置信度恢复率 `>= 95%`，且任何存在双候选歧义的项 **0% 静默误判**（强制输出 `"disabled": true` 并写明降级原因）。

#### `WP-2.4.0-C`：`.amod` 签名信任链公钥轮换与诊断包 2.0
- **涉及文件**：[amod_package.cpp](../../runtime/data/amod_package.cpp)、[amod_packager.py](../../tools/amod_packager.py)、[hot_reload_manager.cpp](../../runtime/mod_discovery/hot_reload_manager.cpp)。
- **实现要求**：
  - 在 Ed25519（Monocypher 4.0.3）信任锚中支持多公钥 `key_id` 轮换与本地吊销清单（Revocation List），保证旧签名包平滑过渡且泄露密钥可即时作废；
  - 扩充 `export_boot_and_crash_logs` 诊断 ZIP：附加只读 `CapabilityGraph` 快照、AOT 静态桥接命中率、`ArkBind` Profile 匹配报告、Top-5 高耗时 Mod 回调统计（严格脱敏，零账号/令牌/PII 信息）。

---

### Milestone `v2.5.0`：内嵌纯解释态 WebAssembly（W^X 安全）高算力扩展层
- **定位与目标**：在 100% 遵守非 Root Android 与非越狱 iOS W^X 红线的前提下，为偏好 C++20 / Rust 或需要密集计算（3D 轨道几何生成、大规模 `.aff` AST 变换、音频 PCM/DSP 处理）的作者提供 **一次编译、双端免重签热重载** 的原生级工程载体。
- **前置依赖**：`WP-2.1.0-C` + `WP-2.2.0-A` + `WP-2.4.0-A`。

#### 2026-12-03 工作区记录

| 工作包 | 实现与验收证据 |
| --- | --- |
| `WP-2.5.0-A` | WAMR 2.4.6 纯解释器接入启动和热重载，支持纯 Wasm 与 Lua/Wasm 入口的联合加载和清理。默认燃料 2,000,000 条指令，按 Mod 预留 16 MiB 线性内存，进程预留总量限制为 64 MiB。实例只执行显式、受燃料限制的回调。SDK 审计、11 项生成物门禁、31 项 Python 工具测试、179 项 Windows CTest、Android arm64 与 iOS arm64 交叉构建及双端 `verify-loader` 通过。 |
| `WP-2.5.0-B` | SDK IDL 生成 `ark` Wasm Host Imports 与 C/C++ Guest SDK。Lua 使用 `ark.wasm.call` 同步调用同一 Mod 的导出，二进制请求与响应共享缓冲协议。帧回调走既有事件总线。导入层校验 Guest 地址、权限、线程和调用预算，ArkBind 元数据查询走离线隔离门控。179 项既有测试与新增导入回归均通过，含 Lua 调用归属检查；双端构建与 `verify-loader` 通过。 |
| `WP-2.5.0-C` | `ark new --wasm-cpp/--wasm-rust`、`ark build`（实测 Clang wasm32 构建 `examples/ark.wasm_visualizer` 生成 815B `mod.wasm` + Cargo `wasm32-unknown-unknown` 构建 Rust `no_std` 项目）、`ark pack`/`verify` 签名校验与 `ark dev --watch` 无线 `.wasm` 事务热更新全部就绪。新增加载前 Wasm v1 节表/向量计数校验 + WAMR 有界分配器（单次 68 MiB / 总量 96 MiB）拦截 31B Type-section OOM 炸弹并录入 `tests/fuzz/corpus/wasm_module/oom-type-count`。验收：`ark_fuzz_wasm_module` 跑满 **1,627,533 次（16s，峰值 RSS 277 MB）0 崩溃/0 OOM**；`host-win64` 182/182、`host-win64-kernel` 8/8、`host-clang-asan`（ASan+LSan+UBSan）**182/182** 全部通过；`android-arm64` 与 `ios-arm64-cross` 构建及双端 `verify-loader` 通过；DrawNode 1,020 顶点批量提交实测 **Wasm `6.4 μs` vs Lua 表 `215.4 μs`（`33.7×` 加速比）**。 |

#### `WP-2.5.0-A`：纯解释态 Wasm 运行时集成、资源隔离与供应链锁定
- **涉及文件**：
  - 新增第三方源码目录 `third_party/wamr/`（或 `third_party/wasm3/`），同步更新 `third_party/SBOM.json`、`third_party/VENDOR_LEDGER.md` 与 `.gitattributes`（锁定 `-text`）
  - 新增 `runtime/wasm_host/`（含 `module.yaml`、`include/wasm_host/wasm_host_port.hpp`、`wasm_host_service.{hpp,cpp}`、`wasm_module.cpp`）并运行 `python tools/gen_module_topology.py`
  - 修改 [hot_reload_manager.cpp](../../runtime/mod_discovery/hot_reload_manager.cpp) 与 [mod.manifest.schema.json](../../schemas/mod.manifest.schema.json)（新增 `"wasm_entry"`、`"wasm_memory_limit_mb"` 字段）
- **选型与硬安全红线**：
  1. **选型准则**：优先采用 **WAMR 纯解释器配置**（`WAMR_BUILD_INTERP=1`、`WAMR_BUILD_FAST_INTERP=1`、`WAMR_BUILD_AOT=0`、`WAMR_BUILD_JIT=0`、`WAMR_BUILD_FAST_JIT=0`、`WAMR_BUILD_LIBC_WASI=0`；或轻量 `wasm3` 备选）——必须确保编译产物**零 `mmap(PROT_EXEC)` / 零 `mprotect(PROT_EXEC)` / 零 `RWX`**，通过 `audit_sdk_static.py` 强制门控。
  2. **确定性资源与崩溃隔离**：
     - **指令燃料看门狗（Fuel Metering）**：单次回调默认上限 `2,000,000` 条 Wasm 指令（可按配置在安全上限内调节），耗尽立即安全中止回调并记入错误计数；
     - **线性内存硬顶**：每 Mod 默认上限 `16 MB`（全局硬顶 `64 MB`），防止恶意或失控分配触发 iOS Jetsam；
     - **Trap 零进程崩溃**：越界访存、`unreachable`、除零、栈溢出全部在运行时捕获，写入 `CrashBreadcrumb`，连续触发时由 `CrashGuard` 精准隔离该 Mod，绝不拖垮游戏进程；
     - **零宿主机直连权限**：不向 Guest 暴露宿主机文件系统或 Socket WASI，所有资源/存储/网络访问必须经由受权限与 `OnlineSyncIsolator` 门控的 Host Imports。

#### `WP-2.5.0-B`：IDL 单源 Wasm Host Imports、Guest SDK 与 `Lua + Wasm` 混合 Mod
- **涉及文件**：
  - 扩展 [sdk_idl.py](../../tools/sdk_idl.py) 与新增 `tools/sdk_wasm_codegen.py`
  - 生成 `runtime/wasm_host/generated/idl_wasm_imports.generated.hpp`、`sdk/wasm/c/ark_wasm.h`、`sdk/wasm/cpp/ark_wasm_sdk.hpp`（可选 `sdk/wasm/rust/ark_wasm/` crate 骨架）
  - 修改 [lua_script_host.cpp](../../runtime/script_host/lua_script_host.cpp) 与 `runtime/lua_projection/`（支持同一 Mod 内 Lua 与 Wasm 通过共享二进制缓冲或 `Dispatch` 零 JSON 高速互通）
- **关键设计与实现要求**：
  1. **IDL 单源生成，拒绝第二套手写胶水**：从现有 `sdk/idl/*.yaml` 自动生成线性内存边界校验（`wasm_runtime_validate_app_addr`）+ Host Import 转发胶水，覆盖核心机制域：`VFS`、`UiTree`/`ark.node-ids`/`LayoutEngine`/`m_fields`、`Event v2`/`Dispatch`、`DrawNode` 批量顶点直拷（直接从 Wasm 线性内存零逐元素表解包提交 `DrawVertex[]`，较 Lua 提速 10–50×）、`ChartPipeline` 批量谱面变换、`Audio` PCM/DSP、`ModStorage` 与离线门控 `ArkBind` 反射。
  2. **混合 Mod 模式**：支持单 Mod 同时声明 `"entry_script": "main.lua"`（负责轻量 UI 与面板编排）与 `"wasm_entry": "compute.wasm"`（负责每帧几何/谱面/DSP 热点算力），共享 `mod_id` 权限、离线沙箱状态与一键热重载生命周期。

#### `WP-2.5.0-C`：`ark` CLI Wasm 工具链、示范基准与 Fuzz 安全验收
- **涉及文件**：[ark_cli.py](../../tools/ark_cli.py)、[amod_packager.py](../../tools/amod_packager.py)、新增示例 `examples/ark.wasm_visualizer/`（或基准样例）、新增测试 `tests/test_wasm_host.cpp` 与模糊测试目标 `tests/fuzz/fuzz_wasm_module.cpp`。
- **实现要求**：
  - `ark new --wasm-cpp` / `ark new --wasm-rust`、`ark build`（封装 `clang --target=wasm32-unknown-unknown` / `cargo build --target wasm32-unknown-unknown` + 可选 `wasm-opt`）、`ark pack`（将 `mod.wasm` 纳入 `.amod` SHA-256 清单与 Ed25519 签名）、`ark dev --watch`（支持 `.wasm` 无线热替换）；
  - 安全与性能验收：`fuzz_wasm_module` 喂入畸形字节码/越界内存/死循环/超额内存声明零崩溃；`host-win64`、`host-clang-asan`、`android-arm64`、`ios-arm64-cross` 全平台构建与 `verify-loader` 通过；给出 DrawNode 1000+ 顶点批量提交相对 Lua 表的实测加速比记录。

---

### Milestone `v3.0.0`（顺延以 `v2.6.0-alpha` 发布）：Android `0400` 只读私有 DCL、iOS `CS_DEBUGGED` 自适应与全平台收口
- **定位与目标**：在 `v2.5.0` 完成全套双端免重签底座后，按平台真实能力边界分层解锁进阶原生直通，并完成全平台集成验收（按当前内测版本顺延约定以 **`2.6.0-alpha`** 发布，不跳升 `3.0.0`）。
- **前置依赖**：`v2.5.0` 全量验收通过。

#### 2026-12-03 工作区记录（`2.6.0-alpha`）

| 工作包 | 实现与验收证据 |
| --- | --- |
| `WP-3.0.0-A`（Android `0400` 私有 DCL） | 新增 `PrivateNativeDclStore`（`runtime/data/private_native_dcl.{hpp,cpp}`）与 Android `getFilesDir()` 私有目录解析（`android_jni_entrypoint.cpp` / `android_runtime_config.cpp` / `android_native_plugins.cpp`）：对通过 Ed25519 签名（`allow_native_code == true` 且未在 `amod_revocations.json` 吊销）、`loader_api`、`native_abi`、ELF64 AArch64 魔数与 SHA-256 核验的 `.amod` 原生扩展，按 `open(O_WRONLY\|O_CREAT\|O_EXCL\|O_NOFOLLOW\|O_CLOEXEC, 0600)` → `fsync` → `close` → `chmod(0400)` → 原子 `rename` → `lstat` 锁定 `native_cache/<sha256>.so` 严格只读位，`dlopen` 前再次复验 `0400` 权限、UID 与 SHA-256。新增默认关闭的高风险开关 `allow_unbundled_native_extensions`（持久化于 `mods_state.dat`，无签名备份排除原生二进制且恢复严禁静默提权并清理过期证明），同步开放受 `ark.mod_manager` 专属门控的 `ark.manager.{allow_unbundled_native_extensions,set_allow_unbundled_native_extensions,platform_security_status}`（Lua SDK 46 命名空间 / 764 函数）与工具箱二次确认入口。 |
| `WP-3.0.0-A`（iOS `CS_DEBUGGED` 自适应） | 新增纯跨平台策略头 `core/include/ark/core/ios_debug_mode.hpp`，在 `platforms/ios/ios_hal.mm` 中通过 `dlsym(RTLD_DEFAULT, "csops")` 运行时探测 `CS_DEBUGGED`（零私有 `.tbd` 链接依赖，探针失败默认 fail-closed）：常规免越狱环境保持 `wx-static-bridge` / `wx-vtable-only`（零运行时改码 + 纯解释态 Wasm）；探测到 `CS_DEBUGGED` 时切入 `cs-debugged-hybrid` / `cs-debugged-dynamic`，AOT 静态桥接仍优先覆盖既有位点，未覆盖位点通过严格两阶段 W^X（`RW` → `sys_icache_invalidate` → 单向 `RX`，全仓 0 RWX）解锁动态回退，WAMR 始终保持纯解释态。诊断 ZIP v2 同步导出 `platform_security.json`。 |

全平台自动化验收记录（`2.6.0-alpha`，2026-12-03）：
- **静态与生成门禁**：`audit_sdk_static.py` 5/5 域 **0 失败**（`platforms/` 0 RWX、27 内核模块冻结、184/184 CTest 注册）、`check_generated_artifacts.py` **11/11 PASS**、`test_tools_suite.py` **31/31 OK**、`ark_cli.py --self-test` PASS、VitePress Wiki (`2.6.0-alpha`) 构建通过。
- **宿主机与安全回归**：Windows MSVC `host-win64` **184/184 PASS**、`host-win64-kernel` **8/8 PASS**；WSL Clang `host-clang-asan`（ASan+LSan+UBSan，含真 POSIX `chmod(0400)` + `lstat` 校验）**184/184 PASS**；WSL `host-clang-fuzz` 冒烟（`ark_fuzz_wasm_module` 98,215 次 / 11s / 156 MB RSS、`ark_fuzz_amod_zip` 8,874 次 / 13s / 232 MB RSS，0 崩溃 / 0 OOM）。
- **双端交叉构建与校验**：`android-arm64`（`libarkloader.so`，16KB 页对齐 + 导出表干净）与 `ios-arm64-cross`（`libarkloader.dylib`，`@rpath/libarkloader.dylib` + 仅导出 `_ark_get_host_api`）构建及 `verify-loader` 全部通过（Android 14+ 真机 Safer DCL 与 iOS SideStore/StikDebug 真机 `CS_DEBUGGED` 实测标为待验证）。

#### `WP-3.0.0-A`：Android `0400` 只读私有 DCL 与 iOS `CS_DEBUGGED` 自适应
- **涉及文件**：[android_native_plugins.cpp](../../platforms/android/android_native_plugins.cpp)、[ios_hal.mm](../../platforms/ios/ios_hal.mm)、[hot_reload_manager.cpp](../../runtime/mod_discovery/hot_reload_manager.cpp)。
- **实现要求**：
  - **非 Root Android 免重签原生加载**：在用户显式开启“允许未内置签名原生扩展（高风险）”授权且通过 `.amod` Ed25519 签名与 SHA-256 完整性校验后，将包内 `lib*.so` 写入应用私有目录 `/data/user/0/<pkg>/files/native_cache/<sha256>.so`，完成 `fsync` 与 `close` 后立即调用 `chmod(path, 0400)` 锁定严格只读权限（严守 Android 14+ Safer DCL 不变量），再调用 `dlopen` 加载。
  - **非越狱 iOS 运行时探测**：通过 `csops` 探测进程是否处于 `CS_DEBUGGED` 调试态（如 SideStore JIT / StikDebug / LiveContainer 环境），默认无 JIT 时保持全静态桥接 + Shadow VTable + 纯解释 Wasm 模式；处于调试态时可选择性解锁扩展动态能力。
  - 完成全平台（Host MSVC / Host Clang ASan+UBSan / Host Fuzz / Android arm64 / iOS arm64）集成验收并以 `2.6.0-alpha` 发布（暂不跳升 `3.0.0`）。

---

## 2.6 开发启动指引

当前版本为 `2.7.1-beta`。Wasm Mod 的构建、签名包与热重载入口见 [Wasm Mod 开发指南](../WASM_MODS.md)。

### `v2.0.0` 历史落地顺序

准备进入下一阶段开发时，建议按以下最小闭环顺序推进 `v2.0.0`，每完成一个子包即独立提交并跑通全套门禁：

1. **第一步 — 启动 `WP-2.0.0-A`（低耦合、立即可验）**：
   - 先把 [macho_ipa.py](../../tools/patcher/macho_ipa.py) 中与容器格式无关的 ARM64 桩生成逻辑抽离到 `tools/patcher/aot_bridge_emitter.py`，确保现有 iOS 单测 100% 回归通过；
   - 升级 [ios_static_bridge.hpp](../../core/include/ark/core/ios_static_bridge.hpp) 为 `aot_static_bridge.hpp`（v1/v2 双兼容），随后落地 `elf_aot_bridge.py` 16KB 对齐 `PT_LOAD` 注入与 [android_hal.cpp](../../platforms/android/android_hal.cpp) 运行时绑定。
2. **第二步 — 启动 `WP-2.0.0-B`（核心杠杆，解锁 `2.1 ~ 2.5`）**：
   - 先在 `bindings/arkbind/` 建模 `cocos312` + `ui_game` 两个最小域跑通 `arkbind_codegen.py` → `ResolvedBindings` / `View` / `reflection_descriptors` / `aot_bridge_manifest` 全链路；
   - 再迁入 `gameplay` + `systems`，接入 `migrate_binding_profile_v3.py` 校验 5 份 Profile 零字段丢失，最后将 `arkbind` 加入 `check_generated_artifacts.py` 第 10 项门禁。
3. **第三步 — 完成 `WP-2.0.0-C` 并冻结 `v2.0.0-alpha` 基线**：
   - 审计 C-ABI 边界并导出 `ArkBind` 反射/虚表元数据查询接口，立即为 `WP-2.1.0-A`（Shadow VTable）铺平道路。

---

## 3. AI 代理每阶段通用验收清单

每完成一个 Milestone，AI 代理在交付前必须按序核对：
1. [ ] 新增/修改的第三方源码已录入 `third_party/SBOM.json` 与 `third_party/VENDOR_LEDGER.md`，Windows 与 Linux 字节哈希一致。
2. [ ] `python -B tools/check_generated_artifacts.py` 全部 11 项门禁输出 `[PASS]`。
3. [ ] `python -B tools/audit_sdk_static.py` 返回 `0`（无越层 include、无裸偏移、无断裂文档链接）。
4. [ ] `python -B -m unittest discover -s tools -p test_tools_suite.py` 全部通过。
5. [ ] `ctest --preset host-win64 --parallel 8 --output-on-failure` 全部通过，且新增功能或修复缺陷均附带**可独立触发原 Bug 的回归测试用例**。
6. [ ] 若修改了平台层、内核连接或打包器，`android-arm64` 与 `ios-arm64-cross` 编译零错误，且真机或模拟包验证步骤已记录在提交说明或对应测试报告中。
