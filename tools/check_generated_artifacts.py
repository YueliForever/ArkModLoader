#!/usr/bin/env python3
"""Unified Generated-Artifact & Schema Drift Gate.

Runs every single-source generator `--check` gate across ArkModLoader in one deterministic command:
  1. Runtime module topology (`tools/gen_module_topology.py --check`)
  2. Single-source SDK IDL & codegen (`tools/sdk_idl.py --check`)
  3. C-ABI v2.0 lockfile compatibility (`tools/check_c_abi.py`)
  4. Binding profile alignment (`tools/gen_binding_profile.py --check`)
  5. Binding facts snapshots (`tools/gen_binding_facts_snapshot.py --check-all`)
  6. First-party extension manifests (`tools/pack_extension_manifests.py --check`)
  7. JSON Schemas & vendor SBOM integrity (`tools/validate_schemas.py --check`)
  8. Repository metrics snapshot (`tools/gen_repo_stats.py --check`)
  9. API -> Binding maintenance cost graph (`tools/gen_api_binding_cost_graph.py --check`)
 10. ArkBind declarations and generated artifacts (`tools/arkbind_codegen.py --check`)
"""

from __future__ import annotations

import argparse
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

GATES: tuple[tuple[str, tuple[str, ...]], ...] = (
    ("module_topology", ("tools/gen_module_topology.py", "--check")),
    ("sdk_idl", ("tools/sdk_idl.py", "--check")),
    ("c_abi_lock", ("tools/check_c_abi.py",)),
    ("binding_profile", ("tools/gen_binding_profile.py", "--check")),
    ("binding_facts", ("tools/gen_binding_facts_snapshot.py", "--check-all")),
    ("extension_manifests", ("tools/pack_extension_manifests.py", "--check")),
    ("schemas_and_sbom", ("tools/validate_schemas.py", "--check")),
    ("repo_metrics", ("tools/gen_repo_stats.py", "--check")),
    ("api_binding_cost_graph", ("tools/gen_api_binding_cost_graph.py", "--check")),
    ("arkbind", ("tools/arkbind_codegen.py", "--check")),
    ("lua_stdlib", ("tools/pack_lua_stdlib.py", "--check")),
)


def run_self_test() -> int:
    for name, argv in GATES:
        script = ROOT / argv[0]
        assert script.is_file(), f"Missing gate script for {name}: {argv[0]}"
    print(f"Unified generated-artifact gate self-test ({len(GATES)} gates): PASS")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--self-test", action="store_true", help="Verify all gate script registrations exist")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    failed = 0
    for name, argv in GATES:
        proc = subprocess.run(
            [sys.executable, str(ROOT / argv[0]), *argv[1:]],
            cwd=ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        if proc.returncode != 0:
            failed += 1
            detail = (proc.stderr or proc.stdout).strip()
            print(f"[FAIL] {name} ({' '.join(argv)}):\n{detail}", file=sys.stderr)
        else:
            print(f"[PASS] {name}")

    if failed:
        print(f"Unified generated-artifact drift check failed ({failed}/{len(GATES)} failed)", file=sys.stderr)
        return 1
    print(f"[PASS] All {len(GATES)}/{len(GATES)} generated-artifact & schema drift gates clean")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
