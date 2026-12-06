"""Binding profiles shared by the APK and offset workflows."""

from __future__ import annotations

import hashlib
import json
import os
import re
import tempfile
from dataclasses import dataclass
from pathlib import Path
from urllib.parse import urljoin, urlsplit
from urllib.request import HTTPRedirectHandler, Request, build_opener

from validate_schemas import validate_instance

ROOT = Path(__file__).resolve().parents[3]
BUILTIN_PROFILES = ROOT / "bindings" / "profiles"
PROFILE_SCHEMA = ROOT / "schemas" / "binding_profile.schema.json"
MAX_PROFILE_SIZE = 4 * 1024 * 1024
MAX_INDEX_SIZE = 256 * 1024
MAX_INDEX_ENTRIES = 64
MAX_SYNC_SIZE = 32 * 1024 * 1024


def write_atomic(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as temp:
        temporary = Path(temp.name)
    try:
        temporary.write_bytes(data)
        os.replace(temporary, path)
    finally:
        temporary.unlink(missing_ok=True)


def json_bytes(value: object) -> bytes:
    return (json.dumps(value, indent=2, ensure_ascii=False) + "\n").encode("utf-8")


def read_limited(path: Path, limit: int) -> bytes:
    with path.open("rb") as source:
        raw = source.read(limit + 1)
    if len(raw) > limit:
        raise ValueError(f"文件超过大小限制：{path.name}")
    return raw


def profile_document(raw: bytes, *, validate: bool = False) -> dict:
    document = json.loads(raw)
    if (not isinstance(document, dict) or (document.get("platform"), document.get("arch"))
            not in (("android-arm64", "arm64-v8a"), ("ios-arm64", "arm64"))
            or document.get("schema_version") not in (2, 3)
            or "review_required" in document
            or not re.fullmatch(r"[0-9a-fA-F]{32,64}", str(document.get("build_id", "")))
            or not re.fullmatch(r"[a-z0-9][a-z0-9._-]{2,95}", str(document.get("profile_id", "")))):
        raise ValueError("需要可加载的 ARM64 Profile 和完整 Build ID 或 UUID。")
    if validate:
        schema = json.loads(PROFILE_SCHEMA.read_bytes())
        errors = validate_instance(document, schema)
        if errors:
            raise ValueError(f"Profile 格式错误：{errors[0]}")
    return document


@dataclass(frozen=True)
class Profile:
    path: Path
    source: str
    document: dict

    @property
    def label(self) -> str:
        return f"{self.document['profile_id']}  ·  {self.source}"

    @property
    def build_id(self) -> str:
        return self.document["build_id"].lower()

    @property
    def risk(self) -> str:
        disabled = sum(entry.get("disabled", False) for entry in self.document.get("symbols", {}).values())
        if self.document["profile_id"].startswith("auto-"):
            return f"自动适配档案，停用了 {disabled} 个未确认符号。部分功能可能降级，建议核对报告后测试。"
        return f"档案停用了 {disabled} 个符号，相关功能可能降级。" if disabled else ""


def https_url(value: str) -> str:
    parsed = urlsplit(value)
    if parsed.scheme != "https" or not parsed.hostname or parsed.username or parsed.password or parsed.fragment:
        raise ValueError("请填写有效的 HTTPS 地址。")
    return value


class HttpsRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        https_url(newurl)
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def fetch(url: str, limit: int, timeout: int) -> bytes:
    opener = build_opener(HttpsRedirect())
    request = Request(https_url(url), headers={"User-Agent": "ArkModLoader-Patcher"})
    with opener.open(request, timeout=timeout) as response:
        raw = response.read(limit + 1)
    if len(raw) > limit:
        raise ValueError("服务器返回的文件超过大小限制。")
    return raw


class ProfileStore:
    def __init__(self, root: Path):
        self.root = root
        self.cloud = root / "cloud"

    def profiles(self, extra: Path | None = None) -> list[Profile]:
        sources = [
            (self.root / "local", "本机", None),
            (self.cloud, "云端缓存", self.cloud_index()),
            (BUILTIN_PROFILES, "内置", None),
            (self.root / "generated", "自动生成", None),
        ]
        if extra is not None:
            sources.insert(1, (extra, "自定义目录", None))
        result = []
        for directory, source, names in sources:
            paths = (directory / name for name in names) if names is not None else sorted(directory.glob("*.profile.json"))
            for path in paths:
                try:
                    raw = read_limited(path, MAX_PROFILE_SIZE)
                    if names is not None and hashlib.sha256(raw).hexdigest() != path.name.split(".", 1)[0]:
                        continue
                    result.append(Profile(path, source, profile_document(raw, validate=True)))
                except (ValueError, OSError):
                    continue
        return result

    def cloud_index(self) -> list[str]:
        try:
            names = json.loads(read_limited(self.cloud / "cache.json", MAX_INDEX_SIZE))
        except (OSError, ValueError):
            return []
        if not isinstance(names, list):
            return []
        return [name for name in names[:MAX_INDEX_ENTRIES] if isinstance(name, str)
                and re.fullmatch(r"[a-f0-9]{64}\.profile\.json", name)]

    def sync(self, index_url: str, timeout: int) -> int:
        index = json.loads(fetch(index_url, MAX_INDEX_SIZE, timeout))
        if not isinstance(index, dict) or index.get("schema_version") != 1:
            raise ValueError("云端索引需要 schema_version 为 1。")
        entries = index.get("profiles")
        if not isinstance(entries, list) or len(entries) > MAX_INDEX_ENTRIES:
            raise ValueError(f"云端索引的 profiles 列表最多包含 {MAX_INDEX_ENTRIES} 项。")
        names = []
        build_ids = set()
        remaining = MAX_SYNC_SIZE
        for entry in entries:
            if not isinstance(entry, dict) or not isinstance(entry.get("url"), str):
                raise ValueError("每个云端档案需要填写 url 和 sha256。")
            checksum = str(entry.get("sha256", "")).lower()
            if not re.fullmatch(r"[a-f0-9]{64}", checksum):
                raise ValueError("云端档案的 SHA-256 格式无效。")
            name = f"{checksum}.profile.json"
            raw = fetch(urljoin(index_url, entry["url"]), min(MAX_PROFILE_SIZE, remaining), timeout)
            if hashlib.sha256(raw).hexdigest() != checksum:
                raise ValueError(f"云端档案校验失败：{entry['url']}")
            profile = profile_document(raw, validate=True)
            identity = (profile["platform"], profile["build_id"].lower())
            if identity in build_ids:
                raise ValueError(f"云端索引重复声明 Build ID：{identity[1]}")
            build_ids.add(identity)
            write_atomic(self.cloud / name, raw)
            names.append(name)
            remaining -= len(raw)
        write_atomic(self.cloud / "cache.json", json_bytes(names))
        return len(names)

    def import_profile(self, path: Path) -> Profile:
        raw = read_limited(path, MAX_PROFILE_SIZE)
        profile = profile_document(raw, validate=True)
        destination = self.root / "local" / f"{profile['platform']}-{profile['build_id'].lower()}.profile.json"
        write_atomic(destination, raw)
        return Profile(destination, "本机", profile)
