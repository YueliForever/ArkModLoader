#include "ark/core/crypto.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>

#include "ark/core/fs_utf8.hpp"
#include "monocypher-ed25519.h"

namespace ark::core::crypto {

namespace {

inline uint32_t rotr32(uint32_t x, unsigned n) noexcept {
    return (x >> n) | (x << (32u - n));
}

inline int hex_nibble(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

inline crypto_sha512_ctx* as_sha512_ctx(uint8_t* storage) noexcept {
    return reinterpret_cast<crypto_sha512_ctx*>(storage);
}

} // namespace

/* ==================== RFC 6234 SHA-256 ==================== */

void Sha256::reset() noexcept {
    h_[0] = 0x6a09e667u;
    h_[1] = 0xbb67ae85u;
    h_[2] = 0x3c6ef372u;
    h_[3] = 0xa54ff53au;
    h_[4] = 0x510e527fu;
    h_[5] = 0x9b05688cu;
    h_[6] = 0x1f83d9abu;
    h_[7] = 0x5be0cd19u;
    total_bytes_ = 0;
    buf_len_ = 0;
}

void Sha256::update(const uint8_t* data, size_t len) noexcept {
    if (!data || len == 0) return;
    total_bytes_ += static_cast<uint64_t>(len);
    size_t offset = 0;
    if (buf_len_ > 0) {
        const size_t take = std::min(64u - buf_len_, len);
        std::memcpy(buf_ + buf_len_, data, take);
        buf_len_ += take;
        offset += take;
        if (buf_len_ == 64) {
            compress(buf_);
            buf_len_ = 0;
        }
    }
    while (offset + 64 <= len) {
        compress(data + offset);
        offset += 64;
    }
    if (offset < len) {
        buf_len_ = len - offset;
        std::memcpy(buf_, data + offset, buf_len_);
    }
}

void Sha256::compress(const uint8_t block[64]) noexcept {
    static constexpr uint32_t kK[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
    };
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
               (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
               static_cast<uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3];
    uint32_t e = h_[4], f = h_[5], g = h_[6], h = h_[7];
    for (int i = 0; i < 64; ++i) {
        const uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = h + S1 + ch + kK[i] + w[i];
        const uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d;
    h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
}

std::array<uint8_t, 32> Sha256::final_bytes() noexcept {
    const uint64_t total_bits = total_bytes_ * 8ull;
    uint8_t pad[72]{};
    pad[0] = 0x80u;
    const size_t pad_len = (buf_len_ < 56) ? (56u - buf_len_) : (120u - buf_len_);
    update(pad, pad_len);
    uint8_t len_be[8]{};
    for (int i = 0; i < 8; ++i) {
        len_be[i] = static_cast<uint8_t>((total_bits >> (56 - 8 * i)) & 0xFFu);
    }
    update(len_be, 8);
    std::array<uint8_t, 32> out{};
    for (int i = 0; i < 8; ++i) {
        out[static_cast<size_t>(i * 4 + 0)] = static_cast<uint8_t>((h_[i] >> 24) & 0xFFu);
        out[static_cast<size_t>(i * 4 + 1)] = static_cast<uint8_t>((h_[i] >> 16) & 0xFFu);
        out[static_cast<size_t>(i * 4 + 2)] = static_cast<uint8_t>((h_[i] >> 8) & 0xFFu);
        out[static_cast<size_t>(i * 4 + 3)] = static_cast<uint8_t>(h_[i] & 0xFFu);
    }
    return out;
}

std::string Sha256::final_hex() {
    const auto d = final_bytes();
    return hex_encode(d.data(), d.size());
}

/* ==================== Audited Monocypher 4.0.3 SHA-512 ==================== */

void Sha512::reset() noexcept {
    static_assert(sizeof(crypto_sha512_ctx) <= sizeof(ctx_storage_),
                  "Sha512 inline storage must fit Monocypher crypto_sha512_ctx");
    static_assert(alignof(crypto_sha512_ctx) <= alignof(uint64_t),
                  "Sha512 inline storage alignment mismatch");
    crypto_sha512_init(as_sha512_ctx(ctx_storage_));
}

void Sha512::update(const uint8_t* data, size_t len) noexcept {
    if (!data || len == 0) return;
    crypto_sha512_update(as_sha512_ctx(ctx_storage_), data, len);
}

std::array<uint8_t, 64> Sha512::final_bytes() noexcept {
    std::array<uint8_t, 64> out{};
    crypto_sha512_final(as_sha512_ctx(ctx_storage_), out.data());
    return out;
}

/* ==================== Convenience Helpers ==================== */

std::array<uint8_t, 32> sha256_bytes(const void* data, size_t len) noexcept {
    Sha256 ctx;
    if (data && len > 0) ctx.update(static_cast<const uint8_t*>(data), len);
    return ctx.final_bytes();
}

std::string sha256_hex(const void* data, size_t len) {
    const auto d = sha256_bytes(data, len);
    return hex_encode(d.data(), d.size());
}

std::optional<std::string> sha256_file(const std::string& path, std::string* out_error) {
    std::ifstream ifs(path_from_utf8(path), std::ios::binary);
    if (!ifs) {
        if (out_error) *out_error = "Failed to open file: " + path;
        return std::nullopt;
    }
    Sha256 ctx;
    uint8_t buf[16384];
    while (ifs) {
        ifs.read(reinterpret_cast<char*>(buf), sizeof(buf));
        const std::streamsize n = ifs.gcount();
        if (n > 0) ctx.update(buf, static_cast<size_t>(n));
    }
    if (ifs.bad()) {
        if (out_error) *out_error = "Read error while hashing file: " + path;
        return std::nullopt;
    }
    return ctx.final_hex();
}

std::array<uint8_t, 64> sha512_bytes(const void* data, size_t len) noexcept {
    std::array<uint8_t, 64> out{};
    const auto* ptr = static_cast<const uint8_t*>(data);
    crypto_sha512(out.data(), ptr ? ptr : reinterpret_cast<const uint8_t*>(""), ptr ? len : 0u);
    return out;
}

std::string hex_encode(const uint8_t* data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(len * 2u, '0');
    for (size_t i = 0; i < len; ++i) {
        out[i * 2u] = kHex[(data[i] >> 4) & 0x0Fu];
        out[i * 2u + 1u] = kHex[data[i] & 0x0Fu];
    }
    return out;
}

bool hex_decode(std::string_view hex, uint8_t* out, size_t out_len) noexcept {
    if (!out || hex.size() != out_len * 2u) return false;
    for (size_t i = 0; i < out_len; ++i) {
        const int hi = hex_nibble(hex[i * 2u]);
        const int lo = hex_nibble(hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

/* ==================== Audited Monocypher 4.0.3 RFC 8032 Ed25519 ==================== */

void ed25519_public_key(uint8_t out_public_key[32], const uint8_t seed[32]) noexcept {
    if (!out_public_key || !seed) return;
    uint8_t seed_copy[32]{};
    uint8_t secret_key[64]{};
    std::memcpy(seed_copy, seed, sizeof(seed_copy));
    crypto_ed25519_key_pair(secret_key, out_public_key, seed_copy);
    crypto_wipe(secret_key, sizeof(secret_key));
    crypto_wipe(seed_copy, sizeof(seed_copy));
}

void ed25519_sign(uint8_t out_signature[64],
                  const uint8_t* msg,
                  size_t msg_len,
                  const uint8_t seed[32]) noexcept {
    if (!out_signature || !seed) return;
    uint8_t seed_copy[32]{};
    uint8_t secret_key[64]{};
    uint8_t public_key[32]{};
    std::memcpy(seed_copy, seed, sizeof(seed_copy));
    crypto_ed25519_key_pair(secret_key, public_key, seed_copy);
    crypto_ed25519_sign(out_signature, secret_key,
                        msg ? msg : reinterpret_cast<const uint8_t*>(""),
                        msg ? msg_len : 0u);
    crypto_wipe(secret_key, sizeof(secret_key));
    crypto_wipe(seed_copy, sizeof(seed_copy));
}

bool ed25519_verify(const uint8_t signature[64],
                    const uint8_t* msg,
                    size_t msg_len,
                    const uint8_t public_key[32]) noexcept {
    if (!signature || !public_key || (msg_len > 0 && !msg)) return false;
    return crypto_ed25519_check(signature, public_key,
                                msg ? msg : reinterpret_cast<const uint8_t*>(""),
                                msg ? msg_len : 0u) == 0;
}

bool ed25519_verify_hex(std::string_view signature_hex,
                        std::string_view msg,
                        std::string_view public_key_hex) noexcept {
    uint8_t sig[64]{};
    uint8_t pk[32]{};
    if (!hex_decode(signature_hex, sig, sizeof(sig))) return false;
    if (!hex_decode(public_key_hex, pk, sizeof(pk))) return false;
    return ed25519_verify(sig, reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), pk);
}

} // namespace ark::core::crypto
