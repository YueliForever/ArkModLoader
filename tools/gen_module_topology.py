#!/usr/bin/env python3
"""Single-source runtime module topology generator & validator (M9.1).

Reads every `runtime/**/module.yaml` manifest (parsed with zero-dependency
`tools/mini_yaml.py`), validates schema, paths, binding keys, kernel/extension
boundaries, and DAG acyclicity, and deterministically generates:
  1. `cmake/runtime_modules.generated.cmake`
  2. `runtime/host/base/include/host/module_manifests.generated.hpp`
  3. `runtime/host/include/host/kernel_modules.generated.inc`
  4. `runtime/extensions/include/extensions/presentation_modules.generated.inc`
  5. `runtime/extensions/include/extensions/play_modules.generated.inc`

Usage:
  python tools/gen_module_topology.py              # Regenerate all outputs
  python tools/gen_module_topology.py --check      # Verify outputs & C++ usage in sync
  python tools/gen_module_topology.py --self-test  # Run built-in validator self-tests
"""

from __future__ import annotations

import argparse
import heapq
import json
import pathlib
import re
import sys
import tempfile
from dataclasses import dataclass
from typing import Any, Dict, List, Optional, Sequence, Set, Tuple

TOOLS_DIR = pathlib.Path(__file__).resolve().parent
REPO_ROOT = TOOLS_DIR.parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import lua_projection_codegen  # noqa: E402
import mini_yaml  # noqa: E402
from gen_binding_profile import DEFAULT_FACTS_JSON, DEFAULT_PROFILE_JSON  # noqa: E402

SCHEMA_VERSION = 1

ALLOWED_FIELDS = {
    "schema_version",
    "id",
    "kind",
    "layer",
    "domain_tier",
    "group",
    "cmake_target",
    "factory",
    "required_in_safe_mode",
    "boot_phase",
    "includes",
    "private_includes",
    "private_generated_include",
    "sources",
    "generated_sources",
    "codegen_dependencies",
    "public_depends",
    "depends",
    "order_depends",
    "extra_links",
    "public_links",
    "win32_public_links",
    "compile_definitions",
    "public_compile_definitions",
    "posix_threads_public",
    "link_all_kernel_modules",
    "required_binding_keys",
    "capability_binding_keys",
    "provided_capabilities",
    "lua_registrars",
    "provides_ports",
    "requires_ports",
    "optional_ports",
    "core_facets",
    "optional_script_debug",
}

CORE_FACET_SPECS: Dict[str, Tuple[str, str, str]] = {
    "hook": ("core::IHookFacet*", "hook_facet", "hook"),
    "rtti": ("const core::IRttiFacet*", "rtti_facet", "rtti"),
    "vfs": ("core::IVfsFacet*", "vfs_facet", "vfs"),
    "mod_bus": ("core::IModBusFacet*", "mod_bus_facet", "mod_bus"),
    "code_patch": ("core::ICodePatchFacet*", "code_patch_facet", "code_patch"),
    "network_mode": ("core::INetworkModeFacet*", "network_mode_facet", "network_mode"),
}
ALLOWED_CORE_FACETS = tuple(CORE_FACET_SPECS.keys())

LAYER_RANKS: Dict[str, int] = {
    "infra": 0,
    "kernel": 1,
    "extension": 2,
    "composition": 3,
}
ALLOWED_LAYERS = set(LAYER_RANKS.keys())
ALLOWED_DOMAIN_TIERS = {"mechanism", "game_adaptation", "composition"}
ALLOWED_KINDS = {"library", "kernel", "extension"}
ALLOWED_GROUPS = {"presentation", "play"}
ALLOWED_BINDING_PREFIXES = ("symbol:", "code_patch:", "vtable_slot:", "struct_offset:", "data_rva:", "rtti:")

SNAKE_ID_RE = re.compile(r"^[a-z][a-z0-9_]*$")
FACTORY_RE = re.compile(r"^create_[a-z][a-z0-9_]*_module$")
CMAKE_TARGET_RE = re.compile(r"^[A-Za-z0-9_:+.-]+$")
LIBRARY_TARGET_RE = re.compile(r"^ark_[a-z][a-z0-9_]*$")
CMAKE_VAR_RE = re.compile(r"^[A-Z][A-Z0-9_]*$")
PORT_NAME_RE = re.compile(r"^I[A-Z][A-Za-z0-9_]*Port$")

LIBRARY_ONLY_FIELDS = {
    "cmake_target",
    "private_includes",
    "private_generated_include",
    "generated_sources",
    "codegen_dependencies",
    "compile_definitions",
    "public_compile_definitions",
    "posix_threads_public",
    "link_all_kernel_modules",
}
MODULE_ONLY_FIELDS = {
    "group",
    "factory",
    "required_in_safe_mode",
    "boot_phase",
    "order_depends",
    "required_binding_keys",
    "capability_binding_keys",
    "provided_capabilities",
    "lua_registrars",
    "provides_ports",
    "requires_ports",
    "optional_ports",
    "core_facets",
    "optional_script_debug",
}

BASE_LUA_REGISTRARS = ("root", "events", "manager", "json", "reflect", "wasm")

OUT_CMAKE = "cmake/runtime_modules.generated.cmake"
OUT_HPP = "runtime/host/base/include/host/module_manifests.generated.hpp"
OUT_KERNEL_INC = "runtime/host/include/host/kernel_modules.generated.inc"
OUT_PRES_INC = "runtime/extensions/include/extensions/presentation_modules.generated.inc"
OUT_PLAY_INC = "runtime/extensions/include/extensions/play_modules.generated.inc"
OUT_LUA_REGISTRARS_HPP = "runtime/lua_projection/generated/kernel_lua_registrars.generated.hpp"

DEFAULT_PROFILE_REL = DEFAULT_PROFILE_JSON.relative_to(REPO_ROOT)
DEFAULT_FACTS_REL = DEFAULT_FACTS_JSON.relative_to(REPO_ROOT)


@dataclass(frozen=True)
class ModuleSpec:
    manifest_path: str
    id: str
    kind: str  # "library" | "kernel" | "extension"
    layer: str  # "infra" | "kernel" | "extension" | "composition"
    domain_tier: str  # "mechanism" | "game_adaptation" | "composition"
    group: str  # "" | "presentation" | "play"
    factory: str
    required_in_safe_mode: bool
    includes: Tuple[str, ...]
    sources: Tuple[str, ...]
    private_includes: Tuple[str, ...] = ()
    cmake_target_override: str = ""
    private_generated_include: bool = False
    generated_sources: Tuple[str, ...] = ()
    codegen_dependencies: Tuple[str, ...] = ()
    public_depends: Tuple[str, ...] = ()
    depends: Tuple[str, ...] = ()
    order_depends: Tuple[str, ...] = ()
    extra_links: Tuple[str, ...] = ()
    public_links: Tuple[str, ...] = ()
    win32_public_links: Tuple[str, ...] = ()
    compile_definitions: Tuple[str, ...] = ()
    public_compile_definitions: Tuple[str, ...] = ()
    posix_threads_public: bool = False
    link_all_kernel_modules: bool = False
    required_binding_keys: Tuple[str, ...] = ()
    capability_binding_keys: Tuple[Tuple[str, Tuple[str, ...]], ...] = ()
    provided_capabilities: Tuple[str, ...] = ()
    lua_ports: Tuple[str, ...] = ()
    lua_registrars: Tuple[str, ...] = ()
    provides_ports: Tuple[str, ...] = ()
    requires_ports: Tuple[str, ...] = ()
    optional_ports: Tuple[str, ...] = ()
    core_facets: Tuple[str, ...] = ()
    optional_script_debug: bool = False
    boot_phase: int = 0

    @property
    def is_runtime_module(self) -> bool:
        return self.kind in ("kernel", "extension")

    @property
    def build_depends(self) -> Tuple[str, ...]:
        return self.public_depends + self.depends

    @property
    def all_depends(self) -> Tuple[str, ...]:
        return tuple(sorted(set(self.build_depends) | set(self.order_depends)))

    @property
    def all_binding_keys(self) -> Tuple[str, ...]:
        keys: Set[str] = set(self.required_binding_keys)
        for _cap, cap_keys in self.capability_binding_keys:
            keys.update(cap_keys)
        return tuple(sorted(keys))

    @property
    def pascal_id(self) -> str:
        return "".join(part.capitalize() for part in self.id.split("_"))

    @property
    def cpp_const_name(self) -> str:
        return f"k{self.pascal_id}"

    @property
    def cmake_target(self) -> str:
        if self.kind == "library":
            return self.cmake_target_override
        prefix = "ark_ext_" if self.kind == "extension" else "ark_mod_"
        return f"{prefix}{self.id}"


def _as_str_list(raw: Any, field_name: str, ctx: str, errors: List[str]) -> Tuple[str, ...]:
    if raw is None:
        return ()
    if not isinstance(raw, list) or not all(isinstance(x, str) and x.strip() for x in raw):
        errors.append(f"{ctx}: '{field_name}' must be a list of non-empty strings")
        return ()
    if len(set(raw)) != len(raw):
        seen: Set[str] = set()
        dups = [x for x in raw if x in seen or seen.add(x)]  # type: ignore[func-returns-value]
        errors.append(f"{ctx}: '{field_name}' contains duplicate entries: {', '.join(dups)}")
    return tuple(raw)


def load_known_binding_keys(root: pathlib.Path) -> Optional[Set[str]]:
    profile_path = root / DEFAULT_PROFILE_REL
    if not profile_path.is_file():
        return None
    prof = json.loads(profile_path.read_text(encoding="utf-8"))
    keys: Set[str] = set()
    for sym in prof.get("symbols", {}).keys():
        keys.add(f"symbol:{sym}")
    for patch in prof.get("code_patches", {}).keys():
        keys.add(f"code_patch:{patch}")
    for slot in prof.get("vtable_slots", {}).keys():
        keys.add(f"vtable_slot:{slot}")
    for off in prof.get("struct_offsets", {}).keys():
        keys.add(f"struct_offset:{off}")
    for rva in prof.get("data_rvas", {}).keys():
        keys.add(f"data_rva:{rva}")
    for rtti in prof.get("rtti_aliases", {}).keys():
        keys.add(f"rtti:{rtti}")

    facts_path = root / DEFAULT_FACTS_REL
    if facts_path.is_file():
        facts = json.loads(facts_path.read_text(encoding="utf-8"))
        for rtti in facts.get("rtti_classes", {}).keys():
            keys.add(f"rtti:{rtti}")
    return keys


def discover_and_validate_manifests(
    root: pathlib.Path = REPO_ROOT,
    *,
    check_paths: bool = True,
    known_binding_keys: Optional[Set[str]] = None,
) -> Tuple[List[ModuleSpec], List[str]]:
    """Discover all `runtime/**/module.yaml`, validate invariants, and return
    modules sorted in deterministic Kahn topological order."""
    errors: List[str] = []
    runtime_dir = root / "runtime"
    if not runtime_dir.is_dir():
        return [], [f"Missing runtime directory under {root}"]

    yaml_paths = sorted(runtime_dir.rglob("module.yaml"))
    if not yaml_paths:
        return [], [f"No module.yaml manifests found under {runtime_dir}"]

    if known_binding_keys is None and check_paths:
        known_binding_keys = load_known_binding_keys(root)

    by_id: Dict[str, ModuleSpec] = {}
    claimed_sources: Dict[str, str] = {}
    claimed_lua_registrars: Dict[str, str] = {}

    declared_cpp_lua_regs: Optional[Set[str]] = None
    if check_paths:
        lua_bind_hpp = root / "runtime/script_host/include/script_host/bindings/lua_bindings.hpp"
        if lua_bind_hpp.is_file():
            declared_cpp_lua_regs = set(
                re.findall(
                    r"\bvoid\s+register_(\w+)\s*\(\s*ILuaBindingRegistrar&",
                    lua_bind_hpp.read_text(encoding="utf-8"),
                )
            )

    targets = []
    for yp in yaml_paths:
        rel_manifest = yp.relative_to(root).as_posix()
        try:
            data = mini_yaml.load_yaml(yp.read_text(encoding="utf-8"))
        except Exception as exc:
            errors.append(f"{rel_manifest}: YAML parse failure: {exc}")
            continue

        if not isinstance(data, dict):
            errors.append(f"{rel_manifest}: root document must be a YAML mapping")
            continue

        try:
            for target, ports in lua_projection_codegen.expand_domains(data):
                targets.append((rel_manifest, target, ports))
        except (ValueError, KeyError, TypeError) as exc:
            errors.append(f"{rel_manifest}: {exc}")

    for rel_manifest, data, lua_ports in targets:
        unknown = sorted(set(data.keys()) - ALLOWED_FIELDS)
        if unknown:
            errors.append(f"{rel_manifest}: unknown field(s): {', '.join(unknown)}")

        if data.get("schema_version") != SCHEMA_VERSION:
            errors.append(f"{rel_manifest}: schema_version must be {SCHEMA_VERSION}")

        mid = data.get("id")
        if not isinstance(mid, str) or not SNAKE_ID_RE.match(mid):
            errors.append(f"{rel_manifest}: invalid 'id' (expected snake_case string)")
            continue
        if mid in by_id:
            errors.append(
                f"{rel_manifest}: duplicate module id '{mid}' (also in {by_id[mid].manifest_path})"
            )
            continue

        kind = data.get("kind")
        if kind not in ALLOWED_KINDS:
            errors.append(f"{rel_manifest}: 'kind' must be one of {sorted(ALLOWED_KINDS)}")
            kind = "kernel"

        layer = data.get("layer")
        if layer not in ALLOWED_LAYERS:
            errors.append(f"{rel_manifest}: 'layer' must be one of {sorted(ALLOWED_LAYERS)}")
            layer = "kernel" if kind == "kernel" else ("extension" if kind == "extension" else "infra")
        elif kind == "kernel" and layer != "kernel":
            errors.append(f"{rel_manifest}: kind 'kernel' must declare layer 'kernel' (got '{layer}')")
        elif kind == "extension" and layer != "extension":
            errors.append(f"{rel_manifest}: kind 'extension' must declare layer 'extension' (got '{layer}')")
        elif kind == "library" and layer not in ("infra", "composition"):
            errors.append(
                f"{rel_manifest}: kind 'library' must declare layer 'infra' or 'composition' (got '{layer}')"
            )

        domain_tier = data.get("domain_tier")
        if domain_tier not in ALLOWED_DOMAIN_TIERS:
            errors.append(
                f"{rel_manifest}: 'domain_tier' must be one of {sorted(ALLOWED_DOMAIN_TIERS)} (got {domain_tier!r})"
            )
            domain_tier = "composition" if layer == "composition" else "game_adaptation"
        elif domain_tier == "composition" and layer != "composition":
            errors.append(
                f"{rel_manifest}: domain_tier 'composition' requires layer 'composition' (got '{layer}')"
            )
        elif layer == "composition" and domain_tier != "composition":
            errors.append(
                f"{rel_manifest}: layer 'composition' must declare domain_tier 'composition' (got '{domain_tier}')"
            )

        if kind == "library":
            bad_mod_fields = sorted(set(data.keys()) & MODULE_ONLY_FIELDS)
            if bad_mod_fields:
                errors.append(
                    f"{rel_manifest}: library target cannot declare IRuntimeModule field(s): {', '.join(bad_mod_fields)}"
                )
        else:
            bad_lib_fields = sorted(set(data.keys()) & LIBRARY_ONLY_FIELDS)
            if bad_lib_fields:
                errors.append(
                    f"{rel_manifest}: {kind} module cannot declare library-only field(s): {', '.join(bad_lib_fields)}"
                )

        group = data.get("group", "")
        if kind == "extension":
            if group not in ALLOWED_GROUPS:
                errors.append(
                    f"{rel_manifest}: extension module must set 'group' to one of {sorted(ALLOWED_GROUPS)}"
                )
        else:
            if group not in ("", None):
                errors.append(f"{rel_manifest}: non-extension target must not set 'group'")
            group = ""

        cmake_target_override = ""
        factory = ""
        req_safe = False
        boot_phase = 0
        if kind == "library":
            raw_tgt = data.get("cmake_target")
            if not isinstance(raw_tgt, str) or not LIBRARY_TARGET_RE.match(raw_tgt):
                errors.append(
                    f"{rel_manifest}: library target must set 'cmake_target' matching '^ark_[a-z][a-z0-9_]*$'"
                )
                cmake_target_override = f"ark_{mid}"
            else:
                cmake_target_override = raw_tgt
        else:
            factory = data.get("factory")
            if not isinstance(factory, str) or not FACTORY_RE.match(factory):
                errors.append(f"{rel_manifest}: invalid 'factory' (expected create_*_module)")
                factory = f"create_{mid}_module"

            req_safe = data.get("required_in_safe_mode")
            if not isinstance(req_safe, bool):
                errors.append(f"{rel_manifest}: 'required_in_safe_mode' must be a boolean")
                req_safe = False

            raw_bp = data.get("boot_phase", 0)
            if isinstance(raw_bp, bool) or not isinstance(raw_bp, int) or raw_bp not in (0, 1, 2):
                errors.append(f"{rel_manifest}: 'boot_phase' must be integer 0, 1, or 2")
                boot_phase = 0
            else:
                boot_phase = raw_bp

        def _as_bool(
            field_name: str,
            _data: Dict[str, Any] = data,
            _rel_manifest: str = rel_manifest,
        ) -> bool:
            val = _data.get(field_name, False)
            if not isinstance(val, bool):
                errors.append(f"{_rel_manifest}: '{field_name}' must be a boolean")
                return False
            return val

        private_gen_inc = _as_bool("private_generated_include")
        posix_threads_pub = _as_bool("posix_threads_public")
        link_all_kernels = _as_bool("link_all_kernel_modules")
        opt_script_debug = _as_bool("optional_script_debug")
        if link_all_kernels and layer != "composition":
            errors.append(f"{rel_manifest}: 'link_all_kernel_modules' is allowed only in layer 'composition'")

        includes = _as_str_list(data.get("includes"), "includes", rel_manifest, errors)
        private_includes = _as_str_list(data.get("private_includes"), "private_includes", rel_manifest, errors)
        sources = _as_str_list(data.get("sources"), "sources", rel_manifest, errors)
        gen_sources = _as_str_list(data.get("generated_sources"), "generated_sources", rel_manifest, errors)
        codegen_deps = _as_str_list(data.get("codegen_dependencies"), "codegen_dependencies", rel_manifest, errors)
        pub_deps = _as_str_list(data.get("public_depends"), "public_depends", rel_manifest, errors)
        priv_deps = _as_str_list(data.get("depends"), "depends", rel_manifest, errors)
        ord_deps = _as_str_list(data.get("order_depends"), "order_depends", rel_manifest, errors)
        extra_links = _as_str_list(data.get("extra_links"), "extra_links", rel_manifest, errors)
        pub_links = _as_str_list(data.get("public_links"), "public_links", rel_manifest, errors)
        win32_links = _as_str_list(data.get("win32_public_links"), "win32_public_links", rel_manifest, errors)
        compile_defs = _as_str_list(data.get("compile_definitions"), "compile_definitions", rel_manifest, errors)
        pub_compile_defs = _as_str_list(
            data.get("public_compile_definitions"), "public_compile_definitions", rel_manifest, errors
        )
        req_keys = _as_str_list(
            data.get("required_binding_keys"), "required_binding_keys", rel_manifest, errors
        )
        caps = _as_str_list(
            data.get("provided_capabilities"), "provided_capabilities", rel_manifest, errors
        )
        lua_regs = _as_str_list(
            data.get("lua_registrars"), "lua_registrars", rel_manifest, errors
        )
        prov_ports = _as_str_list(
            data.get("provides_ports"), "provides_ports", rel_manifest, errors
        )
        req_ports = _as_str_list(
            data.get("requires_ports"), "requires_ports", rel_manifest, errors
        )
        opt_ports = _as_str_list(
            data.get("optional_ports"), "optional_ports", rel_manifest, errors
        )
        core_facets = _as_str_list(
            data.get("core_facets"), "core_facets", rel_manifest, errors
        )

        for gv in gen_sources:
            if not CMAKE_VAR_RE.match(gv):
                errors.append(f"{rel_manifest}: invalid CMake variable '{gv}' in 'generated_sources'")
        for cd in codegen_deps:
            if not CMAKE_TARGET_RE.match(cd):
                errors.append(f"{rel_manifest}: invalid CMake target '{cd}' in 'codegen_dependencies'")

        if not includes:
            errors.append(f"{rel_manifest}: 'includes' must be non-empty")
        for inc in includes:
            if (not inc.startswith("runtime/") or not inc.endswith("/include")
                    or any(part in ("", ".", "..", "private") for part in inc.split("/"))):
                errors.append(
                    f"{rel_manifest}: include root '{inc}' must be a per-module '.../include' directory"
                )
            if check_paths and not (root / inc).is_dir():
                errors.append(f"{rel_manifest}: include directory does not exist: {inc}")

        for inc in private_includes:
            expected = pathlib.PurePosixPath(rel_manifest).parent / "private/include"
            if inc != expected.as_posix():
                errors.append(f"{rel_manifest}: private include root must be owned by this manifest: {expected}")
            elif check_paths and not (root / inc).is_dir():
                errors.append(f"{rel_manifest}: private include directory does not exist: {inc}")

        if not sources:
            errors.append(f"{rel_manifest}: 'sources' must be non-empty")
        if kind != "library" and not any(s.endswith("_module.cpp") for s in sources):
            errors.append(f"{rel_manifest}: 'sources' must include at least one '*_module.cpp' unit")
        for src in sources:
            if check_paths and not (root / src).is_file():
                errors.append(f"{rel_manifest}: source file does not exist: {src}")
            if src in claimed_sources:
                errors.append(
                    f"{rel_manifest}: source '{src}' already claimed by target '{claimed_sources[src]}'"
                )
            else:
                claimed_sources[src] = mid

        for link_field, links in (
            ("extra_links", extra_links),
            ("public_links", pub_links),
            ("win32_public_links", win32_links),
        ):
            for link in links:
                if not CMAKE_TARGET_RE.match(link):
                    errors.append(f"{rel_manifest}: invalid CMake target '{link}' in '{link_field}'")

        # A link and an explicit ordering constraint are independent. Only the
        # visibility of a link must be unambiguous (PUBLIC or PRIVATE).
        if mid in ord_deps:
            errors.append(f"{rel_manifest}: target '{mid}' cannot order itself")
        seen_dep_buckets: Dict[str, str] = {}
        for bucket_name, bucket in (
            ("public_depends", pub_deps),
            ("depends", priv_deps),
        ):
            for dep in bucket:
                if dep == mid:
                    errors.append(f"{rel_manifest}: target '{mid}' cannot depend on itself")
                elif dep in seen_dep_buckets:
                    errors.append(
                        f"{rel_manifest}: dependency '{dep}' listed in both "
                        f"'{seen_dep_buckets[dep]}' and '{bucket_name}'"
                    )
                else:
                    seen_dep_buckets[dep] = bucket_name

        for cap in caps:
            if not SNAKE_ID_RE.match(cap):
                errors.append(f"{rel_manifest}: invalid capability tag '{cap}' (expected snake_case)")

        for lreg in lua_regs:
            if not SNAKE_ID_RE.match(lreg):
                errors.append(f"{rel_manifest}: invalid lua_registrars entry '{lreg}' (expected snake_case)")
            elif lreg in BASE_LUA_REGISTRARS:
                errors.append(
                    f"{rel_manifest}: lua_registrars entry '{lreg}' collides with base registrar"
                )
            elif lreg in claimed_lua_registrars:
                errors.append(
                    f"{rel_manifest}: duplicate lua_registrars entry '{lreg}' "
                    f"(also claimed by module '{claimed_lua_registrars[lreg]}')"
                )
            else:
                claimed_lua_registrars[lreg] = mid
                if declared_cpp_lua_regs is not None and lreg not in declared_cpp_lua_regs:
                    errors.append(
                        f"{rel_manifest}: lua_registrars entry '{lreg}' has no matching "
                        f"'void register_{lreg}(ILuaBindingRegistrar&)' in lua_bindings.hpp"
                    )

        for port in prov_ports:
            if not PORT_NAME_RE.match(port):
                errors.append(f"{rel_manifest}: invalid port name '{port}' in 'provides_ports' (expected I*Port)")
        for port in req_ports:
            if not PORT_NAME_RE.match(port):
                errors.append(f"{rel_manifest}: invalid port name '{port}' in 'requires_ports' (expected I*Port)")
        req_port_set = set(req_ports)
        for port in opt_ports:
            if not PORT_NAME_RE.match(port):
                errors.append(f"{rel_manifest}: invalid port name '{port}' in 'optional_ports' (expected I*Port)")
            elif port in req_port_set:
                errors.append(
                    f"{rel_manifest}: port '{port}' listed in both 'requires_ports' and 'optional_ports'"
                )
        for facet in core_facets:
            if facet not in CORE_FACET_SPECS:
                errors.append(
                    f"{rel_manifest}: invalid core_facets entry '{facet}' "
                    f"(expected one of {', '.join(ALLOWED_CORE_FACETS)})"
                )

        for key in req_keys:
            if not key.startswith(ALLOWED_BINDING_PREFIXES):
                errors.append(
                    f"{rel_manifest}: required_binding_keys entry '{key}' must start with one of "
                    f"{', '.join(ALLOWED_BINDING_PREFIXES)}"
                )
            elif known_binding_keys is not None and key not in known_binding_keys:
                errors.append(
                    f"{rel_manifest}: required_binding_keys entry '{key}' not found in baseline profile/facts"
                )

        cap_binding_entries: List[Tuple[str, Tuple[str, ...]]] = []
        raw_cap_bindings = data.get("capability_binding_keys")
        if raw_cap_bindings is not None:
            if not isinstance(raw_cap_bindings, dict):
                errors.append(f"{rel_manifest}: 'capability_binding_keys' must be a mapping of capability -> key list")
            else:
                cap_set = set(caps)
                for cap_name, raw_keys in sorted(raw_cap_bindings.items()):
                    if not isinstance(cap_name, str) or cap_name not in cap_set:
                        errors.append(
                            f"{rel_manifest}: capability_binding_keys entry '{cap_name}' is not declared in provided_capabilities"
                        )
                        continue
                    ckeys = _as_str_list(
                        raw_keys, f"capability_binding_keys.{cap_name}", rel_manifest, errors
                    )
                    for key in ckeys:
                        if not key.startswith(ALLOWED_BINDING_PREFIXES):
                            errors.append(
                                f"{rel_manifest}: capability_binding_keys.{cap_name} entry '{key}' must start with one of "
                                f"{', '.join(ALLOWED_BINDING_PREFIXES)}"
                            )
                        elif known_binding_keys is not None and key not in known_binding_keys:
                            errors.append(
                                f"{rel_manifest}: capability_binding_keys.{cap_name} entry '{key}' not found in baseline profile/facts"
                            )
                    cap_binding_entries.append((cap_name, ckeys))

        by_id[mid] = ModuleSpec(
            manifest_path=rel_manifest,
            id=mid,
            kind=kind,
            layer=layer,
            domain_tier=domain_tier,
            group=group,
            factory=factory,
            required_in_safe_mode=req_safe,
            includes=() if lua_ports else includes,
            private_includes=(includes if lua_ports else ()) + private_includes,
            sources=sources,
            cmake_target_override=cmake_target_override,
            private_generated_include=private_gen_inc,
            generated_sources=gen_sources,
            codegen_dependencies=codegen_deps,
            public_depends=pub_deps,
            depends=priv_deps,
            order_depends=ord_deps,
            extra_links=extra_links,
            public_links=pub_links,
            win32_public_links=win32_links,
            compile_definitions=compile_defs,
            public_compile_definitions=pub_compile_defs,
            posix_threads_public=posix_threads_pub,
            link_all_kernel_modules=link_all_kernels,
            required_binding_keys=req_keys,
            capability_binding_keys=tuple(cap_binding_entries),
            provided_capabilities=caps,
            lua_ports=lua_ports,
            lua_registrars=lua_regs,
            provides_ports=prov_ports,
            requires_ports=req_ports,
            optional_ports=opt_ports,
            core_facets=core_facets,
            optional_script_debug=opt_script_debug,
            boot_phase=boot_phase,
        )

    # Check unclaimed *.cpp sources in runtime/ (zero orphan build units outside module.yaml)
    if check_paths:
        for mod_cpp in sorted(runtime_dir.rglob("*.cpp")):
            rel_cpp = mod_cpp.relative_to(root).as_posix()
            if rel_cpp not in claimed_sources:
                errors.append(f"Unclaimed runtime source without module.yaml: {rel_cpp}")

    # Unique CMake target names across all runtime targets
    target_to_id: Dict[str, str] = {}
    for mid, spec in sorted(by_id.items()):
        tgt = spec.cmake_target
        if tgt in target_to_id:
            errors.append(
                f"{spec.manifest_path}: duplicate CMake target '{tgt}' "
                f"(also declared by '{target_to_id[tgt]}')"
            )
        else:
            target_to_id[tgt] = mid

    # Cross-target dependency existence, strict layer direction (infra <= kernel <= extension <= composition),
    # Build edges include explicit runtime links, implicit host_base and the final assembly.
    graph_deps: Dict[str, Set[str]] = {mid: set() for mid in by_id}
    kernel_ids = sorted(mid for mid, s in by_id.items() if s.kind == "kernel")

    for mid, spec in sorted(by_id.items()):
        self_rank = LAYER_RANKS[spec.layer]
        for dep in spec.all_depends:
            if dep not in by_id:
                errors.append(f"{spec.manifest_path}: unknown dependency '{dep}'")
                continue
            dep_spec = by_id[dep]
            dep_rank = LAYER_RANKS[dep_spec.layer]
            if spec.is_runtime_module and not dep_spec.is_runtime_module:
                errors.append(
                    f"{spec.manifest_path}: runtime module '{mid}' cannot put library target '{dep}' "
                    f"in depends/public_depends/order_depends (use extra_links/public_links)"
                )
            if spec.kind == "kernel" and dep_spec.kind == "extension":
                errors.append(
                    f"{spec.manifest_path}: kernel module '{mid}' cannot depend on extension '{dep}'"
                )
            elif dep_rank > self_rank:
                errors.append(
                    f"{spec.manifest_path}: layer violation: '{mid}' (layer={spec.layer}) "
                    f"cannot depend on '{dep}' (layer={dep_spec.layer})"
                )
            if dep == "script_host" and spec.layer in ("infra", "kernel"):
                errors.append(
                    f"{spec.manifest_path}: '{mid}' (layer={spec.layer}) cannot depend on 'script_host' "
                    f"(Lua bindings belong in runtime/lua_projection/)"
                )
            if dep in spec.build_depends:
                graph_deps[mid].add(dep)

        for link_field, links in (
            ("public_links", spec.public_links),
            ("extra_links", spec.extra_links),
            ("win32_public_links", spec.win32_public_links),
        ):
            for link in links:
                if link in ("ark_script_host", "lua54") and spec.layer in ("infra", "kernel") and mid != "script_host":
                    errors.append(
                        f"{spec.manifest_path}: '{mid}' (layer={spec.layer}) cannot link '{link}' "
                        f"(kernel/infra targets must remain 100% Lua-free)"
                    )
                if link not in target_to_id:
                    continue
                dep_id = target_to_id[link]
                dep_spec = by_id[dep_id]
                if dep_id == mid:
                    errors.append(f"{spec.manifest_path}: target '{mid}' cannot link itself via '{link_field}'")
                    continue
                if LAYER_RANKS[dep_spec.layer] > self_rank:
                    errors.append(
                        f"{spec.manifest_path}: layer violation: '{mid}' (layer={spec.layer}) "
                        f"cannot link '{link}' (target '{dep_id}', layer={dep_spec.layer}) via '{link_field}'"
                    )
                graph_deps[mid].add(dep_id)

        if spec.is_runtime_module and "host_base" in by_id:
            graph_deps[mid].add("host_base")
        if spec.link_all_kernel_modules:
            for kid in kernel_ids:
                if kid != mid:
                    graph_deps[mid].add(kid)

        if mid == "c_abi_bridge" and (
            spec.requires_ports or spec.optional_ports or spec.order_depends
            or any(by_id[d].is_runtime_module for d in graph_deps[mid])
        ):
            errors.append(f"{spec.manifest_path}: generic C ABI bridge must have zero domain dependencies")

        # ADR-R3: Enforce semantic mechanism-tier isolation (zero Arcaea bindings coupling).
        if spec.domain_tier == "mechanism":
            if "ark_arcaea_bindings" in spec.extra_links or "ark_arcaea_bindings" in spec.public_links:
                errors.append(
                    f"{spec.manifest_path}: mechanism-tier target '{mid}' cannot link 'ark_arcaea_bindings'"
                )
            if spec.required_binding_keys or spec.capability_binding_keys:
                errors.append(
                    f"{spec.manifest_path}: mechanism-tier target '{mid}' cannot declare binding keys"
                )
            for dep in (*spec.public_depends, *spec.depends):
                if dep in by_id and by_id[dep].domain_tier != "mechanism":
                    errors.append(
                        f"{spec.manifest_path}: mechanism-tier target '{mid}' cannot link-depend on "
                        f"{by_id[dep].domain_tier} target '{dep}'"
                    )
            if check_paths:
                bindings_inc_re = re.compile(r'^\s*#\s*include\s*"(?:game|cocos312)/[^"]+"', re.M)
                scan_files: List[pathlib.Path] = [root / s for s in spec.sources if (root / s).is_file()]
                for inc in (*spec.includes, *spec.private_includes):
                    inc_dir = root / inc
                    if inc_dir.is_dir():
                        scan_files.extend(
                            p for p in sorted(inc_dir.rglob("*")) if p.is_file() and p.suffix in (".h", ".hpp")
                        )
                for p in scan_files:
                    txt = p.read_text(encoding="utf-8", errors="ignore")
                    m = bindings_inc_re.search(txt)
                    if m:
                        errors.append(
                            f"{spec.manifest_path}: mechanism-tier target '{mid}' leaks bindings header "
                            f"in {p.relative_to(root).as_posix()}: {m.group(0).strip()}"
                        )

    _startup_order(list(by_id.values()), errors)
    if check_paths:
        _check_module_includes(root, list(by_id.values()), errors)
    return _topological_sort(by_id, graph_deps, "build", errors), errors


def _check_module_includes(root: pathlib.Path, specs: Sequence[ModuleSpec], errors: List[str]) -> None:
    """Check direct cross-target includes, including the ones emitted for port injection."""
    owners: Dict[str, str] = {}
    include_roots: Dict[str, str] = {}
    public_headers: Dict[str, List[pathlib.Path]] = {spec.id: [] for spec in specs}
    public = {inc for spec in specs for inc in spec.includes}
    private = {inc for spec in specs for inc in spec.private_includes} - public
    private_headers: Set[str] = set()
    for spec in specs:
        for inc in (*spec.includes, *(i for i in spec.private_includes if i in private)):
            # Sibling targets expanded from a single manifest can opt into a
            # common private root. It never becomes part of a link interface.
            owner = spec.manifest_path if inc in private else spec.id
            for path in sorted((root / inc).rglob("*")):
                if not path.is_file() or path.suffix not in (".h", ".hpp"):
                    continue
                header = path.relative_to(root / inc).as_posix()
                previous = owners.setdefault(header, owner)
                if previous != owner:
                    errors.append(f"{spec.manifest_path}: ambiguous include {header!r} also owned by {previous!r}")
                include_roots[header] = inc
                if inc in private:
                    private_headers.add(header)
                else:
                    public_headers[spec.id].append(path)

    ports = discover_port_headers(root)
    include_re = re.compile(r'^\s*#\s*include\s*["<]([^">]+)[">]', re.M)
    targets = {s.cmake_target: s.id for s in specs}
    for spec in specs:
        visible = {spec.id, *spec.public_depends, *(targets.get(k) for k in spec.public_links)}
        if spec.is_runtime_module:
            # Only ark_add_runtime_module exports the base contract implicitly.
            visible.add("host_base")
        internal = visible | set(spec.depends) | {targets.get(k) for k in spec.extra_links}
        unused = private.intersection(spec.private_includes)
        if spec.link_all_kernel_modules:
            internal.update(m.id for m in specs if m.kind == "kernel")
        # A domain's private include root also belongs to the dispatcher. Only
        # headers used by this domain are checked against its own dependencies.
        pending = [(path, True) for path in public_headers[spec.id]]
        pending.extend((root / src, False) for src in spec.sources)
        seen: Set[Tuple[pathlib.Path, bool]] = set()
        while pending:
            path, exported = pending.pop()
            if (path, exported) in seen or not path.is_file():
                continue
            seen.add((path, exported))
            allowed = visible if exported else internal
            for header in include_re.findall(path.read_text(encoding="utf-8", errors="ignore")):
                owner = owners.get(header)
                inc = include_roots.get(header)
                if ".." in header.split("/") or "/include/" in header or "\\" in header:
                    errors.append(f"{path.relative_to(root).as_posix()}: include bypasses declared roots: {header!r}")
                elif not exported and inc and inc in spec.private_includes:
                    pending.append((root / inc / header, False))
                    unused.discard(inc)
                    private_headers.discard(header)
                elif inc in private:
                    errors.append(f"{path.relative_to(root).as_posix()}: private header {header!r} is not visible")
                elif owner and owner not in allowed:
                    errors.append(
                        f"{path.relative_to(root).as_posix()}: include '{header}' needs a direct "
                        f"{'public ' if exported else ''}build dependency on '{owner}'"
                    )
        for inc in sorted(unused):
            errors.append(f"{spec.manifest_path}: target {spec.id!r} has an unused private include root {inc!r}")
        for port in (*spec.requires_ports, *spec.optional_ports):
            header = ports.get(port)
            if not header:
                errors.append(f"{spec.manifest_path}: '{port}' declaration not reachable via depends (missing header)")
            elif owners.get(header) not in internal:
                errors.append(
                    f"{spec.manifest_path}: '{port}' header '{header}' not reachable via depends/public_depends"
                )
    for header in sorted(private_headers):
        errors.append(f"{owners[header]}: unused private header {header!r}")


def _startup_order(specs: Sequence[ModuleSpec], errors: List[str]) -> List[ModuleSpec]:
    """Order consumers after providers. The registry repeats this on the actual registered subset."""
    modules = {m.id: m for m in specs if m.is_runtime_module}
    providers: Dict[str, str] = {}
    for mid, spec in sorted(modules.items()):
        for port in spec.provides_ports:
            if port in providers:
                errors.append(f"{spec.manifest_path}: port '{port}' already provided by module '{providers[port]}'")
            else:
                providers[port] = mid

    graph = {mid: set(spec.order_depends) for mid, spec in modules.items()}
    for mid, spec in sorted(modules.items()):
        for field in ("requires_ports", "optional_ports"):
            for port in getattr(spec, field):
                provider = providers.get(port)
                if provider is None:
                    errors.append(f"{spec.manifest_path}: {field} entry '{port}' has no provider module")
                elif provider == mid:
                    errors.append(f"{spec.manifest_path}: module '{mid}' cannot consume its own port '{port}'")
                else:
                    graph[mid].add(provider)
        for dep in sorted(graph[mid]):
            if dep not in modules:
                continue  # diagnosed by the target existence and layer checks above
            other = modules[dep]
            if spec.kind == "kernel" and other.kind == "extension":
                errors.append(f"{spec.manifest_path}: kernel startup cannot depend on extension '{dep}'")
            if other.boot_phase > spec.boot_phase:
                errors.append(
                    f"{spec.manifest_path}: boot_phase inversion: '{mid}' (boot_phase={spec.boot_phase}) "
                    f"cannot start after '{dep}' (boot_phase={other.boot_phase})"
                )
    return _topological_sort(modules, graph, "startup", errors)


def _topological_sort(
    by_id: Dict[str, ModuleSpec], graph_deps: Dict[str, Set[str]], graph_name: str, errors: List[str]
) -> List[ModuleSpec]:
    # Deterministic Kahn topological sort across ALL runtime layers (infra -> kernel -> extension -> composition)
    in_degree: Dict[str, int] = {mid: 0 for mid in by_id}
    dependents: Dict[str, List[str]] = {mid: [] for mid in by_id}
    for mid, deps in graph_deps.items():
        for dep in sorted(deps):
            if dep in by_id:
                in_degree[mid] += 1
                dependents[dep].append(mid)

    def _heap_key(mid: str) -> Tuple[int, int, str, str]:
        spec = by_id[mid]
        layer_rank = LAYER_RANKS[spec.layer]
        kind_rank = 0 if spec.kind == "library" else (1 if spec.kind == "kernel" else 2)
        return (layer_rank, kind_rank, spec.group, spec.id)

    heap: List[Tuple[int, int, str, str]] = [_heap_key(mid) for mid, deg in in_degree.items() if deg == 0]
    heapq.heapify(heap)
    ordered: List[ModuleSpec] = []

    while heap:
        _, _, _, cur = heapq.heappop(heap)
        ordered.append(by_id[cur])
        for nxt in dependents[cur]:
            in_degree[nxt] -= 1
            if in_degree[nxt] == 0:
                heapq.heappush(heap, _heap_key(nxt))

    if len(ordered) != len(by_id):
        remaining = sorted(mid for mid, deg in in_degree.items() if deg > 0)
        cycle = _find_cycle(graph_deps, remaining)
        if cycle:
            errors.append(f"Cycle detected in module.yaml {graph_name} graph: " + " -> ".join(cycle))
        else:
            errors.append(f"Cycle detected in module.yaml {graph_name} graph involving: " + ", ".join(remaining))

    return ordered


def _find_cycle(graph_deps: Dict[str, Set[str]], nodes: Sequence[str]) -> Optional[List[str]]:
    state: Dict[str, int] = {}
    node_set = set(nodes)

    def dfs(u: str, path: List[str]) -> Optional[List[str]]:
        state[u] = 1
        for dep in sorted(graph_deps.get(u, ())):
            if dep not in node_set:
                continue
            if state.get(dep) == 1:
                return path[path.index(dep) :] + [dep]
            if state.get(dep, 0) == 0:
                cyc = dfs(dep, path + [dep])
                if cyc:
                    return cyc
        state[u] = 2
        return None

    for n in nodes:
        if state.get(n, 0) == 0:
            cyc = dfs(n, [n])
            if cyc:
                return cyc
    return None


def _cmake_arg(token: str) -> str:
    if any(ch in token for ch in ("$", " ", ";", "<", ">")):
        return f'"{token}"'
    return token


def _emit_cmake_library_call(spec: ModuleSpec, indent: str = "    ") -> List[str]:
    lines: List[str] = []
    lines.append(f"{indent}ark_add_runtime_library(")
    lines.append(f"{indent}    ID {spec.id}")
    lines.append(f"{indent}    CMAKE_TARGET {spec.cmake_target}")
    lines.append(f"{indent}    LAYER {spec.layer.upper()}")
    for field, includes in (("INCLUDES", spec.includes), ("PRIVATE_INCLUDES", spec.private_includes)):
        if len(includes) == 1:
            lines.append(f"{indent}    {field} {includes[0]}")
        elif includes:
            lines.append(f"{indent}    {field}")
            for inc in includes:
                lines.append(f"{indent}        {inc}")
    if spec.private_generated_include:
        lines.append(f"{indent}    PRIVATE_GENERATED_INCLUDE")
    lines.append(f"{indent}    SOURCES")
    for src in spec.sources:
        lines.append(f"{indent}        {src}")
    if spec.generated_sources:
        lines.append(f"{indent}    GENERATED_SOURCES {' '.join(spec.generated_sources)}")
    if spec.codegen_dependencies:
        lines.append(f"{indent}    CODEGEN_DEPENDENCIES {' '.join(spec.codegen_dependencies)}")
    if spec.public_depends:
        lines.append(f"{indent}    PUBLIC_DEPENDS {' '.join(spec.public_depends)}")
    if spec.depends:
        lines.append(f"{indent}    DEPENDS {' '.join(spec.depends)}")
    if spec.link_all_kernel_modules:
        lines.append(f"{indent}    LINK_ALL_KERNEL_MODULES")
    if spec.public_links:
        lines.append(f"{indent}    PUBLIC_LINKS {' '.join(spec.public_links)}")
    if spec.extra_links:
        lines.append(f"{indent}    EXTRA_LINKS {' '.join(spec.extra_links)}")
    if spec.posix_threads_public:
        lines.append(f"{indent}    POSIX_THREADS_PUBLIC")
    if spec.compile_definitions:
        lines.append(
            f"{indent}    COMPILE_DEFINITIONS {' '.join(_cmake_arg(d) for d in spec.compile_definitions)}"
        )
    if spec.public_compile_definitions:
        lines.append(f"{indent}    PUBLIC_COMPILE_DEFINITIONS")
        for d in spec.public_compile_definitions:
            lines.append(f"{indent}        {_cmake_arg(d)}")
    lines.append(f"{indent})")
    if spec.win32_public_links:
        lines.append(f"{indent}if (WIN32)")
        lines.append(
            f"{indent}    target_link_libraries({spec.cmake_target} PUBLIC {' '.join(spec.win32_public_links)})"
        )
        lines.append(f"{indent}endif()")
    return lines


def _emit_cmake_module_call(spec: ModuleSpec, indent: str = "    ") -> List[str]:
    lines: List[str] = []
    lines.append(f"{indent}ark_add_runtime_module(")
    lines.append(f"{indent}    ID {spec.id}")
    lines.append(f"{indent}    KIND {spec.kind.upper()}")
    if spec.group:
        lines.append(f"{indent}    GROUP {spec.group.upper()}")
    if len(spec.includes) == 1:
        lines.append(f"{indent}    INCLUDES {spec.includes[0]}")
    else:
        lines.append(f"{indent}    INCLUDES")
        for inc in spec.includes:
            lines.append(f"{indent}        {inc}")
    lines.append(f"{indent}    SOURCES")
    for src in spec.sources:
        lines.append(f"{indent}        {src}")
    if spec.public_depends:
        lines.append(f"{indent}    PUBLIC_DEPENDS {' '.join(spec.public_depends)}")
    if spec.depends:
        lines.append(f"{indent}    DEPENDS {' '.join(spec.depends)}")
    if spec.public_links:
        lines.append(f"{indent}    PUBLIC_LINKS {' '.join(spec.public_links)}")
    if spec.extra_links:
        lines.append(f"{indent}    EXTRA_LINKS {' '.join(spec.extra_links)}")
    lines.append(f"{indent})")
    if spec.win32_public_links:
        lines.append(f"{indent}if (WIN32)")
        lines.append(
            f"{indent}    target_link_libraries({spec.cmake_target} PUBLIC {' '.join(spec.win32_public_links)})"
        )
        lines.append(f"{indent}endif()")
    return lines


def render_cmake(ordered: Sequence[ModuleSpec]) -> str:
    infra = [m for m in ordered if m.kind == "library" and m.layer == "infra"]
    kernels = [m for m in ordered if m.kind == "kernel"]
    pres = [m for m in ordered if m.kind == "extension" and m.group == "presentation"]
    play = [m for m in ordered if m.kind == "extension" and m.group == "play"]
    comp = [m for m in ordered if m.kind == "library" and m.layer == "composition"]

    out: List[str] = [
        "# =============================================================================",
        "# AUTO-GENERATED FROM runtime/**/module.yaml — DO NOT EDIT BY HAND",
        "# Regenerate via: python tools/gen_module_topology.py",
        "# =============================================================================",
        "",
        "function(ark_define_infra_libraries)",
    ]
    for i, m in enumerate(infra):
        if i > 0:
            out.append("")
        out.extend(_emit_cmake_library_call(m))
    out.extend(["endfunction()", "", "function(ark_define_kernel_modules)"])
    for i, m in enumerate(kernels):
        if i > 0:
            out.append("")
        out.extend(_emit_cmake_module_call(m))
    out.extend(["endfunction()"])
    if pres:
        out.extend(["", "function(ark_define_presentation_extension_modules)"])
        for i, m in enumerate(pres):
            if i > 0:
                out.append("")
            out.extend(_emit_cmake_module_call(m))
        out.append("endfunction()")
    if play:
        out.extend(["", "function(ark_define_play_extension_modules)"])
        for i, m in enumerate(play):
            if i > 0:
                out.append("")
            out.extend(_emit_cmake_module_call(m))
        out.append("endfunction()")
    out.extend(["", "function(ark_define_composition_libraries)"])
    for i, m in enumerate(comp):
        if i > 0:
            out.append("")
        out.extend(_emit_cmake_library_call(m))
    out.append("endfunction()")
    return "\n".join(out) + "\n"


def _cpp_quote(s: str) -> str:
    return json.dumps(s, ensure_ascii=False)


def _emit_cpp_sv_array(name: str, values: Sequence[str], out: List[str]) -> str:
    if not values:
        return "std::span<const std::string_view>{}"
    joined = ", ".join(_cpp_quote(v) for v in values)
    out.append(f"inline constexpr std::array<std::string_view, {len(values)}> {name} = {{{joined}}};")
    return f"std::span<const std::string_view>{{detail::{name}}}"


def render_manifests_hpp(ordered: Sequence[ModuleSpec]) -> str:
    modules = [m for m in ordered if m.is_runtime_module]
    n_kernel = sum(1 for m in modules if m.kind == "kernel")
    n_ext = sum(1 for m in modules if m.kind == "extension")

    out: List[str] = [
        "// =============================================================================",
        "// AUTO-GENERATED FROM runtime/**/module.yaml — DO NOT EDIT BY HAND (M9.1)",
        "// Regenerate via: python tools/gen_module_topology.py",
        "// =============================================================================",
        "#pragma once",
        "",
        "#include <array>",
        "#include <cstddef>",
        "#include <cstdint>",
        "#include <span>",
        "#include <string_view>",
        "",
        "namespace ark::runtime {",
        "",
        "enum class ModuleKind : uint8_t {",
        "    Kernel = 0,",
        "    Extension = 1,",
        "};",
        "",
        "enum class BootPhase : uint8_t {",
        "    PreLaunch = 0,",
        "    DeferredGlReady = 1,",
        "    PostReadyDiagnostics = 2,",
        "};",
        "",
        "struct CapabilityBindingSpec {",
        "    std::string_view capability;",
        "    std::span<const std::string_view> required_binding_keys{};",
        "};",
        "",
        "struct ModuleManifest {",
        "    std::string_view id;",
        "    ModuleKind kind = ModuleKind::Kernel;",
        "    std::string_view group;",
        "    bool required_in_safe_mode = false;",
        "    std::span<const std::string_view> depends_on;",
        "    std::span<const std::string_view> public_depends;",
        "    std::span<const std::string_view> private_depends;",
        "    std::span<const std::string_view> required_binding_keys;",
        "    std::span<const std::string_view> declared_capabilities;",
        "    std::span<const std::string_view> provides_ports;",
        "    std::span<const std::string_view> requires_ports;",
        "    std::span<const std::string_view> optional_ports{};",
        "    std::span<const std::string_view> core_facets{};",
        "    uint8_t boot_phase = 0;",
        "    std::span<const CapabilityBindingSpec> capability_binding_keys{};",
        "};",
        "",
        "namespace manifests {",
        "namespace detail {",
        "",
    ]

    span_exprs: Dict[str, Dict[str, str]] = {}
    for m in modules:
        p = m.pascal_id
        cap_bindings_expr = "std::span<const CapabilityBindingSpec>{}"
        if m.capability_binding_keys:
            spec_inits: List[str] = []
            for cap_name, cap_keys in m.capability_binding_keys:
                cap_pascal = "".join(part.capitalize() for part in cap_name.split("_"))
                keys_expr = _emit_cpp_sv_array(f"k{p}Cap{cap_pascal}Bindings", cap_keys, out)
                spec_inits.append(f"CapabilityBindingSpec{{{_cpp_quote(cap_name)}, {keys_expr}}}")
            arr_name = f"k{p}CapabilityBindings"
            out.append(
                f"inline constexpr std::array<CapabilityBindingSpec, {len(spec_inits)}> {arr_name} = {{"
                + ", ".join(spec_inits)
                + "};"
            )
            cap_bindings_expr = f"std::span<const CapabilityBindingSpec>{{detail::{arr_name}}}"
        span_exprs[m.id] = {
            "depends_on": _emit_cpp_sv_array(f"k{p}Deps", m.order_depends, out),
            "public_depends": _emit_cpp_sv_array(f"k{p}PublicDeps", m.public_depends, out),
            "private_depends": _emit_cpp_sv_array(f"k{p}PrivateDeps", m.depends, out),
            "required_binding_keys": _emit_cpp_sv_array(
                f"k{p}RequiredBindings", m.required_binding_keys, out
            ),
            "declared_capabilities": _emit_cpp_sv_array(
                f"k{p}DeclaredCapabilities", m.provided_capabilities, out
            ),
            "provides_ports": _emit_cpp_sv_array(
                f"k{p}ProvidesPorts", m.provides_ports, out
            ),
            "requires_ports": _emit_cpp_sv_array(
                f"k{p}RequiresPorts", m.requires_ports, out
            ),
            "optional_ports": _emit_cpp_sv_array(
                f"k{p}OptionalPorts", m.optional_ports, out
            ),
            "core_facets": _emit_cpp_sv_array(
                f"k{p}CoreFacets", m.core_facets, out
            ),
            "capability_binding_keys": cap_bindings_expr,
        }

    out.extend(["", "} // namespace detail", ""])

    for m in modules:
        se = span_exprs[m.id]
        kind_expr = "ModuleKind::Extension" if m.kind == "extension" else "ModuleKind::Kernel"
        safe_expr = "true" if m.required_in_safe_mode else "false"
        out.append(f"inline constexpr ModuleManifest {m.cpp_const_name} = {{")
        out.append(f"    /* id */ {_cpp_quote(m.id)},")
        out.append(f"    /* kind */ {kind_expr},")
        out.append(f"    /* group */ {_cpp_quote(m.group)},")
        out.append(f"    /* required_in_safe_mode */ {safe_expr},")
        out.append(f"    /* depends_on */ {se['depends_on']},")
        out.append(f"    /* public_depends */ {se['public_depends']},")
        out.append(f"    /* private_depends */ {se['private_depends']},")
        out.append(f"    /* required_binding_keys */ {se['required_binding_keys']},")
        out.append(f"    /* declared_capabilities */ {se['declared_capabilities']},")
        out.append(f"    /* provides_ports */ {se['provides_ports']},")
        out.append(f"    /* requires_ports */ {se['requires_ports']},")
        out.append(f"    /* optional_ports */ {se['optional_ports']},")
        out.append(f"    /* core_facets */ {se['core_facets']},")
        out.append(f"    /* boot_phase */ {m.boot_phase}u,")
        out.append(f"    /* capability_binding_keys */ {se['capability_binding_keys']},")
        out.append("};")
        out.append("")

    out.append(f"inline constexpr size_t kKernelModuleCount = {n_kernel};")
    out.append(f"inline constexpr size_t kExtensionModuleCount = {n_ext};")
    out.append(f"inline constexpr std::array<const ModuleManifest*, {len(modules)}> kAllManifests = {{")
    for m in modules:
        out.append(f"    &{m.cpp_const_name},")
    out.append("};")
    out.extend(
        [
            "",
            "[[nodiscard]] constexpr const ModuleManifest* find_module_manifest(std::string_view id) noexcept {",
            "    for (const ModuleManifest* m : kAllManifests) {",
            "        if (m->id == id) return m;",
            "    }",
            "    return nullptr;",
            "}",
            "",
            "[[nodiscard]] constexpr std::span<const std::string_view> find_capability_binding_keys(",
            "    const ModuleManifest& m, std::string_view capability) noexcept {",
            "    for (const auto& spec : m.capability_binding_keys) {",
            "        if (spec.capability == capability) return spec.required_binding_keys;",
            "    }",
            "    return {};",
            "}",
            "",
            "} // namespace manifests",
            "} // namespace ark::runtime",
        ]
    )
    return "\n".join(out) + "\n"


def render_factory_inc(specs: Sequence[ModuleSpec], array_name: str) -> str:
    out: List[str] = [
        "// =============================================================================",
        "// AUTO-GENERATED FROM runtime/**/module.yaml — DO NOT EDIT BY HAND (M9.1)",
        "// Regenerate via: python tools/gen_module_topology.py",
        "// =============================================================================",
        "",
    ]
    for m in specs:
        out.append(f"std::unique_ptr<IRuntimeModule> {m.factory}();")
    out.append("")
    out.append("using GeneratedModuleFactory = std::unique_ptr<IRuntimeModule> (*)();")
    if specs:
        out.append(f"inline constexpr GeneratedModuleFactory {array_name}[] = {{")
        for m in specs:
            out.append(f"    &{m.factory},")
        out.append("};")
    else:
        out.append(f"inline constexpr std::span<const GeneratedModuleFactory> {array_name}{{}};")
    return "\n".join(out) + "\n"


def discover_port_headers(root: pathlib.Path = REPO_ROOT) -> Dict[str, str]:
    """Scan `runtime/**/include/**/*_port.hpp` for canonical `I*Port` declarations."""
    port_headers: Dict[str, str] = {}
    runtime_dir = root / "runtime"
    if not runtime_dir.is_dir():
        return port_headers
    port_decl_re = re.compile(r"\bclass\s+(I[A-Z][A-Za-z0-9_]*Port)\b")
    for p in sorted(runtime_dir.rglob("*_port.hpp")):
        rel = p.relative_to(root).as_posix()
        if "/include/" not in rel:
            continue
        inc = rel.split("/include/", 1)[1]
        txt = p.read_text(encoding="utf-8", errors="ignore")
        if "kPortName" not in txt:
            continue
        for match in port_decl_re.finditer(txt):
            port_headers[match.group(1)] = inc
    return port_headers


def port_field_name(port_name: str) -> str:
    stem = port_name[1:-4]  # strip leading 'I' and trailing 'Port'
    return re.sub(r"(?<=[a-z0-9])([A-Z])", r"_\1", stem).lower()


def module_deps_header_rel(spec: ModuleSpec) -> Optional[str]:
    mod_cpps = [s for s in spec.sources if s.endswith("_module.cpp")]
    if len(mod_cpps) != 1:
        return None
    parent = pathlib.PurePosixPath(mod_cpps[0]).parent
    return f"{parent.as_posix()}/generated/{spec.id}_deps.generated.hpp"


def render_module_deps_hpp(spec: ModuleSpec, port_headers: Dict[str, str]) -> str:
    """Render strongly-typed `<PascalId>Deps` and `<PascalId>ModuleBase` private header."""
    all_ports = sorted(set(spec.requires_ports) | set(spec.optional_ports))
    includes = [
        "ark/core/core_facets.hpp",
        "host/runtime_module.hpp",
        "host/service_locator.hpp",
    ]
    if spec.optional_script_debug:
        includes.append("host/script_debug_port.hpp")
    for port in all_ports:
        hdr = port_headers.get(port)
        if hdr and hdr not in includes:
            includes.append(hdr)

    out: List[str] = [
        "// =============================================================================",
        f"// AUTO-GENERATED FROM {spec.manifest_path} — DO NOT EDIT BY HAND",
        "// Regenerate via: python tools/gen_module_topology.py",
        "// =============================================================================",
        "#pragma once",
        "",
    ]
    for inc in sorted(includes):
        out.append(f'#include "{inc}"')

    out.extend(["", "namespace ark::runtime {", ""])

    deps_struct = f"{spec.pascal_id}Deps"
    base_class = f"{spec.pascal_id}ModuleBase"

    out.append(f"struct {deps_struct} {{")
    has_fields = False
    for port in sorted(spec.requires_ports):
        out.append(f"    {port}* {port_field_name(port)} = nullptr;")
        has_fields = True
    for port in sorted(spec.optional_ports):
        out.append(f"    {port}* {port_field_name(port)} = nullptr;")
        has_fields = True
    if spec.optional_script_debug:
        out.append("    IScriptDebugPort* script_debug = nullptr;")
        has_fields = True
    for facet_key in ALLOWED_CORE_FACETS:
        if facet_key in spec.core_facets:
            cpp_type, field_name, _bundle_member = CORE_FACET_SPECS[facet_key]
            out.append(f"    {cpp_type} {field_name} = nullptr;")
            has_fields = True
    if not has_fields:
        out.append("    // Module declares no service port or core facet dependencies.")
    out.append("};")
    out.append("")
    out.append(f"class {base_class} : public ManifestRuntimeModule {{")
    out.append("public:")
    out.append(f"    {base_class}() : ManifestRuntimeModule(manifests::{spec.cpp_const_name}) {{}}")
    out.append("")
    out.append("    void bind_dependencies(const ServiceLocator& services,")
    out.append("                           const core::CoreFacetBundle& facets) final {")
    out.append("        (void)services;")
    out.append("        (void)facets;")
    for port in sorted(spec.requires_ports):
        out.append(f"        deps_.{port_field_name(port)} = &services.require<{port}>();")
    for port in sorted(spec.optional_ports):
        out.append(f"        deps_.{port_field_name(port)} = services.get<{port}>();")
    if spec.optional_script_debug:
        out.append("        deps_.script_debug = nullptr;")
    for facet_key in ALLOWED_CORE_FACETS:
        if facet_key in spec.core_facets:
            _cpp_type, field_name, bundle_member = CORE_FACET_SPECS[facet_key]
            out.append(f"        deps_.{field_name} = facets.{bundle_member};")
    out.append("    }")
    out.append("")
    if spec.optional_script_debug:
        out.append("    void bind_host_services(const ServiceLocator& services) final {")
        out.append("        deps_.script_debug = services.get<IScriptDebugPort>();")
        out.append("    }")
        out.append("")
    out.append("protected:")
    out.append(f"    [[nodiscard]] const {deps_struct}& deps() const noexcept {{ return deps_; }}")
    out.append("")
    out.append("private:")
    out.append(f"    {deps_struct} deps_{{}};")
    out.append("};")
    out.append("")
    out.append("} // namespace ark::runtime")
    return "\n".join(out) + "\n"


def render_kernel_lua_registrars_hpp(ordered: Sequence[ModuleSpec]) -> str:
    """Render composition-only Lua registrar dispatch table for `ark_lua_projection`.

    Generated strictly inside `runtime/lua_projection/generated/` so kernel modules
    remain 100% Lua-free while eliminating hand-written `mod_id` dispatch branches.
    """
    modules = [m for m in ordered if m.is_runtime_module and m.lua_registrars]
    out: List[str] = [
        "// =============================================================================",
        "// AUTO-GENERATED FROM runtime/**/module.yaml — DO NOT EDIT BY HAND",
        "// Regenerate via: python tools/gen_module_topology.py",
        "// =============================================================================",
        "#pragma once",
        "",
        "#include <array>",
        "#include <span>",
        "#include <string_view>",
        "",
        '#include "script_host/bindings/lua_bindings.hpp"',
        "",
        "namespace ark::runtime::lua_bind::generated {",
        "",
        "using LuaRegistrarFn = void (*)(ILuaBindingRegistrar&);",
        "",
        "struct ModuleLuaRegistrarEntry {",
        "    std::string_view module_id;",
        "    std::span<const LuaRegistrarFn> registrars;",
        "};",
        "",
        f"inline constexpr std::array<LuaRegistrarFn, {len(BASE_LUA_REGISTRARS)}> kBaseLuaRegistrars = {{",
    ]
    for base_name in BASE_LUA_REGISTRARS:
        out.append(f"    &lua_bind::register_{base_name},")
    out.extend(["};", "", "namespace detail {", ""])

    for m in modules:
        fns = ", ".join(f"&lua_bind::register_{stem}" for stem in m.lua_registrars)
        out.append(
            f"inline constexpr std::array<LuaRegistrarFn, {len(m.lua_registrars)}> "
            f"k{m.pascal_id}LuaRegistrars = {{{fns}}};"
        )

    out.extend(["", "} // namespace detail", ""])
    out.append(
        f"inline constexpr std::array<ModuleLuaRegistrarEntry, {len(modules)}> kModuleLuaRegistrars = {{"
    )
    for m in modules:
        out.append(
            f"    ModuleLuaRegistrarEntry{{{_cpp_quote(m.id)}, "
            f"std::span<const LuaRegistrarFn>{{detail::k{m.pascal_id}LuaRegistrars}}}},"
        )
    out.extend(
        [
            "};",
            "",
            "[[nodiscard]] constexpr std::span<const LuaRegistrarFn> find_module_lua_registrars(",
            "    std::string_view module_id) noexcept {",
            "    for (const auto& entry : kModuleLuaRegistrars) {",
            "        if (entry.module_id == module_id) return entry.registrars;",
            "    }",
            "    return {};",
            "}",
            "",
            "inline void register_base_lua_projections(ILuaBindingRegistrar& reg) {",
            "    for (const LuaRegistrarFn fn : kBaseLuaRegistrars) {",
            "        fn(reg);",
            "    }",
            "}",
            "",
            "inline bool register_module_lua_projections(std::string_view module_id, ILuaBindingRegistrar& reg) {",
            "    const auto regs = find_module_lua_registrars(module_id);",
            "    for (const LuaRegistrarFn fn : regs) {",
            "        fn(reg);",
            "    }",
            "    return !regs.empty();",
            "}",
            "",
            "inline void register_all_kernel_lua_projections(ILuaBindingRegistrar& reg) {",
            "    register_base_lua_projections(reg);",
            "    for (const auto& entry : kModuleLuaRegistrars) {",
            "        for (const LuaRegistrarFn fn : entry.registrars) {",
            "            fn(reg);",
            "        }",
            "    }",
            "}",
            "",
            "} // namespace ark::runtime::lua_bind::generated",
        ]
    )
    return "\n".join(out) + "\n"


def render_all_outputs(
    ordered: Sequence[ModuleSpec],
    root: pathlib.Path = REPO_ROOT,
    *,
    strict_port_headers: bool = False,
) -> Dict[str, str]:
    errors: List[str] = []
    startup = _startup_order(ordered, errors)
    if errors:
        raise ValueError("\n".join(errors))
    kernels = [m for m in startup if m.kind == "kernel"]
    pres = [m for m in startup if m.kind == "extension" and m.group == "presentation"]
    play = [m for m in startup if m.kind == "extension" and m.group == "play"]
    outputs = {
        OUT_CMAKE: render_cmake(ordered),
        OUT_HPP: render_manifests_hpp(startup),
        OUT_KERNEL_INC: render_factory_inc(kernels, "kKernelModuleFactories"),
    }
    if pres:
        outputs[OUT_PRES_INC] = render_factory_inc(pres, "kPresentationModuleFactories")
    if play:
        outputs[OUT_PLAY_INC] = render_factory_inc(play, "kPlayModuleFactories")
    if any(m.is_runtime_module and m.lua_registrars for m in ordered):
        outputs[OUT_LUA_REGISTRARS_HPP] = render_kernel_lua_registrars_hpp(startup)

    domains = sorted((m for m in ordered if m.lua_ports), key=lambda m: m.id)
    for index, m in enumerate(domains):
        name = m.id.removeprefix("lua_")
        outputs[f"runtime/lua_projection/generated/{name}_lua_deps.generated.hpp"] = (
            lua_projection_codegen.render_ports(name, index, m.lua_ports)
        )

    port_headers = discover_port_headers(root)
    for m in ordered:
        if not m.is_runtime_module:
            continue
        if strict_port_headers:
            for port in sorted(set(m.requires_ports) | set(m.optional_ports)):
                if port not in port_headers:
                    raise ValueError(
                        f"{m.manifest_path}: could not resolve canonical *_port.hpp header for '{port}'"
                    )
        rel_hdr = module_deps_header_rel(m)
        if rel_hdr:
            outputs[rel_hdr] = render_module_deps_hpp(m, port_headers)
    return outputs


def verify_cpp_manifest_usage(ordered: Sequence[ModuleSpec], root: pathlib.Path = REPO_ROOT) -> List[str]:
    """Verify every built-in `*_module.cpp` inherits its generated `<PascalId>ModuleBase`,
    includes its private `<id>_deps.generated.hpp`, defines zero hand-written manifest or
    `bind_dependencies` overrides, and never touches `ctx.loader`, `ctx.registry`,
    `ModuleRegistry`, or `ark/core/loader.hpp`."""
    errors: List[str] = []
    comment_re = re.compile(r"//[^\n]*|/\*.*?\*/", re.S)

    for m in ordered:
        if not m.is_runtime_module:
            continue
        mod_cpps = [s for s in m.sources if s.endswith("_module.cpp")]
        if len(mod_cpps) != 1:
            errors.append(
                f"{m.manifest_path}: expected exactly 1 '*_module.cpp' source, got {mod_cpps}"
            )
            continue
        rel_cpp = mod_cpps[0]
        txt = (root / rel_cpp).read_text(encoding="utf-8")
        clean = comment_re.sub("", txt)

        expected_inc = f'#include "generated/{m.id}_deps.generated.hpp"'
        if expected_inc not in txt:
            errors.append(
                f"{rel_cpp}: module '{m.id}' must include '{expected_inc}' for strongly-typed Deps injection"
            )
        expected_base = f"public {m.pascal_id}ModuleBase"
        if expected_base not in clean:
            errors.append(
                f"{rel_cpp}: module '{m.id}' must inherit '{expected_base}' (generated typed DI base)"
            )
        for forbidden_fn in (
            "id()",
            "depends_on()",
            "required_services()",
            "required_in_safe_mode()",
            "bind_dependencies(",
            "register_lua(",
        ):
            if re.search(rf"\b{re.escape(forbidden_fn)}[^;{{]*\boverride\b", clean):
                errors.append(
                    f"{rel_cpp}: module '{m.id}' must not hand-override '{forbidden_fn}' "
                    "(sourced from module.yaml or runtime/lua_projection/)"
                )
        for forbidden_tok, reason in (
            (r"\bctx\.loader\b", "forbidden ctx.loader access (declare core_facets in module.yaml)"),
            (r"\bctx\.registry\b", "forbidden ctx.registry access (use deps() or ctx.publish)"),
            (r"\bModuleRegistry\b", "forbidden ModuleRegistry coupling in module unit"),
            (r"(?:->|\.)\s*(?:set_)?flag\s*\(", "private flag access in kernel module (use manifest capabilities)"),
            (r'"ark/core/loader\.hpp"', "forbidden ArkLoader header in module unit (use narrow core facets)"),
            (r'"script_host/', "forbidden script_host/ include in kernel module (use runtime/lua_projection/)"),
            (r"\bLuaScriptHost\b", "forbidden LuaScriptHost reference in kernel module (use TypedEventBus/IScriptDebugPort)"),
            (r"\blua_bind::", "forbidden lua_bind:: reference in kernel module (move to runtime/lua_projection/)"),
        ):
            if re.search(forbidden_tok, clean):
                errors.append(f"{rel_cpp}: module '{m.id}' has {reason}")
        for port in m.provides_ports:
            if f"provide_port<{port}>(" not in clean:
                errors.append(
                    f"{rel_cpp}: module '{m.id}' declares provides_ports '{port}' "
                    f"but does not call provide_port<{port}>(...)"
                )
        if not re.search(rf"\b{re.escape(m.factory)}\s*\(\s*\)", clean):
            errors.append(f"{rel_cpp}: missing factory definition '{m.factory}()'")

    domains = {m.id.removeprefix("lua_"): (m.lua_ports, m.sources) for m in ordered if m.lua_ports}
    if domains:
        errors.extend(lua_projection_codegen.verify_projection_tree(root, domains))
        ids = {m.id for m in ordered if m.lua_ports}
        for m in ordered:
            if m.lua_ports and (ids.intersection(m.build_depends) or "lua_projection" in m.build_depends):
                errors.append(f"{m.id}: Lua domains cannot link other binding targets")
            if m.link_all_kernel_modules and m.id != "kernel":
                errors.append(f"{m.id}: only the final kernel assembly may link all kernel modules")

    return errors


def generate_or_check(root: pathlib.Path = REPO_ROOT, *, check_only: bool = False) -> Tuple[bool, str]:
    ordered, errors = discover_and_validate_manifests(root)
    if errors:
        return False, "\n".join(errors)

    try:
        outputs = render_all_outputs(ordered, root, strict_port_headers=True)
    except ValueError as exc:
        return False, str(exc)

    optional_paths = (OUT_PRES_INC, OUT_PLAY_INC, OUT_LUA_REGISTRARS_HPP)
    stale_deps_headers = [
        p.relative_to(root).as_posix()
        for p in sorted((root / "runtime").rglob("*_deps.generated.hpp"))
        if p.relative_to(root).as_posix() not in outputs
    ]
    if check_only:
        drift: List[str] = []
        for rel_path, expected in outputs.items():
            full = root / rel_path
            if not full.is_file():
                drift.append(f"Missing generated file: {rel_path}")
            else:
                actual = full.read_text(encoding="utf-8").replace("\r\n", "\n")
                if actual != expected:
                    drift.append(
                        f"Out-of-sync generated file: {rel_path} (run `python tools/gen_module_topology.py`)"
                    )
        for stale_rel in (*optional_paths, *stale_deps_headers):
            if stale_rel not in outputs and (root / stale_rel).is_file():
                drift.append(f"Stale generated topology file should be removed: {stale_rel}")
        cpp_errors = verify_cpp_manifest_usage(ordered, root)
        all_errs = drift + cpp_errors
        if all_errs:
            return False, "\n".join(all_errs)
        n_infra = sum(1 for m in ordered if m.kind == "library" and m.layer == "infra")
        n_kernel = sum(1 for m in ordered if m.kind == "kernel")
        n_ext = sum(1 for m in ordered if m.kind == "extension")
        n_comp = sum(1 for m in ordered if m.kind == "library" and m.layer == "composition")
        return (
            True,
            f"Single-source runtime topology in sync: {n_infra} infra + {n_kernel} kernel + "
            f"{n_ext} extension + {n_comp} composition targets "
            f"({len(outputs)} generated artifacts + layer rules + typed ModuleBase bindings verified)",
        )

    changed = 0
    for rel_path, content in outputs.items():
        full = root / rel_path
        if full.is_file() and full.read_text(encoding="utf-8") == content:
            continue
        full.parent.mkdir(parents=True, exist_ok=True)
        full.write_text(content, encoding="utf-8", newline="\n")
        changed += 1
    for stale_rel in (*optional_paths, *stale_deps_headers):
        if stale_rel not in outputs and (root / stale_rel).is_file():
            (root / stale_rel).unlink()

    n_infra = sum(1 for m in ordered if m.kind == "library" and m.layer == "infra")
    n_kernel = sum(1 for m in ordered if m.kind == "kernel")
    n_ext = sum(1 for m in ordered if m.kind == "extension")
    n_comp = sum(1 for m in ordered if m.kind == "library" and m.layer == "composition")
    return (
        True,
        f"Updated {changed}/{len(outputs)} topology files from {n_infra} infra + {n_kernel} kernel + "
        f"{n_ext} extension + {n_comp} composition targets.",
    )


def _run_self_test() -> int:
    known_keys = {"symbol:Test::fn", "rtti:GameScene", "vtable_slot:AppDelegateSlots.ApplicationDidFinishLaunching"}

    def write_case(
        tmp: pathlib.Path,
        manifests: Dict[str, str],
        extra_files: Sequence[str] = (),
        extra_dirs: Sequence[str] = (),
        auto_tier: bool = True,
    ) -> None:
        for d in extra_dirs:
            (tmp / d).mkdir(parents=True, exist_ok=True)
        for f in extra_files:
            p = tmp / f
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text("// stub\n", encoding="utf-8")
        for rel, body in manifests.items():
            p = tmp / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            if auto_tier and "domain_tier:" not in body:
                m_layer = re.search(r"^\s*layer:\s*(\S+)", body, re.M)
                inferred = "composition" if (m_layer and m_layer.group(1) == "composition") else "game_adaptation"
                if m_layer:
                    body = body[: m_layer.end()] + f"\ndomain_tier: {inferred}" + body[m_layer.end() :]
            p.write_text(body, encoding="utf-8")

    # 1. Valid kernel + extension DAG + topological sort + C++ verification
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/alpha/module.yaml": """
schema_version: 1
id: alpha
kind: kernel
layer: kernel
factory: create_alpha_module
required_in_safe_mode: true
includes:
  - runtime/alpha/include
sources:
  - runtime/alpha/alpha_module.cpp
required_binding_keys:
  - rtti:GameScene
provided_capabilities:
  - alpha_cap
""",
                "runtime/beta/module.yaml": """
schema_version: 1
id: beta
kind: kernel
layer: kernel
factory: create_beta_module
required_in_safe_mode: false
includes:
  - runtime/beta/include
sources:
  - runtime/beta/beta_module.cpp
depends:
  - alpha
order_depends: [alpha]
win32_public_links:
  - ws2_32
""",
                "runtime/ext_demo/module.yaml": """
schema_version: 1
id: ext_demo
kind: extension
layer: extension
group: play
factory: create_ext_demo_module
required_in_safe_mode: false
includes:
  - runtime/ext_demo/include
sources:
  - runtime/ext_demo/ext_demo_module.cpp
public_depends:
  - beta
required_binding_keys:
  - symbol:Test::fn
""",
            },
            extra_dirs=["runtime/alpha/include", "runtime/beta/include", "runtime/ext_demo/include"],
            extra_files=[],
        )
        (tmp / "runtime/alpha/alpha_module.cpp").write_text(
            '#include "generated/alpha_deps.generated.hpp"\n'
            "class A final : public AlphaModuleBase {};\n"
            "std::unique_ptr<IRuntimeModule> create_alpha_module() { return {}; }\n",
            encoding="utf-8",
        )
        (tmp / "runtime/beta/beta_module.cpp").write_text(
            '#include "generated/beta_deps.generated.hpp"\n'
            "class B final : public BetaModuleBase {};\n"
            "std::unique_ptr<IRuntimeModule> create_beta_module() { return {}; }\n",
            encoding="utf-8",
        )
        (tmp / "runtime/ext_demo/ext_demo_module.cpp").write_text(
            '#include "generated/ext_demo_deps.generated.hpp"\n'
            "class E final : public ExtDemoModuleBase {};\n"
            "std::unique_ptr<IRuntimeModule> create_ext_demo_module() { return {}; }\n",
            encoding="utf-8",
        )
        ordered, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert not errs, f"Unexpected errors: {errs}"
        assert [m.id for m in ordered] == ["alpha", "beta", "ext_demo"], [m.id for m in ordered]
        cpp_errs = verify_cpp_manifest_usage(ordered, tmp)
        assert not cpp_errs, f"Unexpected C++ errors: {cpp_errs}"
        outs = render_all_outputs(ordered, tmp)
        assert "target_link_libraries(ark_mod_beta PUBLIC ws2_32)" in outs[OUT_CMAKE]
        assert "kAlpha" in outs[OUT_HPP] and "kExtDemo" in outs[OUT_HPP]
        assert "detail::kBetaDeps" in outs[OUT_HPP]
        assert "std::span<const std::string_view>{}" in outs[OUT_HPP]
        assert "class AlphaModuleBase : public ManifestRuntimeModule" in outs["runtime/alpha/generated/alpha_deps.generated.hpp"]

    # 2. Cycle rejection
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/a/module.yaml": """
schema_version: 1
id: a
kind: kernel
layer: kernel
factory: create_a_module
required_in_safe_mode: false
includes: [runtime/a/include]
sources: [runtime/a/a_module.cpp]
depends: [b]
""",
                "runtime/b/module.yaml": """
schema_version: 1
id: b
kind: kernel
layer: kernel
factory: create_b_module
required_in_safe_mode: false
includes: [runtime/b/include]
sources: [runtime/b/b_module.cpp]
depends: [a]
""",
            },
            extra_dirs=["runtime/a/include", "runtime/b/include"],
            extra_files=["runtime/a/a_module.cpp", "runtime/b/b_module.cpp"],
        )
        _, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert any("Cycle detected" in e for e in errs), f"Expected cycle error, got: {errs}"

    # 3. Kernel -> Extension rejection
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/k/module.yaml": """
schema_version: 1
id: k
kind: kernel
layer: kernel
factory: create_k_module
required_in_safe_mode: false
includes: [runtime/k/include]
sources: [runtime/k/k_module.cpp]
depends: [e]
""",
                "runtime/e/module.yaml": """
schema_version: 1
id: e
kind: extension
layer: extension
group: play
factory: create_e_module
required_in_safe_mode: false
includes: [runtime/e/include]
sources: [runtime/e/e_module.cpp]
""",
            },
            extra_dirs=["runtime/k/include", "runtime/e/include"],
            extra_files=["runtime/k/k_module.cpp", "runtime/e/e_module.cpp"],
        )
        _, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert any("cannot depend on extension" in e for e in errs), f"Expected boundary error: {errs}"

    # 4. Unknown binding key + overlapping dep buckets + unknown YAML field rejection
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/base/module.yaml": """
schema_version: 1
id: base
kind: kernel
layer: kernel
factory: create_base_module
required_in_safe_mode: false
includes: [runtime/base/include]
sources: [runtime/base/base_module.cpp]
""",
                "runtime/bad/module.yaml": """
schema_version: 1
id: bad
kind: kernel
layer: kernel
factory: create_bad_module
required_in_safe_mode: false
bogus_key: 123
includes: [runtime/bad/include]
sources: [runtime/bad/bad_module.cpp]
public_depends: [base]
depends: [base]
required_binding_keys:
  - symbol:NonExistent::fn
""",
            },
            extra_dirs=["runtime/base/include", "runtime/bad/include"],
            extra_files=["runtime/base/base_module.cpp", "runtime/bad/bad_module.cpp"],
        )
        _, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert any("unknown field" in e for e in errs), errs
        assert any("listed in both" in e for e in errs), errs
        assert any("not found in baseline profile/facts" in e for e in errs), errs

    # 5. C++ hand-written depends_on() drift rejection
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/a/module.yaml": """
schema_version: 1
id: a
kind: kernel
layer: kernel
factory: create_a_module
required_in_safe_mode: false
includes: [runtime/a/include]
sources: [runtime/a/a_module.cpp]
""",
            },
            extra_dirs=["runtime/a/include"],
        )
        (tmp / "runtime/a/a_module.cpp").write_text(
            '#include "ark/core/loader.hpp"\n'
            "class A final : public IRuntimeModule {\n"
            "  std::vector<std::string_view> depends_on() const override { return {}; }\n"
            "  bool on_init(RuntimeContext& ctx) override {\n"
            "    ctx.publish->set_flag(\"camera\", true);\n"
            "    return ctx.loader != nullptr && ctx.registry != nullptr;\n"
            "  }\n"
            "};\n",
            encoding="utf-8",
        )
        ordered, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert not errs, errs
        cpp_errs = verify_cpp_manifest_usage(ordered, tmp)
        assert any("AModuleBase" in e for e in cpp_errs), cpp_errs
        assert any("depends_on()" in e for e in cpp_errs), cpp_errs
        assert any("ctx.loader" in e for e in cpp_errs), cpp_errs
        assert any("ctx.registry" in e for e in cpp_errs), cpp_errs
        assert any("ArkLoader header" in e for e in cpp_errs), cpp_errs
        assert any("private flag access" in e for e in cpp_errs), cpp_errs

    # 6. Port schema validation: valid provides_ports/requires_ports + rejection of invalid/missing/unordered ports
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/p1/module.yaml": """
schema_version: 1
id: p1
kind: kernel
layer: kernel
factory: create_p1_module
required_in_safe_mode: false
includes: [runtime/p1/include]
sources: [runtime/p1/p1_module.cpp]
provides_ports: [IAlphaPort]
""",
                "runtime/p2/module.yaml": """
schema_version: 1
id: p2
kind: kernel
layer: kernel
factory: create_p2_module
required_in_safe_mode: false
includes: [runtime/p2/include]
sources: [runtime/p2/p2_module.cpp]
depends: [p1]
requires_ports: [IAlphaPort]
provides_ports: [IBetaPort]
""",
            },
            extra_dirs=["runtime/p1/include/p1", "runtime/p2/include/p2"],
        )
        (tmp / "runtime/p1/include/p1/alpha_port.hpp").write_text(
            'class IAlphaPort { public: static constexpr std::string_view kPortName = "IAlphaPort"; };\n',
            encoding="utf-8",
        )
        (tmp / "runtime/p2/include/p2/beta_port.hpp").write_text(
            'class IBetaPort { public: static constexpr std::string_view kPortName = "IBetaPort"; };\n',
            encoding="utf-8",
        )
        (tmp / "runtime/p1/p1_module.cpp").write_text(
            '#include "generated/p1_deps.generated.hpp"\n'
            "class P1 final : public P1ModuleBase { "
            "bool on_init(RuntimeContext& ctx) override { ctx.publish->provide_port<IAlphaPort>(nullptr); return true; } };\n"
            "std::unique_ptr<IRuntimeModule> create_p1_module() { return {}; }\n",
            encoding="utf-8",
        )
        (tmp / "runtime/p2/p2_module.cpp").write_text(
            '#include "generated/p2_deps.generated.hpp"\n'
            "class P2 final : public P2ModuleBase { "
            "bool on_init(RuntimeContext& ctx) override { ctx.publish->provide_port<IBetaPort>(nullptr); return true; } };\n"
            "std::unique_ptr<IRuntimeModule> create_p2_module() { return {}; }\n",
            encoding="utf-8",
        )
        ordered, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert not errs, errs
        cpp_errs = verify_cpp_manifest_usage(ordered, tmp)
        assert not cpp_errs, cpp_errs
        outs = render_all_outputs(ordered, tmp, strict_port_headers=True)
        assert "kP1ProvidesPorts" in outs[OUT_HPP] and "kP2RequiresPorts" in outs[OUT_HPP]
        p2_deps_hdr = outs["runtime/p2/generated/p2_deps.generated.hpp"]
        assert '#include "p1/alpha_port.hpp"' in p2_deps_hdr
        assert "IAlphaPort* alpha = nullptr;" in p2_deps_hdr
        assert "deps_.alpha = &services.require<IAlphaPort>();" in p2_deps_hdr

    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/p1/module.yaml": """
schema_version: 1
id: p1
kind: kernel
layer: kernel
factory: create_p1_module
required_in_safe_mode: false
includes: [runtime/p1/include]
sources: [runtime/p1/p1_module.cpp]
provides_ports: [IDupPort, BadPortName]
""",
                "runtime/p2/module.yaml": """
schema_version: 1
id: p2
kind: kernel
layer: kernel
factory: create_p2_module
required_in_safe_mode: false
includes: [runtime/p2/include]
sources: [runtime/p2/p2_module.cpp]
provides_ports: [IDupPort]
requires_ports: [IGhostPort, IDupPort]
""",
                "runtime/p3/module.yaml": """
schema_version: 1
id: p3
kind: kernel
layer: kernel
factory: create_p3_module
required_in_safe_mode: false
includes: [runtime/p3/include]
sources: [runtime/p3/p3_module.cpp]
requires_ports: [IDupPort]
""",
            },
            extra_dirs=["runtime/p1/include", "runtime/p2/include", "runtime/p3/include"],
            extra_files=["runtime/p1/p1_module.cpp", "runtime/p2/p2_module.cpp", "runtime/p3/p3_module.cpp"],
        )
        _, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert any("invalid port name 'BadPortName'" in e for e in errs), errs
        assert any("already provided" in e for e in errs), errs
        assert any("has no provider module" in e for e in errs), errs
        assert any("not reachable via depends" in e for e in errs), errs

    # 7. Layered library targets (infra -> kernel -> composition) & strict layer-inversion rejection
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/infra_a/module.yaml": """
schema_version: 1
id: infra_a
kind: library
layer: infra
cmake_target: ark_infra_a
includes: [runtime/infra_a/include]
sources: [runtime/infra_a/a.cpp]
""",
                "runtime/infra_b/module.yaml": """
schema_version: 1
id: infra_b
kind: library
layer: infra
cmake_target: ark_infra_b
includes: [runtime/infra_b/include]
sources: [runtime/infra_b/b.cpp]
depends: [infra_a]
extra_links: [ark_mod_k1]
""",
                "runtime/k1/module.yaml": """
schema_version: 1
id: k1
kind: kernel
layer: kernel
factory: create_k1_module
required_in_safe_mode: true
includes: [runtime/k1/include]
sources: [runtime/k1/k1_module.cpp]
extra_links: [ark_infra_a, ark_comp_root]
""",
                "runtime/comp/module.yaml": """
schema_version: 1
id: comp_root
kind: library
layer: composition
cmake_target: ark_comp_root
includes: [runtime/comp/include]
sources: [runtime/comp/root.cpp]
public_depends: [infra_b]
link_all_kernel_modules: true
""",
            },
            extra_dirs=[
                "runtime/infra_a/include",
                "runtime/infra_b/include",
                "runtime/k1/include",
                "runtime/comp/include",
            ],
            extra_files=[
                "runtime/infra_a/a.cpp",
                "runtime/infra_b/b.cpp",
                "runtime/k1/k1_module.cpp",
                "runtime/comp/root.cpp",
            ],
        )
        _, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert any("layer violation: 'infra_b' (layer=infra) cannot link 'ark_mod_k1'" in e for e in errs), errs
        assert any("layer violation: 'k1' (layer=kernel) cannot link 'ark_comp_root'" in e for e in errs), errs

    # Clean valid 3-layer graph emits ark_define_infra_libraries / ark_define_composition_libraries
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/infra_a/module.yaml": """
schema_version: 1
id: infra_a
kind: library
layer: infra
cmake_target: ark_infra_a
includes: [runtime/infra_a/include]
sources: [runtime/infra_a/a.cpp]
""",
                "runtime/k1/module.yaml": """
schema_version: 1
id: k1
kind: kernel
layer: kernel
factory: create_k1_module
required_in_safe_mode: true
includes: [runtime/k1/include]
sources: [runtime/k1/k1_module.cpp]
extra_links: [ark_infra_a]
""",
                "runtime/comp/module.yaml": """
schema_version: 1
id: comp_root
kind: library
layer: composition
cmake_target: ark_comp_root
includes: [runtime/comp/include]
sources: [runtime/comp/root.cpp]
public_depends: [infra_a]
link_all_kernel_modules: true
""",
            },
            extra_dirs=["runtime/infra_a/include", "runtime/k1/include", "runtime/comp/include"],
            extra_files=["runtime/infra_a/a.cpp", "runtime/comp/root.cpp"],
        )
        (tmp / "runtime/k1/k1_module.cpp").write_text(
            '#include "generated/k1_deps.generated.hpp"\n'
            "class K1 final : public K1ModuleBase {};\n"
            "std::unique_ptr<IRuntimeModule> create_k1_module() { return {}; }\n",
            encoding="utf-8",
        )
        ordered, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert not errs, errs
        assert [m.id for m in ordered] == ["infra_a", "k1", "comp_root"], [m.id for m in ordered]
        outs = render_all_outputs(ordered, tmp)
        assert "function(ark_define_infra_libraries)" in outs[OUT_CMAKE]
        assert "ark_add_runtime_library(" in outs[OUT_CMAKE]
        assert "function(ark_define_composition_libraries)" in outs[OUT_CMAKE]
        assert "LINK_ALL_KERNEL_MODULES" in outs[OUT_CMAKE]
        assert "kKernelModuleCount = 1;" in outs[OUT_HPP]

    # 8. Strongly-typed Deps codegen for core_facets, optional_ports, optional_script_host + negative checks
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/f1/module.yaml": """
schema_version: 1
id: f1
kind: kernel
layer: kernel
factory: create_f1_module
required_in_safe_mode: false
includes: [runtime/f1/include]
sources: [runtime/f1/f1_module.cpp]
provides_ports: [IOnePort]
core_facets: [hook, rtti, mod_bus]
optional_script_debug: true
""",
                "runtime/f2/module.yaml": """
schema_version: 1
id: f2
kind: kernel
layer: kernel
factory: create_f2_module
required_in_safe_mode: false
includes: [runtime/f2/include]
sources: [runtime/f2/f2_module.cpp]
depends: [f1]
optional_ports: [IOnePort]
core_facets: [vfs]
""",
            },
            extra_dirs=["runtime/f1/include/f1", "runtime/f2/include"],
            extra_files=["runtime/f1/f1_module.cpp", "runtime/f2/f2_module.cpp"],
        )
        (tmp / "runtime/f1/include/f1/one_port.hpp").write_text(
            'class IOnePort { public: static constexpr std::string_view kPortName = "IOnePort"; };\n',
            encoding="utf-8",
        )
        ordered, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert not errs, errs
        outs = render_all_outputs(ordered, tmp, strict_port_headers=True)
        f1_hdr = outs["runtime/f1/generated/f1_deps.generated.hpp"]
        f2_hdr = outs["runtime/f2/generated/f2_deps.generated.hpp"]
        assert "core::IHookFacet* hook_facet = nullptr;" in f1_hdr
        assert "const core::IRttiFacet* rtti_facet = nullptr;" in f1_hdr
        assert "core::IModBusFacet* mod_bus_facet = nullptr;" in f1_hdr
        assert "IScriptDebugPort* script_debug = nullptr;" in f1_hdr
        early, host = f1_hdr.split("void bind_host_services(const ServiceLocator& services) final")
        assert "services.get<IScriptDebugPort>()" not in early
        assert "deps_.script_debug = services.get<IScriptDebugPort>();" in host
        assert "bind_host_services" not in f2_hdr
        assert "LuaScriptHost" not in f1_hdr
        assert "vfs_facet" not in f1_hdr
        assert "IOnePort* one = nullptr;" in f2_hdr
        assert "deps_.one = services.get<IOnePort>();" in f2_hdr
        assert "core::IVfsFacet* vfs_facet = nullptr;" in f2_hdr
        assert "hook_facet" not in f2_hdr

    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/b1/module.yaml": """
schema_version: 1
id: b1
kind: kernel
layer: kernel
factory: create_b1_module
required_in_safe_mode: false
includes: [runtime/b1/include]
sources: [runtime/b1/b1_module.cpp]
provides_ports: [IBasePort]
""",
                "runtime/b2/module.yaml": """
schema_version: 1
id: b2
kind: kernel
layer: kernel
factory: create_b2_module
required_in_safe_mode: false
includes: [runtime/b2/include]
sources: [runtime/b2/b2_module.cpp]
depends: [b1]
requires_ports: [IBasePort]
optional_ports: [IBasePort, IGhostOptPort]
core_facets: [bogus_facet]
""",
            },
            extra_dirs=["runtime/b1/include", "runtime/b2/include"],
            extra_files=["runtime/b1/b1_module.cpp", "runtime/b2/b2_module.cpp"],
        )
        _, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert any("listed in both 'requires_ports' and 'optional_ports'" in e for e in errs), errs
        assert any("optional_ports entry 'IGhostOptPort' has no provider module" in e for e in errs), errs
        assert any("invalid core_facets entry 'bogus_facet'" in e for e in errs), errs

    # 9. Lua-free kernel enforcement: reject ark_script_host or lua54 links in kernel modules
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/k_lua/module.yaml": """
schema_version: 1
id: k_lua
kind: kernel
layer: kernel
factory: create_k_lua_module
required_in_safe_mode: false
includes: [runtime/k_lua/include]
sources: [runtime/k_lua/k_lua_module.cpp]
extra_links: [ark_script_host]
""",
            },
            extra_dirs=["runtime/k_lua/include"],
            extra_files=["runtime/k_lua/k_lua_module.cpp"],
        )
        _, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert any("cannot link 'ark_script_host'" in e for e in errs), errs

    # 10. Phased boot enforcement: reject boot_phase inversion (Boot-0 depending on Boot-1)
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/p1/module.yaml": """
schema_version: 1
id: p1
kind: kernel
layer: kernel
factory: create_p1_module
required_in_safe_mode: false
boot_phase: 1
includes: [runtime/p1/include]
sources: [runtime/p1/p1_module.cpp]
""",
                "runtime/p0/module.yaml": """
schema_version: 1
id: p0
kind: kernel
layer: kernel
factory: create_p0_module
required_in_safe_mode: true
boot_phase: 0
includes: [runtime/p0/include]
sources: [runtime/p0/p0_module.cpp]
order_depends: [p1]
""",
            },
            extra_dirs=["runtime/p1/include", "runtime/p0/include"],
            extra_files=["runtime/p1/p1_module.cpp", "runtime/p0/p0_module.cpp"],
        )
        _, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert any("boot_phase inversion" in e for e in errs), errs

    # 11. Capability-level binding keys codegen & validation
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/cap_ok/module.yaml": """
schema_version: 1
id: cap_ok
kind: kernel
layer: kernel
factory: create_cap_ok_module
required_in_safe_mode: false
includes: [runtime/cap_ok/include]
sources: [runtime/cap_ok/cap_ok_module.cpp]
required_binding_keys:
  - rtti:GameScene
provided_capabilities:
  - cap_one
  - cap_two
capability_binding_keys:
  cap_one:
    - symbol:Test::fn
""",
            },
            extra_dirs=["runtime/cap_ok/include"],
            extra_files=["runtime/cap_ok/cap_ok_module.cpp"],
        )
        ordered, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert not errs, errs
        outs = render_all_outputs(ordered, tmp)
        assert "kCapOkCapabilityBindings" in outs[OUT_HPP]
        assert "find_capability_binding_keys(" in outs[OUT_HPP]

    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/cap_bad/module.yaml": """
schema_version: 1
id: cap_bad
kind: kernel
layer: kernel
factory: create_cap_bad_module
required_in_safe_mode: false
includes: [runtime/cap_bad/include]
sources: [runtime/cap_bad/cap_bad_module.cpp]
provided_capabilities:
  - cap_one
capability_binding_keys:
  undeclared_cap:
    - symbol:Test::fn
  cap_one:
    - symbol:Ghost::fn
""",
            },
            extra_dirs=["runtime/cap_bad/include"],
            extra_files=["runtime/cap_bad/cap_bad_module.cpp"],
        )
        _, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert any("not declared in provided_capabilities" in e for e in errs), errs
        assert any("capability_binding_keys.cap_one entry 'symbol:Ghost::fn' not found" in e for e in errs), errs

    # 12. Manifest-driven Lua registrars table generation & duplicate/collision rejection
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/m_base/module.yaml": """
schema_version: 1
id: m_base
kind: kernel
layer: kernel
factory: create_m_base_module
required_in_safe_mode: true
includes: [runtime/m_base/include]
sources: [runtime/m_base/m_base_module.cpp]
lua_registrars:
  - alpha_first
  - alpha_second
""",
                "runtime/m_dep/module.yaml": """
schema_version: 1
id: m_dep
kind: kernel
layer: kernel
factory: create_m_dep_module
required_in_safe_mode: false
includes: [runtime/m_dep/include]
sources: [runtime/m_dep/m_dep_module.cpp]
depends: [m_base]
lua_registrars:
  - beta_only
""",
            },
            extra_dirs=["runtime/m_base/include", "runtime/m_dep/include"],
            extra_files=["runtime/m_base/m_base_module.cpp", "runtime/m_dep/m_dep_module.cpp"],
        )
        ordered, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert not errs, errs
        outs = render_all_outputs(ordered, tmp)
        assert OUT_LUA_REGISTRARS_HPP in outs
        reg_hpp = outs[OUT_LUA_REGISTRARS_HPP]
        assert "&lua_bind::register_alpha_first, &lua_bind::register_alpha_second" in reg_hpp
        assert reg_hpp.index('"m_base"') < reg_hpp.index('"m_dep"')
        assert "register_alpha_first" not in outs[OUT_HPP]

    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/dup1/module.yaml": """
schema_version: 1
id: dup1
kind: kernel
layer: kernel
factory: create_dup1_module
required_in_safe_mode: false
includes: [runtime/dup1/include]
sources: [runtime/dup1/dup1_module.cpp]
lua_registrars:
  - shared_ns
  - root
""",
                "runtime/dup2/module.yaml": """
schema_version: 1
id: dup2
kind: kernel
layer: kernel
factory: create_dup2_module
required_in_safe_mode: false
includes: [runtime/dup2/include]
sources: [runtime/dup2/dup2_module.cpp]
lua_registrars:
  - shared_ns
  - BadCamel
""",
            },
            extra_dirs=["runtime/dup1/include", "runtime/dup2/include"],
            extra_files=["runtime/dup1/dup1_module.cpp", "runtime/dup2/dup2_module.cpp"],
        )
        _, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert any("collides with base registrar" in e for e in errs), errs
        assert any("duplicate lua_registrars entry 'shared_ns'" in e for e in errs), errs
        assert any("invalid lua_registrars entry 'BadCamel'" in e for e in errs), errs

    # 13. ADR-R3: domain_tier requirement & mechanism-tier bindings isolation
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/mech_bad/module.yaml": """
schema_version: 1
id: mech_bad
kind: kernel
layer: kernel
domain_tier: mechanism
factory: create_mech_bad_module
required_in_safe_mode: true
includes: [runtime/mech_bad/include]
sources: [runtime/mech_bad/mech_bad_module.cpp]
extra_links: [ark_arcaea_bindings]
required_binding_keys: [rtti:GameScene]
""",
                "runtime/missing_tier/module.yaml": """
schema_version: 1
id: missing_tier
kind: kernel
layer: kernel
factory: create_missing_tier_module
required_in_safe_mode: false
includes: [runtime/missing_tier/include]
sources: [runtime/missing_tier/missing_tier_module.cpp]
""",
            },
            extra_dirs=["runtime/mech_bad/include", "runtime/missing_tier/include"],
            extra_files=["runtime/missing_tier/missing_tier_module.cpp"],
            auto_tier=False,
        )
        (tmp / "runtime/mech_bad/mech_bad_module.cpp").write_text(
            '#include "game/targets.hpp"\n', encoding="utf-8"
        )
        _, errs = discover_and_validate_manifests(tmp, known_binding_keys=known_keys)
        assert any("cannot link 'ark_arcaea_bindings'" in e for e in errs), errs
        assert any("cannot declare binding keys" in e for e in errs), errs
        assert any("leaks bindings header" in e for e in errs), errs
        assert any("'domain_tier' must be one of" in e for e in errs), errs

    def graph_case(tmp: pathlib.Path, declarations: Dict[str, str]) -> Tuple[List[ModuleSpec], List[str]]:
        write_case(
            tmp,
            {
                f"runtime/{mid}/module.yaml": f"""
schema_version: 1
id: {mid}
kind: kernel
layer: kernel
factory: create_{mid}_module
required_in_safe_mode: false
includes: [runtime/{mid}/include]
sources: [runtime/{mid}/{mid}_module.cpp]
{declaration}
"""
                for mid, declaration in declarations.items()
            },
            extra_dirs=[f"runtime/{mid}/include" for mid in declarations],
            extra_files=[f"runtime/{mid}/{mid}_module.cpp" for mid in declarations],
        )
        return discover_and_validate_manifests(tmp, known_binding_keys=known_keys)

    # 14. A link can point opposite to a startup constraint. Boot phase applies
    # only to the latter. An order-only edge must emit no CMake link.
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        ordered, errs = graph_case(tmp, {"early": "depends: [late]", "late": "boot_phase: 1\norder_depends: [early]"})
        assert not errs, errs
        outs = render_all_outputs(ordered, tmp)
        assert [m.id for m in ordered] == ["late", "early"]
        assert outs[OUT_KERNEL_INC].index("&create_early_module") < outs[OUT_KERNEL_INC].index("&create_late_module")
        assert "ORDER_DEPENDS" not in outs[OUT_CMAKE] and "DEPENDS early" not in outs[OUT_CMAKE]
        assert "kLateDeps" in outs[OUT_HPP] and "kEarlyDeps" not in outs[OUT_HPP]

    # 15. Optional provider cycles are still use-after-shutdown risks.
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        header = tmp / "runtime/provider/include/test_port.hpp"
        header.parent.mkdir(parents=True)
        header.write_text('class ITestPort { static constexpr auto kPortName = "ITestPort"; };', encoding="utf-8")
        _, errs = graph_case(tmp, {
            "consumer": "depends: [provider]\noptional_ports: [ITestPort]",
            "provider": "provides_ports: [ITestPort]\norder_depends: [consumer]",
        })
        assert len(errs) == 1 and "startup graph: consumer -> provider -> consumer" in errs[0], errs

    # 16. Raw link target aliases must not bypass the generic C bridge boundary.
    with tempfile.TemporaryDirectory() as td:
        _, errs = graph_case(pathlib.Path(td), {
            "c_abi_bridge": "extra_links: [ark_mod_domain]",
            "domain": "",
        })
        assert len(errs) == 1 and "zero domain dependencies" in errs[0], errs

    # 17. A private implementation header still belongs to the infra target.
    # Check real consumers, ownership, visibility and idempotent generation.
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                f"runtime/{mid}/module.yaml": f"""
schema_version: 1
id: {mid}
kind: library
layer: infra
cmake_target: ark_{mid}
includes: [runtime/{mid}/include]
sources: [runtime/{mid}/main.cpp]
"""
                for mid in ("host_base", "client")
            },
            extra_dirs=["runtime/client/include", "runtime/client/private/include"],
            extra_files=["runtime/host_base/main.cpp", "runtime/host_base/include/contract.hpp"],
        )
        client = tmp / "runtime/client"
        (client / "main.cpp").write_text('#include "internal.hpp"\n', encoding="utf-8")
        with (client / "module.yaml").open("a", encoding="utf-8") as manifest:
            manifest.write("private_includes: [runtime/client/private/include]\n")
        (client / "private/include/internal.hpp").write_text('#include "contract.hpp"\n', encoding="utf-8")
        _, errs = discover_and_validate_manifests(tmp)
        assert len(errs) == 1 and "direct build dependency on 'host_base'" in errs[0], errs
        with (client / "module.yaml").open("a", encoding="utf-8") as manifest:
            manifest.write("depends: [host_base]\n")
        ok, message = generate_or_check(tmp)
        assert ok, message
        before = (tmp / OUT_CMAKE).stat().st_mtime_ns
        ok, message = generate_or_check(tmp)
        assert ok and (tmp / OUT_CMAKE).stat().st_mtime_ns == before, message
        assert "PRIVATE_INCLUDES runtime/client/private/include" in (tmp / OUT_CMAKE).read_text(encoding="utf-8")
        (client / "include/export.hpp").write_text('#include "internal.hpp"\n', encoding="utf-8")
        (client / "main.cpp").write_text("// no consumer\n", encoding="utf-8")
        (tmp / "runtime/host_base/main.cpp").write_text('#include "internal.hpp"\n', encoding="utf-8")
        _, errs = discover_and_validate_manifests(tmp)
        assert sum("private header 'internal.hpp' is not visible" in e for e in errs) == 2, errs
        assert any("unused private include root" in e for e in errs), errs
        assert any("unused private header" in e for e in errs), errs
        with (tmp / "runtime/host_base/module.yaml").open("a", encoding="utf-8") as manifest:
            manifest.write("private_includes: [runtime/client/private/include]\n")
        _, errs = discover_and_validate_manifests(tmp)
        assert any("private include root must be owned by this manifest" in e for e in errs), errs

    # 18. Lua targets derive private header roots from their manifest, including
    # the dependencies of helpers that are actually included by each target.
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        write_case(
            tmp,
            {
                "runtime/adapter/module.yaml": """
schema_version: 1
id: lua_projection
kind: library
layer: composition
cmake_target: ark_lua_projection
includes: [runtime/adapter/include]
sources: [runtime/adapter/main.cpp]
public_depends: [script_host]
lua_domains:
  example:
    ports: [Example]
""",
                "runtime/script_host/module.yaml": """
schema_version: 1
id: script_host
kind: library
layer: infra
cmake_target: ark_script_host
includes: [runtime/script_host/include]
sources: [runtime/script_host/main.cpp]
""",
            },
            extra_files=["runtime/adapter/main.cpp", "runtime/adapter/include/helper.hpp",
                         "runtime/script_host/main.cpp", "runtime/script_host/include/environment.hpp"],
        )
        ordered, errs = discover_and_validate_manifests(tmp, check_paths=False)
        assert not errs, errs
        domain = next(m for m in ordered if m.id == "lua_example")
        assert not domain.includes and domain.private_includes == ("runtime/adapter/include",)
        assert "PRIVATE_INCLUDES runtime/adapter/include" in render_cmake(ordered)
        source = tmp / domain.sources[0]
        source.parent.mkdir(parents=True)
        source.write_text('#include "helper.hpp"\n', encoding="utf-8")
        (tmp / "runtime/adapter/include/helper.hpp").write_text('#include "environment.hpp"\n', encoding="utf-8")
        _check_module_includes(tmp, ordered, errs)
        assert not errs, errs

    # 19. An order edge cannot authorize an include. Private links cannot leak
    # through public headers. A direct, correctly scoped link resolves both.
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        declarations = {"provider": "", "consumer": "order_depends: [provider]"}
        graph_case(tmp, declarations)
        (tmp / "runtime/provider/include/value.hpp").write_text("#pragma once\n", encoding="utf-8")
        (tmp / "runtime/consumer/include/export.hpp").write_text('#include "value.hpp"\n', encoding="utf-8")
        for extra in ("", "\ndepends: [provider]"):
            _, errs = graph_case(tmp, {**declarations, "consumer": declarations["consumer"] + extra})
            assert len(errs) == 1 and "direct public build dependency" in errs[0], errs
        _, errs = graph_case(tmp, {**declarations, "consumer": "public_depends: [provider]"})
        assert not errs, errs

    # Lua ports must be installed, consumed by the owning target and never
    # resolved again by executing Lua. Include generated IDL in this check.
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        folder = tmp / "runtime/lua_projection"
        (folder / "generated").mkdir(parents=True)
        source = folder / "sample_lua_bind.cpp"
        source.write_text('#include "generated/sample_lua_deps.generated.hpp"\nbind_sample_ports(reg);')
        wrapped = folder / "generated/idl_sample_lua_bind.generated.hpp"
        sample = {"sample": (("IAudioPort",), (source.relative_to(tmp).as_posix(),))}
        for code, expected in (
            ("sample_ports(host).audio;", ""),
            ("sample_ports(host).storage;", "undeclared Lua ports"),
            ("other_ports(host).audio;", "foreign Lua projections"),
            ("sample_ports(host).audio; host->service<IAudioPort>();", "cannot resolve services"),
            ("// sample_ports(host).audio;", "unused Lua ports"),
        ):
            wrapped.write_text(code)
            errs = lua_projection_codegen.verify_projection_tree(tmp, sample)
            assert (any(expected in e for e in errs) if expected else not errs), errs
    try:
        lua_projection_codegen.expand_domains(
            {"id": "lua_projection", "lua_domains": {"test": {}}, "link_all_kernel_modules": True}
        )
    except ValueError as exc:
        assert "must not link all" in str(exc)
    else:
        raise AssertionError("Lua aggregate kernel link accepted")

    print("[PASS] gen_module_topology.py --self-test: 21/21 validator & codegen cases passed")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="ArkModLoader single-source module.yaml topology tool")
    parser.add_argument("--check", action="store_true", help="Verify generated files & C++ modules are in sync")
    parser.add_argument("--self-test", action="store_true", help="Run built-in unit self-tests")
    args = parser.parse_args(argv)

    if args.self_test:
        return _run_self_test()

    ok_flag, msg = generate_or_check(REPO_ROOT, check_only=args.check)
    if not ok_flag:
        sys.stderr.write(f"[FAIL] {msg}\n")
        return 1
    print(f"[PASS] {msg}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
