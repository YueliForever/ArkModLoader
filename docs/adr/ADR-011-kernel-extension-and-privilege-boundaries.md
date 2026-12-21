# ADR-011: Kernel vs First-Party Extension Boundaries, Privilege Authority & Backup Security

已采纳。适用于 3.2.1-beta 及 4.0.0-alpha-1+ 代码线。兼容和退场条件见[维护边界](../MAINTENANCE_BOUNDARIES.md)。

## 决策

五个可选扩展只消费公开 C 表、C++20 SDK、事件和各自的依赖。业务规则留在包中。缺少依赖时单独降级，重新导入前核对表头、最低版本、字段大小和函数指针。不得通过私有游戏布局探测功能。详见 [SDK](../../sdk/cpp/ark_sdk.hpp) 与 [扩展生命周期](../../sdk/cpp/ark_extension_lifetime.hpp)。

| 扩展 | 扩展维护 | 宿主管辖 |
| --- | --- | --- |
| [replay](../../extensions/replay/) | 文件、浏览、回放和幽灵。普通记录可单独运行，需还原修改器时检查 modes | 判定、输入注入、结果锁存和写入权限 |
| [modes](../../extensions/modes/) | 修改器、课程、段位与预设 | 沙盒切换、受控输入、谱面流水线和记分隔离 |
| [world](../../extensions/world/) | 章节、地图、进度与尝试规则 | 基于真实提供者的 world_play 前提、曲库租约、启动和隔离 |
| [updater](../../extensions/updater/) | 更新源、版本判断、更新清单验签和下载编排 | 包信任复验、授权、安装事务、撤销和启动恢复 |
| [diagnostics](../../extensions/diagnostics/) | 用户授权的导出、上传与本机配置 | 有界、脱敏的只读事实和无 UI 恢复入口 |

[内置管理器](../../mods_builtin/ark.mod_manager/) 负责展示和交互。缺失或加载失败时，宿主仍可导出启动诊断、申请安全模式重启和禁用最近安装的包。失败不得自动把普通脚本提升为系统脚本。

## 身份与失效

1. [激活令牌](../../core/include/ark/core/activation.hpp) 携带 User、FirstParty 或 Manager。预留 ID 防止命名冲突，实际授权依据为活跃令牌及权限。[管理投影](../../runtime/lua_projection/manager_lua_bind.cpp) 和特权 Lua 桥校验 Manager。普通脚本调用第一方代码时，执行者只代表自身实现和存储，不能把管理权限借给脚本。
2. [第一方加载器](../../runtime/host/first_party_extension_loader.cpp) 初始化成功后发布实例标识，按注册代次撤销。[world_play](../../runtime/song_select_service/include/song_select_service/world_play_policy.hpp) 要求已验证布局、隔离和提供者齐备。同名用户节点和孤立的 world 标签不满足条件。每次尝试仍需运行期复核。
3. 活跃普通原生令牌不能操作其他桶、登记内部描述符或提交管理写入。无实例上下文的旧宿主 C 路径属于可信进程边界。任意同进程原生代码无法靠线程局部令牌实现进程级隔离。设备仅应安装可信原生包。
4. [备份恢复](../../runtime/mod_discovery/full_backup.cpp) 在导出和导入两侧过滤本机诊断端点、令牌和更新信任设置。设置副本与扩展存储都受约束。恢复保留设备自己的值，未知版本按数据保护策略拒绝覆盖。

## 影响与回归

曾经没有验证身份的调用者若请求重定向全局导出目录、修改联网或签名策略，应改为由管理器确认。能力声明和实验开关不产生管理权。测试覆盖[冒名、停用、撤销、重新装载和跨设备旧备份](../../tests/test_a15_closure.cpp)。无法排空借用的原生实例需重启，独立打包不承诺每个版本均能原地热换。
