#pragma once

#include <cstddef>
#include <cstdint>

namespace ark::core {

/**
 * Incremental & one-shot IEEE 802.3 CRC-32 (polynomial 0xEDB88320).
 * Shared by ZIP archive integrity validation and replay container framing.
 */
[[nodiscard]] inline uint32_t crc32_update(uint32_t state, const uint8_t* data, size_t len) noexcept {
    if (!data || len == 0) return state;
    uint32_t crc = state ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

[[nodiscard]] inline uint32_t crc32_compute(const uint8_t* data, size_t len) noexcept {
    return crc32_update(0u, data, len);
}

} // namespace ark::core
