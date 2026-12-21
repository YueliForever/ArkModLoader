# ADR-009: Unified Domain Ownership, Revision Authority & Cross-Scene Coordination

已采纳。适用于 3.2.1-beta 及 4.0.0-alpha-1+ 代码线，公开兼容范围见 [ADR-006](ADR-006-runtime-compatibility.md)。

## 背景与决策

选曲、转场和对局会跨帧完成。回调完成时，原来的实例、场景或谱面可能已经更换。每个事实由领域服务推进，Lua、C 表、IPC 和管理面板共享其快照。下表中的数字分属不同的时钟，不能互相代替。

| 事实 | 权威来源 | 过期处理 |
| --- | --- | --- |
| 实例和异步工作 | [激活令牌](../../core/include/ark/core/activation.hpp)、[异步账本](../../runtime/host/async_request.cpp) | 同名重载分配新身份。撤销停止接纳，终态只结算一次。 |
| 场景、过渡与挂载 | [场景生命周期](../../runtime/ui_service/scene_lifecycle/) | 按场景和转场代次判定旧挂载、焦点与可交互期。 |
| 曲库内容与资源 | [曲库发布](../../runtime/chart_service/live_catalog_service.cpp) | 提交时核对修订，区分 catalog_revision 和 asset_revision。对局持有不可变租约，发布后等待旧读者退出。 |
| 选曲、启动与对局 | [选曲服务](../../runtime/song_select_service/)、[对局上下文](../../runtime/gameplay_service/gameplay_context.cpp) | 启动时复核目标与修订，对局按 run_id 识别。可信判定和结果隔离一直由宿主执行。 |
| 音频、时间线和坐标 | [音频](../../runtime/audio_service/)、[时间控制](../../runtime/gameplay_service/timing_module.cpp)、[界面](../../runtime/ui_service/) | 独占操作核验当前所有者和会话，坐标换算使用同一份视口事实。 |

## 后果与验收

长任务复制值或固定不可变快照。持锁阶段只更新账本或取出待办，跨模块调用和用户回调在解锁后执行并复核实例。能力图汇报支持和就绪状态，操作提交处还须核验权限、当前资格和占用。诊断读数可能跨越一次发布，不能用来授权写入。

验收覆盖 [实例撤销](ADR-008-instance-retirement.md)、[异步终态](ADR-007-async-requests.md)、[曲库](../../tests/test_live_charts.cpp) 和 [界面预算](../../tests/test_a14_unified_ui_budget.cpp)。游戏实际回调时序仍需设备验证。
