# 免责声明与项目简介

## 安全准则与免责声明

::: warning 内部测试与 AI 协作声明
- 声明：本项目完全由 Gemini 4 Neon、GPT-6.2 Sol/Astra、Claude opus 5.5 合作完成；可能存在表述不准确、代码 BUG、乱七八糟的无用代码或 AI 幻觉等问题，欢迎合作改善。
- 当前对应版本：**ArkModLoader `1.1.0-alpha`（内部测试版）**，代码、绑定档案与接口仍在调整中，不保证稳定可用。
:::

1. 本项目仅用于技术研究、离线自定义游玩实验与社区生态学习，与 **lowiro** 无任何官方关联。
2. ArkModLoader 不提供任何绕过官方付费曲包、搭档、剧情、体力或 DRM / IAP 校验的功能，也不支持向官方服务器（`*.lowiro.com`）提交改谱、变速或自制曲记录。
3. 沙箱与联机隔离逻辑仍处于测试与完善阶段，存在遗漏或误判可能；请勿在重要官方账号上使用测试中的玩法修改功能。
4. 仓库不包含任何专有游戏二进制文件、APK 或官方资源素材。

---

## 项目简介

**ArkModLoader** 是面向 **Arcaea**（引擎：Cocos2d-x 3.12 + Cocos Studio `.csb` + FMOD + moFileLib `.mo`）的进程内 Mod 加载器与双端 SDK 实验框架。

- **Android `arm64-v8a`**：当前主要开发与真机测试目标（免 Root，通过重打包注入）。
- **iOS `arm64`**：**待支持**（当前仅保留少量平台占位与构建预设，暂未实机适配或验证）。

### 设计方向

相比直接修改 `libcocos2dcpp.so` 字节或手工改 Smali，本项目希望把二进制适配、Hook 管理、脚本沙箱与具体 Mod 逻辑拆分开：

- **游戏内管理**：内置基础 `ark.mod_manager` 面板，提供列表浏览、启停、热重载、权限查看、单 Mod 配置页以及启动崩溃时的安全模式提示。
- **双端开发接口**：支持 **Lua 5.4.7 脚本 Mod**（44 个命名空间 / 757 个函数，修改脚本可热重载）与 **C11 / C++20 原生 Mod**（C-ABI v2.0 / 23 张接口表 / 416 个方法），并生成 LuaLS 类型补全文件。
- **多版本绑定管理**：通过 GNU Build-ID 绑定档案（`BindingProfile`）集中管理符号与偏移，尝试降低随游戏更新时的迁移工作量。

---

## `1.1.0-alpha` 更新

- SDK 新增 VFS 重写、多难度曲库、模态输入与原生练习控制。Lua 和 C ABI 支持为独立音频扩展注册指定倍速的 BGM 来源。[双端 SDK API 总览](/api/)
- Mod 管理器和自制曲导入恢复 Android 系统文件选择器。暂存弹窗的按钮可在整个可见区域内点击，从选曲返回主菜单后也可导入自制曲。[示例 Mod 说明](/guide/examples)
- 随附练习示例沿用 MuMu 验证过的旧版，默认关闭音高补偿。[音频、VFS 与存储设置](/api/lua-audio-storage)

## 当前包含的功能域

> 说明：以下功能已在仓库代码与宿主机单测中接入，但真机覆盖范围和边界兼容性仍在持续测试中。

| 领域 | 说明 |
| :--- | :--- |
| **打歌与遥测** | 判定事件与 `delta_ms`/UR 统计、3D 投影坐标、活跃音符查询、判定框批量绘制、输入手势辅助 |
| **谱面与时间轴** | `AffDocument` AST 读写、4 阶段谱面编译钩子、自定义音符管线、A–B 循环练习、Seek、倍速与流速补偿 |
| **UI 与图形** | 托管式 Cocos2d-x 节点操作、`.csb` 加载拦截与补丁、`DrawNode` 矢量绘制、GLSL 着色器、主题与 `.mo` 本地化覆写 |
| **资源与音频** | 优先级 VFS 路径覆写与作用域目录挂载、FMOD BGM/SFX 播放控制、特殊天键音效路径解析器 |
| **独立扩展模块** | 6 个独立编译的 C-ABI 第一方扩展：`live_art`、`world`、`partners`、`story`、`modes`、`replay`（持续测试中） |
| **安全与故障保护** | 6 类 Mod 分类（`VIS`/`HELP`/`FIX`/`FUN`/`HACK`/`EDIT`）、官方服域名检测、启动崩溃记录与安全模式、事务化更新回滚、Ed25519 签名 `.amod` 包工具 |

---

## 当前内嵌的 Android 绑定档案

启动时加载器会读取 `libcocos2dcpp.so` 的 GNU Build-ID 并匹配 `bindings/profiles/*.profile.json`：

| Profile ID | 对应版本 | 目标架构 | 符号项 | 虚表槽 | 结构体偏移 | 代码补丁 |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: |
| `android-arm64-74c3213a` | `6.x` 基线（含 6.15.0） | Android `arm64-v8a` | 201 | 168 | 342 | 4 |
| `android-arm64-831159a0` | `7.3.1` 国际服 | Android `arm64-v8a` | 201 | 168 | 342 | 4 |
| `android-arm64-bddf7389` | `7.3.1c` 国服 | Android `arm64-v8a` | 201 | 168 | 342 | 4 |

::: info 本地档案覆盖
若需测试其他游戏版本，可将经人工核对后的 `*.profile.json` 放入加载器数据目录 `<base_files_dir>/profiles/` 下重启测试。可在 Lua 中调用 `ark.registry.host_profile()` 查看当前生效的 Profile 与能力状态。
:::

## 下一步阅读

- 了解分层设计与内部模块组织：[项目架构与实现说明](/guide/architecture)
- 从源码编译并运行测试：[构建与验证指南](/guide/quickstart)
- 编写 Lua 或 C++20 Mod：[Mod 开发入门与清单规范](/guide/mod-development)
- 查阅 Lua 与 C-ABI 接口列表：[双端 SDK API 总览](/api/)
