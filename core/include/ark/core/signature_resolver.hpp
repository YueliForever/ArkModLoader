#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "ark/core/hal.hpp"

namespace ark::core {

class IProfileSource;
class NativeHookRegistry;
class RttiResolver;
struct BindingSymbolEntry;

enum class BindingEvidence {
    Unresolved,
    Ambiguous,
    Signature,
    RttiSignature,
    RodataSignature,
    RttiRodataSignature,
};

struct BindingRelocation {
    std::optional<uintptr_t> rva;
    BindingEvidence evidence = BindingEvidence::Unresolved;
};

[[nodiscard]] BindingRelocation relocate_arm64_binding(const IBinaryImage& image,
                                                       const BindingSymbolEntry& symbol,
                                                       const RttiResolver* rtti = nullptr);

struct VerifiedEntry {
    std::string_view name;
    // Named production bindings get their baseline prologues from the embedded profile.
    std::optional<uintptr_t> rva = std::nullopt;
    std::array<uint8_t, 16> expected_bytes{};
};

/**
 * Tier-3/4 Cross-Version Code Signature Verifier, Runtime Binding Profile Resolver
 * & Masked Pattern Scanner.
 *
 * Prevents version-mismatch crashes by verifying exact prologue signatures before
 * installing non-virtual hooks. When a runtime `BindingProfile` is bound to the
 * `IBinaryImage`, `verify_entry()` applies profile RVA/byte overrides and symbol disablement.
 */
class SignatureResolver {
public:
    explicit SignatureResolver(const IBinaryImage& image,
                               std::shared_ptr<const BindingProfile> profile = nullptr,
                               const IProfileSource* profile_source = nullptr);

    /**
     * Verifies `entry` against the active `BindingProfile` or the baseline RVA and prologue.
     * Returns the live virtual address on exact match,
     * or std::nullopt if drifted or disabled.
     */
    [[nodiscard]] std::optional<uintptr_t> verify_entry(const VerifiedEntry& entry) const;

    /**
     * Scans text_section() for an IDA-style masked hex pattern (e.g. "FF 43 03 D1 ?? 7B 08 A9").
     * Returns all matching live virtual addresses.
     */
    [[nodiscard]] std::vector<uintptr_t> scan_pattern(std::string_view ida_pattern,
                                                      size_t max_matches = 8) const;

    /**
     * Resolves an entry by fast-path RVA verification first, falling back to a unique
     * pattern scan match if the game binary was updated and the RVA shifted.
     */
    [[nodiscard]] std::optional<uintptr_t> resolve_or_scan(const VerifiedEntry& entry,
                                                           std::string_view fallback_pattern) const;

private:
    friend class NativeHookRegistry;

    struct Target {
        uintptr_t rva;
        std::array<uint8_t, 16> expected_bytes;
    };
    [[nodiscard]] std::optional<Target> binding_for(const VerifiedEntry& entry) const;
    [[nodiscard]] std::optional<uintptr_t> executable_address(uintptr_t rva, size_t size) const;

    const IBinaryImage& image_;
    std::shared_ptr<const BindingProfile> profile_;
    const IProfileSource* profile_source_ = nullptr;
};

} // namespace ark::core
