"""Build a relocatable ArkPatcher folder using an isolated Windows Python environment."""

from __future__ import annotations

import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

SOURCE = Path(__file__).resolve().parent
ROOT = SOURCE.parents[2]


def build(output: Path, loader: Path | None, ios_loader: Path | None, icon: Path) -> None:
    if sys.platform != "win32" or struct.calcsize("P") != 8 or sys.version_info < (3, 11):
        raise SystemExit("Use Windows x64 Python 3.11 or newer to build ArkPatcher.")
    if loader is not None and (loader.name != "libarkloader.so" or not loader.is_file()):
        raise SystemExit(f"Invalid loader path: {loader}")
    if ios_loader is not None and (ios_loader.name != "libarkloader.dylib" or not ios_loader.is_file()):
        raise SystemExit(f"Invalid iOS loader path: {ios_loader}")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="ark-patcher-build-", dir=output.parent) as temporary:
        stage = Path(temporary)
        venv = stage / "venv"
        dist = stage / "dist"
        environment = {key: value for key, value in os.environ.items()
                       if key.upper() not in {"PYTHONHOME", "PYTHONPATH", "ARK_PORTABLE_LOADER", "ARK_PORTABLE_IOS_LOADER"}}
        environment.update(PYTHONNOUSERSITE="1", PYTHONUTF8="1",
                           PYTHONUSERBASE=str(stage / "python-user"),
                           PYINSTALLER_CONFIG_DIR=str(stage / "pyinstaller-cache"))
        if loader is not None:
            environment["ARK_PORTABLE_LOADER"] = str(loader.resolve())
        if ios_loader is not None:
            environment["ARK_PORTABLE_IOS_LOADER"] = str(ios_loader.resolve())

        def run(*args: str | Path) -> None:
            subprocess.run([str(arg) for arg in args], cwd=ROOT, env=environment, check=True)

        run(sys.executable, "-m", "venv", venv)
        python = venv / "Scripts" / "python.exe"
        pip = (python, "-m", "pip", "--isolated", "--disable-pip-version-check", "--cache-dir", stage / "pip-cache")
        run(*pip, "install", "--no-deps", "--only-binary=:all:",
            "-r", SOURCE / "requirements-build.txt")
        # pywebview's dependency is distributed as source. Build it with the same locked setuptools.
        run(*pip, "install", "--no-deps", "--no-build-isolation", "proxy-tools==0.1.0")
        run(*pip, "check")
        png, ico = stage / "icon.png", stage / "icon.ico"
        default_art = {(ROOT / "Others/icon.jpg").resolve(), (SOURCE / "ui/icon.png").resolve()}
        run(python, SOURCE / "prepare_branding.py", icon.resolve(), stage, "rose" if icon.resolve() in default_art else "center")
        environment["ARK_PORTABLE_ICON_PNG"] = str(png)
        environment["ARK_PORTABLE_ICON_ICO"] = str(ico)
        environment["ARK_PORTABLE_ICON_MARK"] = str(stage / "mark.png")
        run(python, "-m", "PyInstaller", "--noconfirm", "--workpath", stage / "work",
            "--distpath", dist, SOURCE / "windows.spec")

        (output / "ui").mkdir(parents=True, exist_ok=True)
        for name in ("index.html", "styles.css", "app.js"):
            destination = output / "ui" / name
            if not destination.exists():
                shutil.copy2(SOURCE / "ui" / name, destination)
        if not (output / "ui" / "icon.png").exists():
            shutil.copy2(png, output / "ui" / "icon.png")
        if not (output / "ui" / "mark.png").exists():
            shutil.copy2(stage / "mark.png", output / "ui" / "mark.png")
        shutil.copy2(SOURCE / "README.md", output / "README.md")
        os.replace(dist / "ArkModLoader.exe", output / "ArkModLoader.exe")
    print(f"Portable folder: {output}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=ROOT / "build" / "portable" / "ArkPatcher")
    parser.add_argument("--loader", type=Path, default=ROOT / "build" / "android-arm64" / "libarkloader.so")
    parser.add_argument("--no-loader", action="store_true", help="Select a loader in the app after building.")
    parser.add_argument("--ios-loader", type=Path, help="Optionally bundle a built iOS libarkloader.dylib.")
    local_icon = ROOT / "Others" / "icon.jpg"
    parser.add_argument("--icon", type=Path, default=local_icon if local_icon.is_file() else SOURCE / "ui/icon.png")
    parser.add_argument("--release-output", type=Path, help="New directory for uploadable native Release assets and platform ZIPs.")
    parser.add_argument("--release-only", action="store_true", help="Stage Release assets without building the Windows EXE.")
    parser.add_argument("--release-platform", choices=("android", "ios", "both"), default="both")
    parser.add_argument("--android-build-dir", type=Path, default=ROOT / "build/android-arm64")
    parser.add_argument("--ios-build-dir", type=Path, default=ROOT / "build/ios-arm64-cross-release")
    parser.add_argument("--bridge-dex", type=Path, help="Use a prebuilt Android bridge DEX with ArkApkUpdater.")
    parser.add_argument("--release-version", default="", help="Defaults to the loader version in CMakeLists.txt.")
    parser.add_argument("--release-base-url", default="", help="HTTPS download directory for the signed updater manifest.")
    parser.add_argument("--release-key", type=Path, help="Local Ed25519 release signing key. It is kept out of the output.")
    args = parser.parse_args()
    if args.release_only and not args.release_output:
        parser.error("--release-only requires --release-output")
    if not args.release_only:
        build(args.output.resolve(), None if args.no_loader else args.loader, args.ios_loader, args.icon)
    if args.release_output:
        sys.path.insert(0, str(ROOT / "tools"))
        from patcher.portable.release_assets import build_release_assets

        output = build_release_assets(
            args.release_output.resolve(), android=args.android_build_dir if args.release_platform != "ios" else None,
            ios=args.ios_build_dir if args.release_platform != "android" else None,
            bridge_dex=args.bridge_dex, version=args.release_version, base_url=args.release_base_url, key=args.release_key,
        )
        print(f"GitHub Release assets: {output}")


if __name__ == "__main__":
    main()
