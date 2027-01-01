# 场控兼容性与扩展边界

本次核对使用同工作区 ArcCreate 提交 `a00f94ca` 的 Gameplay 源码和场景，设备为 MuMu 上的 Android arm64 7.3.1c。下表的 `Gameplay/` 路径以 ArcCreate 的 `Assets/Scripts/` 为起点。自动测试覆盖逻辑与投影，画面结论只覆盖实际采样帧。

## 从语句到画面

| 检查项 | ArcCreate 参照 | 加载器的处理与验证 |
| --- | --- | --- |
| 轨道和音符运动 | `Assets/Scripts/Gameplay/Data/GroupProperties.cs`、`Data/Events/ArcTap.cs` 的 `UpdateRender` | 组矩阵作用在下落后的中心，单音符旋转和缩放绕自身中心进行。嵌套天键去除载体的剪切，模型偏移在子坐标系抵消。已采样横向、纵向和倾斜轨道。 |
| 触摸与反馈 | `Gameplay/Judgement/Input/TouchInputHandler.cs` 的 `LaneCollide`、`ArcTapCollide` | 分开处理逻辑轨道、可亮起的物理轨道和投影命中。按下与持续触摸使用同一组判定参数。零时长载体的插值无效时，从起点恢复天键中心。判定偏移独立于视觉矩阵。 |
| 画布与文字 | `Assets/Scenes/Gameplay.unity` 的 HUD、BackgroundCanvas、WorldCanvasRealign，`Gameplay/Camera/CameraService.cs` | 按画布类型换算参考分辨率、坐标轴和深度。背景文字独立于静态背景图片的可见性。原生连击标签使用稳定的基准位置，原生逻辑继续管理断连后的显隐。 |
| 图集和叠加精灵 | `Assets/Shaders/Scenecontrol/Default.shader`、`Gameplay/Scenecontrol/Controllers/Scene.cs` | 分离每个精灵的 UV 参数，按先偏移后缩放换算 V 轴。区分 HUD 的画布透明度与独立精灵透明度。已在设备看到光标、菜单、选中高亮和下半屏背景。 |
| 灰线与颜色 | `Gameplay/Scenecontrol/Controllers/Internal/NoteGroupController.cs` 的 `UpdateColor` | 扩展采样颜色通道，宿主在绘制时处理预乘透明度、延迟读取的顶点和原生材质。灰线载体及其子天键分别处理。已在 Daisuke 同一帧看到青色和品红色两条轨迹。 |

## 边界

* `runtime/anomaly_service` 负责原生 SpecialScene 生命周期与原有清单。原版 AFF 的 `scenecontrol(...)` 解析、游戏对象绑定、绘制、触摸和结果隔离也属于宿主。宿主提供分组矩阵、可选判定参数和可复用的原生坐标变换。`runtime/chart_pipeline` 仍处理静态 AFF 的 `anglex`、`angley`、`tracecol`。部分数学实现的注释标注了 ArcCreate 参照来源。
* `extensions/scenecontrol` 负责 ArcCreate 包、语句编译、图求值、时间组语义、画布适配、字体别名、字体文件和授权文本。扩展按需把字体写入自己的缓存。宿主只接收字体路径。
* 独立构建的加载器保留发现和加载扩展所需的清单。检查 Android 和 iOS 的独立产物时，分别查找编译器、图运行时、场控资源后缀及字体字节。启用 `ARK_MONOLITHIC_BUNDLE` 且包含展示扩展时，链接器会把场控实现一起放入动态库。需要物理分离时使用独立构建。
* 验证扩展身份时检查第一方原生激活令牌、展示分组和对应权限。记录本次接受源谱面的实例、曲目和难度。扩展名称和修改原因字符串都不能单独授予本地计分权限。

## 成绩与剩余差异

注册的自制谱面通过本地隔离成绩策略记录普通游玩。成绩保存在 `mod_data/offline_history.dat`，不会写入原生成绩库。首次绑定场控自制曲时将曲目 ID 记入 `mod_data/local_score_song_ids.dat` 的 `local_only_song_ids`，重新启动后继续阻止官方提交、社区提交和云同步。云端过滤按曲目 ID 生效，涵盖同曲各难度。未启用场控的其他自制曲保留原先的社区策略。明确禁用成绩保存、启用练习或额外修改判定等情况仍按原策略隔离。没有裁剪范围时，计时模块的常驻回调不会触发修改标志。

宿主的基础音符仍通过兼容 AFF 交给原生构造器。文字以 Cocos 标签排版，字距、回退字体和装饰线会与 TextMeshPro 有差异。支持的语句、调用方式和限制见[场控指南](../wiki/guide/scenecontrol.md)。

## 富文本与后处理的源码基准

- 文本使用 `Gameplay/Scenecontrol/Controllers/Scene.cs` 和 `Assets/Scenes/Gameplay.unity` 的默认配置。扩展负责标签解析、样式栈、分段测量、基线对齐、换行及渲染节点复用。原生控件的富文本跟随原控件的变换。切回纯文本时隐藏分段节点，卸载时释放并还原原控件。
- 当前 ArcCreate 的 `ScenecontrolDeserialization.cs` 已移除九个旧控制器。兼容逻辑参考 `210c494d` 的 `Gameplay/Scenecontrol/PostProcessing/`。脚本编译与序列化入口共用控制器求值，保留参数覆盖标志和旧版光圈行为。
- 通用图形接口只追加标签尺寸测量和可选滤镜执行入口。景深采样、块匹配和快门采样着色器位于扩展。GLES 3 有可复制深度时使用它，无可用深度时按远景计算。运动模糊从相邻原始帧估计位移，无法逐像素复现 Unity 的物体运动矢量。
- 测试覆盖旧版宿主和九项控制器、新旧帧间隔离、读写帧缓冲恢复、重建及释放。SwiftShader GLES 2 上编译并链接了五个程序，合成边缘在焦平面保持锐利，远景边缘变软。平移图块产生模糊，静止与零快门结果保持原样。

## 验证范围

* 在 MuMu 的 7.3.1c 上安装 `4.0.0-alpha-3`，对照原生难度文字的样式变化逐帧抽样。确认粗斜体可见，切回常规字号后无残留标签。测试从暂停菜单退出，选曲页仍显示无记录。单独测试覆盖原生难度控件恢复、富文本样式切换及换行。

* Android 7.3.1c 的启动日志确认 AOT 静态跳板和 C-ABI 独立扩展均已启用。关闭练习模式，完整游玩 Hz 至结算，分数 255,538，未显示 `NOT SAVED`。重启后选曲页显示相同分数，登记文件有对应的仅本地标记。清理这次测试分数后，成绩文件与原始备份的 SHA-256 一致。
* 本次运行 `ark_test_scenecontrol`、`ark_test_audio_catalog`、`ark_test_gameplay_charts`、`ark_test_ui_ipc` 和 `ark_test_mods_sandbox`，分别通过 93、47、21、26 和 32 项。成绩隔离测试覆盖重开登记文件、允许自制成绩的社区服、官方曲目重新分类及其他扩展写入。模拟器使用游客身份，网络拦截结论来自代码及自动测试。
* P15 发现并执行了 28 张谱面，跳过 0 张。检查范围包括解析、时间轴、几何与身份、判定、通道和相机投影。其中场控图测试采样开头、5 秒、中点及回跳，检查求值和分配。相机测试在 16∶9 和 4∶3 下对照参考公式投影指定点。两项测试均未逐帧运行 Unity。材质、排序、字体和原生动画需要设备复核。
* 运行 `python -B tools/test_tools_suite.py ToolsSelfTestSuite.test_scenecontrol_extension_boundary` 检查扩展专用引用是否重新进入本体源码。独立产物另查编译器和图运行时符号、资源后缀与完整字体字节。iOS 已交叉构建独立版和合包版，尚未实机验证。
