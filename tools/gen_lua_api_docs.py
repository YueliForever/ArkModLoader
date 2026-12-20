#!/usr/bin/env python3
"""
Check runtime Lua registrations and parse IDL signatures for tools/sdk_idl.py.
The legacy command delegates all writes to the single IDL generator.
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


_TOKEN = re.compile(r"""[a-zA-Z_]\w*(?:\.[a-zA-Z_]\w*)*|'(?:\\.|[^'\\])*'|"(?:\\.|[^"\\])*"|\.\.\.|->|-?\d+|[():,<>\[\]?|]""")
_RESERVED = set("and break do else elseif end false for function goto if in local nil not or repeat return then true until while".split())


def _parse_sig_for_luals(sig: Optional[str]) -> Tuple[List[Tuple[str, str]], List[str]]:
    """Parse the IDL subset of LuaLS. Only an absent signature uses the generic fallback."""
    if sig is None:
        return [("...", "any")], ["any"]
    if not isinstance(sig, str):
        raise ValueError("expected a signature string")
    tokens = list(_TOKEN.finditer(sig))
    end = 0
    for token in tokens:
        if sig[end:token.start()].strip():
            raise ValueError(f"invalid token at {end}")
        end = token.end()
    if sig[end:].strip():
        raise ValueError(f"invalid trailing text at {end}")
    i = 0

    def peek() -> str:
        return tokens[i].group() if i < len(tokens) else ""

    def accept(expected: str) -> bool:
        nonlocal i
        if peek() != expected:
            return False
        i += 1
        return True

    def expect(expected: str) -> None:
        if not accept(expected):
            raise ValueError(f"expected {expected!r}, got {peek()!r} in {sig!r}")

    def type_expr() -> str:
        nonlocal i
        start = i
        while True:
            if accept("fun"):
                arguments()
                if accept(":"):
                    type_expr()
            elif accept("("):
                type_expr()
                expect(")")
            else:
                if not re.match(r"""[A-Za-z_'"0-9-]""", peek()):
                    raise ValueError(f"expected type in {sig!r}")
                i += 1
                if accept("<"):
                    type_expr()
                    while accept(","):
                        type_expr()
                    expect(">")
            while accept("["):
                expect("]")
            accept("?")
            if not accept("|"):
                break
        return sig[tokens[start].start():tokens[i - 1].end()]

    def arguments() -> List[Tuple[str, str]]:
        nonlocal i
        expect("(")
        result = []
        names = set()
        if accept(")"):
            return result
        while True:
            name = peek()
            if not re.fullmatch(r"[a-zA-Z_]\w*|\.\.\.", name) or name in names or name in _RESERVED:
                raise ValueError(f"invalid or duplicate parameter {name!r} in {sig!r}")
            i += 1
            names.add(name)
            optional = name != "..." and accept("?")
            result.append((name + ("?" if optional else ""), type_expr() if accept(":") else "any"))
            if accept(")"):
                return result
            if name == "...":
                raise ValueError("varargs must be last")
            expect(",")

    if peek().startswith("ark."):  # Legacy extension metadata includes the qualified name.
        i += 1
    params = arguments()
    returns = []
    if accept("->") and not accept("void"):
        returns.append(type_expr())
        while accept(","):
            returns.append(type_expr())
    if peek():
        raise ValueError(f"unexpected {peek()!r} in {sig!r}")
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


def main() -> int:
    ap = argparse.ArgumentParser(description="Generate LuaLS meta stubs & Markdown API docs from SDK IDL / LuaFunctionSpec")
    ap.add_argument("--check", action="store_true", help="Verify generated files match authoritative IDL & bindings without writing")
    args = ap.parse_args()

    import sdk_idl
    return sdk_idl.run_generate_or_check(check_only=args.check)


if __name__ == "__main__":
    raise SystemExit(main())
