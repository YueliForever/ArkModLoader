#!/usr/bin/env python3
"""
ArkModLoader Declarative Lua SDK Documentation & LuaLS Meta Generator (M7.8).

Parses the authoritative `LuaFunctionSpec` / `LuaNamespaceSpec` declarative tables
under `runtime/script_host/bindings/lua_bind_*.cpp` and generates:
  1. `sdk/lua_meta/ark.meta.lua` — LuaLS (`---@meta`) IDE completion & type stubs
  2. `docs/API_REFERENCE.md`     — Complete Markdown Lua API reference

Usage:
  python tools/gen_lua_api_docs.py          # Generate / update files
  python tools/gen_lua_api_docs.py --check  # Verify generated files are up-to-date
"""

from __future__ import annotations

import argparse
import dataclasses
import pathlib
import re
import sys
from typing import Dict, List, Optional, Tuple

ROOT = pathlib.Path(__file__).resolve().parent.parent
RUNTIME_DIR = ROOT / "runtime"
EXTENSIONS_DIR = ROOT / "extensions"
OUT_META = ROOT / "sdk" / "lua_meta" / "ark.meta.lua"
OUT_MD = ROOT / "docs" / "API_REFERENCE.md"

TIER_LABELS = {
    "Standard": "standard",
    "OfflineOnly": "offline",
    "Privileged": "privileged",
    "ARK_LUA_TIER_STANDARD": "standard",
    "ARK_LUA_TIER_OFFLINE_ONLY": "offline",
    "ARK_LUA_TIER_PRIVILEGED": "privileged",
}

THREAD_LABELS = {
    "Any": "any",
    "MainGl": "main_gl",
    "ARK_LUA_THREAD_ANY": "any",
    "ARK_LUA_THREAD_MAIN_GL": "main_gl",
}

STABILITY_LABELS = {
    "Stable": "stable",
    "Experimental": "experimental",
    "Deprecated": "deprecated",
    "ARK_LUA_STABILITY_STABLE": "stable",
    "ARK_LUA_STABILITY_EXPERIMENTAL": "experimental",
    "ARK_LUA_STABILITY_DEPRECATED": "deprecated",
}


@dataclasses.dataclass
class FuncMeta:
    name: str
    c_fn: str
    capability: str
    tier: str
    thread: str
    signature: Optional[str]
    since: str
    doc: Optional[str]
    auto_gate: bool
    source_file: str
    stability: str = "stable"


@dataclasses.dataclass
class NamespaceMeta:
    path: str
    since: str
    doc: str
    functions: List[FuncMeta] = dataclasses.field(default_factory=list)
    extra_fields: List[Tuple[str, str, str]] = dataclasses.field(default_factory=list)
    source_files: List[str] = dataclasses.field(default_factory=list)


def _unquote(raw: str) -> Optional[str]:
    raw = raw.strip()
    if raw == "nullptr":
        return None
    if len(raw) >= 2 and raw[0] == '"' and raw[-1] == '"':
        return raw[1:-1].replace('\\"', '"').replace("\\\\", "\\")
    return raw


def _split_top_level_csv(text: str) -> List[str]:
    parts: List[str] = []
    cur: List[str] = []
    in_str = False
    esc = False
    depth = 0
    for ch in text:
        if in_str:
            cur.append(ch)
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
            continue
        if ch == '"':
            in_str = True
            cur.append(ch)
        elif ch in "({[":
            depth += 1
            cur.append(ch)
        elif ch in ")}]":
            depth -= 1
            cur.append(ch)
        elif ch == "," and depth == 0:
            parts.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    tail = "".join(cur).strip()
    if tail:
        parts.append(tail)
    return parts


def parse_bindings(generated: Optional[Dict[pathlib.Path, str]] = None) -> Tuple[Dict[str, NamespaceMeta], List[Tuple[str, str]]]:
    namespaces: Dict[str, NamespaceMeta] = {}
    root_constants: List[Tuple[str, str]] = []

    arr_pat = re.compile(
        r"static\s+constexpr\s+LuaFunctionSpec\s+(\w+)\s*\[\]\s*=\s*\{(.*?)\};",
        re.S,
    )
    native_arr_pat = re.compile(
        r"static\s+constexpr\s+ArkNativeLuaFunctionSpec\s+(\w+)\s*\[\]\s*=\s*\{(.*?)\};",
        re.S,
    )
    entry_pat = re.compile(r"\{([^{}]+)\}", re.S)
    reg_pat = re.compile(
        r'reg\.register_namespace\s*\(\s*\{\s*"([^"]*)"\s*,\s*(\w+)\s*,\s*std::size\(\s*\2\s*\)\s*,\s*"([^"]*)"\s*,\s*("[^"]*"|nullptr)(?:\s*,\s*LuaApiStability::(\w+))?\s*\}\s*\)',
        re.S,
    )
    native_ns_pat = re.compile(
        r'ArkNativeLuaNamespaceSpec\s+\w+\s*\{\s*"([^"]*)"\s*,\s*(\w+)\s*,\s*std::size\(\s*\2\s*\)\s*,\s*"([^"]*)"\s*,\s*("[^"]*"|nullptr)(?:\s*,\s*(ARK_LUA_STABILITY_\w+))?',
        re.S,
    )

    binding_files = sorted(
        p for p in RUNTIME_DIR.rglob("*.cpp")
        if p.name.startswith("lua_bind_") or p.name.endswith("_lua_bind.cpp")
    )
    if EXTENSIONS_DIR.is_dir():
        binding_files.extend(sorted(EXTENSIONS_DIR.rglob("*_lua_bridge.cpp")))
    for cpp in binding_files:
        text = cpp.read_text(encoding="utf-8")
        rel = cpp.relative_to(ROOT).as_posix()
        include = re.search(r'^#include "(generated/idl_\w+\.generated\.hpp)"$', text, re.M)
        if include:
            path = cpp.relative_to(ROOT).parent / include.group(1)
            generated_text = generated.get(path) if generated is not None else None
            if generated_text is None and (ROOT / path).is_file():
                generated_text = (ROOT / path).read_text(encoding="utf-8")
            if generated_text:
                text = text[:include.start()] + generated_text + text[include.end():]

        # Parse function arrays in this translation unit
        arrays: Dict[str, List[FuncMeta]] = {}
        for m in arr_pat.finditer(text):
            arr_name = m.group(1)
            body = m.group(2)
            funcs: List[FuncMeta] = []
            for em in entry_pat.finditer(body):
                fields = _split_top_level_csv(em.group(1))
                if len(fields) < 9:
                    continue
                fn_name = _unquote(fields[0]) or ""
                c_fn = fields[1].strip()
                cap = fields[2].strip()
                tier = fields[3].strip().split("::")[-1]
                thread = fields[4].strip().split("::")[-1]
                sig = _unquote(fields[5])
                since = _unquote(fields[6]) or "0.1"
                doc = _unquote(fields[7])
                auto_gate = fields[8].strip().lower() == "true"
                raw_stab = fields[9].strip().split("::")[-1] if len(fields) >= 10 else "Stable"
                stability = STABILITY_LABELS.get(raw_stab, raw_stab.lower())
                if fn_name:
                    funcs.append(
                        FuncMeta(
                            name=fn_name,
                            c_fn=c_fn,
                            capability=cap,
                            tier=TIER_LABELS.get(tier, tier.lower()),
                            thread=THREAD_LABELS.get(thread, thread.lower()),
                            signature=sig,
                            since=since,
                            doc=doc,
                            auto_gate=auto_gate,
                            source_file=rel,
                            stability=stability,
                        )
                    )
            arrays[arr_name] = funcs

        # Parse C-ABI v1.1 ArkNativeLuaFunctionSpec arrays from standalone extensions (M9.2)
        for m in native_arr_pat.finditer(text):
            arr_name = m.group(1)
            body = m.group(2)
            funcs = []
            # Each entry contains a trailing `{0, 0, 0}` reserved initializer; parse by top-level braces.
            depth = 0
            start = -1
            for idx, ch in enumerate(body):
                if ch == "{":
                    if depth == 0:
                        start = idx + 1
                    depth += 1
                elif ch == "}":
                    depth -= 1
                    if depth == 0 and start >= 0:
                        fields = _split_top_level_csv(body[start:idx])
                        start = -1
                        if len(fields) < 11:
                            continue
                        fn_name = _unquote(fields[0]) or ""
                        c_fn = fields[1].strip()
                        cap = fields[3].strip()
                        tier = fields[4].strip()
                        thread = fields[5].strip()
                        raw_stab = fields[6].strip()
                        sig = _unquote(fields[7])
                        since = _unquote(fields[8]) or "0.1"
                        doc = _unquote(fields[9])
                        auto_gate = fields[10].strip().lower() == "true"
                        stability = STABILITY_LABELS.get(raw_stab, raw_stab.lower())
                        if fn_name:
                            funcs.append(
                                FuncMeta(
                                    name=fn_name,
                                    c_fn=c_fn,
                                    capability=cap,
                                    tier=TIER_LABELS.get(tier, tier.lower()),
                                    thread=THREAD_LABELS.get(thread, thread.lower()),
                                    signature=sig,
                                    since=since,
                                    doc=doc,
                                    auto_gate=auto_gate,
                                    source_file=rel,
                                    stability=stability,
                                )
                            )
            arrays[arr_name] = funcs

        # Parse register_namespace calls (both runtime LuaNamespaceSpec & standalone ArkNativeLuaNamespaceSpec)
        reg_matches = list(reg_pat.finditer(text)) + list(native_ns_pat.finditer(text))
        for m in reg_matches:
            ns_path = m.group(1)
            arr_name = m.group(2)
            since = m.group(3)
            doc = _unquote(m.group(4)) or ""
            ns_stab_raw = m.group(5) or "Stable"
            ns_stab = STABILITY_LABELS.get(ns_stab_raw, ns_stab_raw.lower())
            funcs = [
                dataclasses.replace(
                    f,
                    stability=(f.stability if f.stability != "stable" else ns_stab),
                )
                for f in arrays.get(arr_name, [])
            ]

            if ns_path not in namespaces:
                namespaces[ns_path] = NamespaceMeta(path=ns_path, since=since, doc=doc)
            ns = namespaces[ns_path]
            # When multiple modules contribute to the same namespace (e.g. ui + pause_ui,
            # platform + import_assets), keep the primary (earliest-introduced) since & doc.
            def _ver_tuple(v: str) -> Tuple[int, ...]:
                parts = []
                for tok in v.split("."):
                    try:
                        parts.append(int(tok))
                    except ValueError:
                        parts.append(0)
                return tuple(parts)

            if doc and (not ns.doc or _ver_tuple(since) < _ver_tuple(ns.since)):
                ns.since = since
                ns.doc = doc
            if rel not in ns.source_files:
                ns.source_files.append(rel)
            existing_names = {f.name for f in ns.functions}
            for f in funcs:
                if f.name not in existing_names:
                    ns.functions.append(f)
                    existing_names.add(f.name)

        # Parse root integer constants from register_root
        if '"root_constants"' in text:
            m_rc = re.search(
                r'register_custom_namespace_hook\s*\(\s*"root_constants"(.*?)\}\);',
                text,
                re.S,
            )
            if m_rc:
                for const_name in re.findall(r'lua_setfield\s*\([^,]+,[^,]+,\s*"([A-Z0-9_]+)"\s*\)', m_rc.group(1)):
                    root_constants.append((const_name, "integer"))

        # Parse special non-function fields from register_json in lua_bind_json.cpp
        if cpp.name == "lua_bind_json.cpp":
            if "json" in namespaces:
                namespaces["json"].extra_fields.extend(
                    [
                        ("null", "lightuserdata", "Sentinel userdata representing JSON `null`"),
                        ("array", "table", "Metatable tag forcing empty tables to encode as JSON `[]`"),
                    ]
                )

    return namespaces, root_constants


def _ns_sort_key(path: str) -> Tuple[int, str]:
    return (0 if path == "" else 1, path)


def _parse_sig_for_luals(sig: Optional[str]) -> Tuple[List[Tuple[str, str]], List[str]]:
    """
    Parse simple signature string like `(namespace?: string, limit: integer) -> table[]`
    into LuaLS @param list and @return list. Falls back gracefully to varargs.
    """
    if not sig:
        return [("...", "any")], ["any"]
    m = re.match(r"^\(([^)]*)\)\s*(?:->\s*(.+))?$", sig.strip())
    if not m:
        return [("...", "any")], ["any"]
    params_raw = m.group(1).strip()
    ret_raw = (m.group(2) or "").strip()
    params: List[Tuple[str, str]] = []
    if params_raw:
        for item in params_raw.split(","):
            item = item.strip()
            if not item:
                continue
            if ":" in item:
                pname, ptype = item.split(":", 1)
                params.append((pname.strip(), ptype.strip()))
            else:
                params.append((item, "any"))
    returns: List[str] = []
    if ret_raw and ret_raw != "nil" and ret_raw != "void":
        for r in ret_raw.split(","):
            r = r.strip()
            if r:
                returns.append(r)
    return params, returns


def _lua_param_names(params: List[Tuple[str, str]]) -> str:
    names: List[str] = []
    for pname, _ in params:
        clean = pname.rstrip("?")
        if clean == "...":
            names.append("...")
        elif re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", clean):
            names.append(clean)
        else:
            names.append("arg")
    return ", ".join(names)


def render_luals_meta(
    namespaces: Dict[str, NamespaceMeta],
    root_constants: List[Tuple[str, str]],
) -> str:
    lines: List[str] = [
        "---@meta",
        "-- AUTO-GENERATED by tools/gen_lua_api_docs.py from runtime/script_host/bindings/lua_bind_*.cpp.",
        "-- Do not edit manually; run `python tools/gen_lua_api_docs.py` after modifying LuaFunctionSpec tables.",
        "",
    ]

    # Collect nested child namespaces per parent (e.g. "" -> ["vfs", "ui", ...], "ui" -> ["ui.tree", "ui.csb"])
    children_of: Dict[str, List[str]] = {}
    for path in sorted(namespaces.keys(), key=_ns_sort_key):
        if path == "":
            continue
        if "." in path:
            parent = path.rsplit(".", 1)[0]
        else:
            parent = ""
        children_of.setdefault(parent, []).append(path)

    # Root class `ark`
    lines.append("---@class ark")
    for cname, ctype in root_constants:
        lines.append(f"---@field {cname} {ctype}")
    for child in children_of.get("", []):
        lines.append(f"---@field {child} ark.{child}")
    lines.append("ark = {}")
    lines.append("")

    # Root functions
    root_ns = namespaces.get("")
    if root_ns:
        for fn in root_ns.functions:
            _emit_luals_fn(lines, "ark", fn)

    # Sub-namespaces
    for path in sorted(namespaces.keys(), key=_ns_sort_key):
        if path == "":
            continue
        ns = namespaces[path]
        cls_name = f"ark.{path}"
        if ns.doc:
            lines.append(f"---{ns.doc} (since {ns.since})")
        lines.append(f"---@class {cls_name}")
        for ef_name, ef_type, ef_doc in ns.extra_fields:
            lines.append(f"---@field {ef_name} {ef_type} {ef_doc}")
        for child in children_of.get(path, []):
            leaf = child.rsplit(".", 1)[1]
            lines.append(f"---@field {leaf} ark.{child}")
        lines.append(f"{cls_name} = {{}}")
        lines.append("")
        for fn in ns.functions:
            _emit_luals_fn(lines, cls_name, fn)

    return "\n".join(lines).rstrip() + "\n"


def _emit_luals_fn(lines: List[str], owner: str, fn: FuncMeta) -> None:
    if fn.doc:
        lines.append(f"---{fn.doc}")
    meta_bits = [f"tier={fn.tier}", f"thread={fn.thread}", f"since={fn.since}"]
    if fn.capability and fn.capability != "ARK_CAP_NONE":
        meta_bits.append(f"cap={fn.capability}")
    lines.append(f"---[{', '.join(meta_bits)}]")
    params, returns = _parse_sig_for_luals(fn.signature)
    for pname, ptype in params:
        lines.append(f"---@param {pname} {ptype}")
    for rtype in returns:
        lines.append(f"---@return {rtype}")
    lines.append(f"function {owner}.{fn.name}({_lua_param_names(params)}) end")
    lines.append("")


def render_markdown(
    namespaces: Dict[str, NamespaceMeta],
    root_constants: List[Tuple[str, str]],
) -> str:
    sorted_paths = sorted(namespaces.keys(), key=_ns_sort_key)
    total_fns = sum(len(namespaces[p].functions) for p in sorted_paths)
    total_ns = len(sorted_paths)

    lines: List[str] = [
        "# ArkModLoader Lua SDK API Reference",
        "",
        "> **Auto-generated** from the declarative `LuaNamespaceSpec` / `LuaFunctionSpec` tables in `runtime/script_host/bindings/lua_bind_*.cpp` via `python tools/gen_lua_api_docs.py`.",
        "> Runtime reflection is also available directly inside Lua via `ark.registry.api_metadata([namespace])`.",
        "",
        f"- **Namespaces**: `{total_ns}` (including root `ark`)",
        f"- **Functions**: `{total_fns}`",
        f"- **Root Constants**: `{len(root_constants)}`",
        "",
        "## Namespaces",
        "",
        "| Namespace | Functions | Since | Description |",
        "|---|---:|---|---|",
    ]

    for path in sorted_paths:
        ns = namespaces[path]
        display = "ark" if path == "" else f"ark.{path}"
        anchor = display.replace(".", "")
        desc = ns.doc.replace("|", "\\|") if ns.doc else ""
        lines.append(f"| [`{display}`](#{anchor}) | {len(ns.functions)} | `{ns.since}` | {desc} |")

    lines.append("")

    if root_constants:
        lines.append("## Root Constants")
        lines.append("")
        lines.append("| Constant | Type |")
        lines.append("|---|---|")
        for cname, ctype in root_constants:
            lines.append(f"| `ark.{cname}` | `{ctype}` |")
        lines.append("")

    for path in sorted_paths:
        ns = namespaces[path]
        display = "ark" if path == "" else f"ark.{path}"
        lines.append(f"## `{display}`")
        lines.append("")
        if ns.doc:
            lines.append(f"{ns.doc} *(since `{ns.since}`)*")
            lines.append("")
        if ns.extra_fields:
            lines.append("**Fields**:")
            lines.append("")
            for ef_name, ef_type, ef_doc in ns.extra_fields:
                lines.append(f"- `{display}.{ef_name}` (`{ef_type}`): {ef_doc}")
            lines.append("")
        lines.append("| Function | Tier | Capability | Thread | Since | Notes |")
        lines.append("|---|---|---|---|---|---|")
        for fn in ns.functions:
            cap_str = "-" if fn.capability == "ARK_CAP_NONE" else f"`{fn.capability}`"
            note_parts: List[str] = []
            if fn.signature:
                signature = fn.signature.replace("|", "\\|")
                note_parts.append(f"`{signature}`")
            if fn.doc:
                note_parts.append(fn.doc.replace("|", "\\|"))
            notes = " — ".join(note_parts) if note_parts else ""
            lines.append(
                f"| `{display}.{fn.name}` | `{fn.tier}` | {cap_str} | `{fn.thread}` | `{fn.since}` | {notes} |"
            )
        lines.append("")

    return "\n".join(lines).rstrip() + "\n"


def main() -> int:
    ap = argparse.ArgumentParser(description="Generate LuaLS meta stubs & Markdown API docs from SDK IDL / LuaFunctionSpec")
    ap.add_argument("--check", action="store_true", help="Verify generated files match authoritative IDL & bindings without writing")
    args = ap.parse_args()

    # M8.6: Delegate to the single-source contract SDK IDL engine when sdk/idl/manifest.yaml exists
    idl_manifest = ROOT / "sdk" / "idl" / "manifest.yaml"
    if idl_manifest.is_file():
        tools_dir = pathlib.Path(__file__).resolve().parent
        if str(tools_dir) not in sys.path:
            sys.path.insert(0, str(tools_dir))
        import sdk_idl  # noqa: E402
        return sdk_idl.run_generate_or_check(check_only=args.check)

    namespaces, root_constants = parse_bindings()
    if not namespaces:
        print("[FAIL] No LuaNamespaceSpec / LuaFunctionSpec tables found!", file=sys.stderr)
        return 1

    meta_text = render_luals_meta(namespaces, root_constants)
    md_text = render_markdown(namespaces, root_constants)

    if args.check:
        ok = True
        for path, expected in ((OUT_META, meta_text), (OUT_MD, md_text)):
            if not path.is_file():
                print(f"[FAIL] Missing generated file: {path.relative_to(ROOT).as_posix()}", file=sys.stderr)
                ok = False
                continue
            actual = path.read_bytes().decode("utf-8").replace("\r\n", "\n")
            if actual != expected:
                print(
                    f"[FAIL] Out-of-sync generated file: {path.relative_to(ROOT).as_posix()} "
                    "(run `python tools/gen_lua_api_docs.py`)",
                    file=sys.stderr,
                )
                ok = False
        if not ok:
            return 1
        total_fns = sum(len(ns.functions) for ns in namespaces.values())
        print(f"[PASS] Lua API docs in sync ({len(namespaces)} namespaces, {total_fns} functions)")
        return 0

    for path, content in ((OUT_META, meta_text), (OUT_MD, md_text)):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content.encode("utf-8"))
        print(f"[GEN] Wrote {path.relative_to(ROOT).as_posix()} ({len(content)} bytes)")

    total_fns = sum(len(ns.functions) for ns in namespaces.values())
    print(f"[DONE] Generated docs for {len(namespaces)} namespaces, {total_fns} functions, {len(root_constants)} root constants.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
