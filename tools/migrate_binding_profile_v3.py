#!/usr/bin/env python3
"""Add ArkBind metadata to existing Schema v2 profiles without rewriting their bindings."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

from arkbind_codegen import ROOT, Bindings, read_sources

METADATA_KEYS = {"class_vtable_lengths", "field_type_signatures", "aot_bridge_requirements"}


def migrate_profile(profile: dict, bindings: Bindings | None = None) -> dict:
    if profile.get("schema_version") not in (2, 3):
        raise ValueError("expected BindingProfile schema_version 2 or 3")
    bindings = bindings or read_sources()
    slots = profile.get("vtable_slots", {})
    offsets = profile.get("struct_offsets", {})
    symbols = profile.get("symbols", {})
    patches = profile.get("code_patches", {})
    rvas = profile.get("data_rvas", {})
    lengths = {}
    types = {}
    for cls in bindings.classes.values():
        if cls.access == "forbidden":
            continue
        length = slots.get(cls.length_key)
        highest_slot = max((slots.get(slot.profile_key, slot.index) for slot in cls.slots), default=-1)
        if isinstance(length, int) and length > highest_slot and length:
            lengths[cls.rtti] = length
        types.update((fld.profile_key, fld.ctype) for fld in cls.fields if fld.profile_key in offsets)
    requirements = {
        key: "inline" for key in bindings.inline
        if key in symbols and not symbols[key].get("disabled", False)
    }
    requirements.update(
        (key, "gate") for key in bindings.gates if key in patches and not patches[key].get("disabled", False)
    )
    requirements.update(
        (key, kind) for key, kind in bindings.immediates.items()
        if key in rvas and int(str(rvas[key]), 0) != 0
    )
    return {
        **profile,
        "schema_version": 3,
        "class_vtable_lengths": dict(sorted(lengths.items())),
        "field_type_signatures": dict(sorted(types.items())),
        "aot_bridge_requirements": dict(sorted(requirements.items())),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profiles", type=Path, nargs="*")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--in-place", action="store_true")
    args = parser.parse_args()
    profiles = args.profiles or sorted((ROOT / "bindings/profiles").glob("*.profile.json"))
    if not (args.check or args.in_place) and len(profiles) != 1:
        parser.error("specify one profile for stdout, or use --in-place/--check")
    try:
        bindings = read_sources()
        for path in profiles:
            profile = json.loads(path.read_bytes())
            migrated = migrate_profile(profile, bindings)
            if args.check:
                if profile != migrated:
                    raise ValueError(f"{path}: stale v3 metadata")
            else:
                output = json.dumps(migrated, indent=2, ensure_ascii=False) + "\n"
                if args.in_place:
                    pending = path.with_suffix(".json.tmp")
                    pending.write_bytes(output.encode("utf-8"))
                    pending.replace(path)
                else:
                    print(output, end="")
    except (OSError, ValueError, TypeError, KeyError) as error:
        print(f"[FAIL] {error}", file=sys.stderr)
        return 1
    if args.check or args.in_place:
        print(f"[PASS] Schema v3 metadata for {len(profiles)} profiles")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
