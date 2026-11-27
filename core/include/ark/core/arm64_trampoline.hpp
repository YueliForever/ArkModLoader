#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ark::core {

struct Arm64TrampolineResult {
    bool ok = false;
    std::vector<uint8_t> trampoline_code;
    size_t relocated_count = 0;
    std::string error;
};

/**
 * Pure Cross-Platform AArch64 Inline Detour & Prologue Relocator.
 *
 * Encodes 16-byte absolute detours (`LDR X16, #8; BR X16; .quad dst`) and relocates
 * the overwritten 4-instruction (16-byte) ARM64 prologue into an executable trampoline:
 *  - Non-PC-relative instructions (SUB SP, STP, STR, LDR [Xn,#imm], MOV, etc.): copied verbatim
 *  - ADRP Xd, page       -> 64-bit MOVZ/MOVK Xd, target_page (unlimited address range)
 *  - ADR  Xd, label      -> 64-bit MOVZ/MOVK Xd, target_addr
 *  - B / BL imm26        -> 64-bit MOVZ/MOVK X16, target_addr + BR/BLR X16
 *  - LDR Wt/Xt/SW lit    -> 64-bit MOVZ/MOVK X16, target_addr + LDR Wt/Xt/SW, [X16]
 *  - LDR St/Dt/Qt lit    -> 64-bit MOVZ/MOVK X16, target_addr + LDR St/Dt/Qt, [X16]
 *  - B.cond/CBZ/CBNZ/TBZ/TBNZ -> inverted skip + abs jump (external) or re-targeted offset (intra-prologue)
 */
class Arm64TrampolineBuilder {
public:
    static constexpr size_t kPatchBytes = 16;
    static constexpr size_t kIndirectDispatchBytes = 24;
    static constexpr size_t kMaxTrampolineBytes = 128;

    static void encode_abs_jump(uint64_t target_addr, uint8_t out_patch[kPatchBytes]) noexcept;

    /**
     * Encodes a 24-byte indirect head-dispatch stub (`LDR X16, #16; LDR X16, [X16]; BR X16; NOP; .quad slot`)
     * that tail-jumps through a heap `std::atomic<void*>` pointer without clobbering any argument register.
     * Enables lock-free runtime hook-chain updates with zero code re-patching.
     */
    static void encode_indirect_dispatch(uint64_t atomic_slot_addr,
                                         uint8_t out_stub[kIndirectDispatchBytes]) noexcept;

    [[nodiscard]] static Arm64TrampolineResult build(uint64_t orig_pc,
                                                     const uint8_t orig_bytes[kPatchBytes],
                                                     uint64_t trampoline_pc);
};

} // namespace ark::core
