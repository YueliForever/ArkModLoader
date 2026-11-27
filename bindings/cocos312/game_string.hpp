#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace ark::bindings {

/**
 * Exact 24-byte ABI mirror of Clang libc++ std::string on 64-bit Little-Endian ARM64
 * (verified directly from libcocos2dcpp.so FileUtilsAndroid::isFileExistInternal @ 0x136e760):
 *
 *  - Short (SSO) mode: (raw[0] & 1) == 0
 *      length = raw[0] >> 1   (0..22)
 *      data   = &raw[1]       (null-terminated)
 *  - Long (heap) mode: (raw[0] & 1) == 1
 *      [+0x00] cap_and_flag   (capacity | 1)
 *      [+0x08] size
 *      [+0x10] const char* data
 *
 * Matches BOTH Android NDK libc++ (std::__ndk1::basic_string) AND Apple iOS libc++ (std::__1).
 */
struct alignas(8) GameStdString {
    struct ShortRepr {
        uint8_t size_shifted;
        char chars[23];
    };
    struct LongRepr {
        uint64_t cap_flag;
        uint64_t size;
        char* ptr;
    };
    union {
        ShortRepr s;
        LongRepr l;
    };

    static constexpr size_t kMaxShortLen = 22;

    [[nodiscard]] bool is_long() const noexcept { return (s.size_shifted & 1u) != 0; }

    [[nodiscard]] size_t size() const noexcept {
        return is_long() ? (l.ptr ? static_cast<size_t>(l.size) : 0u)
                         : static_cast<size_t>(s.size_shifted >> 1);
    }

    [[nodiscard]] const char* c_str() const noexcept {
        return is_long() ? (l.ptr ? l.ptr : "") : s.chars;
    }

    [[nodiscard]] std::string_view view() const noexcept {
        return std::string_view(c_str(), size());
    }
};

static_assert(sizeof(GameStdString) == 24, "GameStdString must be exactly 24 bytes on 64-bit ABI");

/**
 * Allocator-safe bridge that constructs/mutates GameStdString instances using the host game's
 * OWN exported libc++ assign function so memory ownership never crosses allocator boundaries.
 */
class GameStdStringBridge {
public:
    using AssignFn = GameStdString* (*)(GameStdString* self, const char* data, size_t len);
    using DeleteFn = void (*)(void* ptr);

    /* Exported in libcocos2dcpp.so .dynsym */
    static constexpr std::string_view kAndroidAssignSymbol =
        "_ZNSt6__ndk112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6assignEPKcm";
    static constexpr std::string_view kIosAssignSymbol =
        "_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6assignEPKcm";
    static constexpr std::string_view kOperatorDeleteSymbol = "_ZdlPv";

    static void bind_assign_fn(AssignFn fn) noexcept;
    static AssignFn bound_assign_fn() noexcept;

    static void bind_delete_fn(DeleteFn fn) noexcept;
    static DeleteFn bound_delete_fn() noexcept;

    /**
     * Placement-initializes an uninitialized 24-byte return buffer (e.g. ARM64 X8 indirect return)
     * with `value`. Safe for arbitrary string lengths when `bind_assign_fn` is set.
     * Returns false only if `value.size() > 22` and no game assign function is bound.
     */
    static bool init_from_view(GameStdString* uninit_dst, std::string_view value) noexcept;

    /**
     * Releases heap buffer of a GameStdString allocated by the host game (safe no-op for SSO).
     */
    static void destroy(GameStdString* str) noexcept;
};

} // namespace ark::bindings
