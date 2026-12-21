# ADR-012: Unified Read-Only Diagnostics, Persistent-State Single-Writer & Evolution Boundaries

已采纳。适用于 3.2.1-beta 及 4.0.0-alpha-1+ 代码线。兼容和退场条件见[维护边界](../MAINTENANCE_BOUNDARIES.md)。

## 动机与决策

管理器、故障报告和开发工具需要回答相同的问题。谁持有资源，哪项条件阻塞了操作，何时需要重启。由 [HostDiagnosticsService](../../runtime/host/host_diagnostics_service.cpp) 从各领域取值并投影，禁止在消费端增加写入、状态推进或另存一份权威缓存。读取发生在请求或导出时，不在帧循环中序列化。跨域快照只用于解释，提交命令时由对应领域复核当前前提。

| 接口 | 使用要求 |
| --- | --- |
| [ArkRuntimeServicesAPI](../../sdk/c_api/ark_runtime_services_api.h) v1.10 | 64 位下在旧 496 B 前缀之后追加 can_manage_device 与 diagnostics_get_snapshot_json，大小 512 B。调用前检查字段及指针。ArkHostAPI v2.0 保持 18 槽、152 B。 |
| [HostClient](../../sdk/cpp/ark_sdk.hpp) | diagnostics_snapshot_json(true) 获取可分享的 JSON，表缺失或截短时返回空 optional。 |
| Lua | ark.registry.diagnostics_snapshot({shareable = true}) 遵守 [实验接口策略](ADR-003-lua-api-stability-policy.md)。普通调用者无法请求本机身份版。 |
| IPC | dev.diagnostics_snapshot 需要握手、开发模式和已批准的 Mod 范围。始终返回分享版。 |
| 导出 | [性能面板](../../mods_builtin/ark.mod_manager/ui/perf_monitor.lua)、诊断扩展和启动恢复使用同一查询。host_diagnostics.json 作为导出内容，禁止用于恢复状态。 |

## 版本 1 数据与限额

- host 和 instances 汇总安装、期望、运行、驻留、生命周期、阻塞与重启。异步请求、主线程队列、场景与转场、对局、选曲、曲库和资源修订按各自代次解释。
- capabilities 报告支持、就绪和缺失条件。操作级可用性快照与能力图同代时加入 permitted、eligible、busy。字段缺失表示未知或不适用，禁止视为放行。owners 汇总对局、音频、模态和替换持有者。resource_budget 提供[四层预算](ADR-010-tiered-resource-budgets-and-in-process-boundary.md)和原生边界。
- 实例和能力各至多 128 条，近期请求、替换、受限实例、重启原因各至多 32 条，发布回执至多 8 条。序列化上限 65,536 字节，C 字符串另留一个终止字节。超限按列表裁剪，truncated 为真时不得据此推断未列出的对象不存在。极端情况下只保留模式、版本和截断标志等信封字段。
- 使用结构化字段、长度限制和错误分类，不复制凭据、路径、私钥、更新信任配置及任意异常文本。分享版使用单次快照内一致的 mod#N 匿名标识，不能跨快照关联。本机版可用于定位 Mod ID。第三方自行提供的文字日志仍须在分享前复核。

## 后果与验收

各持久状态的写入者及兼容责任列在[维护台账](../MAINTENANCE_BOUNDARIES.md)。只读诊断查询不能授权，不能写回设置或修改预算。通过 [C11](../../tests/support/sdk_c_consumer.c)、[C++20](../../tests/support/sdk_cpp_consumer.cpp)、[集成测试](../../tests/test_a15_closure.cpp) 及 LuaLS 正反例共同守护。
