#!/usr/bin/env python3
"""Cross-check full Host suite sources, CTest JSON-v1 and per-binary --list-tests snapshots.

--compiled is a JSON object mapping executable paths to arrays of output lines.
Use the same Release build for both snapshots. No test binaries are run here.
"""
from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path
import re

from audit_sdk_static import strip_cpp_comments_and_strings


def require(condition, detail):
    if not condition:
        raise ValueError(detail)


def compare(label, expected, actual):
    missing, extra = expected - actual, actual - expected
    require(not missing and not extra, f"{label} missing {dict(missing)}, extra {dict(extra)}")


def source_cases(cmake, sources):
    """Check all host test files, including files accidentally omitted from CMake."""
    owners = {}
    cmake = re.sub(r"#[^\n]*", "", cmake)
    for target, body in re.findall(r"\bark_add_test_suite\s*\(\s*(\w+)([^)]*)\)", cmake):
        for src in body.split():
            require(src not in owners, f"Repeated source {src}")
            owners[src] = target
    compare("CMake test sources", Counter(sources.keys()), Counter(owners.keys()))
    cases = {}
    for src, text in sources.items():
        code = strip_cpp_comments_and_strings(text)
        definitions = re.findall(r"\bvoid\s+(test_\w+)\s*\(\s*\)\s*\{", code)
        entries = re.findall(r"\bARK_REGISTER_TEST\s*\(\s*(\w+)\s*,\s*(\w+)\s*\)", code)
        compare(src, Counter(definitions), Counter(fn for _, fn in entries))
        for suite, fn in entries:
            name = f"{suite}.{fn}"
            require(name not in cases, f"Duplicate registration {name}")
            cases[name] = owners[src]
    require(cases, "No registered cases")
    return cases


def check(cases, tests, compiled):
    programs = {}
    listed = Counter()
    for exe, lines in compiled.items():
        target = Path(exe).stem
        require(target not in programs, f"Duplicate executable {target}")
        programs[target] = exe
        listed.update((target, name) for name in lines)
    expected = Counter((target, name) for name, target in cases.items())
    compare("--list-tests", expected, listed)
    compare("Programs", Counter(set(cases.values())), Counter(programs.keys()))

    registered = Counter()
    groups = Counter()
    for test in tests:
        name = test["name"]
        exe, *args = test["command"]
        target = Path(exe).stem
        require(programs.get(target) == exe, f"{name} uses unexpected executable {exe}")
        props = {item["name"]: item["value"] for item in test["properties"]}
        require(not props.get("DISABLED"), f"Disabled test {name}")
        require(props.get("SKIP_RETURN_CODE") == 77, f"Unexpected skip code for {name}")
        if name in (target + ".in_process", target + ".in_process_stress"):
            label = name.split(".")[-1]
            require(props.get("RUN_SERIAL"), f"{name} must run serially")
            require(args == ([] if label == "in_process" else ["--stress"]), f"{name} is filtered")
            groups[label, target] += 1
        else:
            label = name.partition(".")[0]
            require(args == ["--test-case=" + name], f"{name} has wrong selector {args}")
            registered[target, name] += 1
        require(label in props.get("LABELS", []), f"{name} missing label {label}")
    compare("CTest", expected, registered)
    labels = {"in_process"} | {label for label, _ in groups}
    compare("Same-process groups", Counter((label, exe) for label in labels for exe in programs), groups)


def self_test():
    cmake = "ark_add_test_suite(one tests/test_one.cpp)\nark_add_test_suite(two tests/test_two.cpp)"
    code = "void test_same() {{}}\nARK_REGISTER_TEST({}, test_same);"
    sources = {f"tests/test_{s}.cpp": code.format(s) for s in ("one", "two")}
    cases = source_cases(cmake, sources)
    compiled = {target: [name] for name, target in cases.items()}
    tests = []
    for name, target in cases.items():
        for suffix, args, label in ((name, ["--test-case=" + name], target),
                                    (target + ".in_process", [], "in_process")):
            tests.append({"name": suffix, "command": [target, *args], "properties": [
                {"name": "SKIP_RETURN_CODE", "value": 77}, {"name": "RUN_SERIAL", "value": True},
                {"name": "LABELS", "value": [label]}]})
    check(cases, tests, compiled)
    for fault, run in {
        "missing CMake source": lambda: source_cases(cmake.splitlines()[0], sources),
        "missing macro": lambda: source_cases(cmake, {**sources, "tests/test_one.cpp": "void test_same() {}"}),
        "missing CTest entry": lambda: check(cases, tests[1:], compiled),
        "duplicate CTest entry": lambda: check(cases, tests + tests[:1], compiled),
        "missing group": lambda: check(cases, tests[:-1], compiled),
        "duplicate binary case": lambda: check(cases, tests, {**compiled, "one": compiled["one"] * 2}),
        "wrong binary": lambda: check(cases, tests, {"two": compiled["one"], "one": compiled["two"]}),
        "short selector": lambda: check(cases, [{**tests[0], "command": ["one", "--test-case=test_same"]},
                                               *tests[1:]], compiled),
    }.items():
        try:
            run()
        except ValueError:
            continue
        raise AssertionError(f"Undetected fault: {fault}")
    print("Test inventory self-test passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--inventory", type=Path)
    parser.add_argument("--compiled", type=Path)
    args = parser.parse_args()
    if args.self_test:
        self_test()
    if args.inventory or args.compiled or not args.self_test:
        if not (args.inventory and args.compiled):
            parser.error("provide --inventory and --compiled together")
        root = Path(__file__).resolve().parents[1]
        try:
            cases = source_cases((root / "CMakeLists.txt").read_text(encoding="utf-8"), {
                path.relative_to(root).as_posix(): path.read_text(encoding="utf-8")
                for path in (root / "tests").glob("test_*.cpp")
            })
            tests = json.loads(args.inventory.read_bytes())["tests"]
            compiled = json.loads(args.compiled.read_bytes())
            check(cases, tests, compiled)
        except (KeyError, ValueError, OSError) as exc:
            parser.exit(1, f"Test inventory mismatch: {exc}\n")
        print(f"Verified {len(cases)} cases across {len(compiled)} programs and {len(tests)} CTest entries")
