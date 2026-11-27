#!/usr/bin/env python3
"""Unified Python tooling test suite (runnable under both `pytest` and `python -m unittest`)."""

from __future__ import annotations

import pathlib
import struct
import subprocess
import sys
import tempfile
import unittest
from collections import defaultdict
from types import SimpleNamespace

TOOLS_DIR = pathlib.Path(__file__).resolve().parent
REPO_ROOT = TOOLS_DIR.parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import audit_runtime_ast  # noqa: E402
import audit_sdk_static  # noqa: E402
import sdk_runtime_codegen  # noqa: E402
from rtti_dumper.function_relocation import (  # noqa: E402
    FunctionRelocator,
    _fingerprint,
    function_ranges,
    layout_invariant_digest,
)
from rtti_dumper.layout_relocation import (  # noqa: E402
    recover_aligned_struct_offsets,
    recover_node_offsets,
    recover_primary_slots,
)
from upgrade_game_version import reconcile_reference_votes  # noqa: E402


def _run_tool(rel_script: str, *args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(REPO_ROOT / rel_script), *args],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
        check=False,
    )


class ToolsSelfTestSuite(unittest.TestCase):
    def _assert_tool_ok(self, rel_script: str, *args: str) -> None:
        proc = _run_tool(rel_script, *args)
        self.assertEqual(
            proc.returncode,
            0,
            msg=f"{rel_script} {' '.join(args)} failed (rc={proc.returncode}):\n{proc.stdout}\n{proc.stderr}",
        )

    def test_mini_yaml_self_test(self) -> None:
        self._assert_tool_ok("tools/mini_yaml.py", "--self-test")

    def test_gen_module_topology_self_test(self) -> None:
        self._assert_tool_ok("tools/gen_module_topology.py", "--self-test")

    def test_sdk_idl_self_test(self) -> None:
        self._assert_tool_ok("tools/sdk_idl.py", "--self-test")

    def test_check_c_abi_self_test(self) -> None:
        self._assert_tool_ok("tools/check_c_abi.py", "--self-test")

    def test_gen_binding_profile_check(self) -> None:
        self._assert_tool_ok("tools/gen_binding_profile.py", "--check")

    def test_gen_binding_facts_snapshot_check_all_and_self_test(self) -> None:
        self._assert_tool_ok("tools/gen_binding_facts_snapshot.py", "--check-all")
        self._assert_tool_ok("tools/gen_binding_facts_snapshot.py", "--self-test")

    def test_pack_extension_manifests_check(self) -> None:
        self._assert_tool_ok("tools/pack_extension_manifests.py", "--check")

    def test_amod_packager_self_test(self) -> None:
        self._assert_tool_ok("tools/amod_packager.py", "--self-test")

    def test_ipc_dev_cli_self_test(self) -> None:
        self._assert_tool_ok("tools/ipc_client/ark_dev_cli.py", "--self-test")

    def test_ipc_dap_adapter_self_test(self) -> None:
        self._assert_tool_ok("tools/ipc_client/ark_dap_adapter.py", "--self-test")

    def test_audit_runtime_ast_self_test_and_contracts(self) -> None:
        self._assert_tool_ok("tools/audit_runtime_ast.py", "--self-test")
        self.assertEqual(audit_runtime_ast.run_self_test(), 0)

    def test_upgrade_game_version_self_test(self) -> None:
        self._assert_tool_ok("tools/upgrade_game_version.py", "--self-test")

    def test_validate_schemas_self_test(self) -> None:
        self._assert_tool_ok("tools/validate_schemas.py", "--self-test")

    def test_gen_repo_stats_check_and_self_test(self) -> None:
        self._assert_tool_ok("tools/gen_repo_stats.py", "--self-test")
        self._assert_tool_ok("tools/gen_repo_stats.py", "--check")

    def test_gen_api_binding_cost_graph_check_and_self_test(self) -> None:
        self._assert_tool_ok("tools/gen_api_binding_cost_graph.py", "--self-test")
        self._assert_tool_ok("tools/gen_api_binding_cost_graph.py", "--check")

    def test_check_generated_artifacts_self_test(self) -> None:
        self._assert_tool_ok("tools/check_generated_artifacts.py", "--self-test")

    def test_function_ranges_cross_check_fde_extent(self) -> None:
        frame_addr, header_addr, text_addr = 0x4000, 0x5000, 0x7000
        cie = b"\0\0\0\0\x01zR\0\x01\x7c\x1e\x01\x1b"
        fde_offset = len(cie) + 4
        frame = struct.pack("<I", len(cie)) + cie + struct.pack(
            "<IIii", 12, fde_offset + 4, text_addr - frame_addr - fde_offset - 8, 32,
        )
        header = struct.pack(
            "<BBBBiIii", 1, 0x1b, 3, 0x3b, frame_addr - header_addr - 4, 1,
            text_addr - header_addr, frame_addr + fde_offset - header_addr,
        )
        contents = {".eh_frame": frame, ".eh_frame_hdr": header, ".text": bytes(32)}
        sections = {
            name: {"addr": addr, "size": len(contents[name])}
            for name, addr in ((".eh_frame", frame_addr), (".eh_frame_hdr", header_addr), (".text", text_addr))
        }
        image = SimpleNamespace(sections=sections, read_section_at=lambda name, *_args: contents[name])
        self.assertEqual(function_ranges(image), {text_addr: 32})
        contents[".eh_frame"] = frame[:-4] + struct.pack("<i", 36)
        self.assertEqual(function_ranges(image), {})

    def test_function_relocation_rejects_indistinguishable_clones(self) -> None:
        def make_index(base: int, with_clone: bool, *, changed_body: bool = False) -> SimpleNamespace:
            nop, ret = 0xd503201f, 0xd65f03c0
            callees = (base + 0x80, base + 0x100) if with_clone else (base + 0x80,)
            immediate = 0x52800120 if changed_body else 0x52800100
            bodies = {address: (immediate, nop, nop, ret) for address in callees}
            for index in range(2):
                address = base + 0x200 + index * 0x40
                bl = 0x94000000 | (((callees[0] - address) // 4) & 0x3ffffff)
                bodies[address] = (bl, 0x52800000 + 32 * index, nop, nop, nop, nop, nop, ret)
            functions = {}
            digests = defaultdict(list)
            for address, words in bodies.items():
                code = struct.pack(f"<{len(words)}I", *words)
                functions[address] = _fingerprint(code, address)
                digests[functions[address].digest].append(address)
            return SimpleNamespace(
                functions=functions, by_digest=digests, export_names={}, plt={}, got={}, rtti_refs={},
                slots={base + 0x200: {("DemoCaller", 2)}} if changed_body else {},
                containing=lambda address: address if address in functions else None, string_at=lambda _: None,
            )

        old = make_index(0x1000, False)
        new = make_index(0x2000, False)
        match = FunctionRelocator(old, new)
        self.assertEqual(match.resolve(0x1080), ("function_body_and_callers", 0x2080))
        new_with_clone = FunctionRelocator(old, make_index(0x2000, True))
        self.assertEqual(new_with_clone.resolve(0x1080), ("function_clone_ambiguous", None))
        old.slots[0x1200] = {("DemoCaller", 2)}
        new_with_changes = FunctionRelocator(old, make_index(0x2000, False, changed_body=True))
        self.assertEqual(new_with_changes.resolve(0x1080), ("changed_body_review_required", 0x2080))

    def test_adrp_provenance_survives_only_consistent_loop_edges(self) -> None:
        def code(global_offset: int, field_offset: int = 2, *, overwrite_page: bool = False) -> bytes:
            words = (
                0x90000013,  # ADRP x19, current page
                0xf9400268 | (global_offset << 10),  # LDR x8, [x19, #offset]
                0xaa0003f3 if overwrite_page else 0xd503201f,  # MOV x19, x0 or NOP
                0x35ffffc0,  # CBNZ w0, the load at index 1
                0xf9400001 | (field_offset << 10),  # LDR x1, [x0, #field]
                0xd65f03c0,
            )
            return struct.pack("<6I", *words)

        source = _fingerprint(code(4), 0x1000)
        target = _fingerprint(code(8), 0x2000)
        self.assertEqual(source.digest, target.digest)
        self.assertEqual(source.data_refs, {4: 0x1020})
        self.assertEqual(target.data_refs, {4: 0x2040})
        self.assertNotEqual(target.digest, _fingerprint(code(8, field_offset=3), 0x2000).digest)
        clobbered = _fingerprint(code(4, overwrite_page=True), 0x1000)
        self.assertEqual(clobbered.data_refs, {})
        self.assertNotEqual(clobbered.digest, _fingerprint(code(8, overwrite_page=True), 0x1000).digest)

    def test_vtable_slot_relocation_checks_the_named_owner_and_uniqueness(self) -> None:
        source = {"AppDelegate": SimpleNamespace(vfunc_count=2, vfuncs=[0x1000, 0x1010])}
        target = {"AppDelegate": SimpleNamespace(vfunc_count=3, vfuncs=[0x2010, 0x2030, 0x2000])}
        matcher = SimpleNamespace(
            source=SimpleNamespace(containing=lambda address: address),
            resolve=lambda address: ("dynamic_symbol", address + 0x1000),
        )
        slots = {"AppDelegateSlots.ExpectedSlotCount": 2, "AppDelegateSlots.ApplicationDidFinishLaunching": 0}
        recovered = recover_primary_slots(source, target, slots, matcher)
        self.assertEqual(recovered["AppDelegateSlots.ExpectedSlotCount"]["value"], 3)
        self.assertEqual(recovered["AppDelegateSlots.ApplicationDidFinishLaunching"]["value"], 2)
        target["AppDelegate"].vfuncs[0] = 0x2000
        recovered = recover_primary_slots(source, target, slots, matcher)
        self.assertNotIn("AppDelegateSlots.ApplicationDidFinishLaunching", recovered)

    def test_reference_votes_require_agreement_and_never_override_conflict(self) -> None:
        self.assertEqual(
            reconcile_reference_votes("function_digest_unmatched", None, {"release_a": 0x1000}),
            ("function_digest_unmatched", None),
        )
        self.assertEqual(
            reconcile_reference_votes("function_digest_unmatched", None, {"release_a": 0x1000, "release_b": 0x1000}),
            ("reference_consensus", 0x1000),
        )
        self.assertEqual(
            reconcile_reference_votes("function_body_and_reference", 0x2000, {"release_a": 0x1000, "release_b": 0x1000}),
            ("conflicting_reference_bindings", None),
        )
        self.assertEqual(
            reconcile_reference_votes("function_call_conflict", None, {"release_a": 0x1000, "release_b": 0x1000}),
            ("function_call_conflict", None),
        )

    def test_node_field_relocation_checks_both_verified_getters(self) -> None:
        owner = "N7cocos2d4NodeE"
        source = {owner: SimpleNamespace(vfuncs=[0x1000])}
        target = {owner: SimpleNamespace(vfuncs=[0x2000])}
        slot = "CocosNodeSlots.GetTag"
        field = "CocosNodeOffsets.Tag"
        old_code = struct.pack("<II", 0xb9400000 | (86 << 10), 0xd65f03c0)
        new_code = struct.pack("<II", 0xb9400000 | (87 << 10), 0xd65f03c0)
        matcher = SimpleNamespace(
            source=SimpleNamespace(
                functions={0x1000: SimpleNamespace(size=8)},
                elf=SimpleNamespace(read_code_at=lambda *_args: old_code),
            ),
            target=SimpleNamespace(
                functions={0x2000: SimpleNamespace(size=8)},
                elf=SimpleNamespace(read_code_at=lambda *_args: new_code),
            ),
        )
        args = (source, target, {slot: 0}, {slot: {"value": 0}})
        self.assertEqual(recover_node_offsets(*args, {field: 344}, matcher), {field: 348})
        self.assertEqual(recover_node_offsets(*args, {field: 340}, matcher), {})
        new_code = struct.pack("<II", 0xb9400020 | (87 << 10), 0xd65f03c0)
        self.assertEqual(recover_node_offsets(*args, {field: 344}, matcher), {})

    def test_vtable_scoped_slots_and_aligned_struct_offset_recovery(self) -> None:
        # Synthetic GameScene & LogicNote vtable methods whose struct offsets shift by +8 bytes.
        # Slot 0: unique anchored method; Slot 1: 8-byte leaf getter clone (recovered via vtable window);
        # Slot 2: 24-byte method reading [x0, #0x58] -> [x0, #0x60] and child [x8, #0x1c] -> [x8, #0x20].
        ret = 0xD65F03C0
        nop = 0xD503201F
        # Anchor: distinctive 6-instruction sequence
        anch_words = (0x52801110, 0x52802221, 0x0B010000, nop, nop, ret)
        # Leaf getter: ldrb w0, [x0, #0x49a]; ret
        leaf_old = (0x39400000 | (0x49A << 10), ret)
        leaf_new = (0x39400000 | (0x4A2 << 10), ret)
        # Aligned method: mov x19, x0; ldr w9, [x19, #0x58]; ldr x8, [x19, #0x478]; ldr w10, [x8, #0x40]; ret
        def make_aligned(id_off: int, gm_off: int, gm_field: int) -> tuple[int, ...]:
            return (
                0xAA0003F3,  # mov x19, x0
                0xB9400269 | ((id_off // 4) << 10),  # ldr w9, [x19, #id_off]
                0xF9400268 | ((gm_off // 8) << 10),  # ldr x8, [x19, #gm_off]
                0xB940010A | ((gm_field // 4) << 10),  # ldr w10, [x8, #gm_field]
                nop,
                ret,
            )

        def make_idx(base: int, leaf: tuple[int, ...], aligned: tuple[int, ...]) -> SimpleNamespace:
            bodies = {
                base + 0x00: anch_words,
                base + 0x40: leaf,
                base + 0x80: aligned,
            }
            code_map = {addr: struct.pack(f"<{len(ws)}I", *ws) for addr, ws in bodies.items()}
            functions = {}
            by_digest = defaultdict(list)
            by_layout = defaultdict(list)
            for addr, raw in code_map.items():
                fc = _fingerprint(raw, addr)
                functions[addr] = fc
                by_digest[fc.digest].append(addr)
                if len(raw) >= 16:
                    by_layout[layout_invariant_digest(raw, addr)].append(addr)
            return SimpleNamespace(
                functions=functions,
                by_digest=by_digest,
                by_layout_digest=by_layout,
                export_names={},
                plt={},
                got={},
                rtti_refs={},
                slots={base + 0x00: {("GameScene", 0)}},
                containing=lambda a: a if a in functions else None,
                string_at=lambda _: None,
                elf=SimpleNamespace(read_code_at=lambda addr, sz: code_map[addr][:sz]),
            )

        old_idx = make_idx(0x1000, leaf_old, make_aligned(0x58, 0x478, 0x40))
        new_idx = make_idx(0x2000, leaf_new, make_aligned(0x60, 0x480, 0x44))
        reloc = FunctionRelocator(old_idx, new_idx)

        old_vt = {"GameScene": SimpleNamespace(vfunc_count=3, vfuncs=[0x1000, 0x1040, 0x1080])}
        new_vt = {"GameScene": SimpleNamespace(vfunc_count=3, vfuncs=[0x2000, 0x2040, 0x2080])}
        slots = {
            "GameplaySeams.GameSceneExpectedSlots": 3,
            "GameplaySeams.GameSceneInitSlot": 0,
            "GameplaySeams.GameSceneIsFinishedSlot": 1,
            "GameplaySeams.GameSceneUpdateSlot": 2,
        }
        rec_slots = recover_primary_slots(old_vt, new_vt, slots, reloc)
        self.assertEqual(rec_slots["GameplaySeams.GameSceneIsFinishedSlot"]["value"], 1)
        self.assertEqual(rec_slots["GameplaySeams.GameSceneUpdateSlot"]["value"], 2)

        base_profile = {
            "struct_offsets": {
                "GameplaySeams.GameSceneIsFinishedOffset": 0x49A,
                "GameplaySeams.GameSceneGameModelOffset": 0x478,
                "GameplaySeams.GameLogicChartOffset": 0x40,
            }
        }
        rec_offs, ev_map = recover_aligned_struct_offsets(old_vt, new_vt, base_profile, {}, reloc)
        self.assertEqual(rec_offs["GameplaySeams.GameSceneIsFinishedOffset"], 0x4A2)
        self.assertEqual(rec_offs["GameplaySeams.GameSceneGameModelOffset"], 0x480)
        # 1-hop child pointer edge GameScene -> GameModel recovers GameModel field offset too!
        self.assertEqual(rec_offs["GameplaySeams.GameLogicChartOffset"], 0x44)
        self.assertEqual(ev_map["GameplaySeams.GameLogicChartOffset"]["evidence"], "aligned_instruction_consensus")

        # Conflict test: if two aligned methods disagree on 0x478 -> {0x480, 0x488}, reject cleanly (0 false positives)
        conflict_old = make_idx(0x1000, leaf_old, make_aligned(0x58, 0x478, 0x40))
        conflict_new = make_idx(0x2000, leaf_new, make_aligned(0x60, 0x488, 0x44))
        # Put both old/new variants in two slots of GameScene
        conflict_old.functions[0x10C0] = _fingerprint(struct.pack("<6I", *make_aligned(0x58, 0x478, 0x40)), 0x10C0)
        conflict_new.functions[0x20C0] = _fingerprint(struct.pack("<6I", *make_aligned(0x60, 0x480, 0x44)), 0x20C0)
        old_code_ext = dict({0x1000: old_idx.elf.read_code_at(0x1000, 24), 0x1040: old_idx.elf.read_code_at(0x1040, 8), 0x1080: old_idx.elf.read_code_at(0x1080, 24), 0x10C0: struct.pack("<6I", *make_aligned(0x58, 0x478, 0x40))})
        new_code_ext = dict({0x2000: new_idx.elf.read_code_at(0x2000, 24), 0x2040: new_idx.elf.read_code_at(0x2040, 8), 0x2080: struct.pack("<6I", *make_aligned(0x60, 0x488, 0x44)), 0x20C0: struct.pack("<6I", *make_aligned(0x60, 0x480, 0x44))})
        conflict_old.elf = SimpleNamespace(read_code_at=lambda a, s: old_code_ext[a][:s])
        conflict_new.elf = SimpleNamespace(read_code_at=lambda a, s: new_code_ext[a][:s])
        conflict_old.containing = lambda a: a if a in conflict_old.functions else None
        conflict_new.containing = lambda a: a if a in conflict_new.functions else None
        # Anchor both slots 2 and 3 uniquely via distinct anchors so both participate
        old_vt_c = {"GameScene": SimpleNamespace(vfunc_count=4, vfuncs=[0x1000, 0x1040, 0x1080, 0x10C0])}
        new_vt_c = {"GameScene": SimpleNamespace(vfunc_count=4, vfuncs=[0x2000, 0x2040, 0x2080, 0x20C0])}
        sym_res = {
            "GameScene::s2": {"status": "relocated", "old_rva": "0x1080", "new_rva": "0x2080"},
            "GameScene::s3": {"status": "relocated", "old_rva": "0x10c0", "new_rva": "0x20c0"},
        }
        rec_conflict, _ = recover_aligned_struct_offsets(
            old_vt_c, new_vt_c, base_profile, sym_res, FunctionRelocator(conflict_old, conflict_new)
        )
        self.assertNotIn("GameplaySeams.GameSceneGameModelOffset", rec_conflict)

    def test_static_audit_five_invariant_domains_and_fast_slot_guard(self) -> None:
        # 1. Exactly 5 invariant domains registered in audit_sdk_static.py
        self.assertEqual(
            list(audit_sdk_static.INVARIANT_DOMAINS.keys()),
            ["abi", "layering", "version", "sandbox", "artifacts"],
        )
        top_audits = [
            name for name in dir(audit_sdk_static)
            if name.startswith("audit_") and callable(getattr(audit_sdk_static, name))
        ]
        self.assertEqual(len(top_audits), 5, f"Expected exactly 5 domain audit functions, got {top_audits}")
        self._assert_tool_ok("tools/audit_sdk_static.py", "--list-domains")

        # 2. TypedEventBus::kFastSlotCapacity guard accepts 64 and rejects 65 events
        cap = sdk_runtime_codegen.read_fast_slot_capacity(REPO_ROOT)
        self.assertEqual(cap, 64)
        ok_mod = [{
            "domain": "synthetic",
            "events": [
                {"id": f"ev_{i}", "frequency": "lifecycle", "thread": "any", "cpp_type": f"Ev{i}"}
                for i in range(cap)
            ],
        }]
        _, _, _, ok_errs = sdk_runtime_codegen.collect_and_validate_events(ok_mod, fast_slot_capacity=cap)
        self.assertEqual(ok_errs, [])

        bad_mod = [{
            "domain": "synthetic",
            "events": [
                {"id": f"ev_{i}", "frequency": "lifecycle", "thread": "any", "cpp_type": f"Ev{i}"}
                for i in range(cap + 1)
            ],
        }]
        _, _, _, bad_errs = sdk_runtime_codegen.collect_and_validate_events(bad_mod, fast_slot_capacity=cap)
        self.assertTrue(any("kFastSlotCapacity" in e for e in bad_errs), f"Expected capacity error, got {bad_errs}")

    def test_retired_abi_comment_and_doc_link_hygiene_gates(self) -> None:
        # 1. Clean repo passes both gates
        self.assertEqual(audit_sdk_static.find_retired_abi_comment_hits(REPO_ROOT), [])
        self.assertEqual(audit_sdk_static.find_broken_doc_links(REPO_ROOT), [])

        # 2. Negative tests on synthetic temp tree
        with tempfile.TemporaryDirectory() as td:
            tmp = pathlib.Path(td)
            (tmp / "core").mkdir(parents=True)
            (tmp / "extensions" / "demo").mkdir(parents=True)
            (tmp / "core" / "good.hpp").write_text(
                "// ArkReplayAPI v1.0 over ArkHostAPI v2.0 (C-ABI v2.0)\n"
                'const char* s = "C-ABI v1.1 in string literal is ignored";\n',
                encoding="utf-8",
            )
            (tmp / "extensions" / "demo" / "bad.cpp").write_text(
                "/* Consumes `ArkHostAPI` v1.1 thunks */\nvoid f() {}\n",
                encoding="utf-8",
            )
            hits = audit_sdk_static.find_retired_abi_comment_hits(tmp)
            self.assertEqual(hits, ["extensions/demo/bad.cpp:1"])

            (tmp / "docs").mkdir(parents=True)
            (tmp / "docs" / "real.md").write_text("# Real\n", encoding="utf-8")
            (tmp / "README.md").write_text(
                "[ok](docs/real.md#sec) [ext](https://example.com) [broken](docs/missing.md)\n",
                encoding="utf-8",
            )
            broken = audit_sdk_static.find_broken_doc_links(tmp, docs=("README.md",))
            self.assertEqual(broken, ["README.md -> docs/missing.md"])


if __name__ == "__main__":
    unittest.main()
