/**
 * @file test_compressed.cpp
 * @brief Integer RV64C expansion and illegal instruction tests.
 */

#include <gtest/gtest.h>

#include "micro_forge/arch/riscv64/compressed.hpp"

namespace {

using micro_forge::arch::riscv64::decompress;

// Assemble the C mnemonic with llvm-mc -triple=riscv64 -mattr=+c, then
// assemble its expansion with .option norvc to obtain the independent words.
TEST(Rv64Compressed, CompactRegisterLoadsAndStores) {
    EXPECT_EQ(decompress(0x4574), 0x04C52683U); // lw a3, 76(a0)
    EXPECT_EQ(decompress(0x6668), 0x0C863503U); // ld a0, 200(a2)
    EXPECT_EQ(decompress(0xD84C), 0x02B42A23U); // sw a1, 52(s0)
    EXPECT_EQ(decompress(0xF750), 0x0AC73423U); // sd a2, 168(a4)
}

TEST(Rv64Compressed, StackPointerOffsets) {
    EXPECT_EQ(decompress(0x0DCC), 0x2D410593U); // addi a1, sp, 724
    EXPECT_EQ(decompress(0x7149), 0xE9010113U); // addi sp, sp, -368
    EXPECT_EQ(decompress(0x5BBA), 0x0AC12B83U); // lw s7, 172(sp)
    EXPECT_EQ(decompress(0x6A76), 0x15813A03U); // ld s4, 344(sp)
    EXPECT_EQ(decompress(0xCBF6), 0x0DD12A23U); // sw t4, 212(sp)
    EXPECT_EQ(decompress(0xF74E), 0x1B313423U); // sd s3, 424(sp)
}

TEST(Rv64Compressed, SignedImmediatesAndSixBitShifts) {
    EXPECT_EQ(decompress(0x1695), 0xFE568693U); // addi a3, a3, -27
    EXPECT_EQ(decompress(0x2701), 0x0007071BU); // addiw a4, a4, 0
    EXPECT_EQ(decompress(0x5781), 0xFE000793U); // addi a5, zero, -32
    EXPECT_EQ(decompress(0x7949), 0xFFFF2937U); // lui s2, 0xffff2
    EXPECT_EQ(decompress(0x903D), 0x02F45413U); // srli s0, s0, 47
    EXPECT_EQ(decompress(0x94FD), 0x43F4D493U); // srai s1, s1, 63
    EXPECT_EQ(decompress(0x1CB6), 0x02DC9C93U); // slli s9, s9, 45
    EXPECT_EQ(decompress(0x9A6D), 0xFFB67613U); // andi a2, a2, -5
}

TEST(Rv64Compressed, RegisterArithmetic) {
    EXPECT_EQ(decompress(0x8D0D), 0x40B50533U); // sub a0, a0, a1
    EXPECT_EQ(decompress(0x8D2D), 0x00B54533U); // xor a0, a0, a1
    EXPECT_EQ(decompress(0x8D4D), 0x00B56533U); // or a0, a0, a1
    EXPECT_EQ(decompress(0x8D6D), 0x00B57533U); // and a0, a0, a1
    EXPECT_EQ(decompress(0x9D0D), 0x40B5053BU); // subw a0, a0, a1
    EXPECT_EQ(decompress(0x9D2D), 0x00B5053BU); // addw a0, a0, a1
    EXPECT_EQ(decompress(0x8846), 0x01100833U); // add a6, zero, a7 (C.MV)
    EXPECT_EQ(decompress(0x92A6), 0x009282B3U); // add t0, t0, s1
}

TEST(Rv64Compressed, RelativeBranchesAndJumps) {
    EXPECT_EQ(decompress(0xA399), 0x5460006FU); // jal zero, 1350
    EXPECT_EQ(decompress(0xBAD5), 0x9F5FF06FU); // jal zero, -1548
    EXPECT_EQ(decompress(0xB001), 0x801FF06FU); // jal zero, -2048
    EXPECT_EQ(decompress(0xFCB9), 0xF4049FE3U); // bne s1, zero, -162
    EXPECT_EQ(decompress(0xCB79), 0x0C070B63U); // beq a4, zero, 214
    EXPECT_EQ(decompress(0xD381), 0xF00780E3U); // beq a5, zero, -256
}

TEST(Rv64Compressed, IndirectJumpsAndBreakpoint) {
    EXPECT_EQ(decompress(0x8282), 0x00028067U); // jalr zero, 0(t0)
    EXPECT_EQ(decompress(0x9F02), 0x000F00E7U); // jalr ra, 0(t5)
    EXPECT_EQ(decompress(0x9002), 0x00100073U); // ebreak
}

TEST(Rv64Compressed, NopAndIntegerHintsRemainLegal) {
    EXPECT_EQ(decompress(0x0001), 0x00000013U); // C.NOP
    EXPECT_EQ(decompress(0x0005), 0x00100013U); // C.NOP with nonzero immediate
    EXPECT_EQ(decompress(0x0081), 0x00008093U); // C.ADDI ra, 0
    EXPECT_EQ(decompress(0x4005), 0x00100013U); // C.LI zero, 1
    EXPECT_EQ(decompress(0x6005), 0x00001037U); // C.LUI zero, 1
    EXPECT_EQ(decompress(0x8001), 0x00045413U); // C.SRLI s0, 0
    EXPECT_EQ(decompress(0x8401), 0x40045413U); // C.SRAI s0, 0
    EXPECT_EQ(decompress(0x0082), 0x00009093U); // C.SLLI ra, 0
    EXPECT_EQ(decompress(0x0006), 0x00101013U); // C.SLLI zero, 1
    EXPECT_EQ(decompress(0x8006), 0x00100033U); // C.MV zero, ra
    EXPECT_EQ(decompress(0x9006), 0x00100033U); // C.ADD zero, ra
}

TEST(Rv64Compressed, ReservedFormsAreNotHints) {
    EXPECT_FALSE(decompress(0x0000)); // all zero
    EXPECT_FALSE(decompress(0x001C)); // C.ADDI4SPN with zero offset
    EXPECT_FALSE(decompress(0x8000)); // reserved quadrant zero group
    EXPECT_FALSE(decompress(0x2005)); // C.ADDIW zero, 1
    EXPECT_FALSE(decompress(0x6001)); // C.LUI zero, 0
    EXPECT_FALSE(decompress(0x6181)); // C.LUI gp, 0
    EXPECT_FALSE(decompress(0x6101)); // C.ADDI16SP with zero immediate
    EXPECT_FALSE(decompress(0x9D4D)); // reserved word arithmetic selectors
    EXPECT_FALSE(decompress(0x9D6D));
    EXPECT_FALSE(decompress(0x4006)); // C.LWSP zero
    EXPECT_FALSE(decompress(0x6006)); // C.LDSP zero
    EXPECT_FALSE(decompress(0x8002)); // C.JR zero
}

TEST(Rv64Compressed, RejectsFloatingPointAndLongerInstructions) {
    EXPECT_FALSE(decompress(0x2000)); // C.FLD
    EXPECT_FALSE(decompress(0xA000)); // C.FSD
    EXPECT_FALSE(decompress(0x2002)); // C.FLDSP
    EXPECT_FALSE(decompress(0xA002)); // C.FSDSP
    EXPECT_FALSE(decompress(0x0013)); // low halfword of ADDI
    EXPECT_FALSE(decompress(0xFFFF));
}

} // namespace
