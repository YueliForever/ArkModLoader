#!/usr/bin/env python3
"""Package, collect and check the opt-in F01 Android/iOS device test mod."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import queue
import re
import secrets
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import xml.etree.ElementTree as ET
import zipfile

from f01_checks import EXTENSIONS, FATAL, GAME, MARKER, PID, SCENARIOS, evaluate, read_trace, require

ROOT = Path(__file__).resolve().parents[1]
FIXTURE = ROOT / "tests/fixtures/f01_device_mod"
MOD_ID = "ark.f01_device"


def package(path, scenario, timeout, song=None, difficulty=0):
    """Generate configuration in the archive only. Never grant a device permission."""
    require(scenario in SCENARIOS and 10 <= timeout <= 1800, "invalid scenario or timeout")
    manifest = json.loads((FIXTURE / "mod.json").read_text(encoding="utf-8"))
    nonce = secrets.token_hex(8)
    config = f'return {{scenario="{scenario}", package_id="{nonce}", timeout={timeout}'
    if scenario == "roundtrip":
        require(song and re.fullmatch(r"[a-zA-Z0-9_-]{1,64}", song) and 0 <= difficulty <= 4,
                "roundtrip requires --song and a difficulty between 0 and 4")
        config += f', song="{song}", difficulty={difficulty}'
    else:
        require(not song and difficulty == 0, "--song and --difficulty require roundtrip")
    if scenario == "select" or scenario in GAME:
        manifest["permissions"].append("song_select")
    if scenario in GAME:
        manifest["permissions"].extend(["audio_control", "timeline_control"])
    require(path.suffix.lower() == ".zip", "use a .zip destination")
    path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        archive.writestr(MOD_ID + "/mod.json", json.dumps(manifest, indent=2))
        archive.writestr(MOD_ID + "/config.lua", config + "}\n")
        for name in ("main.lua", "checks.lua"):
            archive.write(FIXTURE / name, MOD_ID + "/" + name)
    return nonce


def run(cmd, timeout=15):
    proc = subprocess.run(cmd, stdin=subprocess.DEVNULL, capture_output=True, timeout=timeout)
    # Don't put device serials, private paths or unfiltered tool output in reports.
    require(proc.returncode == 0, f"{Path(cmd[0]).name} failed ({proc.returncode})")
    return proc.stdout.decode("utf-8", errors="replace")


def android(args):
    """Observe a fresh launch. Bound wall time even if logcat produces no data."""
    adb = args.adb or shutil.which("adb")
    if not adb and os.environ.get("ANDROID_HOME"):
        adb = str(Path(os.environ["ANDROID_HOME"]) / "platform-tools" /
                  ("adb.exe" if os.name == "nt" else "adb"))
    require(adb, "adb not found")
    base = [adb, "-s", args.device]
    require(run(base + ["get-state"]).strip() == "device", "device unavailable")
    require(run(base + ["shell", "getprop", "ro.kernel.qemu"]).strip() != "1", "Android emulator detected")
    marker = "start-" + secrets.token_hex(12)
    command = base + ["logcat", "-v", "threadtime", "-T", "1", "-b", "main", "-b", "crash",
                      "ArkF01Runner:I", "ArkModLoader/F01Native:I", "ArkModLoader/LuaHost:I",
                      "AndroidRuntime:E", "libc:F", "*:S"]
    lines = queue.Queue(maxsize=4096)
    overflow = threading.Event()

    def pump(stream):
        try:
            for line in stream:
                lines.put_nowait(line)
            lines.put_nowait(None)
        except queue.Full:
            overflow.set()

    captured = []
    with subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                          text=True, encoding="utf-8", errors="replace") as proc:
        reader = threading.Thread(target=pump, args=(proc.stdout,), daemon=True)
        reader.start()
        try:
            # A fresh barrier excludes prior sessions without clearing the system log.
            run(base + ["shell", "log", "-t", "ArkF01Runner", marker])
            deadline = time.monotonic() + args.timeout
            started = False
            target = None
            while time.monotonic() < deadline:
                require(not overflow.is_set(), "log stream overflow")
                try:
                    line = lines.get(timeout=0.25)
                except queue.Empty:
                    continue
                require(line is not None, "logcat stopped")
                if not started:
                    if marker in line:
                        started = True
                        if args.start:
                            run(base + ["shell", "am", "start", "-n", args.package + "/" + args.activity])
                        print("Listening for a new F01 boot", flush=True)
                    continue
                source = PID.match(line)
                if not source:
                    continue
                if target is None and MARKER in line:
                    if source[1] in run(base + ["shell", "pidof", args.package]).split():
                        target = source[1]
                if source[1] != target:
                    continue
                if MARKER in line or "F01Native" in line or FATAL.search(line):
                    captured.append(line)
                    require(len(captured) <= 4096, "log stream too large")
                    if MARKER in line and re.search(r'"event"\s*:\s*"end"', line):
                        break
                    if FATAL.search(line):
                        break
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.wait(timeout=5)
            reader.join(timeout=2)
    require(started, "missing logcat barrier")
    return "".join(captured)


def ios(args):
    """Read only the loader log in a paired development app container on a Mac."""
    prefix = ["xcrun", "devicectl", "device"]
    copy = prefix + ["copy", "from", "--device", args.device, "--domain-type", "appDataContainer",
                     "--domain-identifier", args.bundle_id, "--source",
                     "Documents/ArkModLoader/logs/arkloader.log", "--destination"]
    with tempfile.TemporaryDirectory(prefix="ark-f01-") as tmp:
        dest = Path(tmp) / "arkloader.log"

        def snapshot():
            if dest.exists():
                dest.unlink()
            run(copy + [str(dest)])
            require(dest.stat().st_size <= 4 * 1024 * 1024, "iOS log too large")
            return dest.read_bytes()

        # The mod must already have been imported. An unreadable initial log
        # cannot be treated as an empty file because this could reuse old evidence.
        before = snapshot()
        if args.start:
            run(prefix + ["process", "launch", "--device", args.device, args.bundle_id])
        print("Listening for a new F01 boot", flush=True)
        deadline = time.monotonic() + args.timeout
        latest = ""
        while time.monotonic() < deadline:
            time.sleep(2)
            raw = snapshot()
            require(raw.startswith(before), "iOS log rotated, check the two log files together")
            latest = raw[len(before):].decode("utf-8", errors="replace")
            if any(MARKER in line and re.search(r'"event"\s*:\s*"end"', line)
                   for line in latest.splitlines() if line.endswith("}")):
                break
        return latest


def write_reports(report, path):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    cases = report["cases"]
    suite = ET.Element("testsuite", name="F01", tests=str(len(cases)),
                       failures=str(sum(c["status"] == "FAIL" for c in cases)),
                       skipped=str(sum(c["status"] == "SKIP" for c in cases)))
    for case in cases:
        item = ET.SubElement(suite, "testcase", classname="F01", name=case["name"])
        if case["status"] == "FAIL":
            ET.SubElement(item, "failure", message=case["reason"])
        if case["status"] == "SKIP":
            ET.SubElement(item, "skipped", message="SDK-only capture")
    ET.ElementTree(suite).write(path.with_suffix(".xml"), encoding="utf-8", xml_declaration=True)
    for case in cases:
        print(case["status"], case["name"], case.get("reason", ""))
    print("F01", report["status"], path)

def parser():
    p = argparse.ArgumentParser(description=__doc__)
    commands = p.add_subparsers(dest="command", required=True)
    pack = commands.add_parser("package", help="create a single-scenario user mod ZIP")
    pack.add_argument("--out", type=Path, default=Path("build/f01-device.zip"))
    pack.add_argument("--scenario", choices=SCENARIOS, default="menu")
    pack.add_argument("--song", help="installed offline test song, roundtrip only")
    pack.add_argument("--difficulty", type=int, default=0)
    pack.add_argument("--timeout", type=int, default=120, help="on-device foreground time in seconds")
    for command in ("check", "android", "ios"):
        cmd = commands.add_parser(command)
        cmd.add_argument("--report", type=Path, default=Path("build/f01-report.json"))
        cmd.add_argument("--scenario", choices=SCENARIOS, required=True)
        cmd.add_argument("--build", help="require exact game build ID")
        cmd.add_argument("--package-id", help="require nonce printed by package")
        cmd.add_argument("--baseline", type=Path, help="compare with an earlier passing F01 report")
        cmd.add_argument("--strict-order", action="store_true", help="require exact callback order vs baseline")
        cmd.add_argument("--max-clock-skew-ms", type=int, help="max absolute chart/audio delta difference")
        cmd.add_argument("--sdk-only", action="store_true", help="explicitly skip native verification")
        cmd.add_argument("--present", choices=EXTENSIONS, action="append", default=[])
        cmd.add_argument("--absent", choices=EXTENSIONS, action="append", default=[])
        if command == "check":
            cmd.add_argument("input", type=Path, help="combined platform log or SDK-only last.json")
            cmd.add_argument("--platform", choices=("android-arm64", "ios-arm64"))
        else:
            cmd.add_argument("--device", required=True, help="serial of paired development device")
            cmd.add_argument("--start", action="store_true", help="start a stopped app after capture begins")
            cmd.add_argument("--timeout", type=int, default=180, help="collection wall time in seconds")
            cmd.set_defaults(platform=command + "-arm64")
            if command == "android":
                cmd.add_argument("--adb")
                cmd.add_argument("--package", default="moe.zkd.arc")
                cmd.add_argument("--activity", default="low.moe.AppActivity")
            else:
                cmd.add_argument("--bundle-id", default="moe.low.arc")
    return p


def main(argv=None):
    p = parser()
    args = p.parse_args(argv)
    if args.command == "package":
        try:
            nonce = package(args.out, args.scenario, args.timeout, args.song, args.difficulty)
        except (ValueError, OSError) as error:
            p.error(str(error))
        print(args.out, "--package-id", nonce)
        return 0
    if args.report.suffix.lower() != ".json":
        p.error("--report must be a .json path")
    for source in (getattr(args, "input", None), args.baseline):
        if source and source.resolve() in (args.report.resolve(), args.report.with_suffix(".xml").resolve()):
            p.error("report would overwrite input or baseline")
    if set(args.present) & set(args.absent) or (args.strict_order and not args.baseline):
        p.error("conflicting provider options or missing --baseline")
    if args.max_clock_skew_ms is not None and (args.scenario not in GAME or args.max_clock_skew_ms < 0):
        p.error("clock limit requires a gameplay scenario and a nonnegative threshold")
    if args.command != "check":
        if not 1 <= args.timeout <= 3600:
            p.error("invalid timeout")
        if args.command == "android" and not all(re.fullmatch(r"[A-Za-z0-9_.]+", s)
                                                  for s in (args.package, args.activity)):
            p.error("invalid Android app component")
    try:
        baseline = None
        if args.baseline:
            baseline = json.loads(args.baseline.read_text(encoding="utf-8"))
            require(isinstance(baseline, dict), "invalid baseline")
        if args.command == "check":
            require(args.input.stat().st_size <= 32 * 1024 * 1024, "extract the relevant session first")
            raw = args.input.read_text(encoding="utf-8-sig", errors="replace")
        else:
            raw = (android if args.command == "android" else ios)(args)
        trace = read_trace(raw)
        report = evaluate(trace, sdk_only=args.sdk_only, scenario=args.scenario, platform=args.platform,
                          build=args.build, package_id=args.package_id, present=args.present, absent=args.absent,
                          baseline=baseline, strict_order=args.strict_order, max_skew=args.max_clock_skew_ms)
    except (ValueError, OSError, subprocess.TimeoutExpired, RecursionError) as exc:
        message = str(exc) if type(exc) is ValueError else "invalid capture or transport: " + type(exc).__name__
        report = {"schema": 1, "status": "FAIL", "cases": [
            {"name": "capture", "status": "FAIL", "reason": message}]}
    write_reports(report, args.report)
    return 0 if report["status"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
