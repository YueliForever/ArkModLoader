# 更新日志 (Changelog)

本文档记录 **ArkModLoader** 内部测试阶段的主要变更。

> **版本递增约定**：凡涉及加载器代码变动均需同步递增版本号——小规模修复递增修订位（`x.x.o`），较大规模功能或架构改动递增次版本位（`x.o.x`）。

---

## [1.3.0-alpha] — 2026-12-02

- **可选网络运维第一方扩展组（`ops`：`ark.diagnostics` & `ark.updater`）**。新增独立 C-ABI v2.0 扩展 `libark_diagnostics_ext.{so,dylib}`（双会话启动追踪、CrashGuard + Android `logcat`/`ApplicationExitInfo` + iOS `OSLogStore`/`MetricKit` 崩溃采集、本地日志原子导出/分享、128 KiB 断点续传 HTTPS 上报）与 `libark_updater_ext.{so,dylib}`（Fail-Closed Ed25519 验签社区发布清单、L1 `.amod`/Profile 零重打包热更新、L2 本机流式重打包：Android 16KB 对齐 + 纯 Java APK Signature v2 重签安装、iOS 剥离签名与 `ALTBundleIdentifier` 归一化生成未签名 IPA 并支持分享/回环交接）；两者均完全可选（`-DARK_EXT_OPS=OFF` 或打包期省略均不影响主程序与其他模块），并在 CrashGuard 安全模式下保持激活（除非自身触发隔离）。
- **Android 打包器默认改包名与按需裁剪**。`tools/patcher/ark_patcher.py patch` 默认将 Android 包名改为 `gem.arc.aml`（国服 `gem.arc.aml.cn`）以免覆盖官方客户端，同步更新 `AndroidManifest.xml`、`resources.arsc`、`res/xml/*.xml` 并保持 DEX/JNI 类名不变；未附带 `libark_updater_ext.so` 时不注入 `REQUEST_INSTALL_PACKAGES` 权限，也不在 Bridge DEX 中编入 `ArkApkUpdater`。新增零依赖社区发布清单签名脚本 `tools/release_packager.py`，并在 README 与 Wiki 新增客户端配置与自建更新源/崩溃接收服务器搭建指南。

## [1.2.0-alpha] — 2026-12-02

- **动态立绘与全景主题示例**。在 [`examples/ark.theme.gemini_hakimi`](examples/ark.theme.gemini_hakimi/) 新增综合视觉主题与动态搭档示例 Mod（覆盖 VFS 贴图/主题、`ark.theme` / `ark.i18n` 文案、`ark.live_art` 分层动态搭档、FMOD 原声点击语音与实时选歌难度锐评）。`ark.live_art` 扩展支持主菜单搭档容器自动识别与持续延迟挂载、姿态镜像子节点存活校验；同步修正 `ark.partners` 扩展 `BackgroundCharacter` 虚表钩子返回值签名。
- **选曲实时状态与 UI / 音频稳定性**。`SongSelectService` 新增基于 `SongSelectState` 的浏览态曲目与难度读取（在 `SceneInitEvent` 后生效并附带指针存活校验），解决浏览切换难度/曲目时状态未即时更新的问题；`UiTreeService` 对借用句柄增加存活树可达性校验（`resolve_live_raw`）以避免原生弹窗释放后的 UAF 崩溃；`FmodAudioService` 将自定义音效播放/音量上限提升至 `4.0`。

## [1.1.0-alpha] — 2026-11-29
- **离线练习**。新增原生 No-Fail、判定与打击反馈门控，以及直接返回选曲。跳转会恢复 Arc 网格和长条状态，分段练习支持按实际时间计时的预备段。修改游玩状态会锁存 `NOT SAVED`。
- **音频与输入**。新增异步波形、低倍速保调，以及 FMOD 预排程音效的倍速同步和跳转清理。打开模态面板时会取消已交给游戏的活跃触点。
- **自制曲库与示例**。新增多难度谱面、独立曲绘与音频的导入，支持自定义曲包封面和仅含高难度的曲包。练习与导入示例使用新版 SDK 接口。
- **扩展与文档**。Lua 和 C ABI 均可注册指定曲目、难度与倍率的 BGM 源，供可选的高保真时域拉伸扩展使用。已同步 [Wiki API 文档](wiki/api/) 和 [示例指南](wiki/guide/examples.md)。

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
