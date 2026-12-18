# Arcaea 版本升级流程

当 Arcaea 发布新版本（Android `libcocos2dcpp.so` 产生新的 GNU Build-ID，或 iOS `Arc-mobile` 产生新的 Mach-O `LC_UUID`）时，可以通过仓库中的 `analyze → 人工反汇编复核 → finalize` 流程协助迁移 `BindingProfile`（`tools/rtti_dumper/` 与 `tools/upgrade_game_version.py` 均已自动识别 ELF64 与 Mach-O ARM64 二进制）。

::: danger 合规与安全提示
1. 切勿将专有游戏二进制（`libcocos2dcpp.so`、`Arc-mobile`、`*.apk`、`*.ipa`）提交到 Git 仓库（本地请放在已忽略的 `Others/game_binaries/`）。
2. 提交至 `bindings/profiles/*.facts.json` 的事实快照不包含原始机器码或反汇编指令，仅保留结构计数、RTTI 类名、虚表槽位数与单向 SHA-256 摘要。
3. 每次升级都需要复核 `GameResultScene` 子类、`ResultPanel::build*`、`ScorePolicy::online_eligible` 与 `ResultData::not_saved`，避免新增模式绕过 `OnlineSyncIsolator`。
4. 迁移 iOS 时，请选用与参照二进制 UUID 一致的 `ios-arm64-*.profile.json` 作为 `--base-profile`。`7.3.1` 的 `ios-arm64-e0598f23` 启用 5 项 AOT 门控补丁。仅支持 VTable 的旧档案保持 `code_patches` 为 `disabled: true`。
:::

---

## 一、半自动迁移脚本 (`tools/upgrade_game_version.py`)

当前开发基线为 `7.3.1`。请核对参照文件与同平台绑定档案中的完整标识。

| 平台 | 参照文件 | 标识 |
| --- | --- | --- |
| Android 国际服 | `Others/game_binaries/baseline/libcocos2dcpp.so` | GNU Build-ID `831159a0f34cdb35295c9c190968ac75686ed23c` |
| iOS | `Others/game_binaries/OtherGameLibVersion/iOS/7.3.1/Arc-mobile` | LC_UUID `e0598f23b9ad36739b2f86feeeea682a` |

### Step 1：运行 `analyze` 生成草稿与待复核清单

```powershell
python tools/upgrade_game_version.py analyze `
  --old-so Others/game_binaries/baseline/libcocos2dcpp.so `
  --new-so Others/game_binaries/OtherGameLibVersion/Android/<ver>/arm64-v8a/libcocos2dcpp.so `
  --base-profile bindings/profiles/android-arm64-831159a0.profile.json `
  --game-version <ver> `
  --out-dir build/upgrade_<ver>
```

脚本会产出 `MIGRATION_REPORT.md` 与草稿 Profile，主要步骤包括：
- **RTTI Diff**：对比新旧版本的类与虚表槽位数变化。
- **`.eh_frame` 函数边界与重定位 2.0 联合评分**。结合规范化 ARM64 控制流、RTTI 继承图、虚表邻居、调用图、动态符号、字符串及浮点引用重定位命名符号；出现多个合格候选时自动保持 `disabled: true` 并在报告中记录 `disabled_reason`，无法唯一确认的条目写入 `review_required` 清单等待人工核实。打包阶段亦可直接传 `--auto-adapt` 自动产出并捆绑保守适配 Profile。
- **虚表槽与结构体偏移推导**：沿对齐方法比对旧/新指令偏移差，出现冲突时拒收并要求人工确认。
- **`code_patches` 检查与模块绑定预检**：检查各模块及扩展所需的绑定键状态。

### Step 2：人工反汇编复核未决项

使用仓库中的辅助脚本核实 `MIGRATION_REPORT.md` 里标注为 `review_required` 的条目：

```powershell
# 查看指定类虚表及槽位 RVA
python tools/rtti_dumper/inspect_slots.py <target_libcocos2dcpp.so> vtable GameScene

# 反汇编指定 RVA
python tools/rtti_dumper/inspect_slots.py <target_libcocos2dcpp.so> disasm 0x123456 --len 240

# 搜索字符串交叉引用
python tools/rtti_dumper/disasm_vtable.py <target_libcocos2dcpp.so> xref "songs/songlist" --exact
```

重点检查项：
1. **符号唯一性**：确认不同语义的符号未碰撞到同一新 RVA。
2. **多继承次虚表 Thunk**：确认 `GameModelDelegate::onNoteJudged` 等次虚表 thunk 偏移与目标类一致。
3. **内联 Hook ABI**：确认新版本函数参数寄存器未变化，避免跳板签名不匹配。
4. **字体资源变化**：检查新 APK 内置字体是否裁剪变化，确认 Mod 管理器界面文字正常显示。

### Step 3：运行 `finalize` 生成事实快照并跑检查

核对完毕、移除 `review_required` 并保存为 `bindings/profiles/android-arm64-<short_id>.profile.json` 后：

```powershell
python tools/upgrade_game_version.py finalize `
  --profile bindings/profiles/android-arm64-<short_id>.profile.json `
  --so Others/game_binaries/OtherGameLibVersion/Android/<ver>/arm64-v8a/libcocos2dcpp.so

# 若从 Schema v2 升级或变更了 bindings/arkbind/*.arkbind，同步生成并迁移 Schema v3 元数据
python tools/arkbind_codegen.py
python tools/migrate_binding_profile_v3.py --in-place bindings/profiles/android-arm64-<short_id>.profile.json

python tools/gen_repo_stats.py
python tools/audit_sdk_static.py --require-so
python tools/check_generated_artifacts.py
```

### Step 4：Android AOT 静态桥接校验与真机验证

在 APK 打包阶段，可通过 `--aot-bridge auto`（或设 `on` 强制校验、`off` 生成传统 APK）为命中已核验或 `--auto-adapt` 生成的 Profile 注入共享 ABI v2 的 Android ELF AOT 静态桥接段：

```powershell
python tools/patcher/ark_patcher.py patch `
  --apk <input.apk> `
  --loader build/android-arm64/libarkloader.so `
  --aot-bridge auto `
  --out build/out-patched.apk `
  --keystore <debug.keystore> --alias androiddebugkey --pass android

# 校验新增 RX/RW PT_LOAD 段的对齐为 0x4000 且程序头表位于可加载段内
llvm-readelf -l <patched_libcocos2dcpp.so>
```

运行 `ctest --preset host-win64`、`cmake --build --preset android-arm64` 及真机测试脚本 `tools/run_device_sdk_suite.py`，在 Android 日志与 SDK 桥接状态（`get_aot_bridge_status()`）中确认已识别 Build-ID 与桥接位点计数，再验证设置菜单、谱面载入、扩展模块和离线 `NOT SAVED` 隔离均正常。
