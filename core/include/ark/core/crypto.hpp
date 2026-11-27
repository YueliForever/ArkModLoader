#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ark::core::crypto {

/**
 * Audited cross-platform cryptographic primitives:
 *  - RFC 6234 SHA-256 (for .amod inventory & binding fact digests)
 *  - Audited Monocypher 4.0.3 SHA-512 & RFC 8032 Ed25519 (strict canonical S < L)
 *
 * Platform-neutral across Android, iOS, Windows, Linux, and macOS (zero OpenSSL/JNI deps).
 */

class Sha256 {
public:
    Sha256() noexcept { reset(); }
    void reset() noexcept;
    void update(const uint8_t* data, size_t len) noexcept;
    [[nodiscard]] std::array<uint8_t, 32> final_bytes() noexcept;
    [[nodiscard]] std::string final_hex();

private:
    void compress(const uint8_t block[64]) noexcept;
    uint32_t h_[8]{};
    uint64_t total_bytes_ = 0;
    uint8_t buf_[64]{};
    size_t buf_len_ = 0;
};

class Sha512 {
public:
    Sha512() noexcept { reset(); }
    void reset() noexcept;
    void update(const uint8_t* data, size_t len) noexcept;
    [[nodiscard]] std::array<uint8_t, 64> final_bytes() noexcept;

private:
    /* Opaque inline storage for Monocypher crypto_sha512_ctx (keeps third-party header private). */
    alignas(uint64_t) uint8_t ctx_storage_[256]{};
};

[[nodiscard]] std::array<uint8_t, 32> sha256_bytes(const void* data, size_t len) noexcept;
[[nodiscard]] std::string sha256_hex(const void* data, size_t len);
[[nodiscard]] std::optional<std::string> sha256_file(const std::string& path,
                                                     std::string* out_error = nullptr);
[[nodiscard]] std::array<uint8_t, 64> sha512_bytes(const void* data, size_t len) noexcept;

[[nodiscard]] std::string hex_encode(const uint8_t* data, size_t len);
[[nodiscard]] bool hex_decode(std::string_view hex, uint8_t* out, size_t out_len) noexcept;

/**
 * Derives a 32-byte RFC 8032 Ed25519 public key from a 32-byte secret seed, and signs a message.
 */
void ed25519_public_key(uint8_t out_public_key[32], const uint8_t seed[32]) noexcept;
void ed25519_sign(uint8_t out_signature[64],
                  const uint8_t* msg,
                  size_t msg_len,
                  const uint8_t seed[32]) noexcept;

/**
 * Verifies an RFC 8032 Ed25519 signature (64 bytes) against `msg` and 32-byte `public_key`.
 * Enforces canonical encoding (`S < L`) and valid curve point decoding.
 */
[[nodiscard]] bool ed25519_verify(const uint8_t signature[64],
                                  const uint8_t* msg,
                                  size_t msg_len,
                                  const uint8_t public_key[32]) noexcept;

[[nodiscard]] bool ed25519_verify_hex(std::string_view signature_hex,
                                      std::string_view msg,
                                      std::string_view public_key_hex) noexcept;

} // namespace ark::core::crypto
