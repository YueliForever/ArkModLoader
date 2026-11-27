#!/usr/bin/env python3
"""
ArkModLoader AArch64 Annotated Slot / Function Inspector.

Zero-IDA static inspection tool powered by NDK llvm-objdump + ELF metadata:
  - Annotates BL calls to PLT / exported symbols (e.g. AAssetManager_open, fopen, stat, libc++)
  - Annotates ADRP + ADD references to .rodata string literals
  - Summarizes every virtual slot of a class in one clean table
"""

from __future__ import annotations

import argparse
import re
import struct
import subprocess
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

from disasm_vtable import find_llvm_objdump
from dump_rtti import Elf64AArch64Analyzer, read_cstr


def build_plt_and_export_map(analyzer: Elf64AArch64Analyzer) -> Dict[int, str]:
    sym_map: Dict[int, str] = {}
    dynsym = analyzer.sections[".dynsym"]
    dynstr_sh = analyzer.sections[".dynstr"]
    dynstr = analyzer.data[dynstr_sh["offset"] : dynstr_sh["offset"] + dynstr_sh["size"]]

    # 1. Exported dynamic symbols
    sym_names: List[str] = []
    for off in range(dynsym["offset"], dynsym["offset"] + dynsym["size"], 24):
        st_name, _, _, st_shndx, st_value, _ = struct.unpack_from("<IBBHQQ", analyzer.data, off)
        name = read_cstr(dynstr, st_name)
        sym_names.append(name)
        if st_shndx != 0 and st_value != 0 and name:
            sym_map[st_value] = name

    # 2. Map .rela.plt entries -> .plt stub addresses
    # On AArch64 LLD: PLT[0] is 32 bytes (header), each subsequent PLT[i] is 16 bytes
    if ".rela.plt" in analyzer.sections and ".plt" in analyzer.sections:
        rela_plt = analyzer.sections[".rela.plt"]
        plt_sec = analyzer.sections[".plt"]
        idx = 0
        for off in range(rela_plt["offset"], rela_plt["offset"] + rela_plt["size"], 24):
            _, r_info, _ = struct.unpack_from("<QQq", analyzer.data, off)
            sym_idx = r_info >> 32
            if 0 < sym_idx < len(sym_names):
                plt_addr = plt_sec["addr"] + 32 + idx * 16
                sym_map[plt_addr] = f"{sym_names[sym_idx]}@plt"
            idx += 1

    return sym_map


def inspect_function_summary(
    analyzer: Elf64AArch64Analyzer,
    sym_map: Dict[int, str],
    rva: int,
    max_insns: int = 180,
) -> Tuple[List[str], List[str], int]:
    """Scans up to max_insns AArch64 instructions from rva until RET (or limit)."""
    text = analyzer.sections[".text"]
    ro = analyzer.sections[".rodata"]
    rodata = analyzer.data[ro["offset"] : ro["offset"] + ro["size"]]
    ro_start, ro_end = ro["addr"], ro["addr"] + ro["size"]

    if not (text["addr"] <= rva < text["addr"] + text["size"]):
        return [], [], 0

    file_off = text["offset"] + (rva - text["addr"])
    avail = min(max_insns, (text["addr"] + text["size"] - rva) // 4)
    insns = struct.unpack_from(f"<{avail}I", analyzer.data, file_off)

    calls: List[str] = []
    strings: List[str] = []
    reg_page: Dict[int, int] = {}
    scanned = 0

    for i, ins in enumerate(insns):
        pc = rva + i * 4
        scanned = i + 1

        # ADRP Xd, page
        if (ins & 0x9F000000) == 0x90000000:
            rd = ins & 0x1F
            immlo = (ins >> 29) & 0x3
            immhi = (ins >> 5) & 0x7FFFF
            imm = (immhi << 2) | immlo
            if imm & (1 << 20):
                imm -= 1 << 21
            reg_page[rd] = (pc & ~0xFFF) + (imm << 12)
            continue

        # ADD Xd, Xn, #imm12
        if (ins & 0xFFC00000) == 0x91000000:
            rd = ins & 0x1F
            rn = (ins >> 5) & 0x1F
            imm12 = (ins >> 10) & 0xFFF
            if rn in reg_page:
                addr = reg_page[rn] + imm12
                if ro_start <= addr < ro_end:
                    s = read_cstr(rodata, addr - ro_start)
                    if s and len(s) <= 120 and all(32 <= ord(c) < 127 or c in "\n\t" for c in s):
                        if s not in strings:
                            strings.append(s)
            if rd in reg_page and rd != rn:
                del reg_page[rd]
            continue

        # BL / B imm26
        op6 = (ins >> 26) & 0x3F
        if op6 in (0x25, 0x05):  # BL or tail-call B
            imm26 = ins & 0x3FFFFFF
            if imm26 & (1 << 25):
                imm26 -= 1 << 26
            target = pc + (imm26 << 2)
            if target in sym_map:
                tag = sym_map[target]
                if tag not in calls:
                    calls.append(tag)
            elif op6 == 0x25:
                tag = f"sub_{target:x}"
                if len(calls) < 8 and tag not in calls:
                    calls.append(tag)
            if op6 == 0x05 and i >= 1 and target in sym_map:
                break
            continue

        # RET (0xd65f03c0)
        if ins == 0xD65F03C0:
            break

    return calls, strings, scanned


def cmd_summarize_vtable(analyzer: Elf64AArch64Analyzer, class_name: str, base_name: Optional[str]) -> int:
    vtables = analyzer.extract_rtti_vtables()
    if class_name not in vtables:
        print(f"[ERROR] Class not found: {class_name}", file=sys.stderr)
        return 1
    vt = vtables[class_name]
    base_vt = vtables.get(base_name) if base_name else (vtables.get(vt.bases[0][0]) if vt.bases else None)
    sym_map = build_plt_and_export_map(analyzer)

    print(f"=== {class_name} (vtable=0x{vt.vtable_vaddr:x}, {vt.vfunc_count} slots) ===")
    for idx, fn in enumerate(vt.vfuncs):
        ov = ""
        if base_vt and idx < len(base_vt.vfuncs) and base_vt.vfuncs[idx] != fn:
            ov = "[OVR]"
        elif base_vt and idx >= len(base_vt.vfuncs):
            ov = "[NEW]"
        if fn == -1:
            print(f"  [{idx:3d}] (+0x{idx*8:03x}) {ov:5s} __cxa_pure_virtual")
            continue
        calls, strs, nins = inspect_function_summary(analyzer, sym_map, fn)
        s_str = f" strs={strs[:4]}" if strs else ""
        c_str = f" calls={calls[:5]}" if calls else ""
        print(f"  [{idx:3d}] (+0x{idx*8:03x}) {ov:5s} 0x{fn:08x} ({nins:3d}i){c_str}{s_str}")
    return 0


def cmd_annotated_disasm(analyzer: Elf64AArch64Analyzer, rva: int, length: int) -> int:
    objdump = find_llvm_objdump()
    if not objdump:
        print("[ERROR] llvm-objdump not found", file=sys.stderr)
        return 1
    sym_map = build_plt_and_export_map(analyzer)
    ro = analyzer.sections[".rodata"]
    rodata = analyzer.data[ro["offset"] : ro["offset"] + ro["size"]]
    ro_start, ro_end = ro["addr"], ro["addr"] + ro["size"]

    res = subprocess.run(
        [
            objdump,
            "-d",
            "--arch-name=aarch64",
            f"--start-address=0x{rva:x}",
            f"--stop-address=0x{rva + length:x}",
            str(analyzer.path),
        ],
        capture_output=True,
        text=True,
    )
    reg_page: Dict[str, int] = {}
    for line in res.stdout.splitlines():
        ann = []
        m_adrp = re.search(r"adrp\s+(x\d+),\s+0x([0-9a-fA-F]+)", line)
        if m_adrp:
            reg_page[m_adrp.group(1)] = int(m_adrp.group(2), 16)
        m_add = re.search(r"add\s+(x\d+),\s+(x\d+),\s+#0x([0-9a-fA-F]+)", line)
        if m_add and m_add.group(2) in reg_page:
            addr = reg_page[m_add.group(2)] + int(m_add.group(3), 16)
            if ro_start <= addr < ro_end:
                s = read_cstr(rodata, addr - ro_start)
                if s:
                    ann.append(f'str="{s[:80]}"')
        m_bl = re.search(r"\b(?:bl|b)\s+0x([0-9a-fA-F]+)", line)
        if m_bl:
            t = int(m_bl.group(1), 16)
            if t in sym_map:
                ann.append(sym_map[t])
        suffix = f"   ; {', '.join(ann)}" if ann else ""
        print(line + suffix)
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Annotated AArch64 vtable/function inspector")
    parser.add_argument("binary", type=Path)
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_vt = sub.add_parser("vtable", help="Summarize all virtual slots of a class")
    p_vt.add_argument("class_name")
    p_vt.add_argument("--base", default=None)

    p_d = sub.add_parser("disasm", help="Annotated disassembly of an RVA range")
    p_d.add_argument("rva")
    p_d.add_argument("--len", type=int, default=256)

    args = parser.parse_args()
    analyzer = Elf64AArch64Analyzer(args.binary)
    if args.cmd == "vtable":
        return cmd_summarize_vtable(analyzer, args.class_name, args.base)
    if args.cmd == "disasm":
        return cmd_annotated_disasm(analyzer, int(args.rva, 16), args.len)
    return 1


if __name__ == "__main__":
    sys.exit(main())
