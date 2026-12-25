#include "ark/core/arm64_trampoline.hpp"

#include <cstring>

namespace ark::core {

namespace {

void append_u32(std::vector<uint8_t>& out, uint32_t v) {
    uint8_t b[4];
    std::memcpy(b, &v, 4);
    out.insert(out.end(), b, b + 4);
}

void append_u64(std::vector<uint8_t>& out, uint64_t v) {
    uint8_t b[8];
    std::memcpy(b, &v, 8);
    out.insert(out.end(), b, b + 8);
}

int64_t sign_extend(uint64_t val, unsigned bits) noexcept {
    const uint64_t mask = 1ull << (bits - 1u);
    return static_cast<int64_t>((val ^ mask) - mask);
}

/* Emits MOVZ Xd, imm16_0 + 3x MOVK Xd, imm16_k (16 bytes, zero scratch regs clobbered) */
void emit_load_u64(std::vector<uint8_t>& out, uint32_t rd, uint64_t value) {
    rd &= 0x1Fu;
    const uint32_t h0 = static_cast<uint32_t>((value >> 0) & 0xFFFFu);
    const uint32_t h1 = static_cast<uint32_t>((value >> 16) & 0xFFFFu);
    const uint32_t h2 = static_cast<uint32_t>((value >> 32) & 0xFFFFu);
    const uint32_t h3 = static_cast<uint32_t>((value >> 48) & 0xFFFFu);

    append_u32(out, 0xD2800000u | (0u << 21) | (h0 << 5) | rd); // MOVZ Xd, #h0, LSL #0
    append_u32(out, 0xF2800000u | (1u << 21) | (h1 << 5) | rd); // MOVK Xd, #h1, LSL #16
    append_u32(out, 0xF2800000u | (2u << 21) | (h2 << 5) | rd); // MOVK Xd, #h2, LSL #32
    append_u32(out, 0xF2800000u | (3u << 21) | (h3 << 5) | rd); // MOVK Xd, #h3, LSL #48
}

void append_abs_jump(std::vector<uint8_t>& out, uint64_t target_addr) {
    append_u32(out, 0x58000050u); // LDR X16, #8
    append_u32(out, 0xD61F0200u); // BR  X16
    append_u64(out, target_addr);
}

} // namespace

void Arm64TrampolineBuilder::encode_abs_jump(uint64_t target_addr,
                                             uint8_t out_patch[kPatchBytes]) noexcept {
    const uint32_t ldr_x16 = 0x58000050u; // LDR X16, #8
    const uint32_t br_x16  = 0xD61F0200u; // BR  X16
    std::memcpy(out_patch + 0, &ldr_x16, 4);
    std::memcpy(out_patch + 4, &br_x16, 4);
    std::memcpy(out_patch + 8, &target_addr, 8);
}

void Arm64TrampolineBuilder::encode_indirect_dispatch(
    uint64_t atomic_slot_addr,
    uint8_t out_stub[kIndirectDispatchBytes]) noexcept {
    const uint32_t ldr_slot_addr = 0x58000090u; // LDR  X16, #16 (PC+16 -> 8-byte aligned literal)
    const uint32_t ldr_head_fn   = 0xC8DFFE10u; // LDAR X16, [X16] (acquire-load atomic head_slot)
    const uint32_t br_x16        = 0xD61F0200u; // BR  X16
    const uint32_t nop           = 0xD503201Fu; // NOP
    std::memcpy(out_stub + 0,  &ldr_slot_addr, 4);
    std::memcpy(out_stub + 4,  &ldr_head_fn, 4);
    std::memcpy(out_stub + 8,  &br_x16, 4);
    std::memcpy(out_stub + 12, &nop, 4);
    std::memcpy(out_stub + 16, &atomic_slot_addr, 8);
}

Arm64TrampolineResult Arm64TrampolineBuilder::build(uint64_t orig_pc,
                                                    const uint8_t orig_bytes[kPatchBytes],
                                                    uint64_t /*trampoline_pc*/) {
    Arm64TrampolineResult res;
    if (!orig_bytes || orig_pc == 0 || (orig_pc & 3u) != 0) {
        res.error = "Invalid unaligned ARM64 target address";
        return res;
    }

    res.trampoline_code.reserve(kMaxTrampolineBytes);

    enum class LocalPatchKind { BCond, Cbz, Tbz };
    struct LocalPatch {
        size_t emit_offset = 0;
        size_t dst_index = 0;
        LocalPatchKind kind = LocalPatchKind::BCond;
    };

    std::array<size_t, 5> insn_offsets{};
    std::vector<LocalPatch> local_patches;
    const uint64_t prologue_end = orig_pc + kPatchBytes;

    for (size_t i = 0; i < 4; ++i) {
        insn_offsets[i] = res.trampoline_code.size();
        uint32_t insn = 0;
        std::memcpy(&insn, orig_bytes + i * 4, 4);
        const uint64_t pc = orig_pc + i * 4;

        // 1. ADRP Xd, page: [31]=1, [28:24]=10000
        if ((insn & 0x9F000000u) == 0x90000000u) {
            const uint32_t rd = insn & 0x1Fu;
            const uint64_t immlo = (insn >> 29) & 0x3u;
            const uint64_t immhi = (insn >> 5) & 0x7FFFFu;
            const int64_t imm21 = sign_extend((immhi << 2) | immlo, 21);
            const uint64_t target_page = static_cast<uint64_t>(
                static_cast<int64_t>(pc & ~0xFFFull) + (imm21 << 12));
            emit_load_u64(res.trampoline_code, rd, target_page);
            ++res.relocated_count;
            continue;
        }

        // 2. ADR Xd, label: [31]=0, [28:24]=10000
        if ((insn & 0x9F000000u) == 0x10000000u) {
            const uint32_t rd = insn & 0x1Fu;
            const uint64_t immlo = (insn >> 29) & 0x3u;
            const uint64_t immhi = (insn >> 5) & 0x7FFFFu;
            const int64_t imm21 = sign_extend((immhi << 2) | immlo, 21);
            const uint64_t target_addr = static_cast<uint64_t>(static_cast<int64_t>(pc) + imm21);
            emit_load_u64(res.trampoline_code, rd, target_addr);
            ++res.relocated_count;
            continue;
        }

        // 3. B / BL imm26: [30:26]=00101
        if ((insn & 0x7C000000u) == 0x14000000u) {
            const bool is_bl = (insn & 0x80000000u) != 0;
            const int64_t imm26 = sign_extend(insn & 0x03FFFFFFu, 26);
            const uint64_t target_addr = static_cast<uint64_t>(static_cast<int64_t>(pc) + (imm26 << 2));
            emit_load_u64(res.trampoline_code, 16u, target_addr);
            append_u32(res.trampoline_code, is_bl ? 0xD63F0200u : 0xD61F0200u); // BLR/BR X16
            ++res.relocated_count;
            continue;
        }

        // 4. LDR (literal) GPR: [29:24]=011000 (bit26=0 => GPR)
        if ((insn & 0x3F000000u) == 0x18000000u) {
            const uint32_t opc = (insn >> 30) & 0x3u;
            const uint32_t rt = insn & 0x1Fu;
            if (opc == 3u) {
                // PRFM literal -> safe NOP
                append_u32(res.trampoline_code, 0xD503201Fu);
                ++res.relocated_count;
                continue;
            }
            const int64_t imm19 = sign_extend((insn >> 5) & 0x7FFFFu, 19);
            const uint64_t target_addr = static_cast<uint64_t>(static_cast<int64_t>(pc) + (imm19 << 2));
            emit_load_u64(res.trampoline_code, 16u, target_addr);
            uint32_t ldr_base = 0xF9400200u; // LDR Xt, [X16]
            if (opc == 0u) ldr_base = 0xB9400200u;      // LDR Wt, [X16]
            else if (opc == 2u) ldr_base = 0xB9800200u; // LDRSW Xt, [X16]
            append_u32(res.trampoline_code, ldr_base | rt);
            ++res.relocated_count;
            continue;
        }

        // 5. LDR (literal) SIMD&FP: [29:24]=011100 (St/Dt/Qt)
        if ((insn & 0x3F000000u) == 0x1C000000u) {
            const uint32_t opc = (insn >> 30) & 0x3u;
            const uint32_t rt = insn & 0x1Fu;
            if (opc == 3u) {
                res.error = "Reserved SIMD literal load encoding in prologue";
                res.trampoline_code.clear();
                return res;
            }
            const int64_t imm19 = sign_extend((insn >> 5) & 0x7FFFFu, 19);
            const uint64_t target_addr = static_cast<uint64_t>(static_cast<int64_t>(pc) + (imm19 << 2));
            emit_load_u64(res.trampoline_code, 16u, target_addr);
            uint32_t ldr_base = 0xBD400200u; // LDR St, [X16]
            if (opc == 1u) ldr_base = 0xFD400200u;      // LDR Dt, [X16]
            else if (opc == 2u) ldr_base = 0x3DC00200u; // LDR Qt, [X16]
            append_u32(res.trampoline_code, ldr_base | rt);
            ++res.relocated_count;
            continue;
        }

        // 6. B.cond imm19: [31:24]=01010100, [4]=0
        if ((insn & 0xFF000010u) == 0x54000000u) {
            const uint32_t cond = insn & 0xFu;
            const int64_t imm19 = sign_extend((insn >> 5) & 0x7FFFFu, 19);
            const uint64_t target_addr = static_cast<uint64_t>(static_cast<int64_t>(pc) + (imm19 << 2));
            if (target_addr >= orig_pc && target_addr <= prologue_end && ((target_addr - orig_pc) & 3u) == 0) {
                local_patches.push_back({res.trampoline_code.size(),
                                         static_cast<size_t>((target_addr - orig_pc) / 4u),
                                         LocalPatchKind::BCond});
                append_u32(res.trampoline_code, 0x54000000u | cond);
            } else if (cond >= 0xEu) {
                // AL / NV: unconditional branch
                append_abs_jump(res.trampoline_code, target_addr);
            } else {
                // Invert condition to skip over 16-byte abs jump (+5 instructions = +20 bytes)
                append_u32(res.trampoline_code, 0x54000000u | (5u << 5) | (cond ^ 1u));
                append_abs_jump(res.trampoline_code, target_addr);
            }
            ++res.relocated_count;
            continue;
        }

        // 7. CBZ / CBNZ Rt, imm19: [30:25]=011010
        if ((insn & 0x7E000000u) == 0x34000000u) {
            const int64_t imm19 = sign_extend((insn >> 5) & 0x7FFFFu, 19);
            const uint64_t target_addr = static_cast<uint64_t>(static_cast<int64_t>(pc) + (imm19 << 2));
            if (target_addr >= orig_pc && target_addr <= prologue_end && ((target_addr - orig_pc) & 3u) == 0) {
                local_patches.push_back({res.trampoline_code.size(),
                                         static_cast<size_t>((target_addr - orig_pc) / 4u),
                                         LocalPatchKind::Cbz});
                append_u32(res.trampoline_code, insn & 0xFF00001Fu);
            } else {
                // Flip op bit [24] (CBZ <-> CBNZ) to skip 16-byte abs jump (+5 instructions = +20 bytes)
                const uint32_t inv_base = (insn & 0xFF00001Fu) ^ 0x01000000u;
                append_u32(res.trampoline_code, inv_base | (5u << 5));
                append_abs_jump(res.trampoline_code, target_addr);
            }
            ++res.relocated_count;
            continue;
        }

        // 8. TBZ / TBNZ Rt, #bit, imm14: [30:25]=011011
        if ((insn & 0x7E000000u) == 0x36000000u) {
            const int64_t imm14 = sign_extend((insn >> 5) & 0x3FFFu, 14);
            const uint64_t target_addr = static_cast<uint64_t>(static_cast<int64_t>(pc) + (imm14 << 2));
            if (target_addr >= orig_pc && target_addr <= prologue_end && ((target_addr - orig_pc) & 3u) == 0) {
                local_patches.push_back({res.trampoline_code.size(),
                                         static_cast<size_t>((target_addr - orig_pc) / 4u),
                                         LocalPatchKind::Tbz});
                append_u32(res.trampoline_code, insn & 0xFFF8001Fu);
            } else {
                // Flip op bit [24] (TBZ <-> TBNZ) to skip 16-byte abs jump (+5 instructions = +20 bytes)
                const uint32_t inv_base = (insn & 0xFFF8001Fu) ^ 0x01000000u;
                append_u32(res.trampoline_code, inv_base | (5u << 5));
                append_abs_jump(res.trampoline_code, target_addr);
            }
            ++res.relocated_count;
            continue;
        }

        // 9. Standard position-independent instruction -> copy verbatim
        append_u32(res.trampoline_code, insn);
    }

    insn_offsets[4] = res.trampoline_code.size();

    // Pass 2: resolve intra-prologue branch displacements
    for (const auto& lp : local_patches) {
        const int64_t delta_insns =
            (static_cast<int64_t>(insn_offsets[lp.dst_index]) - static_cast<int64_t>(lp.emit_offset)) / 4;
        uint32_t word = 0;
        std::memcpy(&word, res.trampoline_code.data() + lp.emit_offset, 4);
        if (lp.kind == LocalPatchKind::Tbz) {
            word |= (static_cast<uint32_t>(delta_insns) & 0x3FFFu) << 5;
        } else {
            word |= (static_cast<uint32_t>(delta_insns) & 0x7FFFFu) << 5;
        }
        std::memcpy(res.trampoline_code.data() + lp.emit_offset, &word, 4);
    }

    // Jump back to orig_pc + 16
    append_abs_jump(res.trampoline_code, orig_pc + kPatchBytes);

    if (res.trampoline_code.size() > kMaxTrampolineBytes) {
        res.error = "Relocated trampoline exceeded slot capacity";
        res.trampoline_code.clear();
        return res;
    }

    res.ok = true;
    return res;
}

} // namespace ark::core
