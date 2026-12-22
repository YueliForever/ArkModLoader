---
layout: home

hero:
  name: ArkModLoader
  text: Arcaea 进程内 Mod 加载器与双端 SDK（4.0 Alpha）
  tagline: 面向 Cocos2d-x 3.12 + FMOD 的模块化扩展框架 · 当前版本 v4.0.0-alpha-2（自定义搭档与 Spine 立绘 · 可组合自定义场景 · 离线 WebView UI · Android & iOS）
  actions:
    - theme: brand
      text: 安全说明与项目简介
      link: /guide/
    - theme: alt
      text: 浏览 API 文档
      link: /api/
    - theme: alt
      text: 查看示例 Mod
      link: /guide/examples

features:
  - icon: 🧬
    title: ArkBind 与多平台 Schema v3.1 档案
    details: 通过 bindings/arkbind/*.arkbind 单源生成布局、视图字段与反射元数据；启动时按 Android GNU Build-ID 或 iOS LC_UUID 自动匹配内嵌 Schema v3.1 BindingProfile（含网络环境元数据，兼容外部 Schema v2/v3），经 RTTI 与 16B 序言核验后按能力粒度降级启用。
  - icon: 🧩
    title: 单源 IDL 双端接口
    details: 从 sdk/idl/*.yaml（34 个契约域）同步生成 Lua 5.4.7 沙箱接口（49 命名空间 / 949 函数，含 ark.partners、ark.live_art、ark.scenes、ark.webview、ark.net、ark.reflect、ark.wasm、ark.parser 与 ark.object）、内置只读 ark_stdlib（11 模块，含 downloads 与 net_session）、Wasm Host Imports、C-ABI v2.2 接口表（32 头文件 / 35 表 / 656 函数）、C++20 头文件封装与 LuaLS 类型存根。
  - icon: 🛡️
    title: 沙箱分类与官方服隔离设计
    details: 通过 VIS / HELP / FIX / FUN / HACK / EDIT 分类、权限声明与连接域名检测隔离高危玩法修改，尝试避免影响官方服务器（*.lowiro.com）；当前处于内测完善阶段。
  - icon: 🔄
    title: 崩溃归因、安全模式与热重载
    details: 为每个用户 Mod 分配独立 Lua VM（默认 16 MiB / 可声明 32 MiB，内置管理器独立 16 MiB VM）与 50 万指令上限，配合启动崩溃记录（CrashBreadcrumb）、安全模式、纯快照重载计划以及事务型安装与整机备份恢复（支持可选 v2 SHA-256 校验）降低故障影响。
  - icon: 🎨
    title: 自定义场景、离线 WebView 与引擎钩子
    details: 支持可组合自定义 Cocos 场景、原版闸门转场、持久覆盖根与返回路由重定向；内置双端零联网系统 WebView 子系统（支持离屏预热 hidden、非破坏显隐、截帧冻结 capture/release_snapshot、/_ark/vfs/ 媒体路由与声明式设置页），结合 FMOD 多槽位 BGM 单一控制、并发流式下载与硬件加密凭据库。
  - icon: 🛠️
    title: 内置多语言管理器与便携打包器
    details: 内置游戏内 Mod 管理器（ark.mod_manager v1.3.0，支持简体中文 / 繁体中文 / 英文自动跟随游戏语言，覆盖 CocosUI、WebView 现代界面与设置弹窗、120Hz 性能浮窗、节点树 Inspector 与整机备份恢复）、ArkPatcher Windows 绿色便携 GUI、统一 ark CLI 与 VSCode Lua DAP 调试。
---

::: warning 测试版与免责声明
- **本项目完全由 Gemini 4 Neon、GPT-6.2 Sol、GPT-6.3 Astra 合作完成**，可能存在表述不准确、代码 BUG、冗余无用代码或 AI 幻觉等问题，欢迎共同排查与改善。
- 当前版本为 **`4.0.0-alpha-2` 测试版**（提供原生自定义搭档生态与 Spine 动态立绘、搭档工坊工作台、全结算场景返回路由重定向、叠加层/模态焦点栈触控隔离、离线 WebView 预热截帧与并发下载/加密凭据库），仅供技术研究与离线/社区扩展实验，与 **lowiro** 无任何官方关联；不提供任何绕过官方付费内容、体力或 DRM/IAP 校验的功能，也不建议在重要官方账号上使用测试功能。
:::

## 当前状态与规格概览

| 维度 | 当前状态（`v4.0.0-alpha-2`） |
| :--- | :--- |
| **目标平台** | Android `arm64-v8a`（16KB 页对齐 + ELF AOT 静态桥接 ABI v2 + 系统原生离线 WebView + Keystore AES-256-GCM 凭据库 + `--no-assets` + 可选 Ed25519 签名 `0400` 只读私有 DCL） · **iOS `arm64`（免越狱 W^X 安全模式 + WKWebView 离屏预热与截帧 + Keychain 凭据库 + 7.3.1 AOT 静态桥接 + 静态 FMOD 音频控制 + `CS_DEBUGGED` 自适应探测）** |
| **内嵌绑定档案** | Schema v3.1（兼容外部 Schema v2/v3）：Android `7.3.1`（`831159a0`, 232 符号）/ `7.3.1c`（`bddf7389`, 233 符号）/ `6.15.0`（`74c3213a`, 211 符号） · iOS `6.15.0`（`c2e0da47`, 211 符号）/ `7.3.1`（`e0598f23`, 273 符号，含 FMOD/AudioProvider 与场景构造符号） |
| **运行时模块** | 68 个单源 `module.yaml` 构建目标（6 基础设施 / 28 内核服务 / 34 组合层） · **32 个窄接口 Port** · **8 个独立 C-ABI 第一方扩展** |
| **Lua / Wasm SDK** | Lua 5.4.7（纯 ANSI C） · `loader_api 1.2.0` · **49 个命名空间 / 949 个函数** / 17 个根常量 · 内嵌只读 `ark_stdlib`（**11 模块**，含 `text_edits` / `data` / `parser_kit` / `downloads` / `net_session`） · WAMR 2.4.6 纯解释态 Wasm 宿主 |
| **原生 SDK** | C-ABI `v2.2`（向后兼容 `v2.0`，加载前强制 `ark_mod_min_api_version` 校验，见 `ADR-005` / `ADR-006`） · **32 份头文件 / 35 张接口表 / 656 个 C 函数** / 51 个枚举（含 `ArkPartnerSkillAPI`、`ArkLiveArtAPI`、`ArkAudioAPI`、`ArkTimingAPI`、`ArkSceneAPI`、`ArkSongSelectAPI`、`ArkWebViewAPI`、`ArkPlatformBridgeAPI` v1.5、`ArkDiagnosticsAPI` v1.1） · 纯头文件 C++20 `ark_sdk.hpp` |
| **事件、备份与权限** | 23 个领域事件 · 16 项权限能力（含 `engine_reflect`） · 5 份 JSON Schema (Draft 2020-12) · 事务型整机备份 v1（默认）/ v2（可选逐文件 SHA-256） · 383 项宿主机注册单测用例 |
