/**
 * @file alu.hpp
 * @brief RV64I/M integer arithmetic and logic.
 */

#pragma once

#include <cstdint>
#include <optional>

namespace micro_forge::arch::riscv64 {

/**
 * @brief Decode and execute OP, OP-32, OP-IMM or OP-IMM-32.
 * @param[in] insn Raw 32-bit instruction, including the immediate if present.
 * @param[in] lhs Value of rs1.
 * @param[in] rhs Value of rs2, ignored for immediate instructions.
 * @return Value for rd (word results sign-extended), or nullopt for illegal encodings.
 */
[[nodiscard]] std::optional<std::uint64_t> alu(std::uint32_t insn, std::uint64_t lhs,
                                               std::uint64_t rhs) noexcept;

} // namespace micro_forge::arch::riscv64
