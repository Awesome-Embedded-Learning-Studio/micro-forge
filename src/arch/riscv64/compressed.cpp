/**
 * @file compressed.cpp
 * @brief Translate the three RV64C quadrants into ordinary RV64 instructions.
 */

#include "micro_forge/arch/riscv64/compressed.hpp"

#include <array>
#include <cstdint>
#include <optional>

namespace micro_forge::arch::riscv64 {
namespace {

using Word = std::uint32_t;
using Expansion = std::optional<Word>;

// All immediate assembly stays unsigned, including negative displacements.
constexpr Word sign_extend(Word value, Word width) noexcept {
    const Word sign = 1U << (width - 1U);
    return (value ^ sign) - sign;
}

// The base encoding supplies the opcode and any fixed funct bits.
constexpr Word i_type(Word base, Word rd, Word rs1, Word imm) noexcept {
    return base | (rd << 7U) | (rs1 << 15U) | (imm << 20U);
}

constexpr Word r_type(Word base, Word rd, Word rs1, Word rs2) noexcept {
    return base | (rd << 7U) | (rs1 << 15U) | (rs2 << 20U);
}

constexpr Word store(Word base, Word rs1, Word rs2, Word offset) noexcept {
    return r_type(base, offset & 31U, rs1, rs2) | ((offset >> 5U) << 25U);
}

struct Compressed {
    Word insn;

    // Inclusive bit indices as in the compressed format diagrams.
    [[nodiscard]] Word bits(Word high, Word low) const noexcept {
        return (insn >> low) & ((1U << (high - low + 1U)) - 1U);
    }

    [[nodiscard]] Word bit(Word index) const noexcept { return (insn >> index) & 1U; }

    [[nodiscard]] Expansion quadrant_zero() const noexcept {
        const Word base = 8U + bits(9, 7);
        const Word reg = 8U + bits(4, 2);
        const Word middle = bits(12, 10) << 3U;
        const Word word_offset = (bit(5) << 6U) | middle | (bit(6) << 2U);
        const Word double_offset = (bits(6, 5) << 6U) | middle;
        switch (bits(15, 13)) {
        case 0: { // C.ADDI4SPN
            const Word offset =
                (bits(10, 7) << 6U) | (bits(12, 11) << 4U) | (bit(5) << 3U) | (bit(6) << 2U);
            if (offset == 0) {
                return std::nullopt;
            }
            return i_type(0x13, reg, 2, offset);
        }
        case 2: // C.LW
            return i_type(0x2003, reg, base, word_offset);
        case 3: // C.LD
            return i_type(0x3003, reg, base, double_offset);
        case 6: // C.SW
            return store(0x2023, base, reg, word_offset);
        case 7: // C.SD
            return store(0x3023, base, reg, double_offset);
        default:
            return std::nullopt;
        }
    }

    [[nodiscard]] Expansion arithmetic(Word imm6) const noexcept {
        const Word rd = 8U + bits(9, 7);
        switch (bits(11, 10)) {
        case 0: // C.SRLI
            return i_type(0x5013, rd, rd, imm6);
        case 1: // C.SRAI
            return i_type(0x40005013, rd, rd, imm6);
        case 2: // C.ANDI
            return i_type(0x7013, rd, rd, sign_extend(imm6, 6));
        default: {
            // Bit 12 and bits 6:5 select SUB, XOR, OR, AND, SUBW, ADDW.
            static constexpr std::array<Word, 6> operations = {
                0x40000033, 0x4033, 0x6033, 0x7033, 0x4000003B, 0x3B,
            };
            const Word op = (bit(12) << 2U) | bits(6, 5);
            if (op >= operations.size()) {
                return std::nullopt;
            }
            return r_type(operations[op], rd, rd, 8U + bits(4, 2));
        }
        }
    }

    [[nodiscard]] Word jump() const noexcept {
        const Word offset = (bit(12) << 11U) | (bit(8) << 10U) | (bits(10, 9) << 8U) |
                            (bit(6) << 7U) | (bit(7) << 6U) | (bit(2) << 5U) | (bit(11) << 4U) |
                            (bits(5, 3) << 1U);
        const Word imm = sign_extend(offset, 12);
        // JAL x0: imm[20|10:1|11|19:12].
        return 0x6FU | ((imm & 0x100000U) << 11U) | ((imm & 0x7FEU) << 20U) |
               ((imm & 0x800U) << 9U) | (imm & 0xFF000U);
    }

    [[nodiscard]] Word branch() const noexcept {
        const Word offset = (bit(12) << 8U) | (bits(6, 5) << 6U) | (bit(2) << 5U) |
                            (bits(11, 10) << 3U) | (bits(4, 3) << 1U);
        const Word imm = sign_extend(offset, 9);
        // BEQ/BNE rs1, x0: imm[12|10:5] and imm[4:1|11].
        return 0x63U | (bit(13) << 12U) | ((8U + bits(9, 7)) << 15U) | ((imm & 0x1000U) << 19U) |
               ((imm & 0x7E0U) << 20U) | ((imm & 0x1EU) << 7U) | ((imm & 0x800U) >> 4U);
    }

    [[nodiscard]] Expansion quadrant_one() const noexcept {
        const Word rd = bits(11, 7);
        const Word imm6 = (bit(12) << 5U) | bits(6, 2);
        const Word imm = sign_extend(imm6, 6);
        switch (bits(15, 13)) {
        case 0: // C.ADDI, C.NOP and hints
            return i_type(0x13, rd, rd, imm);
        case 1: // C.ADDIW (not the RV32 C.JAL)
            if (rd == 0) {
                return std::nullopt;
            }
            return i_type(0x1B, rd, rd, imm);
        case 2: // C.LI
            return i_type(0x13, rd, 0, imm);
        case 3:
            if (imm == 0) {
                return std::nullopt;
            }
            if (rd == 2) { // C.ADDI16SP
                const Word offset = (bit(12) << 9U) | (bits(4, 3) << 7U) | (bit(5) << 6U) |
                                    (bit(2) << 5U) | (bit(6) << 4U);
                return i_type(0x13, rd, rd, sign_extend(offset, 10));
            }
            return 0x37U | (rd << 7U) | (imm << 12U); // C.LUI, including rd=x0 hints
        case 4:
            return arithmetic(imm6);
        case 5:
            return jump();
        default:
            return branch();
        }
    }

    [[nodiscard]] Expansion register_op(Word rd, Word rs2) const noexcept {
        if (rs2 != 0) { // C.MV and C.ADD, including rd=x0 hints
            return r_type(0x33, rd, bit(12) == 0 ? 0 : rd, rs2);
        }
        if (rd != 0) { // C.JR and C.JALR
            return i_type(0x67, bit(12), rd, 0);
        }
        if (bit(12) != 0) {
            return 0x00100073U; // C.EBREAK
        }
        return std::nullopt; // C.JR x0
    }

    [[nodiscard]] Expansion quadrant_two() const noexcept {
        const Word rd = bits(11, 7);
        const Word rs2 = bits(6, 2);
        switch (bits(15, 13)) {
        case 0: // C.SLLI
            return i_type(0x1013, rd, rd, (bit(12) << 5U) | rs2);
        case 2: // C.LWSP
        case 3: // C.LDSP
            if (rd == 0) {
                return std::nullopt;
            }
            if (bit(13) == 0) {
                return i_type(0x2003, rd, 2,
                              (bits(3, 2) << 6U) | (bit(12) << 5U) | (bits(6, 4) << 2U));
            }
            return i_type(0x3003, rd, 2, (bits(4, 2) << 6U) | (bit(12) << 5U) | (bits(6, 5) << 3U));
        case 4:
            return register_op(rd, rs2);
        case 6: // C.SWSP
            return store(0x2023, 2, rs2, (bits(8, 7) << 6U) | (bits(12, 9) << 2U));
        case 7: // C.SDSP
            return store(0x3023, 2, rs2, (bits(9, 7) << 6U) | (bits(12, 10) << 3U));
        default:
            return std::nullopt;
        }
    }
};

} // namespace

std::optional<std::uint32_t> decompress(std::uint16_t insn) noexcept {
    const Compressed instruction{insn};
    switch (instruction.bits(1, 0)) {
    case 0:
        return instruction.quadrant_zero();
    case 1:
        return instruction.quadrant_one();
    case 2:
        return instruction.quadrant_two();
    default:
        return std::nullopt;
    }
}

} // namespace micro_forge::arch::riscv64
