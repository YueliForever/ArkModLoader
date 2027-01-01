# ArcCreate 场控与本地计分

`4.0.0-alpha-3` 通过可选的展示组扩展 `ark.scenecontrol` 加载 ArcCreate 谱面。普通 AFF 和游戏原有的异象仍走原生流程。扩展按语句、通道和时间组求值，曲名和曲目 ID 不参与效果选择。

## 启用和检查

1. 打包时选中 `scenecontrol`。独立 Android 包需要 `libark_scenecontrol_ext.so`，独立 iOS 包需要 `libark_scenecontrol_ext.dylib`。iOS 合包模式会将选中的扩展链接进同一个动态库。需要物理隔离时用 `ARK_MONOLITHIC_BUNDLE=OFF`。
2. 在离线环境中导入含场控的自制曲，保留谱面、场控文件和相对资源目录。导出数据可使用 `.sc.json`，脚本工程保留 `Scenecontrol/init.lua` 和它引用的模块。
3. 在启动日志中确认 `ark.scenecontrol` 已成功初始化。Mod 可查询 [`ark.scenecontrol.is_ready()`](/api/lua-extensions) 并检查导入结果。谱面脚本使用自己的编译环境，不能把 Mod 的 `ark.*` 调用直接写入谱面。

## 富文本

下面的谱面脚本在一个居中的文本框里显示两行文字。第一行的两个片段使用不同的颜色和字号。

```lua
local label = Scene.createText("default", 40, 1, "middlecenter", "overlay")
label.text = TextChannel.create():addKey(
    0, "<color=#40E0FF><b>READY</b></color> <size=75%>GO</size><br><i>Next</i>", "cn")
```

| 语句 | 行为 |
| --- | --- |
| `<color=#RRGGBB>`、`<#RRGGBB>`、`<alpha=#80>` | 可嵌套颜色与透明度。最终透明度受组件透明度限制。 |
| `<b>`、`<i>`、`<u>`、`<s>` | 粗体、斜体、下划线和删除线。 |
| `<size=24>`、`<size=150%>`、`<size=+8>` | 绝对、百分比或相对字号。 |
| `<br>`、`<nbsp>`、`<zwsp>`、`<noparse>` | 换行、不换行空格、零宽断点和按原文显示。 |

默认字体为 Noto Sans，内置 Saira、Source Code Pro 和 Liberation Sans。扩展按样式拆分文字，用原生标签测量、对齐和复用片段。单个文本框上限为 1024 个 Unicode 码点。超出分段节点预算时保留可读的纯文本。移动端的字距、字体回退、斜体和装饰线与 TextMeshPro 会有差异。未实现 TMP 的全部标签。

## 旧版后处理

ArcCreate 提交 `a00f94ca` 已将这九个控制器列入移除清单。为读取仍使用它们的旧工程，扩展参考提交 `210c494d` 中的控制器。要改变效果，先在 `enableEffect` 中启用要覆盖的参数，再设置对应通道。

```lua
local blur = PostProcessing.motionBlur
blur.enableEffect({"shutterAngle", "sampleCount"})
blur.shutterAngle = Channel.constant(135)
blur.sampleCount = Channel.constant(12)
```

| 控制器 | 移动端实现与限制 |
| --- | --- |
| `autoExposure`、`bloom`、`chromaticAberration`、`colorGrading`、`grain`、`lensDistortion`、`vignette` | 复用宿主支持的七项基础效果，通道与覆盖开关由扩展解释。 |
| `depthOfField` | 用焦距和焦点距离控制模糊。优先读取兼容的 GLES 3 深度缓冲，读不到时按远景处理。旧版 ACE 的光圈通道没有写回效果，兼容路径保留默认光圈。 |
| `motionBlur` | 用相邻原始帧估计运动方向，按快门角度和采样数模糊。首帧、跳转、尺寸变化和渲染器重建后重新积累帧。快速遮挡或大范围移动可能与 Unity 运动矢量结果不同。 |

景深和运动模糊要求宿主支持 [`ArkGraphicsPostAPI` v1.3](/api/c-abi-runtime)。旧版宿主只启用其支持的效果。设备不支持某个程序时，请同时检查图形日志和控制器诊断。

## 轨道、判定与保存

- 轨道和音符共用时间组变换。判定偏移和判定范围由相应参数独立控制。检查斜面或侧边轨道时，要同时核对视觉位置、判定中心、首次按下和持续按住。
- 注册自制曲绑定场控后，普通游玩成绩写入 `mod_data/offline_history.dat`。仅本地曲目登记在 `mod_data/local_score_song_ids.dat`，按曲目 ID 隔离同曲各难度的官方提交、社区提交和云同步，重启后仍生效。
- 练习、显式禁用保存或额外修改判定等情况仍可能显示 `NOT SAVED`。其他自制曲沿用原有策略。

[兼容性与测试记录](https://github.com/YueliForever/ArkModLoader/blob/main/docs/SCENECONTROL_COMPATIBILITY.md)列出参照源码、样本范围及仍需设备实测的部分。
