"""F01 log protocol and invariants. No device commands or raw log retention here."""
from __future__ import annotations

from collections import Counter
import json
import re

SCENARIOS = ("menu", "select", "focus", "viewport", "play", "retry", "result", "roundtrip")
GAME = ("play", "retry", "result", "roundtrip")
EXTENSIONS = ("replay", "modes", "world", "updater", "diagnostics")
RESULTS = ("NormalGameResultScene", "WorldGameResultScene", "CourseGameResultScene",
           "ParallelGameResultScene")
MENU, SELECT, PLAY = "MainMenuScene", "SongSelectScene", "GameScene"
SCENES = ("StartScene", MENU, SELECT, PLAY, "PauseLayer", *RESULTS)
FEATURES = {"timeline", "practice", "preview", "no_fail", "audio_provider",
            "rate_applied", "snapshot_pinned", "not_saved"}
SCENE_CHECKS = {"root", "ready", "redacted", "diagnostic", "catalog", "geometry"}
FIELDS = {
    "boot": {"schema", "scenario", "package_id", "platform", "build", "binding", "loader",
             "sandbox", "network", "song", "difficulty"},
    "end": {"reason", "stage"}, "gl": set(), "stage": {"name"},
    "init": {"scene", "root", "valid"}, "enter": {"scene", "root", "valid", "generation"},
    "exit": {"scene", "root"}, "extensions": {"available"}, "features": {"available"},
    "viewport": {"previous", "current"}, "request": {"id", "source"},
    "receipt": {"id", "phase", "run", "generation", "game"},
    "run": {"run", "generation", "game", "chart", "catalog", "request", "clock_delta", "audio_delta", "elapsed"},
}
SCENE_FIELDS = {"scene", "root", "generation", "transition", "ready", "interactive", "blocked", "state"}
for _event in ("begin", "transition_end", "ready", "focus"):
    FIELDS[_event] = SCENE_FIELDS
FIELDS["check"] = SCENE_FIELDS | {"checks", "name"}
MARKER = "[ark.f01_device] F01L|"
NATIVE = re.compile(r"F01N\|(\d+)\|(\d+)\|([a-z.]+)\|(\w{1,80})\|(\d+)\|(\d+)$")
TOKEN = re.compile(r"[-A-Za-z0-9_.:+]{0,128}")
PID = re.compile(r"^\s*\d\d-\d\d\s+\d\d:\d\d:\d\d\.\d+\s+(\d+)\s+\d+\s+")
FATAL = re.compile(r"Fatal signal|FATAL EXCEPTION|SIGSEGV|SIGABRT|EXC_BAD_ACCESS|EXC_CRASH|"
                   r"LuaHost.*(?:callback error|watchdog|Script execution failed)", re.I)


def require(ok, message):
    if not ok:
        raise ValueError(message)


def number(value, positive=False):
    return isinstance(value, str) and bool(re.fullmatch(r"-?[0-9]{1,20}", value)) and (
        not positive or int(value) > 0)


def sanitize(row):
    """A report contains protocol fields only. Never echo malformed input in errors."""
    require(isinstance(row, dict) and isinstance(row.get("event"), str) and row["event"] in FIELDS,
            "unknown SDK event")
    require(row.keys() <= FIELDS[row["event"]] | {"event", "seq", "ms", "frame"}, "unexpected field")
    for key, value in row.items():
        if key in {"available", "checks"}:
            require(isinstance(value, dict) and 0 < len(value) <= 24 and
                    all(TOKEN.fullmatch(k) and type(v) is bool for k, v in value.items()), "invalid checks")
        elif isinstance(value, str):
            require(TOKEN.fullmatch(value), "invalid string field")
        else:
            require(isinstance(value, int) and abs(value) < 2**64, "invalid number field")
    require(all(type(row.get(k)) is int and row[k] >= 0 for k in ("seq", "ms", "frame")), "missing counter")
    if "scene" in row:
        require(row["scene"] in SCENES and number(row.get("root"), True), "invalid scene identity")
    return row


def read_trace(text):
    """Choose the most recent boot even when it is incomplete. Keep native/Lua interleaving."""
    if text.lstrip().startswith("[") and MARKER not in text:
        rows = json.loads(text)
        require(isinstance(rows, list) and len(rows) <= 256, "invalid SDK trace")
        return [sanitize(row) for row in rows]
    rows = []
    pid = None
    finished = False
    for line in text.splitlines():
        match = PID.match(line)
        source = match[1] if match else None
        if MARKER in line:
            payload = line.split(MARKER, 1)[1].strip()
            require(len(payload) <= 2048, "oversize SDK marker")
            row = sanitize(json.loads(payload))
            if row["event"] == "boot":
                rows, pid, finished = [], source, False
            if pid and pid != source:
                continue
            require(not finished, "SDK event after terminal marker")
            rows.append(row)
            finished = row["event"] == "end"
        elif rows and (not pid or source == pid):
            if FATAL.search(line):
                raise ValueError("fatal runtime signal or callback error")
            if not finished and "F01Native" in line and "F01N|" in line:
                m = NATIVE.search(line.strip())
                require(m, "corrupt native marker")
                rows.append(dict(event="native", seq=int(m[1]), call=int(m[2]), op=m[3],
                                 scene=m[4], root=m[5], us=int(m[6])))
        require(len(rows) <= 2304, "trace overflow")
    return rows


def native_order(rows):
    """Validate call pairs independently of SDK delivery. Don't sort broken streams."""
    pending, stack, deliveries, order = {}, [], [], []
    prev = None
    for row in rows:
        event = row["event"]
        if event == "native":
            seq, call, op, scene, root = (row[k] for k in ("seq", "call", "op", "scene", "root"))
            require(0 < seq <= 2048 and (prev is None or (seq == prev["seq"] + 1 and row["us"] >= prev["us"])),
                    "native gap, reorder or clock reversal")
            prev = row
            if scene not in SCENES:
                continue
            order.append(scene + "." + op)
            if op == "cleanup.exit":
                require(call == seq and number(root, True), "invalid cleanup")
                deliveries.append(("exit", scene, root))
                continue
            kind, edge = op.split(".")
            require(kind in ("init", "enter", "exit"), "unknown native call")
            if edge == "begin":
                require(call == seq, "invalid native call ID")
                pending[call] = (kind, scene, root, "begin")
                stack.append(call)
                if kind == "exit":
                    require(number(root, True), "exit without a live root")
                    deliveries.append(("exit", scene, root))
            else:
                require(call in pending and pending[call][:2] == (kind, scene), "unmatched native call")
                require(edge != "failed", "native init failed")
                if edge == "return":
                    require(stack and stack.pop() == call and pending[call][3] == "begin",
                            "misnested native return")
                    if kind == "exit":
                        require(pending.pop(call)[2] == root and ("exit", scene, root) not in deliveries,
                                "native exit returned before SDK exit")
                    else:
                        pending[call] = (kind, scene, root, "return")
                else:
                    require(edge == "emit" and pending.pop(call)[3] == "return" and number(root, True),
                            "native delivery before return")
                    deliveries.append((kind, scene, root))
        elif event in ("init", "enter", "exit"):
            require(deliveries and deliveries.pop(0) == (event, row["scene"], row["root"]),
                    f"native/SDK mismatch at SDK #{row['seq']}")
    require(order and not pending and not deliveries and not stack, "missing or incomplete native evidence")
    return order


def sdk_order(rows):
    live, initialized, identities, transitions, ready = {}, set(), {}, {}, set()
    exited = set()
    order, gl = [], 0
    prev_ms = prev_frame = 0
    for seq, r in enumerate(rows, 1):
        require(r["seq"] == seq and r["ms"] >= prev_ms and r["frame"] >= prev_frame,
                f"SDK gap or time reversal at #{seq}")
        prev_ms, prev_frame = r["ms"], r["frame"]
        e = r["event"]
        if e == "gl":
            gl += 1
        if e == "boot":
            require(seq == 1, "multiple sessions")
        if e == "end":
            require(seq == len(rows), "premature terminal marker")
        if "scene" not in r:
            continue
        key = (r["scene"], r["root"])
        g = r.get("generation")
        if e in ("init", "enter", "exit", "begin", "transition_end", "ready"):
            order.append(key[0] + "." + e)
        if e in ("init", "enter"):
            require(r.get("valid") is True, f"invalid root at #{seq}")
        if e == "init":
            require(key not in initialized, f"duplicate init at #{seq}")
            initialized.add(key)
        elif e == "enter":
            require(number(g, True) and key not in live and g not in identities, f"duplicate enter at #{seq}")
            live[key], identities[g] = g, key
            exited.discard(key)
        elif e == "exit":
            require(key not in exited and (key in live or key in initialized), f"orphan exit at #{seq}")
            exited.add(key)
            live.pop(key, None)
        elif e in ("begin", "transition_end", "ready", "check"):
            require(identities.get(g) == key and number(r.get("transition"), True),
                    f"stale scene generation at #{seq}")
            tid = (g, r["transition"])
            if e == "begin":
                require(tid not in transitions and r["state"] == "pending", f"duplicate transition at #{seq}")
                transitions[tid] = "pending"
            elif e == "transition_end":
                require(transitions.get(tid) == "pending" and
                        r["state"] in ("completed", "cancelled", "superseded"), f"orphan transition at #{seq}")
                transitions[tid] = r["state"]
            else:
                require(transitions.get(tid) == "completed" and live.get(key) == g and key in initialized
                        and r["ready"] is True and r["state"] == "completed", f"premature ready at #{seq}")
                if e == "ready":
                    require(g not in ready and (key[0] != MENU or gl == 1), f"invalid ready at #{seq}")
                    ready.add(g)
                else:
                    require(g in ready, f"missing ready callback at #{seq}")
    require(gl == 1 and "pending" not in transitions.values(), "missing GL or unfinished transition")
    return order

def contract(mode):
    sections = [("menu", SCENE_CHECKS), ("resources", {"budget", "storage"})]
    if mode in ("focus", "viewport"):
        sections.append((mode, SCENE_CHECKS))
    if mode == "select" or mode in ("play", "retry", "result"):
        sections += [("select", SCENE_CHECKS), ("songs", {"selection"})]
    if mode in GAME:
        game = {"layers", "run", "revision", "eligibility", "isolation", "clock", "audio"}
        if mode == "roundtrip":
            game.add("receipt")
        sections += [("game_scene", SCENE_CHECKS), ("game", game)]
        if mode == "retry":
            sections += [("game_scene", SCENE_CHECKS), ("game", game | {"same_chart"})]
    if mode == "roundtrip":
        sections += [("return", SCENE_CHECKS), ("songs", {"selection"}),
                     ("detached", {"detached", "old_root"})]
    if mode == "result":
        sections += [("result", SCENE_CHECKS), ("settlement", {"attribution", "isolated"})]
    return sections


def functionality(rows, mode):
    def events(name):
        return [r for r in rows if r["event"] == name]

    checks = events("check")
    sections = contract(mode)
    require([r["name"] for r in checks] == [s[0] for s in sections], "missing or misordered functional checks")
    expected = {"menu": (MENU,), "select": (SELECT,), "game_scene": (PLAY,),
                "return": (SELECT,), "result": RESULTS, "focus": (MENU,), "viewport": (MENU,)}
    passed = []
    for r, (name, keys) in zip(checks, sections):
        if name in expected:
            require(r["scene"] in expected[name], f"wrong scene for {name}")
        require(r["checks"].keys() == keys, f"unexpected check set for {name}")
        for test in sorted(keys):
            require(r["checks"][test] is True, f"{name}.{test} failed")
            passed.append(name + "." + test)
    if mode == "focus":
        focus = [r for r in events("focus") if r["generation"] == checks[0]["generation"]
                 and checks[0]["seq"] < r["seq"] < checks[-1]["seq"]]
        require(any(r["blocked"] == "background" and not r["interactive"] for r in focus)
                and focus[-1]["interactive"], "background and foreground not observed")
    if mode == "viewport":
        require(any(r["current"] != r["previous"] and checks[0]["seq"] < r["seq"] < checks[-1]["seq"]
                    for r in events("viewport")), "no viewport change")
    runs = events("run")
    require(len(runs) == (2 if mode == "retry" else int(mode in GAME)), "unexpected run count")
    for run, sc in zip(runs, (r for r in checks if r["name"] == "game_scene")):
        require(run["generation"] == sc["generation"] and sc["seq"] < run["seq"] and
                number(run["run"]) and int(run["run"]) != 0 and number(run["game"], True) and
                run["clock_delta"] > 0 and run["audio_delta"] > 0 and run["elapsed"] >= 500,
                "invalid gameplay attribution or clocks")
    require(len({run["run"] for run in runs}) == len(runs), "reused run ID")
    features = [r["available"] for r in events("features")]
    require(len(features) == len(runs) and all(v.keys() == FEATURES for v in features), "missing feature samples")
    if mode == "roundtrip":
        req, receipts = events("request"), events("receipt")
        require(len(req) == 1 and number(req[0]["id"], True) and req[0]["source"] == checks[0]["generation"]
                and checks[0]["seq"] < req[0]["seq"] and receipts, "missing launch request")
        phases = ("preparing", "committed", "awaiting_confirmation", "succeeded")
        require(all(r["id"] == req[0]["id"] and r["phase"] in phases for r in receipts)
                and [r["phase"] for r in receipts] == [p for p in phases if any(r["phase"] == p for r in receipts)],
                "launch phase reversal")
        confirmed = receipts[-1]
        run = runs[0]
        require(confirmed["phase"] == "succeeded" and req[0]["seq"] < receipts[0]["seq"] and
                confirmed["seq"] < run["seq"] and run["request"] == req[0]["id"] and
                all(confirmed[k] == run[k] for k in ("run", "generation", "game")), "unconfirmed launch")
        game = next(r for r in checks if r["name"] == "game_scene")
        returned = next(r for r in checks if r["name"] == "return")
        require(any(r["scene"] == PLAY and r["root"] == game["root"] and
                    run["seq"] < r["seq"] < returned["seq"] for r in events("exit")), "missing game exit")
    else:
        require(not events("request") and not events("receipt"), "unexpected automated launch")
    providers = events("extensions")
    require(len(providers) == 1 and providers[0]["available"].keys() == set(EXTENSIONS),
            "missing extension matrix")
    return passed, providers[0]["available"], features


def evaluate(trace, *, sdk_only=False, scenario=None, platform=None, build=None, package_id=None,
             present=(), absent=(), baseline=None, strict_order=False, max_skew=None):
    report = {"schema": 1, "status": "FAIL", "cases": [], "native": "SKIP" if sdk_only else "REQUIRED",
              "trace": trace}
    def test(name, fn):
        try:
            result = fn()
            report["cases"].append({"name": name, "status": "PASS"})
            return result
        except (ValueError, KeyError, IndexError, TypeError, AttributeError) as exc:
            msg = str(exc) if isinstance(exc, ValueError) else "invalid or missing evidence"
            report["cases"].append({"name": name, "status": "FAIL", "reason": msg})
            return None

    rows = [r for r in trace if r["event"] != "native"]
    def session():
        require(rows and rows[0]["event"] == "boot" and rows[0]["schema"] == 1, "missing F01 boot")
        boot = rows[0]
        require(boot["scenario"] in SCENARIOS and boot["platform"] in ("android-arm64", "ios-arm64"),
                "expected a mobile loader")
        require(boot["build"] and boot["binding"] not in ("", "unmatched") and boot["loader"],
                "unknown build or unmatched bindings")
        for key, wanted in (("scenario", scenario), ("platform", platform), ("build", build),
                            ("package_id", package_id)):
            require(wanted is None or boot[key] == wanted, f"unexpected {key}")
        require(rows[-1]["event"] == "end", "incomplete session")
        if rows[-1]["reason"] != "complete":
            failed = [r["name"] + "." + k for r in rows if r["event"] == "check"
                      for k, ok in r["checks"].items() if not ok]
            raise ValueError("device stopped at " + rows[-1]["stage"] + " (" +
                             ", ".join(failed or [rows[-1]["reason"]]) + ")")
        return boot

    boot = test("session", session)
    if not boot:
        return report
    report["device"] = boot
    report["sdk_order"] = test("sdk_order", lambda: sdk_order(rows))
    if sdk_only:
        report["cases"].append({"name": "native_order", "status": "SKIP"})
    else:
        report["native_order"] = test("native_order", lambda: native_order(trace))
        report["native"] = "PASS" if report["native_order"] else "FAIL"
    outcome = test("functionality", lambda: functionality(rows, boot["scenario"]))
    if outcome:
        report["checks"], report["extensions"], report["features"] = outcome
        report["clock_skew_ms"] = [r["clock_delta"] - r["audio_delta"] for r in rows if r["event"] == "run"]
        if max_skew is not None:
            test("clock_skew", lambda: require(report["clock_skew_ms"] and
                 all(abs(v) <= max_skew for v in report["clock_skew_ms"]), "chart/audio delta exceeds limit"))
        def providers():
            for name in present:
                require(report["extensions"][name], f"{name} missing")
            for name in absent:
                require(not report["extensions"][name], f"{name} unexpectedly active")
        test("providers", providers)
        if baseline is not None:
            def compare():
                require(baseline["schema"] == 1 and baseline["status"] == "PASS" and
                        baseline["native"] == report["native"], "incompatible baseline")
                for key in ("scenario", "sandbox", "network", "song", "difficulty"):
                    require(boot.get(key) == baseline["device"].get(key), "different baseline " + key)
                require(all(report[key] == baseline[key] for key in ("checks", "extensions", "features")),
                        "functional or provider mismatch")
                for name in ("sdk_order", "native_order"):
                    if name not in report:
                        continue
                    before, after = baseline[name], report[name]
                    require(Counter(before) == Counter(after), f"{name} callback set changed")
                    report[name + "_changed"] = before != after
                    require(not strict_order or before == after, f"{name} order changed")
            test("baseline", compare)
    if all(c["status"] != "FAIL" for c in report["cases"]):
        report["status"] = "PASS"
    return report
