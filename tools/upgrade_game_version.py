#!/usr/bin/env python3
"""
ArkModLoader Scripted Game Version Upgrade Pipeline.

Automates evidence collection and validation for docs/GAME_VERSION_UPGRADE_SOP.md:
  1. `analyze`: Diffs RTTI/vtables between baseline and target ELF64 AArch64 binary,
     flags vtable shifts & new ResultScene/SpecialScene classes (official *.lowiro.com
     isolation audit), relocates seeded symbols and reports unique 16B candidates
     with collision & >=16B inline-hook safety checks, verifies
     `code_patches` instruction words, and emits:
       - `rtti_new.json`
       - `migration_report.json`
       - `MIGRATION_REPORT.md` (human-reviewable SOP checklist)
       - `<profile_id>.profile.draft.json` (Schema v2 draft, unresolved marked disabled)
  2. `finalize`: Validates a human-reviewed Schema v2/v3 `.profile.json` live against
     the target `.so` (Build-ID, 16B prologues, zero RVA collision, inline safety,
     `code_patches` words, RTTI targets), generates a zero-proprietary-byte `.facts.json`
     snapshot, and optionally builds & cryptographically verifies a signed
     `package_type: "profile"` `.amod` package.
  3. `--self-test`: Runs an end-to-end synthetic AArch64 ELF upgrade + tamper rejection
     test with zero proprietary bytes (suitable for CI).

Usage:
  python tools/upgrade_game_version.py analyze --new-so <new.so> --out-dir <dir> \\
    [--old-so <old.so> | --old-rtti <old.json>] [--base-profile <base.profile.json>] \\
    [--game-version 7.4.0]
  python tools/upgrade_game_version.py finalize --profile <reviewed.profile.json> \\
    --so <new.so> [--out-facts <out.facts.json>] \\
    [--sign-key <key.priv.json> --out-amod <out.amod> --version 1.0.0]
  python tools/upgrade_game_version.py --self-test
"""

from __future__ import annotations

import argparse
import copy
import hashlib
import json
import pathlib
import re
import struct
import sys
import tempfile
from dataclasses import dataclass
from functools import lru_cache
from typing import Any, Dict, List, Optional, Tuple

TOOLS_DIR = pathlib.Path(__file__).resolve().parent
REPO_ROOT = TOOLS_DIR.parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from amod_packager import cmd_keygen, pack_profile_amod, verify_amod  # noqa: E402
from arkbind_codegen import read_sources as read_arkbind  # noqa: E402
from binding_coverage import binding_coverage, unknown_runtime_symbols  # noqa: E402
from gen_binding_facts_snapshot import (  # noqa: E402
    _is_inline_prologue_safe,
    check_no_proprietary_keys,
    collect_declared_rtti_targets,
    collect_inline_hooked_members,
    compute_layout_digest,
    discover_local_so_by_build_id,
    discover_profile_paths,
    facts_path_for_profile,
    generate_facts,
    summarize_code_patches_non_proprietary,
)
from gen_binding_profile import (  # noqa: E402
    DEFAULT_PROFILE_JSON,
    PROFILES_DIR,
    binding_declarations,
    require_reviewed_profile,
    validate_code_patches_section,
)
from rtti_dumper.binding_relocation import (  # noqa: E402
    GAME_MODEL_DELEGATE_SLOTS,
    RelocationImage,
    game_model_delegate_slot_targets,
    verify_game_model_delegate_thunks,
)
from rtti_dumper.dump_rtti import Elf64AArch64Analyzer, open_binary_analyzer  # noqa: E402
from rtti_dumper.function_relocation import FunctionIndex, FunctionRelocator  # noqa: E402
from rtti_dumper.layout_relocation import (  # noqa: E402
    EXTRA_FIELD_GETTERS,
    FIELD_OWNERS,
    GROUP_OWNERS,
    NODE_FIELD_GETTERS,
    recover_aligned_struct_offsets,
    recover_node_offsets,
    recover_primary_slots,
)

ISOLATION_SENSITIVE_SUBSTRINGS = (
    "ResultScene",
    "ResultPanel",
    "ScorePolicy",
    "LifeBar",
    "Konzetsu",
    "CourseResult",
    "Online",
)


def _write_json(path: pathlib.Path, obj: Any) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(obj, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def _sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


@lru_cache(maxsize=1)
def _arkbind_bases() -> dict[str, str]:
    return {name: cls.base for name, cls in read_arkbind().classes.items() if cls.access != "forbidden"}


def _inline_hooked_symbols() -> set[str]:
    members = collect_inline_hooked_members()
    return {sym for _, member, sym in binding_declarations() if member in members}


def _find_unique_exact_prologue(
    text: bytes, text_addr: int, prologue: bytes
) -> Tuple[str, Optional[int]]:
    if len(prologue) != 16 or not text:
        return "unresolved", None
    hit: Optional[int] = None
    pos = text.find(prologue)
    while pos != -1:
        rva = text_addr + pos
        if rva > 0 and rva % 4 == 0:
            if hit is not None:
                return "ambiguous", None
            hit = rva
        pos = text.find(prologue, pos + 1)
    if hit is None:
        return "unresolved", None
    return "exact_16b_unique", hit


def _load_old_rtti_counts(
    base_profile_path: pathlib.Path,
    old_elf: Optional[Elf64AArch64Analyzer],
    old_rtti_json: Optional[pathlib.Path],
    build_id: str,
) -> Tuple[str, Dict[str, Optional[int]], List[str]]:
    """Return (old_source_label, class_name -> vfunc_count, old_special_scenes)."""
    if old_elf is not None:
        if old_elf.get_build_id().lower() != build_id:
            raise ValueError(f"Source ELF {old_elf.path} Build-ID does not match the base profile")
        vtables = old_elf.extract_rtti_vtables()
        counts = {name: int(vt.vfunc_count) for name, vt in vtables.items()}
        specials = sorted(name for name in vtables if name.startswith("SpecialScene"))
        return f"elf:{old_elf.path.name} (build_id={old_elf.get_build_id()})", counts, specials

    if old_rtti_json is not None:
        doc = json.loads(old_rtti_json.read_text(encoding="utf-8"))
        bid = doc.get("binary", {}).get("build_id", "")
        if bid.lower() != build_id:
            raise ValueError(f"Source RTTI report {old_rtti_json} Build-ID does not match the base profile")
        classes = doc.get("classes", {})
        counts = {
            name: int(info["vfunc_count"])
            for name, info in classes.items()
            if isinstance(info, dict) and "vfunc_count" in info
        }
        specials = sorted(name for name in classes if name.startswith("SpecialScene"))
        return f"rtti_json:{old_rtti_json.name} (build_id={bid})", counts, specials

    facts_path = facts_path_for_profile(base_profile_path)
    if facts_path.is_file():
        facts = json.loads(facts_path.read_text(encoding="utf-8"))
        rtti_cls = facts.get("rtti_classes", {})
        counts = {
            name: (int(info["vfunc_count"]) if info.get("vfunc_count") is not None else None)
            for name, info in rtti_cls.items()
            if isinstance(info, dict)
        }
        specials = list(facts.get("special_scenes", []))
        return f"facts:{facts_path.name}", counts, specials

    return "none", {}, []


def _affected_vtable_slot_keys(
    base_profile: Dict[str, Any], changed_classes: List[Dict[str, Any]]
) -> List[str]:
    changed_names = [c["name"] for c in changed_classes]
    if not changed_names:
        return []
    affected: List[str] = []
    for key in sorted(base_profile.get("vtable_slots", {}).keys()):
        prefix = key.split(".", 1)[0]
        stem = prefix.removesuffix("Slots").removesuffix("Seams")
        for cname in changed_names:
            if stem and (stem.lower() in cname.lower() or cname.lower() in stem.lower()):
                affected.append(key)
                break
    return affected


def local_references(platform: str = "android-arm64") -> dict[str, tuple[pathlib.Path, pathlib.Path]]:
    binaries = discover_local_so_by_build_id()
    references = {}
    for path in discover_profile_paths():
        profile = json.loads(path.read_bytes())
        build_id = profile.get("build_id", "").lower()
        if profile.get("platform") == platform and build_id in binaries:
            require_reviewed_profile(profile)
            references[build_id] = path, binaries[build_id]
    return references


@dataclass
class ReferenceSelection:
    profile: pathlib.Path
    binary: pathlib.Path
    indexes: tuple[FunctionIndex, FunctionIndex] | None
    votes: dict[str, dict[str, int]]


def select_reference(
    new_so: pathlib.Path, *, use_function_evidence: bool,
    cached_indexes: dict[str, FunctionIndex] | None = None,
) -> ReferenceSelection | None:
    """Rank local reviewed builds by corroborated bindings and then by RTTI distance."""
    target = open_binary_analyzer(new_so)
    target_platform = "ios-arm64" if type(target).__name__.startswith("MachO") else "android-arm64"
    target_classes = target.extract_rtti_vtables()
    cached_indexes = cached_indexes or {}
    target_index = cached_indexes.get(target.get_build_id())
    best_rank = None
    best = None
    votes: dict[str, dict[str, int]] = {}
    for build_id, (profile, old_so) in sorted(local_references(target_platform).items()):
        if build_id == target.get_build_id():
            continue
        source_index = cached_indexes.get(build_id)
        reference = source_index.elf if source_index is not None else open_binary_analyzer(old_so)
        if reference.same_loaded_image(target):
            return ReferenceSelection(profile, old_so, None, {})
        old_classes = reference.extract_rtti_vtables()
        distance = len(old_classes.keys() ^ target_classes.keys())
        changed_slots = sum(
            old_classes[name].vfunc_count != target_classes[name].vfunc_count
            for name in old_classes.keys() & target_classes.keys()
        )
        corroborated = 0
        indexes = None
        if use_function_evidence:
            if target_index is None:
                target_index = FunctionIndex(target)
            if source_index is None:
                source_index = FunctionIndex(reference)
            indexes = source_index, target_index
            matcher = FunctionRelocator(*indexes, arkbind_bases=_arkbind_bases())
            for name, entry in json.loads(profile.read_bytes())["symbols"].items():
                if entry.get("disabled") or "relocation" in entry or name in GAME_MODEL_DELEGATE_SLOTS:
                    continue
                address = int(entry["rva"], 0)
                evidence, relocated = matcher.resolve(address)
                if relocated is not None and not evidence.endswith("_review_required"):
                    if reference.read_code_at(address, 16) == bytes.fromhex(entry["bytes"]):
                        corroborated += 1
                        votes.setdefault(name, {})[build_id] = relocated
        rank = (-corroborated, distance, changed_slots, build_id)
        if best_rank is None or rank < best_rank:
            best_rank = rank
            best = ReferenceSelection(profile, old_so, indexes, votes)
    return best


def reconcile_reference_votes(evidence: str, rva: int | None, votes: dict[str, int]) -> tuple[str, int | None]:
    if evidence.endswith("_conflict") or evidence.startswith("conflicting_"):
        return evidence, None
    strong = rva is not None and evidence != "exact_16b_unique" and not evidence.endswith("_review_required")
    choices = set(votes.values())
    if strong:
        choices.add(rva)
    if len(choices) > 1:
        return "conflicting_reference_bindings", None
    if not strong and len(votes) >= 2:
        return "reference_consensus", next(iter(choices))
    return evidence, rva


@dataclass
class UpgradeAnalysis:
    draft_profile: Dict[str, Any]
    report: Dict[str, Any]
    rtti_report: Dict[str, Any]
    profile_id: str
    build_id: str
    platform: str
    arch: str
    base_profile: Dict[str, Any]
    new_vtables: Dict[str, Any]
    same_loaded_image: bool


@dataclass
class AutoAdaptResult:
    profile: Dict[str, Any]
    profile_id: str
    profile_filename: str
    build_id: str
    platform: str
    arch: str
    base_profile_id: str
    base_profile_path: pathlib.Path
    used_old_binary: bool
    exact_match_path: Optional[pathlib.Path]
    relocated_symbols: int
    disabled_symbols: int
    total_symbols: int
    recovered_vtable_slots: int
    recovered_struct_offsets: int
    recovered_data_rvas: int
    verified_code_patches: int
    report: Dict[str, Any]


def _detect_binary_platform(analyzer: Any) -> Tuple[str, str]:
    if type(analyzer).__name__.startswith("MachO"):
        return "ios-arm64", "arm64"
    return "android-arm64", "arm64-v8a"


def _parse_version_tuple(version_str: str) -> Tuple[int, ...]:
    parts = [int(tok) for tok in re.findall(r"\d+", version_str or "")]
    return tuple(parts) if parts else (0,)


def find_matching_profile(
    platform: str,
    build_id: str,
    profiles_dir: Optional[pathlib.Path] = None,
) -> Optional[pathlib.Path]:
    """Return a reviewed *.profile.json in `profiles_dir` matching (platform, build_id)."""
    if not build_id:
        return None
    target_bid = build_id.lower()
    pdir = profiles_dir or PROFILES_DIR
    if not pdir.is_dir():
        return None
    for path in sorted(pdir.glob("*.profile.json")):
        try:
            prof = json.loads(path.read_text(encoding="utf-8"))
            require_reviewed_profile(prof)
        except Exception:
            continue
        if str(prof.get("platform", "")) == platform and str(prof.get("build_id", "")).lower() == target_bid:
            return path
    return None


def select_nearest_profile(
    target_analyzer: Any,
    *,
    profiles_dir: Optional[pathlib.Path] = None,
) -> Optional[pathlib.Path]:
    """Select the closest reviewed same-platform Profile even without a local baseline binary."""
    platform, _ = _detect_binary_platform(target_analyzer)
    target_bid = target_analyzer.get_build_id().lower()
    target_vtables = target_analyzer.extract_rtti_vtables()
    pdir = profiles_dir or PROFILES_DIR
    if not pdir.is_dir():
        return None

    best_rank: Optional[Tuple[int, int, int, Tuple[int, ...], str]] = None
    best_path: Optional[pathlib.Path] = None
    for path in sorted(pdir.glob("*.profile.json")):
        try:
            prof = json.loads(path.read_text(encoding="utf-8"))
            require_reviewed_profile(prof)
        except Exception:
            continue
        if str(prof.get("platform", "")) != platform:
            continue
        if str(prof.get("build_id", "")).lower() == target_bid:
            continue

        facts_p = facts_path_for_profile(path)
        has_facts = 0 if facts_p.is_file() else 1
        rtti_dist = 0
        slot_diff = 0
        if facts_p.is_file():
            try:
                facts = json.loads(facts_p.read_text(encoding="utf-8"))
                old_cls = facts.get("rtti_classes", {})
                if isinstance(old_cls, dict) and old_cls:
                    old_names = set(old_cls.keys())
                    new_names = set(target_vtables.keys())
                    rtti_dist = len(old_names ^ new_names)
                    slot_diff = sum(
                        1
                        for cname in old_names & new_names
                        if isinstance(old_cls[cname], dict)
                        and old_cls[cname].get("vfunc_count") is not None
                        and int(old_cls[cname]["vfunc_count"]) != int(target_vtables[cname].vfunc_count)
                    )
            except Exception:
                has_facts = 1

        ver_neg = tuple(-n for n in _parse_version_tuple(str(prof.get("game_version", ""))))
        rank = (has_facts, rtti_dist, slot_diff, ver_neg, path.name)
        if best_rank is None or rank < best_rank:
            best_rank = rank
            best_path = path
    return best_path


def _decode_direct_getter_standalone(
    analyzer: Any,
    address: int,
    opcode: int,
    scale: int,
) -> Optional[int]:
    if address <= 0:
        return None
    try:
        raw = analyzer.read_code_at(address, 8)
    except ValueError:
        return None
    first, last = struct.unpack("<II", raw)
    if (first & 0xFFC003FF) != opcode or last != 0xD65F03C0:
        return None
    return ((first >> 10) & 0xFFF) << scale


def _recover_standalone_rtti_layout(
    analyzer: Any,
    new_vtables: Dict[str, Any],
    base_profile: Dict[str, Any],
    existing_slots: Dict[str, int],
    existing_offsets: Dict[str, int],
) -> Tuple[Dict[str, int], Dict[str, int]]:
    """Recover unchanged-vtable slots & direct 8B Node/Widget getters directly from target RTTI."""
    slots = dict(existing_slots)
    offsets = dict(existing_offsets)
    base_slots = base_profile.get("vtable_slots", {})
    base_offsets = base_profile.get("struct_offsets", {})

    # 1. Recover live ExpectedSlotCount / *ExpectedSlots and preserve slots for unchanged-count owners.
    owner_count_keys: Dict[str, Tuple[str, int]] = {}
    for key, base_val in base_slots.items():
        group, _, field = key.partition(".")
        if field == "ExpectedSlotCount" or field.endswith("ExpectedSlots"):
            owner = GROUP_OWNERS.get(group) or next(
                (name for prefix, name in FIELD_OWNERS.items() if key.startswith(prefix)),
                None,
            )
            if owner and owner in new_vtables and isinstance(base_val, int):
                live_cnt = int(new_vtables[owner].vfunc_count)
                owner_count_keys[owner] = (key, base_val)
                if key not in slots and live_cnt > 0:
                    slots[key] = live_cnt

    unchanged_owners = {
        owner
        for owner, (_k, base_cnt) in owner_count_keys.items()
        if int(new_vtables[owner].vfunc_count) == base_cnt
    }
    for key, base_val in base_slots.items():
        if key in slots or not isinstance(base_val, int):
            continue
        group, _, field = key.partition(".")
        if field == "ExpectedSlotCount" or field.endswith("ExpectedSlots"):
            continue
        owner = GROUP_OWNERS.get(group) or next(
            (name for prefix, name in FIELD_OWNERS.items() if key.startswith(prefix)),
            None,
        )
        if owner in unchanged_owners and 0 <= base_val < len(new_vtables[owner].vfuncs):
            slots[key] = base_val

    # 2. Directly decode 8-byte single-instruction getters for cocos2d::Node & Widget fields.
    def _try_direct(owner: str, slot_key: str, off_key: str, opcode: int, scale: int) -> None:
        if off_key in offsets or off_key not in base_offsets:
            return
        if owner not in new_vtables or slot_key not in slots:
            return
        slot_idx = slots[slot_key]
        vfuncs = new_vtables[owner].vfuncs
        if not (0 <= slot_idx < len(vfuncs)):
            return
        val = _decode_direct_getter_standalone(analyzer, vfuncs[slot_idx], opcode, scale)
        if val is not None:
            offsets[off_key] = val

    node_owner = GROUP_OWNERS["CocosNodeSlots"]
    for field_name, (getter, opcode, scale) in NODE_FIELD_GETTERS.items():
        _try_direct(node_owner, f"CocosNodeSlots.{getter}", f"CocosNodeOffsets.{field_name}", opcode, scale)

    for off_key, (owner, slot_key, opcode, scale) in EXTRA_FIELD_GETTERS.items():
        _try_direct(owner, slot_key, off_key, opcode, scale)

    return slots, offsets


def analyze_binary_in_memory(
    new_so: pathlib.Path,
    base_profile_path: pathlib.Path = DEFAULT_PROFILE_JSON,
    old_so: Optional[pathlib.Path] = None,
    old_rtti_json: Optional[pathlib.Path] = None,
    game_version: str = "",
    profile_id_override: str = "",
    check_repo_rtti_targets: bool = True,
    function_relocation: bool = True,
    function_indexes: tuple[FunctionIndex, FunctionIndex] | None = None,
    reference_votes: dict[str, dict[str, int]] | None = None,
) -> UpgradeAnalysis:
    """Run full cross-version RTTI/vtable/symbol/layout analysis purely in memory (zero file writes)."""
    base_profile = json.loads(base_profile_path.read_text(encoding="utf-8"))
    require_reviewed_profile(base_profile)
    if base_profile.get("schema_version") not in (2, 3):
        raise ValueError(f"Base profile {base_profile_path} must use schema_version 2 or 3")

    new_elf = function_indexes[1].elf if function_indexes else open_binary_analyzer(new_so)
    new_build_id = new_elf.get_build_id().lower()
    if len(new_build_id) < 16:
        raise ValueError(f"Target binary {new_so} missing valid Build-ID / LC_UUID")
    new_sha256 = _sha256_hex(new_elf.data)
    new_vtables = new_elf.extract_rtti_vtables()
    new_report = new_elf.build_report(curated_only=False, include_vfuncs=False)

    old_elf = function_indexes[0].elf if function_indexes else None
    if old_elf is None and old_so is not None:
        old_elf = open_binary_analyzer(old_so)
    old_source, old_counts, old_specials = _load_old_rtti_counts(
        base_profile_path, old_elf, old_rtti_json, base_profile["build_id"].lower()
    )

    # 1. Step 1: RTTI diff, vtable count changes, required target audit & online-isolation scan
    added_classes = sorted(set(new_vtables.keys()) - set(old_counts.keys())) if old_counts else []
    removed_classes = sorted(set(old_counts.keys()) - set(new_vtables.keys())) if old_counts else []
    vtable_changes: List[Dict[str, Any]] = []
    for cname in sorted(set(old_counts.keys()) & set(new_vtables.keys())):
        old_cnt = old_counts[cname]
        new_cnt = int(new_vtables[cname].vfunc_count)
        if old_cnt is not None and old_cnt != new_cnt:
            vtable_changes.append(
                {"name": cname, "old": old_cnt, "new": new_cnt, "delta": new_cnt - old_cnt}
            )

    new_specials = sorted(name for name in new_vtables if name.startswith("SpecialScene"))
    added_specials = sorted(set(new_specials) - set(old_specials))
    removed_specials = sorted(set(old_specials) - set(new_specials))

    isolation_watch_added = [
        name
        for name in added_classes
        if any(sub.lower() in name.lower() for sub in ISOLATION_SENSITIVE_SUBSTRINGS)
    ]
    isolation_watch_vtable = [
        ch
        for ch in vtable_changes
        if any(sub.lower() in ch["name"].lower() for sub in ISOLATION_SENSITIVE_SUBSTRINGS)
    ]

    missing_core_rtti: List[str] = []
    missing_vn_rtti: List[str] = []
    if check_repo_rtti_targets:
        core_names, vn_names = collect_declared_rtti_targets()
        for _, rtti_name in core_names:
            needle = (
                (rtti_name.encode("ascii") + b"\x00")
                if (rtti_name.startswith("N") and rtti_name.endswith("E"))
                else f"{len(rtti_name)}{rtti_name}\x00".encode("ascii")
            )
            if needle not in new_elf.data:
                missing_core_rtti.append(rtti_name)
        for rtti_name in vn_names:
            needle = f"{len(rtti_name)}{rtti_name}\x00".encode("ascii")
            if needle not in new_elf.data:
                missing_vn_rtti.append(rtti_name)

    # 2. Step 2: Symbol relocation (RelocationImage seeds -> unique exact 16B prologue) + collision check
    reloc_image = RelocationImage(new_elf)
    matcher = None
    if old_elf is not None and function_relocation:
        matcher = FunctionRelocator(*(function_indexes or (FunctionIndex(old_elf), FunctionIndex(new_elf))),
                                    arkbind_bases=_arkbind_bases())
    inline_syms = _inline_hooked_symbols()
    symbol_results: Dict[str, Dict[str, Any]] = {}
    new_rva_owners: Dict[int, List[Tuple[str, Optional[int]]]] = {}
    scene = new_vtables.get("GameScene")
    delegate_offset = dict(scene.bases).get("GameModelDelegate") if scene else None
    delegate_layout = base_profile
    if delegate_offset is not None:
        delegate_layout = {
            **base_profile,
            "struct_offsets": {
                **base_profile.get("struct_offsets", {}),
                "GameplaySeams.GameModelDelegateOffset": delegate_offset,
            },
        }
    delegate_error = None
    try:
        delegate_targets = game_model_delegate_slot_targets(new_elf, delegate_layout)
    except (ValueError, KeyError) as exc:
        delegate_targets = {}
        delegate_error = str(exc)

    for sym_name, entry in sorted(base_profile.get("symbols", {}).items()):
        old_rva = int(entry["rva"], 0) if "rva" in entry and not entry.get("disabled") else None
        if entry.get("disabled"):
            symbol_results[sym_name] = {
                "status": "disabled",
                "evidence": "disabled_in_base",
                "old_rva": None,
                "new_rva": None,
                "inline_hooked": sym_name in inline_syms,
                "inline_safe": None,
            }
            continue

        evidence = "unresolved"
        found_rva: Optional[int] = None
        if sym_name in GAME_MODEL_DELEGATE_SLOTS:
            found_rva = delegate_targets.get(sym_name)
            evidence = "secondary_vtable" if found_rva is not None else "secondary_vtable_unresolved"
        elif "relocation" in entry:
            evidence, found_rva = reloc_image.resolve(entry)
        elif "bytes" in entry:
            prologue = bytes.fromhex(entry["bytes"])
            evidence, found_rva = _find_unique_exact_prologue(reloc_image.text, reloc_image.text_addr, prologue)

        if matcher is not None and old_rva is not None:
            expected = bytes.fromhex(entry["bytes"])
            if old_elf.read_code_at(old_rva, 16) != expected:
                raise ValueError(f"Source ELF prologue mismatch for '{sym_name}' @ 0x{old_rva:x}")
            required_target = delegate_targets.get(sym_name)
            body_evidence, body_rva = matcher.resolve(old_rva, required_target=required_target)
            if body_evidence.endswith("_ambiguous") or body_evidence == "function_structural_conflict":
                evidence, found_rva = body_evidence, None
            elif sym_name in GAME_MODEL_DELEGATE_SLOTS:
                if body_evidence == "function_body_and_secondary_vtable":
                    evidence, found_rva = body_evidence, body_rva
            elif "relocation" in entry:
                if found_rva is not None and body_rva is not None and found_rva != body_rva:
                    evidence, found_rva = "conflicting_relocation_evidence", None
                elif body_evidence.startswith("function_semantic_") and body_rva is not None:
                    evidence, found_rva = body_evidence, body_rva
            elif body_rva is not None:
                if (body_evidence.endswith("_review_required") and found_rva is not None
                        and found_rva != body_rva and matcher.target.containing(found_rva) == found_rva):
                    evidence, found_rva = "conflicting_relocation_evidence", None
                else:
                    evidence, found_rva = body_evidence, body_rva
            elif found_rva is not None and matcher.target.functions:
                old_start = matcher.source.containing(old_rva)
                new_start = matcher.target.containing(found_rva)
                if old_start is not None and (new_start is None or old_rva - old_start != found_rva - new_start):
                    evidence, found_rva = "prologue_without_matching_function_boundary", None
            elif found_rva is None and body_evidence != "no_function_bounds":
                evidence = body_evidence

        votes = (reference_votes or {}).get(sym_name, {})
        if (votes and not evidence.endswith("ambiguous") and "relocation" not in entry
                and sym_name not in GAME_MODEL_DELEGATE_SLOTS):
            evidence, found_rva = reconcile_reference_votes(evidence, found_rva, votes)

        inline_safe: Optional[bool] = None
        status = "needs_manual_disasm"
        if found_rva is not None:
            try:
                actual_16 = new_elf.read_code_at(found_rva, 16)
            except ValueError:
                evidence, found_rva = "outside_executable_section", None
            else:
                inline_safe = _is_inline_prologue_safe(actual_16)
                new_rva_owners.setdefault(found_rva, []).append((sym_name, old_rva))
                if evidence == "secondary_vtable":
                    status = "secondary_vtable_review_required"
                elif sym_name in inline_syms and not inline_safe:
                    status = "unsafe_inline_prologue"
                elif evidence == "exact_16b_unique":
                    status = "prologue_only_review_required"
                elif evidence.endswith("_review_required"):
                    status = evidence
                else:
                    status = "relocated"

        symbol_results[sym_name] = {
            "status": status,
            "evidence": evidence,
            "old_rva": f"0x{old_rva:x}" if old_rva is not None else None,
            "new_rva": f"0x{found_rva:x}" if found_rva is not None else None,
            "inline_hooked": sym_name in inline_syms,
            "inline_safe": inline_safe,
        }
        if votes:
            symbol_results[sym_name]["reference_votes"] = {build_id: hex(rva) for build_id, rva in votes.items()}

    # Zero-false-collision audit: distinct old RVAs MUST NOT collide onto the same new RVA
    collisions: List[Dict[str, Any]] = []
    for new_rva, owners in sorted(new_rva_owners.items()):
        distinct_old = {old_r for _, old_r in owners}
        if len(owners) > 1 and len(distinct_old) > 1:
            sym_names = [s for s, _ in owners]
            collisions.append({"new_rva": f"0x{new_rva:x}", "symbols": sym_names})
            for s in sym_names:
                symbol_results[s]["status"] = "collision_review_required"
                symbol_results[s]["new_rva"] = None

    inline_safety_failures = [
        sym
        for sym, info in symbol_results.items()
        if info["inline_hooked"] and info["inline_safe"] is False
    ]

    # Build draft symbols map (verified relocated symbols + disabled placeholders for manual review)
    draft_symbols: Dict[str, Any] = {}
    for sym_name, entry in sorted(base_profile.get("symbols", {}).items()):
        info = symbol_results[sym_name]
        if info["status"] == "relocated" and info["new_rva"] is not None:
            rva_int = int(info["new_rva"], 0)
            actual_16 = new_elf.read_code_at(rva_int, 16)
            sym_out: Dict[str, Any] = {
                "rva": info["new_rva"],
                "bytes": actual_16.hex(" "),
            }
            if "relocation" in entry:
                sym_out["relocation"] = entry["relocation"]
            draft_symbols[sym_name] = sym_out
        else:
            draft_symbols[sym_name] = {"disabled": True}
            info["disabled_reason"] = info["evidence"] if info["status"] == "needs_manual_disasm" else info["status"]

    # 3. Step 3: Verify `code_patches` descriptors against relocated symbols
    code_patch_audit: Dict[str, Dict[str, Any]] = {}
    draft_code_patches: Dict[str, Any] = {}
    for pname, pentry in sorted(base_profile.get("code_patches", {}).items()):
        if not isinstance(pentry, dict) or pentry.get("disabled"):
            code_patch_audit[pname] = {"status": "disabled", "sites": []}
            draft_code_patches[pname] = {"disabled": True, "sites": []}
            continue
        site_reports: List[Dict[str, Any]] = []
        all_ok = True
        for site in pentry.get("sites", []):
            sname = str(site["symbol"])
            off = int(site.get("word_offset", 0))
            exp_raw = site["expected_word"]
            exp_w = int(exp_raw, 0) if isinstance(exp_raw, str) else int(exp_raw)
            sinfo = symbol_results.get(sname)
            if (not sinfo or sinfo["status"] != "relocated" or not sinfo["new_rva"]
                    or sinfo["evidence"] == "reference_consensus"):
                all_ok = False
                site_reports.append(
                    {
                        "symbol": sname,
                        "word_offset": off,
                        "status": "reference_consensus_review_required"
                        if sinfo and sinfo["evidence"] == "reference_consensus" else "symbol_unresolved",
                        "expected_word": f"0x{exp_w:08x}",
                        "actual_word": None,
                    }
                )
                continue
            target_rva = int(sinfo["new_rva"], 0) + off
            try:
                actual_w, = struct.unpack("<I", new_elf.read_code_at(target_rva, 4, sections=(".text",)))
            except ValueError:
                all_ok = False
                site_reports.append(
                    {
                        "symbol": sname,
                        "word_offset": off,
                        "status": "out_of_range",
                        "expected_word": f"0x{exp_w:08x}",
                        "actual_word": None,
                    }
                )
                continue
            matched = actual_w == exp_w
            if not matched:
                all_ok = False
            site_reports.append(
                {
                    "symbol": sname,
                    "word_offset": off,
                    "target_rva": f"0x{target_rva:x}",
                    "status": "verified_match" if matched else "opcode_changed_review_required",
                    "expected_word": f"0x{exp_w:08x}",
                    "actual_word": f"0x{actual_w:08x}",
                }
            )
        code_patch_audit[pname] = {
            "status": "verified" if all_ok else "review_required",
            "sites": site_reports,
        }
        if all_ok:
            draft_code_patches[pname] = pentry
        else:
            draft_code_patches[pname] = {"disabled": True, "sites": pentry.get("sites", [])}

    affected_vtable_keys = _affected_vtable_slot_keys(base_profile, vtable_changes)
    platform = str(base_profile["platform"])
    arch = str(base_profile["arch"])
    profile_id = profile_id_override or f"{platform}-{new_build_id[:8]}"
    base_data_rvas = {
        name: int(rva, 0) if isinstance(rva, str) else rva for name, rva in base_profile.get("data_rvas", {}).items()
    }
    data_matches = matcher.resolve_data(set(base_data_rvas.values())) if matcher else {}
    source_slots = base_profile.get("vtable_slots", {})
    recovered_slots = {}
    draft_offsets = {"GameplaySeams.GameModelDelegateOffset": delegate_offset} if delegate_offset is not None else {}
    if old_elf is not None and matcher is not None:
        old_vtables = old_elf.extract_rtti_vtables()
        recovered_slots = recover_primary_slots(old_vtables, new_vtables, source_slots, matcher)
        aligned_offsets, _ = recover_aligned_struct_offsets(
            old_vtables, new_vtables, base_profile, symbol_results, matcher,
        )
        draft_offsets.update(aligned_offsets)
        draft_offsets.update(recover_node_offsets(
            old_vtables, new_vtables, source_slots, recovered_slots,
            base_profile.get("struct_offsets", {}), matcher,
        ))
        if delegate_offset is not None:
            draft_offsets["GameplaySeams.GameModelDelegateOffset"] = delegate_offset
        for name, old_table in old_vtables.items():
            target_table = new_vtables.get(name)
            if target_table and old_table.vtable_vaddr in base_data_rvas.values():
                data_matches[old_table.vtable_vaddr] = "rtti_vtable_address", target_table.vtable_vaddr
    draft_data_rvas = {key: hex(data_matches[rva][1]) for key, rva in base_data_rvas.items() if rva in data_matches}
    for name, slot_key in GAME_MODEL_DELEGATE_SLOTS.items():
        info = symbol_results.get(name, {})
        if info.get("status") == "relocated" and info.get("evidence") == "function_body_and_secondary_vtable":
            recovered_slots[slot_key] = {
                "value": source_slots[slot_key],
                "owner": "GameScene",
                "evidence": info["evidence"],
            }
    draft_slots = {key: record["value"] for key, record in recovered_slots.items()}

    draft_profile: Dict[str, Any] = {
        "schema_version": 2,
        "review_required": True,
        "profile_id": profile_id,
        "platform": platform,
        "arch": arch,
        "build_id": new_build_id,
        "game_version": game_version or f"draft-{new_build_id[:8]}",
        "rtti_aliases": base_profile.get("rtti_aliases", {}),
        "platform_symbols": base_profile.get("platform_symbols", {}),
        "vtable_slots": draft_slots,
        "struct_offsets": draft_offsets,
        "data_rvas": draft_data_rvas,
        "symbols": draft_symbols,
        "code_patches": draft_code_patches,
    }

    relocated_cnt = sum(1 for v in symbol_results.values() if v["status"] == "relocated")
    total_syms = len(symbol_results)
    unresolved_syms = sorted(
        sym for sym, info in symbol_results.items() if info["status"] != "relocated" and info["status"] != "disabled"
    )

    migration_report: Dict[str, Any] = {
        "pipeline_schema": 1,
        "base_profile_id": base_profile.get("profile_id", ""),
        "base_build_id": base_profile.get("build_id", ""),
        "old_rtti_source": old_source,
        "target": {
            "profile_id": profile_id,
            "platform": platform,
            "arch": arch,
            "build_id": new_build_id,
            "game_version": draft_profile["game_version"],
            "binary_sha256": new_sha256,
            "binary_size_bytes": len(new_elf.data),
            "total_live_vtables": len(new_vtables),
        },
        "rtti_diff": {
            "added_classes_count": len(added_classes),
            "removed_classes_count": len(removed_classes),
            "added_classes": added_classes,
            "removed_classes": removed_classes,
            "vtable_count_changes": vtable_changes,
            "special_scenes_count": len(new_specials),
            "added_special_scenes": added_specials,
            "removed_special_scenes": removed_specials,
            "missing_core_rtti_targets": missing_core_rtti,
            "missing_vn_rtti_targets": missing_vn_rtti,
        },
        "online_isolation_audit": {
            "added_sensitive_classes": isolation_watch_added,
            "changed_sensitive_vtables": isolation_watch_vtable,
            "data_rva_review_keys": sorted(
                k for k in base_profile.get("data_rvas", {}) if "OnlineIsolation" in k
            ),
        },
        "symbol_relocation": {
            "relocated_count": relocated_cnt,
            "total_count": total_syms,
            "unresolved_count": len(unresolved_syms),
            "collisions": collisions,
            "inline_safety_failures": inline_safety_failures,
            "unresolved_symbols": unresolved_syms,
            "symbols": symbol_results,
            "source_function_bounds": len(matcher.source.functions) if matcher else 0,
            "target_function_bounds": len(matcher.target.functions) if matcher else 0,
        },
        "code_patches": code_patch_audit,
        "layout_review": {
            "affected_vtable_slot_keys": affected_vtable_keys,
            "game_model_delegate_rtti_offset": delegate_offset,
            "game_model_delegate_error": delegate_error,
            "base_vtable_slots": base_profile.get("vtable_slots", {}),
            "recovered_vtable_slots": recovered_slots,
            "base_struct_offsets": base_profile.get("struct_offsets", {}),
            "recovered_struct_offsets": draft_offsets,
            "base_data_rvas": base_profile.get("data_rvas", {}),
            "recovered_data_rvas": {
                key: {"rva": draft_data_rvas[key], "evidence": data_matches[rva][0]}
                for key, rva in base_data_rvas.items() if key in draft_data_rvas
            },
            "data_rva_count": len(base_profile.get("data_rvas", {})),
            "struct_offset_count": len(base_profile.get("struct_offsets", {})),
            "unresolved_vtable_slots": sorted(source_slots.keys() - draft_slots.keys()),
            "unresolved_struct_offsets": sorted(base_profile.get("struct_offsets", {}).keys() - draft_offsets.keys()),
            "unresolved_data_rvas": sorted(base_data_rvas.keys() - draft_data_rvas.keys()),
        },
    }
    if check_repo_rtti_targets:
        baseline = (
            base_profile
            if platform == "ios-arm64"
            else json.loads(DEFAULT_PROFILE_JSON.read_bytes())
        )
        direct_symbols = unknown_runtime_symbols(reloc_image, baseline)
        migration_report["binding_coverage"] = {
            "direct_unknown_runtime": {
                "relocated_symbols": len(direct_symbols),
                **binding_coverage({"symbols": direct_symbols}, set(new_vtables)),
            },
            "draft_bindings_review_required": binding_coverage(draft_profile, set(new_vtables)),
        }

    same_loaded_image = bool(old_elf is not None and old_elf.same_loaded_image(new_elf))
    return UpgradeAnalysis(
        draft_profile=draft_profile,
        report=migration_report,
        rtti_report=new_report,
        profile_id=profile_id,
        build_id=new_build_id,
        platform=platform,
        arch=arch,
        base_profile=base_profile,
        new_vtables=new_vtables,
        same_loaded_image=same_loaded_image,
    )


def analyze_upgrade(
    new_so: pathlib.Path,
    out_dir: pathlib.Path,
    base_profile_path: pathlib.Path = DEFAULT_PROFILE_JSON,
    old_so: Optional[pathlib.Path] = None,
    old_rtti_json: Optional[pathlib.Path] = None,
    game_version: str = "",
    profile_id_override: str = "",
    check_repo_rtti_targets: bool = True,
    function_relocation: bool = True,
    emit_compatible_profile: bool = False,
    function_indexes: tuple[FunctionIndex, FunctionIndex] | None = None,
    reference_votes: dict[str, dict[str, int]] | None = None,
) -> Dict[str, Any]:
    analysis = analyze_binary_in_memory(
        new_so=new_so,
        base_profile_path=base_profile_path,
        old_so=old_so,
        old_rtti_json=old_rtti_json,
        game_version=game_version,
        profile_id_override=profile_id_override,
        check_repo_rtti_targets=check_repo_rtti_targets,
        function_relocation=function_relocation,
        function_indexes=function_indexes,
        reference_votes=reference_votes,
    )

    out_dir.mkdir(parents=True, exist_ok=True)
    rtti_out = out_dir / "rtti_new.json"
    report_json_out = out_dir / "migration_report.json"
    report_md_out = out_dir / "MIGRATION_REPORT.md"
    draft_out = out_dir / f"{analysis.profile_id}.profile.draft.json"

    _write_json(rtti_out, analysis.rtti_report)
    _write_json(report_json_out, analysis.report)
    _write_json(draft_out, analysis.draft_profile)
    report_md_out.write_text(
        render_migration_markdown(analysis.report, draft_out.name), encoding="utf-8"
    )

    verified_profile_path = None
    if emit_compatible_profile and analysis.same_loaded_image:
        # Byte-identical loaded images carry every source symbol and layout fact together.
        # Run the normal live verifier before publishing the Profile and its facts.
        verified_name = f"{analysis.profile_id}.profile.json"
        with tempfile.TemporaryDirectory(dir=out_dir) as staging:
            verified = dict(
                analysis.base_profile,
                build_id=analysis.build_id,
                profile_id=analysis.profile_id,
                game_version=analysis.draft_profile["game_version"],
            )
            staged_profile = pathlib.Path(staging) / verified_name
            _write_json(staged_profile, verified)
            result = finalize_upgrade(staged_profile, new_so)
            verified_profile_path = out_dir / verified_name
            pathlib.Path(result["facts_path"]).replace(facts_path_for_profile(verified_profile_path))
            staged_profile.replace(verified_profile_path)

    return {
        "report": analysis.report,
        "draft_path": draft_out,
        "report_json_path": report_json_out,
        "report_md_path": report_md_out,
        "rtti_path": rtti_out,
        "verified_profile_path": verified_profile_path,
    }


def auto_adapt_binary(
    target_binary: pathlib.Path,
    *,
    base_profile_path: Optional[pathlib.Path] = None,
    old_binary: Optional[pathlib.Path] = None,
    profiles_dir: Optional[pathlib.Path] = None,
    game_version: str = "",
    use_function_evidence: bool = True,
    check_exact_match: bool = True,
) -> AutoAdaptResult:
    """
    Generate a fail-closed Schema v3 `auto-<short_id>.profile.json` purely in memory for an
    unknown Android ELF or iOS Mach-O game binary.

    - Exact match in `profiles_dir` (when `base_profile_path` is omitted) returns immediately.
    - High-confidence uniquely relocated symbols, verified `code_patches`, and verified RTTI /
      direct-getter `Node`/`Widget` offsets are enabled.
    - Low-confidence, prologue-only, colliding, inline-unsafe, or ambiguous entries are forced
      to `{"disabled": true}`.
    """
    analyzer = open_binary_analyzer(target_binary)
    platform, arch = _detect_binary_platform(analyzer)
    build_id = analyzer.get_build_id().lower()
    if len(build_id) < 16:
        raise ValueError(f"Target binary {target_binary} missing valid Build-ID / LC_UUID")
    short_id = build_id[:8]

    if check_exact_match and base_profile_path is None:
        exact = find_matching_profile(platform, build_id, profiles_dir=profiles_dir)
        if exact is not None:
            prof = json.loads(exact.read_text(encoding="utf-8"))
            syms = prof.get("symbols", {})
            enabled = sum(1 for v in syms.values() if isinstance(v, dict) and not v.get("disabled"))
            disabled = len(syms) - enabled
            verified_cp = sum(
                1 for v in prof.get("code_patches", {}).values() if isinstance(v, dict) and not v.get("disabled")
            )
            return AutoAdaptResult(
                profile=prof,
                profile_id=str(prof.get("profile_id", exact.stem)),
                profile_filename=exact.name,
                build_id=build_id,
                platform=platform,
                arch=arch,
                base_profile_id=str(prof.get("profile_id", exact.stem)),
                base_profile_path=exact,
                used_old_binary=False,
                exact_match_path=exact,
                relocated_symbols=enabled,
                disabled_symbols=disabled,
                total_symbols=len(syms),
                recovered_vtable_slots=len(prof.get("vtable_slots", {})),
                recovered_struct_offsets=len(prof.get("struct_offsets", {})),
                recovered_data_rvas=len(prof.get("data_rvas", {})),
                verified_code_patches=verified_cp,
                report={},
            )

    resolved_base_profile = base_profile_path
    resolved_old_binary = old_binary
    function_indexes: Optional[tuple[FunctionIndex, FunctionIndex]] = None
    reference_votes: Optional[dict[str, dict[str, int]]] = None

    if resolved_base_profile is None:
        if resolved_old_binary is not None:
            old_bid = open_binary_analyzer(resolved_old_binary).get_build_id().lower()
            resolved_base_profile = find_matching_profile(platform, old_bid, profiles_dir=profiles_dir)
        elif profiles_dir is None:
            nearest_ref = select_reference(target_binary, use_function_evidence=use_function_evidence)
            if nearest_ref is not None:
                resolved_base_profile = nearest_ref.profile
                resolved_old_binary = nearest_ref.binary
                function_indexes = nearest_ref.indexes
                reference_votes = nearest_ref.votes

    if resolved_base_profile is None:
        resolved_base_profile = select_nearest_profile(analyzer, profiles_dir=profiles_dir)
    if resolved_base_profile is None:
        raise ValueError(
            f"No reviewed {platform} baseline profile available in {profiles_dir or PROFILES_DIR}"
        )

    base_prof_doc = json.loads(resolved_base_profile.read_text(encoding="utf-8"))
    require_reviewed_profile(base_prof_doc)
    if str(base_prof_doc.get("platform", "")) != platform:
        raise ValueError(
            f"Base profile {resolved_base_profile} targets {base_prof_doc.get('platform')!r}, "
            f"expected {platform!r}"
        )

    if resolved_old_binary is None and profiles_dir is None:
        local_bins = discover_local_so_by_build_id()
        cand_bin = local_bins.get(str(base_prof_doc.get("build_id", "")).lower())
        if cand_bin is not None and cand_bin.is_file():
            resolved_old_binary = cand_bin

    auto_profile_id = f"auto-{short_id}"
    target_game_ver = game_version or f"auto-{short_id}"

    analysis = analyze_binary_in_memory(
        new_so=target_binary,
        base_profile_path=resolved_base_profile,
        old_so=resolved_old_binary,
        game_version=target_game_ver,
        profile_id_override=auto_profile_id,
        check_repo_rtti_targets=False,
        function_relocation=use_function_evidence,
        function_indexes=function_indexes,
        reference_votes=reference_votes,
    )

    if analysis.same_loaded_image:
        adapted_profile = copy.deepcopy(analysis.base_profile)
        adapted_profile["profile_id"] = auto_profile_id
        adapted_profile["build_id"] = build_id
        adapted_profile["game_version"] = target_game_ver
        adapted_profile.pop("review_required", None)
    else:
        adapted_profile = copy.deepcopy(analysis.draft_profile)
        adapted_profile.pop("review_required", None)
        adapted_profile["profile_id"] = auto_profile_id
        adapted_profile["build_id"] = build_id
        adapted_profile["game_version"] = target_game_ver

        # Enrich vtable_slots & Node/Widget direct getters directly from target RTTI/code
        # when no baseline binary was available for differential matching.
        enriched_slots, enriched_offsets = _recover_standalone_rtti_layout(
            analyzer,
            analysis.new_vtables,
            analysis.base_profile,
            adapted_profile.get("vtable_slots", {}),
            adapted_profile.get("struct_offsets", {}),
        )
        adapted_profile["vtable_slots"] = dict(sorted(enriched_slots.items()))
        adapted_profile["struct_offsets"] = dict(sorted(enriched_offsets.items()))
        adapted_profile["data_rvas"] = dict(sorted(adapted_profile.get("data_rvas", {}).items()))

        # Belt-and-suspenders live verification of every enabled symbol & code_patch
        sanitized_symbols: Dict[str, Any] = {}
        for sym_name, sym_entry in sorted(adapted_profile.get("symbols", {}).items()):
            if not isinstance(sym_entry, dict) or sym_entry.get("disabled"):
                sanitized_symbols[sym_name] = {"disabled": True}
                continue
            try:
                rva = int(sym_entry["rva"], 0)
                expected_16 = bytes.fromhex(sym_entry["bytes"])
                if len(expected_16) != 16 or analyzer.read_code_at(rva, 16) != expected_16:
                    raise ValueError("prologue mismatch")
            except Exception:
                sanitized_symbols[sym_name] = {"disabled": True}
            else:
                sanitized_symbols[sym_name] = sym_entry
        adapted_profile["symbols"] = sanitized_symbols

        sanitized_patches: Dict[str, Any] = {}
        for pname, pentry in sorted(adapted_profile.get("code_patches", {}).items()):
            sites = pentry.get("sites", []) if isinstance(pentry, dict) else []
            if not isinstance(pentry, dict) or pentry.get("disabled") or not sites:
                sanitized_patches[pname] = {"disabled": True, "sites": sites}
                continue
            ok_patch = True
            for site in sites:
                sname = str(site.get("symbol", ""))
                s_entry = sanitized_symbols.get(sname)
                if not s_entry or s_entry.get("disabled"):
                    ok_patch = False
                    break
                try:
                    target_rva = int(s_entry["rva"], 0) + int(site.get("word_offset", 0))
                    exp_raw = site["expected_word"]
                    exp_w = int(exp_raw, 0) if isinstance(exp_raw, str) else int(exp_raw)
                    actual_w, = struct.unpack("<I", analyzer.read_code_at(target_rva, 4, sections=(".text",)))
                    if actual_w != exp_w:
                        ok_patch = False
                        break
                except Exception:
                    ok_patch = False
                    break
            sanitized_patches[pname] = pentry if ok_patch else {"disabled": True, "sites": sites}
        adapted_profile["code_patches"] = sanitized_patches

    from migrate_binding_profile_v3 import migrate_profile

    adapted_profile = migrate_profile(adapted_profile)
    syms_final = adapted_profile.get("symbols", {})
    relocated_cnt = sum(1 for v in syms_final.values() if isinstance(v, dict) and not v.get("disabled"))
    disabled_cnt = len(syms_final) - relocated_cnt
    verified_cp_cnt = sum(
        1 for v in adapted_profile.get("code_patches", {}).values() if isinstance(v, dict) and not v.get("disabled")
    )

    return AutoAdaptResult(
        profile=adapted_profile,
        profile_id=auto_profile_id,
        profile_filename=f"{auto_profile_id}.profile.json",
        build_id=build_id,
        platform=platform,
        arch=arch,
        base_profile_id=str(analysis.base_profile.get("profile_id", "")),
        base_profile_path=resolved_base_profile,
        used_old_binary=resolved_old_binary is not None,
        exact_match_path=None,
        relocated_symbols=relocated_cnt,
        disabled_symbols=disabled_cnt,
        total_symbols=len(syms_final),
        recovered_vtable_slots=len(adapted_profile.get("vtable_slots", {})),
        recovered_struct_offsets=len(adapted_profile.get("struct_offsets", {})),
        recovered_data_rvas=len(adapted_profile.get("data_rvas", {})),
        verified_code_patches=verified_cp_cnt,
        report=analysis.report,
    )


def render_migration_markdown(report: Dict[str, Any], draft_filename: str) -> str:
    tgt = report["target"]
    rd = report["rtti_diff"]
    iso = report["online_isolation_audit"]
    sr = report["symbol_relocation"]
    cp = report["code_patches"]
    lr = report["layout_review"]

    lines: List[str] = [
        f"# Game Version Upgrade Migration Report (`{tgt['profile_id']}`)",
        "",
        f"- **Base Profile**: `{report['base_profile_id']}` (`{report['base_build_id']}`)",
        f"- **Old RTTI Source**: `{report['old_rtti_source']}`",
        f"- **Target Build-ID**: `{tgt['build_id']}` (`{tgt['platform']}` / `{tgt['arch']}` / `{tgt['game_version']}`)",
        f"- **Target Live VTables**: {tgt['total_live_vtables']} (`SpecialScene*`: {rd['special_scenes_count']})",
        f"- **Draft Profile**: `{draft_filename}`",
        "",
        "## Step 1 — RTTI & VTable Delta",
        f"- Added classes: **{rd['added_classes_count']}** | Removed classes: **{rd['removed_classes_count']}**",
        f"- Added `SpecialScene*`: {rd['added_special_scenes'] or 'none'}",
        f"- Missing `CoreTargetNames`: {rd['missing_core_rtti_targets'] or '0 (OK)'}",
        f"- Missing `VNScript*`: {rd['missing_vn_rtti_targets'] or '0 (OK)'}",
        f"- VTable slot count changes (**{len(rd['vtable_count_changes'])}**):",
    ]
    if rd["vtable_count_changes"]:
        for ch in rd["vtable_count_changes"]:
            lines.append(f"  - [ ] `{ch['name']}`: {ch['old']} -> {ch['new']} ({ch['delta']:+d})")
    else:
        lines.append("  - None detected.")

    lines.extend([
        "",
        "## Mandatory Official-Server Isolation Audit (`*.lowiro.com`)",
        f"- [ ] Newly added result/score/lifebar classes: {iso['added_sensitive_classes'] or 'none'}",
        f"- [ ] Changed result/score/lifebar vtables: {[c['name'] for c in iso['changed_sensitive_vtables']] or 'none'}",
        f"- [ ] Re-verify all `ScorePolicy::online_eligible` callers & `ResultData::not_saved` offset ({len(iso['data_rva_review_keys'])} `OnlineIsolation*` RVA keys).",
        "",
        "## Step 2 — Symbol Relocation & Collision Audit",
        f"- Relocated cleanly: **{sr['relocated_count']}/{sr['total_count']}**",
        f"- Collisions detected: **{len(sr['collisions'])}**",
        f"- Inline-hook `>= 16B` safety failures: **{len(sr['inline_safety_failures'])}**",
        f"- Unresolved symbols requiring disassembly (**{sr['unresolved_count']}**):",
    ])
    for sym in sr["unresolved_symbols"][:40]:
        info = sr["symbols"][sym]
        candidate = f" at `{info['new_rva']}`" if info["new_rva"] else ""
        lines.append(f"  - [ ] `{sym}` (`{info['status']}`, `{info['evidence']}`){candidate}")
    if len(sr["unresolved_symbols"]) > 40:
        lines.append(f"  - ... and {len(sr['unresolved_symbols']) - 40} more (see `migration_report.json`).")

    lines.extend([
        "",
        "## Step 3 — `code_patches` & Layout Verification",
        f"- Affected `vtable_slots` keys from shifted vtables: {lr['affected_vtable_slot_keys'] or 'none'}",
        f"- [ ] Verify {len(lr['unresolved_data_rvas'])} unresolved data RVAs, "
        f"{len(lr['unresolved_vtable_slots'])} vtable keys and {len(lr['unresolved_struct_offsets'])} field offsets.",
    ])
    if lr["game_model_delegate_error"]:
        lines.append(f"- [ ] GameModelDelegate secondary vtable: {lr['game_model_delegate_error']}")
    lines.append(f"- Recovered data RVAs **{len(lr['recovered_data_rvas'])}/{lr['data_rva_count']}**")
    lines.append(f"- Recovered vtable keys **{len(lr['recovered_vtable_slots'])}/{len(lr['base_vtable_slots'])}**")
    lines.append(f"- Recovered field offsets **{len(lr['recovered_struct_offsets'])}/{lr['struct_offset_count']}**")
    lines.append("- Code patch descriptor status")
    for pname, info in sorted(cp.items()):
        lines.append(f"  - [{'x' if info['status'] == 'verified' else ' '}] `{pname}`: `{info['status']}`")

    if "binding_coverage" in report:
        lines.extend([
            "",
            "## Startup binding preflight",
            "",
            "These counts use the declared preflight gates. Device hook and extension initialization checks run at startup.",
            "",
            "| Profile input | Kernel gates passed / blocked | Extension gates passed / blocked | Capability tags passed / blocked |",
            "| --- | --- | --- | --- |",
        ])
        for key, label in (
            ("direct_unknown_runtime", "Direct unknown-build startup"),
            ("draft_bindings_review_required", "Recovered draft bindings after review"),
        ):
            row = report["binding_coverage"][key]
            lines.append(
                f"| {label} | {row['passed_kernel']} / {row['blocked_kernel']} "
                f"| {row['passed_extensions']} / {row['blocked_extensions']} "
                f"| {len(row['passed_capabilities'])} / {len(row['blocked_capabilities'])} |"
            )

    lines.extend([
        "",
        "## Step 4–6 — Finalize & Package",
        "Complete the target layout and remove the `review_required` field after review, then run:",
        "```powershell",
        f"python tools/upgrade_game_version.py finalize --profile <reviewed.profile.json> --so <libcocos2dcpp.so> [--sign-key <key.priv.json> --out-amod dist/ark.profile.{tgt['profile_id']}-1.0.0.amod]",
        "```",
        "",
    ])
    return "\n".join(lines)


def benchmark_relocation(out_dir: pathlib.Path, *, auto_reference: bool = False) -> list[dict]:
    """Score directed or automatic migrations against held-out Profile entries."""
    references = local_references()
    if len(references) < 2:
        raise ValueError("Benchmark needs at least two reviewed Android Profile / local ELF pairs")
    results = []
    indexes = {build_id: FunctionIndex(open_binary_analyzer(binary)) for build_id, (_, binary) in references.items()}
    for target_id, (target_profile, target_so) in sorted(references.items()):
        if auto_reference:
            selection = select_reference(target_so, use_function_evidence=True, cached_indexes=indexes)
            if selection is None:
                raise ValueError(f"No reference for benchmark target {target_id}")
            runs = [(f"auto-to-{target_id[:8]}", selection)]
        else:
            runs = [
                (f"{source_id[:8]}-to-{target_id[:8]}",
                 ReferenceSelection(profile, binary, (indexes[source_id], indexes[target_id]), {}))
                for source_id, (profile, binary) in sorted(references.items()) if source_id != target_id
            ]
        for pair, source in runs:
            res = analyze_upgrade(
                target_so, out_dir / pair, base_profile_path=source.profile, old_so=source.binary,
                function_indexes=source.indexes, reference_votes=source.votes,
            )
            reviewed_target = json.loads(target_profile.read_bytes())
            golden = reviewed_target["symbols"]
            golden_layout = reviewed_target["data_rvas"]
            enabled = {name: int(entry["rva"], 0) for name, entry in golden.items() if not entry.get("disabled")}
            found = res["report"]["symbol_relocation"]["symbols"]
            accepted = {
                name: int(entry["new_rva"], 0) for name, entry in found.items() if entry["status"] == "relocated"
            }
            wrong = sorted(name for name, rva in accepted.items() if enabled.get(name) != rva)
            candidates = {
                name: int(entry["new_rva"], 0) for name, entry in found.items()
                if name not in accepted and entry.get("new_rva") is not None
            }
            result = {
                "pair": pair,
                "total": len(enabled),
                "correctly_relocated": len(accepted) - len(wrong),
                "false_relocations": wrong,
                "correct_review_candidates": sum(enabled.get(name) == rva for name, rva in candidates.items()),
                "incorrect_review_candidates": sorted(name for name, rva in candidates.items() if enabled.get(name) != rva),
            }
            recovered_data = res["report"]["layout_review"]["recovered_data_rvas"]
            incorrect_data = sorted(
                name for name, record in recovered_data.items()
                if name not in golden_layout or int(record["rva"], 0) != int(golden_layout[name], 0)
            )
            result["correct_data_rvas"] = len(recovered_data) - len(incorrect_data)
            result["false_data_rvas"] = incorrect_data
            golden_slots = reviewed_target["vtable_slots"]
            recovered_slots = res["report"]["layout_review"]["recovered_vtable_slots"]
            wrong_slots = sorted(
                key for key, record in recovered_slots.items() if golden_slots.get(key) != record["value"]
            )
            result["correct_vtable_slots"] = len(recovered_slots) - len(wrong_slots)
            result["false_vtable_slots"] = wrong_slots
            recovered_offsets = res["report"]["layout_review"]["recovered_struct_offsets"]
            result["false_struct_offsets"] = sorted(
                key for key, value in recovered_offsets.items() if reviewed_target["struct_offsets"].get(key) != value
            )
            result["correct_struct_offsets"] = len(recovered_offsets) - len(result["false_struct_offsets"])
            results.append(result)
            print(
                f"{pair}: {result['correctly_relocated']}/{result['total']} correct, "
                f"{len(wrong)} false, {result['correct_review_candidates']} correct review candidates, "
                f"{result['correct_data_rvas']}/{len(golden_layout)} data RVAs correct, {len(incorrect_data)} false, "
                f"{result['correct_vtable_slots']}/{len(golden_slots)} vtable keys correct, {len(wrong_slots)} false, "
                f"{result['correct_struct_offsets']} field offsets correct, {len(result['false_struct_offsets'])} false",
                flush=True,
            )
    _write_json(out_dir / "benchmark.json", results)
    return results


def _generate_synthetic_facts(profile: Dict[str, Any], elf: Elf64AArch64Analyzer) -> Dict[str, Any]:
    """Generate a zero-proprietary-byte facts snapshot for a minimal/synthetic ELF."""
    vtables = elf.extract_rtti_vtables()
    special_scenes = sorted(name for name in vtables if name.startswith("SpecialScene"))
    verified_entries: Dict[str, Dict[str, Any]] = {}
    for symbol, entry in sorted(profile["symbols"].items()):
        if entry.get("disabled"):
            continue
        rva = int(entry["rva"], 0)
        bs = bytes.fromhex(entry["bytes"])
        verified_entries[symbol] = {
            "rva": f"0x{rva:x}",
            "prologue_sha256": _sha256_hex(bs),
            "inline_safe": _is_inline_prologue_safe(bs),
        }
    facts: Dict[str, Any] = {
        "facts_schema": 1,
        "profile_id": profile["profile_id"],
        "platform": profile["platform"],
        "arch": profile["arch"],
        "build_id": profile["build_id"],
        "game_version": profile.get("game_version", ""),
        "counts": {
            "profile_symbols": len(verified_entries),
            "rtti_live_vtables": len(vtables),
            "special_scenes": len(special_scenes),
            "code_patches": len(profile.get("code_patches", {})),
        },
        "layout_digest_sha256": compute_layout_digest(profile),
        "code_patches": summarize_code_patches_non_proprietary(profile),
        "special_scenes": special_scenes,
        "verified_entries": verified_entries,
    }
    prop_errs = check_no_proprietary_keys(facts)
    if prop_errs:
        raise ValueError("Proprietary key leak in generated facts: " + "; ".join(prop_errs))
    return facts


def _baseline_alias_pairs(base: dict) -> set[Tuple[str, str]]:
    """Return sorted symbol name pairs that intentionally share the same RVA in the baseline profile."""
    by_rva: Dict[int, List[str]] = {}
    for sym, entry in base.get("symbols", {}).items():
        if isinstance(entry, dict) and not entry.get("disabled") and "rva" in entry:
            by_rva.setdefault(int(entry["rva"], 0), []).append(sym)
    pairs: set[Tuple[str, str]] = set()
    for names in by_rva.values():
        if len(names) > 1:
            names_sorted = sorted(names)
            for i in range(len(names_sorted)):
                for j in range(i + 1, len(names_sorted)):
                    pairs.add((names_sorted[i], names_sorted[j]))
    return pairs


def finalize_upgrade(
    profile_path: pathlib.Path,
    so_path: pathlib.Path,
    out_facts_path: Optional[pathlib.Path] = None,
    sign_key_path: Optional[pathlib.Path] = None,
    out_amod_path: Optional[pathlib.Path] = None,
    package_version: str = "1.0.0",
    loader_api: str = "^1.0.0",
    compress: bool = False,
    skip_repo_rtti_targets: bool = False,
    base_profile_path: Optional[pathlib.Path] = DEFAULT_PROFILE_JSON,
) -> Dict[str, Any]:
    if profile_path.name.endswith(".profile.draft.json"):
        raise ValueError("Review the migration draft and save it as a .profile.json before finalizing")
    profile = json.loads(profile_path.read_text(encoding="utf-8"))
    require_reviewed_profile(profile)
    if profile.get("schema_version") not in (2, 3):
        raise ValueError("Profile schema_version must be 2 or 3")

    cp_errs = validate_code_patches_section(profile, profile_path.name)
    if cp_errs:
        raise ValueError("code_patches validation failed: " + "; ".join(cp_errs))

    elf = open_binary_analyzer(so_path)
    actual_build_id = elf.get_build_id().lower()
    if len(actual_build_id) < 16 or actual_build_id != str(profile.get("build_id", "")).lower():
        raise ValueError(
            f"Target binary Build-ID/UUID '{actual_build_id}' != profile build_id '{profile.get('build_id')}'"
        )

    inline_syms = _inline_hooked_symbols()
    allowed_aliases: set[Tuple[str, str]] = set()
    if not skip_repo_rtti_targets and base_profile_path is not None:
        base = json.loads(base_profile_path.read_text(encoding="utf-8"))
        require_reviewed_profile(base)
        if (profile.get("platform"), profile.get("arch")) != (base.get("platform"), base.get("arch")):
            raise ValueError("Base profile platform and architecture must match the target profile")
        for section in ("vtable_slots", "struct_offsets", "data_rvas"):
            missing = sorted(set(base.get(section, {})) - set(profile.get(section, {})))
            if missing:
                raise ValueError(f"Target {section} lacks {len(missing)} reviewed keys: {', '.join(missing[:4])}")
        allowed_aliases = _baseline_alias_pairs(base)
    seen_rvas: Dict[int, List[str]] = {}
    enabled_syms = 0
    for sym_name, entry in sorted(profile.get("symbols", {}).items()):
        if entry.get("disabled"):
            continue
        enabled_syms += 1
        rva = int(entry["rva"], 0)
        expected = bytes.fromhex(entry["bytes"])
        if len(expected) != 16:
            raise ValueError(f"Invalid RVA/bytes for symbol '{sym_name}'")
        actual = elf.read_code_at(rva, 16)
        if actual != expected:
            raise ValueError(
                f"Live ELF prologue mismatch for '{sym_name}' @ 0x{rva:x}: "
                f"expected={expected.hex()} actual={actual.hex()}"
            )
        if sym_name in inline_syms and not _is_inline_prologue_safe(actual):
            raise ValueError(f"Inline-hooked symbol '{sym_name}' fails >=16B safety check")
        for prior in seen_rvas.get(rva, []):
            pair = (prior, sym_name) if prior < sym_name else (sym_name, prior)
            if pair not in allowed_aliases:
                raise ValueError(
                    f"False RVA collision at 0x{rva:x}: '{prior}' and '{sym_name}' "
                    f"(distinct in baseline profile)"
                )
        seen_rvas.setdefault(rva, []).append(sym_name)

    if enabled_syms == 0:
        raise ValueError("Finalized profile must have at least one enabled symbol")

    # Verify enabled code_patches words live against target ELF
    for pname, entry in sorted(profile.get("code_patches", {}).items()):
        if entry.get("disabled"):
            continue
        for site in entry.get("sites", []):
            sname = site["symbol"]
            off = int(site.get("word_offset", 0))
            sym_rva = int(profile["symbols"][sname]["rva"], 0)
            exp_raw = site["expected_word"]
            exp_w = int(exp_raw, 0) if isinstance(exp_raw, str) else int(exp_raw)
            actual_w, = struct.unpack("<I", elf.read_code_at(sym_rva + off, 4, sections=(".text",)))
            if actual_w != exp_w:
                raise ValueError(
                    f"Live ELF code_patch word mismatch for '{pname}' ({sname}+0x{off:x}): "
                    f"expected 0x{exp_w:08x}, got 0x{actual_w:08x}"
                )

    facts_target = out_facts_path or facts_path_for_profile(profile_path)
    if skip_repo_rtti_targets:
        verify_game_model_delegate_thunks(elf, profile)
        facts_doc = _generate_synthetic_facts(profile, elf)
    else:
        facts_doc = generate_facts(so_path, profile_path)
    prop_errs = check_no_proprietary_keys(facts_doc)
    if prop_errs:
        raise ValueError("Facts snapshot failed non-proprietary audit: " + "; ".join(prop_errs))
    _write_json(facts_target, facts_doc)

    result: Dict[str, Any] = {
        "profile_id": profile["profile_id"],
        "build_id": actual_build_id,
        "enabled_symbols": enabled_syms,
        "facts_path": str(facts_target),
        "amod_path": None,
    }

    if sign_key_path is not None:
        if out_amod_path is None:
            raise ValueError("--out-amod is required when --sign-key is specified")
        key_doc = json.loads(sign_key_path.read_text(encoding="utf-8"))
        if not key_doc.get("allow_binding_profiles"):
            raise ValueError("Signing key must have allow_binding_profiles=true for profile .amod packages")
        pack_profile_amod(
            profile_path=profile_path,
            out_amod=out_amod_path,
            key_doc=key_doc,
            version=package_version,
            loader_api=loader_api,
            facts_path=facts_target,
            compress=compress,
        )
        verified_pkg = verify_amod(out_amod_path, expected_pubkey_hex=str(key_doc.get("public_key", "")))
        if verified_pkg.get("package_type") != "profile":
            raise ValueError("Signed .amod verification did not confirm package_type='profile'")
        result["amod_path"] = str(out_amod_path)
        result["package_id"] = verified_pkg["id"]

    return result


# =============================================================================
# Synthetic ELF64 AArch64 Builder & End-to-End CI Self-Test (Zero Proprietary Bytes)
# =============================================================================


def _encode_adrp_add(pc_addr: int, target_addr: int, reg: int = 0) -> bytes:
    pages = ((target_addr & ~4095) - (pc_addr & ~4095)) >> 12
    u_pages = pages & ((1 << 21) - 1)
    immlo = u_pages & 3
    immhi = (u_pages >> 2) & 0x7FFFF
    adrp = 0x90000000 | (immlo << 29) | (immhi << 5) | reg
    add = 0x91000000 | ((target_addr & 0xFFF) << 10) | (reg << 5) | reg
    return struct.pack("<II", adrp, add)


def _build_synthetic_aarch64_elf(
    build_id_hex: str,
    classes: List[Tuple[str, int]],
    fn_shift: int,
    anchor_text: str = "ark/synthetic/anchor",
) -> Tuple[bytes, Dict[str, int]]:
    """Construct a minimal valid ELF64 LE AArch64 DSO with Itanium RTTI, vtables, and .text code."""
    build_id = bytes.fromhex(build_id_hex)
    note_bytes = struct.pack("<III", 4, len(build_id), 3) + b"GNU\x00" + build_id

    # Keep executable and RELRO RVAs distinct from their file offsets.
    note_off = 0x0400
    rodata_off = 0x1000
    text_off = 0x2000
    relro_off = 0x4000
    rela_off = 0x5000
    dynsym_off = 0x6000
    dynstr_off = 0x6100
    dynamic_off = 0x6200
    shstr_off = 0x6300
    shdr_off = 0x6800
    text_addr = 0x12000
    relro_addr = 0x24000

    # 1. .rodata: leading NUL + anchor string + Itanium _ZTS names
    rodata = bytearray(b"\x00")
    anchor_rva = rodata_off + len(rodata)
    rodata += anchor_text.encode("ascii") + b"\x00"
    zts_rvas: Dict[str, int] = {}
    for cname, _ in classes:
        zts_rvas[cname] = rodata_off + len(rodata)
        zts = f"{len(cname)}{cname}".encode("ascii") + b"\x00"
        rodata += zts

    # 2. .text: 3 synthetic functions (seeded vfunc, unseeded exact-16B helper, code-patch target)
    text = bytearray(b"\x1f\x20\x03\xd5" * 16)  # leading NOP padding
    base_pad = 0x40 + fn_shift
    if len(text) < base_pad:
        text += b"\x1f\x20\x03\xd5" * ((base_pad - len(text)) // 4)

    fn_rvas: Dict[str, int] = {}
    # Function A: GameScene::init (seeded via RTTI + pattern + rodata_anchor)
    fn_a_rva = text_addr + len(text)
    fn_rvas["GameScene::init"] = fn_a_rva
    # 16-byte prologue (4 safe insns, no RET/B/BR) + ADRP+ADD to anchor + RET
    fn_a_prologue = struct.pack("<IIII", 0xD10083FF, 0xA9017BFD, 0x910043FD, 0xAA0003F3)
    fn_a_body = _encode_adrp_add(fn_a_rva + 16, anchor_rva, reg=0) + struct.pack("<II", 0xAA1303E0, 0xD65F03C0)
    text += fn_a_prologue + fn_a_body

    # Function B: DemoHelper::tick (unseeded, relocated by unique exact 16B prologue)
    fn_b_rva = text_addr + len(text)
    fn_rvas["DemoHelper::tick"] = fn_b_rva
    fn_b_code = struct.pack(
        "<IIIIII", 0xD100C3FF, 0xA9027BFD, 0x910083FD, 0x52800080, 0xA9427BFD, 0xD65F03C0
    )
    text += fn_b_code

    # Function C: StoryGate::check (carries code_patch word 0x34000088 at offset +12)
    fn_c_rva = text_addr + len(text)
    fn_rvas["StoryGate::check"] = fn_c_rva
    fn_c_code = struct.pack(
        "<IIIII", 0xD10043FF, 0xA9007BFD, 0xB9400808, 0x34000088, 0xD65F03C0
    )
    text += fn_c_code

    # Generic stub vfunc for extra vtable slots
    stub_rva = text_addr + len(text)
    text += struct.pack("<II", 0x52800020, 0xD65F03C0)
    for i, symbol in enumerate(GAME_MODEL_DELEGATE_SLOTS):
        fn_rvas[symbol] = text_addr + len(text)
        text += struct.pack("<IIII", 0xD1000000 | (0x30 << 10), 0x52800020 + (i << 5), 0xD65F03C0, 0xD503201F)
    # Byte-for-byte decoy of the judged thunk, outside its vtable slot.
    fn_rvas["decoy"] = text_addr + len(text)
    text += text[-16:]

    # 3. .data.rel.ro + .rela.dyn: typeinfos and primary vtables
    relro = bytearray()
    relas: List[Tuple[int, int, int]] = []

    def add_relro_qword(val: int, reloc_target: Optional[int] = None) -> int:
        addr = relro_addr + len(relro)
        relro.extend(struct.pack("<Q", val))
        if reloc_target is not None:
            relas.append((addr, Elf64AArch64Analyzer.R_AARCH64_RELATIVE, reloc_target))
        return addr

    ti_rvas: Dict[str, int] = {}
    for cname, _ in classes:
        ti_addr = add_relro_qword(0)  # vptr placeholder
        add_relro_qword(0, zts_rvas[cname])  # [ti + 8] -> _ZTS
        add_relro_qword(0)  # base_ptr = 0
        ti_rvas[cname] = ti_addr

    for cname, vcount in classes:
        add_relro_qword(0)  # offset_to_top == 0 (primary vtable)
        add_relro_qword(0, ti_rvas[cname])  # typeinfo ptr
        for slot_idx in range(vcount):
            target = fn_a_rva if (cname == "GameScene" and slot_idx == 0) else stub_rva
            add_relro_qword(0, target)
        if cname == "GameScene":
            for base_offset, targets in ((0x20, [stub_rva]), (0x30, [fn_rvas[s] for s in GAME_MODEL_DELEGATE_SLOTS])):
                add_relro_qword((1 << 64) - base_offset)
                add_relro_qword(0, ti_rvas[cname])
                for target in targets:
                    add_relro_qword(0, target)

    rela_bytes = b"".join(struct.pack("<QQq", r_off, r_info, r_add) for r_off, r_info, r_add in relas)
    dynsym_bytes = b"\x00" * 24
    dynstr_bytes = b"\x00"
    dynamic_bytes = struct.pack("<qQ", 0, 0)

    sec_defs = [
        ("", 0, 0, 0, 0, 0, 0, 0),
        (".note.gnu.build-id", 7, 2, note_off, note_off, len(note_bytes), 0, 0),
        (".rodata", 1, 2, rodata_off, rodata_off, len(rodata), 0, 0),
        (".text", 1, 6, text_addr, text_off, len(text), 0, 0),
        (".data.rel.ro", 1, 3, relro_addr, relro_off, len(relro), 0, 0),
        (".rela.dyn", 4, 2, rela_off, rela_off, len(rela_bytes), 6, 24),
        (".dynsym", 11, 2, dynsym_off, dynsym_off, len(dynsym_bytes), 7, 24),
        (".dynstr", 3, 2, dynstr_off, dynstr_off, len(dynstr_bytes), 0, 0),
        (".dynamic", 6, 3, dynamic_off, dynamic_off, len(dynamic_bytes), 7, 16),
    ]
    shstr = bytearray(b"\x00")
    sh_name_offs: List[int] = []
    for name, *_ in sec_defs:
        if not name:
            sh_name_offs.append(0)
        else:
            sh_name_offs.append(len(shstr))
            shstr += name.encode("ascii") + b"\x00"
    shstr_name_off = len(shstr)
    shstr += b".shstrtab\x00"
    sec_defs.append((".shstrtab", 3, 0, shstr_off, shstr_off, len(shstr), 0, 0))
    sh_name_offs.append(shstr_name_off)

    shstrndx = len(sec_defs) - 1
    total_size = shdr_off + len(sec_defs) * 64
    buf = bytearray(total_size)

    # ELF64 header
    e_ident = b"\x7fELF\x02\x01\x01" + b"\x00" * 9
    ehdr_rest = struct.pack(
        "<HHIQQQIHHHHHH",
        3,              # ET_DYN
        183,            # EM_AARCH64
        1,              # EV_CURRENT
        0,              # e_entry
        0,              # e_phoff
        shdr_off,       # e_shoff
        0,              # e_flags
        64,             # e_ehsize
        0,              # e_phentsize
        0,              # e_phnum
        64,             # e_shentsize
        len(sec_defs),  # e_shnum
        shstrndx,       # e_shstrndx
    )
    buf[0:64] = e_ident + ehdr_rest

    payloads = [
        (note_off, note_bytes),
        (rodata_off, rodata),
        (text_off, text),
        (relro_off, relro),
        (rela_off, rela_bytes),
        (dynsym_off, dynsym_bytes),
        (dynstr_off, dynstr_bytes),
        (dynamic_off, dynamic_bytes),
        (shstr_off, shstr),
    ]
    for off, blob in payloads:
        buf[off : off + len(blob)] = blob

    for idx, (_name, stype, flags, addr, off, size, link, entsize) in enumerate(sec_defs):
        entry_bytes = struct.pack(
            "<IIQQQQIIQQ", sh_name_offs[idx], stype, flags, addr, off, size, link, 0, 8, entsize
        )
        pos = shdr_off + idx * 64
        buf[pos : pos + 64] = entry_bytes

    return bytes(buf), fn_rvas


def run_self_test() -> int:
    with tempfile.TemporaryDirectory(prefix="ark_upgrade_selftest_") as td:
        tmp = pathlib.Path(td)
        old_bid = "1111111122222222333333334444444455555555"
        new_bid = "aaaaaaaabbbbbbbbccccccccddddddddeeeeeeee"

        old_bytes, old_rvas = _build_synthetic_aarch64_elf(
            old_bid,
            [("GameScene", 2), ("SongSelectScene", 2), ("NormalGameResultScene", 2)],
            fn_shift=0,
        )
        new_bytes, new_rvas = _build_synthetic_aarch64_elf(
            new_bid,
            [
                ("GameScene", 2),
                ("SongSelectScene", 4),
                ("NormalGameResultScene", 2),
                ("SpecialSceneNewAnomaly", 2),
                ("KonzetsuResultScene", 3),
            ],
            fn_shift=0x40,
        )
        old_so = tmp / "old_libcocos2dcpp.so"
        new_so = tmp / "new_libcocos2dcpp.so"
        old_so.write_bytes(old_bytes)
        new_so.write_bytes(new_bytes)
        old_elf = Elf64AArch64Analyzer(old_so)
        new_elf = Elf64AArch64Analyzer(new_so)

        # Build baseline Schema v2 profile matching old_so
        gs_rva = old_rvas["GameScene::init"]
        dh_rva = old_rvas["DemoHelper::tick"]
        sg_rva = old_rvas["StoryGate::check"]
        gs_16 = old_elf.read_code_at(gs_rva, 16)
        gs_24_tail = old_elf.read_code_at(gs_rva + 24, 8)
        pattern = f"{gs_16.hex(' ')} ?? ?? ?? ?? ?? ?? ?? ?? {gs_24_tail.hex(' ')}"

        base_profile = {
            "schema_version": 2,
            "profile_id": f"android-arm64-{old_bid[:8]}",
            "platform": "android-arm64",
            "arch": "arm64-v8a",
            "build_id": old_bid,
            "game_version": "7.0.0-synth",
            "rtti_aliases": {"game_scene": "GameScene"},
            "platform_symbols": {"fmod_lib": "libfmod.so"},
            "vtable_slots": {
                "SongSelectSceneSlots.OnSelect": 1,
                **{key: slot for slot, key in enumerate(GAME_MODEL_DELEGATE_SLOTS.values())},
            },
            "struct_offsets": {"GameSceneOffsets.State": 16, "GameplaySeams.GameModelDelegateOffset": 0x30},
            "data_rvas": {"OnlineIsolationSignatures.ResultUploadCheckReturnRvas.0": "0x2000"},
            "symbols": {
                "GameScene::init": {
                    "rva": f"0x{gs_rva:x}",
                    "bytes": gs_16.hex(" "),
                    "relocation": {
                        "pattern": pattern,
                        "rtti": {"name": "GameScene", "slot": 0},
                        "rodata_anchor": "ark/synthetic/anchor",
                    },
                },
                "DemoHelper::tick": {
                    "rva": f"0x{dh_rva:x}",
                    "bytes": old_elf.read_code_at(dh_rva, 16).hex(" "),
                },
                "StoryGate::check": {
                    "rva": f"0x{sg_rva:x}",
                    "bytes": old_elf.read_code_at(sg_rva, 16).hex(" "),
                },
            },
            "code_patches": {
                "StoryGate.bypass_lock": {
                    "sites": [
                        {
                            "symbol": "StoryGate::check",
                            "word_offset": 12,
                            "expected_word": "0x34000088",
                            "replacement_word": "0xd503201f",
                        }
                    ]
                }
            },
        }
        for symbol in GAME_MODEL_DELEGATE_SLOTS:
            rva = old_rvas[symbol]
            base_profile["symbols"][symbol] = {"rva": hex(rva), "bytes": old_elf.read_code_at(rva, 16).hex(" ")}
        base_profile_path = tmp / f"android-arm64-{old_bid[:8]}.profile.json"
        _write_json(base_profile_path, base_profile)

        # 1. Run `analyze`
        out_dir = tmp / "migration_out"
        res = analyze_upgrade(
            new_so=new_so,
            out_dir=out_dir,
            base_profile_path=base_profile_path,
            old_so=old_so,
            game_version="7.4.0-synth",
            check_repo_rtti_targets=False,
        )
        rep = res["report"]
        assert rep["symbol_relocation"]["relocated_count"] == 1, rep["symbol_relocation"]
        assert rep["symbol_relocation"]["collisions"] == []
        assert rep["symbol_relocation"]["symbols"]["GameScene::init"]["new_rva"] == f"0x{new_rvas['GameScene::init']:x}"
        assert rep["symbol_relocation"]["symbols"]["DemoHelper::tick"]["evidence"] == "exact_16b_unique"
        assert rep["symbol_relocation"]["symbols"]["DemoHelper::tick"]["status"] == "prologue_only_review_required"
        judged = "GameModelDelegate::onNoteJudged thunk"
        assert rep["symbol_relocation"]["symbols"][judged]["new_rva"] == hex(new_rvas[judged])
        assert rep["code_patches"]["StoryGate.bypass_lock"]["status"] == "review_required"
        assert any(c["name"] == "SongSelectScene" and c["delta"] == 2 for c in rep["rtti_diff"]["vtable_count_changes"])
        assert "SpecialSceneNewAnomaly" in rep["rtti_diff"]["added_special_scenes"]
        assert "KonzetsuResultScene" in rep["online_isolation_audit"]["added_sensitive_classes"]
        assert "SongSelectSceneSlots.OnSelect" in rep["layout_review"]["affected_vtable_slot_keys"]
        assert res["report_md_path"].is_file() and "KonzetsuResultScene" in res["report_md_path"].read_text(encoding="utf-8")

        # 2. Confirm a failed RTTI seed never falls back to a matching prologue.
        wrong_seed = base_profile["symbols"]["GameScene::init"]["relocation"]
        wrong_seed["rtti"]["slot"] = 1
        _write_json(base_profile_path, base_profile)
        wrong = analyze_upgrade(new_so, tmp / "wrong_seed", base_profile_path, old_so=old_so, check_repo_rtti_targets=False)
        info = wrong["report"]["symbol_relocation"]["symbols"]["GameScene::init"]
        assert info["evidence"] == "unresolved" and info["new_rva"] is None

        # 3. Complete the review and finalize with an Ed25519 profile signing key.
        reviewed = json.loads(res["draft_path"].read_text(encoding="utf-8"))
        del reviewed["review_required"]
        for section in ("vtable_slots", "struct_offsets", "data_rvas"):
            assert not reviewed[section]
            reviewed[section] = base_profile[section]
        for symbol, entry in reviewed["symbols"].items():
            if entry.get("disabled"):
                rva = new_rvas[symbol]
                reviewed["symbols"][symbol] = {"rva": hex(rva), "bytes": new_elf.read_code_at(rva, 16).hex(" ")}
        reviewed["code_patches"] = base_profile["code_patches"]
        reviewed_path = tmp / f"android-arm64-{new_bid[:8]}.profile.json"
        _write_json(reviewed_path, reviewed)
        priv_path, _pub_path = cmd_keygen("ark-prof-test", "ark.test", tmp / "keys", allow_native=False, allow_profiles=True)
        out_facts = tmp / "final.facts.json"
        out_amod = tmp / "dist" / f"ark.profile.android-arm64-{new_bid[:8]}-1.0.0.amod"
        fin = finalize_upgrade(
            profile_path=reviewed_path,
            so_path=new_so,
            out_facts_path=out_facts,
            sign_key_path=priv_path,
            out_amod_path=out_amod,
            skip_repo_rtti_targets=True,
        )
        assert fin["enabled_symbols"] == 5
        assert out_facts.is_file() and out_amod.is_file()
        facts_obj = json.loads(out_facts.read_text(encoding="utf-8"))
        assert check_no_proprietary_keys(facts_obj) == []

        tampered_path = tmp / "tampered.profile.json"
        def expect_rejection(path: pathlib.Path, message: str) -> None:
            try:
                finalize_upgrade(path, new_so, tmp / "bad.facts.json", skip_repo_rtti_targets=True)
            except ValueError as exc:
                assert message in str(exc), exc
            else:
                raise AssertionError(f"finalize must reject {message}")

        expect_rejection(res["draft_path"], "Review the migration draft")
        reviewed["code_patches"]["StoryGate.bypass_lock"]["sites"][0]["expected_word"] = "0xdeadbeef"
        _write_json(tampered_path, reviewed)
        expect_rejection(tampered_path, "expected_word")
        reviewed["code_patches"]["StoryGate.bypass_lock"]["sites"][0]["expected_word"] = "0x34000088"

        missed, judged = GAME_MODEL_DELEGATE_SLOTS
        reviewed["symbols"][missed] = {"disabled": True}
        reviewed["symbols"][judged]["rva"] = hex(new_rvas["decoy"])
        _write_json(tampered_path, reviewed)
        expect_rejection(tampered_path, "disagrees with GameScene secondary vtable")
        reviewed["symbols"][judged]["rva"] = hex(new_rvas[judged])
        del reviewed["vtable_slots"][GAME_MODEL_DELEGATE_SLOTS[judged]]
        _write_json(tampered_path, reviewed)
        expect_rejection(tampered_path, "invalid or duplicate GameModelDelegate slot")

        # 4. In-memory auto_adapt_binary (fail-closed auto-<short_id>.profile.json)
        # Restore valid seed slot on base_profile first (step 2 mutated it to slot 1)
        base_profile["symbols"]["GameScene::init"]["relocation"]["rtti"]["slot"] = 0
        _write_json(base_profile_path, base_profile)
        adapted = auto_adapt_binary(
            new_so,
            base_profile_path=base_profile_path,
            old_binary=old_so,
            game_version="7.4.0-synth",
            check_exact_match=False,
        )
        assert adapted.profile_id == f"auto-{new_bid[:8]}"
        assert adapted.profile_filename == f"auto-{new_bid[:8]}.profile.json"
        assert "review_required" not in adapted.profile
        assert adapted.relocated_symbols == 1
        assert adapted.profile["symbols"]["GameScene::init"]["rva"] == f"0x{new_rvas['GameScene::init']:x}"
        assert adapted.profile["symbols"]["DemoHelper::tick"] == {"disabled": True}
        assert adapted.profile["code_patches"]["StoryGate.bypass_lock"]["disabled"] is True

    print("Game version upgrade pipeline self-test: PASS")
    return 0


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="ArkModLoader Scripted Game Version Upgrade Pipeline")
    parser.add_argument("--self-test", action="store_true", help="Run synthetic AArch64 ELF end-to-end self-test")
    sub = parser.add_subparsers(dest="cmd")

    p_an = sub.add_parser("analyze", help="Diff RTTI/vtables, relocate symbols, and generate Profile draft + report")
    p_an.add_argument("--new-so", required=True, type=pathlib.Path, help="Target new-version libcocos2dcpp.so")
    p_an.add_argument("--out-dir", required=True, type=pathlib.Path, help="Output directory for draft & migration report")
    p_an.add_argument("--base-profile", type=pathlib.Path, help="Reviewed source Profile (default: best local reference)")
    source = p_an.add_mutually_exclusive_group()
    source.add_argument("--old-so", type=pathlib.Path, help="Optional baseline libcocos2dcpp.so for full RTTI diff")
    source.add_argument("--old-rtti", type=pathlib.Path, help="Optional pre-dumped baseline RTTI JSON")
    p_an.add_argument("--game-version", default="", help="Informational target game version string (e.g. 7.4.0)")
    p_an.add_argument("--profile-id", default="", help="Optional profile_id override")
    p_an.add_argument("--seed-only", action="store_true", help="Use the legacy relocation seeds and prologue candidates")
    p_an.add_argument("--emit-compatible-profile", action="store_true", help="Emit a loadable Profile if the loaded ELF image is unchanged")

    p_aa = sub.add_parser(
        "auto-adapt",
        help="Generate a fail-closed auto-<short_id>.profile.json in memory for an unknown Android ELF or iOS Mach-O binary",
    )
    p_aa.add_argument("--binary", required=True, type=pathlib.Path, help="Target libcocos2dcpp.so or decrypted iOS Arc-mobile")
    p_aa.add_argument("--out", type=pathlib.Path, default=None, help="Output profile JSON path (default: ./auto-<short_id>.profile.json)")
    p_aa.add_argument("--base-profile", type=pathlib.Path, default=None, help="Optional baseline Schema v2/v3 profile")
    p_aa.add_argument("--old-binary", type=pathlib.Path, default=None, help="Optional baseline binary for function-body matching")
    p_aa.add_argument("--profiles-dir", type=pathlib.Path, default=None, help="Optional directory containing reviewed profiles")
    p_aa.add_argument("--game-version", default="", help="Informational game version label")
    p_aa.add_argument("--seed-only", action="store_true", help="Disable function-body relocation (use seeds + RTTI only)")
    p_aa.add_argument("--report", type=pathlib.Path, default=None, help="Optional output path for migration_report.json")

    p_bench = sub.add_parser("benchmark", help="Measure blind relocation against reviewed local Build-IDs")
    p_bench.add_argument("--out-dir", required=True, type=pathlib.Path, help="Output directory for benchmark results")
    p_bench.add_argument("--auto-reference", action="store_true", help="Test reference selection and consensus with each target held out")

    p_fin = sub.add_parser("finalize", help="Verify reviewed profile live against ELF, emit .facts.json & optional signed .amod")
    p_fin.add_argument("--profile", required=True, type=pathlib.Path, help="Reviewed Schema v2/v3 .profile.json")
    p_fin.add_argument("--so", required=True, type=pathlib.Path, help="Target libcocos2dcpp.so")
    p_fin.add_argument("--base-profile", default=DEFAULT_PROFILE_JSON, type=pathlib.Path, help="Source profile for known RVA aliases")
    p_fin.add_argument("--out-facts", type=pathlib.Path, help="Output zero-proprietary-byte .facts.json path")
    p_fin.add_argument("--sign-key", type=pathlib.Path, help="Optional Ed25519 private key JSON (allow_binding_profiles=true)")
    p_fin.add_argument("--out-amod", type=pathlib.Path, help="Output signed profile .amod path")
    p_fin.add_argument("--version", default="1.0.0", help="Profile .amod package SemVer")
    p_fin.add_argument("--loader-api", default="^1.0.0", help="Loader API SemVer range")
    p_fin.add_argument("--compress", action="store_true", help="Use ZIP DEFLATE compression for .amod")

    args = parser.parse_args(argv)
    if args.self_test:
        return run_self_test()

    if args.cmd == "auto-adapt":
        adapted = auto_adapt_binary(
            args.binary,
            base_profile_path=args.base_profile,
            old_binary=args.old_binary,
            profiles_dir=args.profiles_dir,
            game_version=args.game_version,
            use_function_evidence=not args.seed_only,
            check_exact_match=args.base_profile is None,
        )
        out_path = args.out or pathlib.Path(adapted.profile_filename)
        _write_json(out_path, adapted.profile)
        if args.report is not None and adapted.report:
            _write_json(args.report, adapted.report)
        if adapted.exact_match_path is not None:
            print(
                f"[OK] Exact reviewed profile matched ({adapted.exact_match_path.name}); "
                f"copied to {out_path}"
            )
        else:
            print(
                f"[OK] Auto-adapted {adapted.profile_id} ({adapted.platform}/{adapted.arch} "
                f"build={adapted.build_id[:12]}... from {adapted.base_profile_id}): "
                f"relocated={adapted.relocated_symbols}/{adapted.total_symbols}, "
                f"disabled={adapted.disabled_symbols}, slots={adapted.recovered_vtable_slots}, "
                f"offsets={adapted.recovered_struct_offsets}, data_rvas={adapted.recovered_data_rvas}, "
                f"code_patches={adapted.verified_code_patches} -> {out_path}"
            )
        return 0

    if args.cmd == "analyze":
        source_profile, old_so = args.base_profile, args.old_so
        function_indexes = None
        reference_votes = None
        if source_profile is None and old_so is not None:
            source_id = open_binary_analyzer(old_so).get_build_id()
            source_profile = next(
                (path for path in discover_profile_paths() if json.loads(path.read_bytes())["build_id"].lower() == source_id),
                None,
            )
            if source_profile is None:
                parser.error("--old-so has no known Profile. Supply --base-profile for that Build-ID.")
        elif source_profile is None and args.old_rtti is None:
            nearest = select_reference(args.new_so, use_function_evidence=not args.seed_only)
            if nearest is not None:
                source_profile, old_so = nearest.profile, nearest.binary
                function_indexes, reference_votes = nearest.indexes, nearest.votes
        res = analyze_upgrade(
            new_so=args.new_so,
            out_dir=args.out_dir,
            base_profile_path=source_profile or DEFAULT_PROFILE_JSON,
            old_so=old_so,
            old_rtti_json=args.old_rtti,
            game_version=args.game_version,
            profile_id_override=args.profile_id,
            function_relocation=not args.seed_only,
            emit_compatible_profile=args.emit_compatible_profile,
            function_indexes=function_indexes,
            reference_votes=reference_votes,
        )
        rep = res["report"]
        sr = rep["symbol_relocation"]
        rd = rep["rtti_diff"]
        print(
            f"[OK] Analyzed {rep['target']['profile_id']} (build_id={rep['target']['build_id']}): "
            f"relocated={sr['relocated_count']}/{sr['total_count']}, "
            f"collisions={len(sr['collisions'])}, "
            f"vtable_changes={len(rd['vtable_count_changes'])}, "
            f"draft={res['draft_path']}, report={res['report_md_path']}"
        )
        if res["verified_profile_path"] is not None:
            print(f"[OK] Verified compatible Profile: {res['verified_profile_path']}")
        return 0

    if args.cmd == "benchmark":
        results = benchmark_relocation(args.out_dir, auto_reference=args.auto_reference)
        return int(any(
            result["false_relocations"] or result["false_data_rvas"]
            or result["false_vtable_slots"] or result["false_struct_offsets"]
            for result in results
        ))

    if args.cmd == "finalize":
        fin = finalize_upgrade(
            profile_path=args.profile,
            so_path=args.so,
            out_facts_path=args.out_facts,
            sign_key_path=args.sign_key,
            out_amod_path=args.out_amod,
            package_version=args.version,
            loader_api=args.loader_api,
            compress=args.compress,
            base_profile_path=args.base_profile,
        )
        print(
            f"[OK] Finalized {fin['profile_id']} (build_id={fin['build_id']}): "
            f"enabled_symbols={fin['enabled_symbols']}, facts={fin['facts_path']}, "
            f"amod={fin['amod_path'] or 'none'}"
        )
        return 0

    parser.print_help()
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
