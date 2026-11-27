# VS Code + LuaLS + Lua DAP / REPL 开发与调试指南 (M8.10 / M9.10)

ArkModLoader 在 **`M8.10`** 将本地回环 IPC 服务（`127.0.0.1`）升级为版本协商的 **JSON-RPC 2.0 Protocol v1 (`ark-ipc/1.0`)**，并在 **`M9.10`** 加固了**每会话 256-bit 随机配对令牌鉴权**与**显式开发模式 + 配对 Mod 作用域隔离**，防止同设备任意进程经回环地址未授权访问 REPL/DAP 或跨 Mod 沙盒越权求值。

---

## 1. LuaLS 智能补全与类型检查

所有 `ark.*` API 的类型存根均由单一契约 IDL（`sdk/idl/*.yaml`）自动生成至 [`sdk/lua_meta/ark.meta.lua`](../sdk/lua_meta/ark.meta.lua)（含 `---@deprecated` 标记）。

在 VS Code 安装 **Lua (sumneko.lua)** 扩展并在 `.vscode/settings.json` 中添加：

```json
{
  "Lua.runtime.version": "Lua 5.4",
  "Lua.workspace.library": [
    "${workspaceFolder}/sdk/lua_meta"
  ],
  "Lua.diagnostics.globals": ["ark"]
}
```

---

## 2. 会话配对令牌获取与端口转发 (M9.10)

每次调用 `ark.ipc.start_server()` 时，加载器都会生成一份新的 **256-bit（64 位十六进制）随机配对令牌**：
- 以 `0600` 仅属主可读权限原子写入应用私有目录 `<base_files_dir>/ipc_pairing_token.txt`（并在 `stop_server()` / 进程退出时立即删除）；
- 在内置 **`ark.mod_manager`** UI 状态栏展示令牌摘要（点击受保护的内置核心行可查看完整令牌）；
- `ark.ipc.rotate_token()` 可随时轮换新令牌并立即吊销所有已配对会话。

1. 启用具备 `local_ipc` 权限（且 Manifest v2 中声明 `"experimental_apis": true`）的开发桥接 Mod（并显式开启开发模式 `ark.ipc.set_developer_mode(true)`）。
2. 通过 USB 转发回环端口并读取配对令牌（`IpcBridgeService` 严格仅监听 `127.0.0.1`，永不暴露至局域网）：

```bash
adb forward tcp:24680 tcp:24680
# 方式 A：通过 adb 从应用私有目录拉取令牌（debuggable 包）或直接从 Mod Manager UI 读取
adb shell run-as moe.low.arc cat files/ipc_pairing_token.txt > ipc_pairing_token.txt
```

3. 使用零依赖 CLI 工具 [`tools/ipc_client/ark_dev_cli.py`](../tools/ipc_client/ark_dev_cli.py)（支持 `--token`、`--token-file`、`ARK_IPC_TOKEN`、`ARK_IPC_TOKEN_FILE` 与 `--mod-scope`）：

```bash
# 协议版本协商 + 配对令牌鉴权握手（未携有效令牌将返回 -32004 Unauthorized）
python tools/ipc_client/ark_dev_cli.py --token-file ipc_pairing_token.txt handshake

# 查询实时每 Mod 耗时/帧率/内存增量与 Lua VM 占用
python tools/ipc_client/ark_dev_cli.py --token-file ipc_pairing_token.txt metrics

# 在已配对授权作用域内执行单次表达式或启动交互式 REPL（需开启开发模式，否则返回 -32005 Forbidden）
python tools/ipc_client/ark_dev_cli.py --token-file ipc_pairing_token.txt eval "ark.get_sandbox_mode()" --mod ark.repl
python tools/ipc_client/ark_dev_cli.py --token-file ipc_pairing_token.txt repl --mod demo.my_mod

# 设置断点并查看命中快照的调用栈与局部变量（严格受配对 mod_scope 限制）
python tools/ipc_client/ark_dev_cli.py --token-file ipc_pairing_token.txt bp-set demo.my_mod 14 28
python tools/ipc_client/ark_dev_cli.py --token-file ipc_pairing_token.txt stack
python tools/ipc_client/ark_dev_cli.py --token-file ipc_pairing_token.txt vars
```

---

## 3. VS Code DAP 调试桥接 (`ark_dap_adapter.py`)

[`tools/ipc_client/ark_dap_adapter.py`](../tools/ipc_client/ark_dap_adapter.py) 将标准 `Content-Length:` stdio DAP 协议桥接至 `127.0.0.1:24680` 的 JSON-RPC 2.0 端点（支持 `token` / `tokenFile` / `modScope` 配对参数及 `initialize`、`attach`、`setBreakpoints`、`threads`、`stackTrace`、`scopes`、`variables`、`evaluate`、`continue`、`next`、`stepIn`、`disconnect` 与仅面向授权会话投递的 `dap.stopped` 推送通知）：

```json
{
  "type": "ark-lua",
  "request": "attach",
  "name": "Attach to ArkModLoader (ADB Forward 24680)",
  "host": "127.0.0.1",
  "port": 24680,
  "tokenFile": "${workspaceFolder}/ipc_pairing_token.txt",
  "modScope": ["demo.my_mod", "ark.repl"],
  "debugServerAdapter": "python tools/ipc_client/ark_dap_adapter.py"
}
```

### 安全与沙盒边界 (M9.10)
- **强制会话配对鉴权（Fail-Closed）**：除 `ark.handshake` 外，所有 JSON-RPC 2.0 请求（含 `ark.ping`、`ark.metrics`、`ark.eval`、`dap.*` 与自定义 RPC）均须先完成携随机配对令牌的常数时间校验握手（否则返回 `-32004 Unauthorized`）；客户端断连或轮换令牌后会话立即吊销。
- **显式开发模式门控**：默认关闭；未显式启用开发模式时，所有 `ark.eval` 与 `dap.*` 请求均返回 `-32005 Forbidden`。
- **配对 Mod 作用域隔离**：`ark.eval`、`dap.setBreakpoints`、`dap.evaluate`、`dap.stackTrace`、`dap.variables` 与 `dap.stopped` 通知均严格限定在本次握手授权的 `mod_scope` 集合内（默认仅限服务端所属 Mod + `ark.repl`）；普通 IPC Mod 不可自提权至其他 Mod，且内置系统 Mod `ark.mod_manager` 永不可作为 REPL/DAP 目标。
- `ark.eval` 与 `dap.evaluate` 始终在目标 Mod 隔离的 `_ENV` 中执行，受指令数 Watchdog（`500,000` 指令上限）与 `ScopedModExecution` 资源统计保护。
- 断点命中采用非阻塞快照捕获（避免阻塞 Android GL 线程触发 ANR），且 Mod 注册的自定义 RPC 严格禁止抢占 `ark.*` / `dap.*` / `rpc.*` 保留命名空间，并在热重载/卸载时自动清理。
