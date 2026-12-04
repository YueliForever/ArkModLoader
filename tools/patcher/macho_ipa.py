#!/usr/bin/env python3
"""
Pure-Python Mach-O 64-bit ARM64 & iOS IPA Verifier / Injector for ArkModLoader.

Provides zero-dependency cross-platform support (Windows, Linux, macOS) for:
  - Verifying iOS ARM64 Mach-O `.dylib` loader and standalone first-party extensions
    (`MH_MAGIC_64`, `CPU_TYPE_ARM64`, `MH_DYLIB`, `LC_BUILD_VERSION` iOS, `@rpath/`
    `LC_ID_DYLIB`, strict exported symbol hygiene, zero `libark*` link dependencies).
  - Inspecting `.ipa` bundles (Bundle ID, version, `UIFileSharingEnabled`, main binary
    `LC_UUID`, FairPlay `cryptid`, `LC_RPATH`, `LC_LOAD_DYLIB`, `Frameworks/*.dylib`).
  - Injecting `LC_LOAD_DYLIB` (`@rpath/libarkloader.dylib`) into decrypted ARM64 Mach-O
    executables, stripping stale `LC_CODE_SIGNATURE` / `_CodeSignature/` / `SC_Info/`,
    bundling `libarkloader.dylib` + `libark_*_ext.dylib` into `Frameworks/`, and emitting
    a clean unsigned `.ipa` ready for AltStore / SideStore / Sideloadly / Feather / TrollStore.
"""

from __future__ import annotations

import json
import plistlib
import re
import shutil
import struct
import sys
import tempfile
import zipfile
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple

DEFAULT_AML_BUNDLE_ID = "gem.arc.aml"
IPA_BUNDLED_PROFILES_SUBDIR = "Frameworks/ark_profiles"
FIRST_PARTY_EXTENSION_DYLIBS = frozenset(
    f"libark_{name}_ext.dylib"
    for name in ("live_art", "world", "partners", "story", "modes", "replay", "diagnostics", "updater")
)
_BUNDLE_ID_RE = re.compile(r"^[A-Za-z][A-Za-z0-9_-]*(?:\.[A-Za-z0-9_-]+)+$")


def is_monolithic_loader_dir(loader_dylib: Path) -> bool:
    """Return True when only libarkloader.dylib is present (no sibling standalone first-party extension .dylibs)."""
    parent = loader_dylib.parent
    return not any((parent / name).is_file() for name in FIRST_PARTY_EXTENSION_DYLIBS)


def is_valid_ios_bundle_id(bundle_id: str) -> bool:
    return bool(bundle_id and len(bundle_id) <= 120 and _BUNDLE_ID_RE.fullmatch(bundle_id))


def has_low_segment(bundle_id: str) -> bool:
    return any("low" in seg.lower() for seg in bundle_id.split("."))


def has_aml_segment(bundle_id: str) -> bool:
    return any(seg.lower() in ("aml", "arkmodloader") or "aml" in seg.lower() for seg in bundle_id.split("."))


def derive_aml_bundle_id(orig_bundle_id: str) -> str:
    """Derive the default non-official AML iOS CFBundleIdentifier (`gem.arc.aml` / `gem.arc.aml.cn`)."""
    raw = (orig_bundle_id or "").strip()
    if not is_valid_ios_bundle_id(raw):
        return DEFAULT_AML_BUNDLE_ID
    if not has_low_segment(raw) and has_aml_segment(raw):
        return raw
    segs = raw.split(".")
    if segs[-1].lower() == "cn":
        return f"{DEFAULT_AML_BUNDLE_ID}.cn"
    return DEFAULT_AML_BUNDLE_ID


def validate_target_bundle_id(bundle_id: str, *, allow_official: bool = False) -> None:
    if not is_valid_ios_bundle_id(bundle_id):
        raise ValueError(f"Invalid iOS CFBundleIdentifier: {bundle_id!r}")
    if not allow_official and has_low_segment(bundle_id):
        raise ValueError(
            f"Refusing iOS bundle ID {bundle_id!r} containing 'low' segment (use --keep-bundle-id to opt out)"
        )

MH_MAGIC_64 = 0xFEEDFACF
CPU_TYPE_ARM64 = 0x0100000C
MH_EXECUTE = 0x2
MH_DYLIB = 0x6

LC_REQ_DYLD = 0x80000000
LC_SYMTAB = 0x2
LC_DYSYMTAB = 0xB
LC_LOAD_DYLIB = 0xC
LC_ID_DYLIB = 0xD
LC_LOAD_WEAK_DYLIB = 0x18 | LC_REQ_DYLD
LC_SEGMENT_64 = 0x19
LC_UUID = 0x1B
LC_RPATH = 0x1C | LC_REQ_DYLD
LC_CODE_SIGNATURE = 0x1D
LC_SEGMENT_SPLIT_INFO = 0x1E
LC_DYLD_INFO = 0x22
LC_DYLD_INFO_ONLY = 0x22 | LC_REQ_DYLD
LC_VERSION_MIN_IPHONEOS = 0x25
LC_FUNCTION_STARTS = 0x26
LC_DATA_IN_CODE = 0x29
LC_DYLIB_CODE_SIGN_DRS = 0x2B
LC_ENCRYPTION_INFO_64 = 0x2C
LC_BUILD_VERSION = 0x32
LC_DYLD_EXPORTS_TRIE = 0x33 | LC_REQ_DYLD
LC_DYLD_CHAINED_FIXUPS = 0x34 | LC_REQ_DYLD

PLATFORM_IOS = 2
PLATFORM_IOSSIMULATOR = 7

N_EXT = 0x01
N_TYPE = 0x0E
N_SECT = 0x0E

ARM64_PAGE_SIZE = 0x4000  # 16 KB (Apple iOS kernel page size)

# Section flags (Mach-O <mach-o/loader.h>)
S_REGULAR = 0x0
S_ATTR_PURE_INSTRUCTIONS = 0x80000000
S_ATTR_SOME_INSTRUCTIONS = 0x00000400

# AOT Static Bridge ABI constants (must match core/include/ark/core/ios_static_bridge.hpp)
ARK_STATIC_BRIDGE_MAGIC = 0x424B5241  # "ARKB" little-endian
ARK_STATIC_BRIDGE_VERSION = 1
ARK_STATIC_BRIDGE_HEADER_SIZE = 64
ARK_STATIC_INLINE_ENTRY_SIZE = 24
ARK_STATIC_GATE_ENTRY_SIZE = 16
ARK_STATIC_IMM_ENTRY_SIZE = 16
ARK_STATIC_IMM_MOVZ_W = 1
ARK_STATIC_IMM_LDR_64 = 2

ARK_TEXT_SEGNAME = "__ARK_TEXT"
ARK_TEXT_SECTNAME = "__ark_stubs"
ARK_DATA_SEGNAME = "__ARK_DATA"
ARK_DATA_SECTNAME = "__ark_bridge"

# Exhaustive set of profile symbols hooked inline by ArkModLoader kernel modules
# and first-party extensions (keeps hot helper/allocator symbols uninstrumented).
STATIC_BRIDGE_INLINE_SYMBOLS: Tuple[str, ...] = (
    # Chart Pipeline (15)
    "ChartCompile::parse_ast",
    "ChartCompile::aff_parse",
    "ChartCompile::ast_destroy",
    "ChartCompile::chart_destroy",
    "ChartCompile::parse_statement",
    "ChartCompile::parse_note",
    "ChartCompile::parse_group",
    "ChartCompile::string_split",
    "ChartCompile::logic_factory",
    "ChartCompile::get_or_create_arc_group",
    "ChartCompile::render_factory",
    "ChartCompile::render_arctap_ctor",
    "ChartCompile::arc_mesh_init",
    "ChartCompile::arc_material",
    "ChartCompile::arctap_position",
    # Live Catalog (16)
    "Song::getAffPath",
    "Song::getJacketPath",
    "Song::getAudioPath",
    "Song::getDifficulty",
    "SongDifficulty::isUnlocked",
    "Song::isUnlocked",
    "UserData::isPackOwned",
    "UserData::isPackOwnedByPtr",
    "UserData::isSongOwned",
    "SongSelectionCell::onFavoriteClick",
    "SongSelectionCell::setSong",
    "SongListLayer::updateSongList",
    "SongListLayer::~SongListLayer",
    "Pack::imagePath",
    "SongDatabase::packSongs",
    "SongSelectScene::onPackClick",
    # Gameplay Module (6)
    "ScoreState::registerJudge",
    "ScoreState::registerMiss",
    "NoteBurstRenderer::emitJudgement",
    "NoteBurstRenderer::emitSustain",
    "AudioManager::playSfx",
    "RenderArcNote::clipMesh",
    # Gameplay Timing (3)
    "GameTimeline::updateClock",
    "GameScene::relaunch",
    "LogicChart::create",
    # Input Pipeline (4)
    "InputPipeline::touch_start",
    "InputPipeline::touch_move_active",
    "InputPipeline::continuous_update",
    "InputPipeline::arctap_hit_check",
    # Net Service (2)
    "cocos2d::network::HttpClient::processResponse",
    "cocos2d::network::HttpClient::send",
    # Online Sync Isolation (15; HttpClient::send shared above)
    "ScorePolicy::online_eligible",
    "ScorePolicy::normal_submit",
    "ScorePolicy::world_submit",
    "ScorePolicy::beyond_submit",
    "ScorePolicy::breached_submit",
    "ScorePolicy::parallel_submit",
    "ScorePolicy::linkplay_submit",
    "ScorePolicy::parallel_linkplay_submit",
    "ScorePolicy::cloud_scores",
    "ScorePolicy::cloud_clears",
    "ResultPanel::build_normal",
    "ResultPanel::build_alt1",
    "ResultPanel::build_alt2",
    "ResultPanel::build_alt3",
    "ResultPanel::build_alt4",
    # Storage / Settings Registry (1)
    "SettingsLayerTabContent::create",
    # Native Menu (4)
    "SettingsLayerV2::create",
    "SettingsLayerV2::addTabTitle",
    "SettingsLayerV2::appendPage",
    "PauseLayer::createOverlay",
    # UI Tree (1)
    "CSLoader::createNode",
    # Live Art Extension (1)
    "Cocos2dxAccelerometer::onSensorChanged",
)

STATIC_BRIDGE_IMM_DATA_RVAS: Tuple[Tuple[str, int], ...] = (
    ("NativeMenuOffsets.AutoCalAudioIdxWordRva", ARK_STATIC_IMM_MOVZ_W),
    ("NativeMenuOffsets.PerfVisualIdxWordRva", ARK_STATIC_IMM_MOVZ_W),
    ("NativeMenuOffsets.PerfVisualPagePtrWordRva", ARK_STATIC_IMM_LDR_64),
)


@dataclass
class StaticBridgeInfo:
    present: bool = False
    version: int = 0
    inline_count: int = 0
    gate_count: int = 0
    imm_count: int = 0
    text_vmaddr: int = 0
    text_vmsize: int = 0
    data_vmaddr: int = 0
    data_vmsize: int = 0
    target_uuid: str = ""


@dataclass
class MachOInfo:
    cputype: int
    cpusubtype: int
    filetype: int
    ncmds: int
    sizeofcmds: int
    flags: int
    uuid: str = ""
    dylib_id: str = ""
    load_dylibs: List[str] = field(default_factory=list)
    rpaths: List[str] = field(default_factory=list)
    exports: List[str] = field(default_factory=list)
    cryptid: int = 0
    has_encryption_info: bool = False
    has_code_signature: bool = False
    code_sig_off: int = 0
    code_sig_size: int = 0
    build_platform: Optional[int] = None
    minos: str = ""
    sdk: str = ""
    min_section_fileoff: int = 0
    header_free_bytes: int = 0
    segments: Dict[str, Tuple[int, int, int, int]] = field(default_factory=dict)
    static_bridge: StaticBridgeInfo = field(default_factory=StaticBridgeInfo)


def is_macho64_bytes(data: bytes) -> bool:
    return len(data) >= 32 and struct.unpack_from("<I", data, 0)[0] == MH_MAGIC_64


def is_macho64_file(path: Path) -> bool:
    try:
        with path.open("rb") as fp:
            hdr = fp.read(4)
        return len(hdr) == 4 and struct.unpack("<I", hdr)[0] == MH_MAGIC_64
    except OSError:
        return False


def _fmt_packed_version(v: int) -> str:
    major = (v >> 16) & 0xFFFF
    minor = (v >> 8) & 0xFF
    patch = v & 0xFF
    return f"{major}.{minor}.{patch}"


def _read_cstr(blob: bytes, offset: int) -> str:
    if offset < 0 or offset >= len(blob):
        return ""
    end = blob.find(b"\x00", offset)
    if end < 0:
        end = len(blob)
    return blob[offset:end].decode("utf-8", errors="replace")


def inspect_macho(data: bytes) -> MachOInfo:
    if len(data) < 32:
        raise ValueError("File too small to be a 64-bit Mach-O binary")
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, _reserved = struct.unpack_from(
        "<IIIIIIII", data, 0
    )
    if magic != MH_MAGIC_64:
        raise ValueError(f"Unsupported Mach-O magic: 0x{magic:08x} (expected thin 64-bit MH_MAGIC_64)")
    if 32 + sizeofcmds > len(data):
        raise ValueError("Mach-O load commands exceed file length")

    info = MachOInfo(
        cputype=cputype,
        cpusubtype=cpusubtype,
        filetype=filetype,
        ncmds=ncmds,
        sizeofcmds=sizeofcmds,
        flags=flags,
    )

    symtab_info: Optional[Tuple[int, int, int, int]] = None
    min_sect_off = len(data)

    pos = 32
    end_cmds = 32 + sizeofcmds
    for _ in range(ncmds):
        if pos + 8 > end_cmds:
            raise ValueError("Truncated Mach-O load command")
        cmd, cmdsize = struct.unpack_from("<II", data, pos)
        if cmdsize < 8 or pos + cmdsize > end_cmds:
            raise ValueError(f"Invalid Mach-O load command size {cmdsize} at offset 0x{pos:x}")

        if cmd == LC_SEGMENT_64 and cmdsize >= 72:
            segname = data[pos + 8 : pos + 24].split(b"\x00", 1)[0].decode("ascii", errors="replace")
            vmaddr, vmsize, fileoff, filesize, _maxprot, _initprot, nsects, _segflags = struct.unpack_from(
                "<QQQQIIII", data, pos + 24
            )
            info.segments[segname] = (vmaddr, vmsize, fileoff, filesize)
            spos = pos + 72
            for _s in range(nsects):
                if spos + 80 > pos + cmdsize:
                    break
                _sectname = data[spos : spos + 16]
                _sseg = data[spos + 16 : spos + 32]
                _addr, ssize, soff = struct.unpack_from("<QQI", data, spos + 32)
                if soff > 0 and ssize > 0 and soff < min_sect_off:
                    min_sect_off = soff
                spos += 80
        elif cmd == LC_UUID and cmdsize >= 24:
            info.uuid = data[pos + 8 : pos + 24].hex()
        elif cmd == LC_ID_DYLIB and cmdsize >= 24:
            name_off = struct.unpack_from("<I", data, pos + 8)[0]
            info.dylib_id = _read_cstr(data[pos : pos + cmdsize], name_off)
        elif cmd in (LC_LOAD_DYLIB, LC_LOAD_WEAK_DYLIB) and cmdsize >= 24:
            name_off = struct.unpack_from("<I", data, pos + 8)[0]
            info.load_dylibs.append(_read_cstr(data[pos : pos + cmdsize], name_off))
        elif cmd == LC_RPATH and cmdsize >= 12:
            path_off = struct.unpack_from("<I", data, pos + 8)[0]
            info.rpaths.append(_read_cstr(data[pos : pos + cmdsize], path_off))
        elif cmd == LC_ENCRYPTION_INFO_64 and cmdsize >= 24:
            _cryptoff, _cryptsize, cryptid = struct.unpack_from("<III", data, pos + 8)
            info.has_encryption_info = True
            info.cryptid = cryptid
        elif cmd == LC_CODE_SIGNATURE and cmdsize >= 16:
            sig_off, sig_sz = struct.unpack_from("<II", data, pos + 8)
            info.has_code_signature = True
            info.code_sig_off = sig_off
            info.code_sig_size = sig_sz
        elif cmd == LC_BUILD_VERSION and cmdsize >= 24:
            platform, minos, sdk, _ntools = struct.unpack_from("<IIII", data, pos + 8)
            info.build_platform = platform
            info.minos = _fmt_packed_version(minos)
            info.sdk = _fmt_packed_version(sdk)
        elif cmd == LC_VERSION_MIN_IPHONEOS and cmdsize >= 16:
            version, sdk = struct.unpack_from("<II", data, pos + 8)
            info.build_platform = PLATFORM_IOS
            info.minos = _fmt_packed_version(version)
            info.sdk = _fmt_packed_version(sdk)
        elif cmd == LC_SYMTAB and cmdsize >= 24:
            symtab_info = struct.unpack_from("<IIII", data, pos + 8)

        pos += cmdsize

    info.min_section_fileoff = min_sect_off if min_sect_off < len(data) else 0
    if info.min_section_fileoff > (32 + sizeofcmds):
        info.header_free_bytes = info.min_section_fileoff - (32 + sizeofcmds)

    if symtab_info is not None:
        symoff, nsyms, stroff, strsize = symtab_info
        if symoff + nsyms * 16 <= len(data) and stroff + strsize <= len(data):
            strtab = data[stroff : stroff + strsize]
            seen = set()
            for idx in range(nsyms):
                n_strx, n_type, _n_sect, _n_desc, _n_value = struct.unpack_from("<IBBHQ", data, symoff + idx * 16)
                if (n_type & 0xE0) != 0:
                    continue  # skip STAB debug entries
                if (n_type & N_EXT) and (n_type & N_TYPE) == N_SECT:
                    name = _read_cstr(strtab, n_strx)
                    if name and name not in seen:
                        seen.add(name)
                        info.exports.append(name)

    if ARK_DATA_SEGNAME in info.segments and ARK_TEXT_SEGNAME in info.segments:
        t_vm, t_vmsz, _t_fo, _t_fsz = info.segments[ARK_TEXT_SEGNAME]
        d_vm, d_vmsz, d_fo, d_fsz = info.segments[ARK_DATA_SEGNAME]
        if d_fsz >= ARK_STATIC_BRIDGE_HEADER_SIZE and d_fo + ARK_STATIC_BRIDGE_HEADER_SIZE <= len(data):
            (
                magic_b,
                ver_b,
                hdr_sz,
                _flags_b,
                _in_off,
                in_cnt,
                _g_off,
                g_cnt,
                _im_off,
                im_cnt,
                _text_rva,
                _text_sz,
            ) = struct.unpack_from("<12I", data, d_fo)
            if magic_b == ARK_STATIC_BRIDGE_MAGIC and hdr_sz >= ARK_STATIC_BRIDGE_HEADER_SIZE:
                info.static_bridge = StaticBridgeInfo(
                    present=True,
                    version=ver_b,
                    inline_count=in_cnt,
                    gate_count=g_cnt,
                    imm_count=im_cnt,
                    text_vmaddr=t_vm,
                    text_vmsize=t_vmsz,
                    data_vmaddr=d_vm,
                    data_vmsize=d_vmsz,
                    target_uuid=data[d_fo + 48 : d_fo + 64].hex(),
                )

    return info


def verify_loader_macho(loader_dylib: Path, verbose: bool = True) -> bool:
    if not loader_dylib.is_file():
        print(f"[ERROR] Loader .dylib not found: {loader_dylib}", file=sys.stderr)
        return False
    info = inspect_macho(loader_dylib.read_bytes())
    is_arm64 = info.cputype == CPU_TYPE_ARM64 and info.filetype == MH_DYLIB
    is_ios = info.build_platform == PLATFORM_IOS
    expected_id = f"@rpath/{loader_dylib.name}"
    id_ok = info.dylib_id == expected_id
    exports_set = set(info.exports)
    has_api = "_ark_get_host_api" in exports_set
    clean_exports = exports_set == {"_ark_get_host_api"}

    if verbose:
        print(f"=== Verify iOS Loader: {loader_dylib} ({loader_dylib.stat().st_size:,} B) ===")
        print(f"  Mach-O ARM64 DYLIB : {'OK' if is_arm64 else 'FAIL'}")
        print(f"  iOS Platform       : {'OK' if is_ios else 'FAIL'} (platform={info.build_platform}, minos={info.minos}, sdk={info.sdk})")
        print(f"  LC_ID_DYLIB        : {info.dylib_id!r} ({'OK' if id_ok else 'FAIL'})")
        print(f"  Exported Symbols   : {sorted(info.exports)} ({'CLEAN' if clean_exports else 'FAIL'})")

    return is_arm64 and is_ios and id_ok and has_api and clean_exports


def verify_extension_macho(ext_dylib: Path, verbose: bool = True) -> bool:
    if not ext_dylib.is_file():
        print(f"[ERROR] Extension .dylib not found: {ext_dylib}", file=sys.stderr)
        return False
    info = inspect_macho(ext_dylib.read_bytes())
    is_arm64 = info.cputype == CPU_TYPE_ARM64 and info.filetype == MH_DYLIB
    is_ios = info.build_platform == PLATFORM_IOS
    expected_id = f"@rpath/{ext_dylib.name}"
    id_ok = info.dylib_id == expected_id

    expected_exports = {"_ark_mod_min_api_version", "_ark_mod_init", "_ark_mod_shutdown"}
    clean_exports = set(info.exports) == expected_exports
    no_ark_link = not any(Path(lib).name.startswith("libark") for lib in info.load_dylibs)

    if verbose:
        print(f"=== Verify iOS Extension: {ext_dylib} ({ext_dylib.stat().st_size:,} B) ===")
        print(f"  Mach-O ARM64 DYLIB : {'OK' if is_arm64 else 'FAIL'}")
        print(f"  iOS Platform       : {'OK' if is_ios else 'FAIL'} (platform={info.build_platform}, minos={info.minos}, sdk={info.sdk})")
        print(f"  LC_ID_DYLIB        : {info.dylib_id!r} ({'OK' if id_ok else 'FAIL'})")
        print(f"  Exported Symbols   : {sorted(info.exports)} ({'OK' if clean_exports else 'FAIL'})")
        print(f"  LC_LOAD_DYLIB Clean: {'OK' if no_ark_link else 'FAIL'} ({info.load_dylibs})")

    return is_arm64 and is_ios and id_ok and clean_exports and no_ark_link


def _align8(n: int) -> int:
    return (n + 7) & ~7


def _align_up(n: int, align: int) -> int:
    return (n + align - 1) & ~(align - 1)


def _build_lc_load_dylib(dylib_path: str) -> bytes:
    raw = dylib_path.encode("utf-8") + b"\x00"
    cmdsize = _align8(24 + len(raw))
    pad = b"\x00" * (cmdsize - 24 - len(raw))
    # cmd, cmdsize, name.offset=24, timestamp=2, current_version=1.0.0, compat_version=1.0.0
    return struct.pack("<IIIIII", LC_LOAD_DYLIB, cmdsize, 24, 2, 0x00010000, 0x00010000) + raw + pad


def _build_lc_rpath(rpath: str) -> bytes:
    raw = rpath.encode("utf-8") + b"\x00"
    cmdsize = _align8(12 + len(raw))
    pad = b"\x00" * (cmdsize - 12 - len(raw))
    return struct.pack("<III", LC_RPATH, cmdsize, 12) + raw + pad


def _build_lc_segment_64_single_sect(
    segname: str,
    sectname: str,
    *,
    vmaddr: int,
    vmsize: int,
    fileoff: int,
    filesize: int,
    sect_size: int,
    maxprot: int,
    initprot: int,
    sect_align_log2: int,
    sect_flags: int,
) -> bytes:
    seg_b = segname.encode("ascii")[:16].ljust(16, b"\x00")
    sect_b = sectname.encode("ascii")[:16].ljust(16, b"\x00")
    cmdsize = 72 + 80
    seg_hdr = struct.pack(
        "<II16sQQQQIIII",
        LC_SEGMENT_64,
        cmdsize,
        seg_b,
        vmaddr,
        vmsize,
        fileoff,
        filesize,
        maxprot,
        initprot,
        1,  # nsects
        0,  # flags
    )
    sect_hdr = struct.pack(
        "<16s16sQQIIIIIIII",
        sect_b,
        seg_b,
        vmaddr,
        sect_size,
        fileoff,
        sect_align_log2,
        0,  # reloff
        0,  # nreloc
        sect_flags,
        0,  # reserved1
        0,  # reserved2
        0,  # reserved3
    )
    return seg_hdr + sect_hdr


# ---------------------------------------------------------------------------
# ARM64 instruction encoder & single-instruction relocator for AOT Static Bridge
# ---------------------------------------------------------------------------

_ARM64_NOP = 0xD503201F
_ARM64_STP_X16_X17_PRE = 0xA9BF47F0   # stp x16, x17, [sp, #-16]!
_ARM64_LDP_X16_X17_POST = 0xA8C147F0  # ldp x16, x17, [sp], #16


def _sext(val: int, bits: int) -> int:
    sign = 1 << (bits - 1)
    return (val & (sign - 1)) - (val & sign)


def _arm64_b(pc: int, target: int) -> int:
    diff = target - pc
    if (diff & 3) != 0 or diff < -(1 << 27) or diff >= (1 << 27):
        raise ValueError(f"ARM64 B target out of +-128MiB range: pc=0x{pc:x} target=0x{target:x}")
    return 0x14000000 | ((diff >> 2) & 0x03FFFFFF)


def _arm64_bl(pc: int, target: int) -> int:
    diff = target - pc
    if (diff & 3) != 0 or diff < -(1 << 27) or diff >= (1 << 27):
        raise ValueError(f"ARM64 BL target out of +-128MiB range: pc=0x{pc:x} target=0x{target:x}")
    return 0x94000000 | ((diff >> 2) & 0x03FFFFFF)


def _arm64_adrp(pc: int, target: int, rd: int) -> int:
    page_diff = ((target & ~0xFFF) - (pc & ~0xFFF)) >> 12
    if page_diff < -(1 << 20) or page_diff >= (1 << 20):
        raise ValueError(f"ARM64 ADRP target out of +-4GiB range: pc=0x{pc:x} target=0x{target:x}")
    imm21 = page_diff & 0x1FFFFF
    immlo = imm21 & 0x3
    immhi = (imm21 >> 2) & 0x7FFFF
    return 0x90000000 | (immlo << 29) | (immhi << 5) | (rd & 0x1F)


def _arm64_add_imm64(rd: int, rn: int, imm12: int) -> int:
    if not (0 <= imm12 <= 0xFFF):
        raise ValueError(f"ARM64 ADD imm12 out of range: {imm12}")
    return 0x91000000 | (imm12 << 10) | ((rn & 0x1F) << 5) | (rd & 0x1F)


def _arm64_add_reg32(rd: int, rn: int, rm: int) -> int:
    return 0x0B000000 | ((rm & 0x1F) << 16) | ((rn & 0x1F) << 5) | (rd & 0x1F)


def _arm64_add_reg64(rd: int, rn: int, rm: int) -> int:
    return 0x8B000000 | ((rm & 0x1F) << 16) | ((rn & 0x1F) << 5) | (rd & 0x1F)


def _arm64_movz_w(rd: int, imm16: int) -> int:
    return 0x52800000 | ((imm16 & 0xFFFF) << 5) | (rd & 0x1F)


def _arm64_movz_x(rd: int, imm16: int) -> int:
    return 0xD2800000 | ((imm16 & 0xFFFF) << 5) | (rd & 0x1F)


def _arm64_ldr_uimm64(rt: int, rn: int, byte_off: int) -> int:
    if (byte_off & 7) != 0 or not (0 <= byte_off < 32768):
        raise ValueError(f"ARM64 LDR64 unsigned offset invalid: {byte_off}")
    return 0xF9400000 | ((byte_off >> 3) << 10) | ((rn & 0x1F) << 5) | (rt & 0x1F)


def _arm64_ldr_uimm32(rt: int, rn: int, byte_off: int) -> int:
    if (byte_off & 3) != 0 or not (0 <= byte_off < 16384):
        raise ValueError(f"ARM64 LDR32 unsigned offset invalid: {byte_off}")
    return 0xB9400000 | ((byte_off >> 2) << 10) | ((rn & 0x1F) << 5) | (rt & 0x1F)


def _arm64_ldrsw_uimm(rt: int, rn: int, byte_off: int) -> int:
    if (byte_off & 3) != 0 or not (0 <= byte_off < 16384):
        raise ValueError(f"ARM64 LDRSW unsigned offset invalid: {byte_off}")
    return 0xB9800000 | ((byte_off >> 2) << 10) | ((rn & 0x1F) << 5) | (rt & 0x1F)


def _arm64_ldr_reg64_lsl3(rt: int, rn: int, rm: int) -> int:
    return 0xF8607800 | ((rm & 0x1F) << 16) | ((rn & 0x1F) << 5) | (rt & 0x1F)


def _arm64_cbz(rt: int, *, is64: bool, is_nz: bool, rel_bytes: int) -> int:
    if (rel_bytes & 3) != 0 or rel_bytes < -(1 << 20) or rel_bytes >= (1 << 20):
        raise ValueError(f"ARM64 CBZ/CBNZ offset out of range: {rel_bytes}")
    op = (0xB4000000 if is64 else 0x34000000) | (0x01000000 if is_nz else 0)
    return op | (((rel_bytes >> 2) & 0x7FFFF) << 5) | (rt & 0x1F)


def _arm64_br(rn: int) -> int:
    return 0xD61F0000 | ((rn & 0x1F) << 5)


def relocate_arm64_insn(orig_word: int, orig_pc: int, stub_pc: int) -> List[int]:
    """
    Relocates a single 32-bit ARM64 instruction originally located at `orig_pc` so that it
    executes equivalently from `stub_pc`, followed by `B (orig_pc + 4)` whenever execution
    can fall through. Preserves all GP registers and NZCV condition flags.
    """
    if orig_word == _ARM64_NOP:
        return [_arm64_b(stub_pc, orig_pc + 4)]

    # Unconditional B
    if (orig_word & 0xFC000000) == 0x14000000:
        target = orig_pc + (_sext(orig_word & 0x03FFFFFF, 26) << 2)
        return [_arm64_b(stub_pc, target)]

    # Call BL
    if (orig_word & 0xFC000000) == 0x94000000:
        target = orig_pc + (_sext(orig_word & 0x03FFFFFF, 26) << 2)
        return [_arm64_bl(stub_pc, target), _arm64_b(stub_pc + 4, orig_pc + 4)]

    # ADRP Xd, #page
    if (orig_word & 0x9F000000) == 0x90000000:
        rd = orig_word & 0x1F
        imm21 = _sext((((orig_word >> 5) & 0x7FFFF) << 2) | ((orig_word >> 29) & 0x3), 21)
        target_page = (orig_pc & ~0xFFF) + (imm21 << 12)
        return [_arm64_adrp(stub_pc, target_page, rd), _arm64_b(stub_pc + 4, orig_pc + 4)]

    # ADR Xd, #offset -> ADRP + ADD
    if (orig_word & 0x9F000000) == 0x10000000:
        rd = orig_word & 0x1F
        imm21 = _sext((((orig_word >> 5) & 0x7FFFF) << 2) | ((orig_word >> 29) & 0x3), 21)
        target = orig_pc + imm21
        return [
            _arm64_adrp(stub_pc, target, rd),
            _arm64_add_imm64(rd, rd, target & 0xFFF),
            _arm64_b(stub_pc + 8, orig_pc + 4),
        ]

    # CBZ / CBNZ
    if (orig_word & 0x7E000000) == 0x34000000:
        target = orig_pc + (_sext((orig_word >> 5) & 0x7FFFF, 19) << 2)
        inv = ((orig_word ^ 0x01000000) & ~(0x7FFFF << 5)) | (2 << 5)
        return [inv, _arm64_b(stub_pc + 4, target), _arm64_b(stub_pc + 8, orig_pc + 4)]

    # TBZ / TBNZ
    if (orig_word & 0x7E000000) == 0x36000000:
        target = orig_pc + (_sext((orig_word >> 5) & 0x3FFF, 14) << 2)
        inv = ((orig_word ^ 0x01000000) & ~(0x3FFF << 5)) | (2 << 5)
        return [inv, _arm64_b(stub_pc + 4, target), _arm64_b(stub_pc + 8, orig_pc + 4)]

    # B.cond
    if (orig_word & 0xFF000010) == 0x54000000:
        cond = orig_word & 0xF
        target = orig_pc + (_sext((orig_word >> 5) & 0x7FFFF, 19) << 2)
        if cond in (0xE, 0xF):
            return [_arm64_b(stub_pc, target)]
        inv = (orig_word & ~((0x7FFFF << 5) | 0xF)) | (2 << 5) | (cond ^ 1)
        return [inv, _arm64_b(stub_pc + 4, target), _arm64_b(stub_pc + 8, orig_pc + 4)]

    # LDR (literal) - GPR only
    if (orig_word & 0x3B000000) == 0x18000000:
        is_fp = bool((orig_word >> 26) & 1)
        opc = (orig_word >> 30) & 3
        if is_fp or opc == 3:
            raise ValueError(f"Unsupported FP/PRFM literal load at 0x{orig_pc:x}: 0x{orig_word:08x}")
        rt = orig_word & 0x1F
        target = orig_pc + (_sext((orig_word >> 5) & 0x7FFFF, 19) << 2)
        ldr0 = (
            _arm64_ldr_uimm32(rt, rt, 0)
            if opc == 0
            else (_arm64_ldr_uimm64(rt, rt, 0) if opc == 1 else _arm64_ldrsw_uimm(rt, rt, 0))
        )
        return [
            _arm64_adrp(stub_pc, target, rt),
            _arm64_add_imm64(rt, rt, target & 0xFFF),
            ldr0,
            _arm64_b(stub_pc + 12, orig_pc + 4),
        ]

    # Non-PC-relative instruction: copy verbatim + branch back to orig_pc + 4
    return [orig_word, _arm64_b(stub_pc + 4, orig_pc + 4)]


@dataclass
class StaticInlineSpec:
    name: str
    target_rva: int
    expected_bytes: Optional[bytes] = None


@dataclass
class StaticGateSpec:
    name: str
    target_rva: int
    expected_word: int
    replacement_word: int


@dataclass
class StaticImmSpec:
    name: str
    target_rva: int
    kind: int  # ARK_STATIC_IMM_MOVZ_W or ARK_STATIC_IMM_LDR_64


@dataclass
class StaticBridgePlan:
    profile_id: str
    expected_uuid: str
    inline_targets: List[StaticInlineSpec] = field(default_factory=list)
    gate_targets: List[StaticGateSpec] = field(default_factory=list)
    imm_targets: List[StaticImmSpec] = field(default_factory=list)


def load_static_bridge_plan_from_profile_dict(
    prof: Dict[str, Any],
    *,
    label: str = "<memory>",
    inline_symbols: Sequence[str] = STATIC_BRIDGE_INLINE_SYMBOLS,
) -> StaticBridgePlan:
    if not str(prof.get("platform", "")).startswith("ios"):
        raise ValueError(f"Profile {label} is not an iOS profile (platform={prof.get('platform')!r})")

    symbols = prof.get("symbols", {})
    code_patches = prof.get("code_patches", {})
    data_rvas = prof.get("data_rvas", {})

    plan = StaticBridgePlan(
        profile_id=str(prof.get("profile_id", label)),
        expected_uuid=str(prof.get("build_id", "")).lower(),
    )

    seen_rvas: Dict[int, str] = {}

    # 1. Code-patch gates (added first so we guarantee zero overlap with inline entries)
    for patch_name, patch_cfg in sorted(code_patches.items()):
        if not isinstance(patch_cfg, dict) or patch_cfg.get("disabled"):
            continue
        for idx, site in enumerate(patch_cfg.get("sites", [])):
            sym_name = site.get("symbol", "")
            sym_cfg = symbols.get(sym_name)
            if not sym_cfg or sym_cfg.get("disabled"):
                continue
            rva = int(sym_cfg["rva"], 16) + int(site.get("word_offset", 0))
            exp_word = int(site["expected_word"], 16)
            rep_word = int(site["replacement_word"], 16)
            if rva in seen_rvas:
                raise ValueError(f"Static bridge RVA collision at 0x{rva:x}: {patch_name} vs {seen_rvas[rva]}")
            seen_rvas[rva] = f"gate:{patch_name}[{idx}]"
            plan.gate_targets.append(StaticGateSpec(f"{patch_name}[{idx}]", rva, exp_word, rep_word))

    # 2. Dynamic immediate relocation words (NativeMenuService)
    for key, imm_kind in STATIC_BRIDGE_IMM_DATA_RVAS:
        raw_rva = data_rvas.get(key)
        if not raw_rva:
            continue
        rva = int(raw_rva, 16) if isinstance(raw_rva, str) else int(raw_rva)
        if rva == 0:
            continue
        if rva in seen_rvas:
            raise ValueError(f"Static bridge RVA collision at 0x{rva:x}: {key} vs {seen_rvas[rva]}")
        seen_rvas[rva] = f"imm:{key}"
        plan.imm_targets.append(StaticImmSpec(key, rva, imm_kind))

    # 3. Inline-hookable functions
    for sym_name in inline_symbols:
        sym_cfg = symbols.get(sym_name)
        if not sym_cfg or sym_cfg.get("disabled"):
            continue
        rva = int(sym_cfg["rva"], 16)
        if rva == 0:
            continue
        if rva in seen_rvas:
            # Duplicate alias pointing to the same function RVA is safely deduplicated
            if seen_rvas[rva].startswith("inline:"):
                continue
            raise ValueError(f"Static bridge RVA collision at 0x{rva:x}: {sym_name} vs {seen_rvas[rva]}")
        exp_hex = sym_cfg.get("bytes", "")
        exp_bytes = bytes.fromhex(exp_hex) if exp_hex else None
        seen_rvas[rva] = f"inline:{sym_name}"
        plan.inline_targets.append(StaticInlineSpec(sym_name, rva, exp_bytes))

    # Sort deterministically by RVA so binary search tables are canonical
    plan.inline_targets.sort(key=lambda s: s.target_rva)
    plan.gate_targets.sort(key=lambda s: s.target_rva)
    plan.imm_targets.sort(key=lambda s: s.target_rva)
    return plan


def load_static_bridge_plan_from_profile(
    profile_path: Path,
    inline_symbols: Sequence[str] = STATIC_BRIDGE_INLINE_SYMBOLS,
) -> StaticBridgePlan:
    prof = json.loads(profile_path.read_text(encoding="utf-8"))
    return load_static_bridge_plan_from_profile_dict(
        prof,
        label=profile_path.stem,
        inline_symbols=inline_symbols,
    )


def _auto_adapt_ios_macho(
    macho_bytes: bytes,
    *,
    exec_name: str = "Arc-mobile",
    game_version: str = "",
    base_profile_path: Optional[Path] = None,
    base_binary_path: Optional[Path] = None,
    profiles_dir: Optional[Path] = None,
) -> Any:
    """Invoke tools/upgrade_game_version.py's in-memory auto-adapt engine on a decrypted Mach-O."""
    tools_dir = str(Path(__file__).resolve().parents[1])
    if tools_dir not in sys.path:
        sys.path.insert(0, tools_dir)
    import upgrade_game_version

    with tempfile.TemporaryDirectory(prefix="ark_ios_adapt_") as tmp_str:
        target_bin = Path(tmp_str) / (exec_name or "Arc-mobile")
        target_bin.write_bytes(macho_bytes)
        return upgrade_game_version.auto_adapt_binary(
            target_bin,
            base_profile_path=base_profile_path,
            old_binary=base_binary_path,
            profiles_dir=profiles_dir,
            game_version=game_version,
            use_function_evidence=True,
            check_exact_match=False,
        )


def find_ios_profile_for_uuid(uuid_hex: str, profiles_dir: Optional[Path] = None) -> Optional[Path]:
    if not uuid_hex:
        return None
    target = uuid_hex.lower()
    if profiles_dir is None:
        profiles_dir = Path(__file__).resolve().parents[2] / "bindings" / "profiles"
    if not profiles_dir.is_dir():
        return None
    for p in sorted(profiles_dir.glob("*.profile.json")):
        try:
            prof = json.loads(p.read_text(encoding="utf-8"))
        except Exception:
            continue
        if str(prof.get("platform", "")).startswith("ios") and str(prof.get("build_id", "")).lower() == target:
            return p
    return None


def _emit_inline_dispatch_stub(
    stub_vm: int,
    slot_vm: int,
    orig_word: int,
    target_vm: int,
) -> Tuple[List[int], int]:
    """
    Emits a zero-clobber race-free indirect inline dispatch stub + orig_trampoline.
    Returns (instruction_words, trampoline_vmaddr).
    """
    words = [
        _arm64_adrp(stub_vm + 0, slot_vm, 16),
        _arm64_ldr_uimm64(16, 16, slot_vm & 0xFFF),
        _arm64_cbz(16, is64=True, is_nz=False, rel_bytes=16),
        _arm64_ldr_uimm64(16, 16, 0),
        _arm64_cbz(16, is64=True, is_nz=False, rel_bytes=8),
        _arm64_br(16),
    ]
    tramp_vm = stub_vm + len(words) * 4
    words.extend(relocate_arm64_insn(orig_word, target_vm, tramp_vm))
    return words, tramp_vm


def _emit_gate_stub(
    stub_vm: int,
    flag_vm: int,
    orig_word: int,
    repl_word: int,
    target_vm: int,
) -> List[int]:
    """
    Emits a register- & NZCV-preserving gate stub toggling between relocated orig_word
    and relocated repl_word based on uint32_t flag at `flag_vm`.
    """
    orig_reloc = relocate_arm64_insn(orig_word, target_vm, stub_vm + 20)
    active_pc = stub_vm + 20 + len(orig_reloc) * 4
    repl_reloc = relocate_arm64_insn(repl_word, target_vm, active_pc + 4)
    words = [
        _ARM64_STP_X16_X17_PRE,
        _arm64_adrp(stub_vm + 4, flag_vm, 16),
        _arm64_ldr_uimm32(17, 16, flag_vm & 0xFFF),
        _arm64_cbz(17, is64=False, is_nz=True, rel_bytes=active_pc - (stub_vm + 12)),
        _ARM64_LDP_X16_X17_POST,
        *orig_reloc,
        _ARM64_LDP_X16_X17_POST,
        *repl_reloc,
    ]
    return words


def _emit_imm_stub(
    stub_vm: int,
    delta_vm: int,
    base_word: int,
    kind: int,
    target_vm: int,
) -> List[int]:
    """
    Emits a register- & NZCV-preserving dynamic immediate stub computing base_imm + delta
    from int32_t delta at `delta_vm`.
    """
    if kind == ARK_STATIC_IMM_MOVZ_W:
        if (base_word & 0xFFE00000) != 0x52800000:
            raise ValueError(f"Expected MOVZ Wd, #imm16 at 0x{target_vm:x}, got 0x{base_word:08x}")
        rd = base_word & 0x1F
        base_imm = (base_word >> 5) & 0xFFFF
        if rd in (16, 17, 31):
            raise ValueError(f"Unsupported MOVZ destination register w{rd} at 0x{target_vm:x}")
        return [
            _ARM64_STP_X16_X17_PRE,
            _arm64_adrp(stub_vm + 4, delta_vm, 16),
            _arm64_ldr_uimm32(17, 16, delta_vm & 0xFFF),
            _arm64_movz_w(16, base_imm),
            _arm64_add_reg32(rd, 16, 17),
            _ARM64_LDP_X16_X17_POST,
            _arm64_b(stub_vm + 24, target_vm + 4),
        ]
    if kind == ARK_STATIC_IMM_LDR_64:
        if (base_word & 0xFFC00000) != 0xF9400000:
            raise ValueError(f"Expected LDR Xd, [Xn, #imm12*8] at 0x{target_vm:x}, got 0x{base_word:08x}")
        rd = base_word & 0x1F
        rn = (base_word >> 5) & 0x1F
        base_imm = (base_word >> 10) & 0xFFF
        if rd in (16, 17, 31) or rn in (16, 17, 31):
            raise ValueError(f"Unsupported LDR64 registers rd=x{rd}, rn=x{rn} at 0x{target_vm:x}")
        return [
            _ARM64_STP_X16_X17_PRE,
            _arm64_adrp(stub_vm + 4, delta_vm, 16),
            _arm64_ldrsw_uimm(17, 16, delta_vm & 0xFFF),
            _arm64_movz_x(16, base_imm),
            _arm64_add_reg64(16, 16, 17),
            _arm64_ldr_reg64_lsl3(rd, rn, 16),
            _ARM64_LDP_X16_X17_POST,
            _arm64_b(stub_vm + 28, target_vm + 4),
        ]
    raise ValueError(f"Unknown StaticImmKind={kind} at 0x{target_vm:x}")


def _shift_linkedit_load_command(cmd: int, blob: bytes, old_le_fo: int, delta: int) -> bytes:
    """Shifts every file offset inside a load command that points into __LINKEDIT (>= old_le_fo)."""
    mut = bytearray(blob)
    if cmd in (LC_DYLD_INFO, LC_DYLD_INFO_ONLY) and len(mut) >= 48:
        for field_off in (8, 16, 24, 32, 40):
            val = struct.unpack_from("<I", mut, field_off)[0]
            if val >= old_le_fo and val != 0:
                struct.pack_into("<I", mut, field_off, val + delta)
    elif cmd == LC_SYMTAB and len(mut) >= 24:
        for field_off in (8, 16):  # symoff, stroff
            val = struct.unpack_from("<I", mut, field_off)[0]
            if val >= old_le_fo and val != 0:
                struct.pack_into("<I", mut, field_off, val + delta)
    elif cmd == LC_DYSYMTAB and len(mut) >= 80:
        # tocoff(+32), modtaboff(+40), extrefsymoff(+48), indirectsymoff(+56), extreloff(+64), locreloff(+72)
        for field_off in (32, 40, 48, 56, 64, 72):
            val = struct.unpack_from("<I", mut, field_off)[0]
            if val >= old_le_fo and val != 0:
                struct.pack_into("<I", mut, field_off, val + delta)
    elif cmd in (
        LC_FUNCTION_STARTS,
        LC_DATA_IN_CODE,
        LC_SEGMENT_SPLIT_INFO,
        LC_DYLIB_CODE_SIGN_DRS,
        LC_DYLD_EXPORTS_TRIE,
        LC_DYLD_CHAINED_FIXUPS,
    ) and len(mut) >= 16:
        val = struct.unpack_from("<I", mut, 8)[0]
        if val >= old_le_fo and val != 0:
            struct.pack_into("<I", mut, 8, val + delta)
    return bytes(mut)


def inject_static_bridge_into_macho(
    data: bytes,
    plan: StaticBridgePlan,
) -> Tuple[bytes, StaticBridgeInfo]:
    """
    Instruments a decrypted thin ARM64 Mach-O executable with an Apple W^X-compliant
    AOT Static Bridge (`__ARK_TEXT` RX + `__ARK_DATA` RW) placed immediately before
    `__LINKEDIT`.

    Preserves all existing segment & section indices (zero LC_SYMTAB n_sect or
    LC_DYLD_INFO segment-index churn) and requires zero dyld rebase fixups.
    """
    info = inspect_macho(data)
    if info.cputype != CPU_TYPE_ARM64 or info.filetype != MH_EXECUTE:
        raise ValueError("Static bridge requires an ARM64 MH_EXECUTE Mach-O binary")
    if info.cryptid != 0:
        raise ValueError(f"Cannot inject static bridge into FairPlay-encrypted Mach-O (cryptid={info.cryptid})")
    if ARK_TEXT_SEGNAME in info.segments or ARK_DATA_SEGNAME in info.segments:
        raise ValueError("Mach-O already contains __ARK_TEXT/__ARK_DATA static bridge")
    if plan.expected_uuid and info.uuid and plan.expected_uuid != info.uuid.lower():
        raise ValueError(
            f"Profile UUID mismatch: profile expects {plan.expected_uuid}, Mach-O has {info.uuid}"
        )
    if "__TEXT" not in info.segments or "__LINKEDIT" not in info.segments:
        raise ValueError("Mach-O missing required __TEXT or __LINKEDIT segment")

    if not plan.inline_targets and not plan.gate_targets and not plan.imm_targets:
        raise ValueError("StaticBridgePlan has no targets to instrument")

    text_vmaddr, _text_vmsize, text_fileoff, text_filesize = info.segments["__TEXT"]
    le_vmaddr, le_vmsize, le_fileoff, le_filesize = info.segments["__LINKEDIT"]
    if (le_vmaddr % ARM64_PAGE_SIZE) != 0 or (le_fileoff % ARM64_PAGE_SIZE) != 0:
        raise ValueError(
            f"__LINKEDIT is not 16KB aligned (vm=0x{le_vmaddr:x}, fileoff=0x{le_fileoff:x})"
        )

    buf = bytearray(data)

    # Strip LC_CODE_SIGNATURE if still present before shifting __LINKEDIT
    cmds: List[Tuple[int, bytes]] = []
    pos = 32
    linkedit_idx: Optional[int] = None
    removed_sig: Optional[Tuple[int, int]] = None
    for _ in range(info.ncmds):
        cmd, cmdsize = struct.unpack_from("<II", buf, pos)
        blob = bytes(buf[pos : pos + cmdsize])
        if cmd == LC_CODE_SIGNATURE:
            sig_off, sig_sz = struct.unpack_from("<II", blob, 8)
            removed_sig = (sig_off, sig_sz)
        else:
            if cmd == LC_SEGMENT_64 and len(blob) >= 72:
                segname = blob[8:24].split(b"\x00", 1)[0]
                if segname == b"__LINKEDIT":
                    linkedit_idx = len(cmds)
            cmds.append((cmd, blob))
        pos += cmdsize

    if linkedit_idx is None:
        raise ValueError("Internal error: __LINKEDIT load command index not found")

    if removed_sig is not None:
        sig_off, sig_sz = removed_sig
        if sig_off > 0 and sig_sz > 0 and sig_off + sig_sz == len(buf):
            del buf[sig_off:]
            if le_fileoff <= sig_off <= le_fileoff + le_filesize:
                le_filesize = sig_off - le_fileoff
                le_vmsize = _align_up(max(le_filesize, 1), ARM64_PAGE_SIZE)

    # Read and verify pristine original instructions at every target RVA before touching anything
    def _read_text_word(rva: int, label: str, expected_bytes: Optional[bytes] = None) -> int:
        if (rva & 3) != 0 or rva + 4 > text_filesize:
            raise ValueError(f"Target RVA 0x{rva:x} ({label}) outside __TEXT file range")
        fo = text_fileoff + rva
        if expected_bytes is not None:
            if fo + len(expected_bytes) > len(buf):
                raise ValueError(f"Target RVA 0x{rva:x} ({label}) truncated")
            actual = bytes(buf[fo : fo + len(expected_bytes)])
            if actual != expected_bytes:
                raise ValueError(
                    f"Prologue mismatch at 0x{rva:x} ({label}): "
                    f"expected {expected_bytes.hex()}, found {actual.hex()}"
                )
        return struct.unpack_from("<I", buf, fo)[0]

    inline_orig_words: List[int] = []
    for sp in plan.inline_targets:
        inline_orig_words.append(_read_text_word(sp.target_rva, sp.name, sp.expected_bytes))

    gate_orig_words: List[int] = []
    for gp in plan.gate_targets:
        w = _read_text_word(gp.target_rva, gp.name)
        if w != gp.expected_word:
            raise ValueError(
                f"Gate word mismatch at 0x{gp.target_rva:x} ({gp.name}): "
                f"expected 0x{gp.expected_word:08x}, found 0x{w:08x}"
            )
        gate_orig_words.append(w)

    imm_base_words: List[int] = []
    for ip in plan.imm_targets:
        w = _read_text_word(ip.target_rva, ip.name)
        imm_base_words.append(w)

    # Compute deterministic __ARK_DATA internal table offsets (all 8-byte aligned)
    inline_off = ARK_STATIC_BRIDGE_HEADER_SIZE
    gate_off = inline_off + len(plan.inline_targets) * ARK_STATIC_INLINE_ENTRY_SIZE
    imm_off = gate_off + len(plan.gate_targets) * ARK_STATIC_GATE_ENTRY_SIZE
    data_used_size = imm_off + len(plan.imm_targets) * ARK_STATIC_IMM_ENTRY_SIZE
    ark_data_seg_size = _align_up(max(data_used_size, 1), ARM64_PAGE_SIZE)

    ark_text_vmaddr = le_vmaddr
    ark_text_fileoff = le_fileoff

    def _emit_all_stubs(ark_data_vmaddr: int) -> Tuple[bytes, List[int], List[int], List[int], List[int]]:
        """
        Emits all __ARK_TEXT stubs targeting `ark_data_vmaddr`.
        Returns (stub_bytes, inline_stub_vms, inline_tramp_vms, gate_stub_vms, imm_stub_vms).
        """
        out_words: List[int] = []
        inline_stub_vms: List[int] = []
        inline_tramp_vms: List[int] = []
        gate_stub_vms: List[int] = []
        imm_stub_vms: List[int] = []

        for idx, sp in enumerate(plan.inline_targets):
            stub_vm = ark_text_vmaddr + len(out_words) * 4
            slot_vm = ark_data_vmaddr + inline_off + idx * ARK_STATIC_INLINE_ENTRY_SIZE
            words, tramp_vm = _emit_inline_dispatch_stub(
                stub_vm, slot_vm, inline_orig_words[idx], text_vmaddr + sp.target_rva
            )
            inline_stub_vms.append(stub_vm)
            inline_tramp_vms.append(tramp_vm)
            out_words.extend(words)

        for idx, gp in enumerate(plan.gate_targets):
            stub_vm = ark_text_vmaddr + len(out_words) * 4
            flag_vm = ark_data_vmaddr + gate_off + idx * ARK_STATIC_GATE_ENTRY_SIZE
            words = _emit_gate_stub(
                stub_vm, flag_vm, gate_orig_words[idx], gp.replacement_word, text_vmaddr + gp.target_rva
            )
            gate_stub_vms.append(stub_vm)
            out_words.extend(words)

        for idx, ip in enumerate(plan.imm_targets):
            stub_vm = ark_text_vmaddr + len(out_words) * 4
            delta_vm = ark_data_vmaddr + imm_off + idx * ARK_STATIC_IMM_ENTRY_SIZE
            words = _emit_imm_stub(
                stub_vm, delta_vm, imm_base_words[idx], ip.kind, text_vmaddr + ip.target_rva
            )
            imm_stub_vms.append(stub_vm)
            out_words.extend(words)

        return struct.pack(f"<{len(out_words)}I", *out_words), inline_stub_vms, inline_tramp_vms, gate_stub_vms, imm_stub_vms

    # Two-pass emission: pass 1 computes exact __ARK_TEXT size; pass 2 binds true __ARK_DATA vmaddr.
    stub_pass1, *_ = _emit_all_stubs(ark_text_vmaddr + ARM64_PAGE_SIZE)
    ark_text_seg_size = _align_up(max(len(stub_pass1), 1), ARM64_PAGE_SIZE)
    ark_data_vmaddr = ark_text_vmaddr + ark_text_seg_size
    ark_data_fileoff = ark_text_fileoff + ark_text_seg_size

    stub_bytes, inline_stub_vms, inline_tramp_vms, gate_stub_vms, imm_stub_vms = _emit_all_stubs(ark_data_vmaddr)
    if len(stub_bytes) != len(stub_pass1):
        raise RuntimeError("Internal static bridge layout mismatch between pass 1 and pass 2")

    # Build __ARK_DATA payload (header + inline + gate + imm tables)
    uuid_raw = bytes.fromhex(info.uuid) if len(info.uuid) == 32 else (b"\x00" * 16)
    data_blob = bytearray()
    data_blob.extend(
        struct.pack(
            "<12I16s",
            ARK_STATIC_BRIDGE_MAGIC,
            ARK_STATIC_BRIDGE_VERSION,
            ARK_STATIC_BRIDGE_HEADER_SIZE,
            0,  # flags
            inline_off,
            len(plan.inline_targets),
            gate_off,
            len(plan.gate_targets),
            imm_off,
            len(plan.imm_targets),
            ark_text_vmaddr - text_vmaddr,
            ark_text_seg_size,
            uuid_raw,
        )
    )
    for idx, sp in enumerate(plan.inline_targets):
        data_blob.extend(
            struct.pack(
                "<QIIII",
                0,  # head_slot_ptr = NULL (transparent passthrough until hooked)
                sp.target_rva,
                inline_tramp_vms[idx] - text_vmaddr,
                inline_orig_words[idx],
                0,
            )
        )
    for idx, gp in enumerate(plan.gate_targets):
        data_blob.extend(
            struct.pack(
                "<IIII",
                0,  # active_flag = 0 (stock behavior until enabled)
                gp.target_rva,
                gate_orig_words[idx],
                gp.replacement_word,
            )
        )
    for idx, ip in enumerate(plan.imm_targets):
        data_blob.extend(
            struct.pack(
                "<iIII",
                0,  # delta = 0 (stock immediate until relocated)
                ip.target_rva,
                imm_base_words[idx],
                ip.kind,
            )
        )
    if len(data_blob) != data_used_size:
        raise RuntimeError("Internal __ARK_DATA size accounting mismatch")

    ark_text_padded = stub_bytes + b"\x00" * (ark_text_seg_size - len(stub_bytes))
    ark_data_padded = bytes(data_blob) + b"\x00" * (ark_data_seg_size - len(data_blob))

    # Patch the first 4 bytes at every target RVA in __TEXT to `B stub`
    for idx, sp in enumerate(plan.inline_targets):
        b_insn = _arm64_b(text_vmaddr + sp.target_rva, inline_stub_vms[idx])
        struct.pack_into("<I", buf, text_fileoff + sp.target_rva, b_insn)
    for idx, gp in enumerate(plan.gate_targets):
        b_insn = _arm64_b(text_vmaddr + gp.target_rva, gate_stub_vms[idx])
        struct.pack_into("<I", buf, text_fileoff + gp.target_rva, b_insn)
    for idx, ip in enumerate(plan.imm_targets):
        b_insn = _arm64_b(text_vmaddr + ip.target_rva, imm_stub_vms[idx])
        struct.pack_into("<I", buf, text_fileoff + ip.target_rva, b_insn)

    # Shift __LINKEDIT and all load commands referencing file offsets inside __LINKEDIT
    delta = ark_text_seg_size + ark_data_seg_size
    new_cmds: List[Tuple[int, bytes]] = []
    ark_text_cmd = _build_lc_segment_64_single_sect(
        ARK_TEXT_SEGNAME,
        ARK_TEXT_SECTNAME,
        vmaddr=ark_text_vmaddr,
        vmsize=ark_text_seg_size,
        fileoff=ark_text_fileoff,
        filesize=ark_text_seg_size,
        sect_size=len(stub_bytes),
        maxprot=5,   # VM_PROT_READ | VM_PROT_EXECUTE
        initprot=5,  # VM_PROT_READ | VM_PROT_EXECUTE
        sect_align_log2=4,
        sect_flags=S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS,
    )
    ark_data_cmd = _build_lc_segment_64_single_sect(
        ARK_DATA_SEGNAME,
        ARK_DATA_SECTNAME,
        vmaddr=ark_data_vmaddr,
        vmsize=ark_data_seg_size,
        fileoff=ark_data_fileoff,
        filesize=ark_data_seg_size,
        sect_size=data_used_size,
        maxprot=3,   # VM_PROT_READ | VM_PROT_WRITE
        initprot=3,  # VM_PROT_READ | VM_PROT_WRITE
        sect_align_log2=3,
        sect_flags=S_REGULAR,
    )

    for idx, (cmd, blob) in enumerate(cmds):
        if idx == linkedit_idx:
            # Insert __ARK_TEXT and __ARK_DATA immediately before __LINKEDIT so all
            # prior segment indices and 1-based section indices remain invariant!
            new_cmds.append((LC_SEGMENT_64, ark_text_cmd))
            new_cmds.append((LC_SEGMENT_64, ark_data_cmd))
            le_mut = bytearray(blob)
            struct.pack_into(
                "<QQQQ",
                le_mut,
                24,
                le_vmaddr + delta,
                le_vmsize,
                le_fileoff + delta,
                le_filesize,
            )
            new_cmds.append((cmd, bytes(le_mut)))
        else:
            new_cmds.append((cmd, _shift_linkedit_load_command(cmd, blob, le_fileoff, delta)))

    new_table = b"".join(b for _, b in new_cmds)
    new_ncmds = len(new_cmds)
    new_sizeofcmds = len(new_table)

    if info.min_section_fileoff > 0 and (32 + new_sizeofcmds) > info.min_section_fileoff:
        raise ValueError(
            f"Insufficient Mach-O header padding for static bridge: need {32 + new_sizeofcmds} bytes, "
            f"first section starts at {info.min_section_fileoff}"
        )
    if new_sizeofcmds > info.sizeofcmds:
        extra_slice = buf[32 + info.sizeofcmds : 32 + new_sizeofcmds]
        if any(b != 0 for b in extra_slice):
            raise ValueError("Refusing to overwrite non-zero bytes after Mach-O load commands")

    buf[32 : 32 + new_sizeofcmds] = new_table
    if new_sizeofcmds < info.sizeofcmds:
        buf[32 + new_sizeofcmds : 32 + info.sizeofcmds] = b"\x00" * (info.sizeofcmds - new_sizeofcmds)
    struct.pack_into("<II", buf, 16, new_ncmds, new_sizeofcmds)

    # Splice __ARK_TEXT + __ARK_DATA right before __LINKEDIT bytes in the file
    out_bytes = bytes(buf[:le_fileoff]) + ark_text_padded + ark_data_padded + bytes(buf[le_fileoff:])

    verified = inspect_macho(out_bytes)
    if not verified.static_bridge.present:
        raise RuntimeError("Internal verification failed: __ARK_TEXT/__ARK_DATA static bridge missing")
    if (
        verified.static_bridge.inline_count != len(plan.inline_targets)
        or verified.static_bridge.gate_count != len(plan.gate_targets)
        or verified.static_bridge.imm_count != len(plan.imm_targets)
    ):
        raise RuntimeError("Internal verification failed: static bridge entry count mismatch")
    return out_bytes, verified.static_bridge


def inject_dylib_into_macho(
    data: bytes,
    dylib_install_name: str,
    *,
    ensure_rpath: str = "@executable_path/Frameworks",
    strip_code_signature: bool = True,
) -> bytes:
    """
    Inject LC_LOAD_DYLIB (and LC_RPATH if absent) into a decrypted thin ARM64 Mach-O executable,
    optionally stripping a stale LC_CODE_SIGNATURE so downstream signers re-sign cleanly.
    """
    info = inspect_macho(data)
    if info.cputype != CPU_TYPE_ARM64:
        raise ValueError(f"Unsupported Mach-O CPU type 0x{info.cputype:x}; expected ARM64")
    if info.filetype != MH_EXECUTE:
        raise ValueError(f"Expected MH_EXECUTE main binary (got filetype={info.filetype})")
    if info.cryptid != 0:
        raise ValueError(
            f"Target Mach-O is FairPlay encrypted (cryptid={info.cryptid}); provide a decrypted IPA/binary"
        )

    buf = bytearray(data)
    old_ncmds = info.ncmds
    old_sizeofcmds = info.sizeofcmds

    # Parse all existing load command blobs so we can drop LC_CODE_SIGNATURE cleanly
    cmds: List[Tuple[int, bytes]] = []
    pos = 32
    linkedit_cmd_idx: Optional[int] = None
    removed_sig: Optional[Tuple[int, int]] = None

    for _ in range(old_ncmds):
        cmd, cmdsize = struct.unpack_from("<II", buf, pos)
        blob = bytes(buf[pos : pos + cmdsize])
        if strip_code_signature and cmd == LC_CODE_SIGNATURE:
            sig_off, sig_sz = struct.unpack_from("<II", blob, 8)
            removed_sig = (sig_off, sig_sz)
        else:
            if cmd == LC_SEGMENT_64 and len(blob) >= 72:
                segname = blob[8:24].split(b"\x00", 1)[0]
                if segname == b"__LINKEDIT":
                    linkedit_cmd_idx = len(cmds)
            cmds.append((cmd, blob))
        pos += cmdsize

    # Truncate trailing code signature blob if it sits at EOF and adjust __LINKEDIT filesize/vmsize
    if removed_sig is not None:
        sig_off, sig_sz = removed_sig
        if sig_off > 0 and sig_sz > 0 and sig_off + sig_sz == len(buf):
            del buf[sig_off:]
            if linkedit_cmd_idx is not None:
                seg_cmd, seg_blob = cmds[linkedit_cmd_idx]
                seg_mut = bytearray(seg_blob)
                _vmaddr, _vmsize, fileoff, filesize = struct.unpack_from("<QQQQ", seg_mut, 24)
                if fileoff <= sig_off <= fileoff + filesize:
                    new_filesize = sig_off - fileoff
                    new_vmsize = _align_up(max(new_filesize, 1), ARM64_PAGE_SIZE)
                    struct.pack_into("<QQ", seg_mut, 32, new_vmsize, fileoff)
                    struct.pack_into("<Q", seg_mut, 48, new_filesize)
                    cmds[linkedit_cmd_idx] = (seg_cmd, bytes(seg_mut))

    # Append LC_RPATH if requested and absent
    if ensure_rpath and ensure_rpath not in info.rpaths:
        cmds.append((LC_RPATH, _build_lc_rpath(ensure_rpath)))

    # Append LC_LOAD_DYLIB if not already injected
    if dylib_install_name not in info.load_dylibs:
        cmds.append((LC_LOAD_DYLIB, _build_lc_load_dylib(dylib_install_name)))

    new_table = b"".join(blob for _, blob in cmds)
    new_ncmds = len(cmds)
    new_sizeofcmds = len(new_table)

    if info.min_section_fileoff > 0 and (32 + new_sizeofcmds) > info.min_section_fileoff:
        raise ValueError(
            f"Insufficient Mach-O header padding: need {32 + new_sizeofcmds} bytes, "
            f"first section starts at {info.min_section_fileoff}"
        )

    # Verify any newly consumed header space beyond old_sizeofcmds is zero-padded
    if new_sizeofcmds > old_sizeofcmds:
        extra_slice = buf[32 + old_sizeofcmds : 32 + new_sizeofcmds]
        if any(b != 0 for b in extra_slice):
            raise ValueError("Refusing to overwrite non-zero bytes after Mach-O load commands")

    # Write new load command table and zero any freed trailing header bytes
    buf[32 : 32 + new_sizeofcmds] = new_table
    if new_sizeofcmds < old_sizeofcmds:
        buf[32 + new_sizeofcmds : 32 + old_sizeofcmds] = b"\x00" * (old_sizeofcmds - new_sizeofcmds)

    # Patch mach_header_64 (ncmds @ +16, sizeofcmds @ +20)
    struct.pack_into("<II", buf, 16, new_ncmds, new_sizeofcmds)

    # Self-verify patched Mach-O before returning
    out_bytes = bytes(buf)
    verified = inspect_macho(out_bytes)
    if dylib_install_name not in verified.load_dylibs:
        raise RuntimeError("Internal verification failed: injected LC_LOAD_DYLIB missing")
    if ensure_rpath and ensure_rpath not in verified.rpaths:
        raise RuntimeError("Internal verification failed: LC_RPATH missing")
    if strip_code_signature and verified.has_code_signature:
        raise RuntimeError("Internal verification failed: LC_CODE_SIGNATURE still present")
    return out_bytes


def _find_app_dir_in_ipa(zf: zipfile.ZipFile) -> str:
    app_dirs = set()
    for name in zf.namelist():
        parts = name.split("/")
        if len(parts) >= 3 and parts[0] == "Payload" and parts[1].endswith(".app"):
            app_dirs.add(f"Payload/{parts[1]}")
    if not app_dirs:
        raise ValueError("Invalid IPA: no Payload/*.app directory found")
    return sorted(app_dirs)[0]


def inspect_ipa(ipa_path: Path) -> Dict[str, object]:
    if not ipa_path.is_file():
        raise FileNotFoundError(f"IPA not found: {ipa_path}")
    with zipfile.ZipFile(ipa_path, "r") as zf:
        app_dir = _find_app_dir_in_ipa(zf)
        plist_path = f"{app_dir}/Info.plist"
        plist = plistlib.loads(zf.read(plist_path))
        exec_name = str(plist.get("CFBundleExecutable", ""))
        exec_zip_path = f"{app_dir}/{exec_name}"
        macho_bytes = zf.read(exec_zip_path)
        macho = inspect_macho(macho_bytes)

        fw_prefix = f"{app_dir}/Frameworks/"
        frameworks = sorted(
            zi.filename[len(fw_prefix) :]
            for zi in zf.infolist()
            if zi.filename.startswith(fw_prefix) and zi.filename.endswith(".dylib")
        )
        prof_prefix = f"{app_dir}/{IPA_BUNDLED_PROFILES_SUBDIR}/"
        bundled_profiles = sorted(
            zi.filename[len(prof_prefix) :]
            for zi in zf.infolist()
            if zi.filename.startswith(prof_prefix) and zi.filename.endswith(".profile.json")
        )
        has_sig_dir = any(name.startswith(f"{app_dir}/_CodeSignature/") for name in zf.namelist())
        has_sc_info = any(name.startswith(f"{app_dir}/SC_Info/") for name in zf.namelist())

        return {
            "ipa_path": str(ipa_path),
            "size_bytes": ipa_path.stat().st_size,
            "app_dir": app_dir,
            "bundle_id": str(plist.get("CFBundleIdentifier", "")),
            "version": str(plist.get("CFBundleShortVersionString", "")),
            "build": str(plist.get("CFBundleVersion", "")),
            "executable": exec_name,
            "file_sharing": bool(plist.get("UIFileSharingEnabled", False)),
            "document_browser": bool(plist.get("UISupportsDocumentBrowser", False)),
            "uuid": macho.uuid,
            "cryptid": macho.cryptid,
            "minos": macho.minos,
            "sdk": macho.sdk,
            "rpaths": macho.rpaths,
            "injected_dylibs": [d for d in macho.load_dylibs if "@rpath/" in d or "ark" in d.lower()],
            "frameworks_dylibs": frameworks,
            "bundled_profiles": bundled_profiles,
            "has_code_signature": macho.has_code_signature or has_sig_dir,
            "has_sc_info": has_sc_info,
            "header_free_bytes": macho.header_free_bytes,
            "static_bridge": {
                "present": macho.static_bridge.present,
                "version": macho.static_bridge.version,
                "inline_count": macho.static_bridge.inline_count,
                "gate_count": macho.static_bridge.gate_count,
                "imm_count": macho.static_bridge.imm_count,
                "text_vmaddr": macho.static_bridge.text_vmaddr,
                "text_vmsize": macho.static_bridge.text_vmsize,
                "data_vmaddr": macho.static_bridge.data_vmaddr,
                "data_vmsize": macho.static_bridge.data_vmsize,
            },
        }


def cmd_inspect_ipa(ipa_path: Path) -> int:
    try:
        info = inspect_ipa(ipa_path)
    except Exception as exc:
        print(f"[ERROR] {exc}", file=sys.stderr)
        return 1

    print(f"IPA: {info['ipa_path']} ({info['size_bytes']:,} bytes)")
    print(f"  App Bundle         : {info['app_dir']} ({info['bundle_id']})")
    print(f"  Version            : {info['version']} (build {info['build']})")
    print(f"  Main Executable    : {info['executable']} (UUID={info['uuid']})")
    print(f"  Encryption cryptid : {info['cryptid']} ({'DECRYPTED' if info['cryptid'] == 0 else 'ENCRYPTED - CANNOT PATCH'})")
    print(f"  iOS Target / SDK   : minos={info['minos']} sdk={info['sdk']}")
    print(f"  Header Free Pad    : {info['header_free_bytes']:,} bytes")
    print(f"  Files App Sharing  : UIFileSharingEnabled={info['file_sharing']}, UISupportsDocumentBrowser={info['document_browser']}")
    print(f"  Code Signature     : {'present' if info['has_code_signature'] else 'stripped (unsigned)'} (SC_Info={'present' if info['has_sc_info'] else 'stripped'})")
    print(f"  LC_RPATH           : {info['rpaths']}")
    print(f"  @rpath/Ark Dylibs  : {info['injected_dylibs']}")
    print(f"  Frameworks/*.dylib : {info['frameworks_dylibs']}")
    if info.get("bundled_profiles"):
        print(f"  Bundled Profiles   : {info['bundled_profiles']}")
    sb = info.get("static_bridge", {})
    if isinstance(sb, dict) and sb.get("present"):
        print(
            f"  AOT Static Bridge  : v{sb['version']} ENABLED "
            f"(inline={sb['inline_count']}, gates={sb['gate_count']}, imm={sb['imm_count']}, "
            f"__ARK_TEXT={sb['text_vmsize']:,}B RX @ 0x{sb['text_vmaddr']:x}, "
            f"__ARK_DATA={sb['data_vmsize']:,}B RW @ 0x{sb['data_vmaddr']:x})"
        )
    else:
        print("  AOT Static Bridge  : absent (VTable-only mode)")
    return 0


def _stream_copy_zip_entry(zin: zipfile.ZipFile, item: zipfile.ZipInfo, zout: zipfile.ZipFile) -> None:
    zi = zipfile.ZipInfo(item.filename, date_time=item.date_time)
    zi.compress_type = item.compress_type
    zi.external_attr = item.external_attr
    zi.flag_bits = item.flag_bits & ~0x8  # clear data descriptor bit when zipwriter writes sizes directly
    if item.is_dir():
        zout.writestr(zi, b"")
        return
    with zin.open(item, "r") as src, zout.open(zi, "w", force_zip64=item.file_size >= (1 << 31)) as dst:
        shutil.copyfileobj(src, dst, length=1024 * 1024)


def _write_exec_entry(zout: zipfile.ZipFile, arcname: str, data: bytes, compress_type: int) -> None:
    zi = zipfile.ZipInfo(arcname)
    zi.compress_type = compress_type
    zi.external_attr = (0o100755 << 16)
    zout.writestr(zi, data)


def _write_file_entry(zout: zipfile.ZipFile, arcname: str, data: bytes, compress_type: int) -> None:
    zi = zipfile.ZipInfo(arcname)
    zi.compress_type = compress_type
    zi.external_attr = (0o100644 << 16)
    zout.writestr(zi, data)


def ensure_ios_document_types(plist: Dict[str, Any]) -> bool:
    """Register .amod and .zip CFBundleDocumentTypes + UTImportedTypeDeclarations for Open-In import."""
    modified = False
    if plist.get("LSSupportsOpeningDocumentsInPlace") is not False:
        plist["LSSupportsOpeningDocumentsInPlace"] = False
        modified = True

    doc_types = plist.get("CFBundleDocumentTypes")
    if not isinstance(doc_types, list):
        doc_types = []
        plist["CFBundleDocumentTypes"] = doc_types
        modified = True

    def _has_uti(entries: List[Any], uti: str) -> bool:
        for entry in entries:
            if not isinstance(entry, dict):
                continue
            types = entry.get("LSItemContentTypes")
            if isinstance(types, list) and uti in types:
                return True
        return False

    if not _has_uti(doc_types, "com.arkmodloader.amod"):
        doc_types.append(
            {
                "CFBundleTypeName": "ArkModLoader Mod Package",
                "CFBundleTypeRole": "Viewer",
                "LSHandlerRank": "Owner",
                "LSItemContentTypes": ["com.arkmodloader.amod"],
            }
        )
        modified = True

    if not _has_uti(doc_types, "public.zip-archive"):
        doc_types.append(
            {
                "CFBundleTypeName": "ZIP Archive",
                "CFBundleTypeRole": "Viewer",
                "LSHandlerRank": "Alternate",
                "LSItemContentTypes": ["public.zip-archive"],
            }
        )
        modified = True

    utis = plist.get("UTImportedTypeDeclarations")
    if not isinstance(utis, list):
        utis = []
        plist["UTImportedTypeDeclarations"] = utis
        modified = True

    has_amod_decl = any(
        isinstance(u, dict) and u.get("UTTypeIdentifier") == "com.arkmodloader.amod"
        for u in utis
    )
    if not has_amod_decl:
        utis.append(
            {
                "UTTypeIdentifier": "com.arkmodloader.amod",
                "UTTypeDescription": "ArkModLoader Mod Package",
                "UTTypeConformsTo": ["public.data", "public.zip-archive"],
                "UTTypeTagSpecification": {
                    "public.filename-extension": ["amod"],
                    "public.mime-type": ["application/vnd.arkmodloader.amod"],
                },
            }
        )
        modified = True

    return modified


def cmd_patch_ipa(
    ipa_path: Path,
    loader_dylib: Path,
    extra_dylibs: List[Path],
    out_ipa: Path,
    *,
    strip_plugins: bool = False,
    enable_file_sharing: bool = True,
    profile_path: Optional[Path] = None,
    enable_static_bridge: bool = True,
    bundle_id: Optional[str] = None,
    keep_bundle_id: bool = False,
    auto_adapt: bool = False,
    base_profile_path: Optional[Path] = None,
    base_binary_path: Optional[Path] = None,
    profiles_dir: Optional[Path] = None,
) -> int:
    if not ipa_path.is_file():
        print(f"[ERROR] Input IPA not found: {ipa_path}", file=sys.stderr)
        return 1
    if profile_path is not None and not profile_path.is_file():
        print(f"[ERROR] Binding profile not found: {profile_path}", file=sys.stderr)
        return 1
    if base_profile_path is not None and not base_profile_path.is_file():
        print(f"[ERROR] Base profile not found: {base_profile_path}", file=sys.stderr)
        return 1
    if base_binary_path is not None and not base_binary_path.is_file():
        print(f"[ERROR] Base binary not found: {base_binary_path}", file=sys.stderr)
        return 1
    if keep_bundle_id and bundle_id:
        print("[ERROR] Cannot combine --keep-bundle-id with --bundle-id", file=sys.stderr)
        return 1
    if not verify_loader_macho(loader_dylib, verbose=True):
        print("[ERROR] Loader .dylib verification failed; aborting IPA patch", file=sys.stderr)
        return 1

    monolithic_mode = is_monolithic_loader_dir(loader_dylib)
    effective_extra_dylibs: List[Path] = []
    skipped_monolithic: List[str] = []
    for ext in extra_dylibs:
        if monolithic_mode and not ext.is_file() and ext.name in FIRST_PARTY_EXTENSION_DYLIBS:
            skipped_monolithic.append(ext.name)
            continue
        effective_extra_dylibs.append(ext)
    if skipped_monolithic:
        print(
            f"[MONOLITHIC] Single-binary {loader_dylib.name} detected; "
            f"skipping {len(skipped_monolithic)} standalone first-party extension .dylib(s)"
        )
    elif monolithic_mode and not effective_extra_dylibs:
        print(
            f"[MONOLITHIC] Single-binary {loader_dylib.name} mode; "
            "injecting loader only into Frameworks/"
        )

    for ext in effective_extra_dylibs:
        if not verify_extension_macho(ext, verbose=True):
            print(f"[ERROR] Extension .dylib verification failed ({ext}); aborting IPA patch", file=sys.stderr)
            return 1

    out_ipa.parent.mkdir(parents=True, exist_ok=True)
    tmp_out = out_ipa.with_suffix(out_ipa.suffix + ".tmp")

    try:
        with zipfile.ZipFile(ipa_path, "r") as zin:
            app_dir = _find_app_dir_in_ipa(zin)
            plist_arc = f"{app_dir}/Info.plist"
            plist = plistlib.loads(zin.read(plist_arc))
            orig_bundle_id = str(plist.get("CFBundleIdentifier", "")).strip()
            if keep_bundle_id:
                target_bundle_id = orig_bundle_id
                print(f"[BUNDLE] Keeping original CFBundleIdentifier: {orig_bundle_id or '<unset>'}")
            else:
                target_bundle_id = (bundle_id or "").strip() or derive_aml_bundle_id(orig_bundle_id)
                validate_target_bundle_id(target_bundle_id, allow_official=False)

            exec_name = str(plist.get("CFBundleExecutable", ""))
            if not exec_name:
                raise ValueError(f"CFBundleExecutable missing from {plist_arc}")
            exec_arc = f"{app_dir}/{exec_name}"

            # Patch main executable Mach-O with LC_LOAD_DYLIB @rpath/<loader>
            orig_macho = zin.read(exec_arc)
            install_name = f"@rpath/{loader_dylib.name}"
            patched_macho = inject_dylib_into_macho(
                orig_macho,
                install_name,
                ensure_rpath="@executable_path/Frameworks",
                strip_code_signature=True,
            )
            print(f"[MACHO] Injected {install_name} into {exec_arc} ({len(orig_macho):,} -> {len(patched_macho):,} B)")

            # Resolve built-in / explicit profile or run patch-time --auto-adapt on unknown UUID
            macho_meta = inspect_macho(patched_macho)
            resolved_profile = profile_path or find_ios_profile_for_uuid(
                macho_meta.uuid, profiles_dir=profiles_dir
            )
            inject_extra_bytes: Dict[str, bytes] = {}
            adapted_profile_dict: Optional[Dict[str, Any]] = None
            adapted_profile_label = ""

            if resolved_profile is None and auto_adapt:
                adapted = _auto_adapt_ios_macho(
                    orig_macho,
                    exec_name=exec_name,
                    game_version=str(plist.get("CFBundleShortVersionString", "")),
                    base_profile_path=base_profile_path,
                    base_binary_path=base_binary_path,
                    profiles_dir=profiles_dir,
                )
                adapted_profile_dict = adapted.profile
                adapted_profile_label = adapted.profile_filename
                prof_arc = f"{app_dir}/{IPA_BUNDLED_PROFILES_SUBDIR}/{adapted.profile_filename}"
                inject_extra_bytes[prof_arc] = (
                    json.dumps(adapted.profile, indent=2, ensure_ascii=False) + "\n"
                ).encode("utf-8")
                print(
                    f"[AUTO-ADAPT] Generated {adapted.profile_filename} for unknown iOS UUID {macho_meta.uuid} "
                    f"(base={adapted.base_profile_id}, relocated={adapted.relocated_symbols}/{adapted.total_symbols}, "
                    f"disabled={adapted.disabled_symbols}, slots={adapted.recovered_vtable_slots}, "
                    f"offsets={adapted.recovered_struct_offsets}, code_patches={adapted.verified_code_patches})"
                )

            # Optionally emit AOT Static Bridge (__ARK_TEXT RX + __ARK_DATA RW) for full W^X-safe feature parity
            if enable_static_bridge:
                plan: Optional[StaticBridgePlan] = None
                plan_label = ""
                if resolved_profile is not None:
                    plan = load_static_bridge_plan_from_profile(resolved_profile)
                    plan_label = resolved_profile.name
                elif adapted_profile_dict is not None:
                    plan = load_static_bridge_plan_from_profile_dict(
                        adapted_profile_dict, label=adapted_profile_label
                    )
                    plan_label = f"{adapted_profile_label} (auto-adapted)"

                if plan is not None:
                    if plan.inline_targets or plan.gate_targets or plan.imm_targets:
                        before_len = len(patched_macho)
                        patched_macho, sb_info = inject_static_bridge_into_macho(patched_macho, plan)
                        print(
                            f"[BRIDGE] Emitted AOT static bridge from {plan_label} "
                            f"({before_len:,} -> {len(patched_macho):,} B): "
                            f"inline={sb_info.inline_count}, gates={sb_info.gate_count}, imm={sb_info.imm_count}, "
                            f"__ARK_TEXT={sb_info.text_vmsize:,}B RX, __ARK_DATA={sb_info.data_vmsize:,}B RW"
                        )
                    else:
                        print(
                            f"[BRIDGE] Profile {plan_label} defines no static-bridge sites; "
                            "keeping VTable-only mode"
                        )
                else:
                    print(
                        f"[WARN] No iOS binding profile matching UUID {macho_meta.uuid}; "
                        "emitting VTable-only IPA (pass --auto-adapt or --profile <path> to enable AOT static bridge)"
                    )

            # Rewrite CFBundleIdentifier (default: gem.arc.aml / gem.arc.aml.cn) and ensure Files app sharing
            plist_modified = False
            renamed_bundle_id = bool(target_bundle_id and target_bundle_id != orig_bundle_id)
            if renamed_bundle_id:
                plist["CFBundleIdentifier"] = target_bundle_id
                plist_modified = True
                print(f"[BUNDLE] Renamed CFBundleIdentifier: {orig_bundle_id or '<unset>'} -> {target_bundle_id}")
            if not keep_bundle_id and "ALTBundleIdentifier" in plist:
                del plist["ALTBundleIdentifier"]
                plist_modified = True
            if enable_file_sharing:
                if not plist.get("UIFileSharingEnabled"):
                    plist["UIFileSharingEnabled"] = True
                    plist_modified = True
                if not plist.get("UISupportsDocumentBrowser"):
                    plist["UISupportsDocumentBrowser"] = True
                    plist_modified = True
            if ensure_ios_document_types(plist):
                plist_modified = True
            plist_bytes = plistlib.dumps(plist, fmt=plistlib.FMT_BINARY) if plist_modified else None

            nested_plist_overrides: Dict[str, bytes] = {}
            if renamed_bundle_id and orig_bundle_id and not strip_plugins:
                orig_prefix = f"{orig_bundle_id}."
                plugins_prefix = f"{app_dir}/PlugIns/"
                watch_prefix = f"{app_dir}/Watch/"
                for item in zin.infolist():
                    fn = item.filename
                    if not fn.endswith("/Info.plist"):
                        continue
                    if not (fn.startswith(plugins_prefix) or fn.startswith(watch_prefix)):
                        continue
                    try:
                        sub_plist = plistlib.loads(zin.read(fn))
                    except Exception:
                        continue
                    sub_changed = False
                    sub_bid = sub_plist.get("CFBundleIdentifier")
                    if isinstance(sub_bid, str) and sub_bid.startswith(orig_prefix):
                        sub_plist["CFBundleIdentifier"] = f"{target_bundle_id}.{sub_bid[len(orig_prefix):]}"
                        sub_changed = True
                    if sub_plist.get("WKCompanionAppBundleIdentifier") == orig_bundle_id:
                        sub_plist["WKCompanionAppBundleIdentifier"] = target_bundle_id
                        sub_changed = True
                    if "ALTBundleIdentifier" in sub_plist:
                        del sub_plist["ALTBundleIdentifier"]
                        sub_changed = True
                    if sub_changed:
                        nested_plist_overrides[fn] = plistlib.dumps(sub_plist, fmt=plistlib.FMT_BINARY)
                        print(f"[BUNDLE] Updated nested extension Info.plist: {fn} -> {sub_plist.get('CFBundleIdentifier', '')}")

            fw_prefix = f"{app_dir}/Frameworks/"
            inject_dylibs: Dict[str, Path] = {f"{fw_prefix}{loader_dylib.name}": loader_dylib}
            for ext in effective_extra_dylibs:
                inject_dylibs[f"{fw_prefix}{ext.name}"] = ext

            stripped_count = 0
            with zipfile.ZipFile(tmp_out, "w", compression=zipfile.ZIP_DEFLATED, allowZip64=True) as zout:
                for item in zin.infolist():
                    fn = item.filename
                    # Strip stale Apple code signature, FairPlay metadata, and provisioning profiles
                    if (
                        "/_CodeSignature/" in fn
                        or fn.endswith("/_CodeSignature")
                        or f"{app_dir}/SC_Info/" in fn
                        or fn == f"{app_dir}/SC_Info"
                        or fn == f"{app_dir}/embedded.mobileprovision"
                        or fn == f"{app_dir}/CodeResources"
                        or fn == "iTunesMetadata.plist"
                    ):
                        stripped_count += 1
                        continue
                    if strip_plugins and (
                        fn.startswith(f"{app_dir}/PlugIns/")
                        or fn == f"{app_dir}/PlugIns/"
                        or fn.startswith(f"{app_dir}/Watch/")
                        or fn == f"{app_dir}/Watch/"
                    ):
                        stripped_count += 1
                        continue
                    if fn in inject_dylibs or fn in inject_extra_bytes:
                        continue
                    if fn == exec_arc:
                        _write_exec_entry(zout, exec_arc, patched_macho, zipfile.ZIP_DEFLATED)
                        continue
                    if fn == plist_arc and plist_bytes is not None:
                        zi = zipfile.ZipInfo(plist_arc, date_time=item.date_time)
                        zi.compress_type = zipfile.ZIP_DEFLATED
                        zi.external_attr = item.external_attr
                        zout.writestr(zi, plist_bytes)
                        continue
                    if fn in nested_plist_overrides:
                        zi = zipfile.ZipInfo(fn, date_time=item.date_time)
                        zi.compress_type = zipfile.ZIP_DEFLATED
                        zi.external_attr = item.external_attr
                        zout.writestr(zi, nested_plist_overrides[fn])
                        continue
                    _stream_copy_zip_entry(zin, item, zout)

                for arc_name, host_path in inject_dylibs.items():
                    _write_exec_entry(zout, arc_name, host_path.read_bytes(), zipfile.ZIP_DEFLATED)
                    print(f"[INJECT] {arc_name} <- {host_path} ({host_path.stat().st_size:,} B)")

                for arc_name, raw_bytes in sorted(inject_extra_bytes.items()):
                    _write_file_entry(zout, arc_name, raw_bytes, zipfile.ZIP_DEFLATED)
                    print(f"[INJECT] {arc_name} <- auto-adapted profile ({len(raw_bytes):,} B)")

        if out_ipa.exists():
            out_ipa.unlink()
        tmp_out.rename(out_ipa)
        print(f"[STRIP] Removed {stripped_count} stale signature/metadata entries")
        print(f"[DONE] Unsigned injected IPA written to: {out_ipa} ({out_ipa.stat().st_size:,} B)")
        return cmd_inspect_ipa(out_ipa)
    except Exception as exc:
        if tmp_out.exists():
            tmp_out.unlink(missing_ok=True)
        print(f"[ERROR] IPA patching failed: {exc}", file=sys.stderr)
        return 1
