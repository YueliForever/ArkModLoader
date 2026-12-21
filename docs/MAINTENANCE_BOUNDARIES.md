# 长期维护边界与兼容入口

本表记录谁可以改变业务事实、旧调用应进入哪个用例，以及何时可清理适配代码。字段、版本与稳定性以 [IDL](../sdk/idl/)、[API 参考](API_REFERENCE.md) 和 [Lua 契约](SDK_LUA_CONTRACTS.md) 为准。当前规模由[仓库指标](REPO_METRICS.md)生成。构建期依赖由模块清单和生成器检查，运行时授权以激活令牌和服务端复核为准。

## 新业务准入

1. **是否必须接触原生对象、可信判定、权限、跨实例所有权或事务？** 由已有宿主服务接收最小命令，服务拥有写入和撤销。新增原生绑定须有逐版本原件证据、缺失降级和设备检查项。新增领域表遵守 [ADR-005](adr/ADR-005-c-abi-v2-convergence-and-cpp-sdk.md)，不扩张启动表。
2. **是否能通过公开 API 无状态组合，且至少有多方可复用的调用方式？** 放入脚本标准库或 SDK 便利封装。转交请求和回执，避免影子状态、轮询写回或长期持有原生对象。
3. **是否属于独立规则、内容、页面、文件格式或更新源？** 由扩展或 Mod 自行交付，限定能力、可选依赖、持久格式及升级回滚路径。先用缺包、旧版本、并存和撤销来检验边界。只有原有端口缺少必要机制时再回到第一步。
4. 合入前列出写入者、实例撤销动作、失败及重启原因、授权正反例和消费者。新增接口同步 IDL、实际绑定、生成物、类型及自动化回归。清单登记同时核对源码、已编译二进制和 CTest。

## 持久状态单一写入者

写入者指决定**业务内容何时提交**的责任主体。通用文档存储、临时文件和事务恢复只执行该决定。恢复在独占生命周期窗口中替换已校验文件，不能与正常写入并发。缓存均须可丢弃重建。

| 持久事实 | 提交责任和数据边界 | 回归入口 |
| --- | --- | --- |
| 官方存档与成绩 | 游戏自身提交。宿主只提供资格和不记分隔离，扩展不可自行解锁 | [对局](../tests/test_gameplay.cpp) |
| Ark 本地历史与最佳记录 | [HistoryService](../runtime/history_service/history_service.cpp) 按档案和对局提交。回放 PB 只选回放文件，不写历史 | [历史提交失败](../tests/test_catalog.cpp) |
| 同步隔离状态 | [OnlineSyncIsolator](../runtime/sandbox_service/online_sync_isolator.cpp) 管理隔离状态。面板和模式只报告风险和请求动作 | [隔离](../tests/test_mod_isolation.cpp) |
| 曲库清单、谱面、资源和发布修订 | [LiveCatalogService](../runtime/chart_service/live_catalog_transactions.cpp) 暂存、提交和恢复。编辑器只提交变更。旧谱面 [VFS 合并文件](../runtime/chart_service/custom_chart_service.cpp) 是有界派生结果 | [一致性](../tests/test_a12_catalog_consistency.cpp)、[VFS](../tests/test_catalog.cpp) |
| 平台资产版本指针 | [平台资产存储](../runtime/platform_bridge/platform_asset_store.cpp) 提交 current.rev，读者按版本借用 | [资源与网络](../tests/test_http_store.cpp) |
| 包文件、事务日志、最近安装记录 | [安装事务引擎](../runtime/mod_discovery/install_transaction_engine.cpp) 经包管理入口提交，先验证再替换。下载端不自行覆盖在用包 | [包信任](../tests/test_package_trust.cpp)、[混合依赖](../tests/test_hybrid_dependencies.cpp) |
| 包启用意图、授权和本机选择 | [HotReloadManager](../runtime/mod_discovery/hot_reload_manager.cpp) 维护包状态，显示期望、实际和待重启的差异。安装事务与恢复沿用同一持久格式 | [不可写与并发窗口](../tests/test_mods.cpp) |
| 启动哨兵、隔离名单与安全模式 | [CrashGuard](../runtime/safety_service/crash_guard.cpp) 在启动和确认稳定时推进，宿主恢复动作不依赖管理器 UI | [启动](../tests/test_boot_observability.cpp) |
| 设置和 Mod 存档 | [SettingsRegistry](../runtime/storage_service/settings_registry.cpp) 管理 UI 偏好，[ModStorageService](../runtime/storage_service/mod_storage_service.cpp) 管理桶与受控文件。读取旧格式，按支持的版本写回 | [设置](../tests/test_ui.cpp)、[恢复](../tests/test_backup_restore.cpp) |
| 回放、修改器、课程、世界进度 | [replay](../extensions/replay/) 独占回放文件，[modes](../extensions/modes/) 决定开关及课程记录，[world](../extensions/world/) 决定地图进度。各用自身存储，UI 只投影 | [玩法回放](../tests/test_modes_replay.cpp)、[扩展生命周期](../tests/test_a15_closure.cpp) |
| 诊断端点、令牌、更新源与本机信任 | [diagnostics](../extensions/diagnostics/) 与 [updater](../extensions/updater/) 各自持有私有桶。设置文件不复制这些项，归档与恢复都过滤 | [跨设备旧文件](../tests/test_a15_closure.cpp) |
| 整机迁移与恢复计划 | [整机备份](../runtime/mod_discovery/full_backup.cpp) 独占准备、验证与切换。未知格式拒绝覆盖，保留本机身份、授权和恢复点 | [恢复事务](../tests/test_backup_restore.cpp) |
| 诊断日志和报告 | 启动记录归 CrashGuard，诊断扩展写入自身报告，宿主写启动恢复导出包。两者通过同一[只读投影](adr/ADR-012-unified-diagnostics-and-persistence-single-writer.md)取得事实，不写回事务或设置 | [导出](../tests/test_ops_extensions.cpp)、[多入口诊断](../tests/test_a15_closure.cpp) |

## 兼容与退役台账

S0 的文件兼容需先有可恢复迁移、旧格式读测和中断演练。S1 在原有 Lua 1.x、C-ABI 2.x 或已发布的导入范围内继续提供。S2 的 experimental 保持选择加入，替代入口稳定且已有迁移说明后才能清理回退。Lua deprecated 最早在 loader_api 2.0.0 移除。S3 内部实现没有独立兼容期，删除前核对内部调用、外部契约和数据影响。详见 [ADR-003](adr/ADR-003-lua-api-stability-policy.md) 与 [ADR-006](adr/ADR-006-runtime-compatibility.md)。

| 阶段与旧入口 | 唯一目标及差异 | 保留或退出条件与回归 |
| --- | --- | --- |
| A01 旧选曲和操作日志 | 由选曲请求返回状态，日志只取编号、代次与原因 | S1 保留调用形态，S3 不另存原始请求。[运行事件](../tests/test_runtime_events.cpp) |
| A02 固定服务查找与旧注册 | 模块清单生成启动依赖，旧自注册只做协议适配 | S3 删除无消费者的 flags 路径。模块测试覆盖撤销和排序。[模块](../tests/test_module_registration.cpp) |
| A03 能力标签、旧布尔查询 | 从同一能力图派生只读状态，提交时检查实际权限 | S1 保留布尔查询，S3 删除独立就绪缓存。[能力发布](../tests/test_capability_publication.cpp) |
| A04 字符串归属与回调 | 包名只定位，回调归属实际激活令牌，重载换代 | S1 保留入参，禁止按名称授权。[所有权](../tests/test_scoped_resources.cpp) |
| A05 旧回调和任务队列 | 翻译成请求、取消与唯一终态，旧回调按存活条件投递 | S1 维持返回语义，迁移后方可废弃。[异步](../tests/test_async_requests.cpp) |
| A06 禁用、重载、隔离和关闭 | 同一停止与排空次序，旧清理调用进入实例撤销。宿主退出时按实际借用决定驻留 | S1 维持兼容入口。S3 已移除重复退出路径。[撤销](../tests/test_instance_lifecycle.cpp) |
| T01 测试选择器 | 分组测试与单例测试共用同一注册清单 | S3 空选择器必须失败。[清单门禁](../tools/check_test_inventory.py) |
| A07 包管理和启用意图、旧包与备份 | 统一安装事务与重载计划，区分期望配置与生效实例。旧包和旧备份先读后迁移 | S0 先保留可恢复副本，S1 入口保留，S3 不重建后端独立启用状态。[包管理](../tests/test_mods.cpp)、[备份](../tests/test_backup_restore.cpp) |
| A08 旧场景事件和挂载 | 由场景代次与转场状态驱动，回调只收可用字段 | S1 保持事件，S3 过期挂载撤销。[事件](../tests/test_runtime_events.cpp) |
| A09 旧对局命令、结果和输入 | 进入当前 run_id 的判定及锁存，旧布尔结果不能解除隔离 | S1 保留命令形态和受控失败。[玩法](../tests/test_gameplay.cpp) |
| A10 Lua 1.x、C 表及可选字段 | IDL 统一声明，按最低版本与结构大小探测，C++ 包装保留缺席结果 | S1 冻结启动表。S2 受选择加入和弃用期保护。[SDK](../tests/test_sdk_contracts.cpp) |
| A11 [practice_kit](../runtime/lua_stdlib/practice_kit.lua) 与练习工具 | 优先使用 ark.game.apply_playback 协同控制，旧宿主先检查所需 setter，逐个调用原服务 | S1/S2 保留无实验开关路径，稳定替代覆盖最低宿主后复核。[音频](../tests/test_audio.cpp) |
| A12 Studio 的 audio_preview、query 和旧谱面挂载 | 有修订时走曲库引用，否则保留旧路径及 mutation_counter 失效提示，提示不作为发布版本 | S0/S1/S2 覆盖 3.2.0 使用者，最低宿主具备稳定修订接口后复核。[曲库](../tests/test_live_charts.cpp) |
| A13 [Studio launch](../examples/ark.chart_studio/bridge/launch.lua)、历史 launch 和 retry | 优先 request_launch，接口缺席才转原 launch。界面只保留请求 ID，开局归宿主 | S1/S2 新接口稳定并覆盖旧环境后复核。S3 取消重复发布的启动源端口，使用 GameplayLaunchBinding。[启动](../tests/test_runtime_events.cpp) |
| A14 旧单点投影、视口和平台回调 | 按当前几何快照换算，使用同一平台会话与任务撤销 | S1 原签名继续提供，S2 新字段须探测。[几何与预算](../tests/test_a14_unified_ui_budget.cpp) |
| A15 管理、诊断、更新与可选扩展 | 旧只读查询按原契约返回。新增快照经 RuntimeServices 尾部和实验 Lua。特权变更需要真实管理身份 | S1 维持旧表前缀，S2 缺少快照时降级。S3 删除裸扩展全局借用、空构建列表和私密设置双写。[收官回归](../tests/test_a15_closure.cpp) |

可选扩展的载入、降级和替换限制见 [ADR-011](adr/ADR-011-kernel-extension-and-privilege-boundaries.md)。通用 SDK 清单由 [SDK 一致性报告](SDK_PARITY_REPORT.md) 与 [ABI 检查](../tools/check_c_abi.py) 约束。表中回归指向代表性消费者，生成检查验证接口形状，设备行为另行实测。
