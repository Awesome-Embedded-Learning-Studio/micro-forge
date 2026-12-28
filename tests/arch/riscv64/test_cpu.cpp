/**
 * @file test_cpu.cpp
 * @brief RV64 instruction, trap, timer and physical memory boundary tests.
 */
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>

#include "micro_forge/arch/riscv64/cpu.hpp"
#include "micro_forge/base/run_result.hpp"
#include "micro_forge/device/base/uart.hpp"
#include "micro_forge/kernel/le_access.hpp"
#include "micro_forge/machine_model.hpp"
#include "micro_forge/machines/cppos_virt.hpp"

namespace {
using micro_forge::StopReason;
using micro_forge::arch::riscv64::Cpu;
using micro_forge::kernel::get_le32;
using micro_forge::kernel::put_le16;
using micro_forge::kernel::put_le32;
using micro_forge::kernel::put_le64;
using micro_forge::machines::CpposVirt;
static_assert(micro_forge::MachineModel<CpposVirt> && micro_forge::ConsoleMachine<CpposVirt> &&
              micro_forge::SerialInputMachine<CpposVirt>);

class Rv64 : public testing::Test {
protected:
    static constexpr uint64_t kBase = CpposVirt::kBase;
    std::array<uint8_t, 32768> ram_{};
    micro_forge::device::UartCore serial_{128};
    Cpu cpu_{ram_, kBase, serial_};
    const micro_forge::arch::riscv64::Registers& regs_ = cpu_.registers();

    void program(std::initializer_list<uint32_t> words) {
        cpu_.reset(kBase, kBase + 0x100);
        size_t offset = 0;
        for (auto const word : words) {
            put_le32(&ram_[offset], word);
            offset += 4;
        }
    }
};

TEST_F(Rv64, CompressedLinkAndUnalignedInstructionFetch) {
    cpu_.reset(kBase, kBase + 6);
    put_le16(ram_.data(), 0x9102);  // c.jalr sp
    put_le32(&ram_[6], 0xFFF00013); // addi zero,zero,-1
    EXPECT_EQ(cpu_.run(2).pc, kBase + 10);
    EXPECT_EQ(regs_.x[1], kBase + 2);
    EXPECT_EQ(regs_.x[0], 0U);
    EXPECT_EQ(regs_.icount, 2U);
}

TEST_F(Rv64, FirmwareConsoleAndLatchedShutdown) {
    std::string text;
    serial_.set_output([&text](uint8_t byte) { text.push_back(static_cast<char>(byte)); });
    program({0x00200893, 0x73, 0x73, 0x00100893, 0x73, 0x00800893, 0x73});
    EXPECT_EQ(cpu_.run(2).reason, StopReason::kBudgetExhausted);
    EXPECT_EQ(regs_.x[10], UINT64_MAX);
    serial_.inject_rx('\n');
    EXPECT_EQ(cpu_.run(10).reason, StopReason::kExited);
    EXPECT_EQ(text, "\r\n");
    EXPECT_EQ(cpu_.run(10).reason, StopReason::kExited);
    EXPECT_EQ(regs_.icount, 7U);
}

TEST_F(Rv64, WordReservationIsConsumedByStoreConditional) {
    // lr.w t0,(sp) / sc.w t1,zero,(sp) / sc.w t2,t0,(sp)
    program({0x100122AF, 0x1801232F, 0x185123AF});
    put_le32(&ram_[0x100], 0x80000001U);
    EXPECT_EQ(cpu_.run(3).pc, kBase + 12);
    EXPECT_EQ(regs_.x[5], 0xFFFFFFFF80000001ULL);
    EXPECT_EQ(regs_.x[6], 0U);
    EXPECT_EQ(regs_.x[7], 1U);
    EXPECT_EQ(get_le32(&ram_[0x100]), 0U);
}

TEST_F(Rv64, AmoMinWordUsesSignedLowHalfAndExtendsOldValue) {
    program({0xFFF00313, 0x806122AF}); // li t1,-1 / amomin.w t0,t1,(sp)
    put_le32(&ram_[0x100], 42);
    EXPECT_EQ(cpu_.run(2).pc, kBase + 8);
    EXPECT_EQ(regs_.x[5], 42U);
    EXPECT_EQ(get_le32(&ram_[0x100]), UINT32_MAX);
}

TEST_F(Rv64, ReservedAtomicEncodingIsIllegalEvenWhenAddressIsUnmapped) {
    program({0x2800202F}); // reserved funct5=5, rs1=zero
    const auto result = cpu_.run(1);
    EXPECT_EQ(result.reason, StopReason::kDecodeError);
    EXPECT_EQ(result.code, 0x2800202FU);
    EXPECT_EQ(regs_.icount, 0U);
}

TEST_F(Rv64, UserCannotReadSupervisorRegisters) {
    program({0x10511073, 0x14111073, 0x10200073}); // stvec=sepc=sp, sret
    put_le32(&ram_[0x100], 0x180022F3);            // csrr t0,satp
    EXPECT_EQ(cpu_.run(4).pc, kBase + 0x100);
    EXPECT_TRUE(regs_.supervisor);
    EXPECT_EQ(regs_.scause, 2U);
    EXPECT_EQ(regs_.stval, 0x180022F3U);
    EXPECT_EQ(regs_.icount, 3U);
}

TEST_F(Rv64, UnalignedStoreDoesNotPartiallyWriteRam) {
    program({0x000120A3}); // sw zero,1(sp)
    put_le32(&ram_[0x101], 0x12345678);
    const auto result = cpu_.run(1);
    EXPECT_EQ(result.reason, StopReason::kFault);
    EXPECT_EQ(result.detail, 6U);
    EXPECT_EQ(result.code, kBase + 0x101);
    EXPECT_EQ(get_le32(&ram_[0x101]), 0x12345678U);
}

TEST_F(Rv64, TimeDoesNotRoundEachSliceAndIsReadOnly) {
    program({0x0000006F}); // j .
    EXPECT_EQ(cpu_.run(24).pc, kBase);
    EXPECT_EQ(regs_.time, 0U);
    EXPECT_EQ(cpu_.run(1).pc, kBase);
    EXPECT_EQ(regs_.time, 1U);
    put_le32(ram_.data(), 0xC01022F3); // rdtime t0
    put_le32(&ram_[4], 0xC0101073);    // csrw time,zero
    EXPECT_EQ(cpu_.run(2).reason, StopReason::kDecodeError);
    EXPECT_EQ(regs_.x[5], 1U);
    EXPECT_EQ(regs_.icount, 26U);
}

TEST_F(Rv64, TimerWakesWfiBeforeGlobalEnableAndUsesVectoredTrap) {
    program({
        0x00110293,
        0x10529073, // stvec = sp | 1
        0x544958B7,
        0xD4588893,
        0x06400513,
        0x73, // TIME(100)
        0x02000293,
        0x10429073,
        0x10500073, // enable STIE, WFI
        0x10016073,
    }); // csrsi sstatus,2
    put_le32(&ram_[0x114], 0x13);
    EXPECT_EQ(cpu_.run(1000).pc, kBase + 36);
    EXPECT_EQ(regs_.icount, 9U);
    EXPECT_EQ(regs_.time, 100U);
    EXPECT_EQ(cpu_.run(2).pc, kBase + 0x118);
    EXPECT_EQ(regs_.scause, (1ULL << 63U) | 5U);
    EXPECT_EQ(regs_.sepc, kBase + 40);
    EXPECT_EQ(regs_.sstatus, 0x120U);
}

TEST_F(Rv64, UserEcallIsNotFirmwareShutdown) {
    program({0x10511073, 0x14111073, 0x00800893, 0x10200073}); // stvec=sepc=sp, a7=8, sret
    put_le32(&ram_[0x100], 0x73);
    EXPECT_EQ(cpu_.run(4).pc, kBase + 0x100);
    EXPECT_FALSE(regs_.supervisor);
    EXPECT_EQ(cpu_.run(1).reason, StopReason::kBudgetExhausted);
    EXPECT_EQ(regs_.scause, 8U);
    EXPECT_EQ(regs_.sepc, kBase + 0x100);
    EXPECT_TRUE(regs_.supervisor);
    EXPECT_EQ(regs_.icount, 4U);
}

TEST_F(Rv64, Sv39FetchAcrossUnrelatedPagesAndReadOnlyStoreTrap) {
    // Physical supervisor code is identity mapped through a 2 MiB leaf.
    // U-mode starts at 0x1ffe, with the next halfword on a nonadjacent frame.
    program({
        0x10511073,
        0x000022B7,
        0xFFE28293,
        0x14129073, // stvec=sp, sepc=0x1ffe
        0x00013283,
        0x18029073,
        0x12000073,
        0x10200073,
    }); // satp=*(sp), sfence, sret
    const auto pte = [](uint64_t offset) { return ((kBase + offset) >> 2U) | 1U; };
    put_le64(&ram_[0x100], (8ULL << 60U) | ((kBase + 0x1000) >> 12U));
    put_le64(&ram_[0x1010], pte(0x2000));
    put_le64(&ram_[0x2000], pte(0) | 0xCAU);
    put_le64(&ram_[0x1000], pte(0x3000));
    put_le64(&ram_[0x3000], pte(0x4000));
    put_le64(&ram_[0x4008], pte(0x5000) | 0xDAU);
    put_le64(&ram_[0x4010], pte(0x7000) | 0xDAU);
    put_le16(&ram_[0x5FFE], 0x22B7);
    put_le16(&ram_[0x7000], 0x0000);     // lui t0,0x2
    put_le32(&ram_[0x7002], 0x0002A023); // sw zero,0(t0)
    EXPECT_EQ(cpu_.run(9).pc, 0x2002U);
    EXPECT_EQ(regs_.x[5], 0x2000U);
    EXPECT_EQ(cpu_.run(1).pc, kBase + 0x100);
    EXPECT_EQ(regs_.scause, 15U);
    EXPECT_EQ(regs_.stval, 0x2000U);
    EXPECT_EQ(regs_.sepc, 0x2002U);
    EXPECT_TRUE(regs_.supervisor);
}

TEST_F(Rv64, SecondHalfwordOutsideRamReportsItsAddress) {
    cpu_.reset(kBase + ram_.size() - 2);
    put_le16(&ram_[ram_.size() - 2], 0x0013);
    const auto result = cpu_.run(1);
    EXPECT_EQ(result.reason, StopReason::kFault);
    EXPECT_EQ(result.code, kBase + ram_.size());
    EXPECT_EQ(result.detail, 1U);
    EXPECT_EQ(regs_.icount, 0U);
}

} // namespace
