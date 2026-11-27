# ADR-002: C-ABI Evolution & Formal v1.0 Freeze Policy

- **Status**: **Superseded by [`ADR-005`](ADR-005-c-abi-v2-convergence-and-cpp-sdk.md) (`M11.4` — C-ABI `v2.0` Convergence)**
- **Date**: 2026-11-25 (Original `M7.14`; Revised `M8.0`, `M8.4`; Frozen `M8.6`; Superseded by `ADR-005` at `M11.4`)
- **Related**: [`Dev.md`](../../Dev.md), [`docs/archive/phase11_architecture_plan.md`](../archive/phase11_architecture_plan.md), [`docs/archive/phase10_architecture_plan.md`](../archive/phase10_architecture_plan.md), [`docs/archive/phase9_architecture_plan.md`](../archive/phase9_architecture_plan.md), [`docs/archive/phase8_architecture_plan.md`](../archive/phase8_architecture_plan.md), [`sdk/idl/manifest.yaml`](../../sdk/idl/manifest.yaml), [`sdk/c_api/ark_api.h`](../../sdk/c_api/ark_api.h), [`sdk/c_api/abi_v1.0.lock.json`](../../sdk/c_api/abi_v1.0.lock.json), [`sdk/c_api/ark_abi_assertions.h`](../../sdk/c_api/ark_abi_assertions.h), [`tools/sdk_idl.py`](../../tools/sdk_idl.py), [`tools/check_c_abi.py`](../../tools/check_c_abi.py)

## 1. Evolution History (`M7.14` → `M8.0` → `M8.4` → `M8.6`)

1. **`M7.14` (Initial Freeze)**: Introduced strict C11 hygiene, `{ uint32_t api_version; uint32_t struct_size; }` headers, `ARK_API_HAS_FIELD`, `ark_abi_assertions.h`, and `tools/check_c_abi.py`.
2. **`M8.0` (Deferred Freeze)**: Lifted premature v1.0 lock prior to real dogfooding so three architectural defects (`const char* mod_id` spoofing, raw `void* scene_ptr`, JSON-only ModBus events) could be fixed cleanly on pre-1.0 `0.x`.
3. **`M8.4` (Dogfooding & Pre-1.0 `v0.7`)**: Fixed all three flaws (host-issued unforgeable `const ArkModContext*`, generation-checked `ArkSceneHandle` / `ArkSceneEventInfo`, zero-JSON binary ModBus events, `ArkGameplayAPI` v1.1, `ArkUiTreeAPI` v1.1) and validated the contract end-to-end with standalone first-party shared extension `extensions/replay/` (`libark_replay_ext.so` / `ark_replay_ext.dll`) compiled strictly against `sdk/c_api/`.
4. **`M8.6` (Single-Source Contract IDL & Formal `v1.0` Freeze)**: Consolidated all 15 C-ABI headers and all 44 Lua SDK namespaces (669 functions) under the authoritative contract IDL (`sdk/idl/*.yaml` + `tools/sdk_idl.py`), generated every `sdk/c_api/*.h` header + LuaLS stubs + unified API reference + Lua ↔ C-ABI parity report (`docs/SDK_PARITY_REPORT.md`), and formally froze core `ArkHostAPI` at **`v1.0` (`0x00010000`)** with [`sdk/c_api/abi_v1.0.lock.json`](../../sdk/c_api/abi_v1.0.lock.json).

## 2. Frozen `v1.x` Compatibility Contract

Now that both re-freeze gates (`M8.4` standalone dogfooding + `M8.6` single-source IDL parity) are satisfied, strict `v1.x` backward compatibility is enforced in Tier-1 and CI:

1. **Single Authoritative Source (`sdk/idl/*.yaml`)**: Never hand-edit `sdk/c_api/*.h`. All contract additions are authored in `sdk/idl/*.yaml`, validated and regenerated via `python tools/sdk_idl.py`, and audited byte-for-byte in Tier-1 (`tools/sdk_idl.py --check`).
2. **Pure C11 Hygiene**: Every `sdk/c_api/*.h` header compiles cleanly in strict C11 (`-std=c11 -Wall -Wextra -Wpedantic`) and C++20, uses `#ifndef` guards and `extern "C"`, and uses fixed-width scalar types only.
3. **Strict Append-Only `v1.x` Evolution**:
   - Removing or renaming any header, macro, enum, enumerator, callback typedef, struct, or field is **BREAKING** and rejected by `tools/check_c_abi.py` against `sdk/c_api/abi_v1.0.lock.json`.
   - Changing any enumerator value, callback signature, or POD struct field layout is **BREAKING**.
   - Appending new function pointers to the tail of a versioned API table (`{ uint32_t api_version; uint32_t struct_size; ... }`) is **ALLOWED** only when keeping `major == 1` and strictly incrementing `minor` (`1.0` → `1.1` → `1.2`). Consumers probe optional tail fields with `ARK_API_HAS_FIELD`.
4. **Compile-Time Layout Locks**: [`sdk/c_api/ark_abi_assertions.h`](../../sdk/c_api/ark_abi_assertions.h) + [`core/src/c_abi_verify.c`](../../core/src/c_abi_verify.c) verify exact sizes and field offsets across MSVC x64, Linux Clang, Android `arm64-v8a`, and future iOS `arm64`.
5. **Major Bump (`v2.0`)**: Breaking changes require an explicit `v2.0` ADR and major version increment (`0x00020000`).
