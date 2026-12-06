# Keep the existing tools' repository-relative data paths in the single-file bundle.
import os
from pathlib import Path

root = Path(SPECPATH).resolve().parents[2]
tools = root / "tools"
bundled_data = [
    (str(root / "bindings/profiles/*.profile.json"), "bindings/profiles"),
    (str(root / "bindings/profiles/*.facts.json"), "bindings/profiles"),
    (str(root / "bindings/arkbind"), "bindings/arkbind"),
    (str(root / "bindings/generated/targets.generated.hpp"), "bindings/generated"),
    (str(root / "bindings/generated/node_abi.generated.hpp"), "bindings/generated"),
    (str(root / "bindings/generated/binding_profile_keys.generated.json"), "bindings/generated"),
    (str(root / "tools/patcher/generated/aot_bridge_manifest.generated.json"), "tools/patcher/generated"),
    (str(root / "tools/patcher/portable/ui/*.html"), "tools/patcher/portable/ui"),
    (str(root / "tools/patcher/portable/ui/*.css"), "tools/patcher/portable/ui"),
    (str(root / "tools/patcher/portable/ui/*.js"), "tools/patcher/portable/ui"),
    (str(root / "schemas/binding_profile.schema.json"), "schemas"),
    (str(root / "platforms/android/java"), "platforms/android/java"),
]
for manifest in sorted(root.glob("extensions/*/mod.json")):
    bundled_data.append((str(manifest), str(manifest.parent.relative_to(root))))
for key in ("ARK_PORTABLE_LOADER", "ARK_PORTABLE_IOS_LOADER", "ARK_PORTABLE_ICON_PNG", "ARK_PORTABLE_ICON_ICO"):
    path = os.environ.get(key)
    if path:
        bundled_data.append((str(Path(path).resolve(strict=True)), "payload"))
for key in ("ARK_PORTABLE_ICON_MARK", "ARK_PORTABLE_ICON_PNG"):
    path = os.environ.get(key)
    if path:
        bundled_data.append((str(Path(path).resolve(strict=True)), "tools/patcher/portable/ui"))

a = Analysis(
    [str(tools / "ark_patcher_gui.py")],
    pathex=[str(tools), str(tools / "patcher")],
    datas=bundled_data,
    hiddenimports=["webview.platforms.winforms", "webview.platforms.edgechromium", "clr"],
    excludes=["PIL", "tkinter"],
)
source_modules = []
for name, path, kind in a.pure:
    module = Path(path)
    if module.is_relative_to(tools):
        source_modules.append((module.relative_to(root).as_posix(), path, "DATA"))
source_names = {path for _, path, _ in source_modules}
a.pure = [row for row in a.pure if row[1] not in source_names]
pyz = PYZ(a.pure)
exe = EXE(
    pyz,
    a.scripts,
    a.binaries,
    a.datas + list(dict.fromkeys(source_modules)),
    [],
    name="ArkModLoader",
    icon=os.environ.get("ARK_PORTABLE_ICON_ICO"),
    console=False,
    upx=False,
    manifest=str(root / "tools/patcher/portable/windows.manifest"),
)
