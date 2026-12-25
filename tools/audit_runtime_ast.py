#!/usr/bin/env python3
"""Check compiled C++ runtime & ABI contracts with the Clang AST."""

from __future__ import annotations

import argparse
import ctypes
import json
import pathlib
import re
import shlex
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
HOST_SOURCE = ROOT / "runtime/host/runtime_host.cpp"
CABI_BRIDGE_SOURCE = ROOT / "runtime/c_abi_bridge/c_abi_bridge_module.cpp"
LOADER_SOURCE = ROOT / "core/loader/src/loader.cpp"

MODULE_OPERATIONS = frozenset({
    "manifest", "id", "depends_on", "required_services", "required_in_safe_mode", "boot_phase",
    "bind_dependencies", "bind_late_services", "bind_host_services", "on_init", "install_hooks", "on_runtime_ready", "on_gl_ready",
    "register_lua", "shutdown", "provided_capabilities", "capability_diagnostics",
})
CONTEXT_FORBIDDEN_FIELDS = frozenset({"loader", "registry"})
DOMAIN_MEMBERS = frozenset({
    "charts_materialized", "charts_materialized_", "gameplay_preview_baseline", "bind_audio_libraries",
    "bind_platform_bridge", "purge_vfs_cache", "is_active_game_scene", "on_game_scene_exit",
    "last_launched_song", "vfs_ok", "touch_ok", "director_tick_ok", "launch_ok",
    "telemetry_ok", "fmod_ok", "song_select_ok", "story_ok", "note_vt_ok", "iso_sigs_ok",
    "iso_inline_ok", "settings_inline_ok", "scene_hooks_count", "anomaly_hooks_count",
})
DOMAIN_TYPES = frozenset({
    "FmodAudioService", "PlatformBridgeService", "NoteJudgedEvent", "LiveGameplayState",
    "GameplayTelemetry", "PlayResultInfo", "RuntimeChartEvent", "RuntimeGameExitEvent",
    "ArkTrackTouchPhase", "SpecialSceneAction", "FrameStatePusher", "NoteJudgedPusher",
    "SpecialSceneActionPusher",
})
CABI_BRIDGE_FORBIDDEN_TYPES = frozenset({
    "GameplayContext", "GameplayTelemetry", "CocosBridge", "FmodAudioService",
    "SongSelectService", "CatalogService", "ModStorageService", "SettingsRegistry",
    "OnlineSyncIsolator", "VfsHookService", "RegistryService", "NotePipelineService",
})
HOST_OWNED_TYPES = frozenset({
    "ark::core::ArkLoader", "ark::core::LoaderCoreFacets", "ark::runtime::CrashGuard",
    "ark::runtime::MainThreadDispatcher", "ark::runtime::CapabilitySnapshot",
})
OWNING_POINTER = re.compile(r"^std::(?:__\w+::)?(?:unique_ptr|shared_ptr)<([^,>]+)")
MUTABLE_CONTAINER_REF = re.compile(
    r"^(?!const\b)std::(?:__\w+::)?(?:unordered_map|map|unordered_set|set|vector|deque|list)<.+>\s*&\s*\("
)
FROZEN_ARK_HOST_API_FIELDS = 20  # api_version + struct_size + 18 frozen v2.0 bootstrap methods (ADR-005)


def split_command(command: str) -> list[str]:
    if sys.platform != "win32":
        return shlex.split(command)

    # Compilation databases with the "command" form follow the platform quoting rules.
    split = ctypes.windll.shell32.CommandLineToArgvW
    split.argtypes = [ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_int)]
    split.restype = ctypes.POINTER(ctypes.c_wchar_p)
    free = ctypes.windll.kernel32.LocalFree
    free.argtypes = [ctypes.c_void_p]
    free.restype = ctypes.c_void_p
    count = ctypes.c_int()
    argv = split(command, ctypes.byref(count))
    if not argv:
        raise OSError("CommandLineToArgvW could not parse the compilation command")
    try:
        return [argv[index] for index in range(count.value)]
    finally:
        free(argv)


def syntax_command(entry: dict) -> tuple[pathlib.Path, list[str]]:
    working_dir = pathlib.Path(entry["directory"])
    arguments = entry.get("arguments") or split_command(entry["command"])
    compiler = pathlib.Path(arguments[0])
    if "clang" not in compiler.name.lower():
        raise ValueError(f"{compiler.name} cannot produce the Clang AST")
    filtered = [arguments[0]]
    remaining = iter(arguments[1:])
    for arg in remaining:
        if arg in ("-o", "-MF", "-MT", "-MQ"):
            next(remaining)
        elif arg not in ("-c", "-MMD", "-MD", "-MP"):
            filtered.append(arg)
    return working_dir, filtered


def compile_command_for(database: pathlib.Path, source_path: pathlib.Path) -> tuple[pathlib.Path, list[str]]:
    commands = json.loads(database.read_text(encoding="utf-8"))
    target = source_path.resolve()
    for entry in commands:
        if (pathlib.Path(entry["directory"]) / entry["file"]).resolve() == target:
            return syntax_command(entry)
    raise ValueError(f"{database} has no compile command for {source_path.relative_to(ROOT)}")


def host_compile_command(database: pathlib.Path) -> tuple[pathlib.Path, list[str]]:
    return compile_command_for(database, HOST_SOURCE)


def records_from_ast(data: str) -> list[dict]:
    records = []
    decoder = json.JSONDecoder()
    cursor = 0
    # With a name filter Clang emits successive JSON objects, including forward declarations.
    while cursor < len(data):
        record, end = decoder.raw_decode(data, cursor)
        records.append(record)
        cursor = end
        while cursor < len(data) and data[cursor].isspace():
            cursor += 1
    return records


def read_declarations(command: list[str], cwd: pathlib.Path, filter_name: str) -> list[dict]:
    process = subprocess.run(
        [*command, "-fsyntax-only", "-Xclang", "-ast-dump=json", "-Xclang", "-ast-dump-filter",
         "-Xclang", filter_name],
        cwd=cwd, capture_output=True, text=True, encoding="utf-8", errors="replace", check=False,
    )
    if process.returncode:
        raise ValueError(process.stderr.strip() or f"Clang could not inspect {filter_name}")
    return records_from_ast(process.stdout.lstrip())


def read_record(command: list[str], cwd: pathlib.Path, name: str, namespace: str = "ark::runtime") -> dict:
    filter_name = f"{namespace}::{name}" if namespace else name
    for record in read_declarations(command, cwd, filter_name):
        if (
            record.get("name") == name
            and record.get("kind") in ("CXXRecordDecl", "RecordDecl")
            and record.get("completeDefinition")
        ):
            return record
    raise ValueError(f"Clang AST has no definition for {filter_name}")


def type_of(node: dict) -> str:
    info = node.get("type", {})
    return info.get("desugaredQualType", info.get("qualType", ""))


def descendants(node: dict):
    if not isinstance(node, dict) or not node.get("kind"):
        return
    yield node
    for child in node.get("inner", []):
        yield from descendants(child)


STL_DSO_TYPE = re.compile(
    r"\bstd::(?:__\w+::)?(?:basic_string|basic_string_view|vector|deque|list|map|multimap|"
    r"set|multiset|unordered_\w+|array|span|forward_list)\s*<"
)


def check_extension_expressions(record: dict) -> set[str]:
    errors = set()
    for node in descendants(record):
        kind = node["kind"]
        if kind in ("FunctionDecl", "CXXMethodDecl"):
            fname = node.get("name", "")
            storage = node.get("storageClass", "")
            is_c_abi = (
                fname.startswith(("ark_mod_", "capi_", "detour_", "hook_"))
                or any(a.get("kind") == "VisibilityAttr" for a in node.get("inner", []))
                or storage == "extern"
            )
            if is_c_abi:
                ftype = type_of(node)
                if STL_DSO_TYPE.search(ftype):
                    errors.add(f"cross-DSO C-ABI/detour function '{fname}' uses STL container/string in signature")
        if kind in ("CallExpr", "CXXMemberCallExpr"):
            callee, *args = node.get("inner", [{}])
            if any(
                ref.get("name") == "find_module_symbol"
                or ref.get("referencedDecl", {}).get("name") == "find_module_symbol"
                for ref in descendants(callee)
            ) and any(
                arg.get("kind") == "StringLiteral" and arg.get("value", "").startswith('"_Z')
                for expr in args for arg in descendants(expr)
            ):
                errors.add("C++ symbol passed to find_module_symbol")
            # Detect raw game function pointer calls crossing DSO boundary with std::string/std::vector args
            callee_type = type_of(callee)
            if "(" in callee_type and "(*)" in callee_type and STL_DSO_TYPE.search(callee_type):
                errors.add("function pointer invocation crosses DSO boundary with STL container/string")
        if kind == "CXXReinterpretCastExpr" and STL_DSO_TYPE.search(type_of(node)):
            if any(
                sub.get("kind") == "ArraySubscriptExpr"
                or (sub.get("kind") == "BinaryOperator" and sub.get("opcode") in ("+", "-"))
                for child in node.get("inner", []) for sub in descendants(child)
                if any(re.search(r"\b(?:void|char|unsigned char)\s*\*", type_of(operand))
                       for operand in descendants(sub))
            ):
                errors.add("pointer offset reinterpreted as a standard-library object")
    return errors


def has_json_scanner(record: dict) -> bool:
    """Detect character-by-character scanners in JSON-named declarations."""
    members = list(descendants(record))
    uses_loop = any(node["kind"] in ("ForStmt", "WhileStmt", "DoStmt") for node in members)
    punctuation = {node.get("value") for node in members if node["kind"] == "CharacterLiteral"}
    return uses_loop and len(punctuation & {ord(c) for c in '{}[]:,"\\'}) >= 3


def audit_source_boundaries(database: pathlib.Path) -> list[str]:
    errors: set[str] = set()
    extensions: set[str] = set()
    inspected: set[pathlib.Path] = set()
    for entry in json.loads(database.read_text(encoding="utf-8")):
        source = (pathlib.Path(entry["directory"]) / entry["file"]).resolve()
        if not source.is_relative_to(ROOT) or source.suffix not in (".cc", ".cpp", ".mm"):
            continue
        path = source.relative_to(ROOT)
        if path.parts[0] not in {"core", "runtime", "extensions"} or source in inspected:
            continue
        inspected.add(source)
        content = source.read_text(encoding="utf-8")
        filters = set(re.findall(r"\b\w*(?:[Jj]son|JSON)\w*\b", content))
        # Names narrow the AST dump. The rejection rules inspect AST expressions and types.
        filters = {name for name in filters if re.search(r"parse|scan|lex", name, re.I)}
        extension = path.parts[0] == "extensions"
        if extension:
            extensions.add(path.parts[1])
            filters.add(f"ark_{path.parts[1]}_ext")
            filters.add("ark_mod_")
        if not filters:
            continue
        cwd, command = syntax_command(entry)
        for name in sorted(filters):
            for record in read_declarations(command, cwd, name):
                if extension:
                    errors.update(f"{path}: {error}" for error in check_extension_expressions(record))
                loc = record.get("loc", {}).get("file")
                if loc and pathlib.Path(loc).resolve() == source and has_json_scanner(record):
                    if re.search(r"json.*(parse|scan|lex)|(parse|scan|lex).*json", record.get("name", ""), re.I):
                        errors.add(f"{path}: independent JSON scanner in {record['name']}")
    required = {p.parent.name for p in (ROOT / "extensions").glob("*/mod.json")}
    if missing := required - extensions:
        errors.add(f"Compilation database does not cover extensions: {', '.join(sorted(missing))}")
    if not {"core", "runtime"}.issubset({p.relative_to(ROOT).parts[0] for p in inspected}):
        errors.add("Compilation database must cover core and runtime translation units")
    return sorted(errors)


def check_contract(record: dict) -> list[str]:
    name = record.get("name", "")
    members = [
        node for node in record.get("inner", [])
        if isinstance(node, dict) and node.get("kind") and not node.get("isImplicit")
    ]
    errors: list[str] = []

    if name == "LuaScriptHost":
        for node in members:
            kind = node.get("kind")
            if kind == "FriendDecl":
                errors.append("LuaScriptHost must expose binding services through its public interface (0 friends)")
            elif kind == "CXXMethodDecl":
                mname = node.get("name", "")
                mtype = type_of(node)
                if MUTABLE_CONTAINER_REF.match(mtype):
                    errors.append(
                        f"LuaScriptHost::{mname} exposes raw mutable container reference ({mtype})"
                    )
                type_tokens = set(re.findall(r"\b\w+\b", mtype))
                domain_types = type_tokens & DOMAIN_TYPES
                if domain_types:
                    errors.append(
                        f"LuaScriptHost::{mname} introduces domain types {sorted(domain_types)}"
                    )
            elif kind == "FieldDecl":
                fname = node.get("name", "")
                type_tokens = set(re.findall(r"\b\w+\b", type_of(node)))
                domain_types = type_tokens & DOMAIN_TYPES
                if domain_types:
                    errors.append(
                        f"LuaScriptHost::{fname} stores domain types {sorted(domain_types)}"
                    )
        return errors

    if name == "IRuntimeModule":
        methods = [node for node in members if node.get("kind") == "CXXMethodDecl"]
        actual = {node["name"] for node in methods if node.get("virtual") and node.get("name")}
        unexpected = {node["name"] for node in methods if node.get("name")} - MODULE_OPERATIONS
        missing = MODULE_OPERATIONS - actual
        for method in methods:
            if method.get("name") in {"bind_late_services", "bind_host_services"}:
                signature = type_of(method).replace("ark::runtime::", "")
                if not re.fullmatch(r"void \(const ServiceLocator &\)", signature):
                    errors.append(f"{name}::{method['name']} must only borrow a const ServiceLocator")
        if unexpected or missing:
            errors.append(f"{name} lifecycle surface differs: unexpected {sorted(unexpected)}, missing {sorted(missing)}")
    for node in members:
        kind = node.get("kind")
        member = node.get("name")
        if kind not in ("FieldDecl", "CXXMethodDecl"):
            continue
        member_type = type_of(node)
        type_tokens = set(re.findall(r"\b\w+\b", member_type))
        domain_types = type_tokens & DOMAIN_TYPES
        if member in DOMAIN_MEMBERS or domain_types:
            errors.append(f"{name}::{member} introduces domain state or types {sorted(domain_types)}")
        if name == "RuntimeContext" and kind == "FieldDecl" and member in CONTEXT_FORBIDDEN_FIELDS:
            errors.append(f"RuntimeContext::{member} regressed god-context pointer (use typed Deps / IModulePublisher)")
        if name == "RuntimeHost" and kind == "FieldDecl":
            if owned := OWNING_POINTER.match(member_type):
                if owned[1].strip() not in HOST_OWNED_TYPES:
                    errors.append(f"RuntimeHost::{member} owns {owned[1].strip()} outside a runtime module")
    return errors


def check_pure_port_interface(record: dict) -> list[str]:
    """Verify narrow port interfaces stay pure (0 data fields, 0 domain types)."""
    name = record.get("name", "")
    errors: list[str] = []
    for node in record.get("inner", []):
        if not isinstance(node, dict) or node.get("isImplicit"):
            continue
        kind = node.get("kind")
        if kind == "FieldDecl":
            errors.append(f"Pure port interface {name} must not declare data field '{node.get('name', '')}'")
        elif kind == "CXXMethodDecl":
            type_tokens = set(re.findall(r"\b\w+\b", type_of(node)))
            domain_types = type_tokens & DOMAIN_TYPES
            if domain_types:
                errors.append(f"Pure port interface {name}::{node.get('name', '')} leaks {sorted(domain_types)}")
    return errors


def check_ark_host_api_freeze(record: dict) -> list[str]:
    """Enforce ADR-005 hard freeze on ArkHostAPI v2.0 (exact 20 fields = header + 18 bootstrap methods)."""
    fields = [
        node for node in record.get("inner", [])
        if isinstance(node, dict) and node.get("kind") == "FieldDecl"
    ]
    errors: list[str] = []
    if len(fields) != FROZEN_ARK_HOST_API_FIELDS:
        errors.append(
            f"ArkHostAPI hard-freeze violated (ADR-005): expected {FROZEN_ARK_HOST_API_FIELDS} fields, "
            f"found {len(fields)}"
        )
    if len(fields) >= 2 and (fields[0].get("name") != "api_version" or fields[1].get("name") != "struct_size"):
        errors.append("ArkHostAPI header prefix must begin with api_version and struct_size")
    return errors


def check_c_abi_bridge_contract(record: dict) -> list[str]:
    """Verify dismantled c_abi_bridge module owns zero domain services."""
    name = record.get("name", "CAbiBridgeModule")
    errors: list[str] = []
    for node in record.get("inner", []):
        if not isinstance(node, dict) or node.get("isImplicit") or node.get("kind") not in ("FieldDecl", "CXXMethodDecl"):
            continue
        type_tokens = set(re.findall(r"\b\w+\b", type_of(node)))
        forbidden = type_tokens & CABI_BRIDGE_FORBIDDEN_TYPES
        if forbidden:
            errors.append(
                f"{name}::{node.get('name', '')} regressed to domain type(s) {sorted(forbidden)}"
            )
    return errors


LOADER_REQUIRED_COMPONENTS = frozenset({
    "NativeModContextRegistry",
    "CodePatchService",
    "SceneHandleTable",
    "HostApiExporter",
})
LOADER_FORBIDDEN_TYPES = frozenset({
    "ArkHostAPI",
    "ArkHostVfsAPI",
    "ArkHostLifecycleAPI",
    "ArkHostHookAPI",
    "ArkHostBindingAPI",
    "ArkHostLuaBridgeAPI",
    "ArkCapabilitiesAPI",
    "PlatformBindings",
    "ResolvedBindings",
})
LOADER_FORBIDDEN_FIELDS = frozenset({
    "active_contexts_",
    "scene_slots_",
    "scene_enter_subs_",
    "scene_exit_subs_",
    "frame_subs_",
    "active_code_patches_",
})
LOADER_FORBIDDEN_METHODS = frozenset({
    "dispatch_scene_enter",
    "dispatch_scene_exit",
    "dispatch_frame_tick",
})
SCENE_TABLE_FORBIDDEN_MEMBERS = frozenset({
    "scene_enter_subs_",
    "scene_exit_subs_",
    "frame_subs_",
    "frame_subs_snapshot_",
    "subscribe_scene_enter",
    "subscribe_scene_exit",
    "subscribe_frame_tick",
    "dispatch_scene_enter",
    "dispatch_scene_exit",
    "dispatch_frame_tick",
})


def check_ark_loader_contract(record: dict) -> list[str]:
    """Verify decomposed ArkLoader composes its 4 core components with 0 friends, 0 raw tables, and 0 event dispatch."""
    name = record.get("name", "ArkLoader")
    errors: list[str] = []
    found_components: set[str] = set()
    for node in record.get("inner", []):
        if not isinstance(node, dict) or node.get("isImplicit"):
            continue
        kind = node.get("kind")
        if kind == "FriendDecl":
            errors.append(f"{name} must not declare friend classes (0 friends)")
        elif kind == "FieldDecl":
            fname = node.get("name", "")
            ftype = type_of(node)
            type_tokens = set(re.findall(r"\b\w+\b", ftype))
            found_components |= (type_tokens & LOADER_REQUIRED_COMPONENTS)
            if fname in LOADER_FORBIDDEN_FIELDS:
                errors.append(f"{name}::{fname} regressed monolithic state back into ArkLoader")
            forbidden = type_tokens & LOADER_FORBIDDEN_TYPES
            if forbidden:
                errors.append(f"{name}::{fname} stores forbidden direct type(s) {sorted(forbidden)}")
        elif kind == "CXXMethodDecl":
            mname = node.get("name", "")
            if mname in LOADER_FORBIDDEN_METHODS:
                errors.append(f"{name}::{mname} regressed event dispatch back into core/")
    missing = sorted(LOADER_REQUIRED_COMPONENTS - found_components)
    if missing:
        errors.append(f"{name} missing required composed component(s): {missing}")
    return errors


def check_scene_handle_table_contract(record: dict) -> list[str]:
    """Verify SceneHandleTable owns strictly handle lifecycle with 0 C-ABI event subscription/dispatch members."""
    name = record.get("name", "SceneHandleTable")
    errors: list[str] = []
    for node in record.get("inner", []):
        if not isinstance(node, dict) or node.get("isImplicit") or node.get("kind") not in ("FieldDecl", "CXXMethodDecl"):
            continue
        mname = node.get("name", "")
        if mname in SCENE_TABLE_FORBIDDEN_MEMBERS:
            errors.append(f"{name}::{mname} regressed C-ABI event subscription/dispatch back into core/")
    return errors


WIRING_ENTRY = "wire_script_and_hot_reload"


def check_reload_wiring(config: dict, definitions: list[dict]) -> list[str]:
    fields = {
        node["name"] for node in config.get("inner", [])
        if isinstance(node, dict) and node.get("kind") == "FieldDecl" and node.get("name") and type_of(node).endswith("*")
    }
    bodies = {
        method["name"]: child
        for method in definitions if method.get("kind") == "CXXMethodDecl"
        for child in method.get("inner", []) if child.get("kind") == "CompoundStmt"
    }
    entry = bodies.get(WIRING_ENTRY)
    if entry is None:
        return [f"RuntimeHost has no definition for {WIRING_ENTRY}"]

    # Assembly is now one function. A stale helper, a second local config or
    # a duplicate registration cannot satisfy the wiring contract.
    configs = [
        node["id"] for node in descendants(entry)
        if node.get("kind") == "VarDecl" and node.get("id")
        and type_of(node) in ("HotReloadConfig", "ark::runtime::HotReloadConfig")
    ]
    if len(configs) != 1:
        return ["RuntimeHost wiring must contain exactly one HotReloadConfig"]
    assigned: set[str] = set()
    registrations = 0
    for node in descendants(entry):
        kind = node.get("kind")
        inner = node.get("inner") or []
        if kind == "BinaryOperator" and node.get("opcode") == "=" and inner:
            lhs = inner[0]
            if isinstance(lhs, dict) and lhs.get("kind") == "MemberExpr" and any(
                isinstance(base, dict) and base.get("referencedDecl", {}).get("id") == configs[0]
                for base in lhs.get("inner", [])
            ):
                if lhs_name := lhs.get("name"):
                    assigned.add(lhs_name)
        if kind == "CXXMemberCallExpr" and inner:
            target = inner[0]
            if isinstance(target, dict) and target.get("name") == "register_lua_bindings":
                registrations += any(
                    isinstance(base, dict) and type_of(base) in ("ModuleRegistry", "ark::runtime::ModuleRegistry")
                    for base in target.get("inner", [])
                )

    errors = [f"RuntimeHost does not assign HotReloadConfig::{name}" for name in sorted(fields - assigned)]
    if registrations != 1:
        errors.append("RuntimeHost must register runtime module Lua bindings exactly once")
    for callback in (node for node in descendants(entry) if node.get("kind") == "LambdaExpr"):
        if any(node.get("kind") == "MemberExpr" and node.get("name") in {"service", "require_service", "services"}
               for node in descendants(callback)):
            errors.append("RuntimeHost callback must capture its port at assembly")
            break
    return errors


def run_self_test() -> int:
    """Validate AST contract checkers against positive and negative synthetic Clang AST fixtures."""
    module = {"name": "IRuntimeModule", "kind": "CXXRecordDecl", "inner": [
        {"kind": "CXXMethodDecl", "name": op, "virtual": True,
         "type": {"qualType": "void (const ServiceLocator &)"}} for op in sorted(MODULE_OPERATIONS)
    ]}
    assert not check_contract(module)
    for node in module["inner"]:
        if node["name"] == "bind_host_services":
            node["type"]["qualType"] = "void (ServiceLocator &)"
    assert any("const ServiceLocator" in e for e in check_contract(module))
    module["inner"].append({"kind": "CXXMethodDecl", "name": "resolve_at_frame", "virtual": True})
    assert any("resolve_at_frame" in e for e in check_contract(module))
    # 1. LuaScriptHost: clean vs mutable container getter vs friend vs domain pusher
    clean_lua = {
        "name": "LuaScriptHost",
        "kind": "CXXRecordDecl",
        "inner": [
            {"kind": "CXXMethodDecl", "name": "list_bindings", "type": {"qualType": "std::vector<std::string> () const"}},
            {"kind": "CXXMethodDecl", "name": "readonly_map", "type": {"qualType": "const std::unordered_map<std::string, int> &() const"}},
        ],
    }
    assert check_contract(clean_lua) == [], f"clean LuaScriptHost failed: {check_contract(clean_lua)}"

    bad_lua = {
        "name": "LuaScriptHost",
        "kind": "CXXRecordDecl",
        "inner": [
            {"kind": "FriendDecl"},
            {"kind": "CXXMethodDecl", "name": "primary_scenes", "type": {"qualType": "std::unordered_map<std::string, void *> &()"}},
            {"kind": "CXXMethodDecl", "name": "set_pusher", "type": {"qualType": "void (FrameStatePusher)"}},
        ],
    }
    bad_lua_errs = check_contract(bad_lua)
    for expected in ("0 friends", "primary_scenes", "set_pusher"):
        assert any(expected in error for error in bad_lua_errs), bad_lua_errs

    # 2. ArkHostAPI v2.0 freeze: 20 fields (header + 18 methods) passes; 21 fields fails
    valid_fields = [
        {"kind": "FieldDecl", "name": "api_version"},
        {"kind": "FieldDecl", "name": "struct_size"},
        *({"kind": "FieldDecl", "name": f"fn_{i}"} for i in range(18)),
    ]
    assert check_ark_host_api_freeze({"name": "ArkHostAPI", "inner": valid_fields}) == []
    grown = [*valid_fields, {"kind": "FieldDecl", "name": "fn_18"}]
    assert len(check_ark_host_api_freeze({"name": "ArkHostAPI", "inner": grown})) == 1

    # 3. CAbiBridgeModule contract: clean facade passes; GameplayContext field fails
    clean_bridge = {
        "name": "CAbiBridgeModule",
        "inner": [{"kind": "FieldDecl", "name": "facade_", "type": {"qualType": "std::unique_ptr<RuntimeServicesFacade>"}}],
    }
    assert check_c_abi_bridge_contract(clean_bridge) == []
    bad_bridge = {
        "name": "CAbiBridgeModule",
        "inner": [{"kind": "FieldDecl", "name": "gp_", "type": {"qualType": "ark::runtime::GameplayContext *"}}],
    }
    assert len(check_c_abi_bridge_contract(bad_bridge)) == 1

    # 4. Pure port interface contract
    clean_port = {
        "name": "IScriptEngine",
        "inner": [{"kind": "CXXMethodDecl", "name": "has_capability_id", "type": {"qualType": "bool (std::string_view, std::string_view) const"}}],
    }
    assert check_pure_port_interface(clean_port) == []
    bad_port = {
        "name": "IScriptEngine",
        "inner": [{"kind": "FieldDecl", "name": "state_", "type": {"qualType": "int"}}],
    }
    assert len(check_pure_port_interface(bad_port)) == 1

    # 5. ArkLoader component decomposition contract
    clean_loader = {
        "name": "ArkLoader",
        "inner": [
            {"kind": "FieldDecl", "name": "contexts_", "type": {"qualType": "ark::core::NativeModContextRegistry"}},
            {"kind": "FieldDecl", "name": "code_patches_", "type": {"qualType": "ark::core::CodePatchService"}},
            {"kind": "FieldDecl", "name": "scene_handles_", "type": {"qualType": "ark::core::SceneHandleTable"}},
            {"kind": "FieldDecl", "name": "host_apis_", "type": {"qualType": "ark::core::HostApiExporter"}},
        ],
    }
    assert check_ark_loader_contract(clean_loader) == [], f"clean ArkLoader failed: {check_ark_loader_contract(clean_loader)}"
    bad_loader = {
        "name": "ArkLoader",
        "inner": [
            {"kind": "FriendDecl"},
            {"kind": "FieldDecl", "name": "host_api_", "type": {"qualType": "ArkHostAPI"}},
            {"kind": "FieldDecl", "name": "active_contexts_", "type": {"qualType": "std::unordered_map<int, int>"}},
            {"kind": "CXXMethodDecl", "name": "dispatch_frame_tick", "type": {"qualType": "void (float)"}},
        ],
    }
    bad_loader_errs = check_ark_loader_contract(bad_loader)
    for expected in ("0 friends", "host_api_", "active_contexts_", "dispatch_frame_tick", "missing required"):
        assert any(expected in error for error in bad_loader_errs), bad_loader_errs

    # 6. SceneHandleTable zero-event-subscription contract
    clean_table = {
        "name": "SceneHandleTable",
        "inner": [
            {"kind": "FieldDecl", "name": "scene_slots_", "type": {"qualType": "std::vector<ActiveSceneSlot>"}},
            {"kind": "CXXMethodDecl", "name": "allocate_handle", "type": {"qualType": "uint64_t ()"}},
        ],
    }
    assert check_scene_handle_table_contract(clean_table) == []
    bad_table = {
        "name": "SceneHandleTable",
        "inner": [
            {"kind": "FieldDecl", "name": "frame_subs_", "type": {"qualType": "std::vector<int>"}},
            {"kind": "CXXMethodDecl", "name": "dispatch_scene_enter", "type": {"qualType": "uint64_t ()"}},
        ],
    }
    assert len(check_scene_handle_table_contract(bad_table)) == 2

    # 7. RuntimeContext forbids god-context loader/registry pointers
    clean_ctx = {
        "name": "RuntimeContext",
        "kind": "CXXRecordDecl",
        "inner": [
            {"kind": "FieldDecl", "name": "publish", "type": {"qualType": "ark::runtime::IModulePublisher *"}},
        ],
    }
    assert check_contract(clean_ctx) == []
    bad_ctx = {
        "name": "RuntimeContext",
        "kind": "CXXRecordDecl",
        "inner": [
            {"kind": "FieldDecl", "name": "loader", "type": {"qualType": "ark::core::ArkLoader *"}},
            {"kind": "FieldDecl", "name": "registry", "type": {"qualType": "ark::runtime::ModuleRegistry *"}},
        ],
    }
    assert len(check_contract(bad_ctx)) == 2

    # 8. Clang 18/19 JSON AST emits empty `{}` placeholder dicts (no "kind") for null sub-statements
    hrc_cfg = {
        "name": "HotReloadConfig",
        "kind": "CXXRecordDecl",
        "inner": [
            {},
            {"kind": "FieldDecl", "name": "vfs", "type": {"qualType": "ark::core::VirtualFileSystem *"}},
        ],
    }
    wiring_defs = [{
        "kind": "CXXMethodDecl",
        "name": "wire_script_and_hot_reload",
        "inner": [
            {},
            {
                "kind": "CompoundStmt",
                "inner": [
                    {},
                    {"kind": "VarDecl", "id": "0xhrc", "type": {"qualType": "ark::runtime::HotReloadConfig"}},
                    {
                        "kind": "IfStmt",
                        "inner": [
                            {},
                            {
                                "kind": "BinaryOperator",
                                "opcode": "=",
                                "inner": [
                                    {
                                        "kind": "MemberExpr",
                                        "name": "vfs",
                                        "inner": [{"kind": "DeclRefExpr", "referencedDecl": {"id": "0xhrc"}}],
                                    },
                                    {},
                                ],
                            },
                        ],
                    },
                    {
                        "kind": "CXXMemberCallExpr",
                        "inner": [
                            {
                                "kind": "MemberExpr",
                                "name": "register_lua_bindings",
                                "inner": [{"kind": "MemberExpr", "type": {"qualType": "ark::runtime::ModuleRegistry"}}],
                            },
                        ],
                    },
                ],
            },
        ],
    }]
    assert check_reload_wiring(hrc_cfg, wiring_defs) == []
    entry_body = wiring_defs[0]["inner"][-1]
    registration = entry_body["inner"].pop()
    wiring_defs.append({"kind": "CXXMethodDecl", "name": "unreachable",
                        "inner": [{"kind": "CompoundStmt", "inner": [registration]}]})
    bad_registration = ["RuntimeHost must register runtime module Lua bindings exactly once"]
    assert check_reload_wiring(hrc_cfg, wiring_defs) == bad_registration
    entry_body["inner"].extend([registration, registration])
    assert check_reload_wiring(hrc_cfg, wiring_defs) == bad_registration
    entry_body["inner"].pop()
    assert check_reload_wiring(hrc_cfg, wiring_defs) == []
    callback = {"kind": "LambdaExpr", "inner": [{"kind": "MemberExpr", "name": "service"}]}
    entry_body["inner"].append(callback)
    assert check_reload_wiring(hrc_cfg, wiring_defs) == ["RuntimeHost callback must capture its port at assembly"]
    entry_body["inner"].pop()
    entry_body["inner"].append({"kind": "VarDecl", "id": "0xalt", "type": {"qualType": "HotReloadConfig"}})
    assert check_reload_wiring(hrc_cfg, wiring_defs) == ["RuntimeHost wiring must contain exactly one HotReloadConfig"]
    entry_body["inner"].pop()
    del entry_body["inner"][2]
    assert check_reload_wiring(hrc_cfg, wiring_defs) == ["RuntimeHost does not assign HotReloadConfig::vfs"]

    # 9. RuntimeHost owns only core host infrastructure, never domain services
    clean_host = {
        "name": "RuntimeHost",
        "kind": "CXXRecordDecl",
        "inner": [
            {"kind": "FieldDecl", "name": "loader_", "type": {"qualType": "std::unique_ptr<ark::core::ArkLoader>"}},
            {"kind": "FieldDecl", "name": "scripts_", "type": {"qualType": "std::optional<ark::runtime::ScriptEnvironment>"}},
            {"kind": "FieldDecl", "name": "capability_snapshot_", "type": {"qualType": "std::shared_ptr<ark::runtime::CapabilitySnapshot>"}},
        ],
    }
    assert check_contract(clean_host) == [], f"clean RuntimeHost failed: {check_contract(clean_host)}"
    bad_host = {
        "name": "RuntimeHost",
        "kind": "CXXRecordDecl",
        "inner": [
            {"kind": "FieldDecl", "name": "vfs_", "type": {"qualType": "std::unique_ptr<ark::runtime::VfsHookService>"}},
        ],
    }
    assert len(check_contract(bad_host)) == 1
    for retired in ("LuaScriptHost", "IReflectHostPort", "WasmHostService", "HotReloadManager"):
        bad_host["inner"][0]["type"]["qualType"] = f"std::unique_ptr<ark::runtime::{retired}>"
        assert len(check_contract(bad_host)) == 1

    symbol_lookup = {
        "kind": "CallExpr",
        "inner": [
            {"kind": "MemberExpr", "name": "find_module_symbol"},
            {"kind": "StringLiteral", "value": '"_ZN4Node4initEv"'},
        ],
    }
    assert check_extension_expressions(symbol_lookup) == {"C++ symbol passed to find_module_symbol"}
    symbol_lookup["inner"][1]["value"] = '"FMOD_System_Create"'
    assert check_extension_expressions(symbol_lookup) == set()
    bad_dso_detour = {
        "kind": "FunctionDecl",
        "name": "detour_ability_get_description",
        "type": {"qualType": "std::__ndk1::basic_string<char> (void *)"},
        "inner": [],
    }
    assert any("cross-DSO" in e for e in check_extension_expressions(bad_dso_detour))
    bad_dso_call = {
        "kind": "CallExpr",
        "inner": [
            {"kind": "ImplicitCastExpr", "type": {"qualType": "void (*)(void *, const std::vector<int> &)"}},
        ],
    }
    assert any("crosses DSO boundary" in e for e in check_extension_expressions(bad_dso_call))
    assert has_json_scanner({
        "kind": "FunctionDecl",
        "inner": [
            {"kind": "WhileStmt"},
            *({"kind": "CharacterLiteral", "value": ord(c)} for c in "{[:"),
        ],
    })

    print("Runtime AST auditor self-test: PASS")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("compile_db", nargs="?", type=pathlib.Path, help="Clang compile_commands.json generated by CMake")
    parser.add_argument("--self-test", action="store_true", help="Run synthetic AST contract unit tests")
    parser.add_argument("--boundaries-only", action="store_true", help="Check the AST of extension and JSON boundaries")
    args = parser.parse_args()
    if args.self_test:
        return run_self_test()
    if args.compile_db is None:
        parser.error("compile_db is required unless --self-test is passed")
    try:
        if args.boundaries_only:
            errors = audit_source_boundaries(args.compile_db)
            for error in errors:
                print(f"[FAIL] {error}", file=sys.stderr)
            if not errors:
                print("[PASS] Clang AST extension and JSON boundary checks")
            return bool(errors)
        cwd, command = host_compile_command(args.compile_db)
        errors = [
            error
            for name in ("IRuntimeModule", "RuntimeContext", "RuntimeHostSummary", "RuntimeHost", "LuaScriptHost")
            for error in check_contract(read_record(command, cwd, name))
        ]
        errors.extend(check_reload_wiring(
            read_record(command, cwd, "HotReloadConfig"),
            read_declarations(command, cwd, f"ark::runtime::RuntimeHost::{WIRING_ENTRY}"),
        ))
        errors.extend(check_ark_host_api_freeze(read_record(command, cwd, "ArkHostAPI", namespace="")))
        errors.extend(check_pure_port_interface(read_record(command, cwd, "IScriptEngine")))
        errors.extend(check_pure_port_interface(read_record(command, cwd, "IScriptDebugPort")))
        script_cwd, script_cmd = compile_command_for(args.compile_db, ROOT / "runtime/host/script_environment.cpp")
        errors.extend(check_pure_port_interface(read_record(script_cmd, script_cwd, "IReflectHostPort")))
        errors.extend(check_pure_port_interface(read_record(command, cwd, "IRegistryPort")))
        errors.extend(check_pure_port_interface(read_record(command, cwd, "IModulePublisher")))
        for facet_name in (
            "IProfileSource",
            "IHookFacet",
            "IRttiFacet",
            "IVfsFacet",
            "IModBusFacet",
            "ICodePatchFacet",
            "INetworkModeFacet",
        ):
            errors.extend(check_pure_port_interface(
                read_record(command, cwd, facet_name, namespace="ark::core")
            ))

        loader_cwd, loader_cmd = compile_command_for(args.compile_db, LOADER_SOURCE)
        errors.extend(check_ark_loader_contract(read_record(loader_cmd, loader_cwd, "ArkLoader", namespace="ark::core")))
        errors.extend(check_scene_handle_table_contract(
            read_record(loader_cmd, loader_cwd, "SceneHandleTable", namespace="ark::core")
        ))
        errors.extend(check_pure_port_interface(
            read_record(loader_cmd, loader_cwd, "INativeEventBridge", namespace="ark::core")
        ))

        bridge_cwd, bridge_cmd = compile_command_for(args.compile_db, CABI_BRIDGE_SOURCE)
        errors.extend(check_pure_port_interface(read_record(bridge_cmd, bridge_cwd, "IRuntimeServicesRegistryPort")))
        bridge_decls = read_declarations(bridge_cmd, bridge_cwd, "CAbiBridgeModule")
        bridge_rec = next(
            (r for r in bridge_decls if r.get("name") == "CAbiBridgeModule" and r.get("completeDefinition")),
            None,
        )
        if bridge_rec is None:
            errors.append("Clang AST has no definition for CAbiBridgeModule")
        else:
            errors.extend(check_c_abi_bridge_contract(bridge_rec))
    except (OSError, ValueError, KeyError, StopIteration) as exc:
        print(f"[FAIL] Runtime AST audit: {exc}", file=sys.stderr)
        return 1
    for error in errors:
        print(f"[FAIL] {error}", file=sys.stderr)
    if not errors:
        print(
            "[PASS] Runtime AST lifecycle, service ownership, reload wiring, LuaScriptHost/ArkLoader encapsulation, "
            "pure ports, c_abi_bridge isolation, and ArkHostAPI v2.0 freeze"
        )
    return bool(errors)


if __name__ == "__main__":
    raise SystemExit(main())
