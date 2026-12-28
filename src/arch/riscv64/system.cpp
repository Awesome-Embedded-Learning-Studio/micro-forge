/**
 * @file system.cpp
 * @brief Supervisor traps, CSRs and the cppos SBI subset.
 * @version 0.1.0
 */
#include "micro_forge/arch/riscv64/cpu.hpp"
#include "micro_forge/base/run_result.hpp"

#include <cstdint>
#include <expected>

namespace micro_forge::arch::riscv64 {

void Cpu::trap(Trap event) {
    const auto vector = regs_.stvec & ~3ULL;
    if (vector == 0) {
        stop_.reason = event.cause == 2 ? StopReason::kDecodeError : StopReason::kFault;
        stop_.code = event.value;
        stop_.detail = event.cause;
        return;
    }
    regs_.sepc = regs_.pc;
    regs_.scause = event.cause;
    regs_.stval = event.value;
    const auto saved = (regs_.sstatus & kSie) != 0 ? kSpie : 0;
    regs_.sstatus =
        (regs_.sstatus & ~(kSie | kSpie | kSpp)) | saved | (regs_.supervisor ? kSpp : 0);
    regs_.supervisor = true;
    regs_.pc = vector;
    if ((regs_.stvec & 3U) == 1 && (event.cause & kInterrupt) != 0) {
        regs_.pc += 4U * (event.cause & ~kInterrupt);
    }
}

void Cpu::firmware() {
    auto& arg = regs_.x[10];
    switch (regs_.x[17]) {
    case 1:
        // OpenSBI expands LF to CRLF on its legacy console.
        if (static_cast<uint8_t>(arg) == '\n') {
            serial_.transmit('\r');
        }
        serial_.transmit(static_cast<uint8_t>(arg));
        arg = 0;
        return;
    case 2:
        arg = serial_.rx_ready() ? serial_.read_rx() : UINT64_MAX;
        return;
    case 8:
        stop_.reason = StopReason::kExited;
        return;
    case 0x54494D45:
        if (regs_.x[16] == 0) {
            deadline_ = arg;
            arg = 0;
            regs_.x[11] = 0;
            return;
        }
        break;
    default:
        break;
    }
    arg = UINT64_MAX - 1U; // SBI_ERR_NOT_SUPPORTED
}

Cpu::Result Cpu::system(uint32_t insn, uint64_t& next) {
    if ((insn & 0x7000U) != 0) {
        return csr(insn);
    }
    if (insn == 0x00100073U) {
        return std::unexpected(Trap{.cause = 3, .value = regs_.pc});
    }
    if (insn == 0x73U) {
        if (!regs_.supervisor) {
            return std::unexpected(Trap{.cause = 8, .value = 0});
        }
        firmware();
        return 0;
    }
    if (!regs_.supervisor) {
        return std::unexpected(kIllegal);
    }
    if ((insn & 0xFE007FFFU) == 0x12000073U) {
        return 0; // SFENCE.VMA: the walker does not cache translations.
    }
    if (insn == 0x10200073U) {
        regs_.supervisor = (regs_.sstatus & kSpp) != 0;
        const auto enabled = (regs_.sstatus & kSpie) != 0 ? kSie : 0;
        regs_.sstatus = (regs_.sstatus & ~(kSpp | kSie)) | kSpie | enabled;
        next = regs_.sepc;
        return 0;
    }
    if (insn == 0x10500073U) {
        // WFI wakes for a locally enabled interrupt even with global SIE clear.
        // Skip the idle time, not the retired-instruction counter, and yield to JS.
        if ((regs_.sie & kTimer) != 0 && deadline_ != UINT64_MAX && regs_.time < deadline_) {
            regs_.time = deadline_;
            phase_ = 0;
        }
        yield_ = true;
        return 0;
    }
    return std::unexpected(kIllegal);
}

Cpu::Result Cpu::csr(uint32_t insn) {
    const auto index = insn >> 20U;
    const auto op = (insn >> 12U) & 3U;
    const auto source = (insn >> 15U) & 31U;
    const bool write = op == 1 || source != 0;
    if (op == 0 || (!regs_.supervisor && (index != 0xC01 || (regs_.scounteren & 2U) == 0))) {
        return std::unexpected(kIllegal);
    }
    uint64_t* slot = nullptr;
    uint64_t mask = UINT64_MAX;
    uint64_t fixed = 0;
    switch (index) {
    case 0x100:
        slot = &regs_.sstatus;
        mask = kSie | kSpie | kSpp | kSum | kMxr;
        fixed = 2ULL << 32U; // UXL = 64 bits
        break;
    case 0x104:
        slot = &regs_.sie;
        mask = kTimer;
        break;
    case 0x105:
        slot = &regs_.stvec;
        break;
    case 0x106:
        slot = &regs_.scounteren;
        mask = 2;
        break;
    case 0x140:
        slot = &regs_.sscratch;
        break;
    case 0x141:
        slot = &regs_.sepc;
        mask = ~1ULL;
        break;
    case 0x142:
        slot = &regs_.scause;
        break;
    case 0x143:
        slot = &regs_.stval;
        break;
    case 0x144:
        return regs_.time >= deadline_ ? kTimer : 0; // STIP is read-only.
    case 0x180:
        slot = &regs_.satp;
        break;
    case 0xC01:
        if (write) {
            return std::unexpected(kIllegal);
        }
        return regs_.time;
    default:
        return std::unexpected(kIllegal);
    }
    const auto old = *slot | fixed;
    if (write) {
        const auto src = (insn & 0x4000U) != 0 ? source : regs_.x[source];
        auto value = src;
        if (op != 1) {
            value = op == 2 ? old | src : old & ~src;
        }
        if (index == 0x180 && (value >> 60U) != 0 && (value >> 60U) != 8) {
            return old;
        }
        *slot = value & mask;
        if (index == 0x105 && (value & 3U) > 1) {
            *slot &= ~3ULL;
        }
    }
    return old;
}

} // namespace micro_forge::arch::riscv64
