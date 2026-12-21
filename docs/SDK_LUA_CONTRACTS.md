# 使用 Lua 5.4 SDK

把 [sdk/lua_meta](../sdk/lua_meta/) 加到 LuaLS 的 `workspace.library`，把 `runtime.version` 设为 `Lua 5.4`。宿主内置 Lua 5.4.7。声明文件只给编辑器读取，不能作为 Mod 脚本执行。公开名称、依赖、权限、线程、参数和记录见 [API 参考](API_REFERENCE.md)。[跨语言对照](SDK_PARITY_REPORT.md) 的映射表示相关操作，调用约定仍以各自的定义为准。

## 先判断谁提供服务

- 宿主按激活计划注册能力。`ark.audio.is_ready()` 只检查当前音频后端。`ark.game.get_eligibility()` 可用于显示不可用原因。两者都不会预留资源。执行写操作时还要检查该实例的权限、离线状态、代次、控制权和当前对象。
- `require("ark_stdlib.practice_kit")` 是组合工具。`apply_practice_state` 在离线或时间轴条件不满足时返回 false。进入组合逻辑后，即使可选方法缺失或子调用返回 false，它仍可能返回 true。有确认要求时直接检查单项写入和后续观测。练习 Mod 自行决定区间、面板和重试。
- `ArkReplayAPI` 和 `ark.replay` 由 [replay 扩展](../extensions/replay/plugin.cpp) 发布。未安装、禁用或初始化失败时不能依赖它们。Lua 先检查命名空间，C 检查导入结果和表头。卸载后 Lua 旧闭包返回 nil 和包含 unloaded 的错误。重装后重新取入口，旧引用不会连接到新实例。
- Manifest 权限、`loader_api` 和实验 API 选择加入仍按 [Lua 稳定性约定](adr/ADR-003-lua-api-stability-policy.md) 处理。`auto_gate` 只表示是否经过通用权限包装。标记为 `privileged` 的管理类入口（如 `ark.manager.*` 写操作、`ark.updater.{configure,configure_android_signing,apply,cleanup}`、`ark.diagnostics.{configure,set_export_dir}`）仅对内置管理器授权（`core::Authority::Manager`，见 [ADR-011](adr/ADR-011-kernel-extension-and-privilege-boundaries.md)），普通或冒名用户 Mod 调用会直接拒绝。统一只读诊断视图 `ark.registry.diagnostics_snapshot(opts?)` 属 `experimental` 接口（[ADR-012](adr/ADR-012-unified-diagnostics-and-persistence-single-writer.md)），非管理器调用方强制输出脱敏与用户 Mod ID 匿名化视图。读状态可以带能力标签。最终写入在领域服务判断，旧接口仍可能返回 false、0、nil、空表或抛出参数错误。不要把所有失败都解包为两个值。

```lua
local replay = ark.replay
if replay and replay.is_ready() then
    -- Use it during this activation. Resolve again after a provider change.
end

local sample = ark.game.get_clock_sample()
if sample and not sample.rejected then
    local chart_ms = sample.chart_ms
    -- Signed chart time includes pre-roll. Audio time has a different origin.
end
```

## 处理结果和回调

时间轴倍率是谱面逻辑值，缺服务回落为 1。传入有限倍率会限制到 0.25–2.50。音源实际倍率和补偿降级要读 `ark.audio.get_rate_status()`。同步音频、保持流速和预览分别有约束。预览目标使用有符号 32 位毫秒，令牌使用非负 Lua 整数。越界返回带 `invalid_argument` 的预览结果。音频通道、选曲难度和伙伴编号超出有符号 32 位范围时不会截断后写入其他对象。

`ark.song_select.get_selection()` 的空状态也有默认难度 2。先看 `active` 和逻辑 ID。`ark.song_select.select_song` 默认播放预览。写选曲模型及界面需要 `song_select` 权限，持有展示替换声明不会授予该权限。`ark.play.launch` 受理时只返回 true，失败返回 false 和错误。真实进入、取消、结果生成和写盘是不同阶段。不要用场景事件、上一次会话或同曲重试的旧局证明这次已经开局。

```lua
local state = ark.game.get_not_saved_state()
local receipt = state.receipt
if receipt then
    local old = ark.game.get_not_saved_state(receipt.run_id).receipt
    if old and old.generated and old.best == "written" then
        -- Only the independent best is confirmed.
    end
end
```

无实参、0 和非整数查询当前局。其他整数按原位模式查找。未知编号、已回收和重启后的旧局没有 `receipt`。查询窗口为活动局和至多 100 个历史局。顶层始终描述当前状态。缺隔离服务时只有 `not_saved=false`，不能据此断言允许上传。返回记录是副本。`first_protection_us` 是进程单调微秒。`memory_only` 只说明内存路径，`planned` 只说明计划或资格，`unknown` 表示证据不足。`official_sync` 记录策略，`submitted` 才对应送达证据。不要用其中一个目的地推断其他目的地。

`ark.events.on_frame` 返回零个值，参数为秒和状态副本。没有领域载荷提供者时只有 `paused` 与 `finished` 保证存在。选择变更监听返回整数，0 表示没有服务。两者均随实例撤销。没有对应 off 的旧接口不要自行合成令牌操作。对话框和波形请求的 ID 只表示已受理，回调在主线程交付，实例退出后引用失效。`ark.dispatch.call` 是同步 JSON 调用，接收方使用自己的身份。沙箱禁止借调用方权限访问资源。

可选扩展的生成桥对整数实参检查目标位宽。小数、非有限数和绝对值大于 9007199254740991 的浮点数会触发参数错误，调用方可用 `pcall` 捕获。请保留 Lua integer 表示的令牌，使用 64 位无符号令牌时原样回传位模式。可选实参省略时沿用各方法的默认值。扩展表内字段的读取失败可回落到字段默认值。

C 使用固定宽度数值和显式字节长度。版本化表须检查导出跨度、版本、`struct_size`、`ARK_API_HAS_FIELD` 和非空函数指针。C++ 使用 [HostClient](../sdk/cpp/ark_sdk.hpp) 与移动式作用域对象，在宿主有效期间释放。借用的扩展表仅在该提供者存活时可用。WASM 只使用 [公开导入](WASM_MODS.md)，按次验证偏移和长度，内存增长后重新取得视图。原生 Lua Bridge 的栈对象只在回调内有效。JSON 的有符号 64 位整数可以精确传到 Lua。跨 JavaScript 或传递超出有符号范围的 ID 用十进制字符串。WebView invoke 的页面编号使用 1 至 9007199254740991 的 JSON 整数，宿主令牌与页面编号分开。

## 维护契约

编辑 [IDL 清单](../sdk/idl/manifest.yaml) 所列领域。`lua.types` 可复用 encoder、数组元素和返回记录，`partial_of` 描述回调降级。`verify_bind` 按栈槽核对标量参数、可选性和返回类型，隐式身份与服务指针不进入公开签名。已核对的默认值从 `bind.args` 提取。`checked_i32` 在窄化前检查范围。返回整数或数组时显式选择 `range_error` 的 zero 或 empty。复杂栈操作仍需消费测试。`dynamic` 要写开放数据的原因。

```powershell
python -B tools/sdk_idl.py --self-test
python -B tools/sdk_idl.py --report-lua-types > before.json
# After editing the IDL
python -B tools/sdk_idl.py --compare-lua-types before.json > changes.json
python -B tools/sdk_idl.py --print-lua-floor > candidate.json
python -B tools/sdk_idl.py
python -B tools/sdk_idl.py --check
python -B tools/sdk_idl.py --report-runtime-coverage
python -B tools/check_luals.py --server lua-language-server --output diagnostics.json
```

报告以全名区分未填写、宽类型、明确动态和具体类型。非法签名在验证阶段报错。三个示例的引用位置来自静态扫描，可识别元组别名、条件引用和 pcall，不能推断运行次数或任意拼接键。签名等级中 `>` 分隔参数和返回位，2 表示具体，1 表示宽 table 或 function，0 表示 any，`-` 表示缺签名，星号表示已说明动态边界。记录字段和回调也进入等级检查。逐项审阅候选差异，只把已验证的提升或合规新增写回 [类型基线](../sdk/lua_meta/type_floor.json)，使用 UTF-8。不得用刷新基线掩盖移除或降级。等级不判断同级类型之间的语义变化，仍要检查参数顺序、可空性、单位、所有权和实际返回。

`check_generated_artifacts.py` 包含只读 IDL 检查。静态诊断另使用 LuaLS 3.13.5，核对 [基础正例](../tests/fixtures/luals/valid.lua)、[A15 扩展域正例](../tests/fixtures/luals/valid_a15.lua) 等正例与 [预期诊断](../tests/fixtures/luals/invalid.lua) 的文件、行和代码。Host 另执行同一正例，验证缺服务回落及静态无法保证的整数范围。不要手改生成的 LuaLS、API 参考、头文件或绑定。

## 查看宿主故障而不改变状态

需要在清单中启用 `experimental_apis`。旧宿主或未授权环境可能缺少函数，也可能返回 `nil, error`。字段缺失、能力信息跨代和列表截断都不能作为写操作的授权凭据。

```lua
local inspect = ark.registry and ark.registry.diagnostics_snapshot
if not inspect then return end
local snapshot, err = inspect({ shareable = true })
if not snapshot or snapshot.schema_version ~= 1 then return end
local restart = snapshot.host and snapshot.host.requires_restart
local bgm_owner = snapshot.owners and snapshot.owners.audio_bgm_control
for _, item in ipairs(snapshot.capabilities and snapshot.capabilities.items or {}) do
    if not item.ready or item.permitted == false or item.eligible == false or item.busy then
        -- Display item.capability, item.reason and the relevant owner.
    end
end
```

读取时按需刷新。分享版中的 `mod#N` 仅在本次快照内一致。`truncated` 为真时仍可查看可用计数，缺项只能解释为未列出。开发工具须先完成配对和范围授权才能使用 `dev.diagnostics_snapshot`。配置上传与更新、全局导出目录以及包变更需要真实管理器授权。普通 Mod 使用日志导出和联网检查时还须满足 IDL 所列的平台或网络权限。
