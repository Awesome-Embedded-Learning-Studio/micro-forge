/**
 * @file cpu.hpp
 * @brief Single-hart RV64IMAC interpreter with supervisor and user modes.
 * @version 0.1.0
 */
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <span>

#include "micro_forge/base/run_result.hpp"
#include "micro_forge/device/base/uart.hpp"

namespace micro_forge::arch::riscv64 {

/** @brief Architectural state visible at instruction boundaries. */
struct Registers {
    std::array<uint64_t, 32> x{};
    uint64_t pc = 0;
    uint64_t sstatus = 0;
    uint64_t sie = 0;
    uint64_t satp = 0;
    uint64_t stvec = 0;
    uint64_t sscratch = 0;
    uint64_t sepc = 0;
    uint64_t scause = 0;
    uint64_t stval = 0;
    uint64_t scounteren = 0;
    uint64_t time = 0;
    uint64_t icount = 0;
    bool supervisor = true;
};

/** @brief Interpreter over a physical RAM window and a firmware console. */
class Cpu {
public:
    /**
     * @brief Binds non-owning RAM and SBI serial endpoints.
     * @param[in] ram Contiguous physical RAM, retained for the CPU lifetime.
     * @param[in] base Physical address of the first RAM byte.
     * @param[in] serial Console shared with the machine.
     * @param[in] instructions_per_tick Clock divisor, zero selects one.
     */
    Cpu(std::span<uint8_t> ram, uint64_t base, device::UartCore& serial,
        uint32_t instructions_per_tick = 25);

    /**
     * @brief Enters supervisor mode with translation and interrupts disabled.
     * @param[in] entry Physical entry point.
     * @param[in] stack Optional initial stack pointer.
     */
    void reset(uint64_t entry, uint64_t stack = 0);

    /**
     * @brief Executes a bounded slice, yielding at WFI or a terminal stop.
     * @param[in] budget Maximum instruction attempts including synchronous traps.
     * @return Current PC, stop reason, and diagnostics for unhandled traps.
     */
    [[nodiscard]] RunResult run(uint64_t budget);

    /**
     * @brief Observes the current hart.
     * @return Register snapshot by reference.
     */
    [[nodiscard]] const Registers& registers() const { return regs_; }

    /**
     * @brief Invalidates a load reservation after an external RAM write.
     */
    void invalidate_reservation() { reservation_width_ = 0; }

    /** @brief Ends the current slice after this instruction to service a device. */
    void request_yield() { yield_ = true; }

private:
    enum class Access : uint8_t { kFetch = 0, kLoad = 1, kStore = 2 };
    struct Trap {
        uint64_t cause;
        uint64_t value;
    };
    using Result = std::expected<uint64_t, Trap>;
    static constexpr uint64_t kSie = 1ULL << 1U;
    static constexpr uint64_t kSpie = 1ULL << 5U;
    static constexpr uint64_t kSpp = 1ULL << 8U;
    static constexpr uint64_t kSum = 1ULL << 18U;
    static constexpr uint64_t kMxr = 1ULL << 19U;
    static constexpr uint64_t kTimer = 1ULL << 5U;
    static constexpr uint64_t kInterrupt = 1ULL << 63U;
    static constexpr Trap kIllegal{.cause = 2, .value = 0};

    [[nodiscard]] bool contains(uint64_t address, unsigned width) const;
    [[nodiscard]] Result translate(uint64_t address, Access access, unsigned width) const;
    [[nodiscard]] Result fetch(uint64_t address) const;
    [[nodiscard]] Result memory(uint32_t insn, uint64_t lhs, uint64_t rhs);
    [[nodiscard]] Result atomic(uint32_t insn, uint64_t address, uint64_t rhs);
    [[nodiscard]] Result execute(uint32_t insn, uint64_t& next);
    [[nodiscard]] Result system(uint32_t insn, uint64_t& next);
    [[nodiscard]] Result csr(uint32_t insn);
    void firmware();
    void trap(Trap event);
    void step();

    std::span<uint8_t> ram_;
    uint64_t base_;
    device::UartCore& serial_;
    uint32_t divisor_;
    Registers regs_{};
    RunResult stop_{};
    uint64_t deadline_ = UINT64_MAX;
    uint32_t phase_ = 0;
    uint64_t reservation_ = 0;
    unsigned reservation_width_ = 0;
    bool yield_ = false;
};

} // namespace micro_forge::arch::riscv64
