/// @file test_alu.cpp
/// @brief RV64I/M arithmetic results and exhaustive function-field checks.

#include "micro_forge/arch/riscv64/alu.hpp"

#include <cstdint>
#include <gtest/gtest.h>

namespace {

using micro_forge::arch::riscv64::alu;

constexpr std::uint64_t kOnes = ~0ULL;
constexpr std::uint64_t kMin = 1ULL << 63U;
constexpr std::uint64_t kWordMin = 0xFFFFFFFF80000000ULL;

// Nonzero register fields exercise the boundaries next to opcode and funct3.
constexpr std::uint32_t imm(std::uint32_t opcode, std::uint32_t funct3, std::uint32_t bits) {
    return (bits << 20U) | (31U << 15U) | (funct3 << 12U) | (31U << 7U) | opcode;
}

constexpr std::uint32_t reg(std::uint32_t opcode, std::uint32_t funct3, std::uint32_t funct7 = 0) {
    return imm(opcode, funct3, (funct7 << 5U) | 31U);
}

TEST(Rv64Alu, ImmediateSignExtensionAndComparisons) {
    EXPECT_EQ(alu(imm(0x13, 0, 0xFFF), 0, 42), kOnes);
    EXPECT_EQ(alu(imm(0x13, 0, 0x800), 2048, 42), 0U);
    EXPECT_EQ(alu(imm(0x13, 0, 0x7FF), 1, 42), 2048U);
    EXPECT_EQ(alu(imm(0x13, 2, 0xFFF), 0, 42), 0U);
    EXPECT_EQ(alu(imm(0x13, 3, 0xFFF), kMin, 42), 1U);
    EXPECT_EQ(alu(imm(0x13, 4, 0xFFF), kMin, 42), kMin - 1U);
    EXPECT_EQ(alu(imm(0x13, 6, 0x800), 1, 42), 0xFFFFFFFFFFFFF801ULL);
    EXPECT_EQ(alu(imm(0x13, 7, 0x800), kOnes, 42), 0xFFFFFFFFFFFFF800ULL);
    EXPECT_EQ(alu(imm(0x1B, 0, 1), 0x123456787FFFFFFFULL, 42), kWordMin);
}

TEST(Rv64Alu, ImmediateShiftsUseSixOrFiveBits) {
    EXPECT_EQ(alu(imm(0x13, 1, 63), 1, 0), kMin);
    EXPECT_EQ(alu(imm(0x13, 5, 63), kMin, 0), 1U);
    EXPECT_EQ(alu(imm(0x13, 5, 0x43F), kMin, 0), kOnes);
    EXPECT_EQ(alu(imm(0x1B, 1, 31), 1, 0), kWordMin);
    EXPECT_EQ(alu(imm(0x1B, 5, 31), kWordMin, 0), 1U);
    EXPECT_EQ(alu(imm(0x1B, 5, 0x41F), 0x80000000U, 0), kOnes);
}

TEST(Rv64Alu, RegistersWrapAndMaskShiftCounts) {
    EXPECT_EQ(alu(reg(0x33, 0), kOnes, 1), 0U);
    EXPECT_EQ(alu(reg(0x33, 0, 0x20), kMin, 1), kMin - 1U);
    EXPECT_EQ(alu(reg(0x33, 1), 1, kOnes), kMin);
    EXPECT_EQ(alu(reg(0x33, 2), kMin, 0), 1U);
    EXPECT_EQ(alu(reg(0x33, 3), kMin, 0), 0U);
    EXPECT_EQ(alu(reg(0x33, 4), 0x55, 0x0F), 0x5AU);
    EXPECT_EQ(alu(reg(0x33, 5), kMin, 64), kMin);
    EXPECT_EQ(alu(reg(0x33, 5, 0x20), kMin, 65), 0xC000000000000000ULL);
    EXPECT_EQ(alu(reg(0x33, 6), 0x55, 0x0F), 0x5FU);
    EXPECT_EQ(alu(reg(0x33, 7), 0x55, 0x0F), 5U);
    EXPECT_EQ(alu(reg(0x3B, 0), 0x7FFFFFFF, 1), kWordMin);
    EXPECT_EQ(alu(reg(0x3B, 0, 0x20), 0, 1), kOnes);
    EXPECT_EQ(alu(reg(0x3B, 1), 1, 63), kWordMin);
    EXPECT_EQ(alu(reg(0x3B, 5), kOnes, 33), 0x7FFFFFFFU);
    EXPECT_EQ(alu(reg(0x3B, 5, 0x20), 0x80000000U, 33), 0xFFFFFFFFC0000000ULL);
}

TEST(Rv64Alu, MultiplyCrossTermCarriesAndSignedness) {
    constexpr auto lhs = 0xFEDCBA98ABCDEF01ULL;
    constexpr auto rhs = 0x89ABCDEF01234567ULL;
    EXPECT_EQ(alu(reg(0x33, 0, 1), lhs, rhs), 0xA0F673C14F696E67ULL);
    EXPECT_EQ(alu(reg(0x33, 1, 1), lhs, rhs), 0x0086A1C95D9B332AULL);
    EXPECT_EQ(alu(reg(0x33, 2, 1), lhs, rhs), 0xFF635C620969222BULL);
    EXPECT_EQ(alu(reg(0x33, 3, 1), lhs, rhs), 0x890F2A510A8C6792ULL);
    EXPECT_EQ(alu(reg(0x33, 1, 1), kMin, 2), kOnes);
    EXPECT_EQ(alu(reg(0x33, 2, 1), 2, kMin), 1U);
    EXPECT_EQ(alu(reg(0x33, 3, 1), kOnes, kOnes), kOnes - 1U);
    EXPECT_EQ(alu(reg(0x3B, 0, 1), 0x40000000, 2), kWordMin);
}

TEST(Rv64Alu, QuotientsTruncateTowardZeroAndRemaindersFollowDividend) {
    EXPECT_EQ(alu(reg(0x33, 4, 1), 0ULL - 7U, 3), 0ULL - 2U);
    EXPECT_EQ(alu(reg(0x33, 6, 1), 0ULL - 7U, 3), kOnes);
    EXPECT_EQ(alu(reg(0x33, 5, 1), kOnes, kMin), 1U);
    EXPECT_EQ(alu(reg(0x33, 7, 1), kOnes, kMin), kMin - 1U);
    EXPECT_EQ(alu(reg(0x3B, 4, 1), 7, 0xFFFFFFFDU), 0ULL - 2U);
    EXPECT_EQ(alu(reg(0x3B, 6, 1), 7, 0xFFFFFFFDU), 1U);
    EXPECT_EQ(alu(reg(0x3B, 5, 1), 0x80000000U, 1), kWordMin);
    EXPECT_EQ(alu(reg(0x3B, 7, 1), 0x80000000U, kOnes), kWordMin);
}

TEST(Rv64Alu, DivideByZeroAndSignedOverflowDoNotTrap) {
    for (std::uint32_t f = 4; f <= 7; ++f) {
        EXPECT_EQ(alu(reg(0x33, f, 1), kMin, 0), f < 6 ? kOnes : kMin);
        EXPECT_EQ(alu(reg(0x3B, f, 1), 0x80000000U, kMin), f < 6 ? kOnes : kWordMin);
    }
    EXPECT_EQ(alu(reg(0x33, 4, 1), kMin, kOnes), kMin);
    EXPECT_EQ(alu(reg(0x33, 6, 1), kMin, kOnes), 0U);
    EXPECT_EQ(alu(reg(0x3B, 4, 1), 0x80000000U, 0xFFFFFFFFU), kWordMin);
    EXPECT_EQ(alu(reg(0x3B, 6, 1), 0x80000000U, 0xFFFFFFFFU), 0U);
}

TEST(Rv64Alu, OnlyAcceptsArithmeticOpcodesAndDefinedRegisterFunctions) {
    for (std::uint32_t op = 0; op < 128; ++op) {
        EXPECT_EQ(alu(op, 0, 0).has_value(), op == 0x13 || op == 0x1B || op == 0x33 || op == 0x3B);
    }
    // Bit n in each mask means funct3=n is defined at this funct7.
    for (std::uint32_t f = 0; f < 128; ++f) {
        std::uint32_t full = 0;
        std::uint32_t word = 0;
        if (f == 0U) {
            full = 0xFF;
            word = 0x23;
        } else if (f == 1U) {
            full = 0xFF;
            word = 0xF1;
        } else if (f == 0x20U) {
            full = 0x21;
            word = 0x21;
        }
        for (std::uint32_t n = 0; n < 8; ++n) {
            EXPECT_EQ(alu(reg(0x33, n, f), 0, 0).has_value(), (full & (1U << n)) != 0U);
            EXPECT_EQ(alu(reg(0x3B, n, f), 0, 0).has_value(), (word & (1U << n)) != 0U);
        }
    }
}

TEST(Rv64Alu, OnlyAcceptsDefinedImmediateFunctions) {
    for (std::uint32_t bits = 0; bits < 4096; ++bits) {
        for (std::uint32_t n = 0; n < 8; ++n) {
            const bool arithmetic = bits >= 0x400U && n == 5U;
            const bool shift = n == 1U || n == 5U;
            const bool full = !shift || bits < 64U || (arithmetic && bits < 0x440U);
            const bool word = n == 0U || (shift && bits < 32U) || (arithmetic && bits < 0x420U);
            EXPECT_EQ(alu(imm(0x13, n, bits), 0, 0).has_value(), full);
            EXPECT_EQ(alu(imm(0x1B, n, bits), 0, 0).has_value(), word);
        }
    }
}

} // namespace
