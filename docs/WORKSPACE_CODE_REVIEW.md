# ArkModLoader 工作区代码审查与修复计划

审查基线为 2026-11-30 的 `main` 工作树，提交 `c54513b`。建议下个修复版本先处理三个用户可见的结果：更新中断后仍能找回原 Mod，读取新版存档不会损失数据，卸载后不会再调用该 Mod 的待执行回调。Windows 主机上的 140 项 CTest 全部通过，但四个独立的小样本验证都观察到了现有用例未拦住的错误。

## 验证范围与结果

| 验证 | 本次结果 |
| --- | --- |
| Windows x64、MSVC、Release，已有构建目录增量构建 | `cmake --build --preset host-win64 --parallel 4` 成功 |
| 主机回归 | `ctest --preset host-win64 --parallel 4 --output-on-failure`，140/140 通过 |
| Python 工具回归 | `python -B -m unittest discover -s tools -p test_tools_suite.py`，24/25 通过。唯一失败项是 `test_validate_schemas_self_test` |
| SDK 静态审计 | `python -B tools/audit_sdk_static.py` 返回 1。与上述 Python 失败同源，见问题 9 |
| 定向主机验证 | 链接本次构建的 Release 库，使用临时目录、合成存档和实际调度器执行。问题 1–4 均观察到下述结果 |
| 补充实测 | 对实际图像服务输入红蓝两张图，解码输出逐像素比较；用实际 Replay 录制器、写入器和读取器做边界往返；调用实际 ModScanner 验证 README 的类型示例。结果见问题 10、11 及文档勘误 |
| 人工审查 | 从 RuntimeHost 启动和模块装配，追踪至安装／热重载、存储、GL 派发、音频与网络完成通知、能力查询、Replay 扩展、Android 窗口桥；另核对 Partners、World、Modes、iOS 能力声明、SDK 投影、CMake 和回归用例 |

这是按调用链抽样的审查。本次运行覆盖 Windows 主机；Android 设备行为、iOS 运行时和 Linux sanitizer 尚未在本次验证。下文把主机观测与源码推导分别标明。P1 表示有用户数据丢失或卸载生命周期错误，建议优先修复。P2 表示有可定位的功能、状态或交付问题，按对应子系统排期。

## 审查发现与修复指导

### 1　P1　安装恢复重跑可能删除已经还原的旧 Mod

**主机已验证。** 恢复已有安装时，代码将备份改名回目标目录。若此时进程再次中断，日志仍为 `swapping`，备份和暂存路径均已消失，目标目录里是刚还原的旧数据。下一次恢复会把它判为“刚装入的全新成员”并递归删除。定向验证从这一可达的磁盘状态启动真实的 `HotReloadManager`，原先存在的用户文件消失。现有测试验证了首次恢复和换包失败，未覆盖恢复过程本身被中断。[恢复分支，第 222–233 行](../runtime/mod_discovery/hot_reload_manager.cpp#L222) · [已有恢复用例](../tests/test_mods.cpp#L1907)

**修复与验收。** 在首个交换动作前持久化每个成员原先是否存在、原位置与新位置。让“移走新版本、还原旧版本、清理日志”各步骤都能安全重做。两个安装入口都忽略了写入 `committed` 的结果，也应统一处理，提交标记失败时保留恢复依据并返回明确结果。旧日志缺少区分依据时保留目标与日志供恢复。用新装、原位升级和跨组移动组成批次，在每次改名和清理前后模拟退出，再连续恢复两次，逐文件比对旧数据。[单目录提交](../runtime/mod_discovery/hot_reload_manager.cpp#L1841) · [归档提交](../runtime/mod_discovery/hot_reload_manager.cpp#L2224)

### 2　P1　读取新版或损坏的 Mod 存档后可以覆盖原件

**主机已验证新版存档路径。** 存储层能识别 `UnsupportedSchema`，上层却在读取前设置 `bucket.loaded = true`，随后静默结束。`load_mod` 返回成功，显式 `save_mod` 会将空桶按版本 1 写回，即便用户没有修改任何字段。测试样本为有一个字段的合法版本 2 存档，实测加载和保存均返回 1，重读得到版本 1，原字段消失。CRC 错误在上层也走相同的提前返回分支。[桶加载，第 77–95 行](../runtime/storage_service/mod_storage_service.cpp#L77) · [显式保存与加载](../runtime/storage_service/mod_storage_service.cpp#L229) · [版本检查](../runtime/data/atomic_document_store.cpp#L301)

**修复与验收。** 让桶保留加载结果。仅对确认不存在的文件创建空桶，成功解析后再替换内存数据；遇到未知版本、损坏或读取错误时向调用方返回失败，阻止普通写入和退出时的自动保存。显式重置单独处理。分别以版本 2、CRC 错误、受支持的旧格式和首次创建为输入，检查返回值、重启后的内容，以及失败路径上原文件的逐字节一致性。

### 3　P1　私有文件写入失败仍向 Lua 返回成功

**主机已验证。** `write_file` 改名失败后回退到覆盖复制，然后复用同一个 `ec` 删除临时文件。删除成功会清掉复制错误。测试让目标名称对应一个现有非空目录，实际返回成功、错误字符串为空，目标没有变成常规文件。相同目标的并发写入还共享固定的 `.ark_tmp` 路径。[提交分支，第 490–500 行](../runtime/storage_service/mod_storage_service.cpp#L490) · [Lua 返回值](../runtime/lua_projection/generated/idl_storage_lua_bind.generated.hpp#L211)

**修复与验收。** 保留现有路径和内容检查，提交部分复用已有的 `data::atomic_write_file`。它使用唯一同目录临时文件并检查最终替换结果。验证“已有文件被完整替换”“目标为目录时返回错误”“两次并发写入后为其中一份完整内容”。失败时断言既有目标内容完好。[已有原子写入实现](../runtime/data/atomic_document_store.cpp#L91)

### 4　P1　同一帧内卸载 Mod 无法取消该批次余下的任务

**主机已验证。** `drain` 先把整批任务移到局部数组，再逐项执行。`cancel_for_owner` 只能访问共享队列。测试让第一项取消所有者、第二项代表该所有者，得到“取消数 0，第二项仍执行”。热重载正是在清理 Mod 时依赖此取消操作。这样旧回调可能在资源清理后运行，实际后果取决于回调是否另有生命周期检查。原有测试在进入 `drain` 前取消任务。[批量取出与执行，第 193–211 行](../runtime/host/main_thread_dispatcher.cpp#L193) · [卸载调用处](../runtime/mod_discovery/hot_reload_manager.cpp#L610) · [已有测试](../tests/test_runtime_contracts.cpp#L328)

**修复与验收。** 让待执行条目保持可取消，直至执行前领取；也可为每次 Mod 加载分配代次并在执行前核验。明确已开始的回调何时结束、何时允许释放其资源。保留当前帧预算和“重入投递留到下一轮”的语义。回归覆盖同帧取消、同 ID 重载、回调再次投递以及取消计数；旧代回调次数应为零，新代任务仍可执行。

### 5　P2　调度队列满时，网络和波形请求丢失完成结果

**源码确认。** 调度器在队列满时返回 0。网络服务先从 `pending_` 移除带回调的请求，再忽略投递结果，因此成功的请求也可能永远没有完成通知。波形服务的工作线程和缓存命中路径都在已投递的回调内移除 `pending_waveforms_` 条目，投递失败时条目和回调继续驻留，直到所有者或服务清理。[投递契约](../runtime/host/main_thread_dispatcher.cpp#L18) · [网络完成路径](../runtime/net_service/net_service.cpp#L1198) · [波形工作线程](../runtime/audio_service/fmod_audio_service.cpp#L1581) · [波形缓存命中](../runtime/audio_service/fmod_audio_service.cpp#L1647)

**修复与验收。** 给已受理请求保留可查询的终态或有界的待交付完成记录，成功入队、显式取消或已记录失败后再释放请求。进度通知可合并，最终结果须有确定去向，Lua 回调仍在 GL 线程执行。以容量 1 的调度器分别覆盖网络完成、波形缓存命中和未命中，再解除拥塞；检查每个请求只有一个终态，且待处理数回到零。

### 6　P2　Mod 开关和授权设置写盘失败仍报告成功

**源码确认。** 启用、禁用、授予和撤销操作修改内存后调用返回类型为 `void` 的保存函数，后者丢弃文档写入结果。当文件系统拒绝写入时，正常找到目标的操作仍可返回成功，重启又从旧文件加载。对撤销操作，这意味着用户界面显示的状态可能只在本次进程内有效。[状态文件写入](../runtime/mod_discovery/hot_reload_manager.cpp#L604) · [开关入口](../runtime/mod_discovery/hot_reload_manager.cpp#L1558) · [撤销入口](../runtime/mod_discovery/hot_reload_manager.cpp#L1621)

**修复与验收。** 向管理器传回持久化错误并显示可重试状态。对于撤销，当前会话立即生效，写盘失败也要明确提示尚未持久化；对于授予，成功提交再激活。通过可控写入失败验证 API 返回值、管理器显示、本次会话及重启后的状态，然后恢复写入并重试。

### 7　P2　Replay 可返回录制成功并更新个人最佳，但回放文件未保存

**源码确认。** `stop_recording(true)` 丢弃 `save_replay` 的布尔结果，随后更新个人最佳（PB）、发出录制事件并返回摘要。`save_replay` 在打开临时文件前先填入内存缓存，使本次进程中回放仍能列出。若回放提交失败而 PB 索引写入成功，重启后索引会指向缺失文件。[完成录制](../extensions/replay/plugin.cpp#L641) · [回放落盘](../extensions/replay/plugin.cpp#L1517) · [PB 更新](../extensions/replay/plugin.cpp#L1588)

**修复与验收。** 区分“采样完成”和“已保存”。要求落盘的调用在文件提交成功后才更新持久 PB、返回已保存结果；失败时允许从内存重试。让回放文件提交成功、索引写入失败也有可恢复路径。沿现有 Lua 和 C-ABI 入口测试两种失败，以全新宿主重载并验证每个持久 PB 都能打开对应回放。

### 8　P2　Android Activity 重建后，新窗口可能失去输入代理

**源码推导，待 Android 验证。** `initialize` 会更新当前 Activity。表示 Window 回调代理已安装的 `sWindowProxyInstalled` 却属于整个进程，仅在首次安装后设为真。进程存活且 Window 被替换时，即使再次请求按键转发，安装函数也会直接返回。可能表现为管理器弹层的输入拦截失效，或 Mod 收不到硬件按键事件。[Activity 引用更新](../platforms/android/java/org/arkmodloader/bridge/ArkPlatformBridge.java#L95) · [安装短路](../platforms/android/java/org/arkmodloader/bridge/ArkPlatformBridge.java#L686) · [标记赋值](../platforms/android/java/org/arkmodloader/bridge/ArkPlatformBridge.java#L733)

**修复与验收。** 以当前 Window 及其实际 Callback 标识安装状态。在 UI 线程处理新旧窗口切换，配置已开启时给新窗口重装，同一窗口重复调用仍只包装一次。用 Activity 重建测试检查按键只转发一次、弹层触摸拦截有效、关闭拦截后事件回到原回调。

### 9　P2　Windows 检出的换行符导致供应链校验误报

**已核对字节。** 本次 SBOM 校验有 9 个文件摘要不匹配，miniz 3 个、Monocypher 6 个。逐一比较后，9 个 HEAD 中的 Git blob 都与 SBOM 摘要一致，工作树差异完全来自 LF 转为 CRLF。Lua 的 60 个文件在本次工作树全部匹配，其中存在本来就以 CRLF 入库的源码。校验器对磁盘原始字节计算 SHA-256，读到的是经过 Git 检出转换的内容。[校验入口，第 204 行](../tools/validate_schemas.py#L204) · [供应链清单](../third_party/SBOM.json)

**修复与验收。** 在 `.gitattributes` 中对 SBOM 管辖的源码目录固定按仓库字节检出，例如对对应目录使用 `-text`，保留现有上游摘要。分别在启用自动换行转换的 Windows 新检出和 Linux 新检出运行两套检查，另用临时样本确认真实内容变化仍会触发摘要失败。

### 10　P2　图像处理后备实现用纯色图冒充缩放结果

**主机已验证。** IDL 把 `ark.platform.process_image` 标为稳定接口，承诺解码、缩放或裁剪、编码。缺少 JNI 图像处理函数时，后备实现只探测源图宽高，分配目标缓冲区，把每个像素填成同一个背景色，然后固定写 PNG 并返回成功。这里的源图像素、裁剪模式和目标格式都没有参与生成。Android Java 路径确实调用 `drawBitmap`，两条路径行为不同。[公开契约](../sdk/idl/platform_bridge.yaml#L622) · [分支选择](../runtime/platform_bridge/platform_bridge_service.cpp#L1322) · [填色与写入](../runtime/platform_bridge/platform_bridge_service.cpp#L627) · [Android 绘制](../platforms/android/java/org/arkmodloader/bridge/ArkPlatformBridge.java#L506)

通过 `PlatformBridgeService::process_image` 分别把纯红、纯蓝两张 32×32 PNG 拉伸为 16×16，背景设为 `#102030`。两次回调均成功，两个输出文件逐字节相同，解码后各自的 256 个像素全为 `#102030FF`。指定 JPEG 后也返回成功，输出以 PNG 签名 `89504e470d0a1a0a` 开头。同次重跑已有图像 CTest 通过，其“valid resize”断言只查回调状态、PNG 签名和尺寸。若后备平台暂不提供真实编解码，先返回明确的不可用结果；支持该能力时加入双色非方形图，断言裁剪区域、代表像素及请求的编码。保留有独立用途的占位封面接口。[现有测试断言](../tests/test_api_extensions.cpp#L516)

### 11　P2　Replay 写入器能生成同版本读取器拒绝的回放

**主机已验证。** 录制入口接受非空曲目 ID，写入字符串允许最多 65535 字节，而读取器给曲目 ID 和修饰器 ID 分别设了 256、128 字节的上限。当前进程可以从内存缓存取回录制结果，重新打开二进制文件时才暴露不一致。这与问题 7 的写盘失败是两条独立路径，即使文件字节完整也能触发。[录制入口](../extensions/replay/plugin.cpp#L577) · [写入字段](../extensions/replay/plugin.cpp#L183) · [读取字段](../extensions/replay/plugin.cpp#L286) · [内存优先读取](../extensions/replay/plugin.cpp#L699)

| 曲目 ID／修饰器 ID 字节数 | 实际录制器 | 将实际编码结果交给实际解码器 |
| --- | --- | --- |
| 256／128 | 接受 | 成功 |
| 257／128 | 接受 | 拒绝，`corrupt replay metadata` |
| 256／129 | 接受 | 拒绝，`truncated modifier id in replay` |

统一录制、写入、读取三处限制；若采用较小上限，应在开始录制时返回字段名与上限，并为旧写入器已生成的文件提供兼容读取方案。回归需跨新实例或直接读取文件编码，单测不能从内存缓存取答案。

### 12　P2　搭档技能接受世界步数倍率，内置世界结算没有使用它

**源码确认。** Lua 绑定接收 `world_step_multiplier`，Partners 将其写入技能对象。仓库内 `active_world_step_multiplier()` 只有声明和定义；World 的结算从基础步数开始，再运行公式观察器、替换器和修饰器，Partners 的初始化也没有为这个字段注册公式处理器。因此单独设置该字段不会改变内置世界进度。血条类型等同一技能对象上的其他字段另有消费者。[Lua 字段](../extensions/partners/generated/idl_partners_lua_bridge.generated.hpp#L599) · [技能存储](../extensions/partners/plugin.cpp#L223) · [倍率读取函数](../extensions/partners/plugin.cpp#L686) · [世界结算](../extensions/world/plugin.cpp#L590)

先决定该字段是承诺支持的技能效果，还是保留字段。前者应通过公开扩展接口接入现有世界公式，以相同谱面、相同基础值验证 1 倍和 2 倍的实际结算，并覆盖未激活技能和卸载后的恢复；后者应明确能力状态并保留已发布 C 结构的布局。

## 无效实现与可删除代码

| 位置 | 实际执行效果 | 处置与验收 |
| --- | --- | --- |
| RuntimeHost 的 Boot-2 诊断 | 拷贝能力图、Profile ID、Build ID，统计活动模块后丢弃三个值。可观察结果只有 trace、完成标记和同步路径的耗时。异步路径甚至丢弃计时返回值。现有测试只验证完成和 trace 存在。 | 先决定谁会消费诊断结果。无人消费时移除图拷贝、计数及为此启动的后台任务；若保留诊断，为同步与异步模式提供同一份可检查的结果，并保留仍有消费者的 trace 契约。[实现](../runtime/host/runtime_host.cpp#L281) · [异步测试](../tests/test_runtime_contracts.cpp#L2903) |
| Partners 的背景角色回调 | 安装后设置 `background_char_hooked`，回调转发原调用，再调用函数体为空的 `handle_background_char_set_post`。清单还把这条路径的绑定列为扩展启动前置条件。在强制检查绑定的配置下，缺少它就可能连带挡住有实际实现的技能。 | 如果没有独立的背景角色功能需要该回调，移除这条订阅及其专属前置条件，保留公开状态字段兼容性。用缺少背景角色绑定、其余技能绑定齐全的配置验证技能仍可用。[回调](../extensions/partners/plugin.cpp#L73) · [空实现](../extensions/partners/plugin.cpp#L693) · [清单](../extensions/partners/mod.json#L14) · [前置检查](../runtime/host/base/include/host/native_extension_lifecycle.hpp#L85) |
| Modes 的结算场景分支 | 比较三个结果场景名后只调用空的 `on_results_enter`。同一订阅还有实际使用的课程选曲逻辑，玩法结算也有单独的 `on_gameplay_exit` 处理。 | 可删除三个比较、空方法及声明，保留选曲处理和玩法退出结算，重跑 Modes 课程回归。[场景分支](../extensions/modes/plugin.cpp#L398) · [空方法](../extensions/modes/plugin.cpp#L1784) · [实际结算](../extensions/modes/plugin.cpp#L1673) |
| 两个私有辅助函数 | 全仓按标识符核对，`HistoryService::escape_field` 和 `SongSelectService::read_song_id_from_ptr` 各自只有私有声明和定义。历史数据现在写版本化文档，但旧文件读取仍调用 `unescape_field`。 | 可单独移除这两个私有函数，保留旧格式解码器，运行历史存档迁移与选曲回归。[历史写入旧辅助函数](../runtime/history_service/history_service.cpp#L48) · [仍在用的旧格式读取](../runtime/history_service/history_service.cpp#L393) · [选曲辅助函数](../runtime/song_select_service/song_select_service.cpp#L664) |

## 文档、注释与实现勘误

下列说法可以逐项用仓库证据更正。仅凭这些差异无法判断文字或代码的作者，也无法判断是否由 AI 生成。

| 原说法 | 核对结果与建议替换文字 |
| --- | --- |
| README 将 `EDIT` 列为可写入 `mod.json.type` 的值 | 实测调用 `ModScanner::parse_manifest_json` 传入 `{"id":"review.demo","type":"EDIT"}` 被拒绝，错误列出 HACK/FUN/FIX/HELP/VIS。应写“清单可声明五种类型，EDIT 是高风险修改的派生显示分类”。[README](../README.md#L195) · [清单解析](../runtime/mod_discovery/mod_scanner.cpp#L103) · [显示分类](../core/src/manifest.cpp#L351) |
| README 将 `host-win64-kernel` 描述为“不编译第一方扩展” | 此 preset 开启测试。CMake 在主机测试开启时仍建立六个扩展目标并让测试依赖它们；配置测试还专门加载独立 replay 库。应写“关闭内核默认装配的两组扩展；主机测试仍构建独立扩展库”。[README](../README.md#L269) · [构建条件](../CMakeLists.txt#L331) · [测试依赖](../CMakeLists.txt#L415) · [测试用途](../tests/test_runtime_configuration.cpp#L143) |
| README 写“稳定运行若干帧后清除启动崩溃计数” | 自动标记的判断是非安全模式下首次收到主菜单或选曲场景进入事件，没有稳定帧计数。扩展与用户 Mod 的加载也位于显式 Boot-2 诊断调用之前。应按场景事件和真实启动调用顺序描述，并区分模块安装阶段与宿主诊断。[README](../README.md#L184) · [加载顺序](../runtime/host/runtime_host.cpp#L243) · [实际稳定条件](../runtime/host/runtime_host.cpp#L484) |
| 调度器头文件承诺同步请求最多等到 `timeout` | 只有任务仍处于 Pending 时会超时返回。若任务已开始，代码会无时限等到回调结束。部分批量调用按引用捕获调用栈上的输入输出，贸然让调用方提前返回还会破坏生命周期。应文档化“排队超时，执行后同步等到结束”；如需端到端时限，先改任务结果所有权。[头文件契约](../runtime/host/base/include/host/main_thread_dispatcher.hpp#L64) · [实际等待](../runtime/host/main_thread_dispatcher.cpp#L141) · [引用捕获](../runtime/chart_service/live_catalog_service.cpp#L1941) |
| iOS 后端注释称优先使用 ShadowVTable 和 fishhook，并报告支持两种策略 | 共用 core 确有 ShadowVTable 类，但 iOS 后端的槽位安装直接返回空句柄，撤销恒为 false，这个后端也没有 fishhook 调用路径。README 总体的“iOS 待支持”是准确的。应使后端能力查询和注释与已接通的操作一致，仅编译通过不能作为功能验收。[iOS 后端](../platforms/ios/ios_hal.mm#L202) · [共用类](../core/src/hook_chain.cpp#L39) |
| 静态审计输出“Test coverage, blind-spot closure”，“QEMU ARM64 & iOS CI verified” | 此处从测试源码正则收集注册名，显示的分子和分母是同一个变量，还通过搜索工作流文本核对作业名称。本地运行该检查可以证明注册与配置存在，不能证明覆盖率、远端作业成功或设备功能正确。应分别报告“源文件已注册”和“CI 作业已配置”，执行结果来自对应作业。[配置检查](../tools/audit_sdk_static.py#L1468) · [计数和输出](../tools/audit_sdk_static.py#L1486) |

## 架构判断

模块声明生成依赖拓扑、IDL 生成 Lua／C-ABI 投影、第一方扩展经公开 SDK 编译，这些边界值得保留。现有门禁已能查出清单漂移，现有测试也验证了不少正常路径。更紧迫的问题在**跨模块状态由谁负责，以及失败时调用者能得到什么结果**。

- **安装事务需要一个所有者。** 单目录导入和归档导入各自实现暂存、交换、回滚、提交和清理，启动恢复又有第三套状态推断。修复问题 1 时提取内部安装事务，由两个入口提供成员清单，让恢复与安装共用阶段定义。Mod 依赖解析和 UI 策略继续由现有层负责。[单目录交换](../runtime/mod_discovery/hot_reload_manager.cpp#L1761) · [批量交换](../runtime/mod_discovery/hot_reload_manager.cpp#L2068)
- **调度器需要表达到期、取消与完成交付。** 网络、音频、目录修改共用 GL 调度器，但调用者各自解释满队列和未绑定线程。`post_and_wait` 甚至允许在首次绑定前直接在调用线程内执行，而实时曲库把它用作 GL 写入入口。生产模式应有明确的“GL 尚未就绪”结果或延迟策略，测试的同步执行模式单独注入。将此验证与问题 4、5 放在同一轮。[同步派发](../runtime/host/main_thread_dispatcher.cpp#L51) · [实时曲库入口](../runtime/chart_service/live_catalog_service.cpp#L1147)
- **宿主能力应从一个快照派生。** `world_play` 的条件在 Registry 和扩展加载器中分别计算。后者仅向摘要副本追加活动能力，运行时上下文仍引用模块注册表的原图，详细状态表也没有随这次追加而更新。Registry 同步只清除新图显式标记为降级的项，曾激活、后来直接消失的额外能力可能残留。把平台固有能力、模块能力和派生能力集中合成，再一次发布给摘要、HostProfile 和查询接口。用“可用 → 前置条件消失 → 恢复”验证三个视图一致。[摘要与上下文](../runtime/host/first_party_extension_loader.cpp#L284) · [重复判断](../runtime/registry_service/registry_module.cpp#L100) · [注册表同步](../runtime/registry_service/registry_service.cpp#L178)

## 后续开发计划

按可独立合并、验证的顺序安排。角色表示建议承担该项工作的模块维护者，实际人力和发版时间由项目组确定。

| 顺序 | 工作包与责任范围 | 合并前验收 |
| --- | --- | --- |
| 1　恢复可信基线，可并行 | 工具链维护者处理问题 9；运行时维护者把问题 1–4 的最小情形加入已有 CTest 套件，先确认用例能拦住当前实现 | Windows 与 Linux 的 SBOM 校验针对相同仓库字节；新增行为断言在修复前可独立触发 |
| 2　先保护磁盘数据 | Mod 管理和存储维护者分开修复 1、2、3、6。安装事务测试先于抽取共用逻辑；保留已有 v1 文档与旧安装日志的处理路径 | 多次恢复内容一致，未知版本原件逐字节保留，写入失败向 UI 传播，撤销状态有明确持久化结果 |
| 3　收紧异步生命周期 | 运行时维护者先修 4，再与音频、网络维护者修 5；一并核对首帧前曲库请求和同 ID 重载 | 旧回调零执行，队列拥塞后所有已受理请求有终态，正常帧预算与 FIFO 回归通过 |
| 4　修正平台与 SDK 可见结果 | Replay 维护者修 7，Android 维护者修 8；宿主维护者统一能力快照。这三项可独立交付 | 重启后的 PB 有效，Activity 重建后的输入正常，能力列表和详细查询在状态切换后相符 |
| 5　候选版验收 | 运行完整主机 CTest、Python 工具测试、静态审计和仓库现有 Linux ASan/UBSan 作业；Android 设备执行导入恢复、实际窗口重建及回放重启场景；共享核心改动跑 iOS 编译检查 | 按平台记录实际运行、跳过和失败项；问题 1–4 的定向断言纳入持续回归，每个修复能定位到对应测试 |

建议以问题 1–4 的回归用例和恢复结果作为下个修复版的首要验收依据。这样即使暂缓较大的模块调整，也能先交付用户可验证的数据保护和卸载行为。

补查项可直接并入这份计划。第一批先更正文档与审计措辞，为问题 10、11 提交会在当前实现上失败的像素及编码往返断言；第二批修复两条功能路径，和 Replay 持久化一同做新实例读取验证。世界倍率和背景角色前置条件应由 Partners 与 World 维护者共同验收。空场景分支、私有死代码可做独立清理提交，避免与存档兼容修复混在同一改动中。
