/**
 * @file compressed.hpp
 * @brief Integer RV64C instruction expansion.
 */

#pragma once

#include <cstdint>
#include <optional>

namespace micro_forge::arch::riscv64 {

/**
 * @brief Expands one integer RV64C instruction, including legal hints.
 *
 * The caller must retain the original two-byte length for fall-through and
 * the link address of C.JALR. Branch and jump offsets are relative to the PC.
 *
 * @param[in] insn The instruction halfword in host byte order.
 * @return A 32-bit instruction, or no value for a reserved, floating-point,
 *         or non-compressed encoding.
 */
[[nodiscard]] std::optional<std::uint32_t> decompress(std::uint16_t insn) noexcept;

} // namespace micro_forge::arch::riscv64
