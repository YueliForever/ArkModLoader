#!/usr/bin/env python3
"""
ArkModLoader Standardized 3-Tier SDK Repair & Verification Runner.

Runs the full quality gate in one command:
  Tier 1: Fast Static & Binary ABI Audit (`tools/audit_sdk_static.py --require-so`)
  Tier 2: Host C++ Build + Regression/Audit CTest + Android arm64-v8a Build + Loader ELF Gate
  Tier 3: (Optional, with `--device <serial>`) Automated On-Device Self-Test Harness
          using `tests/fixtures/sdk_self_test_mod` on real ARM64 hardware, with guaranteed
          backup/restore of user `mods_state.dat` and `settings.cfg`.

Usage examples:
  # Tier 1 + Tier 2 only (offline PC gate):
  python tools/run_device_sdk_suite.py

  # Full 3-tier verification on connected ARM64 device:
  python tools/run_device_sdk_suite.py --device 53c263a7

  # Fast Tier-3-only re-run after deploying APK:
  python tools/run_device_sdk_suite.py --skip-tier1 --skip-tier2 --device 53c263a7
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_PACKAGE = "moe.zkd.arc"
DEFAULT_ACTIVITY = "low.moe.AppActivity"
SELF_TEST_MOD_ID = "ark.sdk_self_test"
SELF_TEST_MOD_SRC = REPO_ROOT / "tests" / "fixtures" / "sdk_self_test_mod"

CRASH_PATTERNS = [
    re.compile(r"FATAL EXCEPTION", re.IGNORECASE),
    re.compile(r"Fatal signal \d+", re.IGNORECASE),
    re.compile(r"\bSIGSEGV\b|\bSIGABRT\b|\bSIGBUS\b|\bSIGILL\b"),
    re.compile(r"TOMBSTONE|Build fingerprint:.*backtrace:", re.IGNORECASE),
    re.compile(r"ArkLoader.*(Script execution failed|callback error|watchdog)", re.IGNORECASE),
    re.compile(r"LuaHost.*(Script execution failed|Script load failed|callback error|watchdog)", re.IGNORECASE),
]


def find_adb(explicit: Optional[str]) -> str:
    if explicit:
        return explicit
    candidates = [
        shutil.which("adb"),
        r"D:\WorkingTable\AndroidSDK\Sdk\platform-tools\adb.exe",
        os.path.join(os.environ.get("ANDROID_HOME", ""), "platform-tools", "adb.exe"),
        os.path.join(os.environ.get("ANDROID_SDK_ROOT", ""), "platform-tools", "adb.exe"),
    ]
    for c in candidates:
        if c and Path(c).exists():
            return str(c)
    return "adb"


def find_cmake_bin() -> Optional[str]:
    if shutil.which("cmake"):
        return None
    for candidate in [
        r"D:\WorkingTable\AndroidSDK\Sdk\cmake\3.22.1\bin",
        os.path.join(os.environ.get("ANDROID_HOME", ""), "cmake", "3.22.1", "bin"),
    ]:
        if candidate and Path(candidate).exists():
            return candidate
    return None


def make_build_env() -> Dict[str, str]:
    env = os.environ.copy()
    cmake_dir = find_cmake_bin()
    if cmake_dir:
        env["PATH"] = cmake_dir + os.pathsep + env.get("PATH", "")
    return env


def run_step(title: str, cmd: List[str], env: Optional[Dict[str, str]] = None,
             cwd: Path = REPO_ROOT, check: bool = True) -> subprocess.CompletedProcess:
    print(f"\n==> [{title}] {' '.join(cmd)}")
    proc = subprocess.run(cmd, cwd=str(cwd), env=env, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          encoding="utf-8", errors="replace")
    if proc.stdout:
        print(proc.stdout.rstrip())
    if check and proc.returncode != 0:
        raise RuntimeError(f"Step '{title}' failed with exit code {proc.returncode}")
    return proc


def run_tier1(require_so: bool) -> bool:
    cmd = [sys.executable, str(REPO_ROOT / "tools" / "audit_sdk_static.py")]
    if require_so:
        cmd.append("--require-so")
    proc = run_step("Tier 1: Static & Binary ABI Audit", cmd, check=False)
    return proc.returncode == 0


def run_tier2(skip_android: bool) -> bool:
    env = make_build_env()
    cmake_dir = find_cmake_bin()
    cmake_exe = str(Path(cmake_dir) / ("cmake.exe" if os.name == "nt" else "cmake")) if cmake_dir else "cmake"
    ctest_exe = str(Path(cmake_dir) / ("ctest.exe" if os.name == "nt" else "ctest")) if cmake_dir else "ctest"
    win_build = REPO_ROOT / "build" / "host-win64"
    android_build = REPO_ROOT / "build" / "android-arm64"

    if not win_build.exists():
        print(f"[FAIL] Windows build dir missing: {win_build}")
        return False

    p_win = run_step("Tier 2a: Build Windows host-win64 (Release)",
                     [cmake_exe, "--build", str(win_build), "--config", "Release", "-j", "8"],
                     env=env, check=False)
    if p_win.returncode != 0:
        return False

    p_test = run_step("Tier 2b: Host CTest Regression & Audit Suite",
                      [ctest_exe, "--test-dir", str(win_build), "-C", "Release", "--output-on-failure"],
                      env=env, check=False)
    if p_test.returncode != 0:
        return False

    if not skip_android:
        if not android_build.exists():
            print(f"[FAIL] Android build dir missing: {android_build}")
            return False
        p_and = run_step("Tier 2c: Build Android arm64-v8a libarkloader.so",
                         [cmake_exe, "--build", str(android_build), "-j", "8"],
                         env=env, check=False)
        if p_and.returncode != 0:
            return False

        loader_so = android_build / "libarkloader.so"
        p_elf = run_step("Tier 2d: Verify Loader ELF Symbol Hygiene",
                         [sys.executable, str(REPO_ROOT / "tools" / "patcher" / "ark_patcher.py"),
                          "verify-loader", str(loader_so)],
                         env=env, check=False)
        if p_elf.returncode != 0:
            return False

    return True


def adb_cmd(adb: str, device: str, *args: str, check: bool = True) -> subprocess.CompletedProcess:
    cmd = [adb, "-s", device, *args]
    proc = subprocess.run(cmd, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          encoding="utf-8", errors="replace")
    if check and proc.returncode != 0:
        raise RuntimeError(f"adb command failed ({proc.returncode}): {' '.join(cmd)}\n{proc.stdout}")
    return proc


def adb_push_file(adb: str, device: str, local_path: str, remote_path: str) -> None:
    proc = adb_cmd(adb, device, "push", local_path, remote_path, check=False)
    if proc.returncode == 0:
        return
    # Fallback for emulators where /sdcard/Android/data/<pkg>/ rejects non-root fchown
    tmp_remote = "/data/local/tmp/_ark_tier3_push.tmp"
    adb_cmd(adb, device, "push", local_path, tmp_remote)
    adb_cmd(adb, device, "shell",
            f"su -c 'cp {tmp_remote} {remote_path} && chmod 666 {remote_path} && rm -f {tmp_remote}'")


def get_screen_size(adb: str, device: str) -> Tuple[int, int]:
    proc = adb_cmd(adb, device, "shell", "wm", "size", check=False)
    m = re.search(r"(\d+)x(\d+)", proc.stdout or "")
    if not m:
        return (2880, 1800)
    w, h = int(m.group(1)), int(m.group(2))
    # Landscape game: ensure width >= height
    return (max(w, h), min(w, h))


def parse_selftest_logs(log_text: str, app_pids: Optional[set] = None,
                        package: str = DEFAULT_PACKAGE) -> Dict:
    cases: List[Dict] = []
    phases_done: Dict[str, Tuple[int, int]] = {}
    crashes: List[str] = []

    known_pids = set(app_pids or ())
    pid_re = re.compile(r"^\d{2}-\d{2}\s+\d{2}:\d{2}:\d{2}\.\d+\s+(\d+)\s+\d+\s+")
    lines = log_text.splitlines()
    pid_tokens = tuple(dict.fromkeys(("ArkModLoader", package, DEFAULT_ACTIVITY)))
    for line in lines:
        if any(tok in line for tok in pid_tokens):
            m = pid_re.match(line)
            if m:
                known_pids.add(m.group(1))

    app_tokens = tuple(dict.fromkeys(("ArkModLoader", "ArkLoader", package, "low.moe", "libcocos2dcpp", "libarkloader")))
    ctx_tokens = tuple(dict.fromkeys((package, "low.moe", "libarkloader", "libcocos2dcpp")))

    for i, line in enumerate(lines):
        idx = line.find("ARK_SDK_TEST|")
        if idx != -1:
            parts = line[idx:].strip().split("|")
            if len(parts) >= 4:
                kind = parts[1]
                if kind in ("PASS", "FAIL") and len(parts) >= 5:
                    cases.append({
                        "status": kind,
                        "phase": parts[2],
                        "name": parts[3],
                        "detail": "|".join(parts[4:]),
                    })
                elif kind == "PHASE_DONE" and len(parts) >= 5:
                    phase = parts[2]
                    pm = re.search(r"passed=(\d+)", parts[3])
                    fm = re.search(r"failed=(\d+)", parts[4])
                    phases_done[phase] = (int(pm.group(1)) if pm else 0,
                                          int(fm.group(1)) if fm else 0)
            continue

        # Ignore benign messages from our own test output or expected negative tests
        if "ARK_SDK_TEST" in line:
            continue
        for pat in CRASH_PATTERNS:
            if pat.search(line):
                m = pid_re.match(line)
                line_pid = m.group(1) if m else ""
                is_app_pid = bool(line_pid and line_pid in known_pids)
                is_app_tok = any(tok in line for tok in app_tokens)
                # For generic AndroidRuntime/DEBUG lines, verify next line mentions our package or matches our PID
                if not is_app_pid and not is_app_tok and ("AndroidRuntime" in line or "DEBUG" in line):
                    ctx = "\n".join(lines[i:i + 4])
                    is_app_tok = any(tok in ctx for tok in ctx_tokens)
                if is_app_pid or is_app_tok:
                    crashes.append(line.strip())
                break

    return {
        "cases": cases,
        "phases_done": phases_done,
        "crashes": crashes,
    }


def run_tier3(adb: str, device: str, package: str, activity: str,
              isolated: bool, include_gameplay: bool, timeout_sec: float,
              report_path: Optional[Path]) -> bool:
    print(f"\n==> [Tier 3: On-Device Real ARM64 SDK Self-Test] device={device} pkg={package}")

    state = adb_cmd(adb, device, "get-state", check=False)
    if state.returncode != 0 or "device" not in (state.stdout or ""):
        print(f"[FAIL] ADB device '{device}' not ready: {state.stdout.strip()}")
        return False

    base_dir = f"/sdcard/Android/data/{package}/files/arkmodloader"
    remote_mod_dir = f"{base_dir}/mods/{SELF_TEST_MOD_ID}"
    remote_state = f"{base_dir}/mods_state.dat"
    remote_settings = f"{base_dir}/settings.cfg"
    remote_mod_data = f"{base_dir}/mod_data/{SELF_TEST_MOD_ID}.dat"

    if not (SELF_TEST_MOD_SRC / "mod.json").exists() or not (SELF_TEST_MOD_SRC / "main.lua").exists():
        print(f"[FAIL] Self-test mod missing at {SELF_TEST_MOD_SRC}")
        return False

    tmp_dir = Path(tempfile.mkdtemp(prefix="ark_tier3_backup_"))
    backup_state = tmp_dir / "mods_state.dat"
    backup_settings = tmp_dir / "settings.cfg"
    had_state = False
    had_settings = False

    try:
        # 1. Backup user device configuration
        adb_cmd(adb, device, "shell", "mkdir", "-p", f"{base_dir}/mods", f"{base_dir}/mod_data")
        if adb_cmd(adb, device, "pull", remote_state, str(backup_state), check=False).returncode == 0 and backup_state.exists():
            had_state = True
            print(f"  Backed up {remote_state} ({backup_state.stat().st_size} bytes)")
        if adb_cmd(adb, device, "pull", remote_settings, str(backup_settings), check=False).returncode == 0 and backup_settings.exists():
            had_settings = True
            print(f"  Backed up {remote_settings} ({backup_settings.stat().st_size} bytes)")

        # 2. Deploy ark.sdk_self_test (handle root-owned/750 mods/ on emulators gracefully)
        adb_cmd(adb, device, "shell", "rm", "-rf", remote_mod_dir, check=False)
        adb_cmd(adb, device, "shell", f"su -c 'rm -rf {remote_mod_dir} {remote_mod_data}'", check=False)
        mk = adb_cmd(adb, device, "shell", "mkdir", "-p", remote_mod_dir, check=False)
        if mk.returncode != 0:
            adb_cmd(adb, device, "shell",
                    f"su -c 'mkdir -p {remote_mod_dir} && chmod 777 {base_dir}/mods {remote_mod_dir}'")
        adb_push_file(adb, device, str(SELF_TEST_MOD_SRC / "mod.json"), f"{remote_mod_dir}/mod.json")
        if include_gameplay:
            patched_lua = tmp_dir / "main.lua"
            src_lua = (SELF_TEST_MOD_SRC / "main.lua").read_text(encoding="utf-8")
            patched_lua.write_text(
                src_lua.replace("local AUTO_LAUNCH_GAMEPLAY = false", "local AUTO_LAUNCH_GAMEPLAY = true", 1),
                encoding="utf-8", newline="\n")
            adb_push_file(adb, device, str(patched_lua), f"{remote_mod_dir}/main.lua")
        else:
            adb_push_file(adb, device, str(SELF_TEST_MOD_SRC / "main.lua"), f"{remote_mod_dir}/main.lua")
        adb_cmd(adb, device, "shell", "chmod", "-R", "777", remote_mod_dir, check=False)

        # 3. Write temporary mods_state.dat enabling ark.sdk_self_test
        temp_state = tmp_dir / "mods_state_test.dat"
        state_map: Dict[str, str] = {}
        if had_state:
            for raw in backup_state.read_text(encoding="utf-8", errors="ignore").splitlines():
                if "=" not in raw:
                    continue
                k, v = raw.split("=", 1)
                k, v = k.strip(), v.strip()
                if k:
                    state_map[k] = v

        if isolated:
            # Discover every installed mod ID on device so isolated runs test pure SDK without 3rd-party mods
            ls_proc = adb_cmd(adb, device, "shell", "ls", "-1", f"{base_dir}/mods", check=False)
            for dname in (ls_proc.stdout or "").splitlines():
                dname = dname.strip()
                if not dname or dname in (SELF_TEST_MOD_ID, "ark.mod_manager"):
                    continue
                state_map[dname] = "0"
                # Also read mod.json "id" in case folder name differs from manifest id
                mj = adb_cmd(adb, device, "shell", "cat", f"{base_dir}/mods/{dname}/mod.json", check=False)
                m = re.search(r'"id"\s*:\s*"([^"]+)"', mj.stdout or "")
                if m and m.group(1) not in (SELF_TEST_MOD_ID, "ark.mod_manager"):
                    state_map[m.group(1)] = "0"
            for k in list(state_map.keys()):
                if k not in (SELF_TEST_MOD_ID, "ark.mod_manager"):
                    state_map[k] = "0"
            state_map["ark.mod_manager"] = "1"

        state_map[SELF_TEST_MOD_ID] = "1"
        lines = [f"{k}={v}" for k, v in sorted(state_map.items())]
        temp_state.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
        adb_push_file(adb, device, str(temp_state), remote_state)
        adb_cmd(adb, device, "shell", "chmod", "666", remote_state, check=False)

        # 4. Stop app, clear logcat, wake screen & launch
        adb_cmd(adb, device, "shell", "am", "force-stop", package)
        time.sleep(0.5)
        adb_cmd(adb, device, "logcat", "-c")
        adb_cmd(adb, device, "shell", "input", "keyevent", "KEYCODE_WAKEUP", check=False)
        adb_cmd(adb, device, "shell", "am", "start", "-n", f"{package}/{activity}")
        print(f"  Launched {package}/{activity}, waiting for boot + gl_ready + main_menu...")

        w, h = get_screen_size(adb, device)
        required_phases = {"boot", "gl_ready", "main_menu"}
        if include_gameplay:
            required_phases.update({"song_select", "gameplay", "practice_native", "practice_return"})

        deadline = time.monotonic() + timeout_sec
        gl_ready_seen_at: Optional[float] = None
        last_start_tap_at: float = 0.0
        start_tap_attempts = 0
        main_menu_seen_at: Optional[float] = None
        last_play_tap_at: float = 0.0
        play_tap_attempts = 0
        tapped_start_song = False
        parsed: Dict = {"cases": [], "phases_done": {}, "crashes": []}
        full_log = ""

        while time.monotonic() < deadline:
            time.sleep(1.5)
            dump = adb_cmd(adb, device, "logcat", "-d", check=False)
            full_log = dump.stdout or ""
            parsed = parse_selftest_logs(full_log, package=package)
            done = set(parsed["phases_done"].keys())

            if parsed["crashes"]:
                print(f"  [!] Detected crash signature after phases={sorted(done)}; stopping early.")
                break

            if required_phases.issubset(done):
                print(f"  All required phases completed: {sorted(done)}")
                break

            # Advance past StartScene ("Touch to Start") when GL is ready and MainMenu has not appeared yet
            if "gl_ready" in done and "main_menu" not in done:
                now = time.monotonic()
                if gl_ready_seen_at is None:
                    gl_ready_seen_at = now
                if (now - gl_ready_seen_at) >= 4.0 and (now - last_start_tap_at) >= 3.5 and start_tap_attempts < 5:
                    sx, sy = w // 2, h // 2
                    start_tap_attempts += 1
                    last_start_tap_at = now
                    print(f"  [AutoNav] StartScene -> tap ({sx}, {sy}) [attempt {start_tap_attempts}]")
                    adb_cmd(adb, device, "shell", "input", "tap", str(sx), str(sy), check=False)

            # Automated UI traversal when --include-gameplay is requested
            if include_gameplay and "main_menu" in done and "song_select" not in done:
                now = time.monotonic()
                if main_menu_seen_at is None:
                    main_menu_seen_at = now
                if (now - main_menu_seen_at) >= 2.5 and (now - last_play_tap_at) >= 3.5 and play_tap_attempts < 4:
                    # Tap "Music Play / 开始游戏" on MainMenuScene (~28% X, ~32% Y) -> enters SongSelectScene directly
                    px, py = int(w * 0.28), int(h * 0.32)
                    play_tap_attempts += 1
                    last_play_tap_at = now
                    print(f"  [AutoNav] MainMenu -> Music Play ({px}, {py}) [attempt {play_tap_attempts}]")
                    adb_cmd(adb, device, "shell", "input", "tap", str(px), str(py), check=False)

            if include_gameplay and "song_select" in done and "gameplay" not in done and not tapped_start_song:
                # ark.sdk_self_test auto-invokes ark.play.launch("sayonarahatsukoi", 0) after 2.0s
                print("  [AutoNav] SongSelect reached; waiting for ark.play.launch() -> GameScene...")
                tapped_start_song = True

        # Print structured results
        print("\n=== Tier-3 On-Device SDK Self-Test Report ===")
        for c in parsed["cases"]:
            tag = "PASS" if c["status"] == "PASS" else "FAIL"
            print(f"  [{tag}] {c['phase']}.{c['name']} -- {c['detail']}")

        total_pass = sum(1 for c in parsed["cases"] if c["status"] == "PASS")
        total_fail = sum(1 for c in parsed["cases"] if c["status"] == "FAIL")
        missing_phases = sorted(required_phases - set(parsed["phases_done"].keys()))

        print(f"\nPhases completed: {sorted(parsed['phases_done'].keys())}")
        if missing_phases:
            print(f"[FAIL] Missing required phases: {missing_phases}")
        if parsed["crashes"]:
            print(f"[FAIL] Crash / error signatures detected ({len(parsed['crashes'])}):")
            for line in parsed["crashes"][:12]:
                print(f"    {line}")

        print(f"Summary: {total_pass} passed, {total_fail} failed, {len(parsed['crashes'])} crash/error lines")

        if report_path:
            report_path.parent.mkdir(parents=True, exist_ok=True)
            report_path.write_text(json.dumps({
                "device": device,
                "package": package,
                "required_phases": sorted(required_phases),
                "missing_phases": missing_phases,
                "phases_done": parsed["phases_done"],
                "cases": parsed["cases"],
                "crashes": parsed["crashes"],
                "total_pass": total_pass,
                "total_fail": total_fail,
            }, indent=2, ensure_ascii=False), encoding="utf-8")
            print(f"Saved JSON report to {report_path}")

        return (total_pass > 0 and total_fail == 0 and not missing_phases and not parsed["crashes"])

    finally:
        print("\n==> [Tier 3 Cleanup] Restoring device state & removing ark.sdk_self_test...")
        adb_cmd(adb, device, "shell", "am", "force-stop", package, check=False)
        adb_cmd(adb, device, "shell", "rm", "-rf", remote_mod_dir, check=False)
        adb_cmd(adb, device, "shell", f"su -c 'rm -rf {remote_mod_dir} {remote_mod_data}'", check=False)
        if had_state:
            adb_push_file(adb, device, str(backup_state), remote_state)
        if had_settings:
            adb_push_file(adb, device, str(backup_settings), remote_settings)
        shutil.rmtree(tmp_dir, ignore_errors=True)
        print("  Device state restored cleanly.")


def main() -> int:
    ap = argparse.ArgumentParser(description="ArkModLoader 3-Tier SDK Verification Suite")
    ap.add_argument("--skip-tier1", action="store_true", help="Skip Tier-1 static/ABI audit")
    ap.add_argument("--skip-tier2", action="store_true", help="Skip Tier-2 C++ builds & CTest")
    ap.add_argument("--skip-android", action="store_true", help="Skip Android arm64-v8a build inside Tier-2")
    ap.add_argument("--no-require-so", action="store_true", help="Allow Tier-1 without baseline libcocos2dcpp.so")
    ap.add_argument("--device", default="", help="ADB device serial to run Tier-3 on-device self-test")
    ap.add_argument("--adb", default="", help="Explicit path to adb executable")
    ap.add_argument("--package", default=DEFAULT_PACKAGE, help=f"Target package (default: {DEFAULT_PACKAGE})")
    ap.add_argument("--activity", default=DEFAULT_ACTIVITY, help=f"Target activity (default: {DEFAULT_ACTIVITY})")
    ap.add_argument("--keep-user-mods", action="store_true",
                    help="Keep user's existing mods enabled alongside ark.sdk_self_test during Tier-3")
    ap.add_argument("--include-gameplay", action="store_true",
                    help="Also auto-navigate MainMenu -> SongSelect -> GameScene to verify gameplay phase")
    ap.add_argument("--timeout", type=float, default=45.0, help="Tier-3 logcat wait timeout in seconds")
    ap.add_argument("--report", default="", help="Optional path to write Tier-3 JSON report")
    args = ap.parse_args()

    overall_ok = True
    if not args.skip_tier1:
        if not run_tier1(require_so=not args.no_require_so):
            print("\n[FAIL] Tier 1 failed.")
            return 1

    if not args.skip_tier2:
        if not run_tier2(skip_android=args.skip_android):
            print("\n[FAIL] Tier 2 failed.")
            return 1

    if args.device:
        adb = find_adb(args.adb or None)
        report_p = Path(args.report) if args.report else None
        ok3 = run_tier3(
            adb=adb,
            device=args.device,
            package=args.package,
            activity=args.activity,
            isolated=not args.keep_user_mods,
            include_gameplay=args.include_gameplay,
            timeout_sec=args.timeout,
            report_path=report_p,
        )
        if not ok3:
            overall_ok = False

    if overall_ok:
        print("\n[PASS] All requested ArkModLoader verification tiers succeeded.")
        return 0
    print("\n[FAIL] Verification failed.")
    return 1


if __name__ == "__main__":
    sys.exit(main())
