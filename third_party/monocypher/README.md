# Monocypher 4.0.3 (Vendored Trust-Chain Cryptography)

- **Upstream**: https://monocypher.org/ · https://github.com/LoupVaillant/Monocypher
- **Release Tag**: `4.0.3` (`monocypher-4.0.3.tar.gz`)
- **Tarball SHA-256**: `8cc9bc341a66249016db9bd70e9142d8d0aef9945973744b1ac05dbc55d8ee66`
- **License**: Dual-licensed under `BSD-2-Clause OR CC0-1.0` (see [`LICENCE.md`](LICENCE.md)).
- **Files Included** (strictly unmodified upstream build sources/headers + license):
  - `monocypher.c` / `monocypher.h`
  - `monocypher-ed25519.c` / `monocypher-ed25519.h`
  - `LICENCE.md`

## Why Vendored (`M9.9`)

Replaces hand-rolled SHA-512 and GF(2^255-19) Ed25519 verification in `core/src/crypto.cpp`
with an audited, constant-time, zero-dependency ISO C implementation used across Android,
iOS, Windows, Linux, and macOS builds for `.amod` package and repository signature verification.
