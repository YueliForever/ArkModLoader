"""Stage Android and iOS files for one GitHub Release without game packages."""

from __future__ import annotations

import os
import re
import shutil
import tempfile
import zipfile
from pathlib import Path

from patcher import ark_patcher as patcher
from release_packager import build_release_manifest, sha256_file

from .profiles import BUILTIN_PROFILES, ROOT, json_bytes, profile_document
from .releases import MAX_PAYLOAD, NATIVE, archive_name
from .workflow import BRIDGE_JAVA, Settings, toolchain


def repository_version() -> str:
    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    version = re.search(r"project\(ArkModLoader VERSION (\d+\.\d+\.\d+)\b", cmake)
    if version is None:
        raise ValueError("无法从 CMakeLists.txt 读取版本，请设置 --release-version。")
    full = re.search(r'set\(ARK_LOADER_VERSION_STRING\s+"([^"]+)"\)', cmake)
    if full is not None:
        return full[1].replace("${PROJECT_VERSION}", version[1])
    return version[1]


def stage_platform(platform: str, source: Path, staging: Path, input_dex: Path | None) -> list[Path]:
    suffix = NATIVE[platform][0]
    loader = source / f"libarkloader{suffix}"
    if not loader.is_file():
        raise ValueError(f"缺少 {platform} 加载器：{loader}")
    extensions = sorted(source.glob(f"libark_*_ext{suffix}"))
    if not extensions:
        raise ValueError(f"{source} 缺少独立扩展。iOS 发布构建请使用 ARK_MONOLITHIC_BUNDLE=OFF。")
    staging.mkdir(parents=True)
    files = []
    for path in [loader, *extensions]:
        destination = staging / path.name
        stripper = patcher.find_ndk_tool("llvm-strip")
        if stripper and platform == "android":
            patcher.run_android_tool([str(stripper), "--strip-unneeded", "-o", str(destination), str(path)])
        else:
            shutil.copy2(path, destination)
        if not 0 < destination.stat().st_size <= MAX_PAYLOAD:
            raise ValueError(f"{path.name} 超过组件大小限制。请剥离调试符号后重试。")
        valid = patcher.verify_loader_so(destination) if path == loader else patcher.verify_extension_so(destination)
        if not valid:
            raise ValueError(f"{platform} 组件验证失败：{path.name}")
        files.append(destination)
    if platform == "android":
        dex = staging / "ark_platform_bridge.dex"
        if input_dex:
            shutil.copy2(input_dex, dex)
        elif not patcher.build_platform_bridge_dex(BRIDGE_JAVA, dex, include_updater=True):
            raise ValueError("生成平台桥接 DEX 失败，请检查 Android SDK 与 JDK。")
        patcher.validate_bridge_dex(dex, needs_updater=True)
        files.append(dex)
    return files


def write_profile_index(destination: Path, profiles: list[Path]) -> Path:
    index = destination / "profile-index.json"
    entries = [{"url": item.name, "sha256": sha256_file(item)[0]} for item in profiles]
    index.write_bytes(json_bytes({"schema_version": 1, "profiles": entries}))
    return index


def write_archive(destination: Path, version: str, platform: str, components: list[Path],
                  profiles: list[Path], manifest: tuple[Path, Path] | None) -> None:
    catalog = []
    for path in components:
        digest, size = sha256_file(path)
        catalog.append({"name": path.name, "size": size, "sha256": digest})
    profile_index = [{"url": path.name, "sha256": sha256_file(path)[0]} for path in profiles]
    with zipfile.ZipFile(destination, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        archive.writestr("components.json", json_bytes({"schema_version": 1, "platform": platform,
                                                      "version": version, "components": catalog}))
        archive.writestr("profile-index.json", json_bytes({"schema_version": 1, "profiles": profile_index}))
        for path in [*components, *profiles, *(manifest or ())]:
            archive.write(path, path.name)


def build_release_assets(output: Path, *, android: Path | None, ios: Path | None, bridge_dex: Path | None = None,
                         version: str = "", base_url: str = "", key: Path | None = None) -> Path:
    """Output upload-ready loose assets and one component archive per selected platform."""
    if android is None and ios is None:
        raise ValueError("至少选择一个平台。")
    if bool(base_url) != bool(key):
        raise ValueError("生成社区更新签名清单需要同时提供 --release-base-url 和 --release-key。")
    version = version or repository_version()
    if output.exists():
        raise ValueError(f"发布目录已存在：{output}。请为新发布使用新的输出目录。")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent, prefix="ark-release-") as temporary:
        temp = Path(temporary)
        publish = temp / "upload"
        publish.mkdir()
        components = {}
        with toolchain(Settings()):
            for platform, source in (("android", android), ("ios", ios)):
                if source is not None:
                    components[platform] = stage_platform(platform, source, temp / platform, bridge_dex)

        profile_sets: dict[str, list[Path]] = {platform: [] for platform in components}
        for path in sorted(BUILTIN_PROFILES.glob("*.profile.json")):
            platform = path.name.split("-", 1)[0]
            if platform in profile_sets:
                profile_document(path.read_bytes(), validate=True)
                shutil.copy2(path, publish / path.name)
                profile_sets[platform].append(path)
        write_profile_index(publish, [path for profiles in profile_sets.values() for path in profiles])
        for files in components.values():
            for path in files:
                shutil.copy2(path, publish / path.name)

        manifest = None
        if key:
            manifest = build_release_manifest(
                version=version, version_code=None, channel="beta" if "-" in version else "stable", notes="",
                requires_static_bridge_version=0, base_url=base_url,
                android_build_dir=temp / "android" if android else None, ios_build_dir=temp / "ios" if ios else None,
                bridge_dex=temp / "android/ark_platform_bridge.dex" if android else None, profile_amods=[], mod_amods=[],
                out_dir=publish, key_path=key,
            )
        for platform, files in components.items():
            write_archive(publish / archive_name(platform), version, platform, files, profile_sets[platform], manifest)
        os.rename(publish, output)
    return output
