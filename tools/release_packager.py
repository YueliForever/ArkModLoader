#!/usr/bin/env python3
"""
ArkModLoader Open-Source Community Release Manifest Packager & Ed25519 Signer.

Zero external dependencies — reuses pure-Python RFC 8032 Ed25519 from `tools/amod_packager.py`
to build, sign, and verify `release-manifest.json` + `release-manifest.json.sig` for
the first-party `ark.updater` extension.

Compliance invariants (fail-closed):
  - ONLY open-source ArkModLoader artifacts (`libark*.so`, `libark*.dylib`, bridge `.dex`,
    and signed `.amod` packages) may be listed.
  - Proprietary game binaries / packages (`libcocos2dcpp.so`, `Arc-mobile`, `.apk`, `.ipa`,
    `.obb`) are unconditionally rejected.
  - Official `*.lowiro.com` URLs and non-HTTPS remote URLs are unconditionally rejected.

Commands:
  python tools/release_packager.py keygen --key-id ark-release-1 --out-dir ./keys
  python tools/release_packager.py build --version 1.2.1 --base-url https://github.com/org/repo/releases/download/v1.2.1 \\
      --android-build-dir build/android-arm64 --ios-build-dir build/ios-arm64-cross \\
      --bridge-dex build/ark_platform_bridge.dex --out-dir ./release_dist --key ./keys/ark-release-1.priv.json
  python tools/release_packager.py sign release-manifest.json --key ./keys/ark-release-1.priv.json
  python tools/release_packager.py verify release-manifest.json --pubkey ./keys/ark-release-1.pub.json
  python tools/release_packager.py --self-test
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import shutil
import sys
import tempfile
import urllib.parse
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from amod_packager import (  # noqa: E402
    cmd_keygen,
    ed25519_public_key,
    ed25519_sign,
    ed25519_verify,
    sha256_bytes,
)

RELEASE_SIG_DOMAIN = b"ARK-RELEASE-MANIFEST-V1\n"
MANIFEST_SCHEMA = 1
MAX_ARTIFACT_BYTES = 128 << 20

FORBIDDEN_FILENAMES = {
    "libcocos2dcpp.so",
    "arc-mobile",
}
FORBIDDEN_SUFFIXES = (
    ".apk",
    ".ipa",
    ".obb",
    ".xapk",
    ".apks",
)
VALID_LAYERS = {"native_apk", "native_ipa", "profile_amod", "mod_amod"}


def parse_version_code(version: str) -> int:
    """Matches `parse_loader_version_code` in `extensions/updater/plugin.cpp`."""
    m = re.match(r"^\s*(\d+)(?:\.(\d+))?(?:\.(\d+))?", version)
    if not m:
        raise ValueError(f"Invalid SemVer string: {version!r}")
    major = int(m.group(1))
    minor = int(m.group(2) or 0)
    patch = int(m.group(3) or 0)
    return major * 10000 + minor * 100 + patch


def is_allowed_release_url(url: str) -> bool:
    """Allows HTTPS (or loopback HTTP for local testing) and blocks `*.lowiro.com`."""
    parsed = urllib.parse.urlparse(url)
    scheme = parsed.scheme.lower()
    host = (parsed.hostname or "").lower()
    if not host:
        return False
    if host == "lowiro.com" or host.endswith(".lowiro.com"):
        return False
    if scheme == "https":
        return True
    if scheme == "http" and host in ("127.0.0.1", "localhost", "::1"):
        return True
    return False


def is_allowed_opensource_artifact(path: Path, layer: str) -> Tuple[bool, str]:
    name_low = path.name.lower()
    if name_low in FORBIDDEN_FILENAMES:
        return False, f"Proprietary game binary '{path.name}' is forbidden in release manifests"
    if name_low.endswith(FORBIDDEN_SUFFIXES):
        return False, f"Repackaged/full app archive '{path.name}' is forbidden in release manifests"
    if layer == "native_apk":
        if (name_low.startswith("libark") and name_low.endswith(".so")) or name_low.endswith(".dex"):
            return True, ""
        return False, f"native_apk artifact must be libark*.so or *.dex (got {path.name!r})"
    if layer == "native_ipa":
        if name_low.startswith("libark") and name_low.endswith(".dylib"):
            return True, ""
        return False, f"native_ipa artifact must be libark*.dylib (got {path.name!r})"
    if layer in ("profile_amod", "mod_amod"):
        if name_low.endswith(".amod"):
            return True, ""
        return False, f"{layer} artifact must be *.amod (got {path.name!r})"
    return False, f"Unknown artifact layer: {layer!r}"


def sha256_file(path: Path) -> Tuple[str, int]:
    h = hashlib.sha256()
    size = 0
    with path.open("rb") as f:
        while True:
            chunk = f.read(256 * 1024)
            if not chunk:
                break
            h.update(chunk)
            size += len(chunk)
    return h.hexdigest(), size


def load_private_key_seed(key_path: Path) -> Tuple[bytes, str]:
    doc = json.loads(key_path.read_text(encoding="utf-8"))
    if doc.get("algorithm") != "ed25519" or not isinstance(doc.get("seed"), str):
        raise ValueError(f"Invalid Ed25519 private key JSON: {key_path}")
    seed = bytes.fromhex(doc["seed"])
    if len(seed) != 32:
        raise ValueError(f"Ed25519 seed must be 32 bytes: {key_path}")
    pub_hex = ed25519_public_key(seed).hex()
    return seed, pub_hex


def load_public_key_bytes(pubkey_arg: str) -> bytes:
    cand = Path(pubkey_arg)
    if cand.is_file():
        doc = json.loads(cand.read_text(encoding="utf-8"))
        pub_hex = str(doc.get("public_key", "")).strip()
    else:
        pub_hex = pubkey_arg.strip()
    if len(pub_hex) != 64:
        raise ValueError("Ed25519 public key must be 64 hex chars or a .pub.json file")
    return bytes.fromhex(pub_hex)


def validate_manifest_doc(doc: Any) -> List[str]:
    errors: List[str] = []
    if not isinstance(doc, dict):
        return ["Manifest root must be a JSON object"]
    if doc.get("manifest_schema") != MANIFEST_SCHEMA:
        errors.append(f"manifest_schema must be {MANIFEST_SCHEMA} (got {doc.get('manifest_schema')!r})")
    version = doc.get("version")
    if not isinstance(version, str) or not version.strip():
        errors.append("Missing non-empty 'version'")
    vc = doc.get("version_code")
    if not isinstance(vc, int) or isinstance(vc, bool) or vc <= 0:
        errors.append("Missing positive integer 'version_code'")
    arts = doc.get("artifacts")
    if not isinstance(arts, list):
        errors.append("'artifacts' must be a list")
        return errors

    seen_ids = set()
    for idx, item in enumerate(arts):
        if not isinstance(item, dict):
            errors.append(f"artifacts[{idx}] must be an object")
            continue
        aid = item.get("id")
        layer = item.get("layer")
        url = item.get("url")
        digest = item.get("sha256")
        size = item.get("size")
        tpath = item.get("target_path", "")
        if not isinstance(aid, str) or not aid.strip():
            errors.append(f"artifacts[{idx}] missing non-empty 'id'")
        elif aid in seen_ids:
            errors.append(f"Duplicate artifact id '{aid}'")
        else:
            seen_ids.add(aid)
        if layer not in VALID_LAYERS:
            errors.append(f"artifacts[{idx}] invalid layer {layer!r}")
        if not isinstance(url, str) or not is_allowed_release_url(url):
            errors.append(f"artifacts[{idx}] blocked or invalid URL: {url!r}")
        else:
            url_name = Path(urllib.parse.urlparse(url).path).name
            if url_name:
                ok_art, art_err = is_allowed_opensource_artifact(Path(url_name), str(layer))
                if not ok_art:
                    errors.append(f"artifacts[{idx}] ({aid}): {art_err}")
        if not isinstance(digest, str) or not re.fullmatch(r"[0-9a-fA-F]{64}", digest):
            errors.append(f"artifacts[{idx}] invalid 64-hex sha256")
        if not isinstance(size, int) or isinstance(size, bool) or size < 0:
            errors.append(f"artifacts[{idx}] invalid non-negative integer size")
        elif size > MAX_ARTIFACT_BYTES:
            errors.append(f"artifacts[{idx}] ({aid}): {size} bytes exceeds the 128 MiB download limit")
        if layer in ("native_apk", "native_ipa"):
            if not isinstance(tpath, str) or not tpath or ".." in tpath:
                errors.append(f"artifacts[{idx}] native layer requires safe target_path (got {tpath!r})")
    return errors


def _make_artifact_url(base_url: str, filename: str) -> str:
    return base_url.rstrip("/") + "/" + urllib.parse.quote(filename)


def build_release_manifest(
    *,
    version: str,
    version_code: Optional[int],
    channel: str,
    notes: str,
    requires_static_bridge_version: int,
    base_url: str,
    android_build_dir: Optional[Path],
    ios_build_dir: Optional[Path],
    bridge_dex: Optional[Path],
    profile_amods: List[Path],
    mod_amods: List[Path],
    out_dir: Path,
    key_path: Path,
    copy_artifacts: bool = False,
) -> Tuple[Path, Path]:
    if not is_allowed_release_url(base_url):
        raise ValueError(f"Blocked or invalid --base-url: {base_url!r}")

    resolved_vc = version_code if version_code is not None else parse_version_code(version)
    artifacts: List[Dict[str, Any]] = []
    files_to_copy: List[Tuple[Path, str]] = []

    def add_artifact(
        *,
        aid: str,
        file_path: Path,
        platform: str,
        arch: str,
        layer: str,
        target_path: str,
        align: int,
        url_filename: Optional[str] = None,
    ) -> None:
        if not file_path.is_file():
            raise FileNotFoundError(f"Artifact file not found: {file_path}")
        ok_art, err = is_allowed_opensource_artifact(file_path, layer)
        if not ok_art:
            raise ValueError(err)
        digest, size = sha256_file(file_path)
        fname = url_filename or file_path.name
        artifacts.append(
            {
                "id": aid,
                "platform": platform,
                "arch": arch,
                "layer": layer,
                "target_path": target_path,
                "url": _make_artifact_url(base_url, fname),
                "sha256": digest,
                "size": size,
                "align": align,
            }
        )
        files_to_copy.append((file_path, fname))

    if android_build_dir is not None:
        if not android_build_dir.is_dir():
            raise FileNotFoundError(f"Android build dir not found: {android_build_dir}")
        so_files = sorted(
            p for p in android_build_dir.iterdir()
            if p.is_file() and p.name.startswith("libark") and p.name.endswith(".so")
        )
        for p in so_files:
            stem = p.name[:-3]  # strip .so
            add_artifact(
                aid=f"android.{stem}",
                file_path=p,
                platform="android",
                arch="arm64-v8a",
                layer="native_apk",
                target_path=f"lib/arm64-v8a/{p.name}",
                align=16384,
            )

    if bridge_dex is not None:
        add_artifact(
            aid="android.ark_platform_bridge_dex",
            file_path=bridge_dex,
            platform="android",
            arch="any",
            layer="native_apk",
            target_path="__ARK_PLATFORM_BRIDGE_DEX__",
            align=4,
            url_filename="ark_platform_bridge.dex",
        )

    if ios_build_dir is not None:
        if not ios_build_dir.is_dir():
            raise FileNotFoundError(f"iOS build dir not found: {ios_build_dir}")
        dylib_files = sorted(
            p for p in ios_build_dir.iterdir()
            if p.is_file() and p.name.startswith("libark") and p.name.endswith(".dylib")
        )
        for p in dylib_files:
            stem = p.name[:-6]  # strip .dylib
            add_artifact(
                aid=f"ios.{stem}",
                file_path=p,
                platform="ios",
                arch="arm64",
                layer="native_ipa",
                target_path=f"Frameworks/{p.name}",
                align=0,
            )

    for p in profile_amods:
        add_artifact(
            aid=f"profile.{p.stem}",
            file_path=p,
            platform="any",
            arch="any",
            layer="profile_amod",
            target_path="",
            align=0,
        )

    for p in mod_amods:
        add_artifact(
            aid=f"mod.{p.stem}",
            file_path=p,
            platform="any",
            arch="any",
            layer="mod_amod",
            target_path="",
            align=0,
        )

    if not artifacts:
        raise ValueError("No artifacts collected; pass at least one of --android-build-dir/--ios-build-dir/--bridge-dex/--amod/--profile-amod")

    manifest_doc: Dict[str, Any] = {
        "manifest_schema": MANIFEST_SCHEMA,
        "channel": channel,
        "version": version,
        "version_code": resolved_vc,
        "requires_static_bridge_version": requires_static_bridge_version,
        "notes": notes,
        "artifacts": artifacts,
    }
    errs = validate_manifest_doc(manifest_doc)
    if errs:
        raise ValueError("Manifest validation failed:\n  - " + "\n  - ".join(errs))

    seed, _pub_hex = load_private_key_seed(key_path)
    out_dir.mkdir(parents=True, exist_ok=True)
    manifest_path = out_dir / "release-manifest.json"
    sig_path = out_dir / "release-manifest.json.sig"

    raw_bytes = (json.dumps(manifest_doc, indent=2, ensure_ascii=False) + "\n").encode("utf-8")
    sig_hex = ed25519_sign(seed, RELEASE_SIG_DOMAIN + raw_bytes).hex()

    manifest_path.write_bytes(raw_bytes)
    sig_path.write_text(sig_hex + "\n", encoding="utf-8")

    if copy_artifacts:
        art_out = out_dir / "artifacts"
        art_out.mkdir(parents=True, exist_ok=True)
        for src, fname in files_to_copy:
            shutil.copy2(src, art_out / fname)

    return manifest_path, sig_path


def sign_existing_manifest(manifest_path: Path, key_path: Path, out_sig: Optional[Path] = None) -> Path:
    raw_bytes = manifest_path.read_bytes()
    doc = json.loads(raw_bytes.decode("utf-8"))
    errs = validate_manifest_doc(doc)
    if errs:
        raise ValueError("Manifest validation failed:\n  - " + "\n  - ".join(errs))
    seed, _ = load_private_key_seed(key_path)
    sig_hex = ed25519_sign(seed, RELEASE_SIG_DOMAIN + raw_bytes).hex()
    sig_path = out_sig if out_sig is not None else manifest_path.with_name(manifest_path.name + ".sig")
    sig_path.write_text(sig_hex + "\n", encoding="utf-8")
    return sig_path


def verify_release_manifest(
    manifest_path: Path,
    pubkey_arg: str,
    sig_path: Optional[Path] = None,
    artifacts_dir: Optional[Path] = None,
) -> Tuple[bool, List[str]]:
    errors: List[str] = []
    if not manifest_path.is_file():
        return False, [f"Manifest not found: {manifest_path}"]
    resolved_sig = sig_path if sig_path is not None else manifest_path.with_name(manifest_path.name + ".sig")
    if not resolved_sig.is_file():
        return False, [f"Signature file not found: {resolved_sig}"]

    raw_bytes = manifest_path.read_bytes()
    sig_hex = resolved_sig.read_text(encoding="utf-8").strip()
    if not re.fullmatch(r"[0-9a-fA-F]{128}", sig_hex):
        return False, [f"Invalid Ed25519 signature hex length in {resolved_sig}"]

    try:
        pub_bytes = load_public_key_bytes(pubkey_arg)
    except Exception as exc:
        return False, [str(exc)]

    if not ed25519_verify(bytes.fromhex(sig_hex), RELEASE_SIG_DOMAIN + raw_bytes, pub_bytes):
        return False, ["Ed25519 signature verification FAILED"]

    try:
        doc = json.loads(raw_bytes.decode("utf-8"))
    except Exception as exc:
        return False, [f"Invalid JSON: {exc}"]

    errors.extend(validate_manifest_doc(doc))
    if artifacts_dir is not None and not errors:
        for item in doc["artifacts"]:
            fname = Path(urllib.parse.urlparse(item["url"]).path).name
            cand = artifacts_dir / fname
            if not cand.is_file():
                errors.append(f"Missing local artifact file: {cand}")
                continue
            actual_sha, actual_size = sha256_file(cand)
            if actual_sha.lower() != item["sha256"].lower():
                errors.append(f"SHA-256 mismatch for {fname}: expected {item['sha256']}, got {actual_sha}")
            if actual_size != item["size"]:
                errors.append(f"Size mismatch for {fname}: expected {item['size']}, got {actual_size}")

    return len(errors) == 0, errors


def run_self_test() -> int:
    with tempfile.TemporaryDirectory(prefix="ark_release_packager_test_") as td:
        root = Path(td)
        priv_path, pub_path = cmd_keygen(
            key_id="ark-release-test",
            publisher="ArkModLoader Test",
            out_dir=root / "keys",
            allow_native=True,
            allow_profiles=True,
        )

        and_dir = root / "build_android"
        ios_dir = root / "build_ios"
        and_dir.mkdir()
        ios_dir.mkdir()
        (and_dir / "libarkloader.so").write_bytes(b"\x7fELF-mock-loader")
        (and_dir / "libark_updater_ext.so").write_bytes(b"\x7fELF-mock-updater")
        (and_dir / "libark_diagnostics_ext.so").write_bytes(b"\x7fELF-mock-diag")
        (ios_dir / "libarkloader.dylib").write_bytes(b"\xcf\xfa\xed\xfe-mock-loader")
        (ios_dir / "libark_updater_ext.dylib").write_bytes(b"\xcf\xfa\xed\xfe-mock-updater")
        bridge_dex = root / "ark_platform_bridge.dex"
        bridge_dex.write_bytes(b"dex\n035\x00mock-bridge-dex")
        prof_amod = root / "profile-v6.amod"
        prof_amod.write_bytes(b"PK\x03\x04mock-profile-amod")

        out_dir = root / "dist"
        manifest_path, sig_path = build_release_manifest(
            version="1.2.1",
            version_code=None,
            channel="stable",
            notes="Self-test community release",
            requires_static_bridge_version=0,
            base_url="https://github.com/arkmodloader/ArkModLoader/releases/download/v1.2.1",
            android_build_dir=and_dir,
            ios_build_dir=ios_dir,
            bridge_dex=bridge_dex,
            profile_amods=[prof_amod],
            mod_amods=[],
            out_dir=out_dir,
            key_path=priv_path,
            copy_artifacts=True,
        )

        ok, errs = verify_release_manifest(
            manifest_path,
            str(pub_path),
            sig_path=sig_path,
            artifacts_dir=out_dir / "artifacts",
        )
        assert ok, f"Expected valid manifest to verify, got: {errs}"

        doc = json.loads(manifest_path.read_text(encoding="utf-8"))
        assert doc["version_code"] == 10201
        assert len(doc["artifacts"]) == 7
        doc["artifacts"][0]["size"] = MAX_ARTIFACT_BYTES
        assert not validate_manifest_doc(doc), "An artifact exactly at the download limit must be accepted"
        doc["artifacts"][0]["size"] += 1
        assert any("exceeds the 128 MiB download limit" in error for error in validate_manifest_doc(doc))

        # Tamper test
        tampered = root / "tampered.json"
        tampered.write_bytes(manifest_path.read_bytes().replace(b"1.2.1", b"1.2.2"))
        ok_tamper, _ = verify_release_manifest(tampered, str(pub_path), sig_path=sig_path)
        assert not ok_tamper, "Tampered manifest must fail Ed25519 verification"

        # Official *.lowiro.com rejection test
        try:
            build_release_manifest(
                version="1.2.1",
                version_code=10201,
                channel="stable",
                notes="",
                requires_static_bridge_version=0,
                base_url="https://webapi.lowiro.com/release",
                android_build_dir=and_dir,
                ios_build_dir=None,
                bridge_dex=None,
                profile_amods=[],
                mod_amods=[],
                out_dir=root / "bad_url",
                key_path=priv_path,
            )
            raise AssertionError("*.lowiro.com base_url must be rejected")
        except ValueError:
            pass

        # Proprietary binary rejection test
        ok_prop, _ = is_allowed_opensource_artifact(Path("libcocos2dcpp.so"), "native_apk")
        assert not ok_prop, "libcocos2dcpp.so must be rejected"
        ok_apk, _ = is_allowed_opensource_artifact(Path("Arcaea.apk"), "native_apk")
        assert not ok_apk, ".apk must be rejected"
        ok_ipa, _ = is_allowed_opensource_artifact(Path("Arcaea.ipa"), "native_ipa")
        assert not ok_ipa, ".ipa must be rejected"

        # Verify raw bytes match SHA-256 sanity
        assert len(sha256_bytes(manifest_path.read_bytes())) == 64

    print("[PASS] release_packager.py self-test: Ed25519 sign/verify, tamper & compliance gates OK")
    return 0


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="ArkModLoader Community Release Manifest Packager & Ed25519 Signer")
    parser.add_argument("--self-test", action="store_true", help="Run built-in self-test suite")
    sub = parser.add_subparsers(dest="cmd")

    p_kg = sub.add_parser("keygen", help="Generate Ed25519 release signing keypair")
    p_kg.add_argument("--key-id", required=True)
    p_kg.add_argument("--publisher", default="ArkModLoader Community")
    p_kg.add_argument("--out-dir", type=Path, required=True)

    p_bld = sub.add_parser("build", help="Scan build artifacts, generate release-manifest.json and Ed25519 .sig")
    p_bld.add_argument("--version", required=True, help="Release SemVer string (e.g. 1.2.1)")
    p_bld.add_argument("--version-code", type=int, default=None, help="Monotonic version_code (default: derived from SemVer)")
    p_bld.add_argument("--channel", default="stable")
    p_bld.add_argument("--notes", default="")
    p_bld.add_argument("--requires-static-bridge-version", type=int, default=0)
    p_bld.add_argument("--base-url", required=True, help="HTTPS release asset base URL")
    p_bld.add_argument("--android-build-dir", type=Path, default=None)
    p_bld.add_argument("--ios-build-dir", type=Path, default=None)
    p_bld.add_argument("--bridge-dex", type=Path, default=None)
    p_bld.add_argument("--profile-amod", type=Path, action="append", default=[])
    p_bld.add_argument("--amod", type=Path, action="append", default=[])
    p_bld.add_argument("--out-dir", type=Path, required=True)
    p_bld.add_argument("--key", type=Path, required=True, help="Ed25519 private key JSON")
    p_bld.add_argument("--copy-artifacts", action="store_true", help="Copy included artifacts to <out-dir>/artifacts/")

    p_sign = sub.add_parser("sign", help="Sign an existing release-manifest.json")
    p_sign.add_argument("manifest", type=Path)
    p_sign.add_argument("--key", type=Path, required=True)
    p_sign.add_argument("--out-sig", type=Path, default=None)

    p_ver = sub.add_parser("verify", help="Verify release-manifest.json + .sig against Ed25519 public key")
    p_ver.add_argument("manifest", type=Path)
    p_ver.add_argument("--sig", type=Path, default=None)
    p_ver.add_argument("--pubkey", required=True, help="64-hex Ed25519 public key or .pub.json path")
    p_ver.add_argument("--artifacts-dir", type=Path, default=None, help="Optional directory to verify local artifact SHA-256")

    args = parser.parse_args(argv)
    if args.self_test:
        return run_self_test()

    if args.cmd == "keygen":
        priv, pub = cmd_keygen(args.key_id, args.publisher, args.out_dir, allow_native=True, allow_profiles=True)
        print(f"[KEYGEN] Private: {priv}")
        print(f"[KEYGEN] Public : {pub}")
        return 0

    if args.cmd == "build":
        m_path, s_path = build_release_manifest(
            version=args.version,
            version_code=args.version_code,
            channel=args.channel,
            notes=args.notes,
            requires_static_bridge_version=args.requires_static_bridge_version,
            base_url=args.base_url,
            android_build_dir=args.android_build_dir,
            ios_build_dir=args.ios_build_dir,
            bridge_dex=args.bridge_dex,
            profile_amods=args.profile_amod,
            mod_amods=args.amod,
            out_dir=args.out_dir,
            key_path=args.key,
            copy_artifacts=args.copy_artifacts,
        )
        print(f"[RELEASE] Manifest : {m_path}")
        print(f"[RELEASE] Signature: {s_path}")
        return 0

    if args.cmd == "sign":
        s_path = sign_existing_manifest(args.manifest, args.key, args.out_sig)
        print(f"[SIGN] Signature written: {s_path}")
        return 0

    if args.cmd == "verify":
        ok, errs = verify_release_manifest(args.manifest, args.pubkey, args.sig, args.artifacts_dir)
        if not ok:
            for e in errs:
                print(f"[FAIL] {e}", file=sys.stderr)
            return 1
        print(f"[PASS] Verified {args.manifest}")
        return 0

    parser.print_help()
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
