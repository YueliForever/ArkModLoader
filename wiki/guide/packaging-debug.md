# `.amod` 签名打包与 VSCode 调试

本页介绍如何使用仓库工具脚本打包 Ed25519 签名的 `.amod` 分发包，以及如何通过 LuaLS 与本地回环 JSON-RPC 2.0 / DAP 协议调试运行中的 Lua Mod。

> 提示：IPC 与 DAP 调试功能目前属于实验性开发工具（需显式开启 `experimental_apis` 与开发模式），使用体验与稳定性仍在完善中。

---

## 一、签名 `.amod` 包格式

`.amod` 是附带 SHA-256 清单与 **RFC 8032 Ed25519** 签名的 ZIP 归档（底层使用 `Monocypher 4.0.3` 与 `miniz 3.1.2`）：

```text
my.mod-1.0.0.amod
├── mod.json                     # 必填：Manifest v2/v3
├── main.lua / libmy_mod.so / assets/...
└── AMOD-META/
    ├── package.json             # 元数据与载荷文件大小及 SHA-256 表
    └── signature.json           # 域分离前缀 "ARK-AMOD-SIG-V1\n" 的 Ed25519 签名
```

### 校验规则
1. **文件完整性**：归档内载荷文件需与 `package.json` 的 `files` 表一致，多余文件、缺失或哈希不匹配时会拒绝安装并清理暂存目录。
2. **原生库限制**：未签名 `.zip` 不允许包含 `.so`/`.dll`/`.dylib`/ELF/DEX；含原生库的 `.amod` 需要由 `AmodTrustStore` 中具有 `allow_native_code == true` 权限的公钥签名。
3. **官方服隔离**：仓库索引 `base_url` 与各包 `download_url` 禁止指向 `*.lowiro.com`。

### 打包、验签与生成索引示例

```bash
# 1. 生成 Ed25519 密钥对（打包原生扩展需追加 --allow-native）
python tools/amod_packager.py keygen \
  --key-id my-pub-v1 --publisher my.org --out-dir build/keys

# 2. 打包为签名 .amod（亦可使用统一 CLI：ark pack / ark keygen / ark verify）
python tools/amod_packager.py pack \
  --mod-dir examples/judgement_bar_mod \
  --key build/keys/my-pub-v1.priv.json \
  --out build/dist/demo.judgement_bar-2.0.0.amod

# 3. 校验签名与完整性（支持多公钥轮换与 --revocations amod_revocations.json 吊销列表）
python tools/amod_packager.py verify \
  build/dist/demo.judgement_bar-2.0.0.amod \
  --pubkey build/keys/my-pub-v1.pub.json

# 4. 生成签名仓库索引 index.json
python tools/amod_packager.py index \
  --packages-dir build/dist \
  --base-url https://mods.example.org/ark \
  --repo-id my.repo \
  --key build/keys/my-pub-v1.priv.json \
  --out build/dist/index.json
```

### 签名 BindingProfile 包 (`package_type: "profile"`)

针对新版本游戏的 Profile 也可打包为不含代码的 `.amod`（需要具备 `allow_binding_profiles == true` 的公钥签名），通过 `ark.manager.install_profile()` 写入 `<profiles_dir>/` 并在重启后生效。

---

## 二、VSCode LuaLS 补全配置

安装 **Lua (`sumneko.lua`)** 扩展后，在 `.vscode/settings.json` 中指向 `sdk/lua_meta`：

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

## 三、本地回环 IPC CLI 与 VSCode DAP 调试

在内置 Mod 管理器中打开目标 Lua Mod 的详情页，点击「开始调试」。Android 完成 USB 或无线 ADB 连接后，可通过 `adb forward tcp:24680 tcp:24680` 配对。使用 `ark dev --watch` 同步经过 Lua 5.4 语法预检的变更，在 VS Code 配置 `modRoot` 可调试 `require()` 子模块。远程 Inspector 和配对参数详见 [真机 Lua 调试指南](https://github.com/YueliForever/ArkModLoaderDev/blob/main/docs/VSCODE_DEBUGGING.md)。

ArkModLoader 内置仅监听 `127.0.0.1` 的 JSON-RPC 2.0 调试服务（`ark-ipc/1.0`），要求 256-bit 随机配对令牌鉴权、显式开启开发模式以及 Mod 作用域限制。

### 1. 端口转发与获取令牌

启动具备 `local_ipc` 权限（且 `experimental_apis: true`）的开发桥接并调用 `ark.ipc.start_server()` 与 `ark.ipc.set_developer_mode(true)` 后：

```bash
# 转发本地回环端口（默认 24680）
adb forward tcp:24680 tcp:24680

# 读取当前会话令牌（默认改包后包名为 gem.arc.aml / 国服 gem.arc.aml.cn；如保留原包名则为 moe.low.arc）
adb shell run-as gem.arc.aml cat files/ipc_pairing_token.txt > ipc_pairing_token.txt
```

### 2. CLI 工具 (`tools/ipc_client/ark_dev_cli.py`)

```bash
python tools/ipc_client/ark_dev_cli.py --token-file ipc_pairing_token.txt handshake
python tools/ipc_client/ark_dev_cli.py --token-file ipc_pairing_token.txt metrics
python tools/ipc_client/ark_dev_cli.py --token-file ipc_pairing_token.txt eval "ark.get_version()" --mod ark.repl
python tools/ipc_client/ark_dev_cli.py --token-file ipc_pairing_token.txt repl --mod demo.my_mod

# 断点、调用栈与局部变量快照（非阻塞快照，降低 GL 线程 ANR 风险）
python tools/ipc_client/ark_dev_cli.py --token-file ipc_pairing_token.txt bp-set demo.my_mod 14 28
python tools/ipc_client/ark_dev_cli.py --token-file ipc_pairing_token.txt stack
python tools/ipc_client/ark_dev_cli.py --token-file ipc_pairing_token.txt vars
```

### 3. VSCode DAP 调试配置 (`ark_dap_adapter.py`)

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

::: warning 安全限制
- 未完成令牌握手的请求会返回 `-32004 Unauthorized`；未开启开发模式时 `ark.eval` / `dap.*` 返回 `-32005 Forbidden`。
- 内置受保护的 `ark.mod_manager` 不允许作为 REPL/DAP 注入目标。
- 调用 `ark.ipc.rotate_token()` 或关闭服务时，旧令牌与已有会话会被吊销。
:::
