# ArkModLoaderDev 架构审查、手游限制可行性评估与演进规划（对标 Geode SDK）

> **审查基线**：`ArkModLoaderDev` `1.3.1-alpha`（提交 `b40d025`）  
> **约束前提**：**非 Root Android（API 29–35+）与非越狱 iOS（ARM64 严格 W^X + AMFI 代码签名）手游环境**；**不引入中心化商店分发**；聚焦 **架构解耦（Architecture）、移动端可用性（Usability）、跨版本/跨平台适配性（Adaptability）**。

---

## 摘要

从代码组织与工程规范来看，`ArkModLoaderDev` 已经打下了扎实的基础设施底座：四层单向依赖与静态门禁（`tools/audit_sdk_static.py`）、非越狱 iOS 下的 `__ARK_TEXT` + `__ARK_DATA` 离线 4 字节 AOT 静态桥接（[ios_static_bridge.hpp](../core/include/ark/core/ios_static_bridge.hpp#L19)）、按 Build-ID / `LC_UUID` 匹配的外部 `BindingProfile`、官方服 `*.lowiro.com` 隔离沙箱（[online_sync_isolator.hpp](../runtime/sandbox_service/include/sandbox_service/online_sync_isolator.hpp#L1)）以及内嵌纯 ANSI C Lua 5.4.7 沙箱。

然而，若以 **Geode SDK**（同样面向闭源 C++ / Cocos2d-x 游戏 *Geometry Dash* 的现代标杆框架）作为演进目标，结合手游非 Root / 非越狱的系统约束重新审视，当前项目面临两个核心问题：
1. **桌面端模式不可照搬**：非越狱 iOS 绝对禁止从可写目录 `dlopen` 动态库，也禁止运行时写入可执行内存；因此“把核心拆空、指望玩家像桌面端那样直接安装 `.so`/`.dylib` 原生插件”在免重签手游场景下无法成立。
2. **当前形成了“胖业务内核 + 窄业务 API”**：`runtime/` 内置 27 个重型业务模块，C++ 绑定靠 4 处手工代码同步，UI 缺乏节点 ID 与自动布局，非越狱 iOS 存在多 `.dylib` 签名摩擦与外部 Profile 静态桩断层，且 `1.3.1-alpha` `HEAD` 仍存在若干会被移动系统杀后台放大的事务与调度缺陷。

本文先厘清移动系统的真实可行性边界，正面回答 **“胖内核 Lua 沙盒是否不可避免、如何给 Mod 作者释放极高自由度”**，随后列出架构不足与工程缺陷清单，并给出可执行的中近期与远期规划。

---

## 一、对标 Geode SDK：非 Root / 非越狱环境下的技术可行性边界

桌面端 Geode 的底层前提是“进程可随时 `LoadLibrary` 外部 `.dll`，且可随时申请可执行内存做运行时 Inline Hook”。在非 Root Android 与非越狱 iOS 上，需要把 Geode 的各项机制拆开评估：

| 架构机制（源自 Geode SDK） | 非 Root Android 现实限制 | 非越狱 iOS 现实限制 | 重新评估结论 |
| :--- | :--- | :--- | :--- |
| **纯微内核 + 外部 `.so`/`.dylib` 免重打包安装** | Android 10+ (API 29+) SELinux 禁止从可写目录直接加载（[android_native_plugins.cpp](../platforms/android/android_native_plugins.cpp#L108-L111)）；Android 14+ 要求文件先设 `0400` 只读且永不以可写可执行方式映射 | AMFI 内核强校验**绝对禁止**从 `Documents/` 加载任何 `.dylib`（[ios_native_plugins.mm](../platforms/ios/ios_native_plugins.mm#L81-L97)）；新增原生二进制必须放入 `Frameworks/` 并随 IPA 重签 | **不可照搬**。在双端免重签前提下，运行时热插拔必须依托 W^X 安全载体（字节码/解释器/数据），不能指望外部 `.dylib` |
| **TulipHook 式运行时任意地址 Inline Hook** | `mprotect(RWX)` 易被严格 SELinux `execmem`/`execmod` 拦截；ARM64 **xOM（仅执行内存）** 禁止裸读 `.text`；PC 转译模拟器（Houdini/NDK Translation）易出现 JIT 块失步 | 无调试器挂载（零 JIT）时，内核硬件级 **W^X 不可逆**：代码页改写即失活，匿名页无法 `RW -> RX` | **不可照搬**。运行时动态挂钩应收敛至 **VTable 数据页替换 / Shadow VTable**；非虚函数挂钩必须走 **离线 AOT 静态桥接** |
| **Broma 式声明式单源绑定与类视图生成** | 编译期 / 打包期在宿主机运行，运行时仅读只读数据表 | 同左，且可统一推算 Apple `libc++` 交替布局偏移差 | **100% 可行（高价值）**。消灭手写胶水并打通自动化跨版本升级 |
| **`node-ids` + `AxisLayout` / `AnchorLayout`** | 纯数据标签与既有 Cocos2d-x 虚表调用，零系统权限依赖 | 同左 | **100% 可行（高价值）**。解决多 Mod UI 重叠与异形屏/Safe Area 适配 |
| **`m_fields` 节点实例附加状态** | 基于节点指针表 + `Node::cleanup` 钩子自动回收，纯内存操作 | 同左 | **100% 可行（高价值）**。让脚本/原生 Mod 安全附着每实例状态 |
| **声明式 `SettingV3` + 可拦截 `Event v2` + `Result<T, E>`** | 纯内存数据结构与文件 I/O | 同左 | **100% 可行（高价值）**。显著提升稳定性、可配置性与跨 Mod 协作能力 |

> **核心认知**：在非 Root / 非越狱手游中，每次重打包并签名 2 GB+ 的 APK/IPA 对普通玩家成本极高（iOS 免费 Apple ID 还受每周 10 个 App ID 与 7 天续签限制）。因此，架构演进的方向不是“让玩家频繁重签装更多 `.so`/`.dylib`”，而是 **“一次打包注入通用底座，把免重签的扩展能力做到接近原生 C++ 的自由度”**。

---

## 二、核心架构命题：手游限制下“胖内核 Lua 沙盒”是否难以避免？如何给 Mod 作者更灵活的空间？

**结论：“免重签场景需要 W^X 安全的运行载体”是移动系统铁律，但“27 个重型业务服务组成的胖业务内核（Fat Business Kernel）”绝非不可避免。**

当前之所以出现“能力天花板”（例如 [SIX_CHARACTERS_LUA_MOD_FEASIBILITY.md](SIX_CHARACTERS_LUA_MOD_FEASIBILITY.md) 中暴露的：练习器倍速上限被锁在 `2.00×`、原地 Seek 无法跳过 A 前判定、原创角色无法接入原生搭档列表与三维数值结算），根源**不在于使用了 Lua**，而在于 **内核把“写死策略的高层业务功能”当成了边界，而不是把“受安全门控的底层引擎机制”暴露给作者**。

在不违背非 Root / 非越狱限制且不依赖中心化商店的前提下，可通过以下 **四大架构机制** 彻底打破“胖内核窄沙盒”困局，给 Mod 作者近乎 Geode 级的灵活度：

### 1. 从“胖业务内核”转向“薄机制内核 + `ArkBind` 全量受控对象反射”
- **机制与策略分离**：C++ 内核只负责底层机制（Hook 调度、VFS、资源句柄、主线程队列、CrashGuard）以及**唯一不可让步的硬策略 `OnlineSyncIsolator`**（只要 Mod 声明或触碰底层引擎反射/游玩期修改，即强制进入 `ARK_SANDBOX_OFFLINE`、锁存 `NOT SAVED`、硬阻断 `*.lowiro.com`）。
- **暴露底层引擎原语而非固定配方**：通过编译期 `ArkBind` DSL 自动生成带类型校验与生命周期守卫的引擎对象代理，将 `cocos2d::Node`、`Sprite`、`GLProgramState`、`CustomCommand`、`GameScene`、`LogicChart`、`ScoreState`、`CharacterAbility` 等核心类的字段读写、场景树挂载、渲染状态与虚函数调用直接映射出来。
- **业务标准库化**：将高变动、强业务语义的规则（如特定练习器状态机、自定义难度筛选器、皮肤主题模板、自定义搭档 UI 列表）从核心 C++ 移出或下沉为可由作者直接扩展/覆写的脚本标准库（Stdlib），让作者不再因为“内核没写这个开关”而卡死。

### 2. Shadow VTable 通用动态挂钩 + 脚本态子类化 + `m_fields`（双端 100% 免 JIT / 免重签）
- **利用数据页可写性突破代码页限制**：无论是 Android 还是非越狱 iOS，C++ 虚表指针（`vptr`）与虚表槽都位于数据内存或可重映射数据页，且对象实例在堆上分配。
- **通用虚表分派桩 + 堆上影子虚表（Shadow VTable）**：内核无需为每个具体游戏方法手写专属 C++ 胶水，只需在编译期预置按调用签名分类的通用跳板转发器，配合按实例复制替换的 **Shadow VTable**，即可允许高权限离线沙箱内的 Mod：
  - 在运行时动态 Hook **任意 RTTI 类的任意虚函数**，控制前置拦截、修改参数/返回值，或决定是否转发原实现；
  - 直接在脚本侧派生或代理特定游戏类实例，并配合随 `Node::cleanup` 自动销毁的 **`m_fields` 实例字典** 存储每节点状态。
- **收益**：在双端 100% 符合 W^X、零 JIT、零重打包的前提下，把“固定事件回调集合”升级为“全虚表可编程挂钩面”。

### 3. 嵌入纯解释态 WebAssembly（`Wasm3` / `WAMR` 解释器模式）——免重签的跨平台 C++20 / Rust 算力层
- **解决痛点**：Lua 5.4.7 适合编排 UI 与事件逻辑，但面对两类场景力不从心：一是偏爱静态类型 C++20/Rust 工程化的开发者；二是 3D 轨道几何生成、大规模 `.aff` AST 变换、音频 PCM/DSP 实时处理等密集计算（容易撞上 Lua 50 万指令看门狗上限）。
- **零权限跨端可行性**：纯解释执行模式的 WebAssembly 运行时（如 `Wasm3` 或关闭 JIT/AOT 的 `WAMR`）仅需数十 KB 体积，**完全不申请 `RWX` 内存、不触发任何动态代码签名校验**，在非越狱 iOS 上与 Lua 5.4.7 同等合法合规。
- **无缝衔接现有 C-ABI**：基于现有的 [sdk/c_api/](../sdk/c_api/ark_api.h) 与 [ark_sdk.hpp](../sdk/cpp/ark_sdk.hpp#L1) 为 Wasm 提供轻量宿主导出桥，开发者用 Clang/Emscripten/WASI SDK 将 C++20 或 Rust 代码编译为单一 `mod.wasm` 打入 `.amod` 包，即可实现 **一次编译，Android 与非越狱 iOS 双端免重签热加载**，同时享受线性内存越界硬件级沙箱隔离与远高于解释型脚本的数值吞吐。

### 4. 分层渐进的原生直通（Progressive Native Tier）——不以最严短板自我阉割
双端系统限制并非完全对称，不应为了迁就最严格的环境而封死另一端的能力上限：
- **非 Root Android 解锁免重签本地只读 DCL**：当前 [android_native_plugins.cpp](../platforms/android/android_native_plugins.cpp#L49-L55) 仅允许 `dlopen` 打包在 APK `lib/arm64-v8a/` 内的 `.so`。实际上（参考 Geode Android Launcher 与 Android 14+ Safer DCL 规则），只要不以可写可执行方式映射、不从外部公开存储直接加载，在用户通过高风险确认弹窗显式授权后，加载器可将 `.amod` 内的 `.so` 解压至应用私有目录 `/data/user/0/<pkg>/files/native_cache/<sha256>.so`，写完关闭文件描述符后立即 `chmod 0400` 设为严格只读再调用 `dlopen`，即可在**非 Root Android 上实现原生 C++ Mod 的免重打包加载**。
- **非越狱 iOS 双模自适应**：普通免越狱用户走“单 `libarkloader.dylib` + Lua / Wasm 免重签热加载”；对于确有硬核需求或已通过 SideStore / StikDebug / LiveContainer 持有调试权的用户，一方面提供 `ark patch-ipa --add-mod` 离线静态合入链路，另一方面在运行时探测 `CS_DEBUGGED` 状态动态放开高阶内联能力。

---

## 三、当前工作区（`1.3.1-alpha` HEAD）架构不足与具体工程缺陷

### 3.1 六大架构与系统兼容不足

#### 1. 物理拆分为 `1 + 8` 个动态库，在非越狱 iOS 侧载环境下制造不必要的签名摩擦
- **现状**：[CMakeLists.txt](../CMakeLists.txt#L14-L16) 与 [macho_ipa.py](../tools/patcher/macho_ipa.py#L11-L15) 将主加载器与 8 个第一方扩展构建为 **9 个独立 `.dylib` / `.so`** 塞入 `Frameworks/` 或 `lib/arm64-v8a/`。
- **缺陷**：源码层用 `sdk/c_api/` 隔离第一方扩展是极好的解耦实践，但**发布产物物理拆分为 9 个 `.dylib`** 在非越狱 iOS 生态下弊大于利——部分免费 Apple ID 侧载签名工具在处理嵌套二进制时会消耗每周仅 10 个的 App ID 配额并拖慢签名流程，且每个库各自承担 16 KB 页对齐体积损耗与 `dlopen` 初始化开销。

#### 2. Android Hook 后端（`android_hal.cpp`）存在 RWX 风险、活跳板页并发改写与 xOM 盲区
- **同时申请 `RWX` 与共享跳板页并发竞态**：[android_hal.cpp](../platforms/android/android_hal.cpp#L481-L512) 中 `patch_code_bytes` 直接调用 `mprotect(..., PROT_READ | PROT_WRITE | PROT_EXEC)`，易被 Android 14/15 严格 ROM 的 SELinux W^X 策略拒绝；且 `alloc_trampoline_slot_locked` 让多个 Hook 槽共享同一内存页——后安装的槽位会把**正在被其他线程执行的跳板页**临时改写权限，存在极难复现的多线程执行期崩溃隐患。
- **未防御 ARM64 xOM（Execute-Only Memory）**：[android_hal.cpp](../platforms/android/android_hal.cpp#L195-L253) 假定 `PF_X` 代码段天然可读，后续交由签名校验直接内存读取；若游戏后续启用 `--execute-only` 编译（`PF_X` 无 `PF_R`），读取 16 字节序言将直接触发 `SIGSEGV (SEGV_ACCERR)`。
- **离线重打包路径未完全利用 AOT 静态桥接**：国内音游社区大量玩家使用 PC 安卓模拟器（MuMu 等 `x86_64` 转译运行 `arm64`），运行时动态修改 `.text` 容易与二进制转译器（Houdini / NDK Translation）的 JIT 块缓存失步，而离线静态打桩则天然免疫此问题。

#### 3. 跨版本适配链路在非越狱 iOS 上存在“外部 Profile 失灵”断层，工具链未闭环
- **现状断层**：[AMOD_PACKAGE_SPEC.md](AMOD_PACKAGE_SPEC.md#L134-L150) 设计了外部 `.profile.json` 分发更新机制，期望游戏小版本升级后无需重编加载器。但在非越狱 iOS 上，`__ARK_TEXT` 静态桥接桩只能在离线运行 `ark_patcher.py patch-ipa` 时注入可执行文件（[macho_ipa.py](../tools/patcher/macho_ipa.py#L747-L780)）。若玩家拿新版 IPA 打包时还没有对应 Profile，打出的包就没有静态桥接段——事后补充外部 `.profile.json`，**68 个内联 Hook 与 4 处门控补丁依然全部不可用**。
- **工具割裂**：仓库已有相当完备的离线自动重定位分析脚本 [upgrade_game_version.py](../tools/upgrade_game_version.py#L1-L31)（支持 RTTI 提取、虚表对比与函数指令流匹配），但尚未与 [ark_patcher.py](../tools/patcher/ark_patcher.py#L1-L16) 串联，无法在打包未知新版 APK/IPA 时自动现场推导偏移并注入桥接段。

#### 4. `bindings/` 四重手写重复且未投影为可用类抽象，原生扩展样板代码过重
- **四重手工同步**：新增或调整一个游戏类字段/虚槽，必须手工同步 [targets.hpp](../bindings/game/targets.hpp#L1)（74.9 KB）、[node_abi.hpp](../bindings/cocos312/node_abi.hpp#L1)（22.3 KB）、[resolved_bindings.hpp](../bindings/game/resolved_bindings.hpp#L1)（28.7 KB）、[resolved_bindings.cpp](../bindings/game/resolved_bindings.cpp#L1)（73.8 KB）以及 [cocos_views.hpp](../bindings/game/views/cocos_views.hpp#L1) 等视图（约 116 KB），还需兼顾 Android 与 iOS `libc++` 布局（32B `std::function` 与交替 `std::string`）的偏移差。
- **原生 Hook 样板原始**：以 [partners/plugin.cpp](../extensions/partners/plugin.cpp#L24-L115) 为例，第一方扩展只能手写裸 `void*` 函数指针、全局 `std::atomic` 与 256 槽 `VtableNextTable`；内核侧 [TrampolineSlotPool](../core/include/ark/core/trampoline_slot_pool.hpp#L33-L154) 依赖编译期固定容量模板槽；[Arm64TrampolineBuilder](../core/include/ark/core/arm64_trampoline.hpp#L18-L50) 硬性要求 16 字节覆写，不支持短函数与首块含分支目标的函数，且缺少统一的 `m_fields` 实例附加存储。

#### 5. 触屏可用性、多 Mod UI 协同与移动端资源/包体控制不足
- **无标准节点 ID 与自动布局**：[UiTreeService](../runtime/ui_service/ui_bridge/include/ui_service/ui_tree_service.hpp#L95-L190) 依赖脆弱下标路径（如 `@ui::Button[0]`）与偏移查找，内置管理器 [ark.mod_manager/main.lua](../mods_builtin/ark.mod_manager/main.lua#L84-L150) 全靠硬编码像素尺寸（`801×691`）与手算 UTF-8 列宽排版；缺少对标 Geode `node-ids` + `AxisLayout` / `AnchorLayout` + 移动端 `Safe Area` 刘海/灵动岛适配，多 Mod 往同一界面加按钮必然互相遮挡或错位。
- **缺少启动期主动 Safe Mode 逃生手势**：非 Root Android（`Android/data` 在 Android 11+ 受限）与非越狱 iOS 下，若某款 UI Mod 未触发 `SIGSEGV` 但遮死了主菜单按钮或卡死交互，`CrashGuard` 不会激活，玩家在手机端极难自救。
- **配置注册与资源合批缺失**：[mod.manifest.schema.json](../schemas/mod.manifest.schema.json#L1) 缺少声明式 `settings` 与 `incompatibilities` 字段；[SettingsRegistry](../runtime/storage_service/include/storage_service/settings_registry.hpp#L21) 要求 Mod 运行后注册配置且内部重复维护了两套表；内置管理器自带 **21.1 MB** 双 TTF 字体；主题示例散装近 200 张未合批高清贴图，缺少构建期 `.plist` 精灵图集打包与 `<mod_id>/` 资源前缀隔离，推高手机端纹理内存（Jetsam 风险）与 DrawCall。

#### 6. 错误处理模型不统一，事件体系三源分裂
- **缺乏统一 `Result<T, E>`**：核心与运行时混用 `bool`、`0`、`std::optional` 与输出字符串参数，底层落盘失败极易被上层 `void` 接口或复用 `error_code` 吞没。
- **事件体系割裂**：内部 `TypedEventBus`、跨扩展 [ModBus](../core/include/ark/core/mod_bus.hpp#L37)（JSON + 二进制双轨）与 `LuaEventDispatcher` 各自为政，均缺少统一的监听器优先级排序、`Stop` / `Propagate` 消费拦截语义与 `EventFilter`。

---

### 3.2 当前 `HEAD` 已核实的运行时状态与数据安全缺陷（移动后台强杀高发）

在手机上切后台接电话、选文件时随时可能触发 Android LMK 或 iOS Jetsam 强杀进程，当前源码中以下已确认的事务、存档与生命周期缺陷会在移动端成倍放大（完整复现证据见 [WORKSPACE_CODE_REVIEW.md](WORKSPACE_CODE_REVIEW.md)）：

| 严重级 | 缺陷简述 | 源码位置 | 对手游用户的直接风险 |
| :---: | :--- | :--- | :--- |
| **P1** | 安装恢复中断重跑误判状态，递归删除刚还原的旧 Mod | [hot_reload_manager.cpp](../runtime/mod_discovery/hot_reload_manager.cpp#L222-L234) | 更新过程中切后台被系统杀掉，再次恢复中断直接丢失原有 Mod |
| **P1** | 读取新版 Schema 或 CRC 损坏存档前先置 `loaded=true`，后续保存用空桶覆写原文件 | [mod_storage_service.cpp](../runtime/storage_service/mod_storage_service.cpp#L77-L96) | 跨版本回退或半写损坏直接清空玩家/Mod 持久化配置 |
| **P1** | `write_file` 回退复制失败后复用同一 `ec` 删临时文件，清除错误并向 Lua 返回成功 | [mod_storage_service.cpp](../runtime/storage_service/mod_storage_service.cpp#L490-L500) | 磁盘满或权限异常时静默丢数据 |
| **P1** | `MainThreadDispatcher::drain()` 批量移出队列后无法被同帧卸载任务取消 | [main_thread_dispatcher.cpp](../runtime/host/main_thread_dispatcher.cpp#L193-L227) | 热重载或卸载 Mod 后，同帧旧回调仍在已释放资源上执行 |
| **P2** | 调度队列满返回 `0` 时，`NetService` 与 `FmodAudioService` 丢弃完成通知 | [main_thread_dispatcher.cpp](../runtime/host/main_thread_dispatcher.cpp#L18) | 网络/波形异步请求永久卡死无回调 |
| **P2** | `HotReloadManager` 开关/授权与 `Replay` PB 持久化丢弃写盘失败返回值 | [replay/plugin.cpp](../extensions/replay/plugin.cpp#L641) | 界面提示成功或 PB 更新，重启后回放文件缺失或授权失效 |
| **P2** | Android `Activity` 重建后 `sWindowProxyInstalled` 全局短路导致新窗口失灵 | [ArkPlatformBridge.java](../platforms/android/java/org/arkmodloader/bridge/ArkPlatformBridge.java#L686) | 折叠屏展开、分屏或切后台重建后管理器弹窗拦截与按键失效 |
| **P2** | `CapabilityGraph` 在注册表、扩展加载器、服务查询间三源复制同步不一致 | [WORKSPACE_CODE_REVIEW.md](WORKSPACE_CODE_REVIEW.md#L127) | 前置条件变化或降级后，权限/能力查询视图互相打架 |
| **P2** | `PlatformBridgeService::process_image` 非 JNI 后备路径返回纯色假 PNG | [WORKSPACE_CODE_REVIEW.md](WORKSPACE_CODE_REVIEW.md#L75-L79) | 宿主机/缺失桥接环境下返回成功却输出错误图片 |
| **P2** | `Replay` 写入允许 65535B 字符串但读取器硬限制 256/128B；`Partners` 倍率未接 `World` | [WORKSPACE_CODE_REVIEW.md](WORKSPACE_CODE_REVIEW.md#L81-L97) | 刚录制的回放重启即报错损坏；搭档世界倍率不生效 |
| **P2** | `third_party/` 缺少 `.gitattributes` 锁定 LF，Windows 检出致 SBOM 校验失败 | [WORKSPACE_CODE_REVIEW.md](WORKSPACE_CODE_REVIEW.md#L69-L73) | Windows 开发者本地执行静态审计误报红灯 |

---

## 四、下一步近期开发计划（v1.3.2 → v1.5）

遵循 **“先止血固本、再打通移动端触屏可用性与 UI 协同、接着闭环打包期自动适配与开发体验”** 的顺序推进，全程保持 C-ABI v2.0 与既有 Lua Mod 向后兼容：

### 阶段 1：`v1.3.2` — 移动端底层加固、单库聚合与 P1/P2 缺陷清零（1–2 周）
1. **建立内核 `ark::Result<T, Error>` 并修复全部已知数据/生命周期缺陷**
   - 统一封装 `[[nodiscard]] ark::Result`，抽取单一幂等 `InstallTransaction` 状态机消除单目录/归档/恢复三套割裂逻辑；
   - 修复 `ModStorageService` 损坏/高版本存档防覆盖与统一走 `atomic_write_file`；
   - 为每次 Mod 加载引入 `ModGenerationId`，`MainThreadDispatcher::drain()` 逐条执行前原子核验任务与所有者代次，并为网络/波形异步完成增加有界重投队列；
   - 同步修复 `CapabilitySnapshot` 单一发布源、Android `Activity` Window 代理重绑、`Replay` 长度契约与落盘检查、`process_image` 后备显式错误及 `.gitattributes`。
2. **新增静态聚合构建模式（`-DARK_MONOLITHIC_BUNDLE=ON`，iOS 默认启用）**
   - 源码与编译边界继续 100% 保持 8 个扩展只依赖 `sdk/c_api/`（保留 `audit_sdk_static.py` 审计），但在链接期支持通过符号前缀映射表将 8 个第一方扩展静态合入单一 `libarkloader.dylib` / `libarkloader.so`（仍受安全模式与内置扩展开关独立控制）。
   - **目标**：将非越狱 iOS 注入动态库从 9 个缩减为 **1 个**，大幅减轻免费证书侧载签名压力与体积开销。
3. **重构 Android Hook 内存管理（`android_hal.cpp`）**
   - 彻底移除 `PROT_READ | PROT_WRITE | PROT_EXEC` 同时存在：跳板分配严格区分 `RW` 填充与 `RX` 冻结两阶段，禁止把承载活跃跳板的已执行页改回可写；
   - 增加 `/proc/self/maps` 或 `dl_iterate_phdr` 节区可读性探测，安全防御 ARM64 xOM。

### 阶段 2：`v1.4` — 触屏可用性、主动逃生门与 Geode 级 UI/设置协同（3–4 周）
1. **原生层“主动 Safe Mode 逃生门”与无痛本地文件流转**
   - 在原生视图层（iOS `UIView` / Android `DecorView`，独立于 Cocos2d-x 场景存活状态）实现启动前 3 秒三指长按或左上角连击呼出系统原生弹窗，提供 **“以安全模式启动”、“禁用最近变动 Mod”、“一键导出诊断日志”**，解决手机端坏 Mod 锁死菜单的问题；
   - 打通系统级文件关联（iOS `CFBundleDocumentTypes`“用 Arcaea 打开 `.amod`” / Android SAF 分享导入）与 **“一键打包导出/恢复 Mod + 存档备份包”**，缓解 iOS 7 天重签与覆盖更新数据迁移成本。
2. **落地 `ark.node-ids` + 响应式 `AxisLayout` / `AnchorLayout` + 屏幕安全区**
   - 在 `SceneLifecycleService` 与 `.csb` 钩子中为 `MainMenuScene`、`TopBar`、`SongSelectScene`、`PauseLayer`、`SettingsLayerV2`、`ResultScene` 关键容器注入稳定语义化节点 ID（如 `"ark:top-bar/right-actions"`、`"ark:pause/button-column"`）；
   - 在 `UiTreeService` 中实现行/列流式排布、自动间距、溢出自动缩放与 `ark.ui.get_safe_area_insets()`（适配 iOS 灵动岛与 Android 挖孔屏），并将内置管理器及示例入口全部迁移至共享布局容器。
3. **声明式 `mod.json` Settings（对标 `SettingV3`）与内置管理器瘦身**
   - 扩展 `mod.manifest.schema.json` 支持静态声明配置项（布尔、滑条、枚举、文本、颜色、文件选择、分组）与 `incompatibilities` 互斥列表，使 Mod 在未启用状态下即可预先调参、加载前即可拦截已知冲突；合并 `SettingsRegistry` 内部重复双表；
   - 移除 `ark.mod_manager` 内嵌的 **21.1 MB** 冗余字体，改走宿主原生字体与系统回退链，并新增直观的节点树 Inspector 调试面板（手机端直接查看界面节点 ID 与布局边界）。

### 阶段 3：`v1.5` — “打包即自适应（Patch-Time Auto-Adapt）”与离线一体化 CLI（3–4 周）
1. **打通 `upgrade_game_version.py` 与 `ark_patcher.py`**
   - 在 `ark_patcher.py patch` 与 `patch-ipa` 中新增 `--auto-adapt` 能力：当检测到目标安装包 Build-ID / `LC_UUID` 尚无内置 Profile 时，在电脑打包阶段自动对比基线提取 RTTI 虚表与指令流指纹，现场生成临时 Profile 打入包内，**并在 iOS 端同步按推导符号注入 `__ARK_TEXT` + `__ARK_DATA` 静态桥接段**；低置信度项自动标为 `disabled` 交由 `CapabilityGraph` 优雅降级。
2. **整合散装工具为统一离线 `ark` CLI 与构建期资源管线**
   - 统一封装 `ark new / build / pack / patch / dev` 命令行；
   - 在 `ark pack` 阶段内置资源优化管线：自动将 Mod 散图合批打包为 Cocos2d-x `.plist + .png` 精灵图集，并强制/自动为私有贴图注入 `<mod_id>/` 虚拟路径命名空间，降低手机端纹理内存峰值与跨 Mod 资源撞车风险。

---

## 五、中远期架构远景规划（v2.0 → v3.0）

在不引入中心化商店的定位下，中远期目标是把 `ArkModLoader` 打造成 **“一次打包注入通用引擎底座、长期免重签自由扩展、跨版本高度自愈”** 的移动端精密 Mod 框架：

```mermaid
flowchart TB
    subgraph Offline["离线打包期 (ark patch / patch-ipa)"]
        AutoReloc["RTTI + 指令流自动重定位引擎<br/>未知小版本现场生成 Profile"]
        UnifiedAOT["Android ELF + iOS Mach-O 双端统一 AOT 静态桥接<br/>(__ARK_TEXT 只读跳板 + __ARK_DATA 原子控制槽)"]
    end

    subgraph CompileTime["编译期单源生成 (ArkBind DSL)"]
        ArkBind["*.arkbind 类与布局声明<br/>自动屏蔽 Android/iOS libc++ ABI 偏移差"]
        Codegen["自动生成 ResolvedBindings + 强类型 View + 安全反射元数据"]
    end

    subgraph Runtime["手机端非 Root / 非越狱运行时 (单底座 + 多级弹性执行载体)"]
        CoreHost["薄机制核心宿主<br/>Shadow VTable + __ARK_DATA 原子切换 (零 RWX / 零 JIT)"]
        UILayer["协同 UI 层<br/>ark.node-ids + AxisLayout + Safe Area"]
        Carriers["多级弹性扩展层 (强制离线隔离与 NOT SAVED)<br/>Lua 5.4 (UI/脚本) · 纯解释 Wasm (C++/Rust 算力) · Android 0400 只读 DCL"]
    end

    AutoReloc --> UnifiedAOT --> CoreHost
    ArkBind --> Codegen --> CoreHost
    ArkBind --> AutoReloc
    CoreHost --> UILayer & Carriers
```

### 远景里程碑 1：`v2.0` — 双端统一 AOT 静态桥接 + `ArkBind` 声明式绑定生成链
- **统一 Android & iOS 静态桥接**：将 iOS 已验证稳定的离线静态桥接架构推广至 Android `ark_patcher.py`（离线重写 `libcocos2dcpp.so`），使 Android 同样在离线打包期完成全量内联入口与门控打桩，运行时只读写 `__ARK_DATA` 原子控制槽——彻底告别 Android 碎片化 ROM 的 SELinux 限制、ARM64 xOM 风险以及 PC 模拟器的转译缓存问题。
- **推出 `ArkBind`（跨版本动态偏移版 Broma）**：用单一 `*.arkbind` 类描述文件取代 `bindings/` 下逾 200 KB 手写常量与视图代码，自动生成：① 宿主只读布局与 `BindingProfile` 校验器；② 自动计算 Apple ARM64 与 Android `libc++` 布局差异的强类型 C++ 代理；③ 面向非越狱 iOS 静态桥接与 `upgrade_game_version.py` 的统一符号清单。

### 远景里程碑 2：`v2.2` — 薄机制内核转型、Shadow VTable 动态挂钩、节点 `m_fields` 与 `Event v2`
- **全量受控反射与 Shadow VTable 挂钩**：在 `ArkBind` 元数据驱动下，为离线沙箱开放安全边界内的通用引擎对象反射、Shadow VTable 任意虚表方法拦截与节点级 `m_fields` 状态附着，彻底打破“必须改 C++ 内核才能新增玩法/UI 钩子”的壁垒。
- **统一可拦截 `Event v2`**：收敛内部 `TypedEventBus`、跨扩展 `ModBus` 与脚本事件通道，引入声明式优先级、消费阻断（`Stop` / `Propagate`）与零头文件 `Dispatch` 软依赖通信，让多个独立 Mod 在同一事件流上可预测地协同工作。

### 远景里程碑 3：`v2.5 → v3.0` — 解释态 Wasm + Android `0400` 只读原生加载 + 业务标准库化
- **内嵌解释态 WebAssembly 运行时**：集成 `Wasm3` / `WAMR`（纯解释无 JIT），允许偏好 C++20/Rust 或需要密集计算的作者用现有 `sdk/c_api/` 编译 `mod.wasm`，在 Android 与非越狱 iOS 双端实现免重签热重载与高算力执行。
- **Android `0400` 只读原生加载 & 业务层轻量化**：在非 Root Android 上落地经用户显式高风险确认的私有只读（`0400`）原生 `.so` 免重打包加载；随着底层反射与脚本/Wasm 标准库成熟，冻结 `runtime/` 新增重型业务服务，将非核心业务策略逐步下沉为可独立更新与覆写的标准模块，最终形成 **“核心稳如磐石、适配高度自动、作者近乎无限自由”** 的手游 Mod 生态底座。
