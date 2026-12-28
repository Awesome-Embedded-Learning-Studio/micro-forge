/**
 * @file cppos_loader.hpp
 * @brief Bare RV64 kernel loading for cppos, before paging is enabled.
 * @version 0.1.0
 */

#pragma once

#include <cstdint>
#include <expected>
#include <span>

namespace micro_forge::loader {

/// @brief Why a cppos kernel could not be loaded.
enum class ElfError : std::uint8_t {
    kInvalidHeader,    ///< Missing or malformed ELF or program header table.
    kUnsupportedImage, ///< Not a little-endian RV64 executable.
    kInvalidSegment,   ///< File extent, memory size or alignment is invalid.
    kOutOfRam,         ///< A physical load range is outside guest RAM.
    kOverlap,          ///< A write would overwrite another segment or the input.
    kTooManySegments,  ///< More nonempty load segments than the boot loader allows.
    kInvalidEntry,     ///< PC is misaligned or outside executable file bytes.
};

/**
 * @brief Loads up to 64 nonempty PT_LOAD segments at their physical addresses.
 *
 * Validation precedes all writes, including zeroing the tails of segments.
 * The caller starts the CPU with address translation disabled.
 *
 * @param[in,out] ram Guest RAM, unchanged on failure.
 * @param[in] base Physical address of the first byte of @p ram.
 * @param[in] image Complete ELF64 file, disjoint from all loaded segments.
 * @return The physical entry PC from e_entry, or the reason for rejection.
 */
[[nodiscard]] std::expected<std::uint64_t, ElfError>
load_cppos(std::span<std::uint8_t> ram, std::uint64_t base,
           std::span<const std::uint8_t> image) noexcept;

} // namespace micro_forge::loader
