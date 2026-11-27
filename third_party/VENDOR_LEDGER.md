# Vendored Third-Party Library Ledger (`third_party/`)

ArkModLoader maintains a strict minimal-dependency policy for device runtime builds. Every vendored third-party library under `third_party/` is pinned to an exact upstream release, stripped to audited build sources/headers + license + README, and tracked with per-file SHA-256 digests in [`third_party/SBOM.json`](SBOM.json).

## Active Vendored Components

| Component | Version | SPDX License | Upstream | Rationale |
| :--- | :---: | :--- | :--- | :--- |
| **Lua** (`third_party/lua54/`) | `5.4.7` | `MIT` | https://www.lua.org/ | Pure ANSI C sandboxed script runtime (`ark.*`, W^X & non-jailbroken iOS safe) |
| **miniz** (`third_party/miniz/`) | `3.1.2` | `MIT` | https://github.com/richgel999/miniz | Single-file cross-platform streaming ZIP/DEFLATE engine for `.amod` & built-in bundles |
| **Monocypher** (`third_party/monocypher/`) | `4.0.3` | `BSD-2-Clause OR CC0-1.0` | https://monocypher.org/ | Audited constant-time SHA-512 & RFC 8032 Ed25519 verification for `.amod` trust chain |

## Host Test Harness Evaluation (`doctest` vs Zero-Dep Harness)

Evaluated migrating the host test macros (`tests/support/test_assert.hpp` 97 LOC + `tests/support/test_main.cpp` 172 LOC = **269 LOC total**) to single-header `doctest`:
- **Decision**: Retain the 269-line zero-dependency harness (`ARK_CHECK` / `ARK_EXPECT` / `ARK_SKIP` / `ARK_REGISTER_TEST`).
- **Rationale**:
  1. Keeps `third_party/` strictly limited to the 3 runtime libraries above with zero new vendored code (~7,000+ lines for `doctest.h`) to audit or update.
  2. Preserves native CTest `SKIP_RETURN_CODE 77` semantics (`ARK_SKIP`, `ARK_NOTE_SKIPPED_BASELINE_SO`, `ARK_TESTS_REQUIRE_BASELINE_SO=1`) and per-test CTest discovery (`audit_test_registration`) without wrapper layers.

## Integrity Verification

Every file under `third_party/{lua54,miniz,monocypher}` is checksum-verified in Tier-1 audits and CI:

```powershell
python tools/validate_schemas.py --check
python tools/check_generated_artifacts.py
```
