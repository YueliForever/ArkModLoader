"""Derive LuaLS, reference records and reviewable type coverage from the SDK IDL."""

from __future__ import annotations

from collections import Counter, defaultdict
import json
from pathlib import Path
import re

from gen_lua_api_docs import _parse_sig_for_luals as parse

ROOT = Path(__file__).resolve().parents[1]
FLOOR = ROOT / "sdk/lua_meta/type_floor.json"
NAME = re.compile(r"[A-Za-z_]\w*")
BROAD = re.compile(r"\b(?:any|function|table)\b(?!\s*<)")


def functions(modules):
    for mod in modules:
        for ns in mod.get("lua", {}).get("namespaces", []):
            for fn in ns["functions"]:
                name = ".".join(filter(None, ("ark", ns["path"], fn["name"])))
                yield name, mod, ns, fn


def provider(ns, fn):
    source = fn.get("source_file") or ns["source_files"][0]
    return "extension/" + source.split("/")[1] if source.startswith("extensions/") else "host"


def _fields(spec, codecs, bindings, names):
    """Reuse wire keys, optionality and scalar types. Handwritten projections supply extra fields."""
    fields = {}
    if "encoder" in spec:
        recipe = codecs[spec["encoder"]]
    elif "element" in spec:
        enc, member = spec["element"].split(".")
        recipe, = [row[3] for row in codecs[enc] if row[:2] == ["inline_array", member]]
    elif "result" in spec:
        recipe = bindings[spec["result"]]["fields"]
    else:
        recipe = []
    if recipe and recipe[0][0] == "extend_encoder":
        parent = spec.get("base_encoder", recipe[0][1])
        recipe = codecs.get(parent, []) + recipe[1:]
        if parent not in codecs and not spec.get("fields"):
            raise ValueError(f"{parent} requires handwritten fields")
    overrides = spec.get("types", {})
    notes = spec.get("notes", {})
    for item in recipe:
        kind, key = item[:2]
        optional = kind in ("cond_field", "nonempty_string", "string_or_nil", "opt_encoder")
        if kind == "cond_field":
            kind = item[3]
        if kind == "convert":
            kind = item[4]
        typ = {"integer": "integer", "bool": "boolean", "number": "number",
               "c_string": "string", "cstr": "string", "nonempty_string": "string",
               "string": "string", "string_or_nil": "string", "enum_str": "string",
               "string_map": "table<string, string>", "service_string_array": "string[]", "string_array": "string[]"}.get(kind)
        if kind in ("encoder", "opt_encoder"):
            typ = names.get(item[2])
        typ = overrides.get(key, typ)
        if not typ:
            raise ValueError(f"no public type for {key} ({kind})")
        fields[key] = (typ, optional or spec.get("partial", False))
    if overrides.keys() - fields.keys():
        raise ValueError(f"unbound fields {overrides.keys() - fields.keys()}")
    for key, typ in spec.get("fields", []):
        if key.rstrip("?") in fields:
            raise ValueError(f"duplicate field {key}")
        fields[key.rstrip("?")] = (typ, key.endswith("?"))
    if not fields or notes.keys() - fields.keys():
        raise ValueError("empty record or unknown field in notes")
    return [(key + ("?" if opt else ""), typ, notes.get(key, "")) for key, (typ, opt) in fields.items()]


def type_definitions(modules):
    specs = [t for m in modules for t in m.get("lua", {}).get("types", [])]
    codecs = {c["name"]: c["fields"] for m in modules
              for c in m.get("lua", {}).get("codecs", {}).get("encoders", [])}
    bindings = {key: f.get("bind", {}) for key, _, _, f in functions(modules)}
    names = {t["encoder"]: t["name"] for t in specs if "encoder" in t}
    result = {}
    for spec in specs:
        name = spec["name"]
        if not NAME.fullmatch(name) or name in result:
            raise ValueError(f"bad or repeated Lua type {name}")
        alias = spec.get("alias")
        if alias:
            parse("() -> " + alias)
        try:
            if "partial_of" in spec:
                base = result[spec["partial_of"]][1]
                required = set(spec.get("required", []))
                if not base or required - {key for key, _, _ in base}:
                    raise ValueError("partial record requires a base and valid required fields")
                fields = [(key if key in required else key.rstrip("?") + "?", typ, note)
                          for key, typ, note in base]
            else:
                fields = [] if alias else _fields(spec, codecs, bindings, names)
        except (KeyError, ValueError) as exc:
            raise ValueError(f"{name}: {exc}") from exc
        for key, typ, _ in fields:
            if not NAME.fullmatch(key.rstrip("?")) or len(parse("() -> " + typ)[1]) != 1:
                raise ValueError(f"{name}: invalid field {key}")
        result[name] = (alias, fields, spec.get("doc", ""))
    for key, _, _, fn in functions(modules):
        sig = fn.get("signature", "")
        if "dynamic" in fn and not str(fn["dynamic"]).strip():
            raise ValueError(f"{key}: empty dynamic exception")
        if fn.get("overload"):
            parse("() -> " + fn["overload"])
        # A binding opting into signature verification must not expose injected arguments.
        if fn.get("verify_bind"):
            verify_bind(key, fn)
        for ref in re.findall(r"\bArk[A-Za-z0-9_]+\b", sig + " " + fn.get("overload", "")):
            if ref not in result:
                raise ValueError(f"{key}: unknown type {ref}")
    for name, (alias, fields, _) in result.items():
        for ref in re.findall(r"\bArk[A-Za-z0-9_]+\b", alias or " ".join(f[1] for f in fields)):
            if ref not in result:
                raise ValueError(f"{name}: unknown type {ref}")
    return result


def verify_bind(key, fn):
    """Check public stack slots independently of native parameter order and injection."""
    params, returns = parse(fn.get("signature"))
    bind = fn["bind"]
    visible = {}
    for arg in bind.get("args", []):
        kind, *args = arg
        if kind in ("mod_id", "owner", "host", "member", "constant"):
            continue
        slot = args[0]
        if slot in visible or not isinstance(slot, int):
            raise ValueError(f"{key}: invalid slot {slot}")
        expected = {"float": "number", "double": "number", "int": "integer", "checked_i32": "integer",
                    "i32": "integer", "bool": "boolean", "cstr": "string", "string_view": "string"}[kind]
        visible[slot] = (expected, len(args) > 1)
    actual = {i: (t, p.endswith("?")) for i, (p, t) in enumerate(params, 1)}
    scalar = {"bool": "boolean", "number": "number", "integer": "integer", "string": "string",
              "optional_string": "string?", "optional_number": "number?", "optional_bool": "boolean?",
              "success": "boolean"}.get(bind["result"])
    if visible != actual or (scalar and returns != [scalar]):
        raise ValueError(f"{key}: signature disagrees with bind ({visible}, {scalar})")


def defaults(fn):
    """Only project defaults whose stack slots were checked against the public signature."""
    if not fn.get("verify_bind"):
        return {}
    params, _ = parse(fn["signature"])
    return {params[a[1] - 1][0].rstrip("?"): a[2] for a in fn["bind"].get("args", [])
            if len(a) == 3 and isinstance(a[1], int)}


def default_note(fn):
    def literal(value):
        if isinstance(value, str) and value.startswith("cpp:"):
            return value[4:]
        return json.dumps(value)
    values = defaults(fn)
    return "Defaults " + ", ".join(f"{k}={literal(v)}" for k, v in values.items()) + "." if values else ""


def render_types(modules, markdown=False):
    lines = ["## Lua value types", ""] if markdown else []
    for name, (alias, fields, doc) in type_definitions(modules).items():
        if markdown:
            lines.extend([f"### `{name}`", "", doc, ""])
            if alias:
                lines.extend([f"`{alias}`", ""])
            else:
                for key, typ, note in fields:
                    lines.append(f"- `{key}` (`{typ}`) {note}".rstrip())
                lines.append("")
        else:
            if doc:
                lines.append(f"---{doc}")
            if alias:
                lines.append(f"---@alias {name} {alias}")
            else:
                lines.append(f"---@class {name}")
                for key, typ, note in fields:
                    lines.append(f"---@field {key} {typ} {note}".rstrip())
            lines.append("")
    return lines


def consumers(keys):
    """Static references including tuple aliases, guarded use, pcall and callback arguments."""
    hits = defaultdict(list)
    for mod in ("ark.practice", "judgement_bar_mod", "ark.custom_importer"):
        path = f"examples/{mod}/main.lua"
        aliases = {"ark": "ark"}
        for line_no, line in enumerate((ROOT / path).read_text(encoding="utf-8").splitlines(), 1):
            code = line.partition("--")[0]
            assign = re.search(r"\blocal\s+([\w, ]+)\s*=\s*(.*)", code)
            if assign:
                for var, rhs in zip(assign[1].split(","), assign[2].split(",")):
                    if re.fullmatch(r"ark(?:\.\w+)*", rhs.strip()):
                        aliases[var.strip()] = rhs.strip()
                    else:
                        aliases.pop(var.strip(), None)
            for word in re.findall(r"(?<![\w.])\w+(?:\.\w+)+", code):
                base, _, attr = word.partition(".")
                key = aliases.get(base, "") + "." + attr
                if key in keys:
                    hit = f"{path}#{line_no}"
                    if not hits[key] or hits[key][-1] != hit:
                        hits[key].append(hit)
    return hits


def quality(fn):
    if not fn.get("signature"):
        return "missing", "-"
    params, returns = parse(fn["signature"])

    def grade(t):
        return "0" if re.search(r"\bany\b", t) else "1" if BROAD.search(t) else "2"

    shape = "".join(grade(t) for _, t in params) + ">" + "".join(map(grade, returns))
    if fn.get("dynamic"):
        return "dynamic", shape
    if any(c in shape for c in "01"):
        return "broad", shape
    return "typed", shape


def floor(modules):
    return {k: quality(f)[1] for k, _, _, f in functions(modules)}


def minimum_grades(modules):
    shapes = floor(modules)
    # Include named records separately so that replacing a field with any cannot hide
    # behind the same type name. No field values, permissions or defaults live here.
    for name, (alias, fields, _) in type_definitions(modules).items():
        for key, typ, _ in fields or [("", alias, "")]:
            label = name + ("." + key if key else "")
            shapes[label] = quality({"signature": "() -> " + typ})[1]
    for key, _, _, fn in functions(modules):
        if fn.get("dynamic"):
            shapes[key] += "*"
    return shapes


def compare(previous, current):
    changes = defaultdict(list)
    for name in sorted(previous.keys() | current.keys()):
        if name not in current:
            changes["removed"].append(name)
        elif name not in previous:
            changes["added"].append(name)
        elif previous[name] != current[name]:
            old, new = previous[name], current[name]
            if new == "-":
                kind = "regressed"
            elif old == "-":
                kind = "improved"
            else:
                pairs = zip(old.split(">"), new.split(">"))
                loss = any(len(a) > len(b) or any(x > y for x, y in zip(a, b)) for a, b in pairs)
                kind = "regressed" if loss else "improved"
            changes[kind].append(name)
    return dict(changes)


def check_floor(modules):
    previous = json.loads(FLOOR.read_bytes())
    current = minimum_grades(modules)
    delta = compare(previous, current)
    dynamic = {k for k, _, _, f in functions(modules) if f.get("dynamic")}
    errors = [f"{k}: Lua type {kind}" for kind in ("regressed", "removed") for k in delta.get(kind, [])]
    for k in delta.get("added", []):
        if k.startswith("ark.") and (current[k] == "-" or (k not in dynamic and any(c in current[k] for c in "01"))):
            errors.append(f"{k}: new API requires types or a documented dynamic contract")
    if not errors and previous != current:
        errors.append("Review Lua grade changes and update the floor with --print-lua-floor")
    return errors


def report(modules, previous=None):
    keys = floor(modules)
    examples = consumers(keys)
    locations = defaultdict(list)
    for mod in modules:
        path = "sdk/idl/" + mod["_file"]
        for n, line in enumerate((ROOT / path).read_text(encoding="utf8").splitlines(), 1):
            if match := re.match(r"""\s*c_fn:\s*["']?(\w+)""", line):
                locations[mod["domain"], match[1]].append(f"{path}#L{n}")
    rows = {}
    for key, mod, ns, fn in functions(modules):
        bind = fn.get("bind", {})
        status, shape = quality(fn)
        ns_name = ns["path"]
        followup = {"audio": "A11", "game": "A11", "catalog": "A12", "play": "A13",
                    "song_select": "A13", "results": "A13", "scenes": "A13"}.get(ns_name)
        if ns_name.split(".")[0] in ("ui", "events", "settings", "storage", "fx", "gfx", "input_pipeline"):
            followup = "A14"
        rows[key] = dict(domain=mod["domain"], definition=locations[mod["domain"], fn["c_fn"]].pop(0),
                         provider=provider(ns, fn), source=fn.get("source_file", ns["source_files"][0]),
                         binding=fn["c_fn"], generated=bool(ns.get("registrations") and "bind" in fn),
                         service=bind.get("service"), target=bind.get("method") or bind.get("function"),
                         signature=fn.get("signature"), defaults=defaults(fn), status=status, shape=shape,
                         tier=fn["tier"], doc=fn.get("doc"), overload=fn.get("overload"),
                         reason=fn.get("dynamic") or {"missing": "no signature", "broad": "open table, function or any",
                                                     "typed": "parsed, runtime constraints still apply"}[status],
                         examples=examples[key], stability=fn.get("stability", "stable"), since=str(fn["since"]),
                         thread=fn["thread"], capability=fn["capability"], auto_gate=fn.get("auto_gate", False),
                         review=(followup or "domain owner") if status in ("missing", "broad") else None)
    return {"counts": dict(Counter(r["status"] for r in rows.values())), "functions": rows,
            "changes": compare(previous, keys) if previous is not None else {},
            "dynamic": sorted(k for k, r in rows.items() if r["status"] == "dynamic")}

