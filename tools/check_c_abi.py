#!/usr/bin/env python3
"""ArkModLoader C-ABI v2.0 Freeze Snapshot & Compatibility Diff Gate (ADR-005).

Parses all public headers under `sdk/c_api/` (excluding `ark_abi_assertions.h`),
checks C11 ABI hygiene, generates/locks `sdk/c_api/abi_v2.0.lock.json`, and
verifies strict v2.x backward compatibility against either the frozen lockfile
or an arbitrary git ref (`--diff-against <ref>`).

Compatibility rules for frozen v2.x:
  - Removing a header, enum, enumerator, callback typedef, struct, or macro is BREAKING.
  - Changing an enumerator value, callback signature, or any existing struct field's
    name, order, or normalized type is BREAKING.
  - Adding fields to a non-versioned POD data struct is BREAKING (changes sizeof).
  - Appending new function pointers to the tail of a versioned API table struct
    (fields[0] == `uint32_t api_version`, fields[1] == `uint32_t struct_size`) is
    ALLOWED ONLY when the header's packed major version stays unchanged and minor
    version strictly increases.
"""

from __future__ import annotations

import argparse
import copy
import json
import pathlib
import re
import subprocess
import sys
from typing import Any, Dict, List, Optional, Tuple

ROOT = pathlib.Path(__file__).resolve().parent.parent
C_API_DIR = ROOT / "sdk" / "c_api"
DEFAULT_LOCK_PATH = C_API_DIR / "abi_v2.0.lock.json"
EXCLUDED_HEADERS = {"ark_abi_assertions.h"}
# ADR-005: ArkHostAPI is permanently hard-frozen at v2.0 (api_version + struct_size + 18 bootstrap methods).
# All other host capabilities are published as layered ModBus service tables instead.
FROZEN_ARK_HOST_API_MAX_FIELDS = 20

FORBIDDEN_TYPES_RE = re.compile(r"\b(?:int|long|short|wchar_t)\b")


def strip_c_comments(text: str) -> str:
    """Strip /* ... */ and // ... comments while preserving string literals and newlines."""
    out: List[str] = []
    i = 0
    n = len(text)
    in_str = False
    in_char = False
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if in_str:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(nxt)
                i += 2
                continue
            if ch == '"':
                in_str = False
            i += 1
        elif in_char:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(nxt)
                i += 2
                continue
            if ch == "'":
                in_char = False
            i += 1
        elif ch == '"':
            in_str = True
            out.append(ch)
            i += 1
        elif ch == "'":
            in_char = True
            out.append(ch)
            i += 1
        elif ch == "/" and nxt == "*":
            i += 2
            while i < n and not (text[i] == "*" and i + 1 < n and text[i + 1] == "/"):
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
        elif ch == "/" and nxt == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def join_continued_lines(text: str) -> str:
    return re.sub(r"\\\r?\n", " ", text)


def normalize_ws(s: str) -> str:
    s = re.sub(r"\s+", " ", s.strip())
    s = re.sub(r"\s*\*\s*", "*", s)
    s = re.sub(r"\*(\w)", r"* \1", s)
    s = re.sub(r"\s*,\s*", ", ", s)
    s = re.sub(r"\(\s+", "(", s)
    s = re.sub(r"\s+\)", ")", s)
    s = re.sub(r"\s+\[", "[", s)
    return s


def eval_c_int_expr(expr: str, env: Dict[str, Any]) -> Optional[int]:
    """Safely evaluate constant C integer expressions like `(1u << 14)` or `0x00010001u`."""
    cleaned = expr.strip()
    if not cleaned:
        return None
    # Expand known integer macros iteratively
    for _ in range(8):
        prev = cleaned
        for k, v in env.items():
            if isinstance(v, int):
                cleaned = re.sub(rf"\b{re.escape(k)}\b", str(v), cleaned)
        if cleaned == prev:
            break
    # Handle ARK_API_MAKE_VERSION(a, b)
    cleaned = re.sub(
        r"\bARK_API_MAKE_VERSION\s*\(\s*([^,]+?)\s*,\s*([^)]+?)\s*\)",
        r"(((\1) << 16) | ((\2) & 0xFFFF))",
        cleaned,
    )
    # Strip C casts like (uint32_t)
    cleaned = re.sub(r"\(\s*(?:u?int(?:8|16|32|64)_t|size_t|uintptr_t)\s*\)", "", cleaned)
    # Strip integer suffixes u/U/l/L
    cleaned = re.sub(r"\b(0[xX][0-9a-fA-F]+|\d+)[uUlL]+\b", r"\1", cleaned)
    if not re.fullmatch(r"[0-9a-fA-FxX\s()+\-*|<>&^~]+", cleaned):
        return None
    try:
        val = eval(cleaned, {"__builtins__": {}}, {})  # noqa: S307
        if isinstance(val, int) and not isinstance(val, bool):
            return val
    except Exception:
        return None
    return None


def split_top_level(text: str, sep: str = ";") -> List[str]:
    parts: List[str] = []
    buf: List[str] = []
    depth_paren = 0
    depth_brace = 0
    depth_bracket = 0
    for ch in text:
        if ch == "(":
            depth_paren += 1
        elif ch == ")":
            depth_paren = max(0, depth_paren - 1)
        elif ch == "{":
            depth_brace += 1
        elif ch == "}":
            depth_brace = max(0, depth_brace - 1)
        elif ch == "[":
            depth_bracket += 1
        elif ch == "]":
            depth_bracket = max(0, depth_bracket - 1)
        if ch == sep and depth_paren == 0 and depth_brace == 0 and depth_bracket == 0:
            item = "".join(buf).strip()
            if item:
                parts.append(item)
            buf = []
        else:
            buf.append(ch)
    rem = "".join(buf).strip()
    if rem:
        parts.append(rem)
    return parts


def strip_param_names(param_list: str) -> str:
    """Canonicalize C parameter list by keeping types only (parameter names are non-ABI)."""
    raw = param_list.strip()
    if not raw or raw == "void":
        return "void"
    canon_params: List[str] = []
    for p in split_top_level(raw, ","):
        p = p.strip()
        if not p:
            continue
        if p == "...":
            canon_params.append("...")
            continue
        # Handle array parameter like `ArkVec3 out_corners[4]` -> `ArkVec3[4]`
        arr_m = re.match(r"^(.*?)(\b[A-Za-z_]\w*)\s*(\[[^\]]*\])$", p)
        if arr_m:
            base_t = normalize_ws(arr_m.group(1))
            canon_params.append(f"{base_t}{arr_m.group(3)}")
            continue
        # Handle normal `type name` (remove trailing identifier if preceded by type tokens)
        m = re.match(r"^(.*\S)\s+(\**\s*)([A-Za-z_]\w*)$", p)
        if m:
            lhs = m.group(1)
            stars = m.group(2).strip()
            # Ensure last token isn't itself a type qualifier/keyword like `const` or `void`
            cand_name = m.group(3)
            if cand_name not in ("void", "char", "float", "double", "bool", "const"):
                t = f"{lhs} {stars}".strip() if stars else lhs
                canon_params.append(normalize_ws(t))
                continue
        canon_params.append(normalize_ws(p))
    return ", ".join(canon_params)


def parse_struct_fields(body: str) -> List[Dict[str, str]]:
    fields: List[Dict[str, str]] = []
    for stmt in split_top_level(body, ";"):
        stmt = stmt.strip()
        if not stmt:
            continue
        # Function pointer member: `<ret> (*<name>)(<params>)`
        fn_m = re.match(r"^(.+?)\(\s*\*\s*([A-Za-z_]\w*)\s*\)\s*\((.*)\)$", stmt, re.S)
        if fn_m:
            ret_t = normalize_ws(fn_m.group(1))
            name = fn_m.group(2)
            params = strip_param_names(fn_m.group(3))
            fields.append({"name": name, "type": f"{ret_t} (*)({params})"})
            continue
        # Possibly multi-declarator member like `uint8_t r, g, b, a` or `float pos_x, pos_y, pos_z`
        decls = split_top_level(stmt, ",")
        if len(decls) > 1:
            first = decls[0].strip()
            m0 = re.match(r"^(.+?)\s+(\**\s*)([A-Za-z_]\w*)(\[[^\]]*\])?$", first)
            if m0:
                base_type = normalize_ws(m0.group(1))
                for idx, d in enumerate(decls):
                    d = d.strip()
                    if idx == 0:
                        stars = m0.group(2).strip()
                        fname = m0.group(3)
                        arr = m0.group(4) or ""
                    else:
                        md = re.match(r"^(\**\s*)([A-Za-z_]\w*)(\[[^\]]*\])?$", d)
                        if not md:
                            raise ValueError(f"Cannot parse multi-declarator member: {stmt}")
                        stars = md.group(1).strip()
                        fname = md.group(2)
                        arr = md.group(3) or ""
                    full_t = normalize_ws(f"{base_type} {stars}".strip()) + arr
                    fields.append({"name": fname, "type": full_t})
                continue
        # Single field `<type> <name>[N]?`
        m = re.match(r"^(.+?)\s*(\**\s*)([A-Za-z_]\w*)\s*(\[[^\]]*\])?$", stmt)
        if not m:
            raise ValueError(f"Cannot parse struct field: {stmt}")
        base_t = m.group(1).strip()
        stars = m.group(2).strip()
        fname = m.group(3)
        arr = m.group(4) or ""
        full_t = normalize_ws(f"{base_t} {stars}".strip()) + arr
        fields.append({"name": fname, "type": full_t})
    return fields


def parse_header(filename: str, raw_text: str) -> Tuple[Dict[str, Any], List[str]]:
    hygiene_errors: List[str] = []

    if re.search(r"^\s*#\s*pragma\s+once\b", raw_text, re.M):
        hygiene_errors.append(f"{filename}: uses #pragma once (must use C11 #ifndef include guard)")
    if not re.search(r"^\s*#\s*ifndef\s+ARK_[A-Z0-9_]+_H\b", raw_text, re.M):
        hygiene_errors.append(f"{filename}: missing standard #ifndef ARK_*_H include guard")
    if 'extern "C"' not in raw_text:
        hygiene_errors.append(f"{filename}: missing extern \"C\" wrapper")

    stripped = join_continued_lines(strip_c_comments(raw_text))

    # Extract preprocessor macros (ARK_*)
    macros: Dict[str, Any] = {}
    macro_eval_env: Dict[str, Any] = {}
    non_pp_lines: List[str] = []
    for line in stripped.splitlines():
        m_def = re.match(r"^\s*#\s*define\s+(ARK_[A-Z0-9_]+)(\([^)]*\))?(?:\s+(.*))?$", line)
        if m_def:
            name = m_def.group(1)
            params = m_def.group(2)
            body = (m_def.group(3) or "").strip()
            if name.endswith("_H") and not body and params is None:
                continue  # Include guard
            if params is not None:
                macros[name] = {"params": normalize_ws(params), "body": normalize_ws(body)}
            else:
                val: Any = None
                if body.startswith('"') and body.endswith('"'):
                    val = body[1:-1]
                else:
                    val = eval_c_int_expr(body, macro_eval_env)
                if val is not None:
                    macro_eval_env[name] = val
                macros[name] = {"raw": normalize_ws(body), "value": val}
        elif not re.match(r"^\s*#", line):
            non_pp_lines.append(line)

    body_text = "\n".join(non_pp_lines)
    # Strip `extern "C" {` and its matching closing `}`
    body_text = re.sub(r'\bextern\s+"C"\s*\{', "", body_text)
    body_text = re.sub(r"\}\s*$", "", body_text.strip())

    # Check forbidden non-fixed-width integer types in C declarations
    for m_forb in FORBIDDEN_TYPES_RE.finditer(body_text):
        hygiene_errors.append(
            f"{filename}: non-fixed-width C integer type '{m_forb.group(0)}' in ABI declarations"
        )

    enums: Dict[str, List[Dict[str, Any]]] = {}
    typedefs: Dict[str, str] = {}
    structs: Dict[str, Dict[str, Any]] = {}

    for decl in split_top_level(body_text, ";"):
        decl = decl.strip()
        if not decl:
            continue
        # 1. typedef enum <Name> { ... } <Name>
        em = re.match(r"^typedef\s+enum\s+([A-Za-z_]\w*)\s*\{(.*)\}\s*([A-Za-z_]\w*)$", decl, re.S)
        if em:
            ename = em.group(3)
            items: List[Dict[str, Any]] = []
            next_val = 0
            enum_env = dict(macro_eval_env)
            for item in split_top_level(em.group(2), ","):
                item = item.strip()
                if not item:
                    continue
                if "=" in item:
                    k, expr = item.split("=", 1)
                    k = k.strip()
                    v = eval_c_int_expr(expr, enum_env)
                    if v is None:
                        raise ValueError(f"{filename}: cannot evaluate enum value for {ename}::{k} = {expr}")
                else:
                    k = item
                    v = next_val
                enum_env[k] = v
                next_val = v + 1
                items.append({"name": k, "value": v})
            enums[ename] = items
            continue

        # 2. typedef struct <Name> { ... } <Name>
        sm = re.match(r"^typedef\s+struct\s+([A-Za-z_]\w*)\s*\{(.*)\}\s*([A-Za-z_]\w*)$", decl, re.S)
        if sm:
            sname = sm.group(3)
            fields = parse_struct_fields(sm.group(2))
            is_api_table = (
                len(fields) >= 2
                and fields[0] == {"name": "api_version", "type": "uint32_t"}
                and fields[1] == {"name": "struct_size", "type": "uint32_t"}
            )
            if sname.endswith("API") and not is_api_table:
                hygiene_errors.append(
                    f"{filename}: API table struct {sname} must begin with (uint32_t api_version, uint32_t struct_size)"
                )
            structs[sname] = {
                "is_api_table": is_api_table,
                "fields": fields,
            }
            continue

        # 3. typedef <ret> (*<Name>)(<params>)
        fm = re.match(r"^typedef\s+(.+?)\(\s*\*\s*([A-Za-z_]\w*)\s*\)\s*\((.*)\)$", decl, re.S)
        if fm:
            ret_t = normalize_ws(fm.group(1))
            tname = fm.group(2)
            params = strip_param_names(fm.group(3))
            typedefs[tname] = f"{ret_t} (*)({params})"
            continue

        # 4. Opaque forward struct typedef: `typedef struct <Name> <Alias>`
        om = re.match(r"^typedef\s+struct\s+([A-Za-z_]\w*)\s+([A-Za-z_]\w*)$", decl)
        if om:
            typedefs[om.group(2)] = f"struct {om.group(1)}"
            continue

        # 5. Scalar/handle alias typedef: `typedef <fixed-width-type> <Alias>`
        am = re.match(r"^typedef\s+([A-Za-z_][\w\s\*]*?)\s+([A-Za-z_]\w*)$", decl)
        if am:
            typedefs[am.group(2)] = normalize_ws(am.group(1))
            continue

        hygiene_errors.append(f"{filename}: unrecognized top-level C-ABI declaration: {decl[:80]}")

    # Check version macro packing hygiene
    for mname, mdata in macros.items():
        if mname.endswith("_API_VERSION") or mname == "ARK_API_VERSION_PACKED":
            val = mdata.get("value")
            if not isinstance(val, int):
                hygiene_errors.append(f"{filename}: version macro {mname} did not evaluate to an integer")
            else:
                major = val >> 16
                minor = val & 0xFFFF
                if (major == 0 and minor == 0) or minor >= 256:
                    hygiene_errors.append(
                        f"{filename}: invalid packed version {mname}=0x{val:08x} (major={major}, minor={minor})"
                    )

    parsed = {
        "macros": {k: macros[k] for k in sorted(macros)},
        "enums": {k: enums[k] for k in sorted(enums)},
        "typedefs": {k: typedefs[k] for k in sorted(typedefs)},
        "structs": {k: structs[k] for k in sorted(structs)},
    }
    return parsed, hygiene_errors


def collect_snapshot_from_dir(c_api_dir: pathlib.Path) -> Tuple[Dict[str, Any], List[str]]:
    headers: Dict[str, Any] = {}
    hygiene_errors: List[str] = []
    for path in sorted(c_api_dir.glob("ark_*.h")):
        if path.name in EXCLUDED_HEADERS:
            continue
        parsed, errs = parse_header(path.name, path.read_text(encoding="utf-8"))
        headers[path.name] = parsed
        hygiene_errors.extend(errs)
    ark_api = headers.get("ark_api.h", {}).get("macros", {})
    packed = ark_api.get("ARK_API_VERSION_PACKED", {}).get("value", 0)
    snap = {
        "schema_version": 1,
        "frozen_api_version": f"{packed >> 16}.{packed & 0xFFFF}",
        "frozen_api_version_packed": packed,
        "headers": headers,
    }
    return snap, hygiene_errors


def collect_snapshot_from_git(ref: str) -> Tuple[Dict[str, Any], List[str]]:
    ls = subprocess.run(
        ["git", "ls-tree", "--name-only", ref, "sdk/c_api/"],
        cwd=ROOT,
        capture_output=True,
        text=True,
        check=True,
    )
    headers: Dict[str, Any] = {}
    hygiene_errors: List[str] = []
    for line in sorted(ls.stdout.splitlines()):
        rel = line.strip()
        name = pathlib.Path(rel).name
        if not name.startswith("ark_") or not name.endswith(".h") or name in EXCLUDED_HEADERS:
            continue
        show = subprocess.run(
            ["git", "show", f"{ref}:{rel}"],
            cwd=ROOT,
            capture_output=True,
            text=True,
            check=True,
        )
        parsed, errs = parse_header(name, show.stdout)
        headers[name] = parsed
        hygiene_errors.extend(errs)
    ark_api = headers.get("ark_api.h", {}).get("macros", {})
    packed = ark_api.get("ARK_API_VERSION_PACKED", {}).get("value", 0)
    snap = {
        "schema_version": 1,
        "frozen_api_version": f"{packed >> 16}.{packed & 0xFFFF}",
        "frozen_api_version_packed": packed,
        "headers": headers,
    }
    return snap, hygiene_errors


def header_packed_version(hdata: Dict[str, Any], filename: str) -> Optional[int]:
    macros = hdata.get("macros", {})
    if filename == "ark_api.h":
        v = macros.get("ARK_API_VERSION_PACKED", {}).get("value")
        return v if isinstance(v, int) else None
    for k, v in macros.items():
        if k.endswith("_API_VERSION") and isinstance(v.get("value"), int):
            return v["value"]
    return None


def compare_snapshots(baseline: Dict[str, Any], current: Dict[str, Any]) -> List[str]:
    """Compare current snapshot against frozen baseline. Returns list of breaking-change errors."""
    errors: List[str] = []
    base_headers = baseline.get("headers", {})
    curr_headers = current.get("headers", {})

    for hname, bh in base_headers.items():
        if hname not in curr_headers:
            errors.append(f"BREAKING: Frozen header removed: sdk/c_api/{hname}")
            continue
        ch = curr_headers[hname]

        # Track whether header minor version bumped cleanly (same major, minor > base_minor)
        b_ver = header_packed_version(bh, hname)
        c_ver = header_packed_version(ch, hname)
        minor_bumped = (
            b_ver is not None
            and c_ver is not None
            and (c_ver >> 16) == (b_ver >> 16)
            and (c_ver & 0xFFFF) > (b_ver & 0xFFFF)
        )

        # 1. Macros
        bm = bh.get("macros", {})
        cm = ch.get("macros", {})
        for mname, mval in bm.items():
            if mname not in cm:
                errors.append(f"BREAKING: {hname}: macro {mname} removed")
                continue
            if cm[mname] != mval:
                # Allow monotonic minor bump on version macros only
                is_ver_macro = (
                    mname.endswith("_API_VERSION")
                    or mname in ("ARK_API_VERSION_MINOR", "ARK_API_VERSION_PACKED")
                )
                if is_ver_macro and minor_bumped:
                    continue
                errors.append(
                    f"BREAKING: {hname}: macro {mname} changed from {mval} to {cm[mname]}"
                )

        # 2. Enums
        be = bh.get("enums", {})
        ce = ch.get("enums", {})
        for ename, bitems in be.items():
            if ename not in ce:
                errors.append(f"BREAKING: {hname}: enum {ename} removed")
                continue
            cmap = {it["name"]: it["value"] for it in ce[ename]}
            for it in bitems:
                if it["name"] not in cmap:
                    errors.append(f"BREAKING: {hname}: enum {ename}::{it['name']} removed")
                elif cmap[it["name"]] != it["value"]:
                    errors.append(
                        f"BREAKING: {hname}: enum {ename}::{it['name']} changed value {it['value']} -> {cmap[it['name']]}"
                    )

        # 3. Callback typedefs
        bt = bh.get("typedefs", {})
        ct = ch.get("typedefs", {})
        for tname, tsig in bt.items():
            if tname not in ct:
                errors.append(f"BREAKING: {hname}: typedef {tname} removed")
            elif ct[tname] != tsig:
                errors.append(
                    f"BREAKING: {hname}: typedef {tname} changed '{tsig}' -> '{ct[tname]}'"
                )

        # 4. Structs
        bs = bh.get("structs", {})
        cs = ch.get("structs", {})
        for sname, sdata in bs.items():
            if sname not in cs:
                errors.append(f"BREAKING: {hname}: struct {sname} removed")
                continue
            bfields = sdata["fields"]
            cfields = cs[sname]["fields"]
            if len(cfields) < len(bfields):
                errors.append(
                    f"BREAKING: {hname}: struct {sname} shrunk from {len(bfields)} to {len(cfields)} fields"
                )
                continue
            for idx, bf in enumerate(bfields):
                cf = cfields[idx]
                if cf != bf:
                    errors.append(
                        f"BREAKING: {hname}: struct {sname} field #{idx} changed "
                        f"'{bf['type']} {bf['name']}' -> '{cf['type']} {cf['name']}'"
                    )
            if len(cfields) > len(bfields):
                if hname == "ark_api.h" and sname == "ArkHostAPI" and len(cfields) > FROZEN_ARK_HOST_API_MAX_FIELDS:
                    errors.append(
                        f"BREAKING (ADR-005): {hname}: ArkHostAPI is permanently frozen at v2.0 "
                        f"({FROZEN_ARK_HOST_API_MAX_FIELDS - 2} bootstrap methods); found {len(cfields) - 2}. "
                        "Publish new host capabilities as layered ModBus service tables instead"
                    )
                elif not sdata.get("is_api_table"):
                    errors.append(
                        f"BREAKING: {hname}: non-versioned POD struct {sname} appended fields "
                        f"(changes sizeof without struct_size negotiation)"
                    )
                elif not minor_bumped:
                    errors.append(
                        f"BREAKING: {hname}: API table {sname} appended fields without bumping minor version"
                    )

    return errors


def run_self_test() -> int:
    snap, errs = collect_snapshot_from_dir(C_API_DIR)
    if errs:
        print("Self-test failed: current headers have hygiene errors:", errs)
        return 1

    # 1. Identical snapshot -> 0 errors
    assert compare_snapshots(snap, copy.deepcopy(snap)) == [], "Identical snapshot must pass"

    # 2. Removing a field from ArkHostAPI -> BREAKING
    mut_del = copy.deepcopy(snap)
    mut_del["headers"]["ark_api.h"]["structs"]["ArkHostAPI"]["fields"].pop()
    assert compare_snapshots(snap, mut_del), "Field removal must be flagged BREAKING"

    # 3. Reordering fields -> BREAKING
    mut_reorder = copy.deepcopy(snap)
    f = mut_reorder["headers"]["ark_api.h"]["structs"]["ArkHostAPI"]["fields"]
    f[2], f[3] = f[3], f[2]
    assert compare_snapshots(snap, mut_reorder), "Field reordering must be flagged BREAKING"

    # 4. Changing enum value -> BREAKING
    mut_enum = copy.deepcopy(snap)
    mut_enum["headers"]["ark_api.h"]["enums"]["ArkNetworkMode"][1]["value"] = 99
    assert compare_snapshots(snap, mut_enum), "Enum value mutation must be flagged BREAKING"

    # 5. Appending to a POD struct without struct_size -> BREAKING
    mut_pod = copy.deepcopy(snap)
    mut_pod["headers"]["ark_gameplay_api.h"]["structs"]["ArkGameplaySnapshot"]["fields"].append(
        {"name": "extra", "type": "int32_t"}
    )
    assert compare_snapshots(snap, mut_pod), "POD struct growth must be flagged BREAKING"

    # 6. Appending to an API table WITHOUT bumping minor version -> BREAKING
    mut_api_nobump = copy.deepcopy(snap)
    mut_api_nobump["headers"]["ark_gameplay_api.h"]["structs"]["ArkGameplayAPI"]["fields"].append(
        {"name": "new_fn", "type": "bool (*)(void)"}
    )
    assert compare_snapshots(snap, mut_api_nobump), "API table append without minor bump must fail"

    # 7. Appending to an API table WITH monotonic minor bump -> ALLOWED
    mut_api_bump = copy.deepcopy(mut_api_nobump)
    cur_gp_ver = snap["headers"]["ark_gameplay_api.h"]["macros"]["ARK_GAMEPLAY_API_VERSION"]["value"]
    next_gp_ver = cur_gp_ver + 1
    mut_api_bump["headers"]["ark_gameplay_api.h"]["macros"]["ARK_GAMEPLAY_API_VERSION"] = {
        "raw": f"0x{next_gp_ver:08x}u",
        "value": next_gp_ver,
    }
    assert compare_snapshots(snap, mut_api_bump) == [], "Valid minor-bumped API append must pass"

    # 8. ADR-005: Appending to ArkHostAPI past v2.0 (18 bootstrap methods) is FORBIDDEN even with a minor bump
    mut_host_grow = copy.deepcopy(snap)
    mut_host_grow["headers"]["ark_api.h"]["structs"]["ArkHostAPI"]["fields"].append(
        {"name": "forbidden_new_host_fn", "type": "bool (*)(void)"}
    )
    cur_minor = snap["headers"]["ark_api.h"]["macros"]["ARK_API_VERSION_MINOR"]["value"]
    next_minor = cur_minor + 1
    next_packed = (2 << 16) | (next_minor & 0xFFFF)
    mut_host_grow["headers"]["ark_api.h"]["macros"]["ARK_API_VERSION_MINOR"] = {
        "raw": f"{next_minor}u",
        "value": next_minor,
    }
    mut_host_grow["headers"]["ark_api.h"]["macros"]["ARK_API_VERSION_PACKED"] = {
        "raw": f"0x{next_packed:08x}u",
        "value": next_packed,
    }
    host_errs = compare_snapshots(snap, mut_host_grow)
    assert any("ADR-005" in e for e in host_errs), "ADR-005 must reject growing ArkHostAPI past v2.0"

    print("C-ABI diff gate self-test: 8/8 checks passed")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="ArkModLoader C-ABI Hygiene, Snapshot & Diff Gate")
    ap.add_argument("--hygiene-only", action="store_true",
                    help="Validate pure C11 ABI hygiene & table header conventions without a frozen lockfile (pre-1.0 mode)")
    ap.add_argument("--lock", type=pathlib.Path, default=DEFAULT_LOCK_PATH,
                    help="Path to frozen C-ABI lockfile JSON")
    ap.add_argument("--write-lock", action="store_true",
                    help="Generate/overwrite the frozen C-ABI lockfile from current sdk/c_api headers")
    ap.add_argument("--diff-against", metavar="GIT_REF",
                    help="Diff current sdk/c_api headers against a git commit/branch instead of lockfile")
    ap.add_argument("--report-only", action="store_true",
                    help="Report breaking diffs as informational warnings without failing (pre-1.0 PR diff mode)")
    ap.add_argument("--self-test", action="store_true",
                    help="Run internal breaking/additive compatibility self-tests")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    current, hygiene_errors = collect_snapshot_from_dir(C_API_DIR)
    if hygiene_errors:
        for e in hygiene_errors:
            print(f"[FAIL] {e}", file=sys.stderr)
        return 1

    hdr_count = len(current["headers"])
    struct_count = sum(len(h["structs"]) for h in current["headers"].values())
    api_tables = sum(
        1 for h in current["headers"].values() for s in h["structs"].values() if s["is_api_table"]
    )

    if args.write_lock:
        args.lock.write_text(json.dumps(current, indent=2, sort_keys=False) + "\n", encoding="utf-8")
        enum_count = sum(len(h["enums"]) for h in current["headers"].values())
        print(
            f"Wrote C-ABI v{current['frozen_api_version']} lockfile: {args.lock.relative_to(ROOT)} "
            f"({hdr_count} headers, {struct_count} structs, {enum_count} enums)"
        )
        return 0

    if args.hygiene_only:
        print(
            f"[PASS] C-ABI pre-1.0 hygiene gate (v{current['frozen_api_version']}): "
            f"{hdr_count} headers, {api_tables} versioned API tables, {struct_count} structs verified"
        )
        return 0

    if args.diff_against:
        baseline, base_errs = collect_snapshot_from_git(args.diff_against)
        if base_errs:
            print(f"[WARN] Baseline ref {args.diff_against} had hygiene warnings: {len(base_errs)}")
    else:
        if not args.lock.is_file():
            print(f"[FAIL] Frozen C-ABI lockfile not found: {args.lock} (use --hygiene-only in pre-1.0 mode)", file=sys.stderr)
            return 1
        baseline = json.loads(args.lock.read_text(encoding="utf-8"))

    diff_errors = compare_snapshots(baseline, current)
    if diff_errors:
        prefix = "[INFO]" if args.report_only else "[FAIL]"
        stream = sys.stdout if args.report_only else sys.stderr
        for e in diff_errors:
            print(f"{prefix} {e}", file=stream)
        if not args.report_only:
            return 1
        print(
            f"[PASS] C-ABI pre-1.0 informational diff against {args.diff_against or args.lock.name}: "
            f"{len(diff_errors)} breaking change(s) reported (non-blocking)"
        )
        return 0

    print(
        f"[PASS] C-ABI v{current['frozen_api_version']} compatibility gate: "
        f"{hdr_count} headers, {api_tables} versioned API tables, {struct_count} structs verified"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
