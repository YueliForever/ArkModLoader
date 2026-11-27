"""Inspect Schema v2 binding relocation evidence against an offline AArch64 ELF."""

from __future__ import annotations

import re
import struct
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from dump_rtti import Elf64AArch64Analyzer


GAME_MODEL_DELEGATE_SLOTS = {
    "GameModelDelegate::onNoteMissed thunk": "GameplaySeams.ModelDelegateNoteMissedSlot",
    "GameModelDelegate::onNoteJudged thunk": "GameplaySeams.ModelDelegateNoteJudgedSlot",
}


def game_model_delegate_offset(profile: dict) -> int:
    offset = profile.get("struct_offsets", {}).get("GameplaySeams.GameModelDelegateOffset")
    if type(offset) is not int or not 0 < offset <= 0xFFF:
        raise ValueError("Expected an explicit GameModelDelegateOffset in the range 1..4095")
    return offset


def game_model_delegate_slot_targets(elf: Elf64AArch64Analyzer, profile: dict) -> dict[str, int]:
    """Resolve enabled delegate slots from the GameScene secondary vtable."""
    symbols = profile.get("symbols", {})
    enabled = {
        symbol: slot_key for symbol, slot_key in GAME_MODEL_DELEGATE_SLOTS.items()
        if symbol in symbols and not symbols[symbol].get("disabled")
    }
    if not enabled:
        return {}

    offset = game_model_delegate_offset(profile)
    scene = elf.extract_rtti_vtables().get("GameScene")
    if scene is None:
        raise ValueError("Missing GameScene RTTI for enabled GameModelDelegate thunk")
    if scene.bases and ("GameModelDelegate", offset) not in scene.bases:
        raise ValueError(f"GameScene RTTI disagrees with GameModelDelegate offset 0x{offset:x}")

    relas = elf.get_relative_relocations()
    relro = elf.sections[".data.rel.ro"]
    primary_end = scene.vtable_vaddr + scene.vfunc_count * 8
    tables = [
        address + 8
        for address, target in relas.items()
        if (target == scene.typeinfo_vaddr and primary_end + 8 <= address <= relro["addr"] + relro["size"] - 16
            and struct.unpack("<q", elf.read_section_at(".data.rel.ro", address - 8, 8))[0] == -offset)
    ]
    if len(tables) != 1:
        raise ValueError(f"Expected one GameScene secondary vtable for delegate offset 0x{offset:x}, found {len(tables)}")

    targets = {}
    seen_slots = set()
    for symbol, slot_key in enabled.items():
        slot = profile.get("vtable_slots", {}).get(slot_key)
        if type(slot) is not int or not 0 <= slot <= 4095 or slot in seen_slots:
            raise ValueError(f"Missing, invalid or duplicate GameModelDelegate slot '{slot_key}'")
        seen_slots.add(slot)

        for idx in range(slot + 1):
            slot_rva = relas.get(tables[0] + idx * 8, 0)
            try:
                first_word, = struct.unpack("<I", elf.read_code_at(slot_rva, 4, sections=(".text",)))
            except ValueError as exc:
                raise ValueError(f"GameScene secondary vtable has no executable slot[{idx}] for '{symbol}'") from exc

        if first_word != 0xD1000000 | (offset << 10):
            raise ValueError(f"'{symbol}' @ 0x{slot_rva:x} does not begin with sub x0, x0, #0x{offset:x}")
        targets[symbol] = slot_rva
    return targets


def verify_game_model_delegate_thunks(elf: Elf64AArch64Analyzer, profile: dict) -> None:
    for symbol, slot_rva in game_model_delegate_slot_targets(elf, profile).items():
        rva = int(profile["symbols"][symbol]["rva"], 0)
        if rva != slot_rva:
            slot = profile["vtable_slots"][GAME_MODEL_DELEGATE_SLOTS[symbol]]
            raise ValueError(
                f"'{symbol}' RVA 0x{rva:x} disagrees with GameScene secondary vtable slot[{slot}] = 0x{slot_rva:x}"
            )


def parse_pattern(entry: dict) -> tuple[bytes, list[tuple[int, int]]]:
    prologue = bytes.fromhex(entry["bytes"])
    hint = entry["relocation"]
    raw = hint["pattern"]
    if not isinstance(raw, str):
        raise ValueError("Relocation pattern must be a string")
    tokens = raw.split()
    if (len(prologue) != 16 or len(raw.encode("utf-8")) > 384 or
            not 24 <= len(tokens) <= 96 or len(tokens) % 4 or
            any(not re.fullmatch(r"[0-9a-fA-F]{2}|\?\??", token) for token in tokens) or
            " ".join(tokens[:16]).lower() != prologue.hex(" ")):
        raise ValueError("Expected an aligned 24-96 byte pattern starting with the exact prologue")
    fixed_tail = [(i, int(token, 16)) for i, token in enumerate(tokens[16:], 16) if token[0] != "?"]
    if len(fixed_tail) < 8:
        raise ValueError("Relocation pattern needs at least eight fixed bytes after the prologue")
    return prologue, fixed_tail


def references_string(code: bytes, address: int, rodata: bytes, rodata_addr: int, anchor: bytes) -> bool:
    for offset in range(0, len(code) - 7, 4):
        adrp, add = struct.unpack_from("<II", code, offset)
        register = adrp & 31
        if (adrp & 0x9F000000 != 0x90000000 or add & 0xFFC00000 != 0x91000000 or
                register == 31 or (add >> 5) & 31 != register):
            continue
        pages = ((adrp >> 29) & 3) | (((adrp >> 5) & 0x7FFFF) << 2)
        if pages & (1 << 20):
            pages -= 1 << 21
        target = ((address + offset) & ~4095) + pages * 4096 + ((add >> 10) & 4095)
        start = target - rodata_addr
        if start >= 0 and (start == 0 or rodata[start - 1:start] == b"\0") and rodata.startswith(anchor, start):
            return True
    return False


class RelocationImage:
    def __init__(self, elf: Elf64AArch64Analyzer) -> None:
        self.text_addr, self.text = self._section(elf, ".text")
        self.rodata_addr, self.rodata = self._section(elf, ".rodata")
        self.elf = elf
        self.classes = None

    @staticmethod
    def _section(elf: Elf64AArch64Analyzer, name: str) -> tuple[int, bytes]:
        section = elf.sections.get(name)
        if section is None:
            return 0, b""
        return section["addr"], elf.read_section_at(name, section["addr"], section["size"])

    def resolve(self, entry: dict) -> tuple[str, int | None]:
        if entry.get("disabled"):
            return "disabled", None
        if "relocation" not in entry:
            return "unseeded", None

        prologue, fixed_tail = parse_pattern(entry)
        hint = entry["relocation"]
        span = len(hint["pattern"].split())
        anchor_text = hint.get("rodata_anchor", "")
        if not isinstance(anchor_text, str):
            raise ValueError("Relocation rodata_anchor must be a string")
        anchor = anchor_text.encode("utf-8")
        if "rodata_anchor" in hint and (not anchor or len(anchor) > 256 or b"\0" in anchor):
            raise ValueError("Invalid relocation rodata_anchor")

        def matches(offset: int) -> bool:
            address = self.text_addr + offset
            return (0 <= offset <= len(self.text) - span and address > 0 and address % 4 == 0 and
                    self.text.startswith(prologue, offset) and
                    all(self.text[offset + i] == byte for i, byte in fixed_tail) and
                    (not anchor or references_string(self.text[offset:offset + span], address,
                                                     self.rodata, self.rodata_addr, anchor + b"\0")))

        if "rtti" in hint:
            name, slot = hint["rtti"]["name"], hint["rtti"]["slot"]
            if (not isinstance(name, str) or not name or len(name.encode("utf-8")) > 200 or
                    type(slot) is not int or not 0 <= slot <= 4095):
                raise ValueError("Invalid relocation RTTI name or slot")
            if self.classes is None:
                self.classes = self.elf.extract_rtti_vtables()
            cls = self.classes.get(name)
            if cls is None or slot >= len(cls.vfuncs) or not matches(cls.vfuncs[slot] - self.text_addr):
                return "unresolved", None
            return ("rtti_rodata_signature" if anchor else "rtti_signature"), cls.vfuncs[slot]

        hit = None
        pos = self.text.find(prologue)
        while 0 <= pos <= len(self.text) - span:
            if matches(pos):
                if hit is not None:
                    return "ambiguous", None
                hit = self.text_addr + pos
            pos = self.text.find(prologue, pos + 1)
        if hit is None:
            return "unresolved", None
        return ("rodata_signature" if anchor else "signature"), hit
