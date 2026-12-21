"""Offline tests of device trace validation. Fixtures here are never device evidence."""
from __future__ import annotations

from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET
import zipfile

import f01_checks as f
import run_f01 as runner


class Log:
    def __init__(self, scenario="menu", platform="android-arm64", nested=False):
        self.lines = []
        self.seq = self.native_seq = self.gen = 0
        self.nested = nested
        self.sdk("boot", schema=1, scenario=scenario, package_id="test", build="fake",
                 platform=platform, loader="fixture", binding="fixture", sandbox="offline", network="offline")
        self.sdk("gl")
        self.scene(f.MENU)
        self.check("menu", f.SCENE_CHECKS, **self.state)
        self.check("resources", {"budget", "storage"})
        self.sdk("extensions", available={k: True for k in f.EXTENSIONS})
        if scenario in ("focus", "viewport"):
            if scenario == "focus":
                self.sdk("focus", **dict(self.state, interactive=False, blocked="background"))
                self.sdk("focus", **self.state)
            else:
                self.sdk("viewport", previous="1", current="2")
            self.check(scenario, f.SCENE_CHECKS, **self.state)
        if scenario in ("select", "play", "result", "retry"):
            self.selection("select")
        if scenario == "roundtrip":
            self.sdk("request", id="42", source="1")
        if scenario in f.GAME:
            auto = scenario == "roundtrip"
            for i in range(2 if scenario == "retry" else 1):
                self.leave()
                self.scene(f.PLAY)
                ids = dict(run=str(2**60 + i), game=str(5 + i), generation=str(self.gen))
                if auto:
                    self.sdk("receipt", phase="succeeded", id="42", **ids)
                self.check("game_scene", f.SCENE_CHECKS, **self.state)
                self.sdk("run", request="42" if auto else "0", chart="3", catalog="7",
                         clock_delta=601, audio_delta=598, elapsed=602, **ids)
                keys = {"layers", "run", "revision", "eligibility", "isolation", "clock", "audio"}
                if i == 1:
                    keys.add("same_chart")
                self.check("game", keys | ({"receipt"} if auto else set()))
                self.sdk("features", available={k: True for k in f.FEATURES})
            if auto:
                self.selection("return")
                self.check("detached", {"old_root", "detached"})
            elif scenario == "result":
                self.leave()
                self.scene(f.RESULTS[0])
                self.check("result", f.SCENE_CHECKS, **self.state)
                self.check("settlement", {"attribution", "isolated"})
        self.sdk("end", reason="complete", stage=scenario)

    def sdk(self, event, **row):
        self.seq += 1
        row.update(seq=self.seq, event=event, ms=self.seq * 16, frame=self.seq)
        self.lines.append("09:00:00 [INFO/LuaHost] " + f.MARKER + json.dumps(row))

    def check(self, name, keys, **state):
        self.sdk("check", name=name, checks={k: True for k in keys}, **state)

    def native(self, op, call=None, root="0"):
        self.native_seq += 1
        n = self.native_seq
        self.lines.append(f"09:00:00 [INFO/F01Native] F01N|{n}|{call or n}|{op}|{self.name}|{root}|{n * 20}")
        return n

    def scene(self, name):
        self.gen += 1
        self.name, self.root = name, str(self.gen + 100)
        self.state = dict(scene=name, root=self.root, generation=str(self.gen), transition=str(self.gen),
                          ready=True, state="completed", interactive=True, blocked="none")
        init = self.native("init.begin")

        def finish_init():
            self.native("init.return", init)
            self.native("init.emit", init, self.root)
            self.sdk("init", scene=name, root=self.root, valid=True)

        if not self.nested:
            finish_init()
        enter = self.native("enter.begin")
        self.native("enter.return", enter)
        self.native("enter.emit", enter, self.root)
        self.sdk("enter", scene=name, root=self.root, valid=True, generation=str(self.gen))
        if self.nested:
            finish_init()
        self.sdk("begin", **dict(self.state, ready=False, state="pending"))
        self.sdk("transition_end", **self.state)
        self.sdk("ready", **self.state)

    def leave(self):
        call = self.native("exit.begin", root=self.root)
        self.sdk("exit", scene=self.name, root=self.root)
        self.native("exit.return", call, self.root)

    def selection(self, label):
        self.leave()
        self.scene(f.SELECT)
        self.check(label, f.SCENE_CHECKS, **self.state)
        self.check("songs", {"selection"})

    def text(self):
        return "\n".join(self.lines) + "\n"

    def trace(self):
        return f.read_trace(self.text())


class DeviceTest(unittest.TestCase):
    def test_scenarios_and_platforms(self):
        for mode in f.SCENARIOS:
            for platform in ("android-arm64", "ios-arm64"):
                with self.subTest(mode=mode, platform=platform):
                    rows = Log(mode, platform, nested=platform == "ios-arm64").trace()
                    result = f.evaluate(rows, scenario=mode, platform=platform)
                    self.assertEqual(result["status"], "PASS", result["cases"])

    def test_sdk_only_never_claims_native(self):
        sdk = [r for r in Log().trace() if r["event"] != "native"]
        self.assertEqual(f.evaluate(sdk)["status"], "FAIL")
        result = f.evaluate(f.read_trace(json.dumps(sdk)), sdk_only=True)
        self.assertEqual((result["status"], result["native"]), ("PASS", "SKIP"))

    def test_sdk_and_native_order_attacks(self):
        for event, field, bad in [
            ("boot", "platform", "host-test"), ("boot", "binding", "unmatched"), ("gl", "seq", 42),
            ("enter", "valid", False), ("ready", "generation", "98"), ("ready", "root", "910"),
            ("native", "call", 100), ("native", "us", 40000), ("native", "op", "init.failed"),
            ("transition_end", "state", "cancelled"), ("end", "reason", "timeout"),
            ("check", "checks", {"bogus": True}), ("receipt", "run", "2"), ("receipt", "phase", "committed"),
            ("run", "audio_delta", 0), ("exit", "root", "12345"),
        ]:
            with self.subTest(event=event, field=field):
                rows = Log("roundtrip").trace()
                next(r for r in rows if r["event"] == event)[field] = bad
                self.assertEqual(f.evaluate(rows)["status"], "FAIL")

    def test_native_delivery_must_follow_return(self):
        rows = Log().trace()
        rows[3]["op"] = "init.emit"
        rows[4]["op"] = "init.return"
        self.assertEqual(f.evaluate(rows)["status"], "FAIL")

    def test_exit_order_and_retry_identity(self):
        self.assertEqual(f.evaluate(Log("play").trace(), max_skew=2)["status"], "FAIL")
        self.assertEqual(f.evaluate(Log("play").trace(), max_skew=3)["status"], "PASS")
        rows = Log("retry").trace()
        run1, run2 = (r for r in rows if r["event"] == "run")
        run2["run"] = run1["run"]
        self.assertEqual(f.evaluate(rows)["status"], "FAIL")
        rows = Log("select").trace()
        i = next(i for i, r in enumerate(rows) if r["event"] == "exit")
        rows[i], rows[i + 1] = rows[i + 1], rows[i]
        self.assertEqual(f.evaluate(rows)["status"], "FAIL")

    def test_missing_or_corrupt_evidence(self):
        log = Log()
        for i in range(len(log.lines)):
            text = "\n".join(log.lines[:i] + log.lines[i + 1:])
            self.assertEqual(f.evaluate(f.read_trace(text))["status"], "FAIL")
        with self.assertRaises(ValueError):
            f.read_trace(log.text().replace("init.emit", "bad|op"))
        with self.assertRaises(ValueError):
            f.read_trace(log.text() + "09:00:01 FATAL EXCEPTION\n")
        with self.assertRaises(ValueError):
            f.read_trace(log.text().replace('"menu"', '"/secret/path"'))

    def test_incomplete_later_boot_cannot_reuse_pass(self):
        good = Log().text()
        interrupted = Log().lines[:4]
        self.assertEqual(f.evaluate(f.read_trace(good + "\n".join(interrupted)))["status"], "FAIL")

    def test_pinned_identity_and_providers(self):
        for constraints in (dict(build="other"), dict(scenario="play"), dict(absent=["world"]),
                            dict(package_id="wrong"), dict(platform="ios-arm64")):
            self.assertEqual(f.evaluate(Log().trace(), **constraints)["status"], "FAIL")
        self.assertEqual(f.evaluate(Log().trace(), present=["world"])["status"], "PASS")

    def test_order_differences_and_baseline_mismatch(self):
        baseline = f.evaluate(Log().trace())
        rows = Log(platform="ios-arm64", nested=True).trace()
        report = f.evaluate(rows, baseline=baseline)
        self.assertEqual(report["status"], "PASS")
        self.assertTrue(report["native_order_changed"])
        self.assertEqual(f.evaluate(rows, baseline=baseline, strict_order=True)["status"], "FAIL")
        baseline["extensions"]["replay"] = False
        self.assertEqual(f.evaluate(rows, baseline=baseline)["status"], "FAIL")
        rows = Log("play").trace()
        baseline = f.evaluate(rows)
        changed = Log("play").trace()
        next(r for r in changed if r["event"] == "features")["available"]["timeline"] = False
        self.assertEqual(f.evaluate(changed, baseline=baseline)["status"], "FAIL")

    def test_android_barrier_and_foreign_fatal(self):
        stale = Log("select").text()
        fresh = Log().text().replace("09:00:00 ", "12-21 09:00:00.000  1234  1234 I ")
        fresh = fresh.replace("\n", "\n12-21 09:00:00.000  5678  5678 E AndroidRuntime: FATAL EXCEPTION\n")
        args = runner.parser().parse_args(["android", "--device", "fake", "--scenario", "menu", "--adb", "adb"])
        with patch.object(runner.secrets, "token_hex", return_value="test"), \
                patch.object(runner, "run", side_effect=["device", "0", "", "1234"]), \
                patch.object(runner.subprocess, "Popen") as proc:
            proc.return_value.__enter__.return_value.stdout = io.StringIO(stale + "start-test\n" + fresh)
            capture = runner.android(args)
            self.assertNotIn('"scenario": "select"', capture)
            self.assertEqual(f.evaluate(f.read_trace(capture))["status"], "PASS")
            self.assertNotIn("FATAL", capture)
            with self.assertRaises(ValueError):
                f.read_trace(fresh.replace("5678", "1234"))

    def test_zip_permissions_and_config(self):
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "mod.zip"
            for mode in f.SCENARIOS:
                token = runner.package(path, mode, 120, "song" if mode == "roundtrip" else None)
                with zipfile.ZipFile(path) as archive:
                    prefix = runner.MOD_ID + "/"
                    self.assertEqual(set(archive.namelist()), {prefix + name for name in
                                     ("mod.json", "config.lua", "main.lua", "checks.lua")})
                    manifest = json.loads(archive.read(prefix + "mod.json"))
                    self.assertEqual("timeline_control" in manifest["permissions"], mode in f.GAME)
                    self.assertIn(token, archive.read(prefix + "config.lua").decode())
            with self.assertRaises(ValueError):
                runner.package(path, "roundtrip", 120, 'bad"song')

    def test_ios_app_container_drops_stale_prefix(self):
        sample = Log(platform="ios-arm64").text().encode()
        calls = []

        def copy(cmd):
            calls.append(cmd)
            Path(cmd[-1]).write_bytes(sample * len(calls))

        args = runner.parser().parse_args(["ios", "--device", "fake", "--scenario", "menu"])
        with patch.object(runner, "run", copy), patch.object(runner.time, "sleep"):
            self.assertEqual(runner.ios(args), sample.decode())

    def test_cli_and_junit(self):
        with tempfile.TemporaryDirectory() as td, redirect_stdout(io.StringIO()):
            src, out = Path(td) / "input.log", Path(td) / "summary.json"
            argv = ["check", str(src), "--scenario", "menu", "--report", str(out)]
            for raw, code in (("private detail\n" + Log().text(), 0), ("", 1), (f.MARKER + "{", 1)):
                src.write_text(raw, encoding="utf-8")
                self.assertEqual(runner.main(argv), code)
                self.assertNotIn("private detail", out.read_text(encoding="utf-8"))
                suite = ET.parse(out.with_suffix(".xml")).getroot()
                self.assertEqual(int(suite.get("failures")) > 0, bool(code))


if __name__ == "__main__":
    unittest.main()
