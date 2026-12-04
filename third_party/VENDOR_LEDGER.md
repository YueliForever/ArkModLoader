# Vendored Third-Party Library Ledger (`third_party/`)

ArkModLoader maintains a strict minimal-dependency policy for device runtime builds. Every vendored third-party library under `third_party/` is pinned to an exact upstream release, stripped to audited build sources/headers + license + README, and tracked with per-file SHA-256 digests in [`third_party/SBOM.json`](SBOM.json).

## Active Vendored Components

| Component | Version | SPDX License | Upstream | Rationale |
| :--- | :---: | :--- | :--- | :--- |
| **Lua** (`third_party/lua54/`) | `5.4.7` | `MIT` | https://www.lua.org/ | Pure ANSI C sandboxed script runtime (`ark.*`, W^X & non-jailbroken iOS safe) |
| **miniz** (`third_party/miniz/`) | `3.1.2` | `MIT` | https://github.com/richgel999/miniz | Single-file cross-platform streaming ZIP/DEFLATE engine for `.amod` & built-in bundles |
| **Monocypher** (`third_party/monocypher/`) | `4.0.3` | `BSD-2-Clause OR CC0-1.0` | https://monocypher.org/ | Audited constant-time SHA-512 & RFC 8032 Ed25519 verification for `.amod` trust chain |

| **WAMR** (`third_party/wamr/`) | `2.4.6` | `Apache-2.0 WITH LLVM-exception` | https://github.com/bytecodealliance/wasm-micro-runtime | Fuel-metered WebAssembly interpreter for desktop and mobile |

WAMR release ZIP SHA-256 is `41b774000eb560e7003cb91c373f747fd4c8c4fc9e3074de3c0317abe516c073`. The SBOM tracks the interpreter build subset. Local changes in `wasm_runtime.c` reject implicit start sections, cap initial linear memory and function tables, and leave guest initialization to the host's metered call. The fast interpreter charges fuel for the MSVC switch dispatcher. The Windows and POSIX memory backends reject executable protection requests.

## Host Test Harness Evaluation (`doctest` vs Zero-Dep Harness)

Evaluated migrating the host test macros (`tests/support/test_assert.hpp` 97 LOC + `tests/support/test_main.cpp` 172 LOC = **269 LOC total**) to single-header `doctest`:
- **Decision**: Retain the 269-line zero-dependency harness (`ARK_CHECK` / `ARK_EXPECT` / `ARK_SKIP` / `ARK_REGISTER_TEST`).
- **Rationale**:
  1. Keeps `third_party/` limited to runtime libraries with zero new vendored code (~7,000+ lines for `doctest.h`) to audit or update.
  2. Preserves native CTest `SKIP_RETURN_CODE 77` semantics (`ARK_SKIP`, `ARK_NOTE_SKIPPED_BASELINE_SO`, `ARK_TESTS_REQUIRE_BASELINE_SO=1`) and per-test CTest discovery (`audit_test_registration`) without wrapper layers.

## Integrity Verification

Every file under `third_party/{lua54,miniz,monocypher,wamr}` is checksum-verified in Tier-1 audits and CI:

```powershell
python tools/validate_schemas.py --check
python tools/check_generated_artifacts.py
```
