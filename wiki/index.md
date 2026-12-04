---
layout: home

hero:
  name: ArkModLoader
  text: Arcaea 进程内 Mod 加载器与双端 SDK（内部测试版）
  tagline: 面向 Cocos2d-x 3.12 + FMOD 的模块化扩展框架 · 当前版本 v2.6.4-alpha（Android arm64-v8a & iOS arm64 Alpha）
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
    title: ArkBind 与多平台 Schema v3 档案
    details: 通过 bindings/arkbind/*.arkbind 单源生成布局、视图字段与反射元数据；启动时按 Android GNU Build-ID 或 iOS LC_UUID 自动匹配内嵌 Schema v3 BindingProfile（兼容外部 Schema v2），经 RTTI 与 16B 序言核验后按能力粒度降级启用。
  - icon: 🧩
    title: 单源 IDL 双端接口
    details: 从 sdk/idl/*.yaml（28 个契约域）同步生成 Lua 5.4.7 沙箱接口（46 命名空间 / 764 函数，含 ark.reflect 与 ark.wasm）、内置只读 ark_stdlib、Wasm Host Imports、C-ABI v2.0 接口表（29 表 / 487 函数 / 132 结构体）、C++20 头文件封装与 LuaLS 类型存根。
  - icon: 🛡️
    title: 沙箱分类与官方服隔离设计
    details: 通过 VIS / HELP / FIX / FUN / HACK / EDIT 分类、权限声明与连接域名检测隔离高危玩法修改，尝试避免影响官方服务器（*.lowiro.com）；当前处于内测完善阶段。
  - icon: 🔄
    title: 崩溃归因、安全模式与热重载
    details: 为 Lua Mod 分配独立 _ENV 与 50 万指令上限，配合启动崩溃记录（CrashBreadcrumb）、安全模式与事务化安装回滚机制降低故障影响。
  - icon: 🎨
    title: 引擎钩子与独立第一方扩展
    details: 提供 DrawNode、CSB 补丁、GLSL 着色器、FMOD 音效路径解析、谱面编译钩子、时间轴控制，以及 8 个独立编译的第一方扩展（展示、游玩与可选网络运维组）。
  - icon: 🛠️
    title: 内置管理面板与开发辅助工具
    details: 内置游戏内 Mod 管理器（ark.mod_manager v1.2.0，6 模块化界面、第一方扩展显隐、声明式设置、120Hz 性能浮窗、节点树 Inspector 与整机备份恢复）、统一 ark CLI、.amod 签名打包与密钥轮换/吊销、本地回环 ark dev --watch 与 VSCode Lua DAP 调试。
---

::: warning 内部测试与免责声明
- **本项目完全由 Gemini 4 Neon、GPT-6.2 Sol/Astra、Claude opus 5.5 合作完成**，可能存在表述不准确、代码 BUG、冗余无用代码或 AI 幻觉等问题，欢迎共同排查与改善。
- 当前版本为 **`2.6.4-alpha` 内部测试版**，仅供技术研究与离线/社区扩展实验，与 **lowiro** 无任何官方关联；不提供任何绕过官方付费内容、体力或 DRM/IAP 校验的功能，也不建议在重要官方账号上使用测试功能。
:::

## 当前状态与规格概览

| 维度 | 当前状态（`v2.6.4-alpha` 内部测试） |
| :--- | :--- |
| **目标平台** | Android `arm64-v8a`（内部测试中，16KB 页对齐 + ELF AOT 静态桥接 ABI v2 + 可选 Ed25519 签名 `0400` 只读私有 DCL） · **iOS `arm64`（Alpha，免越狱 W^X 安全模式 + 7.3.1 AOT 静态桥接 + `CS_DEBUGGED` 自适应探测，待真机验证）** |
| **内嵌绑定档案** | Schema v3（兼容外部 Schema v2）：Android `6.x`（`74c3213a`）/ `7.3.1`（`831159a0`）/ `7.3.1c`（`bddf7389`） · iOS `6.15.0`（`c2e0da47`）/ `7.3.1`（`e0598f23`） |
| **运行时模块** | 27 个 `module.yaml` 内核模块（冻结上限 27） · 27 个接口 Port · 8 个独立 C-ABI 第一方扩展 |
| **Lua / Wasm SDK** | Lua 5.4.7（纯 ANSI C） · `loader_api 1.2.0` · 46 个命名空间 / 764 个函数 / 17 个根常量 · 内嵌只读 `ark_stdlib`（6 模块） · WAMR 2.4.6 纯解释态 Wasm 宿主 |
| **原生 SDK** | C-ABI `v2.0` · 29 张接口表 / 487 个 C 函数 / 132 个结构体 / 19 个枚举 · 纯头文件 C++20 `ark_sdk.hpp` |
| **事件与权限** | 23 个领域事件 · 16 项权限能力（含 `engine_reflect`） · 5 份 JSON Schema (Draft 2020-12) |
