#!/usr/bin/env python3
"""
ArkModLoader Static VTable Override Diff & ARM64 Disassembly Inspector.

Uses Android NDK's llvm-objdump (zero IDA dependency) to:
  1. Compare a derived class's vtable slots against its base class (find overridden methods).
  2. Disassemble a specific virtual slot or RVA range.
  3. Locate AArch64 ADRP+ADD xrefs to any .rodata string anchor (e.g., "songs/songlist").
"""

from __future__ import annotations

import argparse
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path
from typing import List, Optional

from dump_rtti import Elf64AArch64Analyzer


def find_llvm_objdump() -> Optional[str]:
    found = shutil.which("llvm-objdump")
    if found:
        return found
    sdk = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT") or r"D:\WorkingTable\AndroidSDK\Sdk"
    ndk_root = Path(sdk) / "ndk"
    if ndk_root.is_dir():
        for ver in sorted(ndk_root.iterdir(), reverse=True):
            cand = ver / "toolchains" / "llvm" / "prebuilt" / "windows-x86_64" / "bin" / "llvm-objdump.exe"
            if cand.is_file():
                return str(cand)
            cand_linux = ver / "toolchains" / "llvm" / "prebuilt" / "linux-x86_64" / "bin" / "llvm-objdump"
            if cand_linux.is_file():
                return str(cand_linux)
    return None


def cmd_vtable_diff(analyzer: Elf64AArch64Analyzer, derived_name: str, base_name: Optional[str]) -> int:
    vtables = analyzer.extract_rtti_vtables()
    if derived_name not in vtables:
        print(f"[ERROR] Class not found: {derived_name}", file=sys.stderr)
        return 1
    d = vtables[derived_name]
    if base_name is None:
        if not d.bases:
            print(f"[ERROR] {derived_name} has no single/primary base in RTTI", file=sys.stderr)
            return 1
        base_name = d.bases[0][0]
    if base_name not in vtables:
        print(f"[ERROR] Base class not found: {base_name}", file=sys.stderr)
        return 1
    b = vtables[base_name]

    print(f"Derived: {derived_name} (vtable=0x{d.vtable_vaddr:x}, slots={d.vfunc_count})")
    print(f"Base:    {base_name} (vtable=0x{b.vtable_vaddr:x}, slots={b.vfunc_count})")
    print("\n--- Overridden slots (within base range) ---")
    common = min(len(d.vfuncs), len(b.vfuncs))
    overrides = 0
    for idx in range(common):
        if d.vfuncs[idx] != b.vfuncs[idx]:
            b_str = "__cxa_pure_virtual" if b.vfuncs[idx] == -1 else f"0x{b.vfuncs[idx]:08x}"
            d_str = "__cxa_pure_virtual" if d.vfuncs[idx] == -1 else f"0x{d.vfuncs[idx]:08x}"
            print(f"  slot[{idx:3d}] (+0x{idx*8:03x}): base={b_str:>18s} -> derived={d_str}")
            overrides += 1
    print(f"Total overridden slots in base range: {overrides}")

    if len(d.vfuncs) > len(b.vfuncs):
        print(f"\n--- New virtual slots added by {derived_name} ({len(b.vfuncs)}..{len(d.vfuncs)-1}) ---")
        for idx in range(len(b.vfuncs), len(d.vfuncs)):
            print(f"  slot[{idx:3d}] (+0x{idx*8:03x}): 0x{d.vfuncs[idx]:08x}")
    return 0


def cmd_disasm(binary: Path, rva: int, length: int) -> int:
    objdump = find_llvm_objdump()
    if not objdump:
        print("[ERROR] llvm-objdump not found (check ANDROID_HOME/ndk)", file=sys.stderr)
        return 1
    cmd = [
        objdump,
        "-d",
        "--arch-name=aarch64",
        f"--start-address=0x{rva:x}",
        f"--stop-address=0x{rva + length:x}",
        str(binary),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    print(res.stdout)
    if res.returncode != 0:
        print(res.stderr, file=sys.stderr)
    return res.returncode


def cmd_string_xref(analyzer: Elf64AArch64Analyzer, needle: str, exact: bool) -> int:
    ro = analyzer.sections[".rodata"]
    rodata = analyzer.data[ro["offset"] : ro["offset"] + ro["size"]]
    needle_b = needle.encode("utf-8")

    # Find matching string RVAs in .rodata
    target_rvas: List[int] = []
    start = 0
    while True:
        pos = rodata.find(needle_b, start)
        if pos == -1:
            break
        if not exact or ((pos == 0 or rodata[pos - 1] == 0) and rodata[pos + len(needle_b)] == 0):
            target_rvas.append(ro["addr"] + pos)
        start = pos + 1

    if not target_rvas:
        print(f"No .rodata string matching {needle!r}")
        return 1

    print(f"Found {len(target_rvas)} .rodata occurrence(s) for {needle!r}: {[hex(x) for x in target_rvas[:10]]}")

    # Scan .text for AArch64 ADRP Rd, page + ADD Rd, Rd, #imm12 targeting any target_rva
    target_pages = {rva & ~0xFFF: rva for rva in target_rvas}
    target_set = set(target_rvas)

    text = analyzer.sections[".text"]
    t_off, t_addr, t_size = text["offset"], text["addr"], text["size"]
    t_bytes = analyzer.data[t_off : t_off + t_size]

    hits = []
    # Fast scan in chunks using struct.iter_unpack
    insns = struct.unpack(f"<{t_size // 4}I", t_bytes)
    n = len(insns)
    for i in range(n - 1):
        ins = insns[i]
        # ADRP: op=1 (bit31=1), bits[28:24]=10000 -> (ins & 0x9F000000) == 0x90000000
        if (ins & 0x9F000000) != 0x90000000:
            continue
        pc = t_addr + i * 4
        rd = ins & 0x1F
        immlo = (ins >> 29) & 0x3
        immhi = (ins >> 5) & 0x7FFFF
        imm = (immhi << 2) | immlo
        if imm & (1 << 20):
            imm -= 1 << 21
        page = (pc & ~0xFFF) + (imm << 12)
        if page not in target_pages:
            continue

        # Check next up to 6 instructions for ADD Xd, Xrd, #imm12 (no shift)
        for j in range(1, min(7, n - i)):
            ins2 = insns[i + j]
            # ADD (immediate, 64-bit): (ins2 & 0xFFC00000) == 0x91000000
            if (ins2 & 0xFFC00000) == 0x91000000:
                rn = (ins2 >> 5) & 0x1F
                if rn == rd:
                    imm12 = (ins2 >> 10) & 0xFFF
                    addr = page + imm12
                    if addr in target_set:
                        hits.append((pc, addr))
                        break

    print(f"AArch64 ADRP+ADD xrefs in .text ({len(hits)}):")
    for pc, target in hits[:30]:
        print(f"  code_rva=0x{pc:08x} -> str_rva=0x{target:08x}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="ArkModLoader static vtable & ARM64 xref inspector")
    parser.add_argument("binary", help="Path to libcocos2dcpp.so")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_diff = sub.add_parser("vtable-diff", help="Diff derived class vtable against base class")
    p_diff.add_argument("derived", help="Derived class RTTI name (e.g. FileUtilsAndroid)")
    p_diff.add_argument("--base", help="Base class RTTI name (defaults to primary RTTI base)")

    p_dis = sub.add_parser("disasm", help="Disassemble an RVA range via NDK llvm-objdump")
    p_dis.add_argument("rva", help="Start RVA in hex (e.g. 0xa027bc)")
    p_dis.add_argument("--len", type=int, default=128, help="Byte length to disassemble")

    p_xref = sub.add_parser("xref", help="Find AArch64 ADRP+ADD xrefs to a .rodata string")
    p_xref.add_argument("string", help="String literal to search in .rodata")
    p_xref.add_argument("--exact", action="store_true", help="Exact null-terminated string match")

    args = parser.parse_args()
    bin_path = Path(args.binary)
    if args.cmd == "disasm":
        return cmd_disasm(bin_path, int(args.rva, 16), args.len)

    analyzer = Elf64AArch64Analyzer(bin_path)
    if args.cmd == "vtable-diff":
        return cmd_vtable_diff(analyzer, args.derived, args.base)
    if args.cmd == "xref":
        return cmd_string_xref(analyzer, args.string, args.exact)
    return 1


if __name__ == "__main__":
    sys.exit(main())
