"""Estimate the startup binding gates from the authoritative module manifests."""

from __future__ import annotations

import json
from collections import defaultdict

from gen_module_topology import REPO_ROOT, discover_and_validate_manifests
from rtti_dumper.binding_relocation import RelocationImage


def unknown_runtime_symbols(image: RelocationImage, baseline: dict) -> dict:
    """The C++ unknown-build path uses the embedded baseline's explicit relocation hints."""
    relocated = {}
    owners = defaultdict(set)
    for name, symbol in baseline["symbols"].items():
        if "relocation" not in symbol or symbol.get("disabled"):
            continue
        _, address = image.resolve(symbol)
        if address is not None:
            owners[address].add(int(symbol["rva"], 0))
            relocated[name] = address
    return {
        name: {"rva": hex(address)}
        for name, address in relocated.items() if len(owners[address]) == 1
    }


def binding_coverage(profile: dict, rtti_names: set[str]) -> dict:
    specs, errors = discover_and_validate_manifests()
    if errors:
        raise ValueError("Invalid runtime manifests: " + "\n".join(errors))
    extensions = [
        json.loads(path.read_bytes()) for path in sorted((REPO_ROOT / "extensions").glob("*/mod.json"))
    ]

    def has_key(key: str) -> bool:
        kind, _, name = key.partition(":")
        if kind == "rtti":
            return name in rtti_names or profile.get("rtti_aliases", {}).get(name) in rtti_names
        section = {
            "symbol": "symbols",
            "code_patch": "code_patches",
            "vtable_slot": "vtable_slots",
            "struct_offset": "struct_offsets",
            "data_rva": "data_rvas",
        }[kind]
        entry = profile.get(section, {})
        if section == "symbols":
            symbol = entry.get(name, {})
            return not symbol.get("disabled") and bool(symbol.get("rva"))
        if section == "code_patches":
            patch = entry.get(name, {})
            return not patch.get("disabled") and bool(patch.get("sites"))
        return name in entry

    def node(
        node_id: str,
        kind: str,
        keys: list[str] | tuple[str, ...],
        caps: list[str] | tuple[str, ...],
        cap_keys_map: dict[str, tuple[str, ...]] | None = None,
    ) -> dict:
        missing_common = [key for key in keys if not has_key(key)]
        cap_statuses: dict[str, dict] = {}
        passed_caps_node: list[str] = []
        blocked_caps_node: list[str] = []
        for cap in caps:
            extra_keys = (cap_keys_map or {}).get(cap, ())
            missing_cap = list(missing_common)
            for key in extra_keys:
                if key not in missing_cap and not has_key(key):
                    missing_cap.append(key)
            active = not missing_cap
            cap_statuses[cap] = {
                "active": active,
                "missing_bindings": missing_cap,
            }
            if active:
                passed_caps_node.append(cap)
            else:
                blocked_caps_node.append(cap)
        return {
            "id": node_id,
            "kind": kind,
            "capabilities": list(caps),
            "passed_capabilities": passed_caps_node,
            "blocked_capabilities": blocked_caps_node,
            "capability_statuses": cap_statuses,
            "missing_bindings": missing_common,
            "blocked_dependencies": [],
        }

    nodes = [
        node(
            spec.id,
            "kernel",
            spec.required_binding_keys,
            spec.provided_capabilities,
            dict(spec.capability_binding_keys),
        )
        for spec in specs
        if spec.kind in ("kernel", "extension")
    ]
    extensions_by_id = {entry["id"]: entry for entry in extensions if entry.get("enabled", True)}
    external_nodes = {}

    def evaluate_extension(extension_id: str) -> dict:
        manifest = extensions_by_id[extension_id]
        if extension_id not in external_nodes:
            entry = node(extension_id, "extension", manifest["required_binding_keys"], manifest["provided_capabilities"])
            external_nodes[extension_id] = entry
            for dep in manifest["depends"]:
                if dep not in extensions_by_id:
                    entry["blocked_dependencies"].append(dep)
                else:
                    required = evaluate_extension(dep)
                    if required["missing_bindings"] or required["blocked_dependencies"]:
                        entry["blocked_dependencies"].append(dep)
            if entry["blocked_dependencies"]:
                entry["passed_capabilities"] = []
                entry["blocked_capabilities"] = list(entry["capabilities"])
                for cap in entry["capabilities"]:
                    entry["capability_statuses"][cap]["active"] = False
        return external_nodes[extension_id]

    nodes.extend(evaluate_extension(extension_id) for extension_id in extensions_by_id)
    passed = [entry for entry in nodes if not entry["missing_bindings"] and not entry["blocked_dependencies"]]
    passed_caps = {cap for entry in passed for cap in entry["passed_capabilities"]}
    all_caps = {cap for entry in nodes for cap in entry["capabilities"]}
    return {
        "stage": "declared_binding_preflight",
        "passed_kernel": sum(entry["kind"] == "kernel" for entry in passed),
        "blocked_kernel": sum(entry["kind"] == "kernel" for entry in nodes) - sum(entry["kind"] == "kernel" for entry in passed),
        "passed_extensions": sum(entry["kind"] == "extension" for entry in passed),
        "blocked_extensions": len(external_nodes) - sum(entry["kind"] == "extension" for entry in passed),
        "passed_capabilities": sorted(passed_caps),
        "blocked_capabilities": sorted(all_caps - passed_caps),
        "nodes": nodes,
    }
