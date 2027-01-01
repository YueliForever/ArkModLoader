# ArkModLoader Repository Metrics Snapshot

> **AUTO-GENERATED** by `python tools/gen_repo_stats.py` — do not edit manually.
> Verified in CI and Tier-1 audits via `python tools/gen_repo_stats.py --check`.

## Architecture & SDK Surface

| Metric | Value | Source of Truth |
| :--- | :---: | :--- |
| Runtime single-source targets | **68** (6 infra, 28 kernel, 0 in-process ext, 34 composition) | `runtime/**/module.yaml` |
| Runtime kernel modules | **28** (0 in-process extensions) | `runtime/**/module.yaml` |
| Declared narrow service ports | **32** | `runtime/**/module.yaml` |
| Standalone C-ABI first-party extensions | **9** | `extensions/*/mod.json` |
| SDK IDL domains | **39** | `sdk/idl/manifest.yaml` |
| Converged C-ABI version | **v2.2** (`ArkHostAPI`: **18** bootstrap methods) | `sdk/idl/manifest.yaml` / `sdk/c_api/abi_v2.0.lock.json` |
| Public C-ABI headers / structs / enums | **37** / **223** / **59** | `sdk/c_api/*.h` |
| Unified IDL event catalog entries | **23** | `sdk/idl/*.yaml` |
| Declarative Lua SDK namespaces / functions | **50** / **960** | `sdk/idl/*.yaml` |
| Validated mod & extension manifests (`mod.json`) | **21** | `examples/`, `extensions/`, `mods_builtin/` |
| Formal JSON Schemas (Draft 2020-12) | **5** | `schemas/*.schema.json` |
| Non-proprietary binding fact snapshots | **5** | `bindings/profiles/*.facts.json` |

## Embedded Verified Binding Profiles

| Profile ID | Game Version | Symbols | VTable Slots | Struct Offsets | Code Patches |
| :--- | :--- | :---: | :---: | :---: | :---: |
| `android-arm64-74c3213a` | `6.15.0` | 235 | 189 | 418 | 4 |
| `android-arm64-831159a0` | `7.3.1` | 256 | 189 | 427 | 5 |
| `android-arm64-bddf7389` | `7.3.1c` | 257 | 189 | 427 | 6 |
| `ios-arm64-c2e0da47` | `6.15.0` | 235 | 189 | 418 | 4 |
| `ios-arm64-e0598f23` | `7.3.1` | 299 | 189 | 427 | 5 |

## Vendored Third-Party Libraries (`third_party/SBOM.json`)

| Library | Version | SPDX License | Tracked Files | Directory |
| :--- | :---: | :--- | :---: | :--- |
| **Lua** | `5.4.7` | `MIT` | 60 | `third_party/lua54/` |
| **miniz** | `3.1.2` | `MIT` | 4 | `third_party/miniz/` |
| **Monocypher** | `4.0.3` | `BSD-2-Clause OR CC0-1.0` | 6 | `third_party/monocypher/` |
| **WebAssembly Micro Runtime** | `2.4.6` | `Apache-2.0 WITH LLVM-exception` | 110 | `third_party/wamr/` |

## Verification & Test Coverage

- **Per-test CTest registrations**: **491** across **42** suites
- **Python tooling tests (`tools/test_tools_suite.py`)**: **41**
- **libFuzzer untrusted-input targets**: **8** (`fuzz_aff, fuzz_amod_zip, fuzz_binding_profile, fuzz_ipc_jsonrpc, fuzz_json, fuzz_manifest, fuzz_sc_graph, fuzz_wasm_module`)

| CTest Suite | Registered Tests |
| :--- | :---: |
| `UxLayoutSettings` | 5 |
| `a12_catalog` | 6 |
| `a15_closure` | 6 |
| `api_extensions` | 21 |
| `audio_catalog` | 41 |
| `backup_restore` | 8 |
| `binding_profiles` | 17 |
| `configuration` | 8 |
| `core_hooks` | 19 |
| `extensions` | 11 |
| `gameplay_charts` | 21 |
| `hook_contracts` | 3 |
| `lifecycle` | 7 |
| `mod_isolation` | 28 |
| `mods_sandbox` | 32 |
| `ops_extensions` | 6 |
| `package_trust` | 9 |
| `partners_v2` | 11 |
| `runtime_contracts` | 45 |
| `scenecontrol_p1` | 17 |
| `scenecontrol_p10` | 3 |
| `scenecontrol_p11` | 3 |
| `scenecontrol_p12` | 3 |
| `scenecontrol_p13` | 3 |
| `scenecontrol_p14` | 3 |
| `scenecontrol_p15` | 2 |
| `scenecontrol_p2` | 13 |
| `scenecontrol_p3` | 15 |
| `scenecontrol_p4` | 11 |
| `scenecontrol_p5` | 7 |
| `scenecontrol_p6` | 3 |
| `scenecontrol_p7` | 3 |
| `scenecontrol_p8` | 3 |
| `scenecontrol_p9` | 4 |
| `sdk_audit` | 8 |
| `sdk_contracts` | 15 |
| `ui_ipc` | 26 |
| `wasm_host` | 8 |
| `webview` | 13 |
| `wp210` | 10 |
| `wp220` | 4 |
| `wp230` | 10 |

## Formal JSON Schemas (`schemas/`)

- [`schemas/binding_profile.schema.json`](../schemas/binding_profile.schema.json)
- [`schemas/mod.manifest.schema.json`](../schemas/mod.manifest.schema.json)
- [`schemas/runtime_module.schema.json`](../schemas/runtime_module.schema.json)
- [`schemas/sdk_idl.schema.json`](../schemas/sdk_idl.schema.json)
- [`schemas/vendor_sbom.schema.json`](../schemas/vendor_sbom.schema.json)
