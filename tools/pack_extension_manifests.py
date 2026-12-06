#!/usr/bin/env python3
"""
Single-source First-Party Extension Manifest v3 Validator & Bundler (M10.3).

Reads every `extensions/*/mod.json`, validates Manifest v3 schema, DAG acyclicity,
permissions, capability tags, and required_binding_keys against the baseline profile/facts,
and packs their authoritative JSON texts into a zero-dependency C++20 header
(`first_party_extension_manifests.hpp`) so `runtime/extensions/first_party_extensions.cpp`
contains ZERO duplicated metadata or comment-enforced ordering.

Usage:
  python tools/pack_extension_manifests.py --check
  python tools/pack_extension_manifests.py --src extensions --out build/.../first_party_extension_manifests.hpp
"""
from __future__ import annotations

import argparse
import heapq
import json
import pathlib
import re
import sys
from typing import Any, Dict, List, Set, Tuple

TOOLS_DIR = pathlib.Path(__file__).resolve().parent
REPO_ROOT = TOOLS_DIR.parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from gen_module_topology import load_known_binding_keys  # noqa: E402

VALID_PERMISSIONS: Set[str] = {
    "vfs_overlay",
    "hud_overlay",
    "custom_chart",
    "timeline_control",
    "anomaly_visual",
    "story_script",
    "local_ipc",
    "audio_control",
    "song_select",
    "net_observe",
    "net_route",
    "native_hook",
    "platform_ui",
    "file_import",
    "community_server",
}

ALLOWED_BINDING_PREFIXES = ("symbol:", "code_patch:", "vtable_slot:", "struct_offset:", "data_rva:", "rtti:")
SNAKE_CAP_RE = re.compile(r"^[a-z][a-z0-9_]*$")
ABI_VER_RE = re.compile(r"^[1-9]\d*\.\d+(?:\.\d+)?$")
SEMVER_RE = re.compile(r"^\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?$")
SONAME_RE = re.compile(r"^lib[A-Za-z0-9_.-]+\.so$")


def validate_extension_manifests(
    ext_root: pathlib.Path,
    *,
    repo_root: pathlib.Path = REPO_ROOT,
) -> Tuple[List[Tuple[str, str, str, bytes]], List[str]]:
    """Discover and validate all `extensions/*/mod.json` Manifest v3 files.

    Returns `(items, errors)` where each item is `(id, extension_group, rel_path, raw_bytes)`
    sorted deterministically by `id`.
    """
    errors: List[str] = []
    if not ext_root.is_dir():
        return [], [f"Missing extensions directory: {ext_root}"]

    manifest_paths = sorted(ext_root.glob("*/mod.json"))
    if not manifest_paths:
        return [], [f"No extensions/*/mod.json files found under {ext_root}"]

    known_binding_keys = load_known_binding_keys(repo_root)
    by_id: Dict[str, Dict[str, Any]] = {}
    items: List[Tuple[str, str, str, bytes]] = []

    for mp in manifest_paths:
        rel = mp.relative_to(repo_root).as_posix() if mp.is_relative_to(repo_root) else mp.as_posix()
        raw = mp.read_bytes()
        try:
            obj = json.loads(raw.decode("utf-8"))
        except Exception as exc:
            errors.append(f"{rel}: invalid JSON ({exc})")
            continue
        if not isinstance(obj, dict):
            errors.append(f"{rel}: root JSON must be an object")
            continue

        mv = obj.get("manifest_version")
        if mv != 3:
            errors.append(f"{rel}: bundled extension must declare manifest_version == 3 (got {mv!r})")

        ext_id = obj.get("id")
        if not isinstance(ext_id, str) or not ext_id.strip():
            errors.append(f"{rel}: missing non-empty 'id'")
            continue
        if ext_id in by_id:
            errors.append(f"{rel}: duplicate extension id '{ext_id}'")
            continue

        name = obj.get("name")
        if not isinstance(name, str) or not name.strip():
            errors.append(f"{rel}: missing non-empty 'name'")

        version = obj.get("version")
        if not isinstance(version, str) or not SEMVER_RE.match(version):
            errors.append(f"{rel}: invalid SemVer 'version' ({version!r})")

        loader_api = obj.get("loader_api")
        if not isinstance(loader_api, str) or not loader_api.strip():
            errors.append(f"{rel}: missing non-empty 'loader_api'")

        abi_min = obj.get("abi_min")
        if not isinstance(abi_min, str) or not ABI_VER_RE.match(abi_min):
            errors.append(f"{rel}: invalid or missing 'abi_min' ({abi_min!r}, expected e.g. '1.2')")

        group = obj.get("extension_group")
        if group not in ("presentation", "play", "ops"):
            errors.append(f"{rel}: 'extension_group' must be 'presentation', 'play', or 'ops' (got {group!r})")
            group = ""

        safe_mode_required = obj.get("safe_mode_required", False)
        if not isinstance(safe_mode_required, bool):
            errors.append(f"{rel}: 'safe_mode_required' must be a boolean")

        entry = obj.get("entry_script")
        if not isinstance(entry, str) or not SONAME_RE.match(entry):
            errors.append(f"{rel}: 'entry_script' must be a lib*.so soname (got {entry!r})")

        perms = obj.get("permissions")
        if not isinstance(perms, list) or not all(isinstance(p, str) and p in VALID_PERMISSIONS for p in perms):
            errors.append(f"{rel}: 'permissions' must be a list of valid permission names")

        depends = obj.get("depends")
        if not isinstance(depends, list) or not all(isinstance(d, str) and d.strip() for d in depends):
            errors.append(f"{rel}: 'depends' must be a list of non-empty extension IDs")
            depends = []
        elif ext_id in depends:
            errors.append(f"{rel}: extension '{ext_id}' cannot depend on itself")

        req_keys = obj.get("required_binding_keys")
        if not isinstance(req_keys, list) or not all(isinstance(k, str) and k.strip() for k in req_keys):
            errors.append(f"{rel}: 'required_binding_keys' must be a list of binding key strings")
            req_keys = []
        else:
            for key in req_keys:
                if not key.startswith(ALLOWED_BINDING_PREFIXES) or len(key.split(":", 1)[1]) == 0:
                    errors.append(f"{rel}: invalid binding key '{key}'")
                elif known_binding_keys is not None and key not in known_binding_keys:
                    errors.append(f"{rel}: binding key '{key}' not found in baseline profile/facts")

        prov_caps = obj.get("provided_capabilities")
        if not isinstance(prov_caps, list) or not all(isinstance(c, str) and SNAKE_CAP_RE.match(c) for c in prov_caps):
            errors.append(f"{rel}: 'provided_capabilities' must be a list of snake_case capability tags")

        by_id[ext_id] = {"rel": rel, "depends": list(depends), "group": group}
        items.append((ext_id, group, rel, raw))

    # Validate dependency existence, group consistency & DAG acyclicity via Kahn's algorithm
    indegree: Dict[str, int] = {eid: 0 for eid in by_id}
    adj: Dict[str, List[str]] = {eid: [] for eid in by_id}
    for eid, meta in sorted(by_id.items()):
        for dep in meta["depends"]:
            if dep not in by_id:
                errors.append(f"{meta['rel']}: unknown dependency '{dep}' in 'depends'")
                continue
            if by_id[dep]["group"] != meta["group"]:
                errors.append(
                    f"{meta['rel']}: extension '{eid}' ({meta['group']}) cannot depend on '{dep}' ({by_id[dep]['group']})"
                )
            adj[dep].append(eid)
            indegree[eid] += 1

    heap = [eid for eid, deg in indegree.items() if deg == 0]
    heapq.heapify(heap)
    visited = 0
    while heap:
        cur = heapq.heappop(heap)
        visited += 1
        for nxt in adj[cur]:
            indegree[nxt] -= 1
            if indegree[nxt] == 0:
                heapq.heappush(heap, nxt)
    if visited != len(by_id):
        cycled = sorted(eid for eid, deg in indegree.items() if deg > 0)
        errors.append(f"Cyclic extension dependency detected among: {', '.join(cycled)}")

    items.sort(key=lambda t: t[0])
    return items, errors


def format_byte_array(name: str, data: bytes) -> str:
    # Null-terminated byte array so `reinterpret_cast<const char*>` is also a valid C string.
    buf = data + b"\x00"
    lines = [f"static constexpr uint8_t {name}[{len(buf)}] = {{"]
    for i in range(0, len(buf), 16):
        chunk = buf[i : i + 16]
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",")
    lines.append("};")
    return "\n".join(lines)


def generate_header(ext_root: pathlib.Path, out_file: pathlib.Path) -> int:
    items, errors = validate_extension_manifests(ext_root)
    if errors:
        for e in errors:
            print(f"[FAIL] {e}", file=sys.stderr)
        return 1

    out_file.parent.mkdir(parents=True, exist_ok=True)
    parts: List[str] = [
        "#pragma once",
        "// Auto-generated from extensions/*/mod.json by tools/pack_extension_manifests.py (M10.3).",
        "// Do not edit by hand; update extensions/<name>/mod.json instead.",
        "",
        "#include <cstddef>",
        "#include <cstdint>",
        "",
        "namespace ark::runtime::first_party_ext_detail {",
        "",
        "struct EmbeddedExtensionManifest {",
        "    const char* id;",
        "    const char* extension_group;",
        "    const uint8_t* json_data;",
        "    size_t json_size;",
        "};",
        "",
    ]

    for idx, (ext_id, _grp, rel, raw) in enumerate(items):
        parts.append(f"// {rel} ({ext_id}, {len(raw)} bytes)")
        parts.append(format_byte_array(f"kManifestJson_{idx}", raw))
        parts.append("")

    parts.append(f"static constexpr EmbeddedExtensionManifest kManifests[{max(1, len(items))}] = {{")
    if items:
        for idx, (ext_id, grp, _rel, raw) in enumerate(items):
            parts.append(
                f'    {{"{ext_id}", "{grp}", kManifestJson_{idx}, {len(raw)}u}},'
            )
    else:
        parts.append('    {"", "", nullptr, 0u},')
    parts.append("};")
    parts.append(f"static constexpr size_t kManifestCount = {len(items)}u;")
    parts.append("")
    parts.append("} // namespace ark::runtime::first_party_ext_detail")
    parts.append("")

    content = "\n".join(parts)
    if not (out_file.exists() and out_file.read_text(encoding="utf-8") == content):
        out_file.write_text(content, encoding="utf-8")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Validate and bundle first-party extension Manifest v3 files")
    ap.add_argument("--src", default=str(REPO_ROOT / "extensions"), help="Path to extensions/ directory")
    ap.add_argument("--out", help="Output C++ header path")
    ap.add_argument("--check", action="store_true", help="Validate manifests only (no output file)")
    args = ap.parse_args()

    ext_root = pathlib.Path(args.src)
    if args.check or not args.out:
        items, errors = validate_extension_manifests(ext_root)
        if errors:
            for e in errors:
                print(f"[FAIL] {e}", file=sys.stderr)
            return 1
        print(f"[PASS] First-party extension manifests (v3): {len(items)}/{len(items)} validated (DAG acyclic, all binding keys verified)")
        return 0
    return generate_header(ext_root, pathlib.Path(args.out))


if __name__ == "__main__":
    sys.exit(main())
