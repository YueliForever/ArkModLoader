# miniz 3.1.2 (Vendored ZIP & DEFLATE Engine)

- **Upstream**: https://github.com/richgel999/miniz
- **Release Tag**: `3.1.2` (`miniz-3.1.2.zip`)
- **Archive SHA-256**: `f0446d863f9c19926ad9483c523fdc42e42b8d4a6a431d27e09d49c79a140d9a`
- **License**: MIT License (see [`LICENSE`](LICENSE)).
- **Files Included** (strictly unmodified upstream build sources/headers + license):
  - `miniz.c`
  - `miniz.h`
  - `LICENSE`

## Why Vendored (`M9.9`)

Replaces custom ZIP central-directory/local-header parsing and platform-conditional `zlib`
(`ARK_HAS_ZLIB`) in `runtime/data/zip_archive.cpp` with a single-file, cross-platform
ZIP + DEFLATE engine. Enables full streaming DEFLATE extraction on Windows MSVC as well as
Android, iOS, Linux, and macOS while preserving all `SecureZipExtractor` security policies
(path traversal, duplicate entries, encrypted/executable/ELF/DEX blocking, CRC-32 and
uncompressed-size verification, and strict streaming ZIP-bomb caps).
