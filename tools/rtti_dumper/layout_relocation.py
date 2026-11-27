"""Recover Profile vtable keys and struct offsets by comparing RTTI owners & aligned AArch64 code."""

from __future__ import annotations

import struct
from collections import defaultdict
from typing import TYPE_CHECKING, Any

from .function_relocation import _branch_target, layout_invariant_digest

if TYPE_CHECKING:
    from .dump_rtti import VTableInfo
    from .function_relocation import FunctionIndex, FunctionRelocator


# These groups are defined against a single primary vtable in the game bindings.
GROUP_OWNERS = {
    "AppDelegateSlots": "AppDelegate",
    "CocosLayoutSlots": "N7cocos2d2ui6LayoutE",
    "CocosNodeSlots": "N7cocos2d4NodeE",
    "CocosWidgetSlots": "N7cocos2d2ui6WidgetE",
    "DirectorSlots": "N7cocos2d8DirectorE",
    "FileUtilsSlots": "N7cocos2d9FileUtilsE",
    "GLViewImplSlots": "N7cocos2d10GLViewImplE",
    "SongSelectSeams": "SongSelectScene",
}

# The mixed groups in bindings/game/targets.hpp name the primary owner
# before the method or slot count. Secondary delegates are verified separately.
FIELD_OWNERS = {
    "CourseModeSeams.CourseCard": "CourseCardNode",
    "CourseModeSeams.CourseSelect": "CourseSelectScene",
    "CourseModeSeams.CourseResult": "CourseGameResultScene",
    "CourseModeSeams.ParallelEvent": "ParallelEventLayer",
    "CourseModeSeams.ParallelResult": "ParallelGameResultScene",
    "CustomSceneFactorySignatures.SceneInit": "N7cocos2d5SceneE",
    "GameplaySeams.GameScene": "GameScene",
    "GameplaySeams.LogicChart": "LogicChart",
    "GameplaySeams.LogicLongNote": "LogicLongNoteBase",
    "GameplaySeams.LogicNote": "LogicNote",
    "GameplaySeams.PauseLayer": "PauseLayer",
    "GameplaySeams.RenderNote": "RenderArcNote",
    "GraphicsMediaSignatures.NodeSetGLProgram": "N7cocos2d4NodeE",
    "PartnerAbilitySeams.Ability": "CharacterAbility",
    "PartnerAbilitySeams.BackgroundChar": "BackgroundCharacter",
    "PartnerAbilitySeams.CharacterAbility": "CharacterAbility",
    "StorySeams.StoryScene": "StorySceneV2",
    "StorySeams.VNScene": "VNScene",
    "StorySeams.VNScript": "VNScript",
    "StoryVnCommandSeams.VnCommand": "VNScriptSay",
}

# Each getter's source observation has to agree with the reviewed field offset.
# The instruction family also constrains the return width or address semantics.
# Format: field_name -> (vtable_slot_name, opcode, scale)
NODE_FIELD_GETTERS = {
    "Tag": ("GetTag", 0xB9400000, 2),
    "Name": ("GetName", 0x91000000, 0),
    "Parent": ("GetParent", 0xF9400000, 3),
    "ChildrenPtr": ("GetChildren", 0xF9400000, 3),
    "Position": ("GetPositionX", 0xBD400000, 2),
    "ScaleX": ("GetScaleX", 0xBD400000, 2),
    "ScaleY": ("GetScaleY", 0xBD400000, 2),
    "ScaleZ": ("GetScaleZ", 0xBD400000, 2),
    "SkewX": ("GetSkewX", 0xBD400000, 2),
    "SkewY": ("GetSkewY", 0xBD400000, 2),
    "Visible": ("IsVisible", 0x39400000, 0),
    "IgnoreAnchorPoint": ("IsIgnoreAnchor", 0x39400000, 0),
    "DisplayedOpacity": ("GetDisplayedOpacity", 0x39400000, 0),
    "RealOpacity": ("GetOpacity", 0x39400000, 0),
    "DisplayedColor": ("GetDisplayedColor", 0x91000000, 0),
    "RealColor": ("GetColor", 0x91000000, 0),
    "CascadeColor": ("IsCascadeColor", 0x39400000, 0),
    "CascadeOpacity": ("IsCascadeOpacity", 0x39400000, 0),
}

# Additional direct single-instruction virtual getters across other RTTI owners:
# struct_offset_key -> (owner_rtti, vtable_slot_key, opcode, scale)
EXTRA_FIELD_GETTERS = {
    "CocosWidgetSlots.TouchEnabledOffset": ("N7cocos2d2ui6WidgetE", "CocosWidgetSlots.IsTouchEnabled", 0x39400000, 0),
    "CocosWidgetSlots.SwallowTouchesOffset": ("N7cocos2d2ui6WidgetE", "CocosWidgetSlots.IsSwallowTouches", 0x39400000, 0),
    "GameplaySeams.GameSceneIsFinishedOffset": ("GameScene", "GameplaySeams.GameSceneIsFinishedSlot", 0x39400000, 0),
    "GameplaySeams.RenderNoteLogicNoteOffset": ("RenderArcNote", "GameplaySeams.RenderNoteGetLogicNoteSlot", 0xF9400000, 3),
}

# Map struct_offset key prefix -> owning RTTI class(es) / logical struct owner(s).
# Ordered from most specific prefix to least specific prefix.
OFFSET_PREFIX_OWNERS: tuple[tuple[str, tuple[str, ...]], ...] = (
    ("CocosNodeOffsets.", ("N7cocos2d4NodeE",)),
    ("CocosWidgetSlots.", ("N7cocos2d2ui6WidgetE",)),
    ("CocosCameraOffsets.", ("N7cocos2d6CameraE",)),
    ("CocosDrawNodeOffsets.", ("N7cocos2d8DrawNodeE",)),
    ("DirectorOffsets.", ("N7cocos2d8DirectorE", "N7cocos2d19DisplayLinkDirectorE")),
    ("GLViewOffsets.", ("N7cocos2d6GLViewE", "N7cocos2d10GLViewImplE")),
    ("HttpClientOffsets.", ("N7cocos2d7network10HttpClientE", "N7cocos2d7network11HttpRequestE", "N7cocos2d7network12HttpResponseE")),
    ("AudioManagerOffsets.", ("AudioManager",)),
    ("FmodProviderBgmAbi.", ("AudioProvider",)),
    ("SongSelectSeams.", ("SongSelectScene",)),
    ("GameplaySeams.GameScene", ("GameScene",)),
    ("GameplayTimelineOffsets.GameScene", ("GameScene",)),
    ("GameplaySeams.GameModel", ("GameModel",)),
    ("GameplaySeams.GameCamera", ("GameModel",)),
    ("GameplaySeams.GameLogic", ("GameModel",)),
    ("GameplaySeams.GameTimeline", ("GameModel",)),
    ("GameplaySeams.GameStateOffset", ("GameModel",)),
    ("GameplaySeams.GameDelegate", ("GameModel",)),
    ("GameplaySeams.GameCurrent", ("GameModel",)),
    ("GameplaySeams.GameEnwiden", ("GameModel",)),
    ("GameplaySeams.GameExtra", ("GameModel",)),
    ("GameplaySeams.GameFlag", ("GameModel",)),
    ("GameplaySeams.GameNotes", ("GameModel",)),
    ("GameplaySeams.GameActiveTouches", ("GameModel",)),
    ("GameplaySeams.GameIsPaused", ("GameModel",)),
    ("GameplaySeams.GameInputBypass", ("GameModel",)),
    ("GameplaySeams.GameState", ("ScoreState",)),
    ("GameplaySeams.LifeBarState", ("LifeBarState",)),
    ("GameplaySeams.LogicChart", ("LogicChart",)),
    ("ChartCompilationSignatures.LogicNote", ("LogicNote",)),
    ("GameplaySeams.LogicNote", ("LogicNote",)),
    ("GameplaySeams.LogicLongNote", ("LogicLongNoteBase", "LogicHoldNote", "LogicArcNote")),
    ("GameplaySeams.LogicHold", ("LogicHoldNote",)),
    ("GameplaySeams.LogicArcTap", ("LogicArcTapNote",)),
    ("GameplaySeams.LogicArcGroup", ("LogicArcGroup",)),
    ("GameplaySeams.LogicArc", ("LogicArcNote",)),
    ("GameplaySeams.LogicCameraControl", ("LogicCameraControl",)),
    ("GameplaySeams.LogicSceneControl", ("LogicSceneControl",)),
    ("GameplaySeams.LogicTimingEvent", ("LogicTimingEvent",)),
    ("GameplaySeams.TrackLayer", ("TrackLayer",)),
    ("GameplaySeams.TrackBase", ("TrackBase",)),
    ("GameplaySeams.UILayer", ("UILayer",)),
    ("GameplaySeams.PauseLayer", ("PauseLayer",)),
    ("NativeMenuOffsets.PauseOverlay", ("PauseLayer",)),
    ("GameplaySeams.VisualHandler", ("GameSceneVisualControlHandler",)),
    ("GameplaySeams.RenderArc", ("RenderArcNote", "RenderArcTapNote")),
    ("GameplaySeams.RenderNote", ("RenderArcNote", "RenderArcTapNote", "RenderFlickNote")),
    ("GameplaySeams.Timeline", ("GameTimeline",)),
    ("GameplayTimelineOffsets.Clock", ("GameTimeline",)),
    ("GameplaySeams.BackgroundImage", ("BackgroundImage",)),
    ("GameplaySeams.BackgroundHp", ("BackgroundLayer",)),
    ("GameplaySeams.MainMenu", ("MainMenuScene",)),
    ("GameplaySeams.NotePos", ("NotePosition",)),
    ("GameplaySeams.ReplayQueue", ("ReplayQueue",)),
    ("LiveCatalogOffsets.SongList", ("SongListLayer",)),
    ("LiveCatalogOffsets.Cell", ("SongSelectionCell",)),
    ("LiveCatalogOffsets.Songs", ("SongDatabase",)),
    ("LiveCatalogOffsets.Packs", ("SongDatabase",)),
    ("LiveCatalogOffsets.Favorites", ("SongDatabase",)),
    ("LiveCatalogOffsets.Song", ("Song",)),
    ("LiveCatalogOffsets.Pack", ("Pack",)),
    ("LiveCatalogOffsets.Diff", ("SongDifficulty",)),
    ("StorySeams.VNScene", ("VNScene",)),
    ("StorySeams.Story", ("StorySceneV2",)),
    ("StoryVnCommandSeams.", ("VNScriptSay", "VNScriptHide", "VNScriptMove", "VNScriptPlay")),
)

# Profile symbol prefix -> logical owner class whose `this` pointer is in X0 on entry.
SYMBOL_OWNER_PREFIXES: tuple[tuple[str, str], ...] = (
    ("GameSceneVisualControlHandler::", "GameSceneVisualControlHandler"),
    ("GameScene::", "GameScene"),
    ("GameModel::", "GameModel"),
    ("ScoreState::", "ScoreState"),
    ("LogicChart::", "LogicChart"),
    ("LogicNote::", "LogicNote"),
    ("LogicLongNoteBase::", "LogicLongNoteBase"),
    ("LogicArcNote::", "LogicArcNote"),
    ("LogicHoldNote::", "LogicHoldNote"),
    ("GameTimeline::", "GameTimeline"),
    ("TrackLayer::", "TrackLayer"),
    ("SongSelectScene::", "SongSelectScene"),
    ("SongListLayer::", "SongListLayer"),
    ("SongSelectionCell::", "SongSelectionCell"),
    ("SongDatabase::", "SongDatabase"),
    ("SongDifficulty::", "SongDifficulty"),
    ("Song::", "Song"),
    ("AudioManager::", "AudioManager"),
    ("PauseLayer::", "PauseLayer"),
    ("UILayer::", "UILayer"),
    ("CameraController::", "CameraController"),
    ("cocos2d::network::HttpClient::", "N7cocos2d7network10HttpClientE"),
    ("cocos2d::Director::", "N7cocos2d8DirectorE"),
    ("Director::", "N7cocos2d8DirectorE"),
    ("cocos2d::ui::Widget::", "N7cocos2d2ui6WidgetE"),
    ("ui::Widget::", "N7cocos2d2ui6WidgetE"),
    ("Node::", "N7cocos2d4NodeE"),
)

# Verified 1-hop pointer-field edges: (parent_owner, struct_offset_key) -> child_owner.
# When a verified function of parent_owner loads `ldr xK, [parent_reg, #old_ptr_off]`,
# xK is tracked as a pointer to child_owner so child_owner member accesses are also recovered!
CHILD_POINTER_EDGES: tuple[tuple[str, str, str], ...] = (
    ("GameScene", "GameplaySeams.GameSceneGameModelOffset", "GameModel"),
    ("GameScene", "GameplaySeams.GameSceneLogicChartOffset", "LogicChart"),
    ("GameScene", "GameplaySeams.GameSceneTrackLayerOffset", "TrackLayer"),
    ("GameScene", "GameplaySeams.GameSceneUILayerOffset", "UILayer"),
    ("GameScene", "GameplaySeams.GameSceneBackgroundLayerOffset", "BackgroundLayer"),
    ("GameScene", "GameplaySeams.GameSceneVisualHandlerOffset", "GameSceneVisualControlHandler"),
    ("GameScene", "GameplaySeams.GameSceneReplayCursorObjOffset", "ReplayQueue"),
    ("GameModel", "GameplaySeams.GameStateOffset", "ScoreState"),
    ("GameModel", "GameplaySeams.GameTimelineOffset", "GameTimeline"),
    ("GameModel", "GameplaySeams.GameLogicChartOffset", "LogicChart"),
    ("GameModel", "GameplaySeams.GameCameraControllerOffset", "CameraController"),
    ("GameSceneVisualControlHandler", "GameplaySeams.VisualHandlerGameModelOffset", "GameModel"),
    ("GameSceneVisualControlHandler", "GameplaySeams.VisualHandlerLogicChartOffset", "LogicChart"),
    ("GameSceneVisualControlHandler", "GameplaySeams.VisualHandlerTrackLayerOffset", "TrackLayer"),
    ("LogicNote", "GameplaySeams.LogicNoteStartPosOffset", "NotePosition"),
    ("LogicNote", "GameplaySeams.LogicNoteEndPosOffset", "NotePosition"),
    ("LogicNote", "GameplaySeams.LogicNoteTimingEventOffset", "LogicTimingEvent"),
    ("LogicNote", "GameplaySeams.LogicNoteRenderNoteOffset", "RenderArcNote"),
    ("Song", "LiveCatalogOffsets.SongPackPtrOffset", "Pack"),
    ("SongSelectionCell", "LiveCatalogOffsets.CellSongPtrOffset", "Song"),
    ("AudioManager", "AudioManagerOffsets.AudioProviderFieldOffset", "AudioProvider"),
)

# Factory symbol -> allocation SizeBytes key (recovered via `mov w0, #size; bl operator new@plt`).
FACTORY_SIZE_KEYS: tuple[tuple[str, str], ...] = (
    ("GameScene::GameScene", "GameplaySeams.GameSceneSizeBytes"),
    ("TrackLayer::init", "GameplaySeams.TrackLayerSizeBytes"),
)


def _match_vtable_slot_pairs(
    old_table: VTableInfo,
    new_table: VTableInfo,
    matcher: FunctionRelocator,
) -> dict[int, tuple[int, str]]:
    """Map old_slot -> (new_slot, evidence) using global anchors plus vtable-scoped exact/layout-invariant matches."""
    anchors: dict[int, tuple[int, str]] = {}
    for old_slot, old_fn in enumerate(old_table.vfuncs):
        if old_fn <= 0 or matcher.source.containing(old_fn) != old_fn:
            continue
        evidence, new_fn = matcher.resolve(old_fn)
        if new_fn is None or evidence.endswith("_review_required"):
            continue
        hits = [index for index, value in enumerate(new_table.vfuncs) if value == new_fn]
        if len(hits) == 1:
            anchors[old_slot] = (hits[0], evidence)

    src_obj = getattr(matcher, "source", None)
    tgt_obj = getattr(matcher, "target", None)
    src_funcs = getattr(src_obj, "functions", None)
    tgt_funcs = getattr(tgt_obj, "functions", None)
    src_elf = getattr(src_obj, "elf", None)
    tgt_elf = getattr(tgt_obj, "elf", None)
    if not src_funcs or not tgt_funcs or src_elf is None or tgt_elf is None:
        return anchors

    sorted_anchors = sorted((ao, an) for ao, (an, _) in anchors.items())
    same_len = len(old_table.vfuncs) == len(new_table.vfuncs)
    matched = dict(anchors)
    claimed_new = {an for an, _ in anchors.values()}

    for old_slot, old_fn in enumerate(old_table.vfuncs):
        if old_slot in matched:
            continue
        old_fc = src_funcs.get(old_fn)
        if old_fc is None:
            continue
        lo = 0
        hi = len(new_table.vfuncs) - 1
        for ao, an in sorted_anchors:
            if ao < old_slot:
                lo = max(lo, an + (old_slot - ao) if same_len else an + 1)
            elif ao > old_slot:
                hi = min(hi, an - (ao - old_slot) if same_len else an - 1)
                break
        if lo > hi:
            continue

        # 1. Exact digest match unique inside monotonic window [lo..hi]
        exact_hits = [
            j
            for j in range(lo, hi + 1)
            if j not in claimed_new
            and new_table.vfuncs[j] in tgt_funcs
            and tgt_funcs[new_table.vfuncs[j]].digest == old_fc.digest
        ]
        if len(exact_hits) == 1:
            matched[old_slot] = (exact_hits[0], "vtable_scoped_exact_digest")
            claimed_new.add(exact_hits[0])
            continue

        # 2. Layout-invariant digest match unique inside monotonic window [lo..hi]
        old_code = src_elf.read_code_at(old_fn, old_fc.size)
        old_li = layout_invariant_digest(old_code, old_fn)
        li_hits = []
        for j in range(lo, hi + 1):
            if j in claimed_new:
                continue
            cand_fn = new_table.vfuncs[j]
            cand_fc = tgt_funcs.get(cand_fn)
            if cand_fc is None or cand_fc.size != old_fc.size:
                continue
            cand_code = tgt_elf.read_code_at(cand_fn, cand_fc.size)
            if layout_invariant_digest(cand_code, cand_fn) == old_li:
                li_hits.append(j)
        if len(li_hits) == 1:
            matched[old_slot] = (li_hits[0], "vtable_scoped_layout_invariant")
            claimed_new.add(li_hits[0])

    return matched


def recover_primary_slots(
    source: dict[str, VTableInfo], target: dict[str, VTableInfo],
    slots: dict[str, int], matcher: FunctionRelocator,
) -> dict[str, dict]:
    recovered = {}
    owner_slot_maps: dict[str, dict[int, tuple[int, str]]] = {}
    for key, old_slot in slots.items():
        group, _, field = key.partition(".")
        count = field == "ExpectedSlotCount" or field.endswith("ExpectedSlots")
        owner = GROUP_OWNERS.get(group) or next(
            (name for prefix, name in FIELD_OWNERS.items() if key.startswith(prefix)), None,
        )
        if owner not in source or owner not in target:
            continue
        old_table, new_table = source[owner], target[owner]
        if count:
            if old_slot == old_table.vfunc_count and new_table.vfunc_count:
                recovered[key] = {"value": new_table.vfunc_count, "owner": owner, "evidence": "rtti_vtable_count"}
            continue
        if not 0 <= old_slot < len(old_table.vfuncs):
            continue
        if owner not in owner_slot_maps:
            owner_slot_maps[owner] = _match_vtable_slot_pairs(old_table, new_table, matcher)
        hit = owner_slot_maps[owner].get(old_slot)
        if hit is not None:
            new_slot, evidence = hit
            recovered[key] = {"value": new_slot, "owner": owner, "evidence": evidence}
    return recovered


def _direct_getter_offset(index: FunctionIndex, address: int, opcode: int, scale: int) -> int | None:
    bounds = index.functions.get(address)
    if bounds is None or bounds.size != 8:
        return None
    first, last = struct.unpack("<II", index.elf.read_code_at(address, 8))
    if first & 0xFFC003FF != opcode or last != 0xD65F03C0:
        return None
    return ((first >> 10) & 0xFFF) << scale


def recover_node_offsets(
    source: dict[str, VTableInfo], target: dict[str, VTableInfo],
    source_slots: dict[str, int], recovered_slots: dict[str, dict],
    offsets: dict[str, int], matcher: FunctionRelocator,
) -> dict[str, int]:
    recovered: dict[str, int] = {}

    def _try_getter(owner: str, slot_key: str, off_key: str, opcode: int, scale: int) -> None:
        if owner not in source or owner not in target:
            return
        if slot_key not in recovered_slots or slot_key not in source_slots or off_key not in offsets:
            return
        old_slot = source_slots[slot_key]
        new_slot = recovered_slots[slot_key]["value"]
        if not (0 <= old_slot < len(source[owner].vfuncs) and 0 <= new_slot < len(target[owner].vfuncs)):
            return
        old_address = source[owner].vfuncs[old_slot]
        new_address = target[owner].vfuncs[new_slot]
        if _direct_getter_offset(matcher.source, old_address, opcode, scale) != offsets[off_key]:
            return
        value = _direct_getter_offset(matcher.target, new_address, opcode, scale)
        if value is not None:
            recovered[off_key] = value

    node_owner = GROUP_OWNERS["CocosNodeSlots"]
    for field, (getter, opcode, scale) in NODE_FIELD_GETTERS.items():
        _try_getter(node_owner, f"CocosNodeSlots.{getter}", f"CocosNodeOffsets.{field}", opcode, scale)

    for off_key, (owner, slot_key, opcode, scale) in EXTRA_FIELD_GETTERS.items():
        _try_getter(owner, slot_key, off_key, opcode, scale)

    return recovered


def _decode_mem_or_add(word: int) -> tuple[str, int, int, int, int] | None:
    """Decode non-SP AArch64 unsigned-imm LDR/STR/LDP/STP/ADD. Returns (kind, scale, rn, rt, imm)."""
    rn = (word >> 5) & 31
    if rn == 31:
        return None
    rt = word & 31
    if (word & 0xFFC00000) == 0x91000000:
        return ("add", 0, rn, rt, (word >> 10) & 0xFFF)
    if (word & 0x3B000000) == 0x39000000:
        vec = bool(word & 0x04000000)
        size = (word >> 30) & 3
        opc = (word >> 22) & 3
        scale = (4 if (size == 0 and (opc & 2)) else size) if vec else size
        return (f"mem_{'v' if vec else 'r'}_{size}_{opc}", scale, rn, rt, ((word >> 10) & 0xFFF) << scale)
    if (word & 0x3B800000) == 0x29000000:
        vec = bool(word & 0x04000000)
        opc = (word >> 30) & 3
        scale = (2 + opc) if vec else (2 if opc == 0 else (3 if opc == 2 else 2))
        imm7 = (word >> 15) & 0x7F
        if imm7 & 0x40:
            imm7 -= 0x80
        if imm7 < 0:
            return None
        return (f"pair_{'v' if vec else 'r'}_{opc}", scale, rn, rt, imm7 << scale)
    return None


def _is_aarch64_store(word: int) -> bool:
    if (word & 0x3B000000) == 0x39000000 and ((word >> 22) & 3) == 0:
        return True
    if (word & 0x3A000000) == 0x28000000 and not ((word >> 22) & 1):
        return True
    return False


def _is_64bit_load(word: int) -> bool:
    return (word & 0xFFC00000) == 0xF9400000


def _extract_cfg_sound_owner_transitions(
    w1: list[int],
    w2: list[int],
    base_addr: int,
    root_owner: str,
    child_edges: dict[tuple[str, int], str],
) -> list[tuple[str, int, int]]:
    """Extract CFG-sound `(owner_class, old_offset, new_offset)` transitions from an aligned function pair.

    Tracks `this` (`x0`) plus entry-block callee-saved copies that are never overwritten later in the
    function, resets volatile registers at all CFG join targets and calls, and follows verified 1-hop
    64-bit pointer-field loads (`ldr xK, [owner_reg, #edge_off]`) into child object types.
    """
    n = len(w1)
    if n == 0 or n != len(w2):
        return []
    end = base_addr + n * 4
    branch_targets: set[int] = set()
    for i, w in enumerate(w1):
        t = _branch_target(w, base_addr + i * 4)
        if t is not None and base_addr <= t < end:
            branch_targets.add((t - base_addr) // 4)

    # Identify callee-saved registers copied from x0 in entry block (before first branch/call/join)
    entry_this = {0}
    callee_saved_this: set[int] = set()
    for i, x in enumerate(w1):
        if i in branch_targets:
            break
        if (x & 0xFFE0FFE0) == 0xAA0003E0:  # mov xD, xS
            src, dst = (x >> 16) & 31, x & 31
            if src in entry_this and dst != 31:
                entry_this.add(dst)
                if 19 <= dst <= 28:
                    callee_saved_this.add(dst)
            else:
                entry_this.discard(dst)
        elif (
            (x & 0xFC000000) == 0x94000000
            or (x & 0xFFFFFC1F) == 0xD63F0000
            or _branch_target(x, base_addr + i * 4) is not None
        ):
            break
        elif not _is_aarch64_store(x):
            dst = x & 31
            if dst != 0 or i > 0:
                entry_this.discard(dst)

    # Drop any callee-saved register written more than once outside SP prologue/epilogue restores
    for r in list(callee_saved_this):
        writes = 0
        for x in w1:
            if _is_aarch64_store(x):
                continue
            if (
                _branch_target(x, 0) is not None
                or (x & 0xFC000000) == 0x94000000
                or (x & 0xFFFFFC1F) in (0xD63F0000, 0xD65F0000, 0xD61F0000)
            ):
                continue
            if (x & 0x3A000000) == 0x28000000 and ((x >> 5) & 31) == 31:
                continue
            if (x & 31) == r:
                writes += 1
            elif (x & 0x3A000000) == 0x28000000 and ((x >> 10) & 31) == r:
                writes += 1
        if writes > 1:
            callee_saved_this.discard(r)

    obs: list[tuple[str, int, int]] = []
    # Map reg -> owner class name (initialized with x0 = root_owner)
    reg_owner: dict[int, str] = {0: root_owner}
    for i, (x, y) in enumerate(zip(w1, w2, strict=True)):
        if i in branch_targets:
            reg_owner = {r: root_owner for r in callee_saved_this}
        if (x & 0xFFE0FFE0) == 0xAA0003E0:  # mov xD, xS
            src, dst = (x >> 16) & 31, x & 31
            if src in reg_owner and dst != 31:
                reg_owner[dst] = reg_owner[src]
            else:
                reg_owner.pop(dst, None)
            continue

        d1, d2 = _decode_mem_or_add(x), _decode_mem_or_add(y)
        new_child_binding: tuple[int, str] | None = None
        if d1 and d2 and d1[0] == d2[0] and d1[2] == d2[2]:
            base_owner = reg_owner.get(d1[2])
            if base_owner is not None and d1[4] >= 8:
                obs.append((base_owner, d1[4], d2[4]))
                if _is_64bit_load(x) and _is_64bit_load(y):
                    child = child_edges.get((base_owner, d1[4]))
                    if child is not None and d1[3] != 31:
                        new_child_binding = (d1[3], child)

        if (x & 0xFC000000) == 0x94000000 or (x & 0xFFFFFC1F) == 0xD63F0000:
            reg_owner = {r: root_owner for r in reg_owner if r in callee_saved_this}
        elif (x & 0x7C000000) == 0x14000000 or (x & 0xFFFFFC1F) in (0xD65F0000, 0xD61F0000):
            reg_owner = {}
        elif not _is_aarch64_store(x):
            reg_owner.pop(x & 31, None)
            if (x & 0x3A000000) == 0x28000000:
                reg_owner.pop((x >> 10) & 31, None)

        if new_child_binding is not None:
            reg_owner[new_child_binding[0]] = new_child_binding[1]

    return obs


def recover_aligned_struct_offsets(
    source_vtables: dict[str, VTableInfo],
    target_vtables: dict[str, VTableInfo],
    base_profile: dict[str, Any],
    symbol_results: dict[str, dict[str, Any]],
    matcher: FunctionRelocator,
) -> tuple[dict[str, int], dict[str, dict[str, Any]]]:
    """Recover struct_offsets via CFG-sound `this` & 1-hop child-pointer alignment across verified functions.

    Uses only verified (old_fn, new_fn) pairs whose AArch64 instruction sequences match by exact or
    layout-invariant digest, and accepts an offset ONLY when all observations agree unanimously.
    """
    src_obj = getattr(matcher, "source", None)
    tgt_obj = getattr(matcher, "target", None)
    src_funcs = getattr(src_obj, "functions", None)
    tgt_funcs = getattr(tgt_obj, "functions", None)
    src_elf = getattr(src_obj, "elf", None)
    tgt_elf = getattr(tgt_obj, "elf", None)
    if not src_funcs or not tgt_funcs or src_elf is None or tgt_elf is None:
        return {}, {}

    base_offsets: dict[str, int] = base_profile.get("struct_offsets") or {}
    child_edges: dict[tuple[str, int], str] = {}
    for parent_owner, edge_key, child_owner in CHILD_POINTER_EDGES:
        edge_off = base_offsets.get(edge_key)
        if isinstance(edge_off, int) and edge_off > 0:
            child_edges[(parent_owner, edge_off)] = child_owner

    # Collect verified aligned (old_fn, new_fn) pairs per owning class
    owner_votes: dict[str, dict[int, set[int]]] = defaultdict(lambda: defaultdict(set))
    owner_evidence: dict[str, dict[int, set[str]]] = defaultdict(lambda: defaultdict(set))
    seen_pairs: set[tuple[str, int, int]] = set()

    def _process_pair(owner: str, f1: int, f2: int, tag: str) -> None:
        if (owner, f1, f2) in seen_pairs:
            return
        c1, c2 = src_funcs.get(f1), tgt_funcs.get(f2)
        if c1 is None or c2 is None or c1.size != c2.size or c1.size < 8:
            return
        b1 = src_elf.read_code_at(f1, c1.size)
        b2 = tgt_elf.read_code_at(f2, c2.size)
        if c1.digest != c2.digest and layout_invariant_digest(b1, f1) != layout_invariant_digest(b2, f2):
            return
        seen_pairs.add((owner, f1, f2))
        w1 = [w for w, in struct.iter_unpack("<I", b1)]
        w2 = [w for w, in struct.iter_unpack("<I", b2)]
        for obs_owner, old_off, new_off in _extract_cfg_sound_owner_transitions(w1, w2, f1, owner, child_edges):
            owner_votes[obs_owner][old_off].add(new_off)
            owner_evidence[obs_owner][old_off].add(tag)

    # 1. All shared owning RTTI vtables
    needed_rtti = {c for _, cs in OFFSET_PREFIX_OWNERS for c in cs} | {p for p, _, _ in CHILD_POINTER_EDGES}
    for cname in sorted(needed_rtti):
        if cname not in source_vtables or cname not in target_vtables:
            continue
        ot, nt = source_vtables[cname], target_vtables[cname]
        slot_map = _match_vtable_slot_pairs(ot, nt, matcher)
        for old_slot, (new_slot, _ev) in slot_map.items():
            f1 = ot.vfuncs[old_slot]
            f2 = nt.vfuncs[new_slot]
            _process_pair(cname, f1, f2, f"vtable:{cname}[{old_slot}->{new_slot}]")

    # 2. All relocated profile symbols mapped to their owning class
    for sym_name, info in sorted(symbol_results.items()):
        if info.get("status") != "relocated" or not info.get("old_rva") or not info.get("new_rva"):
            continue
        owner = next((ow for pf, ow in SYMBOL_OWNER_PREFIXES if sym_name.startswith(pf)), None)
        if owner is None:
            continue
        r1 = int(info["old_rva"], 0)
        r2 = int(info["new_rva"], 0)
        if matcher.source.containing(r1) != r1 or matcher.target.containing(r2) != r2:
            continue
        _process_pair(owner, r1, r2, f"symbol:{sym_name}")

    # 3. Synthesize unanimous offset recoveries per profile key
    recovered: dict[str, int] = {}
    evidence_map: dict[str, dict[str, Any]] = {}
    for key, old_val in sorted(base_offsets.items()):
        if not isinstance(old_val, int) or old_val <= 0:
            continue
        # Exclude non-offset size/stride/code-offset metadata entries
        if any(tok in key for tok in ("SizeBytes", "Stride", "Size", "CodeOff", "Slot")):
            if not (key.endswith("Offset") or key.endswith("Off")):
                continue
        owners = next((cs for pf, cs in OFFSET_PREFIX_OWNERS if key.startswith(pf)), None)
        if not owners:
            continue
        votes: set[int] = set()
        ev_tags: set[str] = set()
        for ow in owners:
            votes.update(owner_votes[ow].get(old_val, ()))
            ev_tags.update(owner_evidence[ow].get(old_val, ()))
        if len(votes) == 1:
            new_val = next(iter(votes))
            recovered[key] = new_val
            evidence_map[key] = {
                "value": new_val,
                "old_value": old_val,
                "owners": list(owners),
                "evidence": "aligned_instruction_consensus",
                "sources": sorted(ev_tags)[:6],
            }

    return recovered, evidence_map
