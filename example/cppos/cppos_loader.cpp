/**
 * @file cppos_loader.cpp
 * @brief Validates RV64 ELF program headers and commits the load in one pass.
 * @version 0.1.0
 */

#include "cppos/cppos_loader.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <span>

#include "micro_forge/kernel/le_access.hpp"

namespace micro_forge::loader {
namespace {

using kernel::get_le16;
using kernel::get_le32;
using kernel::get_le64;
using Bytes = std::span<const std::uint8_t>;
constexpr std::size_t kHeaderSize = 64;
constexpr std::size_t kProgramSize = 56;
constexpr std::uint16_t kRiscV = 243;
constexpr std::uint32_t kLoad = 1;
constexpr std::uint32_t kExecutable = 1;

bool fits(std::uint64_t offset, std::uint64_t size, std::uint64_t limit) noexcept {
    return offset <= limit && size <= limit - offset;
}

std::expected<Bytes, ElfError> program_table(Bytes image) noexcept {
    if (image.size() < kHeaderSize || get_le32(image.data()) != 0x464C457FU) {
        return std::unexpected(ElfError::kInvalidHeader);
    }
    const auto* header = image.data();
    if (image[4] != 2 || image[5] != 1 || image[6] != 1 || get_le16(header + 16) != 2 ||
        get_le16(header + 18) != kRiscV || get_le32(header + 20) != 1) {
        return std::unexpected(ElfError::kUnsupportedImage);
    }
    const auto offset = get_le64(header + 32);
    const auto count = get_le16(header + 56);
    const auto size = count * kProgramSize;
    if (get_le16(header + 52) != kHeaderSize || get_le16(header + 54) != kProgramSize ||
        offset < kHeaderSize || count == 0 || count == 0xFFFFU ||
        !fits(offset, size, image.size())) {
        return std::unexpected(ElfError::kInvalidHeader);
    }
    return image.subspan(static_cast<std::size_t>(offset), size);
}

struct Segment {
    Bytes source;
    std::span<std::uint8_t> destination;
};

bool overlaps(Bytes a, Bytes b) noexcept {
    const std::less<> before;
    return !a.empty() && !b.empty() && !before(&a.back(), b.data()) && !before(&b.back(), a.data());
}

} // namespace

std::expected<std::uint64_t, ElfError> load_cppos(std::span<std::uint8_t> ram, std::uint64_t base,
                                                  Bytes image) noexcept {
    const auto table = program_table(image);
    if (!table) {
        return std::unexpected(table.error());
    }
    if (!ram.empty() && ram.size() - 1 > std::numeric_limits<std::uint64_t>::max() - base) {
        return std::unexpected(ElfError::kOutOfRam);
    }

    // cppos has three load segments. Bound both scratch space and overlap checks
    // independently of the number of metadata headers in an uploaded image.
    std::array<Segment, 64> segments{};
    std::size_t used = 0;
    const auto entry = get_le64(image.data() + 24);
    bool executable = false;
    for (std::size_t i = 0; i < table->size(); i += kProgramSize) {
        const auto* ph = table->data() + i;
        if (get_le32(ph) != kLoad) {
            continue;
        }
        const auto offset = get_le64(ph + 8);
        const auto vaddr = get_le64(ph + 16);
        const auto paddr = get_le64(ph + 24);
        const auto filesz = get_le64(ph + 32);
        const auto memsz = get_le64(ph + 40);
        const auto align = get_le64(ph + 48);
        if (filesz > memsz || !fits(offset, filesz, image.size()) ||
            (align > 1 && (!std::has_single_bit(align) || vaddr % align != offset % align))) {
            return std::unexpected(ElfError::kInvalidSegment);
        }
        if (memsz == 0) {
            continue;
        }
        if (paddr < base || !fits(paddr - base, memsz, ram.size())) {
            return std::unexpected(ElfError::kOutOfRam);
        }
        if (used == segments.size()) {
            return std::unexpected(ElfError::kTooManySegments);
        }
        const auto target =
            ram.subspan(static_cast<std::size_t>(paddr - base), static_cast<std::size_t>(memsz));
        const auto previous = std::span(segments).first(used);
        if (overlaps(target, image) || std::ranges::any_of(previous, [target](const Segment& seg) {
                return overlaps(target, seg.destination);
            })) {
            return std::unexpected(ElfError::kOverlap);
        }
        segments[used++] = Segment{
            .source =
                image.subspan(static_cast<std::size_t>(offset), static_cast<std::size_t>(filesz)),
            .destination = target,
        };
        // With satp=0 the first instruction fetch is physical. Even a compressed
        // instruction needs two file-backed bytes, not the zero-filled tail.
        if ((get_le32(ph + 4) & kExecutable) != 0 && entry >= paddr &&
            fits(entry - paddr, 2, filesz)) {
            executable = true;
        }
    }
    if (!executable || (entry & 1U) != 0) {
        return std::unexpected(ElfError::kInvalidEntry);
    }
    for (const auto& segment : std::span(segments).first(used)) {
        std::ranges::copy(segment.source, segment.destination.begin());
        std::ranges::fill(segment.destination.subspan(segment.source.size()), std::uint8_t{0});
    }
    return entry;
}

} // namespace micro_forge::loader
