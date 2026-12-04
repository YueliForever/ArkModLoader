#pragma once

#include "generated/abi_layout.generated.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace ark::bindings {

/**
 * Exact 24-byte ABI mirror of Clang libc++ std::string on 64-bit Little-Endian ARM64:
 *
 *  Android NDK libc++ (std::__ndk1::basic_string, default layout):
 *   - Short (SSO) mode: (raw[0] & 1) == 0
 *       length = raw[0] >> 1   (0..22)
 *       data   = &raw[1]       (null-terminated)
 *   - Long (heap) mode: (raw[0] & 1) == 1
 *       [+0x00] cap_and_flag   (capacity | 1)
 *       [+0x08] size
 *       [+0x10] char* ptr
 *
 *  Apple iOS ARM64 libc++ (std::__1::basic_string, _LIBCPP_ABI_ALTERNATE_STRING_LAYOUT,
 *  verified directly from Arc-mobile FileUtilsApple::isFileExistInternal & fullPathForFilename):
 *   - Short (SSO) mode: (raw[23] & 0x80) == 0
 *       data   = &raw[0]       (null-terminated, 0..22 bytes)
 *       length = raw[23]       (0..22)
 *   - Long (heap) mode: (raw[23] & 0x80) != 0
 *       [+0x00] char* ptr
 *       [+0x08] size
 *       [+0x10] cap_and_flag   (capacity | (1ULL << 63))
 */
struct alignas(8) GameStdString {
#if defined(__APPLE__) && defined(__MACH__)
    static constexpr bool kAppleAlternateLayout = true;
    struct ShortRepr {
        char chars[23];
        uint8_t size_and_flag;
    };
    struct LongRepr {
        char* ptr;
        uint64_t size;
        uint64_t cap_flag;
    };
#else
    static constexpr bool kAppleAlternateLayout = false;
    struct ShortRepr {
        uint8_t size_shifted;
        char chars[23];
    };
    struct LongRepr {
        uint64_t cap_flag;
        uint64_t size;
        char* ptr;
    };
#endif
    union {
        ShortRepr s;
        LongRepr l;
    };

    static constexpr size_t kMaxShortLen = 22;

    [[nodiscard]] bool is_long() const noexcept {
#if defined(__APPLE__) && defined(__MACH__)
        return (s.size_and_flag & 0x80u) != 0;
#else
        return (s.size_shifted & 1u) != 0;
#endif
    }

    [[nodiscard]] size_t size() const noexcept {
        if (is_long()) {
            return l.ptr ? static_cast<size_t>(l.size) : 0u;
        }
#if defined(__APPLE__) && defined(__MACH__)
        return static_cast<size_t>(s.size_and_flag & 0x7Fu);
#else
        return static_cast<size_t>(s.size_shifted >> 1);
#endif
    }

    [[nodiscard]] const char* c_str() const noexcept {
        return is_long() ? (l.ptr ? l.ptr : "") : s.chars;
    }

    [[nodiscard]] std::string_view view() const noexcept {
        return std::string_view(c_str(), size());
    }

    /**
     * Build a non-owning stack GameStdString suitable for passing `const std::string&`
     * to host game functions without heap allocation. For long strings (`sv.size() > 22`),
     * `sv.data()` MUST remain alive and null-terminated for the duration of the call,
     * and the callee must NOT take ownership or free it.
     */
    [[nodiscard]] static GameStdString make_borrowed(std::string_view sv) noexcept {
        GameStdString out{};
        std::memset(&out, 0, sizeof(out));
        if (sv.size() <= kMaxShortLen) {
            if (!sv.empty()) std::memcpy(out.s.chars, sv.data(), sv.size());
            out.s.chars[sv.size()] = '\0';
#if defined(__APPLE__) && defined(__MACH__)
            out.s.size_and_flag = static_cast<uint8_t>(sv.size());
#else
            out.s.size_shifted = static_cast<uint8_t>(sv.size() << 1);
#endif
        } else {
            out.l.ptr = const_cast<char*>(sv.data());
            out.l.size = static_cast<uint64_t>(sv.size());
#if defined(__APPLE__) && defined(__MACH__)
            const uint64_t cap = (static_cast<uint64_t>(sv.size()) + 16ull) & ~uint64_t{15};
            out.l.cap_flag = (uint64_t{1} << 63) | cap;
#else
            out.l.cap_flag = static_cast<uint64_t>(sv.size() + 2u) | 1ull;
#endif
        }
        return out;
    }
};

#if defined(__APPLE__) && defined(__MACH__)
static_assert(sizeof(GameStdString) == kLibcxxString.apple_size);
#else
static_assert(sizeof(GameStdString) == kLibcxxString.android_size);
#endif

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
