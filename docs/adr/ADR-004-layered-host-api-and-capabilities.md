# ADR-004: Layered Host API & Extensible Capability IDs

- **Status**: **Evolved by [`ADR-005`](ADR-005-c-abi-v2-convergence-and-cpp-sdk.md) (`M11.4`)** *(The layered ModBus host service architecture and extensible string capability IDs introduced here are retained and expanded to 6 tables in C-ABI `v2.0`, while the legacy 71-method `ArkHostAPI` v1.2 compatibility shims have been retired by `ADR-005`.)*
- **Date**: 2026-11-26
- **Related**: [`Dev.md`](../../Dev.md), [`ADR-002`](ADR-002-c-abi-v1-stability.md), [`ADR-003`](ADR-003-lua-api-stability-policy.md), [`sdk/idl/manifest.yaml`](../../sdk/idl/manifest.yaml), [`sdk/c_api/ark_api.h`](../../sdk/c_api/ark_api.h), [`sdk/c_api/ark_host_hook_api.h`](../../sdk/c_api/ark_host_hook_api.h), [`sdk/c_api/ark_host_binding_api.h`](../../sdk/c_api/ark_host_binding_api.h), [`sdk/c_api/ark_host_lua_bridge_api.h`](../../sdk/c_api/ark_host_lua_bridge_api.h), [`sdk/c_api/ark_capabilities_api.h`](../../sdk/c_api/ark_capabilities_api.h), [`tools/check_c_abi.py`](../../tools/check_c_abi.py)

## 1. Context

Under [`ADR-002`](ADR-002-c-abi-v1-stability.md), `ArkHostAPI` was frozen at `v1.0` (`0x00010000`) and evolved append-only through `v1.1` (Native-to-Lua bridge) and `v1.2` (extended Lua bridge, RTTI queries, code patching, scoped VFS, binding profile queries). By the end of Phase 9, `ArkHostAPI` reached **71 function pointers** (`sizeof == 576` bytes on 64-bit) mixing four distinct concerns in one flat table:

1. **Core host primitives**: mod identity, logging, sandbox/network/safe-mode status, paths, build ID, and ModBus discovery/events.
2. **Low-level native hooking & RTTI**: image/module base queries, RTTI class resolution, pristine byte reads, VTable/inline hooks.
3. **Runtime binding & patch queries**: verified profile probing, symbol/slot/offset lookups, and key-addressed code patches.
4. **Native-to-Lua marshalling bridge**: namespace/scene-role/hook-payload registration, Lua table handles, and retained Lua callbacks.

At the same time, `ArkCapabilityFlags` is a fixed `uint32_t` bitmask with **15 of 32 bits** already consumed — leaving no long-term headroom for new built-in capabilities or extension-defined capabilities without exhausting the bitmask or breaking ABI compatibility.

## 2. Decision

### 2.1 Permanent Hard-Freeze of `ArkHostAPI` at `v1.2` (`0x00010002`, 71 Methods)

1. **`ArkHostAPI` MUST NOT append any new function pointers within `v1.x`**.
   - All 71 existing slots in `ArkHostAPI` remain 100% functional and ABI-compatible for the entire `v1.x` lifecycle (`ADR-002`).
   - Core primitives (`log`, `get_mod_id`, `get_mod_data_dir`, `get_sandbox_mode`, `get_network_mode`, `get_mods_root_dir`, `get_cache_dir`, `get_game_build_id`, `is_safe_mode`, `export_mod_api`, `import_mod_api`, `unexport_mod_api`, `publish_mod_event`, `subscribe_mod_event`, `unsubscribe_mod_event`, `publish_binary_event`, `subscribe_binary_event`, `unsubscribe_binary_event`) form the permanent bootstrap nucleus.
   - Higher-level slots already present on `ArkHostAPI` v1.0–v1.2 act as permanent compatibility shims forwarding to the same underlying host implementations exposed on the layered ModBus tables below.
2. **Mechanical Enforcement**:
   - `sdk/idl/manifest.yaml` declares `host_api_frozen: true` and `host_api_max_methods: 71`.
   - `tools/sdk_idl.py` and `tools/check_c_abi.py` reject any PR that adds a 72nd method to `ArkHostAPI` — even with a minor version bump.

### 2.2 Layered Host ModBus Service Tables (`import_mod_api`)

All non-bootstrap and all **future** host capabilities are published as independent, versioned C11 ModBus service tables under the `"ark"` namespace during `ArkLoader` startup and discovered via `host->import_mod_api("ark", "<service>", ...)`:

| ModBus Service | C Header | C Struct | Version | Scope |
| :--- | :--- | :--- | :---: | :--- |
| **`ark:hook`** | [`ark_host_hook_api.h`](../../sdk/c_api/ark_host_hook_api.h) | `ArkHostHookAPI` | `v1.0` | Module/image bases, RTTI discovery/inheritance, pristine byte reads, VTable/inline hooking & capability availability |
| **`ark:binding`** | [`ark_host_binding_api.h`](../../sdk/c_api/ark_host_binding_api.h) | `ArkHostBindingAPI` | `v1.0` | Verified binding profile queries (`symbol`, `vtable_slot`, `struct_offset`) and key-addressed profile `code_patches` (`has`/`apply`/`restore`) |
| **`ark:lua_bridge`** | [`ark_host_lua_bridge_api.h`](../../sdk/c_api/ark_host_lua_bridge_api.h) | `ArkHostLuaBridgeAPI` | `v1.0` | Native-to-Lua namespace/scene-role/hook-payload registration, `ArkValue` table handles, and retained callback invocation |
| **`ark:capabilities`** | [`ark_capabilities_api.h`](../../sdk/c_api/ark_capabilities_api.h) | `ArkCapabilitiesAPI` | `v1.0` | Extensible string capability ID queries, enumeration, canonicalization, and 32-bit `ArkCapabilityFlags` compatibility projection |

Domain modules continue to publish their own ModBus tables (`ark:gameplay`, `ark:geometry`, `ark:ui_tree`, `ark:chart_pipeline`, etc.) from their owning runtime modules (`M10.2`), keeping `c_abi_bridge` at zero domain dependencies.

### 2.3 Extensible String Capability IDs + 32-Bit Compatibility Projection

1. **Canonical Built-in Capability IDs (`ark.cap.<name>`)**:
   - Every legacy bit in `ArkCapabilityFlags` maps 1:1 to a canonical string ID defined in `sdk/c_api/ark_capabilities_api.h` (e.g., `ARK_CAP_VFS_OVERLAY` ↔ `"ark.cap.vfs_overlay"`, `ARK_CAP_NATIVE_HOOK` ↔ `"ark.cap.native_hook"`).
   - New built-in capabilities beyond the 15 legacy flags use `ark.cap.<snake_name>` without allocating new bits in `ArkCapabilityFlags`.
2. **Namespaced Third-Party / Extension Capability IDs**:
   - Extensions and third-party ecosystems may define custom capability IDs in either `<namespace>.cap.<snake_name>` or `<mod_id>:<snake_name>` form (where `<namespace>`/`<mod_id>` is not the reserved `"ark"` prefix).
   - Unknown bare identifiers (e.g. `"unknown_perm"`) and undeclared `"ark.cap.*"` IDs remain strictly rejected in Manifest v2/v3 so manifest typos fail closed.
3. **Manifest & Runtime Propagation**:
   - `ModManifest` carries both `uint32_t capabilities` (32-bit compatibility projection) and `std::vector<std::string> capability_ids` (full canonical set).
   - `mod.json` accepts legacy short names (`"vfs_overlay"`), canonical built-in IDs (`"ark.cap.vfs_overlay"`), and (in Manifest v3 or via `"capability_ids"`) valid namespaced extensible capability IDs.
   - `ArkLoader` binds both the 32-bit projection and the full canonical capability ID set onto every host-issued `ArkModContext*`, queryable via `ark:capabilities`.
   - `HotReloadManager` propagates `effective_capability_ids()` to `IScriptEngine` / `LuaScriptHost` alongside the legacy bitmask.

## 3. Consequences

- **No C-ABI `v2.0` break required**: All existing native extensions and third-party C-ABI `v1.0`–`v1.2` plugins continue working unmodified.
- **Bounded bootstrap surface**: Newcomers inspect a clear 4-table layered host architecture instead of a growing 70+ pointer monolith.
- **Unbounded capability taxonomy**: Future host features and extension-provided capabilities never collide with or exhaust the 32-bit `ArkCapabilityFlags` bitmask.
