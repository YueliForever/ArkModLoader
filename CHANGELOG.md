# 更新日志 (Changelog)

本文档记录 **ArkModLoader** 内部测试阶段的主要变更。

---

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
