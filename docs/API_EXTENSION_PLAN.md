# ArkModLoader SDK 接口拓展规划（API Extension Plan）

> **文档状态**：Draft / Engineering Proposal
>
> **目标版本**：SDK v2.2+（保持 C-ABI v2.0 向后兼容，增量追加结构体与表尾方法）
>
> **基准代码库**：`ArkModLoaderDev`（对标已验证 Profile：`android-arm64-74c3213a` / `android-arm64-831159a0` / `android-arm64-bddf7389`）
>
> **参考来源**：`Arcaea-practice` 完整原生功能集与当前 `ArkModLoader` Lua/C-ABI SDK 的可行性差距分析

---

## `1.1.0-alpha` 交付范围

- Phase 0 覆盖 VFS、曲库与导入、平台图像处理、交互 UI 和音频 API。Phase 1 增加原生 No-Fail、判定反馈门控、分段预备和直接返回选曲等练习接口。
- Phase 2 交付 Lua 与 C ABI 的 BGM 来源注册接口，独立高保真拉伸扩展可按需接入。随附 `ark.practice` 使用在 MuMu 验证过的旧版，默认关闭音高补偿。新增练习接口可由其他 Mod 按需调用。
- 发布版包含旧 Android 桥接 DEX 的文件选择器兼容、暂存导入弹窗按钮点击区域修复，以及离开选曲后清理列表缓存的修复。曲目注册成功后，下次进入选曲会读取新曲库。

下文保留原始规划和验收清单。当前接口签名以 [API 参考](API_REFERENCE.md) 为准，发布变更见 [更新日志](../CHANGELOG.md)。

## 1. 背景、筛选原则与边界红线

### 1.1 规划目标

通过对标原生练习器与曲库管理类项目（如 `Arcaea-practice`）的实际工程需求，识别出当前 `ArkModLoader` SDK 在**全局资源覆盖、元数据完整度、多难度自制曲与曲包管理、图像处理、窗口级输入拦截/交互 UI、音频处理与游玩期时间轴控制**上的共性能力缺口。

本规划**不是**为单一练习器 Mod 定制私有接口，而是将其中**高复用、高性价比、符合分层架构**的能力沉淀为通用 SDK 契约，服务于以下主流 Mod 生态：

- **练习与分析工具**（分段循环、变速保调、时间轴波形、Hitbox/判定回放）
- **自制曲库与包管理器**（多难度 `.arcpkg` / 文件夹热导入、曲包增删改迁、封面裁剪、自定义分类）
- **全局视觉 / 主题 / 皮肤 Mod**（全曲背景覆盖、4K/6K 轨道与判定线替换、动态资源切换）
- **谱面编辑器 / 游玩预览 / 交互式覆盖层 Mod**（按键与返回键路由、无粘连模态弹窗、跨场景悬浮栏）

### 1.2 架构与安全红线（不可妥协）

所有新增接口必须严格遵守 `ArkModLoader` 既有工程规范：

1. **单一契约源（Single-Source IDL）**：先在 `sdk/idl/*.yaml` 声明契约，经 `python tools/sdk_idl.py` 统一生成 C-ABI 头文件（`sdk/c_api/`）、Lua 绑定投影（`runtime/lua_projection/generated/`）、LuaLS 类型存根（`sdk/lua_meta/ark.meta.lua`）与参考文档。C-ABI 严格执行 **append-only**（仅在导出表尾部新增函数指针，或在带 `struct_size` 检查的结构体尾部追加字段）。
2. **零硬编码偏移（BindingProfile Policy）**：遵循 `ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS` 与 `tools/audit_sdk_static.py` 分层检查，所有新增游戏二进制符号、虚表槽与结构偏移必须进入 `bindings/profiles/*.profile.json`、`ResolvedBindings` 与 `bindings/game/views/`，并通过 `CapabilityGraph` 实现单能力优雅降级。
3. **官方数据与商业合规红线**：
   - 严禁绕过官方 IAP / DRM / 解锁校验。
   - `LiveCatalogService` 与 VFS 重写引擎**严禁**修改、覆盖、移动或删除任何官方 `song_id`、官方保留 `pack_id` 以及受保护的官方 `songs/songlist`、`songs/packlist`、成绩数据库路径。
4. **游玩期强离线隔离**：所有影响游玩判定、时间轴、倍速、自动游玩、No-Fail 或游玩期 BGM 状态的接口，必须归入 `tier: offline`，强制要求 `ARK_SANDBOX_OFFLINE` 并自动锁存 `NOT SAVED`。
5. **主线程与看门狗安全**：Lua 回调受 500k 指令看门狗限制；图像解码裁剪、占位图渲染、音频 PCM 波形提取等耗时任务必须在 Native / Android 后台线程执行，通过主线程回调队列派发结果。

### 1.3 拓展项总览与选型取舍

| 领域 | 核心拓展项 | 主要受益 Mod 场景 | 新增二进制绑定成本 | 推荐优先级 |
| :--- | :--- | :--- | :---: | :---: |
| **一、全局资源与元数据** | VFS 通配/规则重定向、APK 资产枚举、`ark.catalog` 完整元数据 | 主题皮肤、全曲背景/6K 轨道替换、选曲器、练习器 | **+0（纯主机侧）** | **P0** |
| **二、曲库与图像处理** | 多难度 `LiveSongSpec`、曲包增删改迁与自定义分类、图片裁剪与占位封面生成 | 自制谱管理器、`.arcpkg` 导入器、自定义选曲 UI | **+0 ~ +2** | **P0 / P1** |
| **三、输入拦截与交互 UI** | 窗口级输入屏蔽、触摸取消防粘连、按键/返回键事件、Toast、跨场景悬浮层 | 所有含面板/工具栏/快捷键的交互式 Mod | **+0 ~ +2** | **P0 / P1** |
| **四、音频能力增强** | 暴露保调开关 + 双级 FMOD PitchShift（`0.25x–2.0x`）、异步波形峰值提取、预排程 SFX 倍速同步 | 练习器、谱面编辑器、音频可视化、变速玩法 | **+0 ~ +1** | **P0 / P1** |
| **五、游玩期控制与同步** | 原生 No-Fail、安静退回选曲、判定/粒子/打击音抑制、Seek 视觉与 6K 修复、分段预备、Offset 倍速校准与平滑同步 | 练习器、观赏模式、回放/演示、自定义玩法 | **+0（修复）~ +25（新开关）** | **P0 / P1** |

#### 明确不纳入核心 SDK（或延后为独立扩展）的项目

| 候选能力 | 决策 | 原因说明 |
| :--- | :--- | :--- |
| 直接篡改/覆写官方 `songlist` / `packlist` / 解锁官方曲目 | **永久拒绝** | 违背核心安全与合规红线；自定义内容统一走 `LiveCatalogService` 隔离注册。 |
| 核心加载器内置 Signalsmith Stretch / SoundTouch 离线拉伸引擎及 300MB 磁盘缓存 | **不内置核心，P2 预留扩展钩点** | 会显著增加加载器 `.so` 体积与维护复杂度；核心通过双级 FMOD PitchShift 满足 `0.25x–2.0x` 实时保调，P2 提供 `set_bgm_source_override` 供独立 Native Extension 挂载高保真离线渲染器。 |
| 替换游戏主循环 / 编写脆弱的 ARM64 内联机器码补丁（`code_patch`） | **尽量避免** | `docs/API_BINDING_COST_GRAPH.md` 显示 `code_patch` 权重高达 12（跨版本 churn 额外 +4），优先采用虚表槽、已验证符号包装与 VFS/Java 桥接方案。 |

---

## 2. 领域一：全局资源重定向与 `ark.catalog` 元数据补全

### 2.1 痛点分析

1. **VFS 缺少模式级重定向**：当前 `core::VirtualFileSystem`（`core/src/vfs.cpp`）仅支持精确路径 `mount_file(_scoped)` 与宿主目录前缀 `mount_dir(_scoped)`。若 Mod 想实现“全曲背景替换为指定官方背景”或“全局替换 4K/6K 轨道（含 `img/track_extra_l.png`、`img/track_extra_r.png`）”，目前无法用单条规则匹配 `img/bg/1080/*.jpg` 并重定向到 `vfs://img/bg/1080/finale_conflict.jpg`。
2. **无法发现 APK 内置资源**：主题/背景选择器需要列出游戏内所有可用官方背景（如 `img/bg/1080/`）或轨道资源，目前没有只读资产枚举接口。
3. **`ark.catalog` 元数据字段不全**：`runtime/chart_service/catalog_service.cpp` 仅解析了基础字段，缺失 `bg_inverse`、`bg_daynight`、难度级 `bg`/`bgOverride`/`title_localized` 完整表/`artist`、以及曲包 `img`/`section`/`cutout_pack_image` 等关键元数据，导致 Mod 难以准确还原曲目背景与完整曲库信息。

### 2.2 VFS 规则重写与资产枚举接口

- **所属 IDL**：`sdk/idl/core.yaml`（Lua `ark.vfs`）与 `sdk/idl/host_vfs.yaml`（C-ABI `ArkHostVfsAPI`，版本 `1.1 -> 1.2`）
- **权限与层级**：`ARK_CAP_VFS_OVERLAY`，`tier: standard`，`thread: main_gl`

#### Lua API 签名

```lua
---@class ArkVfsRewriteOpts
---@field priority? integer              -- 规则优先级（默认继承 Mod load_priority）
---@field match_mode? "glob"|"prefix"|"exact" -- 匹配模式，默认 "glob"（支持 * 单段与 ** 多段通配）
---@field exclude? string[]              -- 排除的虚拟路径或通配模式（例如跳过特定过场背景）
---@field scenes? string[]               -- 可选：仅在指定场景生效（如 {"GameScene"}，不干扰选曲界面）

---注册带作用域的虚拟路径重定向规则。
---target 支持：
---  1) "vfs://<canonical_virtual_path>"：重定向至游戏 APK 原生资产（经 VFS 防环保护）
---  2) 宿主可读绝对路径（限定于 Mod 目录 / store_root / staging_root）
---@param scope string
---@param pattern string                 -- 例如 "img/bg/1080/*.jpg" 或 "img/track*.png"
---@param target string                  -- 例如 "vfs://img/bg/1080/finale_conflict.jpg"
---@param opts? ArkVfsRewriteOpts
---@return integer|nil rule_id, string? err
function ark.vfs.add_rewrite_rule(scope, pattern, target, opts) end

---移除单条重定向规则，并自动刷新 FileUtils 路径缓存。
---@param rule_id integer
---@return boolean
function ark.vfs.remove_rewrite_rule(rule_id) end

---清空指定作用域下的全部重定向规则，并自动刷新路径缓存。
---@param scope string
---@return integer removed_count
function ark.vfs.clear_rewrite_scope(scope) end

---@class ArkVfsListOpts
---@field recursive? boolean             -- 是否递归子目录，默认 false
---@field ext? string|string[]           -- 扩展名过滤（如 ".jpg" 或 {".jpg", ".png"}）
---@field include_apk? boolean           -- 是否包含游戏内置 APK 资产，默认 true
---@field include_vfs? boolean           -- 是否包含 VFS 挂载的 Mod 资产，默认 true
---@field limit? integer                 -- 返回上限，默认 2048，最大 8192

---只读枚举指定虚拟路径前缀下的可用资产路径（返回规范化虚拟路径数组）。
---@param virtual_prefix string          -- 例如 "img/bg/1080"
---@param opts? ArkVfsListOpts
---@return string[]
function ark.vfs.list_assets(virtual_prefix, opts) end
```

#### C-ABI 增量（`ArkHostVfsAPI` v1.2 表尾追加）

```c
typedef struct ArkVfsRewriteRuleSpec {
    uint32_t struct_size;
    int32_t  priority;
    uint32_t match_mode;        /* 0=exact, 1=prefix, 2=glob */
    uint32_t reserved;
    const char* scope;
    const char* pattern;
    const char* target;
    const char* const* excludes;
    size_t exclude_count;
    const char* const* scene_filters;
    size_t scene_filter_count;
} ArkVfsRewriteRuleSpec;

/* Appended to ArkHostVfsAPI: */
uint64_t (*add_rewrite_rule)(const char* mod_id, const ArkVfsRewriteRuleSpec* spec,
                             char* out_err, size_t out_err_cap);
bool     (*remove_rewrite_rule)(const char* mod_id, uint64_t rule_id);
size_t   (*clear_rewrite_scope)(const char* mod_id, const char* scope);
size_t   (*list_assets)(const char* virtual_prefix, bool recursive,
                        bool include_apk, bool include_vfs,
                        ArkStringVisitor visitor, void* user_data);
```

#### 安全与实现要点

- **受保护路径黑名单**：`VirtualFileSystem` 解析层对 `songs/songlist`、`songs/packlist`、`*.db`、`*.sqlite` 及内部配置路径硬拒绝通配重定向，杜绝借 VFS 重写篡改官方曲库元数据。
- **防环路解析**：`vfs://` 目标在匹配后直接标记 `bypass_rewrite = true` 进入底层原生 `FileUtils` 查找，保证规则不会互相递归死循环。
- **自动失效缓存**：规则增删时立即调用 `vfs_purge_game_path_cache()`；若需在场景内即时刷新纹理，Mod 可按需调用既有 `ark.scenes.purge_caches()`。
- **场景过滤**：通过 `VfsHookService` 缓存当前激活场景名（由 `SceneEnterEvent` 原子更新），实现 O(1) 场景过滤（例如全局替换游玩背景但保留菜单封面）。

### 2.3 `ark.catalog` 歌曲 / 难度 / 曲包元数据补全

- **所属 IDL**：`sdk/idl/live_catalog.yaml`（及 `runtime/chart_service/catalog_service.cpp` + `live_catalog_lua_bind.cpp`）
- **权限与层级**：`ARK_CAP_NONE`，`tier: standard`，`thread: main_gl`

#### 新增元数据字段（只读追加，完全兼容旧代码）

1. **`CatalogSong`（`ark.catalog.get_song` / `list_songs` 返回表）**：
   - `bg_inverse?: string` — 反向/异象切换背景 ID
   - `bg_daynight?: { day: string, night: string }` — 昼夜动态背景对
   - `source_localized?: table<string, string>` — 曲目来源多语言表
   - `search_title?: table<string, string[]>` / `search_artist?: table<string, string[]>` — 搜索别名索引
   - `remote_dl?: boolean` — 是否远程下载曲目
   - `world_unlock?: boolean` / `byd_local_unlock?: boolean` — 官方解锁方式标记（仅只读展示）
   - `no_stream?: boolean` — 曲目音频流标记
2. **`CatalogDifficulty`（`song.difficulties[i]`）**：
   - `bg?: string` / `bg_inverse?: string` — 难度级独立背景覆盖
   - `title_localized?: table<string, string>` — 完整多语言表（保留旧行为兼容，同时补齐 `ja`/`zh-Hans`/`zh-Hant`/`ko` 等键）
   - `artist?: string` — 难度级独立曲师覆盖
   - `jacket_night?: string` — 夜间曲绘覆盖
   - `date?: integer` / `version?: string` / `hidden_until?: string` — 难度发布元数据
3. **`CatalogPack`（`ark.catalog.get_pack` / `list_packs` 返回表）**：
   - `img?: string` — 曲包封面图标识
   - `section?: string` — 官方所属分区（`main` / `sidestory` / `collab` / `free` 等）
   - `cutout_pack_image?: boolean` / `is_extend_pack?: boolean` / `plus_character?: integer`
   - `custom_category?: string` — 自制曲包归属的自定义分类 ID（仅自定义曲包非空）

#### 新增辅助解析函数

```lua
---@class ArkCatalogBgResolveOpts
---@field prefer_inverse? boolean   -- 优先返回 bg_inverse（默认 false）
---@field time_of_day? "day"|"night" -- 针对 bg_daynight 的选择，默认 "day"
---@field resolution? "1080"|"720"  -- 默认 "1080"

---按 Arcaea 官方优先级（难度 bg -> bg_daynight -> bg_inverse -> 曲目 bg）解析最终虚拟背景路径。
---@param song_id string
---@param difficulty? integer       -- 0..4，省略则取曲目默认背景
---@param opts? ArkCatalogBgResolveOpts
---@return string|nil vfs_path      -- 例如 "img/bg/1080/single_conflict.jpg"
function ark.catalog.resolve_bg_path(song_id, difficulty, opts) end
```

### 2.4 绑定与维护成本

- **新增游戏二进制偏移**：**0**（全部位于 `core/` 与 `runtime/` 纯 C++ 侧）。

---

## 3. 领域二：曲库 / 曲包 / 自定义分类管理、多难度导入与封面图像处理

### 3.1 痛点分析

1. **单难度绑定缺陷**：当前 `LiveSongSpec`（`runtime/chart_service/live_catalog_service.hpp`）仅有单个 `aff_filename` 与 `rating_class`，`mount_song_vfs_locked` 将 `0..4.aff` 全部指向同一文件，且 `handle_aff_path` / `handle_jacket_path` / `handle_audio_path` 忽略 `rating_class`。这导致一个多难度自制曲无法按难度分别加载 `0.aff`/`1.aff`/`2.aff`/`3.aff` 或独立的 `3.jpg`/`3.ogg`。
2. **曲包生命周期不完整**：当前仅有 `hot_register_pack`，缺失 `hot_unregister_pack`、`hot_update_pack`、`move_custom_song` 与运行时更换曲包封面；且若自定义曲包中所有曲目均仅含 FTR/BYD/ETR（不含 Past=0），原生选曲界面的 `packSongs` 探针可能误判为空包。
3. **缺少图像预处理与占位封面生成**：`ark.platform.validate_import_media` 仅校验头信息与分辨率，导入任意比例曲绘/曲包封面/背景时无法做等比居中裁切与 256×256 缩略图生成，也无法为无封面的自定义曲包生成带本地化文字的默认封面 PNG。

### 3.2 多难度 `LiveSongSpec` 与曲包 / 分类管理接口

- **所属 IDL**：`sdk/idl/live_catalog.yaml`（C-ABI `ArkLiveCatalogAPI` 版本 `1.1 -> 1.2`）
- **权限与层级**：`ARK_CAP_NONE`（继承既有 `ark.catalog` 策略；操作对象严格限定为**调用 Mod 自身注册的自定义曲包/曲目**，官方曲目/曲包一律返回错误拒绝）

#### 多难度 `LiveSongSpec` 字段扩展（向后兼容旧单难度字段）

```lua
---@class ArkLiveSongSpec
---@field song_id string
---@field pack_id string
---@field song_json string
---@field directory string
---@field aff_filename? string                   -- 旧字段（单难度回退）
---@field aff_files? table<integer, string>      -- [新增] 按 ratingClass(0..4) 映射谱面文件名，如 { [0]="0.aff", [2]="2.aff", [3]="3.aff" }
---@field jacket_filename? string                -- 默认曲绘（如 "base.jpg"）
---@field jacket_files? table<integer, string>   -- [新增] 按难度覆盖曲绘，如 { [3]="3.jpg" }
---@field small_jacket_filename? string          -- 默认 256px 缩略图（如 "base_256.jpg"）
---@field small_jacket_files? table<integer, string> -- [新增] 按难度覆盖 256px 缩略图
---@field audio_filename? string                 -- 默认音频（如 "base.ogg"）
---@field audio_files? table<integer, string>    -- [新增] 按难度覆盖音频，如 { [3]="3.ogg" }
---@field preview_audio_filename? string         -- [新增] 选曲预览音频（如 "preview.ogg"）
---@field background_filename? string            -- 默认自定义背景图
---@field background_files? table<integer, string> -- [新增] 按难度覆盖背景图
---@field rating_class? integer                  -- 旧字段默认主难度（默认 2）
---@field declared_class_mask? integer           -- 若省略，根据 aff_files 或 song_json 自动推导位掩码
---@field keep_local_scores? boolean
```

> **底层修复要求**：`LiveCatalogService::handle_aff_path`、`handle_jacket_path`、`handle_audio_path` 需改为按传入 `rating_class` 优先查询对应 `*_files[rating_class]`，未配置时再回落到曲目主文件；VFS 挂载按实际存在难度精准映射，不再将不存在的难度强行绑定到同一 `.aff`。

#### 曲包全生命周期、曲目迁移与自定义分类 API

```lua
---@class ArkLivePackUpdateSpec
---@field pack_json? string          -- 更新后的 pack JSON（名称/描述等）
---@field cover_path? string         -- 曲包封面宿主图片路径（自动挂载并刷新）
---@field custom_category? string    -- 归属的自定义分类 ID
---@field after_pack_id? string      -- 调整自定义曲包相对排序
---@field before_pack_id? string

---热注销 Mod 自身注册的自定义曲包。
---若 opts.cascade_songs == true，同时注销该包下所有自定义曲目；否则曲包非空时返回 false, err。
---@param pack_id string
---@param opts? { cascade_songs?: boolean }
---@return boolean ok, string? err
function ark.catalog.hot_unregister_pack(pack_id, opts) end

---热更新自定义曲包的名称、描述、封面、分类或排序（不破坏包内已有曲目绑定）。
---@param pack_id string
---@param patch ArkLivePackUpdateSpec
---@return boolean ok, string? err
function ark.catalog.hot_update_pack(pack_id, patch) end

---将自定义曲目从一个自定义曲包移动到另一个自定义曲包（官方曲包/官方曲目均禁止作为源或目标）。
---@param song_id string
---@param target_pack_id string
---@return boolean ok, string? err
function ark.catalog.move_custom_song(song_id, target_pack_id) end

---为自定义曲包绑定或替换封面图（宿主路径），自动刷新 Pack 封面路由并清理旧纹理缓存。
---@param pack_id string
---@param host_image_path string
---@return boolean ok, string? err
function ark.catalog.set_pack_cover(pack_id, host_image_path) end

---@class ArkCustomCategorySpec
---@field title_localized table<string, string> -- 多语言分类标题，如 { en = "My Charts", ["zh-Hans"] = "我的自制谱" }
---@field order? integer                        -- 排序权重（越小越靠前）
---@field accent_color? string                  -- 可选主题色（"#RRGGBB"）
---@field icon_path? string                     -- 可选分类图标路径

---定义或更新自定义曲库分类（仅作用于自制曲包与 Mod 曲库 UI；原生 PackList 中曲包自动映射至安全分区）。
---@param category_id string
---@param spec ArkCustomCategorySpec
---@return boolean ok, string? err
function ark.catalog.define_custom_category(category_id, spec) end

---@param category_id string
---@return boolean
function ark.catalog.remove_custom_category(category_id) end

---@return table[] categories
function ark.catalog.list_custom_categories() end
```

#### 原生选曲体验补齐（内部透明修复）

- **仅含高难度自定义曲包探针回退**：在 `LiveCatalogService` 中挂钩曲包歌曲可用性检查（`packSongs` 探针），当自定义曲包在 `ratingClass == 0` 下返回空时，自动按 `2 (FTR) -> 3 (BYD) -> 4 (ETR) -> 1 (PRS)` 回退探测，避免玩家点击仅含 FTR/BYD 的自定义曲包时无法进入。
- **`Pack::imagePath` 钩子**：优先使用 `Pack::imagePath` 动态路由自定义曲包封面（摆脱当前固定 3 路径 VFS 猜测）；若当前 Profile 未配置该符号，自动降级为既有 VFS 路径挂载。

### 3.3 封面与背景图像处理平台接口

- **所属 IDL**：`sdk/idl/platform_bridge.yaml`（C-ABI `ArkPlatformBridgeAPI` 版本 `1.1 -> 1.2`）
- **权限与层级**：`ARK_CAP_FILE_IMPORT`，`tier: privileged`，异步后台执行 + `main_gl` 回调
- **路径安全边界**：`src_path` 与 `dst_path` 经 `PlatformBridgeService` 严格校验，必须落在 Mod 私有存储目录、资产仓库（`store_root`）或导入暂存区（`staging_root`）内，拒绝符号链接逃逸与任意外部路径写入。

#### Lua API 签名

```lua
---@class ArkImageProcessOpts
---@field width integer                     -- 目标宽度（16..4096）
---@field height integer                    -- 目标高度（16..4096）
---@field fit? "cover_crop"|"contain"|"stretch" -- 缩放策略，默认 "cover_crop"（等比缩放并居中裁切）
---@field format? "png"|"jpeg"              -- 输出编码格式，默认按 dst_path 后缀推导
---@field quality? integer                  -- JPEG 质量 1..100，默认 92
---@field bg_color? string                  -- "contain" 模式留边填充色（"#RRGGBBAA"），默认透明/纯黑
---@field max_input_pixels? integer         -- 防解码 OOM 上限，默认 33554432（32MP）

---@class ArkImageProcessResult
---@field ok boolean
---@field width? integer
---@field height? integer
---@field bytes? integer
---@field error? string

---异步解码、缩放/居中裁切并编码图片（典型用途：生成 512x512 曲绘、256x256 缩略图、272x360 曲包封面、1920x1080 背景）。
---@param src_path string
---@param dst_path string
---@param opts ArkImageProcessOpts
---@param callback fun(res: ArkImageProcessResult)
---@return integer|nil req_id, string? err
function ark.platform.process_image(src_path, dst_path, opts, callback) end

---@class ArkPlaceholderCoverSpec
---@field title string                      -- 主标题（支持中/日/韩/英自动换行与省略）
---@field subtitle? string                  -- 副标题（如曲目数或谱师名）
---@field width? integer                    -- 默认 272（曲包封面标准宽）
---@field height? integer                   -- 默认 360（曲包封面标准高）
---@field bg_top_color? string              -- 顶部渐变色，默认 "#2A2440"
---@field bg_bottom_color? string           -- 底部渐变色，默认 "#141124"
---@field accent_color? string              -- 边框与装饰线色，默认 "#9A7CFF"
---@field style? "pack_card"|"jacket_square" -- 预设排版样式，默认 "pack_card"

---异步渲染带本地化标题的默认占位封面 PNG（Android 侧使用原生 Bitmap/Canvas/StaticLayout，零额外字体体积）。
---@param dst_path string
---@param spec ArkPlaceholderCoverSpec
---@param callback fun(res: ArkImageProcessResult)
---@return integer|nil req_id, string? err
function ark.platform.render_placeholder_cover(dst_path, spec, callback) end
```

### 3.4 绑定与维护成本

- 多难度路由、分类元数据、`process_image` / `render_placeholder_cover`：**+0 二进制偏移**。
- `hot_unregister_pack` / `hot_update_pack` / `move_custom_song`：完全复用现有 `LiveCatalogOffsets`（`PacksOrderVectorOffset`、`PacksByIdTreeOffset`、`SongPackPtrOffset` 在三份 Profile 中**均已就绪**）。
- `Pack::imagePath` 与 `packSongs` 探针：仅新增 **2 个 Verified Symbols**（直接绑定成本 +2，且均可独立降级）。

---

## 4. 领域三：窗口级输入拦截、触摸防粘连与交互 UI 增强

### 4.1 痛点分析

1. **模态弹窗导致底层触摸“粘连”**：`TouchRouterService` 目前仅 Hook `GLViewImpl::handleTouchesBegin/Move/End`（槽 28/29/30）。当玩家在游玩中按住 Hold/Arc 时唤出 Mod 面板（`push_modal`），底层 `GameScene` 收不到 `TouchesEnd` 或 `TouchesCancel`，导致手指状态在引擎内卡死。
2. **无法拦截返回键与外接键盘快捷键**：`TouchRouterService` 位于 Cocos 触摸层，无法感知 Android 系统返回键（`KEYCODE_BACK`）、键盘按键（如平板/模拟器上的空格暂停、左右方向键微调进度、热键开关面板）或手柄输入。
3. **跨场景 HUD 与交互控件构建繁琐**：
   - 场景切换时（如 `SongSelectScene -> GameScene -> GameResultScene`），挂在旧场景上的 Mod 悬浮球/状态栏会被销毁，每个 Mod 都要手写重建与状态同步逻辑。
   - 缺少轻量化非阻塞提示（`Toast`），目前仅能弹出阻断式 `show_alert` 对话框。
   - 缺少开箱即用的水平/垂直滑动条（Slider）交互基元，时间轴拖拽、音量/倍速滑块需要手工换算屏幕坐标。

### 4.2 输入拦截、触摸取消与按键路由接口

- **所属 IDL**：`sdk/idl/ui_tree.yaml`（`ark.ui`）+ `sdk/idl/input_pipeline.yaml`（`ark.input_pipeline`）+ `ArkPlatformBridge.java`
- **权限与层级**：
  - `ark.ui.push_modal` / `on_key_event`：`ARK_CAP_HUD_OVERLAY`，`tier: standard`，`thread: main_gl`
  - `ark.input_pipeline.set_game_input_blocked`：`ARK_CAP_HUD_OVERLAY`（若作用于游玩期则受 `ARK_CAP_TIMELINE_CONTROL` / `tier: offline` 门控或仅作用于 UI 覆盖层屏蔽）

#### Lua API 签名

```lua
---@class ArkModalOpts
---@field cancel_active_touches? boolean  -- 压入模态时是否向底层合成 handleTouchesCancel，默认 true
---@field allow_nodes? integer[]          -- 放行触摸白名单节点句柄（及其子节点仍可交互）
---@field block_back_key? boolean         -- 是否拦截 Android 返回键，默认 true
---@field on_back_key? fun()              -- 返回键被拦截时触发的回调（常用于关闭弹窗）

---压入触摸与返回键模态拦截层（向后兼容旧版单参 push_modal(modal_id)）。
---@param modal_id string
---@param opts? ArkModalOpts
---@return boolean
function ark.ui.push_modal(modal_id, opts) end

---@class ArkKeyEvent
---@field key_code integer                -- Android KeyEvent keyCode（如 KEYCODE_BACK=4, KEYCODE_SPACE=62）
---@field key_name string                 -- 规范化名称（如 "back", "space", "left", "right", "escape", "a".."z"）
---@field action "down"|"up"|"repeat"
---@field ctrl boolean
---@field shift boolean
---@field alt boolean

---注册全局按键/返回键监听器。回调返回 true 表示消费该事件并阻止传给游戏。
---安全硬限制：系统音量键（VOLUME_UP/DOWN/MUTE）与电源键（POWER）永远直通系统，不派发、不拦截。
---@param handler fun(ev: ArkKeyEvent): boolean?
---@param opts? { priority?: integer, scene_filter?: string[] }
---@return integer handle
function ark.ui.on_key_event(handler, opts) end

---@param handle integer
---@return boolean
function ark.ui.unregister_key_event(handle) end

---@class ArkInputBlockOpts
---@field block_touch? boolean            -- 屏蔽传往游戏底层引擎的触摸，默认 true
---@field block_back_key? boolean         -- 屏蔽返回键传往游戏，默认 true
---@field block_keyboard? boolean         -- 屏蔽键盘/快捷键传往游戏，默认 true
---@field cancel_active_touches? boolean  -- 开启屏蔽瞬间合成一次活跃触点取消，默认 true
---@field allow_ui_overlays? boolean      -- 是否仍允许已注册的 Mod Overlay 按钮/滑块响应触摸，默认 true

---在窗口/输入路由层统一开关底层游戏输入屏蔽（引用计数按 mod_id 隔离，Mod 卸载自动释放）。
---@param blocked boolean
---@param opts? ArkInputBlockOpts
---@return boolean
function ark.input_pipeline.set_game_input_blocked(blocked, opts) end
```

### 4.3 交互 UI 增强接口

- **所属 IDL**：`sdk/idl/ui_tree.yaml`（`ark.ui`）与 `sdk/idl/platform_bridge.yaml`（`ark.platform`）

```lua
---显示非阻塞轻量提示条（不打断游玩、不抢占焦点）。
---ark.platform.show_toast 使用 Android 原生 Toast；ark.ui.show_toast 使用游戏内统一样式顶层浮条（无需 platform_ui 特权）。
---@param message string
---@param duration? "short"|"long"        -- 默认 "short"
---@return boolean
function ark.platform.show_toast(message, duration) end

---@param message string
---@param duration_sec? number            -- 默认 2.0
---@return boolean
function ark.ui.show_toast(message, duration_sec) end

---@class ArkPersistentOverlayOpts
---@field z_order? integer                -- 默认 9000
---@field scenes? string[]|"all"          -- 自动显示的场景白名单，默认 "all"
---@field visible? boolean                -- 初始可见性，默认 true

---创建跨场景持久悬浮容器。Runtime 在 SceneExitPre/SceneEnter 时自动 retain 并重挂至新场景，
---避免 Mod 在每次切场景后反复重建悬浮按钮或 HUD；Mod 卸载时自动销毁回收。
---@param overlay_id string
---@param opts? ArkPersistentOverlayOpts
---@return integer|nil root_node_handle, string? err
function ark.ui.create_persistent_overlay(overlay_id, opts) end

---@param overlay_id string
---@param scenes string[]|"all"
---@return boolean
function ark.ui.set_persistent_overlay_scenes(overlay_id, scenes) end

---@param overlay_id string
---@return boolean
function ark.ui.destroy_persistent_overlay(overlay_id) end

---@class ArkSliderSpec
---@field x number
---@field y number
---@field width number
---@field height? number                  -- 默认 28
---@field min? number                     -- 默认 0.0
---@field max? number                     -- 默认 1.0
---@field value? number                   -- 初始值
---@field step? number                    -- 可选步进（0 表示连续）
---@field z_order? integer
---@field track_color? integer[]          -- {r,g,b,a}
---@field fill_color? integer[]           -- {r,g,b,a}
---@field thumb_color? integer[]          -- {r,g,b,a}

---创建基于 TouchRouter + DrawNode 的可拖拽滑动条组件（返回可操控句柄，支持进度更新与拖动阶段回调）。
---@param parent_handle integer
---@param spec ArkSliderSpec
---@param on_change fun(value: number, phase: "begin"|"move"|"end"|"cancel")
---@return integer|nil slider_handle
function ark.ui.create_slider(parent_handle, spec, on_change) end

---@param slider_handle integer
---@param value number
---@return boolean
function ark.ui.set_slider_value(slider_handle, value) end
```

### 4.4 绑定与维护成本

- `Window.Callback` 代理、`on_key_event`、`show_toast`：纯 Java/JNI 实现（**+0 二进制偏移**）。
- `create_persistent_overlay`、`create_slider`、`ark.ui.show_toast`：复用既有 `UiBridgeService`、`TouchRouterService`、`Node::retain/release` 与场景事件总线（**+0 二进制偏移**）。
- `handleTouchesCancel` 合成防粘连：仅新增 **1 个 Cocos VTable 槽**（`GLViewImplSlots.HandleTouchesCancel`，Cocos2d-x 3.12 零历史 churn；直接成本 +2）。

---

## 5. 领域四：精选高实用性扩展 —— 音频保调、波形峰值提取与预排程 SFX 同步

### 5.1 选型理由

音频能力是练习器、谱面编辑器、音频可视化与变速玩法 Mod 的共同底座。当前 `FmodAudioService` 已完成 FMOD 核心句柄捕获与变速框架，**极低成本**即可释放三项高价值能力。

### 5.2 接口设计与底层增强

- **所属 IDL**：`sdk/idl/lua_services.yaml`（`ark.audio` 命名空间）
- **权限与层级**：
  - `set_pitch_preserve` / `is_pitch_preserve`：`ARK_CAP_AUDIO_CONTROL`，`tier: standard`（若在 `GameScene` 游玩期间变更则遵守 `allow_live_gameplay_audio_mutation` 门控并标记离线/未保存）
  - `extract_waveform`：`ARK_CAP_AUDIO_CONTROL`，`tier: standard`，只读异步分析

#### Lua API 签名

```lua
---开启或关闭倍速播放时的音高保持（Pitch Preservation）。
---底层基于 FMOD PitchShift DSP：
---  - 0.5x ~ 2.0x：单级 FMOD_DSP_TYPE_PITCHSHIFT（FFTSIZE=2048/4096）
---  - 0.25x ~ <0.5x：自动级联双级 PitchShift DSP，每级分摊 sqrt(1/rate)，消除 0.5x 以下音高失真。
---@param enabled boolean
---@return boolean
function ark.audio.set_pitch_preserve(enabled) end

---@return boolean
function ark.audio.is_pitch_preserve() end

---@class ArkWaveformSource
---@field song_id? string                 -- 按曲目解析音频（兼容官方 APK 资产与热注册自定义曲）
---@field difficulty? integer             -- 0..4（支持解析难度覆盖音频）
---@field path? string                    -- 直接指定 VFS 虚拟路径或授权宿主路径（与 song_id 二选一）

---@class ArkWaveformOpts
---@field bins? integer                   -- 输出采样柱数量，默认 256，范围 16..4096
---@field mode? "peak"|"rms"              -- 振幅聚合方式，默认 "peak"
---@field start_ms? integer               -- 可选截取起点，默认 0
---@field end_ms? integer                 -- 可选截取终点，默认全曲末尾

---@class ArkWaveformResult
---@field ok boolean
---@field duration_ms? integer
---@field sample_rate? integer
---@field channels? integer
---@field bins? number[]                  -- 归一化振幅数组 [0.0, 1.0]，长度 == opts.bins
---@field error? string

---在后台工作线程异步提取音频波形包络（供练习时间轴、谱面编辑器与可视化 HUD 使用）。
---内置轻量 LRU 缓存（按规范化路径+区间+bins 缓存），重复查询毫秒级返回。
---@param source ArkWaveformSource
---@param opts? ArkWaveformOpts
---@param callback fun(res: ArkWaveformResult)
---@return integer|nil req_id, string? err
function ark.audio.extract_waveform(source, opts, callback) end

---[Phase-2 扩展位点] 为指定曲目与倍速注册离线预渲染 BGM 源覆盖（供可选高音质拉伸 Native Extension 挂载）。
---@param song_id string
---@param difficulty integer
---@param rate number
---@param host_audio_path string|nil      -- 传 nil 清除覆盖
---@return boolean
function ark.audio.set_bgm_source_override(song_id, difficulty, rate, host_audio_path) end
```

#### 底层透明增强：预排程谱面 SFX 倍速同步

- 针对 `AudioProviderFMODAndroid::loadAndScheduleSfxOnMainBGM` 与已存在的 `audio_provider_set_bgm_position`：
  - 当 `playback_rate != 1.0` 时，自动按倍速缩放延迟排程的谱面特殊音效（如特定谱面的内嵌语音/音效）触发时刻与播放频率。
  - 在 `ark.game.seek()` 执行时自动清除旧时间线上尚未触发的预排程 SFX，杜绝回拖后的延迟爆音。

### 5.3 绑定与维护成本

- `set_pitch_preserve`（含双级 DSP）、`extract_waveform`（FMOD `FMOD_OPENONLY` + `Sound::readData` 或 Android `MediaExtractor`/`MediaCodec` 后台解码）、`set_bgm_source_override`：**+0 二进制偏移**。
- 预排程 SFX 同步：仅新增 **1 个 Verified Symbol**（`loadAndScheduleSfxOnMainBGM`，直接绑定成本 +1）；`setBGMPosition` 在 Profile 中已存在。

---

## 6. 领域五：精选高实用性扩展 —— 游玩期控制、Seek 视觉修复与精确音画同步

### 6.1 选型理由

当前 `ark.game.seek()`、`ark.game.set_playback_rate()` 与 `ark.input_pipeline.set_autoplay()` 已搭好骨架，但在真实练习与谱面预览中仍存在几个高频痛点：6K 曲目回拖视角错位、负偏移曲目跳开头异常、倍速下设备延迟偏移错位、高刷屏微小抖动、以及缺少原生 No-Fail / 判定抑制 / 分段倒计时预备。将这些能力在 Runtime 层一次性做扎实，可让所有练习、回放与玩法 Mod 直接获得接近原生补丁的稳定性。

### 6.2 新增游玩期控制接口

- **所属 IDL**：`sdk/idl/gameplay.yaml`（`ark.game` + `ArkGameplayAPI` 版本 `1.2 -> 1.3`）
- **权限与层级**：`ARK_CAP_TIMELINE_CONTROL`，`tier: offline`（强离线沙箱 + 自动锁存 `NOT SAVED`），`thread: main_gl`

```lua
---开关游戏引擎原生 No-Fail 标志（阻止 HP 归零触发 Track Lost 与失败动画，优于每帧手改 HP）。
---@param enabled boolean
---@return boolean
function ark.game.set_no_fail(enabled) end

---@return boolean
function ark.game.is_no_fail() end

---在任意游玩场景下安静退回选曲界面（不触发结算弹窗、不提交/写入本地成绩）。
---@return boolean
function ark.game.quit_to_song_select() end

---@class ArkJudgeSuppressOpts
---@field suppress_judge? boolean         -- 抑制判定结算与 HP/分数变动，默认与 enabled 一致
---@field suppress_burst? boolean         -- 抑制打击光效与判定文字，默认与 enabled 一致
---@field suppress_hit_sfx? boolean       -- 抑制 Tap/Hold/Arc 打击音效，默认与 enabled 一致

---统一门控游玩期判定、视觉反馈与打击音效（常用于时间轴拖动预览、预备期与纯观赏模式）。
---@param enabled boolean
---@param opts? ArkJudgeSuppressOpts
---@return boolean
function ark.game.set_judgement_suppressed(enabled, opts) end

---@class ArkPrepareSegmentOpts
---@field lead_real_ms? integer           -- 绝对真实时间预备时长（毫秒，默认 1500；自动按 rate 折算谱面毫秒）
---@field freeze_enwiden? boolean         -- 预备期冻结 6K enwidencamera/enwidenlanes 过渡，默认 true
---@field suppress_until_start? boolean   -- 到达 start_ms 前自动屏蔽误触判定，默认 true
---@field pause_after? boolean            -- 是否停留在预备起点暂停等待，默认 false
---@field keep_combo? boolean             -- 默认 false

---分段练习/预览一键预备：按真实墙钟倒退 lead_real_ms 启动，并正确初始化 6K 摄像机与音频原点。
---@param start_ms integer
---@param opts? ArkPrepareSegmentOpts
---@return boolean
function ark.game.prepare_segment(start_ms, opts) end

---@class ArkTimingPolicyOpts
---@field scale_device_offset? boolean    -- 倍速时仅对设备延迟按 rate 缩放（aff + round(device * rate)），默认 true
---@field smooth_audio_sync? boolean      -- 开启 32ms 节流平滑音画同步，消除高刷/变速抖动，默认 true

---配置 GameplayTimingService 的倍速偏移补偿与平滑同步策略。
---@param opts ArkTimingPolicyOpts
---@return boolean
function ark.game.set_timing_policy(opts) end
```

### 6.3 既有接口底层透明修复（无需改变既有 Lua 签名）

1. **`ark.game.seek()` 视觉与负偏移完整修复**：
   - **6K 摄像机宽度强制提交（+0 新偏移）**：Profile 中已存在 `GameplaySeams.GameEnwidenCamFactorOffset`（`0x60`）与 `GameplaySeams.GameEnwidenCamPrevFactorOffset`（`0x64`）。在 seek 重算 `enwidencamera` 目标系数后，若与旧帧值不同（或为强制刷新），同步改写 `prev_factor` 触发原生 `TrackLayer` 在下一帧提交正确的 6K 视口宽度。
   - **负 `AudioOffset` 与 0ms 前区间初始化**：读取既有 `LogicChartAudioOffsetOffset` / `TimelineAudioOffsetMsOffset`，在 seek 目标位于音频实际起点之前时正确初始化音乐时间原点（`initializeMusicOrigin`），避免静音或音频提前抢跑。
   - **音符残影清理（P1）**：回跳时清理活跃 Arc 裁剪进度、隐藏残留 Arc 头部标记以及已缓存 Hold 状态，消除回拖后的“残影蛇”与“幽灵长条”。
2. **`GameplayTimingService` 倍速设备延迟校准与 32ms 平滑同步（+0 新偏移）**：
   - 区分谱面固定偏移 `aff_offset`（谱面时钟域）与玩家设备音频延迟 `device_offset`（墙钟域），在倍速游玩时应用 `effective_offset = aff_offset + round(device_offset * rate)`，防止 `0.5x` 或 `1.5x` 变速后判定整体偏早/偏晚。
   - 在高刷新率（90/120/144Hz）或变速模式下，以 32ms 最小同步间隔进行平滑漂移收敛，暂停/恢复/seek 时立即硬锚定，兼顾低抖动与低漂移。
3. **`ark.input_pipeline.set_autoplay()` 补全（+0 ~ +1 新绑定）**：
   - 将当前写死的 `35ms` 单帧自动打击上限改为动态窗口 `max(35, ceil(frame_dt_ms * rate * 1.5))`，消除 `1.5x–2.0x` 倍速或低帧率下的 Autoplay 偶发漏判。
   - 补齐 Hold 持续与 Arc 捕获时的原生音效触发。

### 6.4 绑定与维护成本

- 6K 摄像机修复、`prepare_segment` 冻结 `enwiden`、设备 Offset 倍速校准、SmoothAudioSync、Autoplay 动态窗口：**+0 二进制偏移**（所需 `GameplaySeams.GameEnwiden*`、`LogicChartAudioOffsetOffset`、`TimelineAudioOffsetMsOffset` 均已在三份 Profile 中验证就绪）。
- `quit_to_song_select` 泛化：复用现有 `GameplaySeams.GameSceneQuitRequestedSlot` 与 `Director` 接口（**+0 ~ +1**）。
- `set_no_fail`、`set_judgement_suppressed`、Arc 裁剪/头标重置：预计新增 **3~5 个 `GameplaySeams` 结构体偏移/符号**（直接绑定成本约 +15~+25，无 `code_patch`，且每项注册独立能力位以便跨版本降级）。

---

## 7. 分期实施路线图（Phased Roadmap）

遵循**“零二进制绑定增量 / 最高通用收益优先”**原则，建议分三个迭代交付：

```mermaid
flowchart LR
    P0["Phase 0 (P0): 纯 C++/Java/IDL 交付\n+0 二进制偏移 | 跨版本零风险"] --> P1["Phase 1 (P1): 少量低 Churn 绑定\n覆盖 3 份 Profile | 完整原生手感"]
    P1 --> P2["Phase 2 (P2): 独立扩展钩点与高阶组件\n离线 HQ 音频扩展 + 示范 Mod 升级"]
```

### Phase 0（P0 — 零新增游戏偏移，最快落地）

1. **VFS 与元数据**：
   - 实现 `ark.vfs.add_rewrite_rule` / `remove_rewrite_rule` / `clear_rewrite_scope` / `list_assets` 及保护路径安全黑名单。
   - 补全 `CatalogSong` / `CatalogDifficulty` / `CatalogPack` 缺失字段与 `ark.catalog.resolve_bg_path`。
2. **多难度自制曲与曲包管理（主机侧）**：
   - 升级 `LiveSongSpec` 支持 `aff_files` / `jacket_files` / `small_jacket_files` / `audio_files` / `background_files` / `preview_audio_filename`，修复多难度 VFS 与路径路由。
   - 实现 `hot_unregister_pack`、`hot_update_pack`、`move_custom_song` 与 `define/remove/list_custom_category`。
3. **平台图像与基础交互 UI**：
   - 在 `ArkPlatformBridge.java` + `PlatformBridgeService` 实现 `process_image`、`render_placeholder_cover`、`show_toast`。
   - 实现 `Window.Callback` 代理与 `ark.ui.on_key_event` / `ark.input_pipeline.set_game_input_blocked`（含系统音量/电源键硬保护）。
   - 实现 `ark.ui.create_persistent_overlay`、`ark.ui.show_toast`、`ark.ui.create_slider`。
4. **音频与游玩引擎零偏移修复**：
   - 暴露 `ark.audio.set_pitch_preserve` 并补齐 `0.25x–0.5x` 双级 FMOD PitchShift DSP。
   - 实现后台线程 `ark.audio.extract_waveform`（含 LRU 缓存）。
   - 落地 `ark.game.seek()` 6K 摄像机提交修复、`ark.game.prepare_segment`、`set_timing_policy`（设备偏移倍速校准 + SmoothAudioSync）以及 Autoplay 高倍速动态窗口修复。

### Phase 1（P1 — 少量新 Profile 绑定，补齐原生级细节）

> 同步更新全部三份 Profile：`android-arm64-74c3213a`（6.x）、`android-arm64-831159a0`（7.3.1）、`android-arm64-bddf7389`（7.3.1c）

1. 新增 `GLViewImplSlots.HandleTouchesCancel`：实现 `push_modal` / `set_game_input_blocked` 开启时的自动活跃触点取消（防粘连）及 `allow_nodes` 白名单。
2. 新增 `Pack::imagePath` 与 `packSongs` 探针符号：实现 `ark.catalog.set_pack_cover` 精准路由与仅含高难度自定义曲包点击兜底。
3. 新增 `GameScene` 原生 `noFail` 偏移与判定/打击特效/打击音效门控点：交付 `ark.game.set_no_fail`、`ark.game.set_judgement_suppressed`、`ark.game.quit_to_song_select`。
4. 新增 `AudioProviderFMODAndroid::loadAndScheduleSfxOnMainBGM` 符号：补全预排程谱面 SFX 的倍速缩放与 seek 清理。
5. 补全 `ark.game.seek()` 的 Arc 网格裁剪重置、Arc 头标隐藏、缓存 Hold 清理与负偏移 `initializeMusicOrigin`。

### Phase 2（P2 — 可选生态扩展与范例升级）

1. 开放 `ark.audio.set_bgm_source_override` 扩展位点，允许独立 Native Extension 按需提供离线高保真时域拉伸（如 Signalsmith Stretch / SoundTouch）与磁盘缓存，不增加核心加载器包体积。
   原生扩展可通过 `ArkRuntimeServicesAPI` v1.4 表尾的 `audio_set_bgm_source_override` 注册同一来源。资产需保持源音频的逻辑时长和 seek 坐标。若扩展以 `sample_rate` 生成 `1 / rate` 倍采样数，则输出文件应声明 `sample_rate / rate` 作为采样率。加载器按所选倍率播放，并在该倍率下跳过实时音高校正。共用的 `base.ogg` 使用难度 `-1` 注册，独立难度音频可使用 `0..4`。传入空路径可清除调用 Mod 的注册。
2. 在 `ark.ui` 中视社区反馈补充虚拟化滚动列表容器（用于百首级自定义曲库与主题预览列表）。
3. 升级内置示例 `examples/ark.practice` 与 `examples/ark.custom_importer`，完整演示新接口用法并作为端到端回归测试样本。

---

## 8. IDL 契约变更、绑定成本预算与验收门禁

### 8.1 受影响的 IDL 文件与版本演进

| IDL 文件 | 涉及命名空间 / C-ABI 表 | 建议 C-ABI 版本号 | 兼容性 |
| :--- | :--- | :---: | :--- |
| `sdk/idl/core.yaml` + `host_vfs.yaml` | `ark.vfs` / `ArkHostVfsAPI` | `1.1 -> 1.2` | 向后兼容（表尾追加） |
| `sdk/idl/live_catalog.yaml` | `ark.catalog` / `ArkLiveCatalogAPI` | `1.1 -> 1.2` | 向后兼容（结构追加字段 + 表尾追加方法） |
| `sdk/idl/platform_bridge.yaml` | `ark.platform` / `ArkPlatformBridgeAPI` | `1.1 -> 1.2` | 向后兼容（表尾追加） |
| `sdk/idl/ui_tree.yaml` | `ark.ui` / `ArkUiTreeAPI` | `1.2 -> 1.3` | 向后兼容（表尾追加） |
| `sdk/idl/input_pipeline.yaml` | `ark.input_pipeline` / `ArkInputPipelineAPI` | `1.0 -> 1.1` | 向后兼容（表尾追加） |
| `sdk/idl/lua_services.yaml` | `ark.audio` | Lua-only | 向后兼容 |
| `sdk/idl/gameplay.yaml` | `ark.game` / `ArkGameplayAPI` | `1.2 -> 1.3` | 向后兼容（表尾追加） |

> 建议新增功能均沿用现有 15 个核心能力 ID（`ark.cap.vfs_overlay`、`ark.cap.hud_overlay`、`ark.cap.audio_control`、`ark.cap.timeline_control`、`ark.cap.platform_ui`、`ark.cap.file_import`），无需新增顶层权限位，降低 Mod 作者与用户授权心智负担。

### 8.2 绑定维护成本预算（参照 `docs/API_BINDING_COST_GRAPH.md`）

- **Phase 0**：`code_patch=0`、`struct_offset=0`、`vtable_slot=0`、`symbol=0` -> **新增绑定维护成本 = 0**。
- **Phase 1**：`code_patch=0`、`vtable_slot=1`（+2）、`symbol=3`（+3）、`struct_offset=3~5`（+15~+25） -> **总新增直接成本约 +20 ~ +30**（占当前核心总直接成本 `< 1.5%`，且全部分布于可优雅降级节点）。

### 8.3 强制工程门禁与测试验证清单

#### 自动化静态与构建门禁（每次提交必过）

```bash
python tools/sdk_idl.py
python tools/gen_api_binding_cost_graph.py
python tools/check_generated_artifacts.py
python tools/audit_sdk_static.py
```

#### 宿主机 CTest 单元测试矩阵

- **VFS 规则引擎**：精确/前缀/通配符优先级与排除列表、`vfs://` 防递归环、受保护路径（`songlist`/`packlist`/`.db`）拒绝重写、作用域卸载清空。
- **Catalog 与 LiveCatalog**：新增元数据字段解析、`resolve_bg_path` 优先级（难度 `bg` > `bg_daynight` > `bg_inverse` > 曲目 `bg`）、多难度 `aff_files`/`jacket_files`/`audio_files` 精确路由与回落、`hot_unregister_pack`（级联/非空拦截）、`move_custom_song`、拒绝篡改官方 `song_id`/`pack_id`。
- **平台图像处理**：`cover_crop` / `contain` 尺寸精度、非法路径穿越拦截、超大分辨率像素上限防 OOM、占位封面生成非空 PNG 校验。
- **音频与同步**：双级 PitchShift 系数拆分（`0.25x`、`0.35x`、`0.5x`、`1.0x`、`2.0x`）、波形提取归一化区间与 LRU 缓存命中、设备偏移倍速公式与 32ms 平滑同步数值仿真。

#### Android 真机冒烟验收（覆盖 6.15.0 / 7.3.1 / 7.3.1c）

1. **全局视觉替换**：一条 `add_rewrite_rule` 替换全曲背景 + 6K 额外轨道，进入 `GameScene` 生效、返回选曲界面不受污染、`clear_rewrite_scope` 后立即恢复原版。
2. **多难度导入与封面**：导入含 PST/FTR/BYD 三难度与独立 BYD 曲绘/音频的自制曲，经 `process_image` 生成 512/256 曲绘与 272×360 曲包封面，验证各难度切换正确加载、自定义曲包改名/移曲/删除无崩溃。
3. **无粘连交互与返回键**：游玩中按住 Arc 时呼出模态面板，验证底层 Arc 立即安全取消无卡死；按系统返回键关闭面板；音量键始终正常调节系统音量；跨场景悬浮按钮在选曲/游玩/结算间平滑保留。
4. **音频与游玩期稳定性**：`0.25x` 开启保调无破音/音高漂移；时间轴异步显示波形；6K 曲目及负 `AudioOffset` 曲目反复 `prepare_segment` / `seek` 视角与音频原点无错位；开启 `set_no_fail` 零血不失败；确认任意游玩期修改均触发 `NOT SAVED` 且不写入官方本地/在线成绩。
