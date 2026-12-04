"""Freestanding WebAssembly project scaffolds and local build helpers."""

from __future__ import annotations

import json
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import tempfile

MAGIC = b"\0asm\x01\0\0\0"
MAX_BYTES = 4 * 1024 * 1024
SDK = Path(__file__).resolve().parents[1] / "sdk" / "wasm"


def entry_path(value: str) -> str:
    if not isinstance(value, str) or not 0 < len(value) <= 512 or not value.endswith(".wasm"):
        raise ValueError("wasm_entry must be a relative .wasm path")
    parts = value.split("/")
    if len(parts) > 10 or any(not p or p in {".", ".."} or len(p) > 180 for p in parts):
        raise ValueError("wasm_entry must stay inside the mod directory")
    if any(ord(ch) < 32 or ch in "\\:" for ch in value):
        raise ValueError("Invalid characters in wasm_entry")
    return PurePosixPath(value).as_posix()


def validate_binary(data: bytes) -> None:
    if len(data) > MAX_BYTES or not data.startswith(MAGIC):
        raise ValueError("Expected a WebAssembly v1 binary no larger than 4 MiB")


def read_binary(path: Path) -> bytes:
    with path.open("rb") as stream:
        data = stream.read(MAX_BYTES + 1)
    validate_binary(data)
    return data


def scaffold(root: Path, kind: str, mod_id: str, display_name: str, author: str, slug: str) -> None:
    manifest = {
        "manifest_version": 2,
        "id": mod_id,
        "name": display_name,
        "version": "0.1.0",
        "author": author,
        "loader_api": "^1.2.0",
        "type": "VIS",
        "wasm_entry": "mod.wasm",
        "wasm_memory_limit_mb": 16,
    }
    (root / "mod.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    (root / "src").mkdir(exist_ok=True)
    if kind == "wasm-cpp":
        (root / "src/mod.cpp").write_text(
            '#include "c/ark_wasm.h"\n\n'
            'extern "C" ARK_WASM_EXPORT("run") uint32_t run(uint32_t value) {\n'
            "    return value + 1u;\n"
            "}\n",
            encoding="utf-8",
        )
        return

    (root / "Cargo.toml").write_text(
        f'[package]\nname = "{slug}"\nversion = "0.1.0"\nedition = "2021"\n\n'
        '[lib]\ncrate-type = ["cdylib"]\n\n'
        '[profile.release]\npanic = "abort"\nlto = true\nstrip = true\n',
        encoding="utf-8",
    )
    (root / "src/lib.rs").write_text(
        "#![no_std]\n\n"
        "#[panic_handler]\nfn panic(_: &core::panic::PanicInfo<'_>) -> ! {\n"
        "    core::arch::wasm32::unreachable()\n}\n\n"
        '#[no_mangle]\npub extern "C" fn run(value: u32) -> u32 {\n'
        "    value.wrapping_add(1)\n}\n",
        encoding="utf-8",
    )


def build(root: Path, clang: str | None, cargo: str | None, wasm_opt: str | None) -> Path:
    root = root.resolve(strict=True)
    manifest = json.loads((root / "mod.json").read_text(encoding="utf-8"))
    output = (root / entry_path(manifest.get("wasm_entry"))).resolve()
    if not output.is_relative_to(root):
        raise ValueError("wasm_entry resolves outside the mod directory")

    cpp = root / "src/mod.cpp"
    cargo_manifest = root / "Cargo.toml"
    if cpp.is_file() == cargo_manifest.is_file():
        raise ValueError("Expected exactly one guest project: src/mod.cpp or Cargo.toml")

    with tempfile.TemporaryDirectory(prefix="ark-wasm-") as temp:
        work = Path(temp)
        compiled = work / "mod.wasm"
        if cpp.is_file():
            compiler = clang or shutil.which("clang++") or shutil.which("clang")
            if not compiler:
                raise FileNotFoundError("clang with the wasm32 target and wasm-ld is required")
            subprocess.run(
                [compiler, "--target=wasm32-unknown-unknown", "-std=c++20", "-O2",
                 "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-nostdlib",
                 "-mno-reference-types", "-Wl,--no-entry", "-Wl,--strip-all",
                 "-I", str(SDK), "-o", str(compiled), *map(str, sorted(cpp.parent.rglob("*.cpp")))],
                cwd=root, check=True,
            )
        else:
            compiler = cargo or shutil.which("cargo")
            if not compiler:
                raise FileNotFoundError("Cargo and the wasm32-unknown-unknown Rust target are required")
            proc = subprocess.run(
                [compiler, "build", "--release", "--target", "wasm32-unknown-unknown",
                 "--target-dir", str(work), "--lib", "--message-format=json-render-diagnostics"],
                cwd=root, check=True, stdout=subprocess.PIPE,
            )
            artifacts = [
                Path(file) for line in proc.stdout.splitlines()
                for message in [json.loads(line)] if message.get("reason") == "compiler-artifact"
                for file in message.get("filenames", []) if file.endswith(".wasm")
            ]
            if len(artifacts) != 1:
                raise ValueError("Cargo did not emit exactly one Wasm cdylib")
            compiled = artifacts[0]

        if wasm_opt:
            optimized = work / "optimized.wasm"
            subprocess.run([wasm_opt, "-O2", str(compiled), "-o", str(optimized)], check=True)
            compiled = optimized
        data = read_binary(compiled)
        output.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=output.parent, delete=False) as staging:
            staging_path = Path(staging.name)
        try:
            staging_path.write_bytes(data)
            os.replace(staging_path, output)
        finally:
            staging_path.unlink(missing_ok=True)
    return output
