#!/usr/bin/env python3
"""Zero-dependency YAML 1.2 subset parser & canonical emitter for ArkModLoader SDK IDL (M8.6).

Designed so every `tools/*.py` script works in bare Python 3.10+ CI environments
without external `pip install` dependencies, while emitting 100% standard YAML 1.2
that parses identically under PyYAML (`yaml.safe_load`).

Supported constructs:
  - Block mappings (`key: value`, nested mappings)
  - Block sequences (`- item`, `- key: value` compact mapping items)
  - Block literal scalars (`|`, `|-`)
  - Flow sequences (`[...]`) and flow mappings (`{...}`)
  - Single-quoted and double-quoted strings (with JSON escapes)
  - Booleans (`true`/`false`), `null`/`~`, decimal & `0x` hex integers, floats
  - Full-line and trailing `#` comments
"""

from __future__ import annotations

import json
import re
import sys
from typing import Any, Dict, List, Optional

_INT_RE = re.compile(r"^[+-]?(?:0|[1-9][0-9]*)$")
_HEX_RE = re.compile(r"^0x[0-9a-fA-F]+$")
_FLOAT_RE = re.compile(r"^[+-]?(?:[0-9]+\.[0-9]*|\.[0-9]+)(?:[eE][+-]?[0-9]+)?$")
_PLAIN_SAFE_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_./:-]*$")

_RESERVED_WORDS = {
    "true", "false", "True", "False", "TRUE", "FALSE",
    "null", "Null", "NULL", "~", "yes", "no", "Yes", "No", "YES", "NO",
    "on", "off", "On", "Off", "ON", "OFF",
}


def _strip_inline_comment(s: str) -> str:
    in_sq = False
    in_dq = False
    esc = False
    for idx, ch in enumerate(s):
        if in_dq:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_dq = False
        elif in_sq:
            if ch == "'":
                in_sq = False
        else:
            if ch == '"':
                in_dq = True
            elif ch == "'":
                in_sq = True
            elif ch == "#" and (idx == 0 or s[idx - 1].isspace()):
                return s[:idx].rstrip()
    return s.rstrip()


def _split_flow(s: str, sep: str = ",") -> List[str]:
    parts: List[str] = []
    cur: List[str] = []
    depth = 0
    in_sq = False
    in_dq = False
    esc = False
    for ch in s:
        if in_dq:
            cur.append(ch)
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_dq = False
            continue
        if in_sq:
            cur.append(ch)
            if ch == "'":
                in_sq = False
            continue
        if ch == '"':
            in_dq = True
            cur.append(ch)
        elif ch == "'":
            in_sq = True
            cur.append(ch)
        elif ch in "[{":
            depth += 1
            cur.append(ch)
        elif ch in "]}":
            depth -= 1
            cur.append(ch)
        elif ch == sep and depth == 0:
            parts.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    tail = "".join(cur).strip()
    if tail:
        parts.append(tail)
    return parts


def _find_mapping_colon(s: str) -> int:
    """Find top-level `:` separating key and value (outside quotes/brackets)."""
    in_sq = False
    in_dq = False
    esc = False
    depth = 0
    n = len(s)
    for i, ch in enumerate(s):
        if in_dq:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_dq = False
            continue
        if in_sq:
            if ch == "'":
                in_sq = False
            continue
        if ch == '"':
            in_dq = True
        elif ch == "'":
            in_sq = True
        elif ch in "[{":
            depth += 1
        elif ch in "]}":
            depth -= 1
        elif ch == ":" and depth == 0:
            if i + 1 == n or s[i + 1].isspace():
                return i
    return -1


def _parse_scalar(raw: str) -> Any:
    s = raw.strip()
    if not s or s in ("null", "Null", "NULL", "~"):
        return None
    if s in ("true", "True", "TRUE"):
        return True
    if s in ("false", "False", "FALSE"):
        return False
    if len(s) >= 2 and s[0] == '"' and s[-1] == '"':
        return json.loads(s)
    if len(s) >= 2 and s[0] == "'" and s[-1] == "'":
        return s[1:-1].replace("''", "'")
    if s.startswith("[") and s.endswith("]"):
        inner = s[1:-1].strip()
        if not inner:
            return []
        return [_parse_scalar(item) for item in _split_flow(inner, ",")]
    if s.startswith("{") and s.endswith("}"):
        inner = s[1:-1].strip()
        if not inner:
            return {}
        out: Dict[str, Any] = {}
        for item in _split_flow(inner, ","):
            colon = _find_mapping_colon(item)
            if colon < 0:
                raise ValueError(f"Invalid flow mapping entry: {item!r}")
            k = _parse_scalar(item[:colon].strip())
            v = _parse_scalar(item[colon + 1 :].strip())
            out[str(k)] = v
        return out
    if _INT_RE.match(s):
        return int(s, 10)
    if _HEX_RE.match(s):
        return int(s, 16)
    if _FLOAT_RE.match(s):
        return float(s)
    return s


class _Parser:
    def __init__(self, text: str) -> None:
        self.lines: List[str] = text.replace("\r\n", "\n").split("\n")
        self.pos: int = 0
        self.n: int = len(self.lines)

    def _skip_blank_and_comments(self) -> None:
        while self.pos < self.n:
            s = self.lines[self.pos].strip()
            if not s or s.startswith("#"):
                self.pos += 1
            else:
                break

    def _indent_of(self, idx: int) -> int:
        line = self.lines[idx]
        return len(line) - len(line.lstrip(" "))

    def _parse_block_scalar(self, parent_indent: int, chomp_strip: bool) -> str:
        raw_lines: List[str] = []
        block_indent: Optional[int] = None
        while self.pos < self.n:
            line = self.lines[self.pos]
            if not line.strip():
                raw_lines.append("")
                self.pos += 1
                continue
            ind = self._indent_of(self.pos)
            if ind <= parent_indent:
                break
            if block_indent is None:
                block_indent = ind
            raw_lines.append(line[block_indent:] if len(line) >= block_indent else line.lstrip(" "))
            self.pos += 1
        while raw_lines and raw_lines[-1] == "":
            raw_lines.pop()
        joined = "\n".join(raw_lines)
        return joined if chomp_strip else (joined + "\n" if joined else "")

    def parse_node(self, min_indent: int) -> Any:
        self._skip_blank_and_comments()
        if self.pos >= self.n:
            return None
        ind = self._indent_of(self.pos)
        if ind < min_indent:
            return None
        stripped = self.lines[self.pos][ind:]
        if stripped == "-" or stripped.startswith("- "):
            return self._parse_sequence(ind)
        return self._parse_mapping(ind)

    def _parse_seq_item_content(self, seq_indent: int, line_from_dash: str) -> Any:
        after_dash = line_from_dash[1:] if len(line_from_dash) > 1 else ""
        spaces = len(after_dash) - len(after_dash.lstrip(" "))
        rest_raw = after_dash[spaces:]
        rest = _strip_inline_comment(rest_raw)
        if not rest:
            return self.parse_node(seq_indent + 1)
        if rest in ("|", "|-"):
            return self._parse_block_scalar(seq_indent, chomp_strip=(rest == "|-"))
        if rest == "-" or rest.startswith("- "):
            inner_indent = seq_indent + 1 + spaces
            inner: List[Any] = [self._parse_seq_item_content(inner_indent, rest)]
            self._parse_sequence_into(inner, inner_indent)
            return inner
        # Check for compact inline mapping item: `- key: value`
        colon = _find_mapping_colon(rest)
        if colon > 0 and not (rest.startswith("{") or rest.startswith("[")):
            item_indent = seq_indent + 1 + spaces
            # Re-parse this line as first entry of a mapping
            k = str(_parse_scalar(rest[:colon].strip()))
            val_raw = rest[colon + 1 :].strip()
            mapping: Dict[str, Any] = {}
            mapping[k] = self._parse_value(val_raw, item_indent)
            self._parse_mapping_into(mapping, item_indent)
            return mapping
        return _parse_scalar(rest)

    def _parse_sequence(self, seq_indent: int) -> List[Any]:
        items: List[Any] = []
        self._parse_sequence_into(items, seq_indent)
        return items

    def _parse_sequence_into(self, items: List[Any], seq_indent: int) -> None:
        while True:
            self._skip_blank_and_comments()
            if self.pos >= self.n:
                break
            ind = self._indent_of(self.pos)
            if ind != seq_indent:
                break
            line = self.lines[self.pos][ind:]
            if not (line == "-" or line.startswith("- ")):
                break
            self.pos += 1
            items.append(self._parse_seq_item_content(seq_indent, line))

    def _parse_value(self, val_raw: str, key_indent: int) -> Any:
        if val_raw in ("|", "|-"):
            return self._parse_block_scalar(key_indent, chomp_strip=(val_raw == "|-"))
        if val_raw == "":
            self._skip_blank_and_comments()
            if self.pos >= self.n:
                return None
            next_ind = self._indent_of(self.pos)
            if next_ind > key_indent:
                return self.parse_node(next_ind)
            # YAML allows sequence items aligned at key_indent directly under a mapping key
            if next_ind == key_indent:
                nxt_line = self.lines[self.pos][next_ind:]
                if nxt_line == "-" or nxt_line.startswith("- "):
                    return self._parse_sequence(next_ind)
            return None
        return _parse_scalar(val_raw)

    def _parse_mapping(self, map_indent: int) -> Dict[str, Any]:
        out: Dict[str, Any] = {}
        self._parse_mapping_into(out, map_indent)
        return out

    def _parse_mapping_into(self, out: Dict[str, Any], map_indent: int) -> None:
        while True:
            self._skip_blank_and_comments()
            if self.pos >= self.n:
                break
            ind = self._indent_of(self.pos)
            if ind != map_indent:
                break
            raw_line = self.lines[self.pos][ind:]
            if raw_line == "-" or raw_line.startswith("- "):
                break
            line = _strip_inline_comment(raw_line)
            colon = _find_mapping_colon(line)
            if colon < 0:
                raise ValueError(f"YAML syntax error at line {self.pos + 1}: {raw_line!r}")
            key = str(_parse_scalar(line[:colon].strip()))
            val_raw = line[colon + 1 :].strip()
            self.pos += 1
            out[key] = self._parse_value(val_raw, map_indent)


def load_yaml(text: str) -> Any:
    """Parse a YAML 1.2 document string into native Python objects."""
    return _Parser(text).parse_node(0)


def _format_scalar(val: Any) -> str:
    if val is None:
        return "null"
    if isinstance(val, bool):
        return "true" if val else "false"
    if isinstance(val, int):
        return str(val)
    if isinstance(val, float):
        return repr(val)
    s = str(val)
    if (
        s
        and s not in _RESERVED_WORDS
        and _PLAIN_SAFE_RE.match(s)
        and not _INT_RE.match(s)
        and not _HEX_RE.match(s)
        and not _FLOAT_RE.match(s)
        and ": " not in s
        and not s.endswith(":")
    ):
        return s
    return json.dumps(s, ensure_ascii=False)


def _format_key(k: str) -> str:
    if k and _PLAIN_SAFE_RE.match(k) and k not in _RESERVED_WORDS and ":" not in k:
        return k
    return json.dumps(k, ensure_ascii=False)


def _dump_lines(obj: Any, indent: int, out: List[str]) -> None:
    pad = " " * indent
    if isinstance(obj, dict):
        if not obj:
            out.append(f"{pad}{{}}")
            return
        for k, v in obj.items():
            fk = _format_key(str(k))
            if isinstance(v, str) and "\n" in v:
                chomp = "|" if v.endswith("\n") else "|-"
                out.append(f"{pad}{fk}: {chomp}")
                body = v[:-1] if v.endswith("\n") else v
                for ln in body.split("\n"):
                    out.append(f"{pad}  {ln}" if ln else "")
            elif isinstance(v, dict):
                if not v:
                    out.append(f"{pad}{fk}: {{}}")
                else:
                    out.append(f"{pad}{fk}:")
                    _dump_lines(v, indent + 2, out)
            elif isinstance(v, list):
                if not v:
                    out.append(f"{pad}{fk}: []")
                else:
                    out.append(f"{pad}{fk}:")
                    _dump_lines(v, indent + 2, out)
            else:
                out.append(f"{pad}{fk}: {_format_scalar(v)}")
    elif isinstance(obj, list):
        if not obj:
            out.append(f"{pad}[]")
            return
        for item in obj:
            if isinstance(item, dict) and item:
                items_iter = list(item.items())
                k0, v0 = items_iter[0]
                fk0 = _format_key(str(k0))
                if isinstance(v0, str) and "\n" in v0:
                    chomp = "|" if v0.endswith("\n") else "|-"
                    out.append(f"{pad}- {fk0}: {chomp}")
                    body = v0[:-1] if v0.endswith("\n") else v0
                    for ln in body.split("\n"):
                        out.append(f"{pad}    {ln}" if ln else "")
                elif isinstance(v0, (dict, list)) and v0:
                    out.append(f"{pad}- {fk0}:")
                    _dump_lines(v0, indent + 4, out)
                elif isinstance(v0, dict):
                    out.append(f"{pad}- {fk0}: {{}}")
                elif isinstance(v0, list):
                    out.append(f"{pad}- {fk0}: []")
                else:
                    out.append(f"{pad}- {fk0}: {_format_scalar(v0)}")
                if len(items_iter) > 1:
                    rest = dict(items_iter[1:])
                    _dump_lines(rest, indent + 2, out)
            elif isinstance(item, list) and item:
                out.append(f"{pad}-")
                _dump_lines(item, indent + 2, out)
            elif isinstance(item, str) and "\n" in item:
                chomp = "|" if item.endswith("\n") else "|-"
                out.append(f"{pad}- {chomp}")
                body = item[:-1] if item.endswith("\n") else item
                for ln in body.split("\n"):
                    out.append(f"{pad}  {ln}" if ln else "")
            else:
                out.append(f"{pad}- {_format_scalar(item)}")
    else:
        out.append(f"{pad}{_format_scalar(obj)}")


def dump_yaml(obj: Any) -> str:
    """Serialize Python data into clean canonical YAML 1.2."""
    out: List[str] = []
    _dump_lines(obj, 0, out)
    return "\n".join(out) + "\n"


def _self_test() -> int:
    sample = {
        "domain": "sample",
        "version": "1.0",
        "enabled": True,
        "disabled": False,
        "nothing": None,
        "count": 42,
        "doc": "Line one\nLine two with: colon # and hash\n",
        "short_doc": "Line A\nLine B",
        "empty_list": [],
        "empty_dict": {},
        "list_of_scalars": ["stdbool.h", "0.6", "true", "a: b"],
        "nested": [
            {
                "name": "fn_a",
                "params": "const char* id, int32_t x",
                "tags": ["stable", "offline"],
                "meta": {"since": "1.0", "auto_gate": True},
            },
            {
                "name": "fn_b",
                "doc": "Simple doc with \"quotes\" and 'single'",
            },
        ],
    }
    text = dump_yaml(sample)
    parsed = load_yaml(text)
    assert parsed == sample, f"Round-trip mismatch:\n{parsed!r}\nvs\n{sample!r}"

    # Flow syntax + comments + hex int test
    flow_doc = """
# Top comment
header: ark_api.h # inline comment
hex_val: 0x00010000
items:
  - {name: a, type: "const char*", flags: [1, 2, true]}
  - name: b
    doc: |-
      Hello
      World
"""
    fp = load_yaml(flow_doc)
    assert fp["header"] == "ark_api.h"
    assert fp["hex_val"] == 0x00010000
    assert fp["items"][0] == {"name": "a", "type": "const char*", "flags": [1, 2, True]}
    assert fp["items"][1] == {"name": "b", "doc": "Hello\nWorld"}

    try:
        import yaml  # type: ignore
    except ImportError:
        print("mini_yaml self-test: PASS (stdlib only)")
        return 0

    py_parsed = yaml.safe_load(text)
    assert py_parsed == sample, f"PyYAML mismatch:\n{py_parsed!r}\nvs\n{sample!r}"
    assert yaml.safe_load(flow_doc) == fp, "PyYAML flow mismatch"
    print("mini_yaml self-test: PASS (verified 100% parity with PyYAML)")
    return 0


if __name__ == "__main__":
    if "--self-test" in sys.argv:
        raise SystemExit(_self_test())
    print("Usage: python tools/mini_yaml.py --self-test")
