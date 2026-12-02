#!/usr/bin/env python3
"""
ArkModLoader Offline RTTI / VTable Baseline Dumper & Cross-Version Differ.

Supports ELF64 AArch64 (Android arm64-v8a) binaries compiled with Itanium C++ ABI RTTI.
Designed with a modular analyzer layout so Mach-O ARM64 (iOS) can be added cleanly.

Usage:
  Dump full baseline:
    python tools/rtti_dumper/dump_rtti.py libcocos2dcpp.so --out bindings/profiles/baseline_full.json
  Dump curated ModLoader profile:
    python tools/rtti_dumper/dump_rtti.py libcocos2dcpp.so --curated --out bindings/profiles/android-arm64.json
  Diff two game versions:
    python tools/rtti_dumper/dump_rtti.py --diff old.json new.json
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, Iterator, List, Optional, Tuple

if __package__:
    from .binding_relocation import RelocationImage
else:
    from binding_relocation import RelocationImage


# Curated modding-relevant classes (strictly legitimate gameplay, UI, VFS, audio, custom chart,
# practice assist, visual anomaly & localization subsystems).
CURATED_CLASSES = [
    # Cocos2d-x 3.12 engine core
    "N7cocos2d11ApplicationE",
    "N7cocos2d8DirectorE",
    "N7cocos2d19DisplayLinkDirectorE",
    "N7cocos2d9FileUtilsE",
    "N7cocos2d16FileUtilsAndroidE",
    "N7cocos2d14FileUtilsAppleE",
    "N7cocos2d4NodeE",
    "N7cocos2d5SceneE",
    "N7cocos2d5LayerE",
    "N7cocos2d6SpriteE",
    "N7cocos2d5LabelE",
    "N7cocos2d12TextureCacheE",
    "N7cocos2d16SpriteFrameCacheE",
    "N7cocos2d9SchedulerE",
    "N7cocos2d15EventDispatcherE",
    "N7cocos2d11UserDefaultE",
    # Localization
    "N9moFileLib21moFileReaderSingletonE",
    # App lifecycle & platform
    "AppDelegate",
    "PlatformUtilsAndroid",
    "StartScene",
    "MainMenuScene",
    # Song / Pack selection & custom chart catalog
    "SongSelectScene",
    "SongListLayer",
    "PackListLayer",
    "SelectedSongLayer",
    "SongSelectionCell",
    "LazySongSelectionCell",
    "PackSelectionCell",
    # Native UI & settings extension
    "SettingsLayerV2",
    "SettingsLayerTabContent",
    "SettingsLayerV2Widget",
    "DialogLayerV2",
    "TopBar",
    # Audio
    "AudioManager",
    # Core gameplay MVC (Practice assist / HUD / Chart / Notes)
    "GameScene",
    "GameModel",
    "GameSession",
    "GameTimeline",
    "ScoreState",
    "LogicChart",
    "LogicNote",
    "LogicTapNote",
    "LogicHoldNote",
    "LogicLongNoteBase",
    "LogicArcNote",
    "LogicArcTapNote",
    "LogicTimingEvent",
    "LogicCameraControl",
    "LogicSceneControl",
    "TrackLayer",
    "TrackBase",
    "RenderTapNote",
    "RenderHoldNote",
    "RenderArcNote",
    "RenderArcTapNote",
    "RenderFlickNote",
    "RenderBar",
    "ArcSegment",
    "NoteBurstRenderer",
    "CameraController",
    "GameSceneVisualControlHandler",
    "UILayer",
    "HPBar",
    "PauseLayer",
    "HighspeedSettingLayer",
    "BackgroundLayer",
    "BackgroundImage",
    "BackgroundWalls",
    "BackgroundCharacter",
    "CutinEffectLayer",
    "ClearFinishAnimationLayer",
    "NormalGameResultScene",
    # Visual / Runtime Anomalies (SpecialScene*)
    "SpecialSceneGrievousLadyTrigger",
    "SpecialSceneGrievousLadyChallenge",
    "SpecialSceneFractureRayTrigger",
    "SpecialSceneFractureRayChallenge",
    "SpecialSceneTempestissimoChallenge",
    "SpecialSceneTempestissimoUnlockChallenge",
    "SpecialSceneTestifyChallenge",
    "SpecialSceneAegleseekerChallenge",
    "SpecialSceneAlterEgoChallenge",
    "SpecialSceneArcahvChallenge",
    "SpecialSceneArghenaChallenge",
    "SpecialSceneDesignantChallenge",
    "SpecialSceneDesive",
    "SpecialSceneLamentRain",
    "SpecialSceneSingularityChallenge",
    "SpecialSceneVideoChallenge",
    "SpecialSceneYourBestNightmare",
    # Extensible subsystems
    "CharacterAbility",
    "VNScene",
    "VNScript",
    "ControllerManager",
]

SAFE_JNI_PREFIXES = (
    "JNI_OnLoad",
    "Java_org_cocos2dx_lib_",
    "Java_low_moe_AppActivity_native",
    "Java_low_moe_AppActivity_notifyNativeStartupComplete",
    "Java_low_moe_AppActivity_setAppVersion",
    "Java_low_moe_AppActivity_initJVMPlatformUtils",
)


@dataclass
class VTableInfo:
    class_name: str
    typeinfo_vaddr: int
    vtable_vaddr: int
    vfunc_count: int
    bases: List[Tuple[str, int]] = field(default_factory=list)
    vfuncs: List[int] = field(default_factory=list)


def read_cstr(buf: bytes, offset: int) -> str:
    if offset < 0 or offset >= len(buf):
        return ""
    end = buf.find(b"\x00", offset)
    if end == -1:
        return ""
    return buf[offset:end].decode("utf-8", errors="replace")


def is_valid_itanium_rtti_name(s: str) -> Optional[str]:
    if not s or len(s) > 200:
        return None
    if s.startswith("N"):
        if len(s) < 4 or not s.endswith("E"):
            return None
        m = re.match(r"^N(\d+)([A-Za-z_][A-Za-z0-9_]*)E$", s)
        if not m:
            return None
        seg_len = int(m.group(1))
        if seg_len == 0 or seg_len > len(m.group(2)):
            return None
        return s
    m = re.fullmatch(r"(\d+)([A-Za-z_][A-Za-z0-9_]*)", s)
    if m and int(m.group(1)) == len(m.group(2)):
        return m.group(2)
    return None


class Elf64AArch64Analyzer:
    R_AARCH64_ABS64 = 257
    R_AARCH64_RELATIVE = 1027
    PURE_VIRTUAL_SENTINEL = -1

    def __init__(self, binary_path: Path) -> None:
        self.path = binary_path
        self.data = binary_path.read_bytes()
        if self.data[:4] != b"\x7fELF" or self.data[4] != 2 or self.data[5] != 1:
            raise ValueError(f"Unsupported binary (expected ELF64 LE): {binary_path}")

        (
            self.e_type,
            self.e_machine,
            self.e_version,
            self.e_entry,
            self.e_phoff,
            self.e_shoff,
            self.e_flags,
            self.e_ehsize,
            self.e_phentsize,
            self.e_phnum,
            self.e_shentsize,
            self.e_shnum,
            self.e_shstrndx,
        ) = struct.unpack_from("<HHIQQQIHHHHHH", self.data, 16)

        if self.e_machine != 183:
            raise ValueError(f"Expected AArch64 (183), got e_machine={self.e_machine}")

        self.sections: Dict[str, dict] = {}
        self._parse_sections()

    def _parse_sections(self) -> None:
        sh_fmt = "<IIQQQQIIQQ"
        shstr_tuple = struct.unpack_from(
            sh_fmt, self.data, self.e_shoff + self.e_shstrndx * self.e_shentsize
        )
        shstr_data = self.data[shstr_tuple[4] : shstr_tuple[4] + shstr_tuple[5]]

        for i in range(self.e_shnum):
            sh = struct.unpack_from(sh_fmt, self.data, self.e_shoff + i * self.e_shentsize)
            name = read_cstr(shstr_data, sh[0])
            self.sections[name] = {
                "type": sh[1],
                "flags": sh[2],
                "addr": sh[3],
                "offset": sh[4],
                "size": sh[5],
                "link": sh[6],
                "entsize": sh[9],
            }

    def get_build_id(self) -> str:
        sh = self.sections.get(".note.gnu.build-id")
        if not sh:
            return ""
        note = self.read_section_at(".note.gnu.build-id", sh["addr"], sh["size"])
        if len(note) < 16:
            raise ValueError("Truncated GNU Build-ID note")
        namesz, descsz, note_type = struct.unpack_from("<III", note, 0)
        desc_off = 12 + ((namesz + 3) & ~3)
        if note_type != 3 or namesz != 4 or note[12:16] != b"GNU\0" or desc_off + descsz > len(note):
            raise ValueError("Invalid GNU Build-ID note")
        return note[desc_off : desc_off + descsz].hex()

    def read_section_at(self, name: str, address: int, size: int) -> bytes:
        """Read fully file-backed section bytes at an ELF virtual address."""
        section = self.sections.get(name)
        if section is not None and section["type"] != 8:  # SHT_NOBITS
            delta = address - section["addr"]
            offset = section["offset"] + delta
            if size >= 0 and 0 <= delta <= section["size"] - size and 0 <= offset <= len(self.data) - size:
                return self.data[offset : offset + size]
        raise ValueError(f"ELF range 0x{address:x}+{size} is outside file-backed {name}")

    def read_code_at(self, address: int, size: int, *, sections: tuple[str, ...] = (".text", ".plt")) -> bytes:
        if address > 0 and address % 4 == 0 and size > 0:
            for name in sections:
                section = self.sections.get(name)
                if section and section["flags"] & 4 and section["addr"] <= address < section["addr"] + section["size"]:
                    return self.read_section_at(name, address, size)
        raise ValueError(f"ELF RVA 0x{address:x}+{size} is outside executable {' or '.join(sections)}")

    def same_loaded_image(self, other: Elf64AArch64Analyzer) -> bool:
        """Prove that only the Build-ID or bytes outside loaded segments differ."""
        size = self.e_phnum * self.e_phentsize
        end = self.e_phoff + size
        other_end = other.e_phoff + size
        if (self.e_type != 3 or other.e_type != 3 or self.e_phentsize != 56
                or not self.e_phnum or self.e_phnum != other.e_phnum or other.e_phentsize != 56
                or self.e_phoff != other.e_phoff or end > len(self.data) or other_end > len(other.data)):
            return False
        headers = self.data[self.e_phoff:end]
        if headers != other.data[other.e_phoff:other_end]:
            return False
        note = self.sections.get(".note.gnu.build-id")
        other_note = other.sections.get(".note.gnu.build-id")
        if not note or note != other_note:
            return False
        build_id_size = len(self.get_build_id()) // 2
        if not build_id_size or build_id_size != len(other.get_build_id()) // 2:
            return False
        note_start = note["offset"] + 16
        note_end = note_start + build_id_size
        if note_start < end or any(
            section["flags"] & 4 and section["offset"] < note_end
            and note_start < section["offset"] + section["size"]
            for elf in (self, other) for section in elf.sections.values()
        ):
            return False
        note_seen = executable_seen = False
        note_segment = False
        for kind, flags, off, _addr, _phys, file_size, mem_size, _align in struct.iter_unpack("<IIQQQQQQ", headers):
            if kind == 4 and not flags & 2 and off <= note["offset"] and note_end <= off + file_size:
                note_segment = True
            if kind != 1:  # PT_LOAD
                continue
            limit = off + file_size
            if file_size > mem_size or limit > min(len(self.data), len(other.data)):
                return False
            if off < note_end and note_start < limit:
                if flags & 2 or not off <= note_start <= note_end <= limit:
                    return False
                note_seen = True
                regions = ((off, note_start), (note_end, limit))
            else:
                regions = ((off, limit),)
            if any(self.data[start:stop] != other.data[start:stop] for start, stop in regions):
                return False
            executable_seen |= bool(flags & 1 and file_size)
        return note_seen and note_segment and executable_seen

    def _iter_relocations(self) -> Iterator[Tuple[int, int, int]]:
        rela = self.sections[".rela.dyn"]
        data = self.read_section_at(".rela.dyn", rela["addr"], rela["size"])
        return struct.iter_unpack("<QQq", data)

    def get_relative_relocations(self) -> Dict[int, int]:
        return {
            offset: addend for offset, info, addend in self._iter_relocations()
            if info == self.R_AARCH64_RELATIVE
        }

    def get_dynamic_info(self) -> Tuple[Optional[str], List[str]]:
        dyn_sh = self.sections[".dynamic"]
        dynstr_sh = self.sections[".dynstr"]
        dynstr = self.data[dynstr_sh["offset"] : dynstr_sh["offset"] + dynstr_sh["size"]]
        needed: List[str] = []
        soname: Optional[str] = None
        for off in range(dyn_sh["offset"], dyn_sh["offset"] + dyn_sh["size"], 16):
            tag, val = struct.unpack_from("<qQ", self.data, off)
            if tag == 1:
                needed.append(read_cstr(dynstr, val))
            elif tag == 14:
                soname = read_cstr(dynstr, val)
        return soname, needed

    def get_safe_jni_exports(self) -> Dict[str, int]:
        dynsym_sh = self.sections[".dynsym"]
        dynstr_sh = self.sections[".dynstr"]
        dynstr = self.data[dynstr_sh["offset"] : dynstr_sh["offset"] + dynstr_sh["size"]]
        out: Dict[str, int] = {}
        for off in range(dynsym_sh["offset"], dynsym_sh["offset"] + dynsym_sh["size"], 24):
            st_name, _, _, st_shndx, st_value, _ = struct.unpack_from("<IBBHQQ", self.data, off)
            if st_shndx == 0:
                continue
            name = read_cstr(dynstr, st_name)
            if name.startswith(SAFE_JNI_PREFIXES):
                out[name] = st_value
        return dict(sorted(out.items()))

    def extract_rtti_vtables(self) -> Dict[str, VTableInfo]:
        ro = self.sections[".rodata"]
        rodata = self.data[ro["offset"] : ro["offset"] + ro["size"]]
        ro_addr, ro_end = ro["addr"], ro["addr"] + ro["size"]

        dr = self.sections[".data.rel.ro"]
        dr_addr, dr_end, dr_off = dr["addr"], dr["addr"] + dr["size"], dr["offset"]

        text = self.sections[".text"]
        text_addr, text_end = text["addr"], text["addr"] + text["size"]

        dynsym = self.sections[".dynsym"]
        dynstr_sh = self.sections[".dynstr"]
        dynstr = self.data[dynstr_sh["offset"] : dynstr_sh["offset"] + dynstr_sh["size"]]

        # Map relocated pointer slots in .data.rel.ro -> target vaddr (or PURE_VIRTUAL_SENTINEL)
        dr_ptrs: Dict[int, int] = {}
        pure_virtual_slots = set()
        for r_offset, r_info, r_addend in self._iter_relocations():
            if not (dr_addr <= r_offset < dr_end):
                continue
            r_type = r_info & 0xFFFFFFFF
            if r_type == self.R_AARCH64_RELATIVE:
                dr_ptrs[r_offset] = r_addend
            elif r_type == self.R_AARCH64_ABS64:
                sym_idx = r_info >> 32
                if sym_idx > 0:
                    st_name = struct.unpack_from("<I", self.data, dynsym["offset"] + sym_idx * 24)[0]
                    if read_cstr(dynstr, st_name) == "__cxa_pure_virtual":
                        pure_virtual_slots.add(r_offset)

        # 1. Discover typeinfo structs: [ti + 8] points to valid Itanium _ZTS in .rodata
        ti_to_name: Dict[int, str] = {}
        for addr, target in dr_ptrs.items():
            if ro_addr <= target < ro_end:
                s = read_cstr(rodata, target - ro_addr)
                cname = is_valid_itanium_rtti_name(s)
                if cname:
                    ti_to_name[addr - 8] = cname

        # 2. Extract SI and VMI base classes
        ti_bases: Dict[int, List[Tuple[str, int]]] = {}
        for ti in ti_to_name:
            b1 = dr_ptrs.get(ti + 16, 0)
            if b1 in ti_to_name:
                ti_bases[ti] = [(ti_to_name[b1], 0)]
            else:
                file_off = dr_off + (ti + 16 - dr_addr)
                if 0 <= file_off <= len(self.data) - 8:
                    _, base_cnt = struct.unpack_from("<II", self.data, file_off)
                    if 1 <= base_cnt <= 24:
                        bases: List[Tuple[str, int]] = []
                        valid = True
                        for idx in range(base_cnt):
                            bti = dr_ptrs.get(ti + 24 + idx * 16, 0)
                            if bti not in ti_to_name:
                                valid = False
                                break
                            boff_file = dr_off + (ti + 32 + idx * 16 - dr_addr)
                            offset_flags = struct.unpack_from("<q", self.data, boff_file)[0]
                            byte_offset = offset_flags >> 8
                            bases.append((ti_to_name[bti], byte_offset))
                        if valid and bases:
                            ti_bases[ti] = bases

        # 3. Discover live vtables referencing typeinfo objects (select primary vtable: offset_to_top == 0)
        results: Dict[str, VTableInfo] = {}
        for addr, target in dr_ptrs.items():
            if target not in ti_to_name:
                continue
            first_vfunc = dr_ptrs.get(addr + 8, 0)
            if not (text_addr <= first_vfunc < text_end or (addr + 8) in pure_virtual_slots):
                continue

            # Check offset_to_top at [addr - 8]
            ott_file = dr_off + (addr - 8 - dr_addr)
            offset_to_top = struct.unpack_from("<q", self.data, ott_file)[0] if ott_file >= 0 else 0
            if offset_to_top != 0:
                # Secondary vtable for MI; skip as primary entry
                continue

            cname = ti_to_name[target]
            vfuncs: List[int] = []
            cur = addr + 8
            while True:
                if cur in pure_virtual_slots:
                    vfuncs.append(self.PURE_VIRTUAL_SENTINEL)
                    cur += 8
                    continue
                vf = dr_ptrs.get(cur, 0)
                if text_addr <= vf < text_end:
                    vfuncs.append(vf)
                    cur += 8
                else:
                    break

            if cname not in results or len(vfuncs) > results[cname].vfunc_count:
                results[cname] = VTableInfo(
                    class_name=cname,
                    typeinfo_vaddr=target,
                    vtable_vaddr=addr + 8,
                    vfunc_count=len(vfuncs),
                    bases=ti_bases.get(target, []),
                    vfuncs=vfuncs,
                )

        return results

    def build_report(self, curated_only: bool = False, include_vfuncs: bool = False) -> dict:
        soname, needed = self.get_dynamic_info()
        vtables = self.extract_rtti_vtables()
        selected_names = (
            [c for c in CURATED_CLASSES if c in vtables] if curated_only else sorted(vtables.keys())
        )

        classes_out = {}
        for name in selected_names:
            vt = vtables[name]
            entry = {
                "typeinfo_rva": f"0x{vt.typeinfo_vaddr:x}",
                "vtable_rva": f"0x{vt.vtable_vaddr:x}",
                "vfunc_count": vt.vfunc_count,
                "bases": [{"name": b, "offset": off} for b, off in vt.bases],
            }
            if include_vfuncs:
                entry["vfuncs_rva"] = [
                    "__cxa_pure_virtual" if vf == self.PURE_VIRTUAL_SENTINEL else f"0x{vf:x}"
                    for vf in vt.vfuncs
                ]
            classes_out[name] = entry

        return {
            "schema_version": 1,
            "platform": "android-arm64",
            "binary": {
                "soname": soname,
                "size_bytes": len(self.data),
                "sha256": hashlib.sha256(self.data).hexdigest(),
                "build_id": self.get_build_id(),
                "has_symtab": ".symtab" in self.sections,
                "dt_needed": needed,
                "sections": {
                    k: {
                        "addr": f"0x{v['addr']:x}",
                        "size": f"0x{v['size']:x}",
                    }
                    for k in (".rodata", ".text", ".data.rel.ro", ".init_array", ".got", ".got.plt")
                    if k in self.sections
                    for v in [self.sections[k]]
                },
            },
            "summary": {
                "total_live_vtables": len(vtables),
                "exported_classes_in_report": len(classes_out),
            },
            "jni_exports": {k: f"0x{v:x}" for k, v in self.get_safe_jni_exports().items()},
            "classes": classes_out,
        }


def _read_uleb128(data: bytes, pos: int) -> Tuple[int, int]:
    result = 0
    shift = 0
    while pos < len(data):
        byte = data[pos]
        pos += 1
        result |= (byte & 0x7F) << shift
        if (byte & 0x80) == 0:
            return result, pos
        shift += 7
    raise ValueError("Truncated ULEB128 in Mach-O load data")


def _read_sleb128(data: bytes, pos: int) -> Tuple[int, int]:
    result = 0
    shift = 0
    byte = 0
    while pos < len(data):
        byte = data[pos]
        pos += 1
        result |= (byte & 0x7F) << shift
        shift += 7
        if (byte & 0x80) == 0:
            if byte & 0x40:
                result |= -(1 << shift)
            return result, pos
    raise ValueError("Truncated SLEB128 in Mach-O load data")


class MachO64Arm64Analyzer:
    """Offline Mach-O 64-bit ARM64 (iOS) RTTI / VTable / Function analyzer."""

    MH_MAGIC_64 = 0xFEEDFACF
    CPU_TYPE_ARM64 = 0x0100000C
    LC_SYMTAB = 0x02
    LC_LOAD_DYLIB = 0x0C
    LC_LOAD_WEAK_DYLIB = 0x80000018
    LC_SEGMENT_64 = 0x19
    LC_UUID = 0x1B
    LC_DYLD_INFO = 0x22
    LC_DYLD_INFO_ONLY = 0x80000022
    LC_FUNCTION_STARTS = 0x26
    LC_ENCRYPTION_INFO_64 = 0x2C
    APPLE_NON_UNIQUE_RTTI_BIT = 1 << 63
    PURE_VIRTUAL_SENTINEL = -1

    def __init__(self, binary_path: Path) -> None:
        self.path = binary_path
        self.data = binary_path.read_bytes()
        if len(self.data) < 32:
            raise ValueError(f"Truncated Mach-O binary: {binary_path}")
        (
            magic,
            cputype,
            self.cpusubtype,
            self.filetype,
            self.ncmds,
            self.sizeofcmds,
            self.flags,
            _,
        ) = struct.unpack_from("<IIIIIIII", self.data, 0)
        if magic != self.MH_MAGIC_64 or cputype != self.CPU_TYPE_ARM64:
            raise ValueError(
                f"Unsupported binary (expected Mach-O 64-bit ARM64): {binary_path} "
                f"(magic=0x{magic:x}, cputype=0x{cputype:x})"
            )

        self.base_vmaddr: int = 0
        self.uuid: str = ""
        self.cryptid: int = 0
        self.dylibs: List[str] = []
        self.segments: List[dict] = []
        self.macho_sections: Dict[Tuple[str, str], dict] = {}
        self.sections: Dict[str, dict] = {}
        self._dyld_info: Optional[Tuple[int, ...]] = None
        self._fn_starts: Optional[Tuple[int, int]] = None
        self._symtab: Optional[Tuple[int, int, int, int]] = None
        self._rebased_rvas: Optional[Dict[int, int]] = None
        self._bound_rvas: Optional[Dict[int, str]] = None
        self._parse_load_commands()

    def _parse_load_commands(self) -> None:
        off = 32
        for _ in range(self.ncmds):
            cmd, cmdsize = struct.unpack_from("<II", self.data, off)
            if cmd == self.LC_SEGMENT_64:
                segname = self.data[off + 8 : off + 24].split(b"\x00", 1)[0].decode("ascii", errors="replace")
                vmaddr, vmsize, fileoff, filesize, maxprot, initprot, nsects, sflags = struct.unpack_from(
                    "<QQQQIIII", self.data, off + 24
                )
                if segname == "__TEXT":
                    self.base_vmaddr = vmaddr
                self.segments.append({
                    "name": segname,
                    "vmaddr": vmaddr,
                    "vmsize": vmsize,
                    "fileoff": fileoff,
                    "filesize": filesize,
                    "maxprot": maxprot,
                    "initprot": initprot,
                    "flags": sflags,
                })
                soff = off + 72
                for _ in range(nsects):
                    sectname = self.data[soff : soff + 16].split(b"\x00", 1)[0].decode("ascii", errors="replace")
                    ssegname = self.data[soff + 16 : soff + 32].split(b"\x00", 1)[0].decode("ascii", errors="replace")
                    addr, size, foff, align, reloff, nreloc, stype, r1, r2, r3 = struct.unpack_from(
                        "<QQIIIIIIII", self.data, soff + 32
                    )
                    self.macho_sections[(ssegname, sectname)] = {
                        "segname": ssegname,
                        "sectname": sectname,
                        "vmaddr": addr,
                        "size": size,
                        "offset": foff,
                        "align": align,
                        "stype": stype,
                        "reserved1": r1,
                        "reserved2": r2,
                    }
                    soff += 80
            elif cmd == self.LC_UUID:
                self.uuid = self.data[off + 8 : off + 24].hex()
            elif cmd in (self.LC_DYLD_INFO, self.LC_DYLD_INFO_ONLY):
                self._dyld_info = struct.unpack_from("<IIIIIIIIII", self.data, off + 8)
            elif cmd == self.LC_FUNCTION_STARTS:
                self._fn_starts = struct.unpack_from("<II", self.data, off + 8)
            elif cmd == self.LC_ENCRYPTION_INFO_64:
                _, _, self.cryptid = struct.unpack_from("<III", self.data, off + 8)
            elif cmd == self.LC_SYMTAB:
                self._symtab = struct.unpack_from("<IIII", self.data, off + 8)
            elif cmd in (self.LC_LOAD_DYLIB, self.LC_LOAD_WEAK_DYLIB):
                stroff = struct.unpack_from("<I", self.data, off + 8)[0]
                name = self.data[off + stroff : off + cmdsize].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
                self.dylibs.append(name)
            off += cmdsize

        # Build canonical ELF-compatible section aliases in RVA space (addr = vmaddr - base_vmaddr)
        def _alias(key: Tuple[str, str], elf_name: str, flags: int = 0) -> None:
            sec = self.macho_sections.get(key)
            if not sec:
                return
            self.sections[elf_name] = {
                "type": 1,
                "flags": flags,
                "addr": sec["vmaddr"] - self.base_vmaddr,
                "offset": sec["offset"],
                "size": sec["size"],
                "link": 0,
                "entsize": 0,
            }

        _alias(("__TEXT", "__text"), ".text", flags=6)
        _alias(("__TEXT", "__stubs"), ".plt", flags=6)
        for key, sec in self.macho_sections.items():
            self.sections[f"{key[0]},{key[1]}"] = {
                "type": 1,
                "flags": 6 if key[0] == "__TEXT" and key[1] in ("__text", "__stubs") else 2,
                "addr": sec["vmaddr"] - self.base_vmaddr,
                "offset": sec["offset"],
                "size": sec["size"],
                "link": 0,
                "entsize": 0,
            }

        # Combine __TEXT,__const and __TEXT,__cstring into a contiguous .rodata view
        ro_parts = [
            sec for k in (("__TEXT", "__const"), ("__TEXT", "__cstring"))
            if (sec := self.macho_sections.get(k)) is not None
        ]
        if ro_parts:
            ro_start_vm = min(s["vmaddr"] for s in ro_parts)
            ro_end_vm = max(s["vmaddr"] + s["size"] for s in ro_parts)
            ro_start_off = min(s["offset"] for s in ro_parts)
            ro_end_off = max(s["offset"] + s["size"] for s in ro_parts)
            if ro_end_vm - ro_start_vm == ro_end_off - ro_start_off:
                self.sections[".rodata"] = {
                    "type": 1,
                    "flags": 2,
                    "addr": ro_start_vm - self.base_vmaddr,
                    "offset": ro_start_off,
                    "size": ro_end_vm - ro_start_vm,
                    "link": 0,
                    "entsize": 0,
                }
            else:
                _alias(("__TEXT", "__const"), ".rodata", flags=2)

        if ("__DATA_CONST", "__const") in self.macho_sections:
            _alias(("__DATA_CONST", "__const"), ".data.rel.ro", flags=3)
        elif ("__DATA", "__const") in self.macho_sections:
            _alias(("__DATA", "__const"), ".data.rel.ro", flags=3)

    def _vmaddr_to_fileoff(self, vmaddr: int) -> Optional[int]:
        for seg in self.segments:
            if seg["vmaddr"] <= vmaddr < seg["vmaddr"] + seg["filesize"]:
                return seg["fileoff"] + (vmaddr - seg["vmaddr"])
        return None

    def _ensure_dyld_tables(self) -> None:
        if self._rebased_rvas is not None and self._bound_rvas is not None:
            return
        rebased: Dict[int, int] = {}
        bound: Dict[int, str] = {}
        if self._dyld_info is None:
            self._rebased_rvas = rebased
            self._bound_rvas = bound
            return

        rebase_off, rebase_size, bind_off, bind_size = self._dyld_info[:4]
        lazy_bind_off, lazy_bind_size = self._dyld_info[6], self._dyld_info[7]

        def record_rebase(seg_idx: int, seg_off: int) -> None:
            if not (0 <= seg_idx < len(self.segments)):
                return
            seg = self.segments[seg_idx]
            if not (0 <= seg_off <= seg["filesize"] - 8):
                return
            vm = seg["vmaddr"] + seg_off
            fo = seg["fileoff"] + seg_off
            raw = struct.unpack_from("<Q", self.data, fo)[0]
            clean = raw & ~self.APPLE_NON_UNIQUE_RTTI_BIT
            if clean >= self.base_vmaddr:
                target = clean - self.base_vmaddr
                if raw & self.APPLE_NON_UNIQUE_RTTI_BIT:
                    target |= self.APPLE_NON_UNIQUE_RTTI_BIT
                rebased[vm - self.base_vmaddr] = target

        p, end = rebase_off, rebase_off + rebase_size
        seg_idx = 0
        seg_off = 0
        while p < end:
            b = self.data[p]
            p += 1
            op, imm = b & 0xF0, b & 0x0F
            if op == 0x00:
                break
            elif op == 0x10:
                pass
            elif op == 0x20:
                seg_idx = imm
                seg_off, p = _read_uleb128(self.data, p)
            elif op == 0x30:
                delta, p = _read_uleb128(self.data, p)
                seg_off = (seg_off + delta) & 0xFFFFFFFFFFFFFFFF
            elif op == 0x40:
                seg_off += imm * 8
            elif op == 0x50:
                for _ in range(imm):
                    record_rebase(seg_idx, seg_off)
                    seg_off += 8
            elif op == 0x60:
                cnt, p = _read_uleb128(self.data, p)
                for _ in range(cnt):
                    record_rebase(seg_idx, seg_off)
                    seg_off += 8
            elif op == 0x70:
                skip, p = _read_uleb128(self.data, p)
                record_rebase(seg_idx, seg_off)
                seg_off += 8 + skip
            elif op == 0x80:
                cnt, p = _read_uleb128(self.data, p)
                skip, p = _read_uleb128(self.data, p)
                for _ in range(cnt):
                    record_rebase(seg_idx, seg_off)
                    seg_off += 8 + skip
            else:
                raise ValueError(f"Unknown Mach-O rebase opcode 0x{op:x}")

        def parse_bind_stream(start_off: int, size: int, stop_on_done: bool) -> None:
            bp, bend = start_off, start_off + size
            bseg_idx = 0
            bseg_off = 0
            sym_name = ""
            while bp < bend:
                b = self.data[bp]
                bp += 1
                op, imm = b & 0xF0, b & 0x0F
                if op == 0x00:
                    if stop_on_done:
                        break
                    continue
                elif op == 0x10:
                    pass
                elif op == 0x20:
                    _, bp = _read_uleb128(self.data, bp)
                elif op == 0x30:
                    pass
                elif op == 0x40:
                    nul = self.data.index(b"\x00", bp)
                    sym_name = self.data[bp:nul].decode("ascii", errors="replace")
                    bp = nul + 1
                elif op == 0x50:
                    pass
                elif op == 0x60:
                    _, bp = _read_sleb128(self.data, bp)
                elif op == 0x70:
                    bseg_idx = imm
                    bseg_off, bp = _read_uleb128(self.data, bp)
                elif op == 0x80:
                    delta, bp = _read_sleb128(self.data, bp)
                    bseg_off = (bseg_off + delta) & 0xFFFFFFFFFFFFFFFF
                elif op == 0x90:
                    if 0 <= bseg_idx < len(self.segments):
                        bound[self.segments[bseg_idx]["vmaddr"] + bseg_off - self.base_vmaddr] = sym_name
                    bseg_off += 8
                elif op == 0xA0:
                    delta, bp = _read_uleb128(self.data, bp)
                    if 0 <= bseg_idx < len(self.segments):
                        bound[self.segments[bseg_idx]["vmaddr"] + bseg_off - self.base_vmaddr] = sym_name
                    bseg_off += 8 + delta
                elif op == 0xB0:
                    if 0 <= bseg_idx < len(self.segments):
                        bound[self.segments[bseg_idx]["vmaddr"] + bseg_off - self.base_vmaddr] = sym_name
                    bseg_off += 8 + imm * 8
                elif op == 0xC0:
                    cnt, bp = _read_uleb128(self.data, bp)
                    skip, bp = _read_uleb128(self.data, bp)
                    for _ in range(cnt):
                        if 0 <= bseg_idx < len(self.segments):
                            bound[self.segments[bseg_idx]["vmaddr"] + bseg_off - self.base_vmaddr] = sym_name
                        bseg_off += 8 + skip
                else:
                    raise ValueError(f"Unknown Mach-O bind opcode 0x{op:x}")

        parse_bind_stream(bind_off, bind_size, stop_on_done=True)
        if lazy_bind_size:
            parse_bind_stream(lazy_bind_off, lazy_bind_size, stop_on_done=False)

        self._rebased_rvas = rebased
        self._bound_rvas = bound

    def get_build_id(self) -> str:
        return self.uuid

    def read_section_at(self, name: str, address: int, size: int) -> bytes:
        section = self.sections.get(name)
        if section is not None:
            delta = address - section["addr"]
            offset = section["offset"] + delta
            if size >= 0 and 0 <= delta <= section["size"] - size and 0 <= offset <= len(self.data) - size:
                return self.data[offset : offset + size]
        raise ValueError(f"Mach-O range 0x{address:x}+{size} is outside file-backed {name}")

    def read_code_at(self, address: int, size: int, *, sections: tuple[str, ...] = (".text", ".plt")) -> bytes:
        if address > 0 and address % 4 == 0 and size > 0:
            for name in sections:
                section = self.sections.get(name)
                if section and (section["flags"] & 4) and section["addr"] <= address < section["addr"] + section["size"]:
                    return self.read_section_at(name, address, size)
        raise ValueError(f"Mach-O RVA 0x{address:x}+{size} is outside executable {' or '.join(sections)}")

    def same_loaded_image(self, other: object) -> bool:
        return False

    def get_relative_relocations(self) -> Dict[int, int]:
        self._ensure_dyld_tables()
        assert self._rebased_rvas is not None
        return {k: (v & ~self.APPLE_NON_UNIQUE_RTTI_BIT) for k, v in self._rebased_rvas.items()}

    def get_bound_symbols(self) -> Dict[int, str]:
        self._ensure_dyld_tables()
        assert self._bound_rvas is not None
        return dict(self._bound_rvas)

    def get_function_ranges(self) -> Dict[int, int]:
        text = self.sections.get(".text")
        if not text or not self._fn_starts:
            return {}
        fn_off, fn_size = self._fn_starts
        text_start = text["addr"]
        text_end = text_start + text["size"]
        starts: List[int] = []
        p, end = fn_off, fn_off + fn_size
        cur = 0
        while p < end:
            delta, p = _read_uleb128(self.data, p)
            if delta == 0:
                break
            cur += delta
            if text_start <= cur < text_end and cur % 4 == 0:
                starts.append(cur)
        ranges: Dict[int, int] = {}
        for idx, start in enumerate(starts):
            stop = starts[idx + 1] if idx + 1 < len(starts) else text_end
            span = stop - start
            if span >= 4 and span % 4 == 0:
                ranges[start] = span
        return ranges

    def get_dynamic_info(self) -> Tuple[Optional[str], List[str]]:
        return self.path.name, list(self.dylibs)

    def get_safe_jni_exports(self) -> Dict[str, int]:
        return {}

    def extract_rtti_vtables(self) -> Dict[str, VTableInfo]:
        self._ensure_dyld_tables()
        assert self._rebased_rvas is not None and self._bound_rvas is not None

        ro = self.sections.get(".rodata")
        dr = self.sections.get(".data.rel.ro")
        text = self.sections.get(".text")
        if not ro or not dr or not text:
            return {}

        rodata = self.data[ro["offset"] : ro["offset"] + ro["size"]]
        ro_addr, ro_end = ro["addr"], ro["addr"] + ro["size"]
        dr_addr, dr_end, dr_off = dr["addr"], dr["addr"] + dr["size"], dr["offset"]
        text_addr, text_end = text["addr"], text["addr"] + text["size"]

        dr_ptrs: Dict[int, int] = {}
        pure_virtual_slots = set()
        for r_off, tgt in self._rebased_rvas.items():
            if dr_addr <= r_off < dr_end:
                dr_ptrs[r_off] = tgt & ~self.APPLE_NON_UNIQUE_RTTI_BIT
        for b_off, sym in self._bound_rvas.items():
            if dr_addr <= b_off < dr_end and sym in ("___cxa_pure_virtual", "__cxa_pure_virtual"):
                pure_virtual_slots.add(b_off)

        # 1. Discover typeinfo structs: [ti + 8] points to valid Itanium _ZTS in __TEXT,__const/.rodata
        ti_to_name: Dict[int, str] = {}
        for addr, target in dr_ptrs.items():
            if ro_addr <= target < ro_end:
                s = read_cstr(rodata, target - ro_addr)
                cname = is_valid_itanium_rtti_name(s)
                if cname:
                    ti_to_name[addr - 8] = cname

        # 2. Extract SI and VMI base classes
        ti_bases: Dict[int, List[Tuple[str, int]]] = {}
        for ti in ti_to_name:
            b1 = dr_ptrs.get(ti + 16, 0)
            if b1 in ti_to_name:
                ti_bases[ti] = [(ti_to_name[b1], 0)]
            else:
                file_off = dr_off + (ti + 16 - dr_addr)
                if 0 <= file_off <= len(self.data) - 8:
                    _, base_cnt = struct.unpack_from("<II", self.data, file_off)
                    if 1 <= base_cnt <= 24:
                        bases: List[Tuple[str, int]] = []
                        valid = True
                        for idx in range(base_cnt):
                            bti = dr_ptrs.get(ti + 24 + idx * 16, 0)
                            if bti not in ti_to_name:
                                valid = False
                                break
                            boff_file = dr_off + (ti + 32 + idx * 16 - dr_addr)
                            offset_flags = struct.unpack_from("<q", self.data, boff_file)[0]
                            byte_offset = offset_flags >> 8
                            bases.append((ti_to_name[bti], byte_offset))
                        if valid and bases:
                            ti_bases[ti] = bases

        # 3. Discover primary vtables (offset_to_top == 0)
        results: Dict[str, VTableInfo] = {}
        for addr, target in dr_ptrs.items():
            if target not in ti_to_name:
                continue
            first_vfunc = dr_ptrs.get(addr + 8, 0)
            if not (text_addr <= first_vfunc < text_end or (addr + 8) in pure_virtual_slots):
                continue

            ott_file = dr_off + (addr - 8 - dr_addr)
            offset_to_top = struct.unpack_from("<q", self.data, ott_file)[0] if ott_file >= 0 else 0
            if offset_to_top != 0:
                continue

            cname = ti_to_name[target]
            vfuncs: List[int] = []
            cur = addr + 8
            while cur + 8 <= dr_end:
                if cur in pure_virtual_slots:
                    vfuncs.append(self.PURE_VIRTUAL_SENTINEL)
                    cur += 8
                    continue
                vf = dr_ptrs.get(cur, 0)
                if text_addr <= vf < text_end:
                    vfuncs.append(vf)
                    cur += 8
                else:
                    break

            if cname not in results or len(vfuncs) > results[cname].vfunc_count:
                results[cname] = VTableInfo(
                    class_name=cname,
                    typeinfo_vaddr=target,
                    vtable_vaddr=addr + 8,
                    vfunc_count=len(vfuncs),
                    bases=ti_bases.get(target, []),
                    vfuncs=vfuncs,
                )

        return results

    def build_report(self, curated_only: bool = False, include_vfuncs: bool = False) -> dict:
        soname, needed = self.get_dynamic_info()
        vtables = self.extract_rtti_vtables()
        selected_names = (
            [c for c in CURATED_CLASSES if c in vtables] if curated_only else sorted(vtables.keys())
        )
        classes_out = {}
        for name in selected_names:
            vt = vtables[name]
            entry = {
                "typeinfo_rva": f"0x{vt.typeinfo_vaddr:x}",
                "vtable_rva": f"0x{vt.vtable_vaddr:x}",
                "vfunc_count": vt.vfunc_count,
                "bases": [{"name": b, "offset": off} for b, off in vt.bases],
            }
            if include_vfuncs:
                entry["vfuncs_rva"] = [
                    "__cxa_pure_virtual" if vf == self.PURE_VIRTUAL_SENTINEL else f"0x{vf:x}"
                    for vf in vt.vfuncs
                ]
            classes_out[name] = entry

        return {
            "schema_version": 1,
            "platform": "ios-arm64",
            "binary": {
                "soname": soname,
                "size_bytes": len(self.data),
                "sha256": hashlib.sha256(self.data).hexdigest(),
                "build_id": self.get_build_id(),
                "cryptid": self.cryptid,
                "has_symtab": self._symtab is not None,
                "dt_needed": needed,
                "sections": {
                    k: {"addr": f"0x{v['addr']:x}", "size": f"0x{v['size']:x}"}
                    for k in (".rodata", ".text", ".data.rel.ro", ".plt")
                    if k in self.sections
                    for v in [self.sections[k]]
                },
            },
            "summary": {
                "total_live_vtables": len(vtables),
                "exported_classes_in_report": len(classes_out),
            },
            "jni_exports": {},
            "classes": classes_out,
        }


def open_binary_analyzer(binary_path: Path) -> Elf64AArch64Analyzer | MachO64Arm64Analyzer:
    """Open either an Android ELF64 AArch64 .so or an iOS Mach-O 64-bit ARM64 executable."""
    head = binary_path.read_bytes()[:4]
    if head == b"\x7fELF":
        return Elf64AArch64Analyzer(binary_path)
    if len(head) == 4 and struct.unpack("<I", head)[0] == MachO64Arm64Analyzer.MH_MAGIC_64:
        return MachO64Arm64Analyzer(binary_path)
    raise ValueError(f"Unsupported binary format (expected ELF64 LE or Mach-O 64-bit ARM64): {binary_path}")


def migrate_bindings(old: dict, new: dict, base_profile: Path, new_binary: Path) -> tuple[dict, dict]:
    profile = json.loads(base_profile.read_bytes())
    if "review_required" in profile:
        raise ValueError("Base profile draft requires review")
    old_id = old["binary"]["build_id"].lower()
    new_id = new["binary"]["build_id"].lower()
    if (profile["schema_version"] != 2 or not old_id or profile["build_id"].lower() != old_id or
            profile["platform"] != old["platform"] or profile["platform"] != new["platform"] or
            profile["arch"] != "arm64-v8a"):
        raise ValueError("Base profile does not match the source RTTI report or ARM64 target")
    elf = Elf64AArch64Analyzer(new_binary)
    if (not new_id or new_id != elf.get_build_id().lower() or
            new["binary"]["sha256"].lower() != hashlib.sha256(elf.data).hexdigest()):
        raise ValueError("Target ELF does not match the destination RTTI report")

    image = RelocationImage(elf)
    status = {}
    symbols = {}
    for name, entry in sorted(profile["symbols"].items()):
        evidence, rva = image.resolve(entry)
        status[name] = {"evidence": evidence, "old_rva": entry.get("rva"),
                        "new_rva": hex(rva) if rva is not None else None}
        if rva is not None:
            symbols[name] = {"rva": hex(rva), "bytes": entry["bytes"], "relocation": entry["relocation"]}
        elif evidence != "unseeded":
            symbols[name] = {"disabled": True}

    draft = {
        "schema_version": 2,
        "review_required": True,
        "profile_id": f"{profile['platform']}-{new_id[:8]}-draft",
        "platform": profile["platform"],
        "arch": profile["arch"],
        "build_id": new_id,
        "symbols": symbols,
    }
    return status, draft


def write_json(path: Path, value: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def diff_reports(old_path: Path, new_path: Path, *, base_profile: Path | None = None,
                 new_binary: Path | None = None, migration_report: Path | None = None,
                 profile_draft: Path | None = None) -> int:
    old = json.loads(old_path.read_text(encoding="utf-8"))
    new = json.loads(new_path.read_text(encoding="utf-8"))

    print(f"Old Build-ID: {old['binary']['build_id']} ({old['summary']['total_live_vtables']} vtables)")
    print(f"New Build-ID: {new['binary']['build_id']} ({new['summary']['total_live_vtables']} vtables)")

    old_cls = old["classes"]
    new_cls = new["classes"]
    added = sorted(set(new_cls) - set(old_cls))
    removed = sorted(set(old_cls) - set(new_cls))
    changed_vcount = []

    for name in sorted(set(old_cls) & set(new_cls)):
        oc, nc = old_cls[name]["vfunc_count"], new_cls[name]["vfunc_count"]
        if oc != nc:
            changed_vcount.append((name, oc, nc))

    print(f"\nAdded classes ({len(added)}): {added[:20]}")
    print(f"Removed classes ({len(removed)}): {removed[:20]}")
    print(f"VTable slot count changed ({len(changed_vcount)}):")
    for name, oc, nc in changed_vcount:
        print(f"  {name}: {oc} -> {nc} (delta {nc - oc:+d})")

    report = {
        "old_build_id": old["binary"]["build_id"],
        "new_build_id": new["binary"]["build_id"],
        "added_classes": added,
        "removed_classes": removed,
        "vtable_count_changes": [{"name": name, "old": oc, "new": nc} for name, oc, nc in changed_vcount],
    }
    if base_profile and new_binary:
        status, draft = migrate_bindings(old, new, base_profile, new_binary)
        report["bindings"] = status
        confirmed = sum(entry["new_rva"] is not None for entry in status.values())
        print(f"Verified bindings ({confirmed}/{len(status)})")
        if profile_draft:
            write_json(profile_draft, draft)
    if migration_report:
        write_json(migration_report, report)

    return 1 if (removed or changed_vcount) else 0


def main() -> int:
    parser = argparse.ArgumentParser(description="ArkModLoader RTTI/VTable baseline dumper & differ")
    parser.add_argument("binary", nargs="?", help="Path to libcocos2dcpp.so")
    parser.add_argument("--out", "-o", help="Output JSON path")
    parser.add_argument("--curated", action="store_true", help="Only include curated ModLoader classes")
    parser.add_argument("--with-vfuncs", action="store_true", help="Include every vtable function RVA")
    parser.add_argument("--diff", nargs=2, metavar=("OLD_JSON", "NEW_JSON"), help="Diff two JSON dumps")
    parser.add_argument("--migration-report", type=Path, help="Write the RTTI and binding migration report")
    parser.add_argument("--base-profile", type=Path, help="Schema v2 source profile for --diff")
    parser.add_argument("--new-binary", type=Path, help="Target ARM64 ELF corresponding to the new RTTI report")
    parser.add_argument("--profile-draft", type=Path, help="Write a target Schema v2 profile draft for review")
    args = parser.parse_args()

    migration_options = (args.migration_report, args.base_profile, args.new_binary, args.profile_draft)
    if args.diff:
        if bool(args.base_profile) != bool(args.new_binary) or (args.profile_draft and not args.base_profile):
            parser.error("Binding migration and profile drafts require --base-profile and --new-binary")
        old_path, new_path = map(Path, args.diff)
        inputs = {path.resolve() for path in (old_path, new_path, args.base_profile, args.new_binary) if path}
        outputs = [path.resolve() for path in (args.profile_draft, args.migration_report) if path]
        if inputs.intersection(outputs) or len(set(outputs)) != len(outputs):
            parser.error("Migration outputs must have distinct paths outside the input files")
        try:
            return diff_reports(old_path, new_path, base_profile=args.base_profile, new_binary=args.new_binary,
                                migration_report=args.migration_report, profile_draft=args.profile_draft)
        except (OSError, ValueError, TypeError, KeyError, struct.error) as exc:
            parser.error(str(exc))

    if any(migration_options):
        parser.error("Migration options require --diff")

    if not args.binary:
        parser.error("Provide a binary path or --diff OLD NEW")

    analyzer = open_binary_analyzer(Path(args.binary))
    report = analyzer.build_report(curated_only=args.curated, include_vfuncs=args.with_vfuncs)
    if args.out:
        out_path = Path(args.out)
        write_json(out_path, report)
        print(
            f"Wrote baseline report to {out_path} "
            f"(build_id={report['binary']['build_id']}, "
            f"total_vtables={report['summary']['total_live_vtables']}, "
            f"exported={report['summary']['exported_classes_in_report']})"
        )
    else:
        print(json.dumps(report, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
