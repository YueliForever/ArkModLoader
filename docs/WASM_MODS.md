# Wasm Mod 开发

模块兼容 Android arm64、iOS arm64 和桌面 Host。清单使用相对路径 `wasm_entry`，并可同时声明 Lua 的 `entry_script`。加载器 API 约束仍使用 `^1.2.0`。

```powershell
python tools/ark_cli.py new demo.compute --wasm-cpp
python tools/ark_cli.py build --mod-dir demo.compute
python tools/ark_cli.py pack --mod-dir demo.compute --key keys/demo.priv.json
python tools/ark_cli.py verify demo.compute-0.1.0.amod
```

C++ 使用带 `wasm32-unknown-unknown` 与 `wasm-ld` 的 Clang。Rust 使用 `--wasm-rust` 和已安装的 `wasm32-unknown-unknown` Cargo 目标。可通过 `ark build --wasm-opt` 传入 Binaryen 的优化器路径。

## 入口和二进制数据

用 `ARK_WASM_EXPORT("ark_init")` 导出可选的 `() -> void` 初始化函数。帧回调可导出 `ark_frame(i32 delta_us) -> i32`。使用 `ark.wasm.call("run", payload, ...)` 从同一个 Mod 的 Lua 调用导出。调用接受至多 16 个 i32 参数，返回 i32 和字节串，失败时返回 `nil` 和错误。

Guest SDK 的 `dispatch_read` 写入调用输入，`dispatch_write` 传回输出。两者都返回字节数，且支持 NUL 字节。查询输出长度时可传入空缓冲区，缓冲区不足时不会写入。C 和 C++ 声明见 [Guest C 头文件](../sdk/wasm/c/ark_wasm.h) 和 [C++ 包装](../sdk/wasm/cpp/ark_wasm_sdk.hpp)。

默认每次调用可执行 2,000,000 条解释器指令。Mod 默认预留 16 MiB 线性内存，通过 `wasm_memory_limit_mb` 设置 1–64 MiB，进程预留总计最多 64 MiB。二进制上限为 4 MiB。使用平台 UI、音频、自定义谱面或 VFS 的导入需声明对应 Mod 权限。反射查询另外要求离线模式与隔离服务。

## 本地示例与热更新

[Wasm Visualizer](../examples/ark.wasm_visualizer/src/mod.cpp) 只使用项目生成的顶点。在仓库根目录执行 `python tools/ark_cli.py build --mod-dir examples/ark.wasm_visualizer` 生成示例二进制，然后打包并在设备导入。

`ark dev --watch` 可将已安装 Mod 的 `.wasm`、Lua、清单和图集增量提交给已配对的设备。同一批文件经过安装事务后，设备重新启动对应 Mod。无线增量沿用每文件 768 KiB 和每次请求的 IPC 大小限制。
