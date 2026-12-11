#!/usr/bin/env python3
"""Deterministic Repository Metrics Snapshot Generator (`docs/REPO_METRICS.md`).

Computes live structural counts directly from single-source manifests, IDL definitions,
lockfiles, binding profiles, SBOM, schemas, and CTest registrations so active prose docs
never drift out of sync with reality.
"""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import sys

TOOLS_DIR = pathlib.Path(__file__).resolve().parent
ROOT = TOOLS_DIR.parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import check_c_abi  # noqa: E402
import mini_yaml  # noqa: E402

OUTPUT_PATH = ROOT / "docs" / "REPO_METRICS.md"


def _collect_metrics() -> dict[str, object]:
    # 1. Runtime targets (infra / kernel / extension / composition)
    module_files = sorted((ROOT / "runtime").rglob("module.yaml"))
    infra_libs = 0
    kernel_modules = 0
    ext_modules = 0
    composition_libs = 0
    ports: set[str] = set()
    for mf in module_files:
        data = mini_yaml.load_yaml(mf.read_text(encoding="utf-8"))
        kind = data.get("kind")
        layer = data.get("layer")
        if kind == "kernel":
            kernel_modules += 1
        elif kind == "extension":
            ext_modules += 1
        elif kind == "library" and layer == "infra":
            infra_libs += 1
        elif kind == "library" and layer == "composition":
            composition_libs += 1
        for p in data.get("provides_ports") or []:
            ports.add(str(p))

    # 2. SDK IDL & C-ABI surface / lockfile
    idl_manifest = mini_yaml.load_yaml((ROOT / "sdk" / "idl" / "manifest.yaml").read_text(encoding="utf-8"))
    idl_domains = list(idl_manifest.get("modules") or [])
    c_abi_version = str(idl_manifest.get("c_abi_version", ""))
    c_abi_major = c_abi_version.split(".", 1)[0] if "." in c_abi_version else c_abi_version
    lock_path = ROOT / "sdk" / "c_api" / f"abi_v{c_abi_version}.lock.json"
    if not lock_path.is_file() and c_abi_major:
        lock_path = ROOT / "sdk" / "c_api" / f"abi_v{c_abi_major}.0.lock.json"
    live_c_abi, _ = check_c_abi.collect_snapshot_from_dir(ROOT / "sdk" / "c_api")
    live_headers = live_c_abi.get("headers") or {}
    c_headers = len(live_headers)
    c_structs = sum(len(h.get("structs") or {}) for h in live_headers.values())
    c_enums = sum(len(h.get("enums") or {}) for h in live_headers.values())
    lua_namespaces = 0
    lua_functions = 0
    idl_events = 0
    for mod_name in idl_domains:
        d = mini_yaml.load_yaml((ROOT / "sdk" / "idl" / mod_name).read_text(encoding="utf-8"))
        idl_events += len(d.get("events") or [])
        for ns in (d.get("lua") or {}).get("namespaces") or []:
            lua_namespaces += 1
            lua_functions += len(ns.get("functions") or [])

    # 3. Standalone extensions & mod manifests
    ext_manifests = sorted((ROOT / "extensions").glob("*/mod.json"))
    all_manifests = [
        p
        for base in ("examples", "extensions", "mods_builtin")
        if (ROOT / base).is_dir()
        for p in sorted((ROOT / base).rglob("mod.json"))
    ]

    # 4. Binding profiles & facts snapshots
    profiles = []
    for pf in sorted((ROOT / "bindings" / "profiles").glob("*.profile.json")):
        d = json.loads(pf.read_text(encoding="utf-8"))
        profiles.append(
            {
                "profile_id": d["profile_id"],
                "game_version": d["game_version"],
                "symbols": len(d.get("symbols") or {}),
                "vtable_slots": len(d.get("vtable_slots") or {}),
                "struct_offsets": len(d.get("struct_offsets") or {}),
                "code_patches": len(d.get("code_patches") or {}),
            }
        )
    facts_count = len(list((ROOT / "bindings" / "profiles").glob("*.facts.json")))

    # 5. Vendored SBOM components
    sbom_path = ROOT / "third_party" / "SBOM.json"
    sbom_components = json.loads(sbom_path.read_text(encoding="utf-8")).get("components", []) if sbom_path.is_file() else []

    # 6. JSON Schemas
    schemas = sorted(p.name for p in (ROOT / "schemas").glob("*.schema.json")) if (ROOT / "schemas").is_dir() else []

    # 7. CTest registrations, libFuzzer targets & Python tests
    reg_re = re.compile(r"ARK_REGISTER_TEST\s*\(\s*([A-Za-z0-9_]+)\s*,\s*([A-Za-z0-9_]+)\s*\)")
    suite_counts: dict[str, int] = {}
    for tf in sorted((ROOT / "tests").glob("test_*.cpp")):
        txt = tf.read_text(encoding="utf-8", errors="ignore")
        for m in reg_re.finditer(txt):
            suite = m.group(1)
            suite_counts[suite] = suite_counts.get(suite, 0) + 1
    fuzz_targets = sorted(p.stem for p in (ROOT / "tests" / "fuzz").glob("fuzz_*.cpp")) if (ROOT / "tests" / "fuzz").is_dir() else []
    py_suite_txt = (ROOT / "tools" / "test_tools_suite.py").read_text(encoding="utf-8")
    py_tests = len(re.findall(r"^\s+def\s+test_[A-Za-z0-9_]+\s*\(", py_suite_txt, re.M))

    return {
        "infra_libs": infra_libs,
        "kernel_modules": kernel_modules,
        "ext_modules": ext_modules,
        "composition_libs": composition_libs,
        "ports_count": len(ports),
        "idl_domains": len(idl_domains),
        "c_abi_version": c_abi_version,
        "c_abi_lock_rel": lock_path.relative_to(ROOT).as_posix(),
        "host_api_max_methods": int(idl_manifest.get("host_api_max_methods", 0)),
        "c_headers": c_headers,
        "c_structs": c_structs,
        "c_enums": c_enums,
        "idl_events": idl_events,
        "lua_namespaces": lua_namespaces,
        "lua_functions": lua_functions,
        "standalone_extensions": len(ext_manifests),
        "total_mod_manifests": len(all_manifests),
        "profiles": profiles,
        "facts_count": facts_count,
        "sbom_components": sbom_components,
        "schemas": schemas,
        "suite_counts": suite_counts,
        "total_ctests": sum(suite_counts.values()),
        "fuzz_targets": fuzz_targets,
        "py_tests": py_tests,
    }


def render_markdown() -> str:
    m = _collect_metrics()
    lines = [
        "# ArkModLoader Repository Metrics Snapshot",
        "",
        "> **AUTO-GENERATED** by `python tools/gen_repo_stats.py` — do not edit manually.",
        "> Verified in CI and Tier-1 audits via `python tools/gen_repo_stats.py --check`.",
        "",
        "## Architecture & SDK Surface",
        "",
        "| Metric | Value | Source of Truth |",
        "| :--- | :---: | :--- |",
        f"| Runtime single-source targets | **{m['infra_libs'] + m['kernel_modules'] + m['ext_modules'] + m['composition_libs']}** ({m['infra_libs']} infra, {m['kernel_modules']} kernel, {m['ext_modules']} in-process ext, {m['composition_libs']} composition) | `runtime/**/module.yaml` |",
        f"| Runtime kernel modules | **{m['kernel_modules']}** ({m['ext_modules']} in-process extensions) | `runtime/**/module.yaml` |",
        f"| Declared narrow service ports | **{m['ports_count']}** | `runtime/**/module.yaml` |",
        f"| Standalone C-ABI first-party extensions | **{m['standalone_extensions']}** | `extensions/*/mod.json` |",
        f"| SDK IDL domains | **{m['idl_domains']}** | `sdk/idl/manifest.yaml` |",
        f"| Converged C-ABI version | **v{m['c_abi_version']}** (`ArkHostAPI`: **{m['host_api_max_methods']}** bootstrap methods) | `sdk/idl/manifest.yaml` / `{m['c_abi_lock_rel']}` |",
        f"| Public C-ABI headers / structs / enums | **{m['c_headers']}** / **{m['c_structs']}** / **{m['c_enums']}** | `sdk/c_api/*.h` |",
        f"| Unified IDL event catalog entries | **{m['idl_events']}** | `sdk/idl/*.yaml` |",
        f"| Declarative Lua SDK namespaces / functions | **{m['lua_namespaces']}** / **{m['lua_functions']}** | `sdk/idl/*.yaml` |",
        f"| Validated mod & extension manifests (`mod.json`) | **{m['total_mod_manifests']}** | `examples/`, `extensions/`, `mods_builtin/` |",
        f"| Formal JSON Schemas (Draft 2020-12) | **{len(m['schemas'])}** | `schemas/*.schema.json` |",
        f"| Non-proprietary binding fact snapshots | **{m['facts_count']}** | `bindings/profiles/*.facts.json` |",
        "",
        "## Embedded Verified Binding Profiles",
        "",
        "| Profile ID | Game Version | Symbols | VTable Slots | Struct Offsets | Code Patches |",
        "| :--- | :--- | :---: | :---: | :---: | :---: |",
    ]
    for p in m["profiles"]:
        lines.append(
            f"| `{p['profile_id']}` | `{p['game_version']}` | {p['symbols']} | "
            f"{p['vtable_slots']} | {p['struct_offsets']} | {p['code_patches']} |"
        )

    lines.extend(
        [
            "",
            "## Vendored Third-Party Libraries (`third_party/SBOM.json`)",
            "",
            "| Library | Version | SPDX License | Tracked Files | Directory |",
            "| :--- | :---: | :--- | :---: | :--- |",
        ]
    )
    for comp in m["sbom_components"]:
        lines.append(
            f"| **{comp['name']}** | `{comp['version']}` | `{comp['spdx_license']}` | "
            f"{len(comp['files'])} | `{comp['directory']}/` |"
        )

    lines.extend(
        [
            "",
            "## Verification & Test Coverage",
            "",
            f"- **Per-test CTest registrations**: **{m['total_ctests']}** across **{len(m['suite_counts'])}** suites",
            f"- **Python tooling tests (`tools/test_tools_suite.py`)**: **{m['py_tests']}**",
            f"- **libFuzzer untrusted-input targets**: **{len(m['fuzz_targets'])}** (`{', '.join(m['fuzz_targets'])}`)",
            "",
            "| CTest Suite | Registered Tests |",
            "| :--- | :---: |",
        ]
    )
    for suite, count in sorted(m["suite_counts"].items()):
        lines.append(f"| `{suite}` | {count} |")

    lines.extend(
        [
            "",
            "## Formal JSON Schemas (`schemas/`)",
            "",
        ]
    )
    for schema_name in m["schemas"]:
        lines.append(f"- [`schemas/{schema_name}`](../schemas/{schema_name})")
    lines.append("")
    return "\n".join(lines)


def run_self_test() -> int:
    rendered = render_markdown()
    assert "# ArkModLoader Repository Metrics Snapshot" in rendered
    assert "Runtime kernel modules" in rendered
    assert "third_party/SBOM.json" in rendered
    print("Repo metrics generator self-test: PASS")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--check", action="store_true", help="Fail if docs/REPO_METRICS.md is out of date")
    ap.add_argument("--self-test", action="store_true", help="Run generator self-test")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    rendered = render_markdown()
    if args.check:
        if not OUTPUT_PATH.is_file():
            print(f"[FAIL] Missing generated file: {OUTPUT_PATH.relative_to(ROOT).as_posix()}", file=sys.stderr)
            return 1
        actual = OUTPUT_PATH.read_text(encoding="utf-8")
        if actual != rendered:
            print(
                "[FAIL] docs/REPO_METRICS.md is out of date; run `python tools/gen_repo_stats.py`",
                file=sys.stderr,
            )
            return 1
        print("[PASS] docs/REPO_METRICS.md is up to date")
        return 0

    OUTPUT_PATH.write_text(rendered, encoding="utf-8", newline="\n")
    print(f"[OK] Wrote {OUTPUT_PATH.relative_to(ROOT).as_posix()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
