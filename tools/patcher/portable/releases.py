"""Discover and cache platform-specific binaries from public GitHub Releases."""

from __future__ import annotations

import hashlib
import io
import json
import re
import zipfile
from dataclasses import dataclass
from pathlib import Path
from urllib.parse import quote, unquote, urlsplit

from release_packager import RELEASE_SIG_DOMAIN, ed25519_verify, is_allowed_release_url, validate_manifest_doc

from .profiles import fetch, https_url, read_limited, write_atomic

MAX_INDEX = 4 * 1024 * 1024
MAX_PAYLOAD = 128 * 1024 * 1024
MAX_DOWNLOAD = 256 * 1024 * 1024
MANIFEST = "release-manifest.json"
SIGNATURE = MANIFEST + ".sig"
NATIVE = {"android": (".so", "arm64-v8a", "native_apk"), "ios": (".dylib", "arm64", "native_ipa")}


def archive_name(platform: str) -> str:
    return f"arkmodloader-{platform}-arm64.zip"


def release_source(value: str, tag: str = "") -> tuple[str, str]:
    value, tag = value.strip().rstrip("/"), tag.strip()
    if "://" in value:
        parsed = urlsplit(https_url(value))
        if parsed.netloc.lower() != "github.com":
            raise ValueError("请填写 GitHub 仓库或 Release 页面地址。")
        parts = parsed.path.strip("/").split("/")
        if len(parts) > 2:
            if parts[2:4] == ["releases", "tag"] and len(parts) >= 5:
                tag = unquote("/".join(parts[4:]))
            elif parts[2:] not in (["releases"], ["releases", "latest"]):
                raise ValueError("GitHub Release 地址格式无效。")
        value = "/".join(parts[:2])
    value = value.removesuffix(".git")
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9-]*/[A-Za-z0-9_.-]+", value) or value.split("/")[1] in {".", ".."}:
        raise ValueError("请填写 owner/repo 或 GitHub Release 地址。")
    if len(tag) > 256:
        raise ValueError("Release 标签过长。")
    return value, tag


def parse_public_key(raw: str) -> str:
    value = raw.strip()
    if value.startswith("{"):
        doc = json.loads(value)
        if "seed" in doc or "private_key" in doc:
            raise ValueError("请选择 Ed25519 公钥文件（*.pub.json）。")
        value = doc.get("public_key", doc.get("public_key_hex", ""))
    if not isinstance(value, str) or not re.fullmatch(r"[a-fA-F0-9]{64}", value):
        raise ValueError("Ed25519 公钥应为 64 位十六进制字符串。")
    return value.lower()


def parse_signature(raw: bytes) -> bytes:
    value = raw.strip()
    if not re.fullmatch(rb"[a-fA-F0-9]{128}", value):
        raise ValueError("签名文件应为 128 位十六进制的 Ed25519 签名。")
    return bytes.fromhex(value.decode("ascii"))


def verified_manifest(raw: bytes, signature: bytes, key: str) -> dict:
    if not ed25519_verify(parse_signature(signature), RELEASE_SIG_DOMAIN + raw, bytes.fromhex(parse_public_key(key))):
        raise ValueError("发布清单的 Ed25519 签名未通过校验。")
    doc = json.loads(raw)
    issues = validate_manifest_doc(doc)
    if issues:
        raise ValueError(f"发布清单格式无效：{issues[0]}")
    return doc


def read_updater_config(path: Path) -> tuple[str, str]:
    raw = read_limited(path, 8192).decode("utf-8-sig")
    public_key = parse_public_key(raw)
    url = json.loads(raw).get("manifest_url", "") if raw.lstrip().startswith("{") else ""
    if not isinstance(url, str):
        raise ValueError("发布清单地址应为文本。")
    if url:
        updater_config(url, public_key)
    return public_key, url


def updater_config(url: str, key: str, *, android_export: bool = False) -> dict:
    url = https_url(url.strip())
    if len(url.encode("utf-8")) > 500 or not is_allowed_release_url(url):
        raise ValueError("社区更新清单地址过长或指向不受支持的服务器。")
    result = {"manifest_url": url, "public_key_hex": parse_public_key(key)}
    if android_export:
        result["android_skip_sign"] = True
    return result


@dataclass(frozen=True)
class Component:
    name: str
    role: str
    path: Path


@dataclass(frozen=True)
class DownloadedRelease:
    tag: str
    components: tuple[Component, ...]
    verified: bool
    manifest_url: str


def component_role(name: str, platform: str) -> str | None:
    ext = NATIVE[platform][0]
    if name == f"libarkloader{ext}":
        return "loader"
    if re.fullmatch(r"libark[A-Za-z0-9_-]+" + re.escape(ext), name):
        return "extension"
    if platform == "android" and re.fullmatch(r"(?:ark_platform_bridge|arkbridge)[A-Za-z0-9_.-]*\.dex", name):
        return "dex"
    return None


def asset_url(asset: dict, repo: str, tag: str) -> str:
    url = https_url(asset["browser_download_url"])
    expected = f"/{repo}/releases/download/{tag}/{asset['name']}"
    parsed = urlsplit(url)
    if parsed.netloc.lower() != "github.com" or unquote(parsed.path) != expected or parsed.query:
        raise ValueError(f"发布资源地址不属于所选 GitHub Release：{asset['name']}")
    return url


def _asset_digest(asset: dict) -> str:
    digest = str(asset.get("digest") or "").lower()
    return digest[7:] if re.fullmatch(r"sha256:[a-f0-9]{64}", digest) else ""


def _manifest_components(manifest: dict, platform: str) -> list[tuple[str, str, str, int]]:
    _, arch, layer = NATIVE[platform]
    items = []
    for item in manifest["artifacts"]:
        if item["layer"] != layer or item.get("platform") != platform or item.get("arch") not in {arch, "any"}:
            continue
        remote_name = unquote(urlsplit(item["url"]).path.rsplit("/", 1)[-1])
        target = item["target_path"]
        name = "ark_platform_bridge.dex" if target == "__ARK_PLATFORM_BRIDGE_DEX__" else target.rsplit("/", 1)[-1]
        if component_role(name, platform):
            items.append((name, remote_name, item["sha256"].lower(), item["size"]))
    return items


def _extract_release_archive(raw: bytes, label: str, platform: str, cache: Path,
                             *, public_key: str = "", signature: bytes | None = None,
                             allow_manifestless: bool = False) -> DownloadedRelease:
    with zipfile.ZipFile(io.BytesIO(raw)) as zip_file:
        names = zip_file.namelist()
        if len(names) > 256 or len(set(names)) != len(names):
            raise ValueError("平台发布包包含重复或过多文件。")

        def bounded_read(name, limit):
            try:
                info = zip_file.getinfo(name)
            except KeyError as exc:
                raise ValueError(f"平台发布包缺少 {name}。") from exc
            if not 0 < info.file_size <= limit:
                raise ValueError(f"平台发布包内文件大小无效：{name}")
            with zip_file.open(info) as source:
                content = bytearray()
                while chunk := source.read(min(65536, limit + 1 - len(content))):
                    content.extend(chunk)
                    if len(content) > limit:
                        raise ValueError(f"平台发布包内文件超过大小限制：{name}")
                return bytes(content)

        tag = label
        if public_key:
            signed = bounded_read(MANIFEST, MAX_INDEX)
            sig = signature if signature is not None else bounded_read(SIGNATURE, 4096)
            manifest = verified_manifest(signed, sig, public_key)
            tag = str(manifest.get("version") or label)
            wanted = [(name, name, checksum, size) for name, _, checksum, size in
                      _manifest_components(manifest, platform)]
        elif "components.json" in names:
            info = json.loads(bounded_read("components.json", MAX_INDEX))
            if not isinstance(info, dict) or info.get("schema_version") != 1:
                raise ValueError("平台发布包的组件清单格式无效。")
            if info.get("platform") != platform:
                other = info.get("platform") or "未知平台"
                raise ValueError(f"平台发布包面向 {other}，与当前 {platform} 安装包不匹配。")
            tag = str(info.get("version") or label)
            wanted = [(row["name"], row["name"], row["sha256"], row["size"]) for row in info["components"]]
        elif allow_manifestless:
            wanted = []
            for entry in names:
                if entry.endswith("/") or entry.startswith(("/", "\\")) or ".." in Path(entry).parts:
                    continue
                if "__MACOSX" in Path(entry).parts:
                    continue
                base = Path(entry).name
                if component_role(base, platform):
                    info = zip_file.getinfo(entry)
                    wanted.append((base, entry, "", info.file_size))
        else:
            raise ValueError("平台发布包缺少 components.json。")

        if len(wanted) > 64 or len({row[0] for row in wanted}) != len(wanted):
            raise ValueError("平台发布包的组件清单包含重名或过多组件。")
        files = []
        remaining = MAX_DOWNLOAD
        for name, entry, checksum, expected in sorted(wanted, key=lambda row: row[0]):
            role = component_role(name, platform)
            if not role or type(expected) is not int or (checksum and not re.fullmatch(r"[a-f0-9]{64}", checksum)):
                raise ValueError(f"平台发布包组件清单无效：{name}")
            data = bounded_read(entry, min(expected, remaining, MAX_PAYLOAD))
            actual = hashlib.sha256(data).hexdigest()
            if len(data) != expected or (checksum and actual != checksum):
                raise ValueError(f"平台发布包组件校验失败：{name}")
            digest = checksum or actual
            path = cache / digest / name
            write_atomic(path, data)
            files.append(Component(name, role, path))
            remaining -= expected
        if not any(file.role == "loader" for file in files):
            raise ValueError(f"平台发布包缺少当前平台（{platform}）的加载器。")
    return DownloadedRelease(tag, tuple(files), bool(public_key), "")


def _archive_release(asset: dict, repo: str, tag: str, platform: str, cache: Path, timeout: int,
                     public_key: str, signature: bytes | None) -> DownloadedRelease:
    size = asset.get("size")
    if type(size) is not int or not 0 < size <= MAX_DOWNLOAD:
        raise ValueError("GitHub 平台发布包大小无效。")
    url = asset_url(asset, repo, tag)
    digest = _asset_digest(asset)
    print(f"下载 {asset['name']}（{size / 1024**2:.1f} MiB）")
    raw = fetch(url, size, timeout)
    if len(raw) != size or (digest and hashlib.sha256(raw).hexdigest() != digest):
        raise ValueError("GitHub 平台发布包校验失败。")
    release = _extract_release_archive(raw, tag, platform, cache, public_key=public_key, signature=signature)
    return DownloadedRelease(tag, release.components, release.verified, "")


def load_local_release_archive(archive_path: Path, platform: str, cache: Path,
                               *, public_key: str = "", signature: bytes | None = None) -> DownloadedRelease:
    if not archive_path.is_file():
        raise ValueError(f"找不到发布压缩包：{archive_path}")
    raw = read_limited(archive_path, MAX_DOWNLOAD)
    print(f"导入本地发布压缩包 {archive_path.name}（{len(raw) / 1024**2:.1f} MiB）")
    return _extract_release_archive(
        raw, archive_path.stem, platform, cache,
        public_key=public_key, signature=signature, allow_manifestless=not public_key,
    )


def load_local_release_directory(directory: Path, platform: str, cache: Path,
                                 *, public_key: str = "", signature: bytes | None = None) -> DownloadedRelease:
    if not directory.is_dir():
        raise ValueError(f"找不到发布目录：{directory}")
    suffix = NATIVE[platform][0]
    loader_path = directory / f"libarkloader{suffix}"
    platform_zip = directory / archive_name(platform)
    if not loader_path.is_file():
        if platform_zip.is_file():
            return load_local_release_archive(platform_zip, platform, cache, public_key=public_key, signature=signature)
        raise ValueError(f"目录中缺少当前平台（{platform}）的 libarkloader{suffix} 或 {archive_name(platform)}。")

    print(f"导入本地发布目录 {directory}")
    if public_key:
        manifest_path = directory / MANIFEST
        if not manifest_path.is_file():
            raise ValueError(f"发布目录缺少 {MANIFEST}。")
        raw_manifest = read_limited(manifest_path, MAX_INDEX)
        if signature is not None:
            raw_sig = signature
        else:
            sig_path = directory / SIGNATURE
            if not sig_path.is_file():
                raise ValueError(f"发布目录缺少 {SIGNATURE}。")
            raw_sig = read_limited(sig_path, 4096)
        manifest = verified_manifest(raw_manifest, raw_sig, public_key)
        wanted = _manifest_components(manifest, platform)
        files = []
        remaining = MAX_DOWNLOAD
        for name, remote_name, checksum, expected in sorted(wanted):
            candidate = directory / name
            if not candidate.is_file():
                candidate = directory / remote_name
            if not candidate.is_file() or type(expected) is not int or not 0 < expected <= min(MAX_PAYLOAD, remaining):
                raise ValueError(f"发布目录缺少或文件大小无效：{name}")
            data = read_limited(candidate, expected)
            if len(data) != expected or hashlib.sha256(data).hexdigest() != checksum:
                raise ValueError(f"发布目录组件校验失败：{name}")
            files.append(Component(name, component_role(name, platform), candidate))
            remaining -= expected
        if not any(item.role == "loader" for item in files):
            raise ValueError(f"发布清单缺少当前平台（{platform}）的加载器。")
        return DownloadedRelease(str(manifest.get("version") or directory.name), tuple(files), True, "")

    files = []
    remaining = MAX_DOWNLOAD
    for entry in sorted(directory.iterdir(), key=lambda p: p.name):
        if not entry.is_file():
            continue
        role = component_role(entry.name, platform)
        if not role:
            continue
        size = entry.stat().st_size
        if not 0 < size <= min(MAX_PAYLOAD, remaining):
            raise ValueError(f"发布目录内组件大小无效：{entry.name}")
        files.append(Component(entry.name, role, entry))
        remaining -= size
    if not any(item.role == "loader" for item in files):
        raise ValueError(f"目录中缺少当前平台（{platform}）的加载器。")
    return DownloadedRelease(directory.name, tuple(files), False, "")


def download_release(source: str, tag: str, platform: str, cache: Path, timeout: int,
                     *, public_key: str = "", signature: bytes | None = None) -> DownloadedRelease:
    repo, tag = release_source(source, tag)
    api = f"https://api.github.com/repos/{repo}/releases"
    if tag:
        releases = [json.loads(fetch(f"{api}/tags/{quote(tag, safe='')}", MAX_INDEX, timeout))]
    else:
        releases = json.loads(fetch(f"{api}?per_page=30", MAX_INDEX, timeout))
    if not isinstance(releases, list):
        raise ValueError("GitHub 返回了无法读取的 Release 列表。")
    suffix = NATIVE[platform][0]
    for release in releases:
        if not isinstance(release, dict) or release.get("draft"):
            continue
        selected_tag = release.get("tag_name")
        if not isinstance(selected_tag, str) or not selected_tag:
            continue
        assets = {asset["name"]: asset for asset in release.get("assets", [])
                  if isinstance(asset, dict) and isinstance(asset.get("name"), str)
                  and asset.get("state", "uploaded") == "uploaded"}
        bundle = assets.get(archive_name(platform))
        has_loader = f"libarkloader{suffix}" in assets
        if not has_loader and not bundle:
            continue
        canonical_repo = urlsplit(release.get("html_url", "")).path.split("/releases/", 1)[0].strip("/") or repo
        if canonical_repo.lower() != repo.lower():
            raise ValueError("GitHub Release 所属仓库与配置不一致。")
        if bundle and (not has_loader or (public_key and (MANIFEST not in assets or (signature is None and SIGNATURE not in assets)))):
            return _archive_release(bundle, canonical_repo, selected_tag, platform, cache, timeout, public_key, signature)
        manifest_url = asset_url(assets[MANIFEST], canonical_repo, selected_tag) if MANIFEST in assets else ""
        wanted = []
        if public_key:
            if not manifest_url or (signature is None and SIGNATURE not in assets):
                raise ValueError(f"Release {selected_tag} 缺少清单或签名文件。")
            raw_sig = signature if signature is not None else fetch(
                asset_url(assets[SIGNATURE], canonical_repo, selected_tag), 4096, timeout)
            manifest = verified_manifest(fetch(manifest_url, MAX_INDEX, timeout), raw_sig, public_key)
            wanted = _manifest_components(manifest, platform)
        else:
            for name, asset in assets.items():
                if component_role(name, platform):
                    wanted.append((name, name, _asset_digest(asset), asset.get("size")))
        if not any(name == f"libarkloader{suffix}" for name, *_ in wanted):
            continue
        if len({row[0] for row in wanted}) != len(wanted):
            raise ValueError("发布清单包含重名组件。")
        result = []
        remaining = MAX_DOWNLOAD
        for name, remote_name, checksum, size in sorted(wanted):
            asset = assets.get(remote_name)
            if not asset or type(size) is not int or not 0 < size <= min(MAX_PAYLOAD, remaining) or asset.get("size") != size:
                raise ValueError(f"发布资源缺失或大小无效：{remote_name}")
            url = asset_url(asset, canonical_repo, selected_tag)
            cache_key = checksum or hashlib.sha256(f"{url}\n{asset.get('id')}\n{asset.get('updated_at')}".encode()).hexdigest()
            path = cache / cache_key / name
            raw = read_limited(path, size) if path.is_file() and path.stat().st_size == size else b""
            if not raw or (checksum and hashlib.sha256(raw).hexdigest() != checksum):
                print(f"下载 {name}（{size / 1024**2:.1f} MiB）")
                raw = fetch(url, size, timeout)
                if len(raw) != size or (checksum and hashlib.sha256(raw).hexdigest() != checksum):
                    raise ValueError(f"发布资源校验失败：{name}")
                write_atomic(path, raw)
            result.append(Component(name, component_role(name, platform), path))
            remaining -= size
        return DownloadedRelease(selected_tag, tuple(result), bool(public_key), manifest_url)
    raise ValueError("所选仓库的 Release 中没有当前平台的 ARM64 加载器。请检查仓库或指定标签。")
