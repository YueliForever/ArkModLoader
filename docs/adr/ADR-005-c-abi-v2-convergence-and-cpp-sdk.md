# ADR-005: C-ABI v2.0 Breaking Convergence & Header-Only C++ SDK (`ark_sdk_cpp`)

- **Status**: **Accepted & Enforced (`M11.4`) — Supersedes `ADR-002` v1.x Freeze & `ADR-004` v1.2 Shim Retention**
- **Date**: 2026-11-27
- **Related**: [`Dev.md`](../../Dev.md), [`docs/archive/phase11_architecture_plan.md`](../archive/phase11_architecture_plan.md), [`ADR-002`](ADR-002-c-abi-v1-stability.md), [`ADR-004`](ADR-004-layered-host-api-and-capabilities.md), [`sdk/idl/manifest.yaml`](../../sdk/idl/manifest.yaml), [`sdk/c_api/ark_api.h`](../../sdk/c_api/ark_api.h), [`sdk/c_api/ark_host_vfs_api.h`](../../sdk/c_api/ark_host_vfs_api.h), [`sdk/c_api/ark_host_lifecycle_api.h`](../../sdk/c_api/ark_host_lifecycle_api.h), [`sdk/c_api/ark_host_hook_api.h`](../../sdk/c_api/ark_host_hook_api.h), [`sdk/c_api/ark_host_binding_api.h`](../../sdk/c_api/ark_host_binding_api.h), [`sdk/c_api/ark_host_lua_bridge_api.h`](../../sdk/c_api/ark_host_lua_bridge_api.h), [`sdk/c_api/ark_capabilities_api.h`](../../sdk/c_api/ark_capabilities_api.h), [`sdk/c_api/abi_v2.0.lock.json`](../../sdk/c_api/abi_v2.0.lock.json), [`sdk/cpp/ark_sdk.hpp`](../../sdk/cpp/ark_sdk.hpp)

## 1. Context

During Phase 8–10, `ArkHostAPI` was frozen at `v1.0` (`ADR-002`) and expanded append-only to `v1.2` (71 methods / `sizeof == 576` bytes on 64-bit). In `M10.7` (`ADR-004`), four layered ModBus service tables (`ark:hook`, `ark:binding`, `ark:lua_bridge`, `ark:capabilities`) were introduced to halt further growth of `ArkHostAPI`, while keeping all 71 legacy v1.2 slots alive as permanent forwarding shims.

Phase 11 architecture verification confirmed that no external third-party native plugin ecosystem exists yet — the sole consumers of `ArkHostAPI` are the 6 first-party standalone extensions and the example plugin in this repository. Retaining 53 overlapping compatibility shims (plus the deprecated raw-opcode `replace_code_words` slot) before opening the ecosystem would permanently cement dual-track maintenance cost across `HostApiExporter`, IDL codegen, and tests.

Accordingly, the project authorized a single pre-ecosystem breaking convergence window to **C-ABI v2.0 (`0x00020000`)** alongside a zero-dependency header-only C++20 SDK (`sdk/cpp/ark_sdk.hpp` / CMake `ark_sdk_cpp`).

## 2. Decision

### 2.1 Minimal Bootstrap `ArkHostAPI` v2.0 (`0x00020000`, 18 Methods, 152 Bytes)

`ArkHostAPI` is trimmed to the **18-method permanent bootstrap nucleus** (`sizeof(ArkHostAPI) == 152` on 64-bit) and hard-frozen at `v2.0`:

- **Identity & Diagnostics (9)**: `log`, `get_mod_id`, `get_mod_data_dir`, `get_sandbox_mode`, `get_network_mode`, `get_mods_root_dir`, `get_cache_dir`, `get_game_build_id`, `is_safe_mode`.
- **ModBus Service Discovery & Export (3)**: `export_mod_api`, `import_mod_api`, `unexport_mod_api`.
- **ModBus JSON & Binary Events (6)**: `publish_mod_event`, `subscribe_mod_event`, `unsubscribe_mod_event`, `publish_binary_event`, `subscribe_binary_event`, `unsubscribe_binary_event`.

All 53 non-bootstrap slots are removed from `ArkHostAPI`:
- Raw-address code patching (`replace_code_words` and `ArkCodeWordChange`) is **permanently deleted** from the public C-ABI; profile-driven key-addressed patches on `ark:binding` (`has_code_patch` / `apply_code_patch` / `restore_code_patch`) are the sole native patching contract.
- Legacy 32-bit capability queries (`get_mod_capabilities`, `has_mod_capability`) are consolidated onto `ark:capabilities`.
- Native hooking/RTTI, binding queries, and Native-to-Lua bridge slots are served exclusively through their respective layered ModBus tables.
- VFS and engine lifecycle slots are moved onto two new layered ModBus tables (`ark:vfs` and `ark:lifecycle`).

### 2.2 Complete 6-Table Layered Host ModBus Architecture

Every non-bootstrap host capability is published under the reserved `"ark"` namespace during `ArkLoader` construction (`HostApiExporter::export_layered_tables`) and discovered via `host->import_mod_api("ark", "<service>", ...)`:

| ModBus Service | C Header | C Struct | Version | Methods | Scope |
| :--- | :--- | :--- | :---: | ---: | :--- |
| **`ark:vfs`** | [`ark_host_vfs_api.h`](../../sdk/c_api/ark_host_vfs_api.h) | `ArkHostVfsAPI` | `v1.0` | 5 | Mod & sub-owner scoped VFS file/directory overlay mounting and unmounting |
| **`ark:lifecycle`** | [`ark_host_lifecycle_api.h`](../../sdk/c_api/ark_host_lifecycle_api.h) | `ArkHostLifecycleAPI` | `v1.0` | 7 | Scene enter/exit & frame-tick subscriptions (projected from `TypedEventBus`) and generation-checked `ArkSceneHandle` validity |
| **`ark:hook`** | [`ark_host_hook_api.h`](../../sdk/c_api/ark_host_hook_api.h) | `ArkHostHookAPI` | `v1.0` | 15 | Module/image bases, RTTI discovery/inheritance, pristine byte reads, VTable & verified inline hooks, capability probes |
| **`ark:binding`** | [`ark_host_binding_api.h`](../../sdk/c_api/ark_host_binding_api.h) | `ArkHostBindingAPI` | `v1.0` | 7 | Verified binding profile probing (`symbol`, `vtable_slot`, `struct_offset`) and key-addressed profile `code_patches` |
| **`ark:lua_bridge`** | [`ark_host_lua_bridge_api.h`](../../sdk/c_api/ark_host_lua_bridge_api.h) | `ArkHostLuaBridgeAPI` | `v1.0` | 19 | Native-to-Lua namespaces, scene roles, hook payloads, `ArkValue` table handles, and retained callback invocation |
| **`ark:capabilities`** | [`ark_capabilities_api.h`](../../sdk/c_api/ark_capabilities_api.h) | `ArkCapabilitiesAPI` | `v1.0` | 8 | Extensible string capability IDs, enumeration, canonicalization, and 32-bit compatibility projection |

### 2.3 Strict v2.0 Compatibility Enforcement

1. **Major Version Bump & Lua API Decoupling**: `ARK_API_VERSION_MAJOR = 2u`, `ARK_API_VERSION_MINOR = 0u`, `ARK_API_VERSION_PACKED = 0x00020000u`. Existing `ModManifest::is_abi_compatible` rejects any v1.x native binary or manifest (`abi_min < 2.0`) deterministically during pre-flight and load handshake. Lua/Loader API SemVer (`ModManifest::current_loader_api_version()`, `loader_api: "^1.0.0"` / `"^1.2.0"`, governed by `ADR-003`) remains strictly decoupled at `1.2.0` so all existing Lua mods stay 100% backward-compatible.
2. **Mechanical Lock & AST Guards**:
   - `sdk/idl/manifest.yaml` sets `c_abi_version: "2.0"`, `c_abi_frozen: true`, `host_api_frozen: true`, and `host_api_max_methods: 18`.
   - `sdk/c_api/abi_v2.0.lock.json` replaces `abi_v1.0.lock.json` as the authoritative freeze snapshot verified by `tools/check_c_abi.py`.
   - `sdk/c_api/ark_abi_assertions.h` and `core/src/c_abi_verify.c` enforce exact C11/C++20 sizes and field offsets for `ArkHostAPI` v2.0 and all 22 versioned API tables.
   - `tools/audit_runtime_ast.py` enforces exact 20-field layout (`api_version` + `struct_size` + 18 methods) on `ArkHostAPI` via Clang AST.
3. **Future Evolution Policy**: All future `v2.x` changes follow strict append-only rules on individual layered or domain ModBus tables with monotonic minor version bumps; `ArkHostAPI` itself remains hard-frozen at 18 methods.

### 2.4 Header-Only C++20 SDK (`sdk/cpp/ark_sdk.hpp` / `ark_sdk_cpp`)

To eliminate duplicated ModBus discovery, manual subscription cleanup, hook handle plumbing, and `ArkValue` boilerplate across first-party and third-party native extensions while preserving 100% C-ABI isolation:

- Publish zero-dependency header-only [`sdk/cpp/ark_sdk.hpp`](../../sdk/cpp/ark_sdk.hpp) exposed via CMake `INTERFACE` target `ark_sdk_cpp` (includes strictly `sdk/cpp/` and `sdk/c_api/` only; zero `core/`, `runtime/`, `bindings/`, or `lua.h` dependencies).
- Provide:
  - `ark::sdk::HostClient`: binds `(ctx, host)`, verifies v2.0 ABI, caches all 6 layered host tables (`vfs()`, `lifecycle()`, `hook()`, `binding()`, `lua()`, `capabilities()`), and offers type-safe `import_api<Table>(mod_id, name, min_ver)`.
  - Move-only RAII scopes: `ScopedModApiExport`, `ScopedSceneEnterSub`, `ScopedSceneExitSub`, `ScopedFrameTickSub`, `ScopedModEventSub`, `ScopedBinaryEventSub` (with typed `subscribe_typed<Event, Tag>`), `ScopedNativeHook` (with typed `next<Fn>()` chaining), `ScopedCodePatch`, `ScopedVfsMount`, `ScopedLuaCallback`, `ScopedLuaNamespace`, `ScopedLuaSceneRole`, `ScopedLuaHookPayload`, and `SubscriptionBag`.
  - `ark::sdk::val` `ArkValue` constructors and `ark::sdk::LuaCallView` marshalling helpers.
- Upgrade `tools/sdk_extension_codegen.py` so generated extension Lua bridges (`extensions/*/generated/idl_*_lua_bridge.generated.hpp`) target `const ArkHostLuaBridgeAPI*` directly with zero `ArkHostAPI` bridge shims.

## 3. Consequences

- **74.6% smaller core bootstrap table**: `ArkHostAPI` drops from 71 methods (576 B) to 18 methods (152 B), eliminating all dual-track forwarding shims and raw-opcode patching.
- **Single source of truth per host concern**: Every host capability has exactly one C-ABI entry point and one ModBus table.
- **Lower marginal cost for native extensions**: All 6 first-party standalone extensions (`live_art`, `world`, `partners`, `story`, `modes`, `replay`) and `examples/native_tilted_lanes_mod` compile cleanly against `ark_sdk_cpp` + `sdk/c_api/` with RAII resource management and IDL-generated `ark:lua_bridge` adapters.
- **Clean foundation for external ecosystem**: External native plugins will target frozen C-ABI v2.0 from day one without inheriting pre-ecosystem compatibility debt.
