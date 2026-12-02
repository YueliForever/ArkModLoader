# Arcaea 版本升级流程

当 Arcaea 发布新版本（Android `libcocos2dcpp.so` 产生新的 GNU Build-ID，或 iOS `Arc-mobile` 产生新的 Mach-O `LC_UUID`）时，可以通过仓库中的 `analyze → 人工反汇编复核 → finalize` 流程协助迁移 `BindingProfile`（`tools/rtti_dumper/` 与 `tools/upgrade_game_version.py` 均已自动识别 ELF64 与 Mach-O ARM64 二进制）。

::: danger 合规与安全提示
1. 切勿将专有游戏二进制（`libcocos2dcpp.so`、`Arc-mobile`、`*.apk`、`*.ipa`）提交到 Git 仓库（本地请放在已忽略的 `Others/game_binaries/`）。
2. 提交至 `bindings/profiles/*.facts.json` 的事实快照不包含原始机器码或反汇编指令，仅保留结构计数、RTTI 类名、虚表槽位数与单向 SHA-256 摘要。
3. 每次升级都需要复核 `GameResultScene` 子类、`ResultPanel::build*`、`ScorePolicy::online_eligible` 与 `ResultData::not_saved`，避免新增模式绕过 `OnlineSyncIsolator`。
4. **iOS 迁移提示**：iOS 新版本之间请以已有 `ios-arm64-*.profile.json` 作为 `--base-profile`（`Mach-O -> Mach-O` 同编译器 ABI 指纹重定位率极高），并保持免越狱 `code_patches` 为 `disabled: true`。
:::

---

## 一、半自动迁移脚本 (`tools/upgrade_game_version.py`)

### Step 1：运行 `analyze` 生成草稿与待复核清单

```powershell
python tools/upgrade_game_version.py analyze `
  --old-so Others/game_binaries/baseline/libcocos2dcpp.so `
  --new-so Others/game_binaries/OtherGameLibVersion/Android/<ver>/arm64-v8a/libcocos2dcpp.so `
  --base-profile bindings/profiles/android-arm64-74c3213a.profile.json `
  --game-version <ver> `
  --out-dir build/upgrade_<ver>
```

脚本会产出 `MIGRATION_REPORT.md` 与草稿 Profile，主要步骤包括：
- **RTTI Diff**：对比新旧版本的类与虚表槽位数变化。
- **`.eh_frame` 函数边界与指纹重定位**。结合指令指纹、调用图、动态符号、字符串引用与虚表槽重定位命名符号。无法唯一确认的条目会写入 `review_required` 清单，等待人工核实。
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

python tools/gen_repo_stats.py
python tools/audit_sdk_static.py --require-so
python tools/check_generated_artifacts.py
```

### Step 4：宿主机测试与真机验证

运行 `ctest --preset host-win64`、`cmake --build --preset android-arm64` 及真机测试脚本 `tools/run_device_sdk_suite.py`，在目标设备上确认冷启动、菜单、打歌暂停/恢复、扩展模块和离线 `NOT SAVED` 隔离均正常。
