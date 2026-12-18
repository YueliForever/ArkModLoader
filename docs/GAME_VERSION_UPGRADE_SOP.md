# ArkModLoader Game Version Upgrade SOP (`7.x+` Multi-Build-ID Pipeline)

本 SOP 记录将 ArkModLoader 适配到任意新版本 Arcaea（Android Global / Android China Website / iOS）的标准、可复现、零幻觉工程流程。所有绑定地址、虚表槽位、结构体偏移与数据 RVA **严禁凭推测填写**，必须直接从目标二进制反汇编核实。

> **安全与合规红线**
> - 严禁将任何专有游戏二进制（`libcocos2dcpp.so`、`*.so`、`*.apk`、`OtherGameLibVersion/`）提交到 Git 仓库。
> - 提交到 `bindings/profiles/*.facts.json` 的非专有事实快照 **严禁包含原始机器码字节或反汇编指令**，仅允许结构计数、RTTI 类名、虚表槽位数及单向 SHA-256 摘要。
> - **官方服务器隔离红线（`*.lowiro.com`）**：每次版本升级必须重新审计所有 `GameResultScene` 子类、`ResultPanel::build*`、`ScorePolicy::online_eligible` 调用点与 `ResultData::not_saved` 偏移，确认新增模式（如 `7.3.1` 的 Konzetsu）不会绕过 `OnlineSyncIsolator` 向官方服务器上报改装分数。

---

## 1. 环境准备

当前 Android 和 iOS 开发基线均为 `7.3.1`。开始比对前，核对本地原始文件的完整标识及对应的 `bindings/profiles/` 档案。

| 平台 | 本地参照文件 | 标识 |
| --- | --- | --- |
| Android 国际服 | `Others/game_binaries/baseline/libcocos2dcpp.so` | GNU Build-ID `831159a0f34cdb35295c9c190968ac75686ed23c` |
| iOS | `Others/game_binaries/OtherGameLibVersion/iOS/7.3.1/Arc-mobile` | LC_UUID `e0598f23b9ad36739b2f86feeeea682a` |

Android `6.15.0`（`74c3213a`）保留在 `Others/game_binaries/OtherGameLibVersion/Android/6.15.0/arm64-v8a/libcocos2dcpp.so`，用于旧版回归。静态检查和宿主机测试默认先查找 Android 基线文件，未找到时再查找仓库根目录的 `libcocos2dcpp.so`。

请将待适配版本的原始库单独放入已忽略的版本目录，例如 `Others/game_binaries/OtherGameLibVersion/Android/<ver>/arm64-v8a/libcocos2dcpp.so`。执行前请确认下列工具可用。

- Python 3.12+
- Android NDK `llvm-objdump`（用于 ARM64 反汇编核对）
- `tools/upgrade_game_version.py`（一站式脚本化升级入口）、`tools/rtti_dumper/dump_rtti.py`、`tools/gen_binding_profile.py`、`tools/gen_binding_facts_snapshot.py`

---

## 1.5 一键脚本化流水线（推荐入口）

Android ARM64 启动时遇到没有匹配 Profile 的 GNU Build-ID，会按已登记的种子扫描并在配置的 `profiles/` 目录保存 `android-arm64-<完整-build-id>.profile.draft.json`。草稿记录通过签名检查的候选符号，未能确定的符号和所有代码补丁标记为禁用。结构体偏移、数据 RVA 和虚表槽位留空。重复启动会保留已保存的草稿。当前 Profile 缺少代码补丁时，相关 API 返回不可用。

### Android AOT 静态桥接

`ark_patcher.py patch --aot-bridge auto` 在 APK 打包时使用 Build-ID 对应的已审核或 `--auto-adapt` 生成的 Profile。使用 `on` 将桥接设为打包条件，使用 `off` 生成传统 APK。检查输出中的 inline、gate 和立即数位点计数，再用 `llvm-readelf -l` 确认新 RX/RW 段的对齐为 `0x4000`，且程序头表位于可加载段内。加载器产物仍使用 `ark_patcher.py verify-loader` 验证。

设备验证时，在 Android 日志和 SDK 桥接状态中确认已识别 Build-ID，再验证设置菜单、谱面载入与离线分数隔离。使用旧 APK 重跑同一流程，可以同时覆盖原有运行时回退。

`tools/upgrade_game_version.py` 可对离线 Android ELF 运行更完整的 RTTI 差异、符号重定位和补丁验真。已有种子的符号须满足原有签名和锚点，唯一的 16 字节匹配只记录为候选。生成器按目标 ELF 节的虚拟地址转换读取位置，并从 `GameScene` 次虚表提取委托候选。

省略 `--old-so` 和 `--base-profile` 时，工具从本地已登记的 Profile 和 ELF 对中选择参照，排除目标 Build-ID，优先采用独立证据通过项最多的版本，再按 RTTI 差异排序。工具使用 `.eh_frame_hdr` 和实际 FDE 验证函数边界，再比较整段函数以及调用关系、动态符号、字符串引用或虚表槽。无法区分的克隆会留待复核。匹配结果写入 `MIGRATION_REPORT.md`，其中包含数据 RVA 恢复情况与启动时的模块绑定预检。

重定位 2.0 对旧、新二进制进行联合评分。规范化 ARM64 控制流保留基本块、分支边与指令类别，并消除支持指令中的寄存器分配和布局位移差异。高置信度匹配还需常量字符串或浮点字面量交叉引用，或与 ArkBind 声明一致的 RTTI 继承图和虚表邻居。内联变化使用共有指令窗口与独立语义证据。出现多个合格候选时，生成 Profile 将符号标为 `disabled: true`，JSON 报告记录 `disabled_reason`，Android 打包器会输出歧义原因。

缺少旧二进制时，工具使用已审核的重定位种子与目标 RTTI，适配范围由可验证证据决定。

工具沿可解码的直接分支核对 ARM64 页地址，包括循环回边。调用图证据来自能独立辨认的调用者。函数体已改变时，调用图找到的地址只进入复核清单。多份已复核参照给出不同地址时，该符号保持禁用。两份参照一致的补充符号仍需单独复核引用它的代码补丁。

虚表槽恢复会在已知 RTTI 类的主虚表中查找重定位后的函数，只有唯一槽位才写入草稿。部分 Cocos 节点字段偏移从能够确认身份的直接 getter 提取，并先核对参照版本的指令是否与已登记偏移一致。JSON 报告列出剩余的虚表键、结构体偏移和数据 RVA。

```powershell
python tools/upgrade_game_version.py analyze --new-so Others/game_binaries/OtherGameLibVersion/Android/<ver>/arm64-v8a/libcocos2dcpp.so --game-version <ver> --out-dir build/upgrade_<ver> --emit-compatible-profile
python tools/upgrade_game_version.py benchmark --out-dir build/binding_benchmark
python tools/upgrade_game_version.py benchmark --auto-reference --out-dir build/binding_benchmark_auto
```

`--emit-compatible-profile` 会在可加载段的字节和映射均一致时生成验真的 `.profile.json` 和 `.facts.json`。该比较允许 GNU Build-ID 描述符发生变化。其他情况保留草稿。绑定预检的通过数表示声明的必要条件已满足，启动时的钩子安装、扩展初始化和游戏场景行为由 Tier-3 验收覆盖。`benchmark` 仅在每组迁移结束后使用目标 Profile 评分。自动接收的符号、数据 RVA、虚表槽或字段偏移出错时返回失败。

```powershell
# 1) 生成 RTTI 差异、零碰撞符号重定位草稿、code_patches 校验与人工复核清单 MIGRATION_REPORT.md
python tools/upgrade_game_version.py analyze `
  --old-so Others/game_binaries/baseline/libcocos2dcpp.so `
  --new-so Others/game_binaries/OtherGameLibVersion/Android/<ver>/arm64-v8a/libcocos2dcpp.so `
  --base-profile bindings/profiles/android-arm64-831159a0.profile.json `
  --game-version <ver> `
  --out-dir build/upgrade_<ver>

# 2) 按 build/upgrade_<ver>/MIGRATION_REPORT.md 逐项反汇编复核未决符号、虚表偏移与 *.lowiro.com 隔离红线，
#    补齐目标版本的布局与补丁，移除 review_required 字段并保存为最终 .profile.json

# 3) 实库验真（序言 / 内联安全 / code_patches / RTTI）、生成零专有字节 .facts.json，并可选打包签名 .amod Profile
python tools/upgrade_game_version.py finalize `
  --profile bindings/profiles/android-arm64-<short_id>.profile.json `
  --so Others/game_binaries/OtherGameLibVersion/Android/<ver>/arm64-v8a/libcocos2dcpp.so `
  --sign-key <profile-signing-key.priv.json> `
  --out-amod dist/ark.profile.android-arm64-<short_id>-1.0.0.amod
```

> CI 回归校验命令（零专有字节，基于合成 AArch64 ELF）：`python tools/upgrade_game_version.py --self-test`。

运行时加载、构建嵌入及签名打包均拒绝带 `review_required` 字段的 Profile。目标版本的 ABI、字段含义和补丁分支仍须以反汇编及实机证据确认。

---

## 2. Step-by-Step 升级流水线

### Step 1：RTTI 全量 Diff 与新增特性扫描

使用 `tools/rtti_dumper/dump_rtti.py` 分别导出同平台 `7.3.1` 基线与新版本二进制的 RTTI 虚表清单。以下 `7.3.1` 示例记录的是从 `6.15.0` 升级时观察到的差异。

1. **核心 RTTI 目标存在性**：`CoreTargetNames` 与 `kVnCommandClasses` 全部存在。
2. **虚表槽位数变化**：对比所有 Profile 追踪类的 `vfunc_count`（如 `7.3.1` 中 `CharacterAbility*` `34 -> 37`、`VNScene` `163 -> 164`、`CourseSelectScene` `184 -> 186`、`SongSelectScene` `193 -> 197`）。
   - 对每个槽位数变化的类，反汇编对比新旧虚表槽位函数，区分 **尾部追加**（旧槽位不变）与 **中间插入**（如 `SongSelectScene` 在 slot 175/180 插入，导致 `188 -> 190`、`189 -> 191`）。
3. **新增场景 / 能力 / 引擎类**：
   - `SpecialScene*` 由 `AnomalyHookService` 动态前缀发现，自动覆盖新增异常场景（如 `7.3.1` `23 -> 30`）。
   - 检查是否引入新模式结果界面、新核心数据结构（如 `7.3.1` 引入 `LifeBarState` 将血条从 `ScoreState` 拆出、引入 `Konzetsu*` 场景及 `spine::*` 骨骼动画）。
4. **音频引擎导出符号**：确认 `libfmodProvider.so` 导出符号表与 `platform_symbols` 一致。

### Step 2：201 符号重定位 + 零碰撞 / 零误匹配审计

1. 按置信度分层重定位所有声明符号（单源声明于 `bindings/arkbind/*.arkbind`，生成至 `bindings/generated/` 并经 `bindings/game/targets.hpp` + `bindings/cocos312/node_abi.hpp` 导出）：
   - 虚表直接锚定（RTTI vtable slot）
   - 精确 / 掩码签名匹配（`>= 16B` 函数体相似度校验）
   - 字符串引用与调用图锚定（例如 5 个 `ResultPanel::build*` 由各自 `ResultScene[155]` 唯一调用点锚定）
2. **必须执行四项防误匹配与防硬编码强检**：
   - **零假碰撞**：基线中不同 RVA 的符号绝不能映射到目标库中的同一 RVA。
   - **短函数调用计数审计**：对 `< 12` 指令的短函数（如 `ui::Text::getString`、`Gfx::node_shader_state`），必须按全局 BL 调用计数核对，防止命中未引用的死代码克隆。
   - **多重继承次虚表 Thunk 校验**。对每个启用的 `GameModelDelegate` thunk，`finalize` 和有本地 ELF 时的 Tier-1 审计会同时检查 `sub x0, x0, #<GameModelDelegateOffset>`、`GameScene` 的 RTTI、次虚表的 `offset_to_top` 与对应槽位的重定位目标。7.3.1c 在 `e89a971` 中登记的旧地址 `0x112e1d4` 调整量是 `0x10`，正确的 `0x18c2590` 来自次虚表槽 1，调整量是 `0x2e8`。
   - **参数寄存器 ABI 与无硬编码检查**：反汇编检查所有 Inline Hook 目标函数的入参寄存器是否新增（如 `7.3.1` `ChartCompile::arctap_position` 新增读取 `x3`，Hook 签名必须透传 `a2, a3` 防止破坏寄存器）；`runtime/` 与 `extensions/` 禁止任何 `host_base_ + 0x...` 或写死的基线门控指令字（所有门控位点必须通过 Profile `code_patches` 描述符维护，包含 `StoryProgress.hide_locked_entries` 与 `ChartCompile.{authored_arctap_gate,scenecontrol_gate,camera_control_gate}`）。
3. **内置字库子集化检查**：检查目标 APK 中 `assets/Fonts/L2-{Semibold,Regular}.ttf` 体积是否被官方大幅子集裁剪（例如 7.3.1c 裁剪至 ~710 KB）；确认内置 `mods_builtin/ark.mod_manager/assets/Fonts/` 完整 SIL OFL CJK 字库及 `ui::Text::setFontName` 系统字体回退均正常工作。
4. **宿主回调与 `Node::onExit` 生命周期检查**：切勿假设 Cocos2d-x `Node::onExit()` 等价于析构（如 `PauseLayer` 在暂停/恢复间可被 `GameScene` 复用）；所有传给宿主的 `std::function` 回调负载必须通过引用计数闭环管理生命周期并经实机暂停/点击/重开验证。

### Step 3：23 项 `data_rvas` 与全量 `struct_offsets` 反汇编审计

1. **23 项 `data_rvas`**：
   - `GameManagerSingletonRva` / `GameManagerGlobalRva`：解码 `GameModel::seek` / `AudioManager::playSfx` 中的 `ADRP + LDR GOT`。
   - `TimingEventVtableRva`：直接取 `LogicTimingEvent` 的 RTTI 虚表地址。
   - `TokenGlobalRva` & `Descriptor{Comma,LParen,RParen,Semicolon}Rva`：解码 `token_expect` / `parse_statement` / `parse_group` / `parse_note` 中的全局引用。
   - `NativeMenuOffsets.*Rva`：解码 `SettingsLayerV2::setupTabs` 返回点及 `AutoCal`/`PerfVisual` 索引指令字 RVA（并确认编码仍为 `MOV W1, #imm` / `LDR X0, [X19, #imm]`）。
   - `OnlineIsolationSignatures.ResultUploadCheckReturnRvas.*`：枚举 `ScorePolicy::online_eligible` 的**全部调用者**，确认所有 `GameResultScene[155]` 返回点一一对应，并审计任何新增调用者是否涉及官方分数上报。
2. **全量 `struct_offsets`**：
   - 对比关键函数（`GameScene::ctor/init/relaunch/finish`、`TrackLayer::create/init`、`ScoreState::registerJudge/registerMiss`、`LifeBarState::init`、`LogicArcNote::create`、`Game::handleTouchMove`、`InputPipeline::continuous_update`、`VisualControlHandler::applyCamera/applySceneControl`、`NormalGameResultScene[155]`、`SongSelectScene[172]`、`SongSelectionCell::setSong/onFavoriteClick`、`SongListLayer::updateSongList`、`VNScene[162]`、`PauseLayer[197]`）中的所有 `[Xn, #imm]` 内存访问偏移。
   - 如发生结构体拆分（例如 `7.3.1` `ScoreState` HP 迁至 `LifeBarState`），在 `bindings/game/views/` 的 Typed Native View 层封装版本兼容访问，**保持所有上层 `runtime/` 模块与 Lua/C-ABI API 零改动**。

### Step 4：生成 Profile、更新跨版本重定位种子与非专有事实快照

1. 写入 `bindings/profiles/android-arm64-<build_id[:8]>.profile.json`。16 字节序言直接从目标 `.so` 读取，审核完成后运行 `python -B tools/migrate_binding_profile_v3.py --in-place <profile.json>`。
2. 验证全部内联 Hook 目标满足 `>= 16B` 安全序言（前 3 条指令无 `RET`/`B`/`BR`）并通过 `Arm64TrampolineBuilder::build`。
3. 校验 `relocation` 种子在基线与新版本二进制上均唯一命中。
4. 生成非专有事实快照：
   ```powershell
   python tools/gen_binding_facts_snapshot.py --generate `
     --profile bindings/profiles/android-arm64-<short_id>.profile.json `
     --so Others/game_binaries/OtherGameLibVersion/Android/<ver>/arm64-v8a/libcocos2dcpp.so
   ```
5. 全量校验（CI 无 `.so` 模式下同样 100% 运行）：
   ```powershell
   python tools/gen_binding_profile.py --check
   python tools/gen_binding_facts_snapshot.py --check-all --verify-local-sos
   python tools/gen_binding_facts_snapshot.py --self-test
   ```

### Step 5：CMake 自动打包与双层回归验证

`CMakeLists.txt` 会自动扫描 `bindings/profiles/*.profile.json` 并通过 `tools/gen_binding_profile.py --pack-header` 打包进 `default_binding_profiles.hpp`；`BindingProfileLoader` 启动时按 `(platform, arch, build_id)` 自动匹配，并通过 `has_verified_game_profile()` 启用已验证布局（对 `unmatched` 与 `relocated` 保持严格 fail-closed）。

提交前必须全部通过：
1. **Tier-1**：`python tools/audit_sdk_static.py --require-so`（0 failures）及全部工具自测。
2. **Tier-2**：`host-win64`、`host-win64-kernel`、`android-arm64`（含 `verify-loader` 与全部 `verify-extension`）、`android-arm64-kernel` 全量构建与 CTest 100% 通过（0 warnings, 0 skips）。

### Step 6：免重发加载器——通过 `.amod` 签名仓库热分发 Profile（M9.7）

当仅涉及新版本 Build-ID 偏移/符号更新而无需改动加载器 C++ 视图逻辑时，可直接发布签名 `package_type: "profile"` `.amod` 包并写入社区仓库索引（严禁使用 `*.lowiro.com` 域名），详见 [`docs/AMOD_PACKAGE_SPEC.md`](AMOD_PACKAGE_SPEC.md)：

```powershell
python tools/amod_packager.py pack-profile `
  --profile bindings/profiles/android-arm64-<short_id>.profile.json `
  --facts bindings/profiles/android-arm64-<short_id>.facts.json `
  --version 1.0.0 --loader-api "^1.0.0" `
  --key <profile-signing-key.priv.json> `
  --out dist/ark.profile.android-arm64-<short_id>-1.0.0.amod
```

客户端通过 `ark.manager.install_profile(path)`（或直接导入 `.amod` 归档）完成 Ed25519、SHA-256 与 Schema v2/v3 目标一致性核验并原子写入 `<profiles_dir>/<profile_id>.profile.json`。重启后以已验证布局（`verified_layout = true`）恢复相应能力。

### ArkBind 绑定声明

在 `bindings/arkbind/{cocos312,gameplay,ui_game,systems}.arkbind` 中维护布局、原生视图字段、反射访问级别和 AOT 位点。运行 `python -B tools/arkbind_codegen.py` 更新 C++ 布局和视图、反射描述以及双端打包清单。然后运行 `python -B tools/migrate_binding_profile_v3.py --in-place` 同步五份内置 Profile 的元数据。Schema v2 外部 Profile 可继续加载。

`layout` 将 C++ 字段与 Profile 键关联，`view` 生成沿用 `NativeViewBase` 内存访问的类型化访问器，`class` 声明 RTTI、虚槽签名、继承链和字段访问级别。Schema v3 只补充可从当前声明和已审核布局推导出的信息。已有符号、虚槽、偏移、数据 RVA 与门控条目仍来自各目标二进制的 Profile。
