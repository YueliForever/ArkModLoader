# 更新日志 (Changelog)

本文档记录 **ArkModLoader** 内部测试阶段的主要变更。

---

## [1.1.0-alpha] — 2026-11-29

- **Phase 0 · 通用 SDK**。新增带作用域的 VFS 重写规则、曲目和曲包管理、异步图像处理、模态输入控制、异步音频波形和低倍速保调。自制曲支持多难度谱面、独立曲绘与音频、自定义曲包封面和仅含高难度的曲包。
- **Phase 1 · 原生练习接口**。新增 No-Fail、判定与打击反馈门控和直接返回选曲。跳转会恢复 Arc 网格和长条状态，分段练习支持按实际时间计时的预备段。同步 FMOD 预排程音效的倍速和跳转清理，打开模态面板时取消已交给游戏的活跃触点。修改游玩状态会锁存 `NOT SAVED`。
- **Phase 2 · 可选扩展**。Lua 和 C ABI 均可按曲目、难度与倍率注册 BGM 源，供独立高保真时域拉伸扩展使用。随附练习示例沿用已在 MuMu 验证的版本，默认关闭音高补偿。
- **Android 导入修复**。Mod 管理器和自制曲导入恢复旧版 `ArkPlatformBridge` DEX 上的系统文件选择器。暂存导入弹窗的按钮可在完整可见区域内点击。退出选曲时清理列表缓存，避免从主菜单导入自制曲后刷新已退出的列表并闪退。
- **开发文档与 Wiki**。同步 [SDK 扩展规划](docs/API_EXTENSION_PLAN.md)、[API 参考](docs/API_REFERENCE.md)、[Wiki API 文档](wiki/api/) 和 [示例指南](wiki/guide/examples.md)。

## [1.0.0-alpha] — 2026-11-27

当前处于内部测试版本（`1.0.0-alpha`），完成了版本号修正、模块化目录整理、示例 Mod 精简及网页版 Wiki 搭建，部分能力仍在持续测试和修正中。

### 主要变更

- **版本号修正**：
  - 将加载器版本号从之前遗留的 `0.2.0` 修正为 **`1.0.0-alpha`**（同步更新 `CMakeLists.txt`、`ARK_LOADER_VERSION`、`ark.get_version()` 与内置 Mod 管理器界面显示）。
- **核心架构与版本档案**：
  - 整理四层代码结构：`core/`（`ark_fabric` + `ark_loader`）→ `bindings/`（`ark_arcaea_bindings`）→ `runtime/`（27 个 `module.yaml` 内核模块与 26 个接口端口）→ 双端 SDK（`ark_lua_projection` + `sdk/c_api/` C-ABI v2.0 + `sdk/cpp/ark_sdk.hpp`）。
  - 当前内嵌 3 份 Android `arm64-v8a` 绑定档案：`6.x` 基线（`74c3213a`）、`7.3.1` 国际服（`831159a0`）与 `7.3.1c` 国服（`bddf7389`），各含 193 个符号项（新增 `UserData::isPackOwned`、`UserData::isPackOwnedByPtr` 与 `UserData::isSongOwned` 以支持自定义非官方曲包与曲目免登录游玩）。iOS 平台标注为待支持。
  - 6 个第一方扩展（`live_art`、`world`、`partners`、`story`、`modes`、`replay`）以独立 C-ABI 共享库形式构建。
- **双端 SDK 与安全机制**：
  - 通过 `sdk/idl/*.yaml` 同步维护 44 个 Lua 命名空间（720 个函数，Lua API `1.2.0`）、23 张 C-ABI v2.0 接口表（397 个 C 函数）、23 个事件与 `ark.meta.lua`。
  - 实现 6 类 Mod 分类（`VIS` / `HELP` / `FIX` / `FUN` / `HACK` / `EDIT`）、官方服域名检测（`*.lowiro.com`）、启动崩溃归因与安全模式、事务化更新回滚等保护机制（仍处测试完善阶段）。
- **示例 Mod 精简与更新**：
  - [`examples/`](examples/) 精简保留 5 个示例 Mod：判定条（`judgement_bar_mod`）、判定框（`hitbox_visualizer_mod`）、修复特殊天键音频（`ark.arctap_sfx_patch`）、练习模式（`ark.practice`）、自制曲导入（`ark.custom_importer`），其余历史示例归档至本地忽略目录。
  - `ark.custom_importer` 默认将自定义曲包（ID 与名称均为 `custom`）注册在 `Arcaea`（`base`）曲包之后，曲包内自制内容默认免费且无需登录即可游玩；新增“自定义曲包图片导入/恢复默认”与“允许在自定义曲包中使用收藏功能删除曲目”（默认关闭）配置项。
- **文档、测试整理与网页版 Wiki**：
  - 移除了部分不必要的测试项（如 Mod 管理器字体文件体积断言与冗余启动检查）。
  - 重写中文 [`README.md`](README.md) 并在 [`wiki/`](wiki/) 新增基于 VitePress 的网页版中文 Wiki 及自动同步的 API 文档。
