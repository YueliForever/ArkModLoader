# six_characters_game_practice 的 Lua Mod 可行性报告

> **归档说明**：本文档为历史规划/可行性研究记录，已归档至 `docs/archive/`；当前实现与接口请以根目录 `README.md`、`docs/` 及 `wiki/` 为准。


评估日期为 2026-11-29。原项目基准为 `six_characters_game_practice` 的 `0a214f51`，以 `7.0.255c` 引擎的 fix4 与 ArcPrac 说明为功能范围。SDK 基准为 ArkModLoader `1.1.0-alpha` 的 `c12e984`。

## 结论

**可以用纯 Lua Mod 做出可玩的离线练习器。** 在已经适配的引擎上，现有 `examples/ark.practice` 可作为起点。暂停入口、A/B 编辑、循环、No-Fail、分段预备、变速保调、流速保持、6K 跳转和成绩隔离都有可用接口。下隐和天地键转换也已有 Lua 编译入口，可以先做原型，再用谱面回归确定和原版的差异。

**逐项达到原版练习体验，优先解决预览事务和区间判定。** 原地预备已有音符隐藏，跳过 A 前判定的逻辑目前挂在谱面重建上。暂停预览还需要确认请求是否已经生效，以及失败时保留的状态。原版 `2.50×` 倍速也超出 SDK 范围，当前时间轴、FMOD 和 BGM 替换路径上限均为 `2.00×`。原生 Path I、Path III 可先做逐谱对照，再按实际差异决定是否做独立扩展。

**移植到 SDK 已支持的引擎是首选。** 原版的 `7.0.255c` 没有内置 Profile。若要求在该引擎上运行同一个 Lua Mod，需要单独完成适配。整包的应用身份、联网权限和所含曲目资产属于宿主安装包。Mod 可练习宿主已有且可玩的曲目，也可导入用户有权使用的自制谱。

## 1. 原项目功能与范围

- **练习入口**。仅在普通单曲暂停菜单中开放，排除多人、挑战和特殊剧情流程。面板可拖动 A/B，也可按毫秒精输时间。区间至少 1 秒，到 B 暂停或重开循环。A 时刻的音符仍可判定，跨 A 的 Hold 和 Arc 只跳过之前的判定点。
- **暂停预览**。拖动只保留最新请求，松手提交最终位置。原版重建谱面并固定暂停时间，隐藏旧暂停菜单，保持音乐暂停。应用返回暂停菜单，取消恢复位置和已提交设置。重建已经丢弃的判定无法恢复，本局仍保留练习隔离。结束练习会重开正常整曲。
- **音频与谱面修饰**。`0.50×–2.50×` 保调、同步变速或保持 Note 流速、跳转恢复 6K 镜头和轨道。下隐使用原生 Path I 的渲染行为，天地键转换使用 Path III 的新音符构建规则，两个选项可独立启用并一起预览。
- **整包离线与角色**。fix4 文档记录 561 首曲、1839 张可玩谱，以及本地 BYD / Inscribed 文件路径修复。ArcPrac 在此基础上使用独立应用身份和存档。角色方面，原说明只确认光与对立能沿原生离线路径切换和保存，其他角色的技能、状态对象和全角色可用性均未获确认。仓库 HEAD 提及 IPA 发行资产，但本地跟踪内容没有对应的 iOS 练习源码可供评估。

## 2. 功能对照

| 功能 | 当前 SDK 和 Lua 实现路径 | 结论 |
| --- | --- | --- |
| 暂停入口、半透明面板、拖动和精准输入 | `ark.ui.add_pause_button`、`on_pause_overlay`、DrawNode、`register_drag_rect`、`push_modal`、`ark.platform.show_input`。面板样式、输入解析、最短 1 秒和最后请求合并都可由 Lua 处理。Android 系统输入框依赖平台桥接，游戏内输入可独立实现。 | 可实现 |
| 普通单曲入口限制 | 现有示例按 `GameScene`、离线模式及场景状态限定入口。严格复刻原版还要可靠地区分普通单曲、活动修饰、特殊场景和挑战，当前 Lua 缺统一且可依赖的资格快照。 | 可保守筛选，精确判定有缺口 |
| A 前预备、A 可判、跨 A 长条 | 先 `set_note_hide_before_ms(A)` 再重建，可以走宿主的谱面编译后处理。它只跳过 A 前判定点，对跨 A 的长条保留后段。原地 `prepare_segment` 设置预滚和可见性截止，当前不会主动执行该重建后处理。原版常规路径按 `A - 3000` 谱面毫秒计算；使用 SDK 实时预滚接口时，可用 `round(3000 / rate)` 接近这一口径，并接受曲首位置钳制。 | 重建路径可实现，原地判定有缺口 |
| B 暂停、循环、恢复整曲 | `get_chart_time_ms`、`events.on_frame`、`set_time_frozen` 与 `prepare_segment` 或 `restart_at` 足以编排。当前示例只在循环开启时处理 B，到 B 单次暂停属于 Lua 逻辑。原版与 Lua 方案都按帧观测位置，严格的 B 排他判定没有专门的 SDK 契约。 | 可实现帧级行为 |
| 同一场景暂停定位 | 组合 `set_time_frozen`、`ark.game.seek` 与 UI 可见性控制。普通拖动可直接 seek，使用 `seek` 时可走完整的音频与长条回拖路径。 | 可实现基本预览 |
| 无转场重建、选项预览和回滚 | `apply_chart_aff` / `edit_chart` 已有场景内热换谱，支持 `root`、`expected_revision`、`preserve_time_ms`。但复位到目标时间是热换成功后的尽力操作，seek 失败仍可返回换谱成功。`restart_at` 是原生 relaunch，防连发窗口内也可能返回成功而未发起新重开。Lua 须读回场景、修订和时间。 | 原版事务语义有缺口 |
| 变速保调与流速保持 | `set_clock_rate`、`set_preserve_scroll_speed`、`set_pitch_preserve` 可覆盖 `0.50×–2.00×`，并额外支持低至 `0.25×`。示例在需要流速重建时走 `restart_at`。`set_bgm_source_override` 的倍率校验也锁在 `0.25×–2.00×`。 | `2.00×` 以上有硬缺口 |
| 6K 镜头、轨道及 Arc 回拖 | `seek` 与 `prepare_segment` 已实现重算 `enwidencamera`、`enwidenlanes` 和恢复活跃 Arc 网格。移植仍需用 6K、负 `AudioOffset`、多段 scenecontrol、跨度长条和反复往返的谱实测。 | 已有能力，需移植回归 |
| No-Fail、结算和记录隔离 | `set_no_fail`、`set_finish_suppressed`、`set_not_saved`、`get_not_saved_state` 与 `quit_to_song_select`。预览一旦改变游玩状态即保留 `NOT SAVED`，取消只恢复设置和位置。空白沙箱可以校准，练习应保留音符并使用正常游玩路径。 | 已有能力 |
| 下隐（Path I） | `ark.chart_pipeline.on_chart_build` 支持 `lower_hidden = {start_z = 0, end_z = -8700, arc_floor = 0.2}`，历史 Lua 挑战 Mod 已用此配置。SDK 对原生渲染结果再乘淡出系数，原版使用渲染器内部标志。需要对照 ArcTap 子节点、Flick、原生角色下隐叠加及暂停状态的表现。 | 通用下隐可用，原生行为等价性待验 |
| 天地键转换（Path III） | `ark.chart_pipeline.sky_ranges` 可覆盖整谱或分段。现实现将适用 Tap/Hold 构造成短天空载体上的 ArcTap，并反转已有长 Arc 的高度。原项目直接使用原生 Path III 的 SimpleNote/HoldNote 构建分支，需要对照长条、弧体和判定几何。 | 通用转换可用，原生构建等价性待验 |
| 离线曲库、多难度、封面和试听 | `ark.custom_importer`、`hot_register_pack`、`hot_register_songs`、`set_pack_cover` 支持授权的自制内容，使用自定义 ID，并校验 AFF 和音频。自制曲可导入 BYD/ETR，选曲 UI 可用 `ark.song_select.set_filter` 展示合适的条目。 | 可实现授权曲库 |
| fix4 官方库的本地 BYD / Inscribed 路由与整库解锁 | 原版改变的是打包资源与原生官方选曲/开局决策。SDK 的正式路径处理仍尊重宿主授权与文件检查，官方目录和官方 ID 受保护。 | 宿主策略边界，排除出 SDK 缺口 |
| 换装、原创角色编辑、角色技能 | 现有 `ark.partners` 可替换外观资源、管理原创角色定义及运行离线技能。用 Lua 自建编辑器和选择界面即可组合这些能力。原生搭档列表、完整角色对象状态和部分元数据仍有缺口。见下节。 | Mod 内编辑可做，原生接入部分覆盖 |
| 独立包名、独立存档、移除 INTERNET 权限 | 由 Android Manifest、签名和宿主包决定。Lua 可用 `ark.storage` 管理自身配置并通过离线沙箱隔离练习会话。 | 独立发行层 |

### 2.1 角色替换与编辑

原项目的公开功能说明确认的是光、对立走原生离线选择路径。角色换装和原创角色编辑器属于这次移植可另行加入的能力。当前宿主已提供 `ark.partners` 第一方原生扩展，编辑器本身可用 Lua 实现。外观覆盖和原创角色注册为实验接口，需在 Mod 清单启用 `experimental_apis`。

| 能力 | 实现与范围 |
| --- | --- |
| **替换已有角色外观** | `ark.partners.register_override(id, spec)` 对普通立绘、觉醒立绘和头像建立可撤销的 VFS 覆盖。以使用匹配资源路径的界面为覆盖范围，已加载纹理需要重新加载后验证。`ark.live_art.bind_background_character` 可在支持的场景为数字角色 ID 挂接分层立绘、帧动画或可用的 3D 后端。 |
| **搭建原创角色编辑器** | `register_custom`、`get_custom`、`list_custom`、`select_custom`、`unregister_custom` 可管理原创定义和选择。Lua 可表单编辑名字、头衔、头像、普通/觉醒立绘、技能与三项数值，用 `ark.platform` 导入、裁剪素材，再通过 `ark.storage` 保存编辑内容和所选 ID，启动时重新注册。自建界面可以完整展示这些字段。 |
| **离线自定义技能** | `register_skill` 支持血条配置、判定回血或扣血、持续变化及 Lua `on_judge`、`on_tick` 回调。`set_active_skill` 或原创角色的 `skill_id` 决定使用的技能；实际游玩修改受离线门控并锁存 `NOT SAVED`。`trigger_cutin` 可单独触发立绘、台词和音效，原创角色的技能判定也能引用其演出资源。 |
| **把编辑结果同步到原生搭档系统** | 当前外观替换注册表接受 `display_name`、`flavor_quote` 和演出字段，实际接入只自动挂载立绘与头像。`select_custom` 记录扩展里的原创 ID 并供技能解析使用；它还缺少原生搭档列表插入、所有界面角色标识与元数据同步，以及将 `frag_stat` / `step_stat` / `over_stat` 作为原生三维数值结算的路径。`ark.song_select.set_partner` 维护加载器侧的选择与历史。 |

角色编辑器的交付可先通过 **换装、原创资料、Mod 内选择、离线技能和配置保存** 验收。若要求原创角色进入原生列表，或修改名称、台词、数值后所有原生界面及结算都同步，需单独补原生展示、选择和数值消费接口。觉醒资料字段可编辑，正式觉醒进度和角色所有权由宿主管理。建议分别验证主菜单、选曲、原生搭档对话框和进局后的技能生效，并测试卸载时恢复原外观。

## 3. SDK 缺口与优先级

以下优先级面向这个移植。先验证现有能力，保留会直接影响可玩性的宿主改动。

| 优先级 | 缺口 | 建议范围与验收 |
| --- | --- | --- |
| P0 | **明确标注可练习场景** | 如果要在原生暂停 UI 上自动显示入口，给玩法状态提供统一的只读资格与拒绝原因，覆盖普通单曲、多人、挑战、特殊场景、结果界面及绑定降级。先复用已有玩法状态与场景来源，字段不足再补 Profile。MVP 可只从 Mod 自己选择并启动的明确普通单曲开放。 |
| P0 | **原地预备时跳过 A 前判定** | 若希望用原地 seek 快速循环，让分段预备在同一场景中复用编译后的判定点截止处理，并测试重复回拖后的恢复。以 A 前 Tap、跨 A Hold/Arc、恰在 A 的 ArcTap 为验收。现阶段可在每轮重建前设置截止点并使用已有的重建路径。 |
| P0 | **可确认的暂停预览与恢复事务** | 以场景代次、谱面修订、目标毫秒和请求 ID 串起预览、应用、取消与结束练习。成功应能确认停在目标且音频仍暂停，失败应返回操作结果并让编辑器可继续使用。先把当前热换谱、冻结和 seek 组合跑通。若仍需新建 `GameScene` 的语义，再补无转场重建及完成通知。热重载、换曲与切回标准模式要回收状态，旧局保持 `NOT SAVED`。 |
| P1 | **补齐 `2.01×–2.50×` 保调** | 统一速度范围协商、逻辑时钟、流速补偿、FMOD DSP、排程音效、BGM 替换和重启恢复。仅扩展滑条上限会被宿主钳制。高倍率须在设备上验证音质、音画漂移、双级 DSP 失败回滚。发布前可把选项上限明确设为 `2.00×`。 |
| P1 | **可选的 B 严格边界** | 如果要求 B 时刻之后的 Tap、ArcTap、Hold/Arc 判定点完全不结算，可把区间结束政策交给原生时间轴或判定前的运行时层。加入 B、B+1、跨 B 长条以及低帧率测试。只追求原版的帧级暂停/循环时可继续用 Lua。 |
| P1 | **补充现有编译钩点文档** | 在 IDL 与 Wiki 说明 `on_chart_build` 的 `lower_hidden` 响应、`sky_ranges` 的范围和转换语义、`experimental_apis` 与 `custom_chart` 要求，以及运行时可用性查询（如 `ark.chart_pipeline.status().sky_ranges_ready`）。为同曲不同难度、相邻重建、热重载和组合开关验证回调的归属。文档和 Lua 测试可先做，接口扩展按回归结果决定。 |
| P2 | **原生 Path I / III 等价模式** | 若现有两条规则无法通过外观或判定对照，可增加只对指定离线练习构建生效的可选策略。以已验证 Profile 为开关，保留角色原有效果，避免改动全局挑战状态。每次重建从基线谱开始，防止重复转换。需要引擎专属行为时可放到独立扩展，通过狭窄的 Lua 契约调用。 |
| 版本专项 | **原引擎 `7.0.255c` Profile** | 只在要求兼容原 APK 时启动。至少验证场景生命周期、时间轴、音频、谱面编译、暂停入口和离线隔离的关键绑定。按能力降级并单独跑设备验收。现有覆盖为 `6.x` 基线 / `7.3.1` / `7.3.1c`。 |

## 4. 建议落地顺序

1. **先交付纯 Lua 练习。** 复用 `examples/ark.practice`，加入单次到 B 暂停、精确时间输入、结束练习和清理策略。A/B 循环先走重建后的判定截止路径。用当前可玩曲目起步，倍率上限设为 `2.00×`。以活动场景和谱面修订销毁过时的拖动请求。
2. **接入下隐和天地转换。** 先复用历史 `ark.special_challenge` 的回调形态，在自制测试谱上分别开关再组合。缓存基线 AFF，切换修饰器时从基线重建。确认预览、取消与 retry 在同曲不同难度间不串状态。
3. **再做体验等价。** 优先处理预览结果确认与失败恢复，随后扩展倍速。用逐谱对照定位 Path I/III 的差异，决定是否增加可选原生扩展。把大曲库的资源分发、索引性能与独立 Android 发行作为各自的任务。

### 验收用例

- **A/B 与预览**。组合曲首、负 `AudioOffset`、`A`、`B`、`B+1`、曲尾、低帧长帧、快速拖动后取消。覆盖跨 A/B 的 Hold、Arc 及其 ArcTap，检查无意外音频恢复、旧请求复活、重复重建或错误保存。
- **音频与 6K**。覆盖 `0.50×`、`1.38×`、`2.00×`，扩容再测 `2.01×` 和 `2.50×`。切换流速保持、暂停继续、循环跳转并校验 6K 镜头轨道、音画同步、保调和预排程音效实际时序。
- **修饰器**。至少包括镜像、6K 边轨、分组 `noinput`、原生角色淡出、Flick、Skyline、实体 Arc 与 ArcTap 子节点。对照渲染与判定，覆盖两项同时开启，并检查关掉后下一局恢复。
- **资源与隔离**。用有权使用的多难度自制曲验证独立音频、封面、试听和缺文件提示。核对本地正式成绩、对局日志与提交均未被练习污染，标准模式下相关修改被拒绝。

## 5. 证据与验证状态

本次对两份工作区做了源码和契约核对。ArkModLoader 的 16 项相关宿主 CTest 已实际重跑通过，覆盖 Seek、热换谱、原生时间轴接口、双级 PitchShift、曲库、输入和历史挑战 Lua 回调。既有 `1.1.0-alpha` MuMu 7.3.1c 记录有 38 项通过，包括 No-Fail、判定门控、Arc 回拖、倍速、冻结和原生退出。原项目发布说明的验证范围是编译、宿主模型与打包检查。原 APK 的设备验收、移植原型及逐谱对照留待实现阶段。

| 来源 | 审阅范围 |
| --- | --- |
| 原项目 `PRACTICE-README.txt`、`FULL-OFFLINE-PRACTICE-README.txt`、`FULL-OFFLINE-PRACTICE-FIX4-README.txt`、`ARCPRAC-README.txt` | 练习、打包、角色及原版验证范围 |
| 原项目 `native/practice_bridge.cpp`、`native/practice_preview.h`、`native/practice_audio.cpp`、`java/low/moe/practice/Practice.java` | 帧级状态机、预览和重建、音频倍率、UI 交互 |
| 原项目 `inspection/modifiers/path-i-report.txt`、`inspection/modifiers/path-iii-report.txt` | 原生下隐与转换的语义对照 |
| [练习 Lua 示例](../../examples/ark.practice/main.lua) · [导入 Lua 示例](../../examples/ark.custom_importer/main.lua) · [历史挑战 Lua 回归样例](../../tests/fixtures/mods/legacy_20261016/ark.special_challenge/main.lua) | 复用路径及已有 Lua 组合 |
| [游玩 IDL](../../sdk/idl/gameplay.yaml) · [谱面编译 IDL](../../sdk/idl/chart_pipeline.yaml) · [音频 IDL](../../sdk/idl/lua_services.yaml) | API、权限、线程和参数 |
| [跳转和分段](../../runtime/gameplay_service/gameplay_seek.cpp) · [时钟](../../runtime/gameplay_service/gameplay_timing_service.cpp) · [热换谱](../../runtime/gameplay_service/gameplay_chart.cpp) · [FMOD](../../runtime/audio_service/fmod_audio_service.cpp) | 加载器实现与可确认的边界 |
| [时间轴模块接线](../../runtime/gameplay_service/timing_module.cpp) | A 前判定截止接在谱面编译后，隐藏接在渲染回调 |
| [下隐实现](../../runtime/chart_pipeline/chart_compilation_service.cpp) · [天地键转换实现](../../runtime/chart_pipeline/chart_sky_geometry.cpp) · [现有 API 扩展规划](API_EXTENSION_PLAN.md) | 实现差异与扩展原则 |
| [搭档 IDL](../../sdk/idl/partners.yaml) · [搭档运行时](../../extensions/partners/plugin.cpp) · [动态立绘](../../extensions/live_art/plugin.cpp) | 角色资料注册、实际挂载、离线技能和原生显示覆盖范围 |
