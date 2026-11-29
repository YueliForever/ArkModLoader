# 构建与验证指南

本页介绍如何编译 ArkModLoader 的宿主机测试套件与 Android `arm64-v8a` 加载器，以及如何运行仓库内的检查脚本与单元测试。

> 平台提示：目前仅 **Android `arm64-v8a`** 作为实机目标维护；**iOS `arm64` 为待支持状态**（预设仅保留占位，不作为可用发布目标）。

## 环境准备

| 组件 | 版本要求 | 用途 |
| :--- | :--- | :--- |
| **CMake** | `>= 3.22` | 构建配置（配合 `CMakePresets.json`） |
| **Ninja** | 常见版本即可 | Android / Linux / macOS 并行构建 |
| **Python** | `>= 3.12` | IDL / 拓扑 / Profile 生成与静态检查脚本 |
| **宿主编译器** | MSVC 2022 (`C++20`) 或 Clang 16+ | 宿主机单元测试与 ASan/UBSan |
| **Android NDK** | `28.2.13676358` | 编译 Android `arm64-v8a` `.so` |
| **Node.js**（可选） | `>= 20` | 本地预览或构建网页版 Wiki |

Windows PowerShell 下如使用 Android SDK 自带的 CMake/Ninja，可先加入 `PATH`：

```powershell
$env:PATH = "$env:ANDROID_HOME\cmake\3.22.1\bin;$env:PATH"
```

---

## 一、静态检查、生成物一致性与 Python 工具单测

```powershell
# 1. 架构与绑定静态检查（本地有基线 libcocos2dcpp.so 时可追加 --require-so）
python tools/audit_sdk_static.py

# 2. 生成物与 Schema 漂移检查
python tools/check_generated_artifacts.py

# 3. Python 工具脚本单元测试
python tools/test_tools_suite.py
```

::: tip 修改单源文件后的同步命令
- 修改 `runtime/**/module.yaml` 后：`python tools/gen_module_topology.py`
- 修改 `sdk/idl/*.yaml` 后：`python tools/sdk_idl.py`（并运行 `python wiki/scripts/sync_api_docs.py` 同步 Wiki）
- 增删测试、清单或 Schema 后：`python tools/gen_repo_stats.py` 与 `python tools/gen_api_binding_cost_graph.py`
:::

---

## 二、宿主机编译与 CTest 单元测试

### Windows (MSVC `/W4`)

```powershell
# 全量宿主机测试组合（内核 + 6 个第一方扩展）
cmake --preset host-win64
cmake --build --preset host-win64 -- /m
ctest --preset host-win64 --parallel 8 --output-on-failure

# 按标签运行指定套件
ctest --preset host-win64 -L runtime_contracts --output-on-failure

# 纯内核组合（不启用第一方扩展）
cmake --preset host-win64-kernel
cmake --build --preset host-win64-kernel -- /m
ctest --preset host-win64-kernel --output-on-failure
```

### Linux / macOS (Clang + ASan/UBSan)

```bash
cmake --preset host-clang-asan -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build --preset host-clang-asan
python3 tools/audit_runtime_ast.py build/host-clang-asan/compile_commands.json
ctest --preset host-clang-asan --parallel 4 --output-on-failure
```

---

## 三、编译 Android `arm64-v8a` 加载器与扩展

```powershell
cmake --preset android-arm64
cmake --build --preset android-arm64
```

主要构建产物位于 `build/android-arm64/`：

| 输出文件 | 说明 | CMake 开关 |
| :--- | :--- | :--- |
| `libarkloader.so` | 核心加载器（16KB 页对齐，仅导出 `JNI_OnLoad` 与 `ark_get_host_api`） | 必选 |
| `libark_live_art_ext.so` | 动态立绘 / Flipbook / Sprite3D 扩展 | `ARK_EXT_PRESENTATION` |
| `libark_world_ext.so` | 离线自定义 World 扩展 | `ARK_EXT_PRESENTATION` |
| `libark_partners_ext.so` | 自定义搭档与技能扩展 | `ARK_EXT_PRESENTATION` |
| `libark_story_ext.so` | 剧情与 VN 脚本扩展 | `ARK_EXT_PRESENTATION` |
| `libark_modes_ext.so` | 自定义段位与玩法修饰符扩展 | `ARK_EXT_PLAY` |
| `libark_replay_ext.so` | 回放录制与 Ghost 扩展 | `ARK_EXT_PLAY` |

纯内核精简构建（不含第一方扩展）：

```powershell
cmake --preset android-arm64-kernel
cmake --build --preset android-arm64-kernel
```

### ELF 16KB 页对齐与导出符号校验

```powershell
# 校验核心加载器
python tools/patcher/ark_patcher.py verify-loader build/android-arm64/libarkloader.so

# 校验单个第一方扩展（应仅导出 ark_mod_min_api_version / ark_mod_init / ark_mod_shutdown）
python tools/patcher/ark_patcher.py verify-extension build/android-arm64/libark_story_ext.so
```

---

## 四、APK 集成与真机调试

```powershell
# 检查 APK 是否包含 DEX Bootstrap（ArkLoaderInitProvider）与 ArkPlatformBridge
python tools/patcher/ark_patcher.py inspect <input.apk>

# 注入 libarkloader.so（可附加 --mod-so 打包原生扩展或原生 Mod）
python tools/patcher/ark_patcher.py patch `
  --apk <input.apk> `
  --loader build/android-arm64/libarkloader.so `
  --out build/out-patched.apk `
  --keystore <debug.keystore> --alias androiddebugkey --pass android
```

启动测试包后，可通过 logcat 查看加载器数据目录（`dir=`）与当前版本（`1.1.0-alpha`）：

```bash
adb logcat -s "ArkModLoader/Bootstrap:I"
```

如需运行真机测试脚本（连接 ADB 调试设备后）：

```powershell
python tools/run_device_sdk_suite.py --device <serial> --include-gameplay --timeout 60
```

`1.1.0-alpha` 的 MuMu 游玩验证覆盖 Arcaea 7.3.1c。用例包含启动、选曲、零血 No-Fail、Arc 回拖后分数保持不变、倍速和返回选曲。`6.x` 基线及 `7.3.1` 的绑定档案已与本地二进制校验。FMOD 预排程音效的设备验证覆盖钩点安装，实际播放时序待专项验证。
