# ADR-010: Four-Tier Resource Budgets, Backpressure & In-Process Memory Boundary

已采纳。适用于 3.2.1-beta 及 4.0.0-alpha-1+ 代码线，公开兼容范围见 [ADR-006](ADR-006-runtime-compatibility.md)。

## 决策

为避免脚本、资源和后台任务互相挤占，在宿主可计量的申请点同时检查实例与全局账本。资源撤销和释放归还相同的预留。桶顺序以 [BudgetBucket](../../core/include/ark/core/resource_budget.hpp) 为准。

| 层 | 计量桶 |
| --- | --- |
| 脚本 VM | LuaVmBytes、WasmVmBytes |
| 宿主代理资源 | UiNodes、UiOverlays、MountsAndSubscriptions |
| 纹理与音频 | TextureBytes、AudioWaveformBytes、AudioWaveformItems、AudioPreloadSfx |
| 队列、文件与回调 | MainQueueTasks、AsyncRequests、WebViewSessions、WebViewVirtualBytes、StorageBytes、StorageFiles、CallbackRefs、PlatformWorkerTasks、StoreWatches |

## 后果与验收

分配失败须返回相应拒绝原因。账本记录用量、峰值与拒绝次数，执行姿态为 Active、Throttled、Paused。限流降低回调频率，暂停限制帧回调和新申请，清理仍应能执行。诊断读取账本，不消耗一次业务申请。

同进程原生插件自行调用 malloc、new、mmap 以及私建线程不受上述计量完备约束。安装信任、能力授权和 [协作撤销](ADR-008-instance-retirement.md) 仍有必要。不能证明安全卸载时需要重启。参见 [预算测试](../../tests/test_a14_unified_ui_budget.cpp) 和 [诊断验证](../../tests/test_a15_closure.cpp)。设备内存压力、音频时限与前后台切换另行实测。
