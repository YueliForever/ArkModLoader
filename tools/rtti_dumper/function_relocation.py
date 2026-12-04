"""Compare function bounds, AArch64 code and references in reviewed Android ELF builds."""

from __future__ import annotations

import hashlib
import math
import struct
from bisect import bisect_right
from collections import defaultdict, deque
from dataclasses import dataclass
from functools import cached_property
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from .dump_rtti import Elf64AArch64Analyzer, VTableInfo


def _section(elf: Elf64AArch64Analyzer, name: str) -> tuple[int, bytes]:
    section = elf.sections.get(name)
    if not section:
        return 0, b""
    return section["addr"], elf.read_section_at(name, section["addr"], section["size"])


def _signed(value: int, bits: int) -> int:
    return (value ^ (1 << (bits - 1))) - (1 << (bits - 1))


def _fde_encoding(frame: bytes, cie: int) -> int | None:
    if not 0 <= cie <= len(frame) - 9:
        return None
    size, cie_id, version = struct.unpack_from("<IIB", frame, cie)
    end = cie + 4 + size
    if cie_id or version != 1 or not cie + 9 < end <= len(frame):
        return None
    nul = frame.find(b"\0", cie + 9, end)
    if nul < 0:
        return None
    augmentation = frame[cie + 9:nul]
    if augmentation not in (b"zR", b"zPLR"):
        return None
    pos = nul + 1
    # Skip the code and data alignment LEB128 values.
    for _ in range(2):
        while pos < end and frame[pos] & 0x80:
            pos += 1
        pos += 1
    pos += 1  # Return-address register in a version 1 CIE.
    if pos >= end or frame[pos] & 0x80:
        return None
    size = frame[pos]
    pos += 1
    if pos + size > end:
        return None
    if augmentation == b"zR" and size == 1:
        return frame[pos]
    if augmentation == b"zPLR" and size >= 3:
        # zPLR stores a personality encoding and pointer, a LSDA encoding and the FDE encoding.
        personality_size = {2: 2, 3: 4, 4: 8, 10: 2, 11: 4, 12: 8}.get(frame[pos] & 0xF)
        if personality_size is not None and size == personality_size + 3:
            return frame[pos + size - 1]
    return None


def function_ranges(elf: Elf64AArch64Analyzer) -> dict[int, int]:
    """Read bounded functions from ELF .eh_frame_hdr or Mach-O LC_FUNCTION_STARTS."""
    if hasattr(elf, "get_function_ranges"):
        return elf.get_function_ranges()
    hdr_addr, header = _section(elf, ".eh_frame_hdr")
    frame_addr, frame = _section(elf, ".eh_frame")
    text = elf.sections.get(".text")
    if not text or not frame or len(header) < 12 or header[:4] != b"\x01\x1b\x03\x3b":
        return {}
    frame_delta, count = struct.unpack_from("<iI", header, 4)
    if hdr_addr + 4 + frame_delta != frame_addr or count > (len(header) - 12) // 8:
        return {}
    text_start = text["addr"]
    text_end = text_start + text["size"]
    ranges = {}
    encodings = {}
    for start_delta, fde_delta in struct.iter_unpack("<ii", header[12:12 + count * 8]):
        start = hdr_addr + start_delta
        fde = hdr_addr + fde_delta - frame_addr
        if not 0 <= fde <= len(frame) - 16:
            return {}
        length, cie_delta, pc_delta, span = struct.unpack_from("<IIii", frame, fde)
        if not text_start <= start < text_end:
            continue
        cie = fde + 4 - cie_delta
        if cie not in encodings:
            encodings[cie] = _fde_encoding(frame, cie)
        if (encodings[cie] != 0x1B or start != frame_addr + fde + 8 + pc_delta
                or not 12 <= length <= len(frame) - fde - 4
                or not 0 < span <= text_end - start or (start | span) & 3
                or start in ranges):
            return {}
        ranges[start] = span
    end = text_start
    for start in sorted(ranges):
        if start < end:
            return {}
        end = start + ranges[start]
    return ranges


@dataclass
class FunctionCode:
    digest: bytes
    size: int
    branches: dict[int, int]
    data_refs: dict[int, int]
    has_pc_relative: bool


def _branch_target(word: int, pc: int) -> int | None:
    if word & 0x7C000000 == 0x14000000:
        return pc + _signed(word & 0x3FFFFFF, 26) * 4
    if word & 0xFF000010 == 0x54000000 or word & 0x7E000000 == 0x34000000:
        return pc + _signed((word >> 5) & 0x7FFFF, 19) * 4
    if word & 0x7E000000 == 0x36000000:
        return pc + _signed((word >> 5) & 0x3FFF, 14) * 4
    return None


def _adrp_page(word: int, pc: int) -> int:
    immediate = ((word >> 29) & 3) | (((word >> 5) & 0x7FFFF) << 2)
    return (pc & ~0xFFF) + _signed(immediate, 21) * 4096


def _is_indirect_jump(word: int) -> bool:
    return word & 0xFFFFFC1F == 0xD61F0000


def _can_fall_through(word: int) -> bool:
    return (word & 0xFC000000 != 0x14000000 and not _is_indirect_jump(word)
            and word & 0xFFFFFC1F != 0xD65F0000)


def _update_pages(pages: dict[int, int], word: int, pc: int) -> None:
    if not pages and word & 0x9F000000 != 0x90000000:
        return
    register = word & 31
    base = (word >> 5) & 31
    if word & 0x9F000000 == 0x90000000:
        if register != 31:
            pages[register] = _adrp_page(word, pc)
    elif word & 0xFC000000 == 0x94000000 or word & 0xFFFFFC1F == 0xD63F0000:
        for dst in tuple(pages):
            if not 19 <= dst <= 28:
                del pages[dst]
    elif _branch_target(word, pc) is not None or not _can_fall_through(word):
        return
    elif word & 0x3B000000 == 0x39000000:
        if not word & 0x04000000 and word & 0x00C00000:
            pages.pop(register, None)
    else:
        # Other instructions conservatively invalidate their low destination
        # field plus the second destination and base of writeback loads.
        pages.pop(register, None)
        if word & 0x3A000000 == 0x28000000:
            pages.pop((word >> 10) & 31, None)
            if (word >> 23) & 3 in (1, 3):
                pages.pop(base, None)
        elif word & 0x3B200000 == 0x38000000 and (word >> 10) & 3 in (1, 3):
            pages.pop(base, None)


def _loop_page_entries(words: list[int], address: int, branches: dict[int, int]) -> dict[int, dict[int, int]]:
    """Compute page provenance at direct CFG joins, including loop backedges."""
    starts = {0}
    for idx, word in enumerate(words):
        if _is_indirect_jump(word):
            return {}
        if (idx in branches or not _can_fall_through(word)) and idx + 1 < len(words):
            starts.add(idx + 1)
    starts.update(branches.values())
    ordered = sorted(starts)
    blocks = dict(zip(ordered, [*ordered[1:], len(words)], strict=True))
    successors = {}
    for first, stop in blocks.items():
        edges = set()
        if stop - 1 in branches:
            edges.add(branches[stop - 1])
        if stop < len(words) and _can_fall_through(words[stop - 1]):
            edges.add(stop)
        successors[first] = edges

    entries: dict[int, dict[int, int]] = {}
    # Every disconnected block starts with unknown registers. Its paths must
    # also participate in joins, since unwind landing pads may enter there.
    for start in ordered:
        if start in entries:
            continue
        entries[start] = {}
        queue = deque([start])
        while queue:
            first = queue.popleft()
            outgoing = entries[first].copy()
            for idx in range(first, blocks[first]):
                _update_pages(outgoing, words[idx], address + idx * 4)
            for succ in successors[first]:
                previous = entries.get(succ)
                merged = outgoing if previous is None else {
                    register: page for register, page in previous.items() if outgoing.get(register) == page
                }
                if merged != previous:
                    entries[succ] = merged
                    queue.append(succ)
    return entries


def _fingerprint(code: bytes, address: int) -> FunctionCode:
    """Mask only link-sensitive operands, preserving in-function branches and other immediates."""
    words = [word for word, in struct.iter_unpack("<I", code)]
    branches = {}
    data_refs = {}
    has_pc_relative = False
    end = address + len(code)
    incoming = defaultdict(int)
    direct_branches = {}
    has_backedge = False
    has_page_load = False
    for index, word in enumerate(words):
        target = _branch_target(word, address + index * 4)
        if target is not None and address <= target < end:
            incoming[target] += 1
            direct_branches[index] = (target - address) // 4
            has_backedge |= target <= address + index * 4
        has_page_load |= word & 0x9F000000 == 0x90000000
    loop_entries = _loop_page_entries(words, address, direct_branches) if has_backedge and has_page_load else {}
    saved = defaultdict(list)
    pages: dict[int, int] = {}
    fallthrough = True
    for index, word in enumerate(words):
        offset = index * 4
        pc = address + offset
        base = (word >> 5) & 31
        if index in loop_entries:
            pages = loop_entries[index].copy()
        elif not loop_entries and pc in incoming:
            predecessors = saved.pop(pc, [])
            if len(predecessors) != incoming[pc]:
                pages = {}
            else:
                if fallthrough:
                    predecessors.append(pages)
                pages = {
                    register: page for register, page in predecessors[0].items()
                    if all(state.get(register) == page for state in predecessors[1:])
                }
        target = _branch_target(word, pc)
        if not loop_entries and target is not None and pc < target < end:
            saved[target].append(pages.copy())
        if word & 0x7C000000 == 0x14000000:
            if not address <= target < end:
                words[index] &= 0xFC000000
                branches[offset] = target
                has_pc_relative = True
        elif word & 0x9F000000 == 0x90000000:
            words[index] &= 0x9F00001F
            has_pc_relative = True
        elif word & 0x9F000000 == 0x10000000:
            imm = ((word >> 29) & 3) | (((word >> 5) & 0x7FFFF) << 2)
            target = pc + _signed(imm, 21)
            if not address <= target < end:
                words[index] &= 0x9F00001F
                data_refs[offset] = target
                has_pc_relative = True
        elif word & 0x3B000000 == 0x18000000:
            target = pc + _signed((word >> 5) & 0x7FFFF, 19) * 4
            if not address <= target < end:
                words[index] &= ~0x00FFFFE0
                data_refs[offset] = target
                has_pc_relative = True
        elif word & 0xFFC00000 == 0x91000000:
            if base in pages:
                data_refs[offset] = pages[base] + ((word >> 10) & 0xFFF)
                words[index] &= ~0x003FFC00
        elif word & 0x3B000000 == 0x39000000:
            vector = bool(word & 0x04000000)
            if base in pages:
                shift = 4 if vector and word & 0x00800000 else word >> 30
                data_refs[offset] = pages[base] + (((word >> 10) & 0xFFF) << shift)
                words[index] &= ~0x003FFC00
        _update_pages(pages, word, pc)
        fallthrough = _can_fall_through(word)
        if not fallthrough:
            pages = {}
    packed = struct.pack(f"<{len(words)}I", *words)
    return FunctionCode(hashlib.sha256(packed).digest(), len(code), branches, data_refs, has_pc_relative)


def _vtable_slots(classes: dict[str, VTableInfo]) -> dict[int, set[tuple[str, int]]]:
    slots = defaultdict(set)
    for name, table in classes.items():
        for slot, bound in enumerate(table.vfuncs):
            if bound > 0:
                slots[bound].add((name, slot))
    return slots


def _dynamic_symbols(elf: Elf64AArch64Analyzer) -> tuple[dict[int, bytes], dict[int, bytes], dict[bytes, set[int]]]:
    if hasattr(elf, "get_bound_symbols"):
        got: dict[int, bytes] = {}
        for addr, name in elf.get_bound_symbols().items():
            # Normalize leading Mach-O underscore so imports match ELF names (e.g. __Znwm -> _Znwm)
            norm = name[1:] if name.startswith("_") else name
            got[addr] = norm.encode("ascii", errors="ignore")
        plt: dict[int, bytes] = {}
        plt_addr, code = _section(elf, ".plt")
        for off in range(0, len(code) - 11, 12):
            adrp, ldr, br = struct.unpack_from("<III", code, off)
            if (adrp & 0x9F00001F, ldr & 0xFFC003FF, br) != (0x90000010, 0xF9400210, 0xD61F0200):
                continue
            page = _adrp_page(adrp, plt_addr + off)
            slot_offset = ((ldr >> 10) & 0xFFF) * 8
            if page + slot_offset in got:
                plt[plt_addr + off] = got[page + slot_offset]
        return got, plt, defaultdict(set)

    _, symbols = _section(elf, ".dynsym")
    _, strings = _section(elf, ".dynstr")
    got = {}
    for section, types in ((".rela.plt", {1026}), (".rela.dyn", {257, 1025})):
        _, relas = _section(elf, section)
        if len(relas) % 24:
            continue
        for address, info, addend in struct.iter_unpack("<QQq", relas):
            symbol = (info >> 32) * 24
            if not 0 < symbol <= len(symbols) - 24 or addend or (info & 0xFFFFFFFF) not in types:
                continue
            name, _, _, _, _, _ = struct.unpack_from("<IBBHQQ", symbols, symbol)
            end = strings.find(b"\0", name)
            if 0 < name < end:
                got[address] = strings[name:end]

    plt = {}
    plt_addr, code = _section(elf, ".plt")
    for off in range(32, len(code) - 15, 16):
        adrp, ldr, add, br = struct.unpack_from("<IIII", code, off)
        if (adrp & 0x9F00001F, ldr & 0xFFC003FF, add & 0xFFC003FF, br) != (
            0x90000010, 0xF9400211, 0x91000210, 0xD61F0220
        ):
            continue
        page = _adrp_page(adrp, plt_addr + off)
        slot_offset = ((ldr >> 10) & 0xFFF) * 8
        if slot_offset == (add >> 10) & 0xFFF and page + slot_offset in got:
            plt[plt_addr + off] = got[page + slot_offset]
    exports = defaultdict(set)
    text = elf.sections.get(".text")
    if text and len(symbols) % 24 == 0:
        for name, info, _, defined, addr, _ in struct.iter_unpack("<IBBHQQ", symbols):
            if not defined or info not in (0x12, 0x22) or not text["addr"] <= addr < text["addr"] + text["size"]:
                continue
            end = strings.find(b"\0", name)
            if 0 < name < end:
                exports[strings[name:end]].add(addr)
    return got, plt, exports


def layout_invariant_digest(code: bytes, address: int) -> bytes:
    """Hash function structure masking PC-relative link operands and non-SP load/store/add immediates."""
    words = [word for word, in struct.iter_unpack("<I", code)]
    end = address + len(code)
    for index, word in enumerate(words):
        pc = address + index * 4
        if word & 0x7C000000 == 0x14000000:
            target = _branch_target(word, pc)
            if target is not None and not address <= target < end:
                words[index] &= 0xFC000000
        elif word & 0x9F000000 in (0x90000000, 0x10000000):
            words[index] &= 0x9F00001F
        elif word & 0x3B000000 == 0x18000000:
            words[index] &= ~0x00FFFFE0
        elif ((word >> 5) & 31) != 31:
            if word & 0xFFC00000 == 0x91000000 or word & 0x3B000000 == 0x39000000:
                words[index] &= ~0x003FFC00
            elif word & 0x3B800000 == 0x29000000:
                words[index] &= ~0x003F8000
    return hashlib.sha256(struct.pack(f"<{len(words)}I", *words)).digest()


@dataclass
class SemanticFunction:
    cfg: bytes
    literals: frozenset[bytes]


def _semantic_opcode(word: int) -> int:
    if word & 0x7C000000 == 0x14000000:  # B/BL
        return word & 0xFC000000
    if word & 0xFF000010 == 0x54000000:  # B.cond
        return word & 0xFF00001F
    if word & 0x7E000000 == 0x34000000:  # CBZ/CBNZ
        return word & 0xFF000000
    if word & 0x7E000000 == 0x36000000:  # TBZ/TBNZ, keep the tested bit
        return word & 0xFFF80000
    if word & 0x1F000000 == 0x10000000:  # ADR/ADRP
        return word & 0x9F000000
    if word & 0x3B000000 == 0x18000000:  # literal load
        return word & 0xFF000000
    if word & 0x3B000000 == 0x39000000 or word & 0x3B200000 == 0x38000000:
        return (word & (0xFFC00000 if word & 0x01000000 else 0xFFE00C00)) | ((word >> 5 & 31) == 31)
    if word & 0x3A000000 == 0x28000000:  # LDP/STP
        return (word & 0xFFC00000) | ((word >> 5 & 31) == 31)
    if word & 0x1F000000 == 0x11000000:  # ADD/SUB immediate, including adjusted field addresses
        return (word & 0xFFC00000) | ((word >> 5 & 31) == 31)
    if word & 0x1F800000 == 0x12800000 or word & 0xFF201FE0 == 0x1E201000:  # MOV wide / FMOV immediate
        return word & ~31
    if word & 0x1F000000 in (0x0A000000, 0x0B000000):  # logical / arithmetic register
        return word & ~0x001F03FF
    if word & 0xFFFFFC1F in (0xD61F0000, 0xD63F0000, 0xD65F0000):
        return word & 0xFFFFFC1F
    return word


def _semantic_blocks(code: bytes, address: int) -> list[tuple[tuple[int, ...], int, bool]]:
    words = [word for word, in struct.iter_unpack("<I", code)]
    targets = {}
    leaders = {0}
    for i, word in enumerate(words):
        # BL names a callee. A call does not add an intraprocedural CFG edge.
        target = None if word & 0xFC000000 == 0x94000000 else _branch_target(word, address + i * 4)
        if target is not None or not _can_fall_through(word):
            if i + 1 < len(words):
                leaders.add(i + 1)
        if target is not None:
            if address <= target < address + len(code):
                targets[i] = (target - address) // 4
                leaders.add(targets[i])
            else:
                targets[i] = -1
    starts = sorted(leaders)
    ordinals = {start: index for index, start in enumerate(starts)}
    blocks = []
    for begin, end in zip(starts, starts[1:] + [len(words)], strict=True):
        ops = tuple(_semantic_opcode(word) for word in words[begin:end] if word != 0xD503201F)
        blocks.append((ops, ordinals.get(targets.get(end - 1), -1), _can_fall_through(words[end - 1])))
    return blocks


class FunctionIndex:
    def __init__(self, elf: Elf64AArch64Analyzer) -> None:
        self.elf = elf
        self.functions = {}
        self.by_digest = defaultdict(list)
        self.by_layout_digest = defaultdict(list)
        self.layout_digests: dict[int, bytes] = {}
        self.rodata_addr, self.rodata = _section(elf, ".rodata")
        self.classes = elf.extract_rtti_vtables()
        self.slots = _vtable_slots(self.classes)
        identities = defaultdict(set)
        for name, table in self.classes.items():
            for address, label in (
                (table.typeinfo_vaddr, "typeinfo"),
                (table.vtable_vaddr - 16, "vtable_header"),
                (table.vtable_vaddr, "vtable"),
            ):
                identities[address].add(f"\0{label}:{name}".encode())
        direct_refs = {address: next(iter(names)) for address, names in identities.items() if len(names) == 1}
        self.rtti_refs = direct_refs.copy()
        for address, pointee in elf.get_relative_relocations().items():
            if pointee in direct_refs and address not in identities:
                self.rtti_refs[address] = direct_refs[pointee]
        self.got, self.plt, self.exports = _dynamic_symbols(elf)
        self.export_names = defaultdict(set)
        for name, addresses in self.exports.items():
            for address in addresses:
                self.export_names[address].add(name)
        self.text_addr, self.text = _section(elf, ".text")
        for address, size in function_ranges(elf).items():
            if size < 4:
                continue
            off = address - self.text_addr
            chunk = self.text[off:off + size]
            fingerprint = _fingerprint(chunk, address)
            self.functions[address] = fingerprint
            self.by_digest[fingerprint.digest].append(address)
            if size >= 16:
                li_digest = layout_invariant_digest(chunk, address)
                self.layout_digests[address] = li_digest
                self.by_layout_digest[li_digest].append(address)
        self.starts = sorted(self.functions)

    def containing(self, address: int) -> int | None:
        index = bisect_right(self.starts, address) - 1
        if index >= 0:
            start = self.starts[index]
            if address - start < self.functions[start].size:
                return start
        return None

    def string_at(self, address: int) -> bytes | None:
        offset = address - self.rodata_addr
        if not 0 <= offset < len(self.rodata):
            return None
        end = self.rodata.find(b"\0", offset, offset + 256)
        if end - offset < 8:
            return None
        value = self.rodata[offset:end]
        if any(byte < 32 or byte >= 127 for byte in value):
            return None
        return value

    def inheritance(self, name: str) -> set[tuple[str, str]]:
        edges = set()
        pending = [name]
        visited = set()
        while pending:
            node = pending.pop()
            if node in visited or node not in self.classes:
                continue
            visited.add(node)
            for base, _ in self.classes[node].bases:
                edges.add((node, base))
                pending.append(base)
        return edges

    @cached_property
    def semantics(self) -> tuple[dict[int, SemanticFunction], dict[bytes, list[int]]]:
        fingerprints = {}
        index = defaultdict(list)
        for address, function in self.functions.items():
            if function.size < 16:
                continue
            offset = address - self.text_addr
            code = self.text[offset:offset + function.size]
            literals = set()
            for instruction_offset, ref in function.data_refs.items():
                word, = struct.unpack_from("<I", code, instruction_offset)
                relative = ref - self.rodata_addr
                if word & 0x04000000 and word & 0x3B000000 in (0x18000000, 0x39000000):
                    width = 8 if word & 0x40000000 else 4
                    if 0 <= relative <= len(self.rodata) - width:
                        raw = self.rodata[relative:relative + width]
                        value, = struct.unpack("<d" if width == 8 else "<f", raw)
                        if math.isfinite(value) and 1e-6 <= abs(value) <= 1e9:
                            literals.add(b"fp:" + raw)
                elif value := self.string_at(ref):
                    literals.add(b"str:" + value)
            cfg = hashlib.sha256(repr(_semantic_blocks(code, address)).encode("ascii")).digest()
            fingerprint = SemanticFunction(cfg, frozenset(literals))
            fingerprints[address] = fingerprint
            for literal in literals:
                index[literal].append(address)
        return fingerprints, index

    def instruction_windows(self, address: int) -> set[tuple[int, ...]]:
        offset = address - self.text_addr
        code = self.text[offset:offset + self.functions[address].size]
        return {ops[i:i + 3] for ops, _, _ in _semantic_blocks(code, address) for i in range(len(ops) - 2)}


class FunctionRelocator:
    def __init__(self, source: FunctionIndex, target: FunctionIndex,
                 arkbind_bases: dict[str, str] | None = None) -> None:
        self.source = source
        self.target = target
        self.arkbind_bases = arkbind_bases or {}
        self.unique = {}
        for digest, sources in source.by_digest.items():
            targets = target.by_digest.get(digest, [])
            if len(sources) == len(targets) == 1:
                self.unique[sources[0]] = targets[0]
        self.layout_unique = {}
        src_li = getattr(source, "by_layout_digest", {})
        tgt_li = getattr(target, "by_layout_digest", {})
        for digest, sources in src_li.items():
            targets = tgt_li.get(digest, [])
            if len(sources) == len(targets) == 1:
                self.layout_unique[sources[0]] = targets[0]
        self.incoming: dict[int, dict[int, set[int]]] = defaultdict(lambda: defaultdict(set))
        self.incoming_sources: dict[int, set[int]] = defaultdict(set)
        for old_start, new_start in self.unique.items():
            old = source.functions[old_start]
            if old.size < 32:
                continue
            new = target.functions[new_start]
            for offset, old_callee in old.branches.items():
                new_callee = new.branches.get(offset)
                if old_callee in source.functions and new_callee in target.functions:
                    self.incoming[old_callee][new_callee].add(old_start)
                    self.incoming_sources[new_callee].add(old_callee)

    def _reference_evidence(
        self, start: int, candidate: int, *, ignore_callee: int | None = None,
    ) -> tuple[set[int | bytes], str | None]:
        old = self.source.functions[start]
        new = self.target.functions[candidate]
        corroborated: set[int | bytes] = set()
        for offset, called in old.branches.items():
            if called == ignore_callee:
                continue
            absolute = new.branches.get(offset)
            expected = self.unique.get(called)
            if expected is not None:
                if absolute != expected:
                    return set(), "function_call_conflict"
                if self.source.functions[called].size >= 16:
                    corroborated.add(expected)
            old_import = self.source.plt.get(called)
            new_import = self.target.plt.get(absolute)
            if old_import and new_import:
                if old_import != new_import:
                    return set(), "function_import_conflict"
                corroborated.add(old_import)
        for offset, ref in old.data_refs.items():
            new_ref = new.data_refs.get(offset, -1)
            old_identity = self.source.rtti_refs.get(ref) or self.source.got.get(ref) or self.source.string_at(ref)
            new_identity = self.target.rtti_refs.get(new_ref) or self.target.got.get(new_ref) or self.target.string_at(new_ref)
            if old_identity and new_identity:
                if old_identity != new_identity:
                    return set(), "function_data_reference_conflict"
                corroborated.add(old_identity)
        return corroborated, None

    def _same_slot(self, start: int, candidate: int) -> bool:
        return bool(self.source.slots.get(start, set()) & self.target.slots.get(candidate, set()))

    def _anchored_callers(self, start: int, candidate: int) -> tuple[int, bool]:
        count = 0
        role = False
        for caller in self.incoming.get(start, {}).get(candidate, ()):
            matched_caller = self.unique[caller]
            independent, conflict = self._reference_evidence(caller, matched_caller, ignore_callee=start)
            if conflict:
                continue
            caller_role = self._same_slot(caller, matched_caller) or bool(
                self.source.export_names.get(caller, set()) & self.target.export_names.get(matched_caller, set())
            )
            if independent or caller_role:
                count += 1
                role |= caller_role
        return count, role

    def _resolve_clone(
        self, start: int, candidates: list[int], attempts: dict[int, tuple[set[int | bytes], str | None]],
    ) -> tuple[int | None, str]:
        old = self.source.functions[start]
        viable = [target for target in candidates if attempts[target][1] is None]
        if len(viable) == 1:
            candidate = viable[0]
            if self._same_slot(start, candidate) or (
                attempts[candidate][0]
                and not any(
                    self._reference_evidence(peer, candidate)[1] is None
                    for peer in self.source.by_digest[old.digest] if peer != start
                )
            ):
                return candidate, "function_clone_by_references"

        incoming = self.incoming.get(start, {})
        if len(incoming) != 1:
            return None, "function_clone_ambiguous"
        candidate = next(iter(incoming))
        if candidate not in viable or self.incoming_sources[candidate] != {start}:
            return None, "function_clone_ambiguous"
        callers, _ = self._anchored_callers(start, candidate)
        if callers >= 3:
            return candidate, "function_clone_by_call_graph"
        return None, "function_clone_ambiguous"

    def _changed_body_candidate(self, start: int) -> int | None:
        incoming = self.incoming.get(start, {})
        if len(incoming) != 1:
            return None
        candidate = next(iter(incoming))
        if self.incoming_sources[candidate] != {start}:
            return None
        callers, caller_role = self._anchored_callers(start, candidate)
        return candidate if callers >= 2 or caller_role else None

    def _vtable_role(self, source: int, target: int) -> tuple[bool, bool]:
        same_role = False
        for name, slot in self.source.slots.get(source, ()):
            if name not in self.arkbind_bases:
                continue
            old_table = self.source.classes[name]
            new_table = self.target.classes.get(name)
            if not new_table:
                continue
            old_graph, new_graph = self.source.inheritance(name), self.target.inheritance(name)
            declared = self.arkbind_bases[name]
            if old_graph != new_graph or (declared and all(base != declared for _, base in old_graph)):
                continue
            for new_name, new_slot in self.target.slots.get(target, ()):
                if new_name != name:
                    continue
                same_role = True
                neighbors = 0
                for delta in (-2, -1, 1, 2):
                    if not (0 <= slot + delta < len(old_table.vfuncs) and 0 <= new_slot + delta < len(new_table.vfuncs)):
                        continue
                    before = self.source.functions.get(old_table.vfuncs[slot + delta])
                    after = self.target.functions.get(new_table.vfuncs[new_slot + delta])
                    if before and after and before.digest == after.digest:
                        neighbors += 1
                if neighbors:
                    return True, True
        return same_role, False

    def _resolve_semantic(self, start: int, required_target: int | None) -> tuple[str, int | None]:
        if not isinstance(self.source, FunctionIndex) or not isinstance(self.target, FunctionIndex):
            return "function_semantic_unmatched", None
        source = self.source.semantics[0].get(start)
        if not source:
            return "function_semantic_unmatched", None
        targets, index = self.target.semantics
        candidates = set()
        for literal in source.literals:
            addresses = index.get(literal, ())
            if len(addresses) <= 64:
                candidates.update(addresses)
            else:
                candidates.update(address for address in addresses if targets[address].cfg == source.cfg)
        for name, _ in self.source.slots.get(start, ()):
            table = self.target.classes.get(name)
            if name in self.arkbind_bases and table:
                candidates.update(table.vfuncs)
        if len(candidates) > 256:
            return "function_semantic_ambiguous", None
        qualified = []
        source_windows = None
        for address in sorted(candidates):
            target = targets.get(address)
            if not target:
                continue
            exact_cfg = target.cfg == source.cfg
            literal_matches = source.literals & target.literals
            if any(
                any(value.startswith(kind) for value in source.literals)
                and any(value.startswith(kind) for value in target.literals)
                and not any(value.startswith(kind) for value in literal_matches)
                for kind in (b"str:", b"fp:")
            ):
                continue
            rtti, neighbors = self._vtable_role(start, address)
            evidence_score = min(len(literal_matches), 2) * 4 + rtti * 2 + neighbors * 3
            if exact_cfg and evidence_score >= 4:
                qualified.append((address, "function_semantic_cfg"))
            elif not exact_cfg and evidence_score >= 7:
                if source_windows is None:
                    source_windows = self.source.instruction_windows(start)
                target_windows = self.target.instruction_windows(address)
                common = len(source_windows & target_windows)
                if common >= 4 and common * 3 >= len(source_windows | target_windows) * 2:
                    qualified.append((address, "function_semantic_inlining"))
        if len(qualified) > 1:
            return "function_semantic_ambiguous", None
        if qualified:
            address, evidence = qualified[0]
            if required_target is not None and address != required_target:
                return "function_structural_conflict", None
            return evidence, address
        return "function_semantic_unmatched", None

    def resolve(self, address: int, *, required_target: int | None = None) -> tuple[str, int | None]:
        exports = self.source.export_names.get(address, set())
        named_targets = {rva for name in exports for rva in self.target.exports.get(name, ())}
        if named_targets:
            if len(named_targets) != 1:
                return "dynamic_symbol_conflict", None
            rva = next(iter(named_targets))
            if required_target is not None and required_target != rva:
                return "function_structural_conflict", None
            return "dynamic_symbol", rva
        if address in self.source.plt:
            name = self.source.plt[address]
            targets = [rva for rva, candidate_name in self.target.plt.items() if candidate_name == name]
            if len(targets) == 1:
                return "plt_import", targets[0]
            return "plt_import_unresolved", None
        start = self.source.containing(address)
        if start is None:
            return "no_function_bounds", None
        old = self.source.functions[start]
        candidates = self.target.by_digest.get(old.digest, [])
        if not candidates:
            if address == start:
                evidence, candidate = self._resolve_semantic(start, required_target)
                if candidate is not None or evidence != "function_semantic_unmatched":
                    return evidence, candidate
            li_cand = self.layout_unique.get(start)
            if li_cand is not None and old.size >= 24:
                if required_target is not None and required_target != li_cand:
                    return "function_structural_conflict", None
                corroborated, conflict = self._reference_evidence(start, li_cand)
                if not conflict:
                    incoming = self.incoming.get(start, {})
                    if not any(other != li_cand and len(callers) >= 2 for other, callers in incoming.items()):
                        callers, caller_role = self._anchored_callers(start, li_cand)
                        if corroborated or self._same_slot(start, li_cand) or callers >= 2 or caller_role:
                            return "function_layout_invariant", li_cand + address - start
            if address == start and required_target is None:
                candidate = self._changed_body_candidate(start)
                if candidate is not None:
                    return "changed_body_review_required", candidate
            return "function_digest_unmatched", None
        candidate = self.unique.get(start)
        if required_target is not None:
            if required_target not in candidates or (candidate is not None and candidate != required_target):
                return "function_structural_conflict", None
            candidate = required_target
        if candidate is None:
            # Large families of compiler-generated wrappers require an
            # actual caller or RTTI anchor before comparing their members.
            if len(candidates) > 64:
                return "function_clone_ambiguous", None
            attempts = {target: self._reference_evidence(start, target) for target in candidates}
            candidate, evidence = self._resolve_clone(start, candidates, attempts)
            return evidence, (candidate + address - start) if candidate is not None else None

        corroborated, conflict = self._reference_evidence(start, candidate)
        if conflict:
            return conflict, None
        incoming = self.incoming.get(start, {})
        if any(other != candidate and len(callers) >= 2 for other, callers in incoming.items()):
            return "function_call_conflict", None
        target = candidate + address - start
        if required_target is not None and (corroborated or len(incoming.get(candidate, ())) >= 2):
            return "function_body_and_secondary_vtable", target
        if required_target is not None:
            return "function_body_review_required", target
        if len(incoming.get(candidate, ())) >= 2:
            return "function_body_and_callers", target
        if self._same_slot(start, candidate) and old.size >= 16:
            return "function_body_and_rtti", target
        if old.size >= 16 and corroborated:
            return "function_body_and_reference", target
        if old.size >= 32 and self._anchored_callers(start, candidate)[1]:
            return "function_body_and_caller_role", target
        if old.size >= 32 and not old.has_pc_relative:
            before = self.source.elf.read_code_at(start, old.size)
            after = self.target.elf.read_code_at(candidate, old.size)
            if before == after:
                return "exact_function_body", target
        return "function_body_review_required", target

    def resolve_data(self, addresses: set[int]) -> dict[int, tuple[str, int]]:
        """Map template addresses by their executable location or corroborated data references."""
        results = {}
        for address in addresses:
            if self.source.containing(address) is not None:
                evidence, target = self.resolve(address)
                if target is not None and not evidence.endswith("_review_required"):
                    results[address] = evidence, target

        votes = defaultdict(lambda: defaultdict(set))
        for start, candidate in self.unique.items():
            old = self.source.functions[start]
            if not addresses.intersection(old.data_refs.values()):
                continue
            evidence, target = self.resolve(start)
            if target != candidate or evidence.endswith("_review_required"):
                continue
            for offset, old_ref in old.data_refs.items():
                new_ref = self.target.functions[candidate].data_refs.get(offset)
                if old_ref in addresses and new_ref is not None:
                    votes[old_ref][new_ref].add(start)
        for address, choices in votes.items():
            if address in results or len(choices) != 1:
                continue
            target, callers = next(iter(choices.items()))
            if len(callers) < 2:
                continue
            for name, old_section in self.source.elf.sections.items():
                new_section = self.target.elf.sections.get(name)
                if (new_section and old_section["flags"] & 2 and not old_section["flags"] & 4
                        and new_section["flags"] == old_section["flags"]
                        and old_section["addr"] <= address < old_section["addr"] + old_section["size"]
                        and new_section["addr"] <= target < new_section["addr"] + new_section["size"]):
                    results[address] = "matching_data_references", target
                    break
        return results
