/**
 * @file cpu.cpp
 * @brief RV64 fetch, retirement and control flow.
 * @version 0.1.0
 */
#include "micro_forge/arch/riscv64/cpu.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <expected>
#include <span>

#include "micro_forge/arch/riscv64/alu.hpp"
#include "micro_forge/arch/riscv64/compressed.hpp"
#include "micro_forge/base/run_result.hpp"
#include "micro_forge/device/base/uart.hpp"
#include "micro_forge/kernel/bit.hpp"

namespace micro_forge::arch::riscv64 {
namespace {

using kernel::bit::sign_extend;

bool taken(uint32_t kind, uint64_t lhs, uint64_t rhs) {
    switch (kind) {
    case 0:
        return lhs == rhs;
    case 1:
        return lhs != rhs;
    case 4:
        return std::bit_cast<int64_t>(lhs) < std::bit_cast<int64_t>(rhs);
    case 5:
        return std::bit_cast<int64_t>(lhs) >= std::bit_cast<int64_t>(rhs);
    case 6:
        return lhs < rhs;
    default:
        return lhs >= rhs;
    }
}

} // namespace

Cpu::Cpu(std::span<uint8_t> ram, uint64_t base, device::UartCore& serial,
         uint32_t instructions_per_tick)
    : ram_(ram), base_(base), serial_(serial), divisor_(std::max(1U, instructions_per_tick)) {}

void Cpu::reset(uint64_t entry, uint64_t stack) {
    regs_ = {};
    regs_.pc = entry;
    regs_.x[2] = stack;
    stop_ = {};
    deadline_ = UINT64_MAX;
    phase_ = 0;
    invalidate_reservation();
}

RunResult Cpu::run(uint64_t budget) {
    yield_ = false;
    for (uint64_t i = 0; i < budget && !yield_ && stop_.reason == StopReason::kBudgetExhausted;
         ++i) {
        if (regs_.time >= deadline_ && (regs_.sie & kTimer) != 0 &&
            (!regs_.supervisor || (regs_.sstatus & kSie) != 0)) {
            trap({.cause = kInterrupt | 5U, .value = 0});
            if (stop_.reason != StopReason::kBudgetExhausted) {
                break;
            }
        }
        step();
        if (++phase_ == divisor_) {
            phase_ = 0;
            ++regs_.time;
        }
    }
    stop_.pc = regs_.pc;
    return stop_;
}

void Cpu::step() {
    const auto low = fetch(regs_.pc);
    if (!low) {
        trap(low.error());
        return;
    }
    auto raw = static_cast<uint32_t>(*low);
    uint32_t insn = 0;
    uint64_t next = regs_.pc + 2U;
    if ((raw & 3U) == 3U) {
        // The upper halfword can be on an unrelated physical page.
        const auto high = fetch(next);
        if (!high) {
            trap(high.error());
            return;
        }
        raw |= static_cast<uint32_t>(*high) << 16U;
        insn = raw;
        next += 2U;
    } else {
        insn = decompress(static_cast<uint16_t>(raw)).value_or(0);
    }
    const auto value = execute(insn, next);
    if (!value) {
        trap(value.error().cause == kIllegal.cause ? Trap{.cause = 2, .value = raw}
                                                   : value.error());
        return;
    }
    const auto rd = (insn >> 7U) & 31U;
    const auto op = insn & 0x7FU;
    if (rd != 0 && op != 0x23 && op != 0x63 && op != 0x0F) {
        regs_.x[rd] = *value;
    }
    ++regs_.icount;
    regs_.pc = next;
}

Cpu::Result Cpu::execute(uint32_t insn, uint64_t& next) {
    const auto lhs = regs_.x[(insn >> 15U) & 31U];
    const auto rhs = regs_.x[(insn >> 20U) & 31U];
    const auto kind = (insn >> 12U) & 7U;
    switch (insn & 0x7FU) {
    case 0x37:
        return sign_extend(insn & 0xFFFFF000U, 32);
    case 0x17:
        return regs_.pc + sign_extend(insn & 0xFFFFF000U, 32);
    case 0x6F: {
        const auto link = next;
        const auto offset = ((insn >> 11U) & 0x100000U) | (insn & 0xFF000U) |
                            ((insn >> 9U) & 0x800U) | ((insn >> 20U) & 0x7FEU);
        next = regs_.pc + sign_extend(offset, 21);
        return link;
    }
    case 0x67: {
        if (kind != 0) {
            return std::unexpected(kIllegal);
        }
        const auto link = next;
        next = (lhs + sign_extend(insn >> 20U, 12)) & ~1ULL;
        return link;
    }
    case 0x63:
        if (kind == 2 || kind == 3) {
            return std::unexpected(kIllegal);
        }
        if (taken(kind, lhs, rhs)) {
            const auto offset = ((insn >> 19U) & 0x1000U) | ((insn << 4U) & 0x800U) |
                                ((insn >> 20U) & 0x7E0U) | ((insn >> 7U) & 0x1EU);
            next = regs_.pc + sign_extend(offset, 13);
        }
        return 0;
    case 0x03:
    case 0x23:
        return memory(insn, lhs, rhs);
    case 0x2F:
        return atomic(insn, lhs, rhs);
    case 0x73:
        return system(insn, next);
    case 0x0F:
        // No instruction cache and no buffered writes on this single hart.
        if (kind <= 1) {
            return 0;
        }
        break;
    case 0x13:
    case 0x1B:
    case 0x33:
    case 0x3B:
        if (auto value = alu(insn, lhs, rhs)) {
            return *value;
        }
        break;
    default:
        break;
    }
    return std::unexpected(kIllegal);
}

} // namespace micro_forge::arch::riscv64
