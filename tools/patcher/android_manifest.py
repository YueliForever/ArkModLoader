#!/usr/bin/env python3
"""Pure-Python Android Binary XML (AXML) & resources.arsc Package Renamer / Permission Injector.

Zero third-party dependencies. Supports:
  - Reading `<manifest package="...">`, permissions, and provider authorities from binary AXML
  - Deriving a non-official AML package name (removes `low` / `lowiro` segments, adds `aml`)
  - Renaming package ID in `AndroidManifest.xml`, `resources.arsc`, and `res/xml/*.xml`
    while expanding relative component class names (`.Foo` -> `<old_pkg>.Foo`) so DEX/JNI
    classes (`low.moe.AppActivity`, etc.) keep resolving intact
  - Injecting `<uses-permission android:name="android.permission.REQUEST_INSTALL_PACKAGES"/>`
    for on-device self-updates
"""

from __future__ import annotations

import re
import struct
from dataclasses import dataclass
from typing import Dict, List, Optional, Tuple

RES_STRING_POOL_TYPE = 0x0001
RES_TABLE_TYPE = 0x0002
RES_XML_TYPE = 0x0003
RES_XML_START_NAMESPACE_TYPE = 0x0100
RES_XML_END_NAMESPACE_TYPE = 0x0101
RES_XML_START_ELEMENT_TYPE = 0x0102
RES_XML_END_ELEMENT_TYPE = 0x0103
RES_XML_CDATA_TYPE = 0x0104
RES_XML_RESOURCE_MAP_TYPE = 0x0180
RES_TABLE_PACKAGE_TYPE = 0x0200

UTF8_FLAG = 1 << 8
SORTED_FLAG = 1 << 0
NO_INDEX = 0xFFFFFFFF
TYPE_STRING = 0x03
TYPE_INT_DEC = 0x10
TYPE_INT_BOOLEAN = 0x12

ANDROID_NS = "http://schemas.android.com/apk/res/android"
ATTR_RES_NAME = 0x01010003
ATTR_RES_PROTECTION_LEVEL = 0x01010009
ATTR_RES_EXPORTED = 0x01010010
ATTR_RES_INIT_ORDER = 0x0101001A
BOOTSTRAP_PROVIDER = "moe.arkmodloader.bootstrap.ArkLoaderInitProvider"
ATTR_RES_AUTHORITIES = 0x01010018
ATTR_RES_TASK_AFFINITY = 0x01010012
ATTR_RES_TARGET_PACKAGE = 0x01010021
ATTR_RES_MIME_TYPE = 0x01010026
ATTR_RES_HOST = 0x01010028
ATTR_RES_REQUEST_LEGACY_EXTERNAL_STORAGE = 0x01010603

REQUEST_INSTALL_PACKAGES = "android.permission.REQUEST_INSTALL_PACKAGES"
INSTALL_CALLBACK_PERMISSION_SUFFIX = ".permission.ARK_INSTALL_CALLBACK"
MANAGE_EXTERNAL_STORAGE = "android.permission.MANAGE_EXTERNAL_STORAGE"
READ_EXTERNAL_STORAGE = "android.permission.READ_EXTERNAL_STORAGE"
WRITE_EXTERNAL_STORAGE = "android.permission.WRITE_EXTERNAL_STORAGE"
EXTERNAL_RESOURCE_PERMISSIONS = (
    MANAGE_EXTERNAL_STORAGE,
    READ_EXTERNAL_STORAGE,
    WRITE_EXTERNAL_STORAGE,
)
DEFAULT_AML_PACKAGE = "gem.arc.aml"

_PKG_RE = re.compile(r"^[A-Za-z][A-Za-z0-9_]*(?:\.[A-Za-z][A-Za-z0-9_]*)+$")
_COMPONENT_TAGS = frozenset({"application", "activity", "activity-alias", "service", "receiver", "provider"})


def is_valid_android_package(pkg: str) -> bool:
    return bool(pkg and len(pkg) <= 120 and _PKG_RE.fullmatch(pkg))


def has_low_segment(pkg: str) -> bool:
    return any("low" in seg.lower() for seg in pkg.split("."))


def has_aml_segment(pkg: str) -> bool:
    return any(seg.lower() in ("aml", "arkmodloader") or "aml" in seg.lower() for seg in pkg.split("."))


def derive_aml_package_name(orig_pkg: str) -> str:
    """Derive the default non-official AML Android package name (`gem.arc.aml` / `gem.arc.aml.cn`)."""
    raw = (orig_pkg or "").strip()
    if not is_valid_android_package(raw):
        return DEFAULT_AML_PACKAGE

    # Already non-low and carries aml/arkmodloader -> keep idempotent
    if not has_low_segment(raw) and has_aml_segment(raw):
        return raw

    segs = raw.split(".")
    if segs[-1].lower() == "cn":
        return f"{DEFAULT_AML_PACKAGE}.cn"
    return DEFAULT_AML_PACKAGE


def validate_target_package(pkg: str, *, allow_official: bool = False) -> None:
    if not is_valid_android_package(pkg):
        raise ValueError(f"Invalid Android package name: {pkg!r}")
    if not allow_official and has_low_segment(pkg):
        raise ValueError(
            f"Refusing package name {pkg!r} containing 'low' segment (use --keep-package-name to opt out)"
        )


def _decode_utf8_len(data: bytes, pos: int) -> Tuple[int, int]:
    first = data[pos]
    if first & 0x80:
        return ((first & 0x7F) << 8) | data[pos + 1], pos + 2
    return first, pos + 1


def _encode_utf8_len(n: int) -> bytes:
    if n >= 0x80:
        return bytes([0x80 | ((n >> 8) & 0x7F), n & 0xFF])
    return bytes([n])


def _decode_utf16_len(data: bytes, pos: int) -> Tuple[int, int]:
    first = struct.unpack_from("<H", data, pos)[0]
    if first & 0x8000:
        low = struct.unpack_from("<H", data, pos + 2)[0]
        return ((first & 0x7FFF) << 16) | low, pos + 4
    return first, pos + 2


def _encode_utf16_len(n: int) -> bytes:
    if n >= 0x8000:
        return struct.pack("<HH", 0x8000 | ((n >> 16) & 0x7FFF), n & 0xFFFF)
    return struct.pack("<H", n)


@dataclass
class StringPool:
    strings: List[str]
    flags: int
    style_count: int
    style_offsets: List[int]
    styles_blob: bytes

    @property
    def is_utf8(self) -> bool:
        return bool(self.flags & UTF8_FLAG)

    def ensure_string(self, text: str) -> int:
        for idx, existing in enumerate(self.strings):
            if existing == text:
                return idx
        return self.append_string(text)

    def append_string(self, text: str) -> int:
        idx = len(self.strings)
        self.strings.append(text)
        self.flags &= ~SORTED_FLAG
        return idx

    @classmethod
    def parse(cls, chunk: bytes) -> "StringPool":
        ctype, hdr_size, total_size = struct.unpack_from("<HHI", chunk, 0)
        if ctype != RES_STRING_POOL_TYPE or hdr_size < 28 or total_size != len(chunk):
            raise ValueError("Malformed RES_STRING_POOL_TYPE chunk")
        str_count, style_count, flags, strings_start, styles_start = struct.unpack_from("<5I", chunk, 8)
        off_pos = hdr_size
        str_offsets = list(struct.unpack_from(f"<{str_count}I", chunk, off_pos)) if str_count else []
        off_pos += str_count * 4
        style_offsets = list(struct.unpack_from(f"<{style_count}I", chunk, off_pos)) if style_count else []

        is_utf8 = bool(flags & UTF8_FLAG)
        strings: List[str] = []
        for rel in str_offsets:
            p = strings_start + rel
            if is_utf8:
                _u16len, p = _decode_utf8_len(chunk, p)
                u8len, p = _decode_utf8_len(chunk, p)
                strings.append(chunk[p : p + u8len].decode("utf-8", errors="surrogatepass"))
            else:
                u16len, p = _decode_utf16_len(chunk, p)
                strings.append(chunk[p : p + u16len * 2].decode("utf-16-le", errors="surrogatepass"))

        styles_blob = chunk[styles_start:] if (style_count > 0 and styles_start > 0) else b""
        return cls(
            strings=strings,
            flags=flags,
            style_count=style_count,
            style_offsets=style_offsets,
            styles_blob=styles_blob,
        )

    def serialize(self) -> bytes:
        hdr_size = 28
        str_count = len(self.strings)
        str_offsets: List[int] = []
        str_buf = bytearray()
        is_utf8 = self.is_utf8

        for s in self.strings:
            str_offsets.append(len(str_buf))
            if is_utf8:
                u8 = s.encode("utf-8", errors="surrogatepass")
                u16_units = len(s.encode("utf-16-le", errors="surrogatepass")) // 2
                str_buf.extend(_encode_utf8_len(u16_units))
                str_buf.extend(_encode_utf8_len(len(u8)))
                str_buf.extend(u8)
                str_buf.append(0)
            else:
                u16 = s.encode("utf-16-le", errors="surrogatepass")
                str_buf.extend(_encode_utf16_len(len(u16) // 2))
                str_buf.extend(u16)
                str_buf.extend(b"\x00\x00")

        while len(str_buf) % 4 != 0:
            str_buf.append(0)

        strings_start = hdr_size + (str_count + self.style_count) * 4
        if self.style_count > 0:
            styles_start = strings_start + len(str_buf)
            styles_data = bytearray(self.styles_blob)
            while len(styles_data) % 4 != 0:
                styles_data.append(0)
        else:
            styles_start = 0
            styles_data = bytearray()

        total_size = strings_start + len(str_buf) + len(styles_data)
        out = bytearray()
        out.extend(
            struct.pack(
                "<HHIIIIII",
                RES_STRING_POOL_TYPE,
                hdr_size,
                total_size,
                str_count,
                self.style_count,
                self.flags,
                strings_start,
                styles_start,
            )
        )
        if str_offsets:
            out.extend(struct.pack(f"<{str_count}I", *str_offsets))
        if self.style_offsets:
            out.extend(struct.pack(f"<{self.style_count}I", *self.style_offsets))
        out.extend(str_buf)
        out.extend(styles_data)
        return bytes(out)


@dataclass
class AxmlDocument:
    pool: StringPool
    resource_ids: List[int]
    has_resource_map: bool
    chunks: List[Tuple[int, bytearray]]  # (chunk_type, raw_chunk_bytes)

    @classmethod
    def parse(cls, data: bytes) -> "AxmlDocument":
        if len(data) < 8:
            raise ValueError("AXML buffer too short")
        ftype, fhdr, fsize = struct.unpack_from("<HHI", data, 0)
        if ftype != RES_XML_TYPE or fhdr < 8 or fsize != len(data):
            raise ValueError(f"Not a valid binary Android XML document (type=0x{ftype:x}, size={fsize}/{len(data)})")

        pos = fhdr
        pool: Optional[StringPool] = None
        resource_ids: List[int] = []
        has_res_map = False
        chunks: List[Tuple[int, bytearray]] = []

        while pos < fsize:
            if pos + 8 > fsize:
                raise ValueError("Truncated AXML chunk header")
            ctype, chdr, csize = struct.unpack_from("<HHI", data, pos)
            if csize < chdr or chdr < 8 or pos + csize > fsize:
                raise ValueError(f"Malformed AXML chunk type=0x{ctype:x} size={csize} at 0x{pos:x}")
            raw = data[pos : pos + csize]
            if ctype == RES_STRING_POOL_TYPE and pool is None:
                pool = StringPool.parse(raw)
            elif ctype == RES_XML_RESOURCE_MAP_TYPE and not has_res_map:
                has_res_map = True
                count = (csize - chdr) // 4
                resource_ids = list(struct.unpack_from(f"<{count}I", raw, chdr)) if count else []
            else:
                chunks.append((ctype, bytearray(raw)))
            pos += csize

        if pool is None:
            raise ValueError("AXML missing RES_STRING_POOL_TYPE")
        return cls(pool=pool, resource_ids=resource_ids, has_resource_map=has_res_map, chunks=chunks)

    def serialize(self) -> bytes:
        body = bytearray()
        body.extend(self.pool.serialize())
        if self.has_resource_map:
            rm_size = 8 + len(self.resource_ids) * 4
            body.extend(struct.pack("<HHI", RES_XML_RESOURCE_MAP_TYPE, 8, rm_size))
            if self.resource_ids:
                body.extend(struct.pack(f"<{len(self.resource_ids)}I", *self.resource_ids))
        for _ctype, raw in self.chunks:
            body.extend(raw)
        total_size = 8 + len(body)
        return struct.pack("<HHI", RES_XML_TYPE, 8, total_size) + bytes(body)

    def _str(self, idx: int) -> Optional[str]:
        if idx == NO_INDEX or idx >= len(self.pool.strings):
            return None
        return self.pool.strings[idx]

    def _res_id(self, name_idx: int) -> int:
        if 0 <= name_idx < len(self.resource_ids):
            return self.resource_ids[name_idx]
        return 0

    def _iter_start_element_attrs(self, chunk: bytearray):
        hdr_size = struct.unpack_from("<H", chunk, 2)[0]
        ns_idx, name_idx, attr_start, attr_size, attr_count = struct.unpack_from("<IIHHH", chunk, hdr_size)
        base = hdr_size + attr_start
        for i in range(attr_count):
            off = base + i * attr_size
            ans, aname, araw, vsize, res0, dtype, dval = struct.unpack_from("<IIIHBBI", chunk, off)
            yield i, off, ans, aname, araw, dtype, dval, ns_idx, name_idx

    def _set_attr_string(self, chunk: bytearray, attr_off: int, new_value: str) -> None:
        # Always allocate/reuse an index outside the resource_ids range so resource map stays untouched.
        new_idx: Optional[int] = None
        start_search = len(self.resource_ids)
        for i in range(start_search, len(self.pool.strings)):
            if self.pool.strings[i] == new_value:
                new_idx = i
                break
        if new_idx is None:
            new_idx = self.pool.append_string(new_value)
        struct.pack_into("<I", chunk, attr_off + 8, new_idx)   # rawValue
        struct.pack_into("<HBB", chunk, attr_off + 12, 8, 0, TYPE_STRING)
        struct.pack_into("<I", chunk, attr_off + 16, new_idx)  # typedValue.data

    def _find_attr_name_idx(self, attr_name: str, res_id: int) -> Optional[int]:
        for idx, rid in enumerate(self.resource_ids):
            if rid == res_id and idx < len(self.pool.strings) and self.pool.strings[idx] == attr_name:
                return idx
        for idx, rid in enumerate(self.resource_ids):
            if rid == res_id:
                return idx
        return None

    def _ensure_string_outside_resmap(self, text: str) -> int:
        for i in range(len(self.resource_ids), len(self.pool.strings)):
            if self.pool.strings[i] == text:
                return i
        for i in range(min(len(self.resource_ids), len(self.pool.strings))):
            if self.pool.strings[i] == text:
                # Reusing an existing non-mutated string index (like android namespace URI) is safe.
                return i
        return self.pool.append_string(text)

    def get_manifest_info(self) -> Dict[str, object]:
        package_name = ""
        version_name = ""
        version_code = None
        permissions: List[str] = []
        authorities: List[str] = []
        providers: List[str] = []
        request_legacy_external_storage: Optional[bool] = None
        for ctype, chunk in self.chunks:
            if ctype != RES_XML_START_ELEMENT_TYPE:
                continue
            hdr_size = struct.unpack_from("<H", chunk, 2)[0]
            _ns, tag_idx = struct.unpack_from("<II", chunk, hdr_size)
            tag = self._str(tag_idx) or ""
            for _i, _off, ans, aname, araw, dtype, dval, _ens, _ename in self._iter_start_element_attrs(chunk):
                aname_s = self._str(aname) or ""
                ans_s = self._str(ans)
                val_idx = araw if araw != NO_INDEX else (dval if dtype == TYPE_STRING else NO_INDEX)
                val_s = self._str(val_idx) if val_idx != NO_INDEX else None
                if tag == "manifest" and ans_s is None and aname_s == "package" and val_s:
                    package_name = val_s
                elif tag == "manifest" and ans_s == ANDROID_NS and aname_s == "versionName":
                    version_name = val_s or ""
                elif tag == "manifest" and ans_s == ANDROID_NS and aname_s == "versionCode":
                    if dtype in (TYPE_INT_DEC, 0x11):  # decimal or hexadecimal integer
                        version_code = dval
                elif tag == "uses-permission" and ans_s == ANDROID_NS and aname_s == "name" and val_s:
                    permissions.append(val_s)
                elif tag == "provider" and ans_s == ANDROID_NS and aname_s == "authorities" and val_s:
                    authorities.append(val_s)
                elif tag == "provider" and ans_s == ANDROID_NS and aname_s == "name" and val_s:
                    providers.append(val_s)
                elif tag == "application" and ans_s == ANDROID_NS and (
                    aname_s == "requestLegacyExternalStorage"
                    or self._res_id(aname) == ATTR_RES_REQUEST_LEGACY_EXTERNAL_STORAGE
                ):
                    if dtype == TYPE_INT_BOOLEAN:
                        request_legacy_external_storage = dval != 0
        return {
            "package": package_name,
            "version_name": version_name,
            "version_code": version_code,
            "uses_permissions": permissions,
            "provider_authorities": authorities,
            "providers": providers,
            "request_legacy_external_storage": request_legacy_external_storage,
        }

    def has_uses_permission(self, permission_name: str) -> bool:
        return permission_name in self.get_manifest_info()["uses_permissions"]

    def inject_signature_permission(self, permission_name: str) -> bool:
        for kind, chunk in self.chunks:
            if kind != RES_XML_START_ELEMENT_TYPE:
                continue
            hdr_size = struct.unpack_from("<H", chunk, 2)[0]
            _, tag = struct.unpack_from("<II", chunk, hdr_size)
            if self._str(tag) != "permission":
                continue
            name, protection = None, None
            for _, _, ns, attr, raw, dtype, value, _, _ in self._iter_start_element_attrs(chunk):
                if self._str(ns) != ANDROID_NS:
                    continue
                if self._res_id(attr) == ATTR_RES_NAME and dtype == TYPE_STRING:
                    name = self._str(raw if raw != NO_INDEX else value)
                if self._res_id(attr) == ATTR_RES_PROTECTION_LEVEL and dtype in (TYPE_INT_DEC, 0x11):
                    protection = value
            if name == permission_name:
                if protection != 2:  # android.content.pm.PermissionInfo.PROTECTION_SIGNATURE
                    raise ValueError(f"Installer callback permission must have signature protection: {permission_name}")
                return self.inject_uses_permission(permission_name)

        ns = self._ensure_string_outside_resmap(ANDROID_NS)
        tag = self._ensure_string_outside_resmap("permission")
        attr = self._ensure_resmap_attr("name", ATTR_RES_NAME)
        protection = self._ensure_resmap_attr("protectionLevel", ATTR_RES_PROTECTION_LEVEL)
        value = self._ensure_string_outside_resmap(permission_name)
        start, end = self._make_element_chunks(tag, [(ns, attr, value)], ((ns, protection, TYPE_INT_DEC, 2),))
        self._insert_manifest_child(start, end)
        self.inject_uses_permission(permission_name)
        return True

    def inject_uses_permission(self, permission_name: str) -> bool:
        if self.has_uses_permission(permission_name):
            return False

        android_ns_idx = self._ensure_string_outside_resmap(ANDROID_NS)
        name_attr_idx = self._ensure_resmap_attr("name", ATTR_RES_NAME)

        tag_idx = self._ensure_string_outside_resmap("uses-permission")
        perm_idx = self._ensure_string_outside_resmap(permission_name)

        # Build START_ELEMENT (16B hdr + 20B ext + 20B attr = 56B) + END_ELEMENT (16B hdr + 8B ext = 24B)
        start_chunk = bytearray(
            struct.pack(
                "<HHIIIIIHHHHHHIIIHBBI",
                RES_XML_START_ELEMENT_TYPE,
                16,
                56,
                0,
                NO_INDEX,
                NO_INDEX,
                tag_idx,
                20,
                20,
                1,
                0,
                0,
                0,
                android_ns_idx,
                name_attr_idx,
                perm_idx,
                8,
                0,
                TYPE_STRING,
                perm_idx,
            )
        )
        end_chunk = bytearray(
            struct.pack(
                "<HHIIIII",
                RES_XML_END_ELEMENT_TYPE,
                16,
                24,
                0,
                NO_INDEX,
                NO_INDEX,
                tag_idx,
            )
        )

        self._insert_manifest_child(start_chunk, end_chunk)
        return True

    def _insert_manifest_child(self, start: bytearray, end: bytearray) -> None:
        insert_at: Optional[int] = None
        for idx in range(len(self.chunks) - 1, -1, -1):
            ctype, chunk = self.chunks[idx]
            if ctype == RES_XML_END_ELEMENT_TYPE:
                hdr_size = struct.unpack_from("<H", chunk, 2)[0]
                _ns, end_name = struct.unpack_from("<II", chunk, hdr_size)
                if self._str(end_name) == "manifest":
                    insert_at = idx
                    break
        if insert_at is None:
            raise ValueError("AndroidManifest.xml missing </manifest> closing tag")

        self.chunks.insert(insert_at, (RES_XML_START_ELEMENT_TYPE, start))
        self.chunks.insert(insert_at + 1, (RES_XML_END_ELEMENT_TYPE, end))

    def _ensure_resmap_attr(self, attr_name: str, res_id: int) -> int:
        existing = self._find_attr_name_idx(attr_name, res_id)
        if existing is not None:
            return existing
        while len(self.resource_ids) < len(self.pool.strings):
            self.resource_ids.append(0)
        idx = self.pool.append_string(attr_name)
        self.resource_ids.append(res_id)
        self.has_resource_map = True
        return idx

    def _make_element_chunks(
        self,
        tag_idx: int,
        attrs: List[Tuple[int, int, int]],
        typed_attrs: Tuple[Tuple[int, int, int, int], ...] = (),
    ) -> Tuple[bytearray, bytearray]:
        attr_count = len(attrs) + len(typed_attrs)
        start_size = 16 + 20 + attr_count * 20
        start = bytearray(
            struct.pack(
                "<HHIIIIIHHHHHH",
                RES_XML_START_ELEMENT_TYPE,
                16,
                start_size,
                0,
                NO_INDEX,
                NO_INDEX,
                tag_idx,
                20,
                20,
                attr_count,
                0,
                0,
                0,
            )
        )
        values = [(ns, name, value, TYPE_STRING, value) for ns, name, value in attrs]
        values.extend((ns, name, NO_INDEX, kind, value) for ns, name, kind, value in typed_attrs)
        for ns, name, raw_value, kind, value in sorted(values, key=lambda entry: self._res_id(entry[1])):
            start.extend(struct.pack("<IIIHBBI", ns, name, raw_value, 8, 0, kind, value))
        end = bytearray(
            struct.pack(
                "<HHIIIII",
                RES_XML_END_ELEMENT_TYPE,
                16,
                24,
                0,
                NO_INDEX,
                NO_INDEX,
                tag_idx,
            )
        )
        return start, end

    def set_application_bool_attr(self, attr_name: str, res_id: int, value: bool) -> bool:
        """Set or insert a boolean android:<attr_name> attribute on <application>."""
        bool_val = 0xFFFFFFFF if value else 0
        for ctype, chunk in self.chunks:
            if ctype != RES_XML_START_ELEMENT_TYPE:
                continue
            hdr_size = struct.unpack_from("<H", chunk, 2)[0]
            _ns, tag_idx, attr_start, attr_size, attr_count, id_idx, class_idx, style_idx = (
                struct.unpack_from("<IIHHHHHH", chunk, hdr_size)
            )
            if self._str(tag_idx) != "application":
                continue
            if attr_size != 20:
                raise ValueError(f"Unsupported AXML attribute size on <application>: {attr_size}")

            insert_idx = attr_count
            for i, off, ans, aname, _araw, dtype, dval, _ens, _ename in self._iter_start_element_attrs(chunk):
                if self._str(ans) == ANDROID_NS and (
                    self._str(aname) == attr_name or self._res_id(aname) == res_id
                ):
                    if dtype == TYPE_INT_BOOLEAN and bool(dval) == bool(value):
                        return False
                    struct.pack_into("<IHBBI", chunk, off + 8, NO_INDEX, 8, 0, TYPE_INT_BOOLEAN, bool_val)
                    return True
                existing_rid = self._res_id(aname)
                if insert_idx == attr_count and (existing_rid == 0 or existing_rid > res_id):
                    insert_idx = i

            android_ns_idx = self._ensure_string_outside_resmap(ANDROID_NS)
            attr_name_idx = self._ensure_resmap_attr(attr_name, res_id)
            encoded = struct.pack(
                "<IIIHBBI", android_ns_idx, attr_name_idx, NO_INDEX, 8, 0, TYPE_INT_BOOLEAN, bool_val
            )
            base = hdr_size + attr_start
            insert_off = base + insert_idx * attr_size
            chunk[insert_off:insert_off] = encoded

            new_size = struct.unpack_from("<I", chunk, 4)[0] + attr_size
            struct.pack_into("<I", chunk, 4, new_size)
            new_id_idx = id_idx + 1 if id_idx and id_idx > insert_idx else id_idx
            new_class_idx = class_idx + 1 if class_idx and class_idx > insert_idx else class_idx
            new_style_idx = style_idx + 1 if style_idx and style_idx > insert_idx else style_idx
            struct.pack_into(
                "<HHHH", chunk, hdr_size + 12, attr_count + 1, new_id_idx, new_class_idx, new_style_idx
            )
            return True
        raise ValueError("AndroidManifest.xml does not declare an application element")

    def inject_bootstrap_provider(self, package: str) -> bool:
        info = self.get_manifest_info()
        if BOOTSTRAP_PROVIDER in info["providers"]:
            return False
        authority = f"{package}.arkmodloader.init"
        if any(authority in item.split(";") for item in info["provider_authorities"]):
            raise ValueError(f"Bootstrap provider authority already in use: {authority}")

        for pos, (ctype, chunk) in enumerate(self.chunks):
            if ctype != RES_XML_START_ELEMENT_TYPE:
                continue
            header = struct.unpack_from("<H", chunk, 2)[0]
            if self._str(struct.unpack_from("<I", chunk, header + 4)[0]) != "application":
                continue
            name = self._ensure_resmap_attr("name", ATTR_RES_NAME)
            exported = self._ensure_resmap_attr("exported", ATTR_RES_EXPORTED)
            authorities = self._ensure_resmap_attr("authorities", ATTR_RES_AUTHORITIES)
            init_order = self._ensure_resmap_attr("initOrder", ATTR_RES_INIT_ORDER)
            ns = self._ensure_string_outside_resmap(ANDROID_NS)
            start, end = self._make_element_chunks(
                self._ensure_string_outside_resmap("provider"),
                [(ns, name, self._ensure_string_outside_resmap(BOOTSTRAP_PROVIDER)),
                 (ns, authorities, self._ensure_string_outside_resmap(authority))],
                ((ns, exported, TYPE_INT_BOOLEAN, 0), (ns, init_order, TYPE_INT_DEC, 50)),
            )
            self.chunks[pos + 1:pos + 1] = [(RES_XML_START_ELEMENT_TYPE, start), (RES_XML_END_ELEMENT_TYPE, end)]
            return True
        raise ValueError("AndroidManifest.xml does not declare an application element")

    def inject_mod_intent_filters(self) -> bool:
        """Inject ACTION_SEND + ACTION_VIEW (.amod/.zip) intent-filters into the launcher <activity>."""
        activity_depth = 0
        in_launcher_activity = False
        cur_activity_has_main = False
        cur_activity_has_send = False
        insert_at: Optional[int] = None

        for idx, (ctype, chunk) in enumerate(self.chunks):
            hdr_size = struct.unpack_from("<H", chunk, 2)[0]
            if ctype == RES_XML_START_ELEMENT_TYPE:
                _ns, tag_idx = struct.unpack_from("<II", chunk, hdr_size)
                tag = self._str(tag_idx) or ""
                if tag == "activity":
                    activity_depth += 1
                    if activity_depth == 1:
                        cur_activity_has_main = False
                        cur_activity_has_send = False
                elif activity_depth >= 1 and tag == "action":
                    for _i, _off, ans, aname, araw, dtype, dval, _ens, _ename in self._iter_start_element_attrs(chunk):
                        if self._str(ans) == ANDROID_NS and (self._str(aname) == "name" or self._res_id(aname) == ATTR_RES_NAME):
                            v_idx = araw if araw != NO_INDEX else (dval if dtype == TYPE_STRING else NO_INDEX)
                            v_str = self._str(v_idx) if v_idx != NO_INDEX else None
                            if v_str == "android.intent.action.MAIN":
                                cur_activity_has_main = True
                            elif v_str == "android.intent.action.SEND":
                                cur_activity_has_send = True
            elif ctype == RES_XML_END_ELEMENT_TYPE:
                _ns, tag_idx = struct.unpack_from("<II", chunk, hdr_size)
                tag = self._str(tag_idx) or ""
                if tag == "activity" and activity_depth > 0:
                    if activity_depth == 1 and cur_activity_has_main:
                        if cur_activity_has_send:
                            return False
                        insert_at = idx
                        in_launcher_activity = True
                        break
                    activity_depth -= 1

        if not in_launcher_activity or insert_at is None:
            return False

        android_ns_idx = self._ensure_string_outside_resmap(ANDROID_NS)
        name_attr_idx = self._ensure_resmap_attr("name", ATTR_RES_NAME)
        mime_attr_idx = self._ensure_resmap_attr("mimeType", ATTR_RES_MIME_TYPE)

        t_if = self._ensure_string_outside_resmap("intent-filter")
        t_act = self._ensure_string_outside_resmap("action")
        t_cat = self._ensure_string_outside_resmap("category")
        t_data = self._ensure_string_outside_resmap("data")

        s_send = self._ensure_string_outside_resmap("android.intent.action.SEND")
        s_view = self._ensure_string_outside_resmap("android.intent.action.VIEW")
        s_def = self._ensure_string_outside_resmap("android.intent.category.DEFAULT")
        s_brows = self._ensure_string_outside_resmap("android.intent.category.BROWSABLE")
        s_zip = self._ensure_string_outside_resmap("application/zip")
        s_oct = self._ensure_string_outside_resmap("application/octet-stream")

        new_chunks: List[Tuple[int, bytearray]] = []

        def _append_filter(action_idx: int, cat_indices: List[int]) -> None:
            if_s, if_e = self._make_element_chunks(t_if, [])
            new_chunks.append((RES_XML_START_ELEMENT_TYPE, if_s))
            act_s, act_e = self._make_element_chunks(t_act, [(android_ns_idx, name_attr_idx, action_idx)])
            new_chunks.append((RES_XML_START_ELEMENT_TYPE, act_s))
            new_chunks.append((RES_XML_END_ELEMENT_TYPE, act_e))
            for ci in cat_indices:
                c_s, c_e = self._make_element_chunks(t_cat, [(android_ns_idx, name_attr_idx, ci)])
                new_chunks.append((RES_XML_START_ELEMENT_TYPE, c_s))
                new_chunks.append((RES_XML_END_ELEMENT_TYPE, c_e))
            for mi in (s_zip, s_oct):
                d_s, d_e = self._make_element_chunks(t_data, [(android_ns_idx, mime_attr_idx, mi)])
                new_chunks.append((RES_XML_START_ELEMENT_TYPE, d_s))
                new_chunks.append((RES_XML_END_ELEMENT_TYPE, d_e))
            new_chunks.append((RES_XML_END_ELEMENT_TYPE, if_e))

        _append_filter(s_send, [s_def])
        _append_filter(s_view, [s_def, s_brows])

        for offset, item in enumerate(new_chunks):
            self.chunks.insert(insert_at + offset, item)
        return True

    def rewrite_package(self, new_pkg: str) -> Tuple[str, int]:
        """Rewrite package references in AndroidManifest.xml and return (old_pkg, change_count)."""
        info = self.get_manifest_info()
        old_pkg = str(info["package"])
        if not old_pkg:
            raise ValueError("AndroidManifest.xml missing <manifest package=\"...\">")
        if old_pkg == new_pkg:
            return old_pkg, 0

        changes = 0

        def _rewrite_prefix(val: str) -> Optional[str]:
            if val == old_pkg:
                return new_pkg
            if val.startswith(old_pkg + "."):
                return new_pkg + val[len(old_pkg) :]
            return None

        for ctype, chunk in self.chunks:
            if ctype != RES_XML_START_ELEMENT_TYPE:
                continue
            hdr_size = struct.unpack_from("<H", chunk, 2)[0]
            _ns, tag_idx = struct.unpack_from("<II", chunk, hdr_size)
            tag = self._str(tag_idx) or ""

            for _i, off, ans, aname, araw, dtype, dval, _ens, _ename in self._iter_start_element_attrs(chunk):
                val_idx = araw if araw != NO_INDEX else (dval if dtype == TYPE_STRING else NO_INDEX)
                if val_idx == NO_INDEX:
                    continue
                val_s = self._str(val_idx)
                if val_s is None:
                    continue
                aname_s = self._str(aname) or ""
                ans_s = self._str(ans)
                rid = self._res_id(aname)

                # 1. <manifest package="...">
                if tag == "manifest" and ans_s is None and aname_s == "package":
                    self._set_attr_string(chunk, off, new_pkg)
                    changes += 1
                    continue

                if ans_s != ANDROID_NS:
                    continue

                # 2. Expand relative component class names BEFORE package change so DEX classes still load!
                if tag in _COMPONENT_TAGS and (aname_s == "name" or rid == ATTR_RES_NAME):
                    if val_s.startswith("."):
                        self._set_attr_string(chunk, off, old_pkg + val_s)
                        changes += 1
                    elif "." not in val_s and val_s:
                        self._set_attr_string(chunk, off, f"{old_pkg}.{val_s}")
                        changes += 1
                    continue

                # 3. <permission android:name> & <uses-permission android:name> (e.g. DYNAMIC_RECEIVER_NOT_EXPORTED_PERMISSION)
                if tag in ("permission", "uses-permission") and (aname_s == "name" or rid == ATTR_RES_NAME):
                    rewritten = _rewrite_prefix(val_s)
                    if rewritten is not None:
                        self._set_attr_string(chunk, off, rewritten)
                        changes += 1
                    continue

                # 4. <provider android:authorities="a;b;...">
                if tag == "provider" and (aname_s == "authorities" or rid == ATTR_RES_AUTHORITIES):
                    parts = val_s.split(";")
                    new_parts: List[str] = []
                    changed_here = False
                    for p in parts:
                        rw = _rewrite_prefix(p)
                        if rw is not None:
                            new_parts.append(rw)
                            changed_here = True
                        else:
                            new_parts.append(p)
                    if changed_here:
                        self._set_attr_string(chunk, off, ";".join(new_parts))
                        changes += 1
                    continue

                # 5. <data android:host="cct.<old_pkg>"> or exact old_pkg
                if tag == "data" and (aname_s == "host" or rid == ATTR_RES_HOST):
                    if val_s == f"cct.{old_pkg}":
                        self._set_attr_string(chunk, off, f"cct.{new_pkg}")
                        changes += 1
                    elif val_s == old_pkg:
                        self._set_attr_string(chunk, off, new_pkg)
                        changes += 1
                    continue

                # 6. android:taskAffinity or android:targetPackage
                if aname_s in ("taskAffinity", "targetPackage") or rid in (ATTR_RES_TASK_AFFINITY, ATTR_RES_TARGET_PACKAGE):
                    rewritten = _rewrite_prefix(val_s)
                    if rewritten is not None:
                        self._set_attr_string(chunk, off, rewritten)
                        changes += 1
                    continue

        return old_pkg, changes

    def rewrite_target_package_in_xml(self, old_pkg: str, new_pkg: str) -> int:
        """Rewrite android:targetPackage references inside res/xml/*.xml (e.g. shortcuts.xml)."""
        if not old_pkg or old_pkg == new_pkg:
            return 0
        changes = 0
        for ctype, chunk in self.chunks:
            if ctype != RES_XML_START_ELEMENT_TYPE:
                continue
            for _i, off, ans, aname, araw, dtype, dval, _ens, _ename in self._iter_start_element_attrs(chunk):
                if self._str(ans) != ANDROID_NS:
                    continue
                aname_s = self._str(aname) or ""
                rid = self._res_id(aname)
                if aname_s != "targetPackage" and rid != ATTR_RES_TARGET_PACKAGE:
                    continue
                val_idx = araw if araw != NO_INDEX else (dval if dtype == TYPE_STRING else NO_INDEX)
                if val_idx == NO_INDEX:
                    continue
                if self._str(val_idx) == old_pkg:
                    self._set_attr_string(chunk, off, new_pkg)
                    changes += 1
        return changes


def rewrite_arsc_package_name(arsc_bytes: bytes, old_pkg: str, new_pkg: str) -> Tuple[bytes, int]:
    """Update RES_TABLE_PACKAGE_TYPE (0x0200) fixed 256-byte UTF-16LE package name in resources.arsc."""
    if not old_pkg or old_pkg == new_pkg or len(arsc_bytes) < 12:
        return arsc_bytes, 0
    ctype, chdr, total_size = struct.unpack_from("<HHI", arsc_bytes, 0)
    if ctype != RES_TABLE_TYPE or total_size != len(arsc_bytes):
        return arsc_bytes, 0

    encoded_new = new_pkg.encode("utf-16-le")
    if len(encoded_new) > 254:
        raise ValueError(f"Package name too long for resources.arsc (max 127 UTF-16 chars): {new_pkg!r}")
    padded_new = encoded_new + b"\x00" * (256 - len(encoded_new))

    buf = bytearray(arsc_bytes)
    changes = 0
    pos = chdr
    while pos + 8 <= total_size:
        t, hs, sz = struct.unpack_from("<HHI", buf, pos)
        if sz < hs or hs < 8 or pos + sz > total_size:
            break
        if t == RES_TABLE_PACKAGE_TYPE and hs >= 268:
            cur_name = bytes(buf[pos + 12 : pos + 268]).decode("utf-16-le", errors="ignore").split("\x00", 1)[0]
            if cur_name == old_pkg:
                buf[pos + 12 : pos + 268] = padded_new
                changes += 1
        pos += sz
    return bytes(buf), changes


def inspect_manifest_bytes(manifest_bytes: bytes) -> Dict[str, object]:
    return AxmlDocument.parse(manifest_bytes).get_manifest_info()


def patch_manifest_bytes(
    manifest_bytes: bytes,
    *,
    target_package: Optional[str] = None,
    keep_package: bool = False,
    ensure_install_permission: bool = False,
    ensure_mod_intent_filters: bool = False,
    ensure_bootstrap_provider: bool = False,
    ensure_external_resource_permission: bool = False,
) -> Tuple[bytes, str, str, int, bool]:
    """Patch binary AndroidManifest.xml.

    Returns (new_bytes, old_pkg, final_pkg, rename_changes, install_permission_injected).
    If no edit is needed, returns the original `manifest_bytes` untouched.
    """
    doc = AxmlDocument.parse(manifest_bytes)
    old_pkg = str(doc.get_manifest_info()["package"])
    if not old_pkg:
        raise ValueError("AndroidManifest.xml does not declare a package attribute")

    if keep_package:
        final_pkg = old_pkg
    else:
        final_pkg = target_package.strip() if target_package else derive_aml_package_name(old_pkg)
        validate_target_package(final_pkg, allow_official=False)

    if (final_pkg == old_pkg and not ensure_install_permission
            and not ensure_mod_intent_filters and not ensure_bootstrap_provider
            and not ensure_external_resource_permission):
        return manifest_bytes, old_pkg, final_pkg, 0, False

    _, rename_changes = doc.rewrite_package(final_pkg)
    perm_injected = doc.inject_uses_permission(REQUEST_INSTALL_PACKAGES) if ensure_install_permission else False
    callback_permission_injected = (ensure_install_permission and
                                    doc.inject_signature_permission(final_pkg + INSTALL_CALLBACK_PERMISSION_SUFFIX))
    external_perm_injected = False
    if ensure_external_resource_permission:
        for perm in EXTERNAL_RESOURCE_PERMISSIONS:
            if doc.inject_uses_permission(perm):
                external_perm_injected = True
        if doc.set_application_bool_attr(
            "requestLegacyExternalStorage", ATTR_RES_REQUEST_LEGACY_EXTERNAL_STORAGE, True
        ):
            external_perm_injected = True
    intents_injected = doc.inject_mod_intent_filters() if ensure_mod_intent_filters else False
    provider_injected = doc.inject_bootstrap_provider(final_pkg) if ensure_bootstrap_provider else False
    if not any((rename_changes, perm_injected, callback_permission_injected, external_perm_injected,
                intents_injected, provider_injected)):
        return manifest_bytes, old_pkg, final_pkg, 0, False
    return doc.serialize(), old_pkg, final_pkg, rename_changes, perm_injected
