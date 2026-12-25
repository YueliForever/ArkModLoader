#include "ark/core/signature_resolver.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <span>
#include <utility>

#include "ark/core/binding_profile.hpp"
#include "ark/core/rtti_resolver.hpp"

namespace ark::core {

namespace {

int hex_nibble(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

struct PatternByte {
    uint8_t value = 0;
    bool wildcard = false;
};

std::vector<PatternByte> parse_pattern(std::string_view text, bool separated = false) {
    std::vector<PatternByte> out;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        if (i >= text.size()) break;
        if (text[i] == '?') {
            const size_t start = i;
            while (i < text.size() && text[i] == '?') ++i;
            if (separated && i - start > 2) return {};
            out.push_back(PatternByte{0, true});
        } else {
            if (i + 1 >= text.size()) return {};
            const int hi = hex_nibble(text[i]);
            const int lo = hex_nibble(text[i + 1]);
            if (hi < 0 || lo < 0) return {};
            out.push_back(PatternByte{static_cast<uint8_t>((hi << 4) | lo), false});
            i += 2;
        }
        if (separated && i < text.size() && !std::isspace(static_cast<unsigned char>(text[i]))) return {};
    }
    return out;
}

bool matches_pattern(const uint8_t* data, std::span<const PatternByte> pattern) {
    return std::equal(pattern.begin(), pattern.end(), data, [](PatternByte byte, uint8_t actual) {
        return byte.wildcard || byte.value == actual;
    });
}

const uint8_t* section_bytes(const std::optional<SectionView>& section, uintptr_t addr, size_t size) {
    if (!section || !section->valid() || addr < section->vaddr || size > section->size) return nullptr;
    const uintptr_t offset = addr - section->vaddr;
    return offset <= section->size - size ? section->data + offset : nullptr;
}

uint32_t arm64_word(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

bool references_string(const uint8_t* code, size_t code_size, uintptr_t pc,
                       const std::optional<SectionView>& rodata, std::string_view anchor) {
    for (size_t i = 0; i + 8 <= code_size; i += 4) {
        const uint32_t adrp = arm64_word(code + i);
        const uint32_t add = arm64_word(code + i + 4);
        const uint32_t reg = adrp & 31u;
        if ((adrp & 0x9f000000u) != 0x90000000u || (add & 0xffc00000u) != 0x91000000u ||
            reg == 31u || ((add >> 5) & 31u) != reg) continue;

        const uint32_t imm = ((adrp >> 29) & 3u) | (((adrp >> 5) & 0x7ffffu) << 2);
        const int64_t pages = (imm & (1u << 20)) ? static_cast<int64_t>(imm) - (1u << 21) : imm;
        const int64_t delta = pages * 4096 + ((add >> 10) & 4095u);
        const uintptr_t page = (pc + i) & ~uintptr_t{4095};
        if (delta < 0 && static_cast<uint64_t>(-delta) > page) continue;
        if (delta >= 0 && static_cast<uint64_t>(delta) > std::numeric_limits<uintptr_t>::max() - page) continue;
        const uintptr_t target = delta < 0 ? page - static_cast<uintptr_t>(-delta)
                                           : page + static_cast<uintptr_t>(delta);
        const uint8_t* text = section_bytes(rodata, target, anchor.size() + 1);
        if (text && (target == rodata->vaddr || text[-1] == 0) && text[anchor.size()] == 0 &&
            std::memcmp(text, anchor.data(), anchor.size()) == 0) return true;
    }
    return false;
}

} // namespace

BindingRelocation relocate_arm64_binding(const IBinaryImage& image, const BindingSymbolEntry& symbol,
                                         const RttiResolver* rtti) {
    if (symbol.disabled || !symbol.relocation) return {};
    const auto& hint = *symbol.relocation;
    const auto pattern = parse_pattern(hint.pattern, true);
    if (pattern.size() < 24 || pattern.size() > 96 || pattern.size() % 4 != 0) return {};
    const auto& prologue = symbol.expected_bytes;
    if (!std::equal(prologue.begin(), prologue.end(), pattern.begin(), [](uint8_t byte, PatternByte token) {
        return !token.wildcard && byte == token.value;
    })) return {};
    const auto tail = std::span(pattern).subspan(prologue.size());
    if (std::count_if(tail.begin(), tail.end(), [](PatternByte byte) { return !byte.wildcard; }) < 8) return {};

    const auto text = image.text_section();
    if (!text || !text->valid() || pattern.size() > text->size ||
        text->size > std::numeric_limits<uintptr_t>::max() - text->vaddr) return {};
    const auto rodata = hint.rodata_anchor.empty() ? std::nullopt : image.rodata_section();
    if (!hint.rodata_anchor.empty() && (!rodata || !rodata->valid())) return {};
    const uintptr_t base = image.base_address();
    const auto matches_at = [&](uintptr_t addr) {
        const auto* live = section_bytes(text, addr, pattern.size());
        if (!live || addr < base || addr == 0 || addr % 4 != 0) return false;
        std::array<uint8_t, 96> pristine_buf{};
        const uint8_t* bytes = live;
        if (image.read_pristine_code(addr, pristine_buf.data(), pattern.size())) {
            bytes = pristine_buf.data();
        }
        return std::memcmp(bytes, prologue.data(), prologue.size()) == 0 &&
               matches_pattern(bytes + prologue.size(), tail) &&
               (hint.rodata_anchor.empty() || references_string(bytes, pattern.size(), addr, rodata, hint.rodata_anchor));
    };

    if (!hint.rtti_name.empty()) {
        const auto* cls = rtti ? rtti->find_class(hint.rtti_name) : nullptr;
        if (!cls || hint.rtti_slot >= cls->vfuncs.size()) return {};
        const uintptr_t addr = cls->vfuncs[hint.rtti_slot];
        if (!matches_at(addr)) return {};
        return {addr - base, hint.rodata_anchor.empty() ? BindingEvidence::RttiSignature
                                                      : BindingEvidence::RttiRodataSignature};
    }

    std::optional<uintptr_t> match;
    const size_t alignment_pad = (4 - text->vaddr % 4) % 4;
    for (size_t i = alignment_pad; i <= text->size - pattern.size(); i += 4) {
        const uintptr_t addr = text->vaddr + i;
        if (text->data[i] != prologue.front()) {
            // Live prologue may have been replaced by an AOT static-bridge unconditional branch (`B #imm26`).
            uint32_t insn = 0;
            std::memcpy(&insn, text->data + i, sizeof(insn));
            if ((insn & 0xFC000000u) != 0x14000000u) continue;
        }
        if (!matches_at(addr)) continue;
        if (match) return {std::nullopt, BindingEvidence::Ambiguous};
        match = addr - base;
    }
    if (!match) return {};
    return {match, hint.rodata_anchor.empty() ? BindingEvidence::Signature : BindingEvidence::RodataSignature};
}

SignatureResolver::SignatureResolver(const IBinaryImage& image,
                                     std::shared_ptr<const BindingProfile> profile,
                                     const IProfileSource* profile_source)
    : image_(image),
      profile_(profile ? std::move(profile) : image.binding_profile()),
      profile_source_(profile_source) {}

std::optional<SignatureResolver::Target> SignatureResolver::binding_for(const VerifiedEntry& entry) const {
    if (profile_) {
        if (const auto* symbol = profile_->find_symbol(entry.name)) {
            if (symbol->disabled) return std::nullopt;
            return Target{symbol->rva, symbol->expected_bytes};
        }
    }
    if (entry.rva) return Target{*entry.rva, entry.expected_bytes};
    if (profile_) return std::nullopt;
    if (const auto* baseline = BindingProfileLoader::baseline_profile(profile_source_)) {
        if (const auto* symbol = baseline->find_symbol(entry.name); symbol && !symbol->disabled) {
            return Target{symbol->rva, symbol->expected_bytes};
        }
    }
    return std::nullopt;
}

std::optional<uintptr_t> SignatureResolver::executable_address(uintptr_t rva, size_t size) const {
    const uintptr_t base = image_.base_address();
    const uintptr_t limit = std::numeric_limits<uintptr_t>::max();
    if (rva > limit - base) return std::nullopt;
    const uintptr_t addr = base + rva;
    if (size > limit - addr) return std::nullopt;
    if (section_bytes(image_.text_section(), addr, size) || section_bytes(image_.plt_section(), addr, size)) {
        return addr;
    }
    return std::nullopt;
}

std::optional<uintptr_t> SignatureResolver::verify_entry(const VerifiedEntry& entry) const {
    const auto binding = binding_for(entry);
    if (!binding) return std::nullopt;
    const auto size = binding->expected_bytes.size();
    const auto addr = executable_address(binding->rva, size);
    if (!addr) return std::nullopt;
    std::array<uint8_t, 16> bytes{};
    if (image_.read_pristine_code(*addr, bytes.data(), size) &&
        std::memcmp(bytes.data(), binding->expected_bytes.data(), size) == 0) {
        return addr;
    }
    return std::nullopt;
}

std::vector<uintptr_t> SignatureResolver::scan_pattern(std::string_view ida_pattern,
                                                       size_t max_matches) const {
    std::vector<uintptr_t> hits;
    const auto pat = parse_pattern(ida_pattern);
    if (pat.empty() || max_matches == 0) return hits;

    const auto text = image_.text_section();
    if (!text || !text->valid() || text->size < pat.size()) return hits;

    // AArch64 instructions are 4-byte aligned; step by 4 when pattern starts with a fixed instruction byte
    const size_t step = (!pat[0].wildcard && pat.size() >= 4) ? 4u : 1u;
    const size_t limit = text->size - pat.size();

    std::vector<uint8_t> pristine_buf;
    for (size_t off = 0; off <= limit; off += step) {
        const bool first_match = pat[0].wildcard || text->data[off] == pat[0].value;
        if (first_match && matches_pattern(text->data + off, pat)) {
            hits.push_back(text->vaddr + off);
            if (hits.size() >= max_matches) break;
            continue;
        }
        // If live bytes start with an AOT static-bridge branch (`B #imm26`), also check pristine code.
        if (step == 4u && off + 4u <= text->size) {
            uint32_t insn = 0;
            std::memcpy(&insn, text->data + off, sizeof(insn));
            if ((insn & 0xFC000000u) == 0x14000000u) {
                pristine_buf.resize(pat.size());
                if (image_.read_pristine_code(text->vaddr + off, pristine_buf.data(), pat.size()) &&
                    matches_pattern(pristine_buf.data(), pat)) {
                    hits.push_back(text->vaddr + off);
                    if (hits.size() >= max_matches) break;
                }
            }
        }
    }
    return hits;
}

std::optional<uintptr_t> SignatureResolver::resolve_or_scan(const VerifiedEntry& entry,
                                                            std::string_view fallback_pattern) const {
    if (profile_) return verify_entry(entry);
    if (auto exact = verify_entry(entry)) {
        return exact;
    }
    if (fallback_pattern.empty()) return std::nullopt;
    auto hits = scan_pattern(fallback_pattern, 2);
    if (hits.size() == 1) {
        return hits[0]; // Unique unambiguous signature match!
    }
    return std::nullopt;
}

} // namespace ark::core
