/**
 * @file cppos_virt.hpp
 * @brief A single RV64 hart, contiguous RAM and an SBI console for cppos.
 * @version 0.1.0
 */
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "micro_forge/arch/riscv64/cpu.hpp"
#include "micro_forge/base/run_result.hpp"
#include "micro_forge/device/base/uart.hpp"
#include "micro_forge/generated/cppos_config_generated.hpp"

namespace micro_forge::machines {

/** @brief Owns all state of a cppos machine, including the serial transcript. */
class CpposVirt {
public:
    static constexpr uint64_t kBase = generated::cppos::kBase;
    static constexpr uint64_t kRamSize = generated::cppos::kRamSize;

    /**
     * @brief Allocates backing RAM and connects the SBI console.
     * @param[in] divisor Instruction attempts per 10 MHz timer tick.
     */
    explicit CpposVirt(uint32_t divisor = generated::cppos::kInstructionsPerTick);
    CpposVirt(const CpposVirt&) = delete;
    CpposVirt& operator=(const CpposVirt&) = delete;
    CpposVirt(CpposVirt&&) = delete;
    CpposVirt& operator=(CpposVirt&&) = delete;
    ~CpposVirt() = default;

    /**
     * @brief Resets the hart and console, leaving the loaded RAM intact.
     * @param[in] entry Physical entry address.
     * @param[in] stack Optional initial stack pointer.
     */
    void boot(uint64_t entry, uint64_t stack = 0);

    /**
     * @brief Writes a physical image without address translation.
     * @param[in] address Guest physical address.
     * @param[in] image Bytes to place in RAM.
     * @return False if any byte is out of range.
     */
    [[nodiscard]] bool load_image(uint64_t address, std::span<const uint8_t> image);

    /**
     * @brief Provides a loader with direct access to the RAM window.
     * @return Backing bytes starting at kBase.
     */
    [[nodiscard]] std::span<uint8_t> ram() {
        cpu_.invalidate_reservation();
        return ram_;
    }

    /**
     * @brief Inspects physical memory without changing load reservations.
     * @return Read-only bytes starting at kBase.
     */
    [[nodiscard]] std::span<const uint8_t> ram() const { return ram_; }

    /**
     * @brief Runs a slice, returning early on a device yield or terminal stop.
     * @param[in] budget Maximum number of instruction attempts.
     * @return Stop reason and current PC.
     */
    [[nodiscard]] RunResult run_for(uint64_t budget);

    /**
     * @brief Observes CPU state without modifying the hart.
     * @return Current register bank.
     */
    [[nodiscard]] const arch::riscv64::Registers& registers() const { return cpu_.registers(); }

    /**
     * @brief Enqueues a character for SBI getchar.
     * @param[in] byte Serial input byte.
     */
    void inject_serial(uint8_t byte) { serial_.inject_rx(byte); }

    /**
     * @brief Observes the entire serial output since boot.
     * @return Transcript including firmware newline expansion.
     */
    [[nodiscard]] std::span<const char> console() const { return console_; }

private:
    std::vector<uint8_t> ram_;
    std::vector<char> console_;
    device::UartCore serial_{SIZE_MAX};
    arch::riscv64::Cpu cpu_;
};

} // namespace micro_forge::machines
