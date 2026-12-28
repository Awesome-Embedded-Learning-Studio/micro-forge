/**
 * @file memory.cpp
 * @brief Sv39 walks, scalar memory operations and single-hart atomics.
 * @version 0.1.0
 */
#include "micro_forge/arch/riscv64/cpu.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <optional>

#include "micro_forge/kernel/bit.hpp"
#include "micro_forge/kernel/le_access.hpp"

namespace micro_forge::arch::riscv64 {
namespace {

using kernel::bit::sign_extend;

uint64_t read_value(const uint8_t* ptr, unsigned width) {
    switch (width) {
    case 1:
        return *ptr;
    case 2:
        return kernel::get_le16(ptr);
    case 4:
        return kernel::get_le32(ptr);
    default:
        return kernel::get_le64(ptr);
    }
}

void write_value(uint8_t* ptr, unsigned width, uint64_t value) {
    switch (width) {
    case 1:
        *ptr = static_cast<uint8_t>(value);
        break;
    case 2:
        kernel::put_le16(ptr, static_cast<uint16_t>(value));
        break;
    case 4:
        kernel::put_le32(ptr, static_cast<uint32_t>(value));
        break;
    default:
        kernel::put_le64(ptr, value);
        break;
    }
}

std::optional<uint64_t> combine(uint32_t op, uint64_t old, uint64_t value, unsigned width) {
    const auto sign = 1ULL << ((8U * width) - 1U);
    switch (op) {
    case 0:
        return old + value;
    case 1:
        return value;
    case 4:
        return old ^ value;
    case 8:
        return old | value;
    case 12:
        return old & value;
    case 16:
        return (old ^ sign) < (value ^ sign) ? old : value;
    case 20:
        return (old ^ sign) > (value ^ sign) ? old : value;
    case 24:
        return std::min(old, value);
    case 28:
        return std::max(old, value);
    default:
        return std::nullopt;
    }
}

} // namespace

bool Cpu::contains(uint64_t address, unsigned width) const {
    return address >= base_ && width <= ram_.size() && address - base_ <= ram_.size() - width;
}

Cpu::Result Cpu::translate(uint64_t address, Access access, unsigned width) const {
    const auto type = static_cast<uint64_t>(access);
    // Exception numbers in fetch, load, store order (RISC-V scause).
    constexpr std::array access_causes{1U, 5U, 7U};
    constexpr std::array page_causes{12U, 13U, 15U};
    constexpr std::array misaligned_causes{0U, 4U, 6U};
    const auto access_fault = std::unexpected(Trap{.cause = access_causes[type], .value = address});
    const auto page_fault = std::unexpected(Trap{.cause = page_causes[type], .value = address});
    if ((address & (width - 1U)) != 0) {
        return std::unexpected(Trap{.cause = misaligned_causes[type], .value = address});
    }
    uint64_t physical = address;
    if ((regs_.satp >> 60U) == 8) {
        if (sign_extend(address, 39) != address) {
            return page_fault;
        }
        uint64_t table = (regs_.satp & kernel::bit::ones(44)) << 12U;
        for (const unsigned shift : {30U, 21U, 12U}) {
            const auto slot = table + (((address >> shift) & 511U) * 8U);
            if (!contains(slot, 8)) {
                return access_fault;
            }
            const auto pte = kernel::get_le64(&ram_[slot - base_]);
            if ((pte & 1U) == 0 || (pte >> 54U) != 0 || (pte & 6U) == 4U) {
                return page_fault;
            }
            table = (pte >> 10U) << 12U;
            if ((pte & 0xAU) == 0) {
                // U, A, D are reserved on a pointer to the next level.
                if (shift == 12 || (pte & 0xD0U) != 0) {
                    return page_fault;
                }
                continue;
            }
            const auto mask = (1ULL << shift) - 1U;
            const bool user = (pte & 16U) != 0;
            const bool readable =
                (pte & 2U) != 0 || ((regs_.sstatus & kMxr) != 0 && (pte & 8U) != 0);
            // Svade policy: missing A/D bits fault rather than modifying guest PTEs.
            if ((table & mask) != 0 || (pte & 64U) == 0 || (!regs_.supervisor && !user) ||
                (regs_.supervisor && user &&
                 (access == Access::kFetch || (regs_.sstatus & kSum) == 0)) ||
                (access == Access::kFetch && (pte & 8U) == 0) ||
                (access == Access::kLoad && !readable) ||
                (access == Access::kStore && (pte & 0x84U) != 0x84U)) {
                return page_fault;
            }
            physical = table | (address & mask);
            break;
        }
    }
    if (!contains(physical, width)) {
        return access_fault;
    }
    return physical - base_;
}

Cpu::Result Cpu::fetch(uint64_t address) const {
    auto offset = translate(address, Access::kFetch, 2);
    if (!offset) {
        return std::unexpected(offset.error());
    }
    return kernel::get_le16(&ram_[*offset]);
}

Cpu::Result Cpu::memory(uint32_t insn, uint64_t lhs, uint64_t rhs) {
    const bool store = (insn & 0x20U) != 0;
    const auto kind = (insn >> 12U) & 7U;
    if (kind == 7 || (store && kind > 3)) {
        return std::unexpected(kIllegal);
    }
    const auto imm = store ? ((insn >> 20U) & 0xFE0U) | ((insn >> 7U) & 31U) : insn >> 20U;
    const auto width = 1U << (kind & 3U);
    const auto offset =
        translate(lhs + sign_extend(imm, 12), store ? Access::kStore : Access::kLoad, width);
    if (!offset) {
        return std::unexpected(offset.error());
    }
    auto* ptr = &ram_[*offset];
    if (store) {
        write_value(ptr, width, rhs);
        invalidate_reservation();
        return 0;
    }
    const auto value = read_value(ptr, width);
    return kind < 4 ? sign_extend(value, width * 8U) : value;
}

Cpu::Result Cpu::atomic(uint32_t insn, uint64_t address, uint64_t rhs) {
    const auto kind = (insn >> 12U) & 7U;
    const auto op = insn >> 27U;
    // funct5 0..3 and multiples of four are the only RV64A operations.
    // Reject reserved encodings before any address translation or data access.
    if ((kind != 2 && kind != 3) || (op > 3 && (op & 3U) != 0) ||
        (op == 2 && ((insn >> 20U) & 31U) != 0)) {
        return std::unexpected(kIllegal);
    }
    const auto width = 1U << kind;
    const auto offset = translate(address, op == 2 ? Access::kLoad : Access::kStore, width);
    if (!offset) {
        return std::unexpected(offset.error());
    }
    auto* ptr = &ram_[*offset];
    if (op == 3) {
        const bool success = reservation_width_ == width && reservation_ == *offset;
        invalidate_reservation();
        if (success) {
            write_value(ptr, width, rhs);
        }
        return success ? 0 : 1;
    }
    const auto old = read_value(ptr, width);
    if (op == 2) {
        reservation_ = *offset;
        reservation_width_ = width;
    } else {
        const auto value = combine(op, old, width == 4 ? rhs & UINT32_MAX : rhs, width);
        if (!value) {
            return std::unexpected(kIllegal);
        }
        write_value(ptr, width, *value);
        invalidate_reservation();
    }
    return sign_extend(old, width * 8U);
}

} // namespace micro_forge::arch::riscv64
