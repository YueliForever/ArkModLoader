"""Set Android launcher labels and replace the icon resource across configurations."""

from __future__ import annotations

import re
import struct
from collections.abc import Callable
from pathlib import Path

from patcher.android_manifest import (
    ANDROID_NS,
    NO_INDEX,
    RES_XML_END_ELEMENT_TYPE,
    RES_XML_START_ELEMENT_TYPE,
    SORTED_FLAG,
    TYPE_STRING,
    AxmlDocument,
    StringPool,
)

ICON_PATH = "res/ark_patcher_launcher.png"
ATTR_LABEL = 0x01010001
ICON_FIELDS = {"icon", "roundIcon"}


def launcher_elements(doc: AxmlDocument) -> list[bytearray]:
    stack: list[tuple[str, int]] = []
    elements = set()
    filters: dict[int, set[str]] = {}
    for index, (kind, chunk) in enumerate(doc.chunks):
        if kind == RES_XML_END_ELEMENT_TYPE:
            if stack:
                stack.pop()
            continue
        if kind != RES_XML_START_ELEMENT_TYPE:
            continue
        header, = struct.unpack_from("<H", chunk, 2)
        tag = doc._str(struct.unpack_from("<I", chunk, header + 4)[0]) or ""
        if tag == "application":
            elements.add(index)
        if tag in {"action", "category"} and len(stack) >= 2:
            (component, component_idx), (parent, parent_idx) = stack[-2:]
            if component in {"activity", "activity-alias"} and parent == "intent-filter":
                for _, _, ns, name, raw, dtype, value, *_ in doc._iter_start_element_attrs(chunk):
                    if doc._str(ns) == ANDROID_NS and doc._str(name) == "name":
                        literal = doc._str(raw if raw != NO_INDEX else value if dtype == TYPE_STRING else NO_INDEX)
                        if literal in {"android.intent.action.MAIN", "android.intent.category.LAUNCHER",
                                       "android.intent.category.LEANBACK_LAUNCHER"}:
                            seen = filters.setdefault(parent_idx, set())
                            seen.add(literal)
                            if "android.intent.action.MAIN" in seen and len(seen) >= 2:
                                elements.add(component_idx)
        stack.append((tag, index))
    return [doc.chunks[index][1] for index in sorted(elements)]


def set_label(manifest: bytes, label: str) -> bytes:
    if not label.strip() or len(label) > 100 or any(ord(char) < 32 for char in label):
        raise ValueError("应用名须为 1 到 100 个字符。")
    doc = AxmlDocument.parse(manifest)
    elements = launcher_elements(doc)
    if not elements:
        raise ValueError("APK 未声明应用节点。")
    android = doc._ensure_string_outside_resmap(ANDROID_NS)
    name = doc._ensure_resmap_attr("label", ATTR_LABEL)
    value = doc._ensure_string_outside_resmap(label)
    for chunk in elements:
        attrs = list(doc._iter_start_element_attrs(chunk))
        existing = next((attr for attr in attrs if doc._str(attr[2]) == ANDROID_NS and doc._str(attr[3]) == "label"), None)
        if existing is not None:
            doc._set_attr_string(chunk, existing[1], label)
            continue

        header, = struct.unpack_from("<H", chunk, 2)
        attr_start, attr_size, count = struct.unpack_from("<HHH", chunk, header + 8)
        if attr_size != 20:
            raise ValueError("应用清单的属性结构不受支持。")
        insert_at = next((attr[0] for attr in attrs if doc._res_id(attr[3]) > ATTR_LABEL), count)
        offset = header + attr_start + attr_size * insert_at
        chunk[offset:offset] = struct.pack("<IIIHBBI", android, name, value, 8, 0, TYPE_STRING, value)
        struct.pack_into("<I", chunk, 4, len(chunk))
        struct.pack_into("<H", chunk, header + 12, count + 1)
        for special in (14, 16, 18):
            attr_index, = struct.unpack_from("<H", chunk, header + special)
            if attr_index > insert_at:
                struct.pack_into("<H", chunk, header + special, attr_index + 1)
    return doc.serialize()


def adaptive_foreground_reference(xml: bytes) -> int | None:
    doc = AxmlDocument.parse(xml)
    for kind, chunk in doc.chunks:
        if kind != RES_XML_START_ELEMENT_TYPE:
            continue
        header, = struct.unpack_from("<H", chunk, 2)
        tag = doc._str(struct.unpack_from("<I", chunk, header + 4)[0])
        if tag not in {"adaptive-icon", "background", "foreground", "monochrome"}:
            return None
        if tag == "foreground":
            return next((value for _, _, ns, name, _, dtype, value, *_ in doc._iter_start_element_attrs(chunk)
                         if doc._str(ns) == ANDROID_NS and doc._str(name) == "drawable" and dtype == 1), None)
    return None


def icon_resource_paths(manifest: bytes, resource_dump: str, read_resource: Callable[[str], bytes]) -> set[str]:
    doc = AxmlDocument.parse(manifest)
    targets = {value for chunk in launcher_elements(doc)
               for _, _, ns, name, _, dtype, value, *_ in doc._iter_start_element_attrs(chunk)
               if doc._str(ns) == ANDROID_NS and doc._str(name) in ICON_FIELDS and dtype == 1}
    paths: dict[int, set[str]] = {}
    aliases: dict[int, set[int]] = {}
    current = None
    for line in resource_dump.splitlines():
        heading = re.match(r"\s*resource (0x[0-9a-fA-F]+)\s", line)
        if heading:
            current = int(heading[1], 16)
            continue
        if current is None:
            continue
        file = re.search(r"\(file\) (res/\S+)", line)
        reference = re.search(r"\(reference\) @(0x[0-9a-fA-F]+)", line)
        if file:
            paths.setdefault(current, set()).add(file[1])
        if reference:
            aliases.setdefault(current, set()).add(int(reference[1], 16))
    result = set()
    visited = set()
    while targets:
        resource = targets.pop()
        if resource not in visited:
            visited.add(resource)
            for file in paths.get(resource, ()):
                foreground = adaptive_foreground_reference(read_resource(file)) if file.endswith(".xml") else None
                if foreground is None:
                    result.add(file)
                else:
                    # Keep the adaptive XML so Android draws the replacement as a density-qualified layer.
                    targets.add(foreground)
            targets.update(aliases.get(resource, ()))
    if not result:
        raise ValueError("未找到可替换的 APK 启动图标资源。")
    return result


def replace_icon_paths(table: bytes, paths: set[str]) -> bytes:
    # Keep all resource IDs and configurations. Point their global file strings to the new PNG.
    kind, header, size = struct.unpack_from("<HHI", table)
    if kind != 2 or header < 12 or size != len(table):
        raise ValueError("APK 资源表格式无效。")
    _, _, pool_size = struct.unpack_from("<HHI", table, header)
    end = header + pool_size
    pool = StringPool.parse(table[header:end])
    if not paths.issubset(pool.strings):
        raise ValueError("APK 资源表不含预期的启动图标文件。")
    pool.strings = [ICON_PATH if value in paths else value for value in pool.strings]
    pool.flags &= ~SORTED_FLAG
    output = bytearray(table[:header] + pool.serialize() + table[end:])
    struct.pack_into("<I", output, 4, len(output))
    return bytes(output)


def read_icon(path: Path) -> bytes:
    with path.open("rb") as source:
        raw = source.read(4 * 1024 * 1024 + 1)
    if len(raw) > 4 * 1024 * 1024 or raw[:16] != b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR" or len(raw) < 33:
        raise ValueError("请选择 4 MiB 以内的 PNG 图标。")
    width, height = struct.unpack_from(">II", raw, 16)
    if not (1 <= width <= 2048 and 1 <= height <= 2048):
        raise ValueError("图标宽高须在 1 到 2048 像素之间。")
    return raw
