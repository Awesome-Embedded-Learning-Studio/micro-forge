/**
 * @file alu.cpp
 * @brief Decode RV64I/M operand widths and function fields before computing rd.
 */

#include "micro_forge/arch/riscv64/alu.hpp"

#include "micro_forge/kernel/bit.hpp"

#include <cstdint>
#include <limits>
#include <optional>
#include <type_traits>

namespace micro_forge::arch::riscv64 {
namespace {

// Compute only the upper half with 32-bit limbs, including both cross-term carries.
// This works on wasm32 without a compiler-specific 128-bit integer type.
std::uint64_t multiply_high(std::uint64_t lhs, std::uint64_t rhs, std::uint32_t funct3) noexcept {
    const std::uint64_t a = static_cast<std::uint32_t>(lhs);
    const std::uint64_t b = static_cast<std::uint32_t>(rhs);
    const auto ah = lhs >> 32U;
    const auto bh = rhs >> 32U;
    const auto first = (ah * b) + ((a * b) >> 32U);
    const auto second = (a * bh) + static_cast<std::uint32_t>(first);
    auto high = (ah * bh) + (first >> 32U) + (second >> 32U);

    // Interpreting a negative operand as signed subtracts 2^64 from it.
    // MULH signs both, MULHSU only rs1, and MULHU neither.
    if (funct3 != 3U && (lhs >> 63U) != 0U) {
        high -= rhs;
    }
    if (funct3 == 1U && (rhs >> 63U) != 0U) {
        high -= lhs;
    }
    return high;
}

template <typename UInt>
UInt divide(UInt lhs, UInt rhs, std::uint32_t funct3) noexcept {
    const bool remainder = funct3 >= 6U;
    if (rhs == 0U) {
        return remainder ? lhs : std::numeric_limits<UInt>::max();
    }
    if ((funct3 & 1U) != 0U) { // DIVU or REMU
        return remainder ? lhs % rhs : lhs / rhs;
    }
    using Signed = std::make_signed_t<UInt>;
    const auto dividend = static_cast<Signed>(lhs);
    const auto divisor = static_cast<Signed>(rhs);
    // Both / and % are undefined in C++ when the quotient overflows.
    if (dividend == std::numeric_limits<Signed>::min() && divisor == -1) {
        return remainder ? 0U : lhs;
    }
    return static_cast<UInt>(remainder ? dividend % divisor : dividend / divisor);
}

template <typename UInt>
std::optional<UInt> execute(UInt lhs, UInt rhs, std::uint32_t funct3,
                            std::uint32_t funct7) noexcept {
    using Signed = std::make_signed_t<UInt>;
    constexpr auto width = std::numeric_limits<UInt>::digits;
    if (funct7 == 1U) { // M extension
        if (funct3 == 0U) {
            return lhs * rhs;
        }
        if (funct3 >= 4U) {
            return divide(lhs, rhs, funct3);
        }
        if constexpr (width == 64) {
            return multiply_high(lhs, rhs, funct3);
        }
        return std::nullopt; // No MULH variants in OP-32.
    }

    const auto shift = rhs & (width - 1U);
    if (funct7 == 0x20U) {
        if (funct3 == 0U) {
            return lhs - rhs;
        }
        if (funct3 == 5U) {
            // C++20 defines signed right shift as arithmetic shift.
            // NOLINTNEXTLINE(bugprone-signed-bitwise)
            return static_cast<UInt>(static_cast<Signed>(lhs) >> shift);
        }
        return std::nullopt;
    }
    if (funct7 != 0U) {
        return std::nullopt;
    }
    switch (funct3) {
    case 0:
        return lhs + rhs;
    case 1:
        return lhs << shift;
    case 5:
        return lhs >> shift;
    default:
        break;
    }
    if constexpr (width == 64) { // No word forms for comparisons or bitwise logic.
        switch (funct3) {
        case 2:
            return static_cast<Signed>(lhs) < static_cast<Signed>(rhs);
        case 3:
            return lhs < rhs;
        case 4:
            return lhs ^ rhs;
        case 6:
            return lhs | rhs;
        case 7:
            return lhs & rhs;
        default:
            break;
        }
    }
    return std::nullopt;
}

} // namespace

std::optional<std::uint64_t> alu(std::uint32_t insn, std::uint64_t lhs,
                                 std::uint64_t rhs) noexcept {
    const auto opcode = insn & 0x7FU;
    const auto funct3 = (insn >> 12U) & 7U;
    auto funct7 = insn >> 25U;
    const bool word = opcode == 0x1BU || opcode == 0x3BU;
    if (opcode == 0x13U || opcode == 0x1BU) {
        rhs = kernel::bit::sign_extend(insn >> 20U, 12U);
        if (funct3 == 1U || funct3 == 5U) {
            // Bit 25 is shamt[5] only for XLEN shifts. Word shifts reserve it.
            if (!word) {
                funct7 &= ~1U;
            }
            if (funct7 != 0U && (funct3 != 5U || funct7 != 0x20U)) {
                return std::nullopt;
            }
        } else {
            funct7 = 0U; // All twelve bits are immediate data, including for SLTIU.
        }
    } else if (opcode != 0x33U && opcode != 0x3BU) {
        return std::nullopt;
    }

    if (word) {
        const auto result = execute(static_cast<std::uint32_t>(lhs),
                                    static_cast<std::uint32_t>(rhs), funct3, funct7);
        if (!result) {
            return std::nullopt;
        }
        return kernel::bit::sign_extend(*result, 32U);
    }
    return execute(lhs, rhs, funct3, funct7);
}

} // namespace micro_forge::arch::riscv64
