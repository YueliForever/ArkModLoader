# F01 双端真机回调与功能一致性测试

F01 用普通用户 Mod 采集 SDK 事件和功能断言。专用测试构建在已有的场景回调里记录原生调用边界，主机再按日志原始顺序交叉检查。Android 和 iOS 共用同一套规则。无需改动 ABI、绑定档案或增加 Hook。

- [测试 Mod](../tests/fixtures/f01_device_mod/) · [原生跟踪点](../runtime/ui_service/scene_lifecycle_service.cpp) · [采集和打包](../tools/run_f01.py) · [判定规则](../tools/f01_checks.py)
- [Host 集成测试](../tests/test_f01_device.cpp) · [分析器回归](../tools/test_f01.py)

## 首次使用

1. 准备隔离的真机测试档案和匹配游戏构建的加载器。保留原始游戏版本、系统版本、Build-ID 或 LC_UUID、加载器哈希及设备型号。使用开发设备和受控离线环境，禁用会接管相关事件的其他 Mod。
2. 要验证原生顺序，在独立目录构建打开跟踪的加载器，并按项目原有方式装入测试应用。普通构建可显式选择 `--sdk-only`，结果中原生校验记作 `SKIP`。
3. 打包一个场景，在管理器导入 ZIP、启用并按需授权。完整退出应用后，从采集器启动，或待采集器开始监听后手动冷启。只热加载 Mod 会漏掉此前的 GL 和原生事件。
4. 等待报告。切换场景时更换同 ID 的测试包，测试完成后停用或卸载。套件不改写设备授权、管理器配置、其他 Mod 或更新信任设置。

```sh
cmake --preset android-arm64 -B build/f01-android-arm64 -DARK_F01_NATIVE_TRACE=ON
cmake --build build/f01-android-arm64 --parallel 6

cmake --preset ios-arm64-cross -B build/f01-ios-arm64-cross -DARK_F01_NATIVE_TRACE=ON
cmake --build build/f01-ios-arm64-cross --parallel 6

python tools/run_f01.py package --scenario menu --out build/f01-menu.zip
```

macOS 本机构建可使用 `ios-arm64` 预设。跟踪开关默认关闭，只对场景生命周期源文件生效。测试构建产生额外日志开销，不能用来评价发布版本帧时。

## 采集真机报告

Android 需要已授权的 ADB。将命令中的设备 ID 和应用标识替换为测试应用的实际值。只监听新日志，检测到模拟器标志时拒绝运行。进程识别依赖设备提供 `pidof`。不清除系统日志，不安装 APK，不强杀应用。

```sh
python tools/run_f01.py android --device SERIAL --package moe.zkd.arc --activity low.moe.AppActivity --start --scenario menu --report build/android-menu.json
```

iOS 在线采集需要 Mac、Xcode、已配对开发设备，以及可通过 `xcrun devicectl` 读取的应用数据容器。预先启动过测试应用，确认存在 `Documents/ArkModLoader/logs/arkloader.log`。采集器先读取旧文件长度与内容，再轮询新增部分。容器不可读或日志轮转会导致采集失败。

```sh
python3 tools/run_f01.py ios --device UDID --bundle-id moe.low.arc --start --scenario menu --report build/ios-menu.json
```

启动需要手动操作时省略 `--start`。也可以在设备上独立执行测试，再把本次的加载器日志复制到电脑离线分析。日志轮转时按时间先后合并 `arkloader.prev.log` 和 `arkloader.log`。Android 可保存含 `ArkModLoader/LuaHost` 和 `ArkModLoader/F01Native` 的 threadtime 日志。不要公开整份设备日志。

```sh
python tools/run_f01.py check arkloader.log --scenario menu --platform ios-arm64 --report build/ios-menu.json
python tools/run_f01.py check last.json --scenario menu --sdk-only --report build/menu-sdk.json
```

Mod 在自身的 `mod_data/ark.f01_device/files/last.json` 保存启动及最终 SDK 记录，下次启动会覆盖。它不包含原生调用。严格模式缺失原生记录会失败。离线分析默认读取最后一次启动，即使其未完成也不会回退到上一次通过的结果。使用打包时打印的 `--package-id` 和实际游戏 `--build` 可进一步锁定证据来源。日志无法单独证明设备是物理硬件。

## 八种场景

每个包只运行一个场景，`package`、采集和离线检查使用相同的 `--scenario`。默认只申请 HUD 权限。选曲额外需要选曲权限，对局还需要音频和时间轴权限。套件不会替用户授予高风险能力。

| 场景 | 到达主菜单后的操作 | 自动判定 |
| --- | --- | --- |
| `menu` | 无 | GL、原生与 SDK 回调、转场和 Ready、根句柄、几何与安全区、曲库修订、脱敏投影、预算及私有文件 |
| `select` | 进入选曲 | 选曲激活、场景代次、选曲序号、难度、目录修订、可见歌曲和曲包查询 |
| `focus` | 主菜单切后台，再回前台 | 同一代次收到后台阻塞及交互恢复，复核场景和诊断 |
| `viewport` | 在主菜单改变实际视口，如分屏或旋转 | 视口通知、修订变化、可见尺寸及安全区一致性 |
| `play` | 经选曲进入离线对局 | 对局归属、HUD、轨道、能力五维、结果隔离、谱面与音频时钟 |
| `retry` | 完成第一次采样后重试同曲同难度 | 两次有效采样、不同 run_id、同曲同难度，允许复用场景 |
| `result` | 让离线测试对局正常进入结果页 | 对应 run_id 的结算回执、隔离就绪、官方同步阻断 |
| `roundtrip` | 主菜单可交互后自动执行 | 发起一次开局、确认回执与实际对局和固定修订一致、采样、主动退出并确认回到选曲 |

对局必须预先开启离线沙盒和离线网络模式，并确认提交阻断。只在测试档案上执行，离线游戏仍可能产生本地历史。除 `roundtrip` 外，套件只观察操作并自动判定。遇到标题页、系统授权弹窗或需要手势的场景，请在设备上完成操作。测试不会模拟系统确认、修改计时策略或主动提交成绩。

```sh
python tools/run_f01.py package --scenario roundtrip --song sayonarahatsukoi --difficulty 0 --timeout 180 --out build/f01-roundtrip.zip
python tools/run_f01.py android --device SERIAL --start --scenario roundtrip --timeout 240 --report build/android-roundtrip.json
```

使用已安装且可玩的测试曲目。自动开局前检查身份上下文、提交阻断、场景代次和曲库修订，写入本包标识，防止连续重启反复开局。重新打包会产生新标识。自动退出只作用于该请求实际确认的对局。若失败或超时，停止推进，留在当前场景交由测试人员安全退出。Mod 的 `--timeout` 默认 120 秒前台帧时间，结果页建议 360 秒以上。采集器的独立墙钟超时默认 180 秒，应留出启动及后台等待时间。

## 差异判定与回归

```sh
python tools/run_f01.py check second.log --scenario menu --baseline build/android-menu.json --strict-order --report build/repeat.json
python tools/run_f01.py check missing-world.log --scenario menu --absent world --present replay --report build/no-world.json
python tools/run_f01.py check gameplay.log --scenario play --max-clock-skew-ms 120 --report build/play.json
```

- 同一套件的两份通过报告可跨设备比较。要求场景、离线策略、自动开局参数、功能项、扩展命名空间、实际能力和回调种类及次数一致。跨端允许合法交错，报告中的 `sdk_order_changed` 和 `native_order_changed` 标记顺序变化。`--strict-order` 要求归一化顺序也完全相同。不同构建的测试证据仍需独立保留。
- 使用可重复的 `--present` 和 `--absent` 检查第一方命名空间，适合分别在五扩展全停和逐停配置下运行。该选项只验证配置，不会自动安装、撤销或切换提供者。
- 时钟读取两个相隔至少 500 ms 的同源样本，默认要求两路时间均前进。报告 `clock_skew_ms` 是谱面增量减音频增量。可按设备验收标准给出绝对值上限，示例的 120 ms 仅为演示。
- 原生记录含顺序号、调用号、单调时刻、场景名和不透明根句柄。检查同一调用的进入和返回、成功初始化后的投影、退出通知及清理回退。允许 `onEnter` 嵌套在 `init` 内部。Ready 必须对应有效初始化、进入和已完成转场。缺失、过时代次、重复投递和不完整调用都会失败。跟踪仅覆盖已安装的场景回调，不探测游戏私有布局。
- 每次启动最多记录 2,048 个原生标记，SDK 达到 240 条时结束并报告溢出。报告只保留协议字段。设备日志和报告仍需按测试资料保管。JSON 与同名 JUnit XML 同时产生，退出码 0 表示所选范围通过，1 表示检查或采集失败，2 表示参数或打包错误。

## 无设备回归及证据边界

```sh
python tools/test_f01.py
cmake --build --preset host-win64 --target ark_test_ui_ipc
ctest --test-dir build/host-win64 -C Release -R test_f01_ --output-on-failure
```

Host 使用测试场景和真实 Lua 沙盒覆盖两种回调顺序与非离线拒绝。分析器测试构造缺失、错序、过时、错误归属、能力漂移、跨进程日志及不完整会话。Host、模拟输入和交叉编译均不计作真机通过。

本套件没有主动执行强杀、低存储、坏包导入、凭据迁移、真实网络提交、原生堆与 GPU 长测。结算检查只覆盖公开回执，验证真实存档和 WAL 还需独立的离线前后对照。系统弹窗、音频中断及触摸手感仍需结合平台侧记录。
