#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "cppos/cppos_loader.hpp"
#include "micro_forge/kernel/le_access.hpp"

namespace {

using micro_forge::kernel::put_le16;
using micro_forge::kernel::put_le32;
using micro_forge::kernel::put_le64;
using micro_forge::loader::ElfError;
using micro_forge::loader::load_cppos;

constexpr std::uint64_t kBase = 0x8000'0000;
constexpr std::size_t kText = 64;
constexpr std::size_t kData = kText + 56;
constexpr std::size_t kStack = kData + 56;
constexpr std::size_t kPayload = kStack + 56;
constexpr auto kMax = std::numeric_limits<std::uint64_t>::max();

// A compressed instruction at offset 2 is a valid RV64IMAC entry point.
std::vector<std::uint8_t> kernel_image(std::uint64_t base = kBase) {
    std::vector<std::uint8_t> bytes(kPayload + 6);
    auto* header = bytes.data();
    put_le32(header, 0x464C457F);
    bytes[4] = 2;
    bytes[5] = 1;
    bytes[6] = 1;
    put_le16(header + 16, 2);
    put_le16(header + 18, 243);
    put_le32(header + 20, 1);
    put_le64(header + 24, base + 10);
    put_le64(header + 32, kText);
    put_le32(header + 48, 1); // RVC, soft-float ABI
    put_le16(header + 52, 64);
    put_le16(header + 54, 56);
    put_le16(header + 56, 3);

    auto* text = header + kText;
    put_le32(text, 1);
    put_le32(text + 4, 5);
    put_le64(text + 8, kPayload);
    put_le64(text + 16, base + 8);
    put_le64(text + 24, base + 8);
    put_le64(text + 32, 4);
    put_le64(text + 40, 8);
    put_le64(text + 48, 8);
    put_le32(header + kPayload, 0x00010001);

    auto* data = header + kData;
    put_le32(data, 1);
    put_le32(data + 4, 6);
    put_le64(data + 8, kPayload + 4);
    put_le64(data + 16, 0xFFFF'FFFF'8040'0000); // Not the physical destination.
    put_le64(data + 24, base + 24);
    put_le64(data + 32, 2);
    put_le64(data + 40, 8);
    put_le16(header + kPayload + 4, 0xBEEF);
    put_le32(header + kStack, 0x6474E551); // PT_GNU_STACK has no physical payload.
    return bytes;
}

using Ram = std::array<std::uint8_t, 32>;

void expect_rejected(std::span<const std::uint8_t> image, ElfError error,
                     std::uint64_t base = kBase) {
    Ram ram{};
    ram.fill(0xA5);
    const auto before = ram;
    const auto result = load_cppos(ram, base, image);
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), error);
    EXPECT_EQ(ram, before);
}

TEST(CpposElfTest, UsesPhysicalAddressesAndZeroesOnlySegmentTails) {
    for (const auto base : std::array<std::uint64_t, 2>{kBase, 0x1'8000'0000ULL}) {
        Ram ram{};
        ram.fill(0xA5);
        const auto result = load_cppos(ram, base, kernel_image(base));
        ASSERT_TRUE(result.has_value());
        EXPECT_EQ(*result, base + 10);
        Ram expected{};
        expected.fill(0xA5);
        put_le32(expected.data() + 8, 0x00010001);
        put_le32(expected.data() + 12, 0);
        put_le64(expected.data() + 24, 0xBEEF);
        EXPECT_EQ(ram, expected);
    }
}

TEST(CpposElfTest, AcceptsAdjacentPureBssWithNoFileBytes) {
    auto image = kernel_image();
    auto* data = image.data() + kData;
    put_le64(data + 8, image.size());
    put_le64(data + 24, kBase + 16);
    put_le64(data + 32, 0);
    Ram ram{};
    ram.fill(0xA5);
    ASSERT_TRUE(load_cppos(ram, kBase, image));
    EXPECT_EQ(micro_forge::kernel::get_le64(ram.data() + 16), 0U);
    EXPECT_EQ(ram[24], 0xA5);
}

TEST(CpposElfTest, RejectsTruncationAtEveryByteBeforeTheEndOfTheLastPayload) {
    const auto image = kernel_image();
    for (std::size_t i = 0; i < image.size(); ++i) {
        SCOPED_TRACE(i);
        expect_rejected(std::span(image).first(i),
                        i < kPayload ? ElfError::kInvalidHeader : ElfError::kInvalidSegment);
    }
}

TEST(CpposElfTest, RejectsForeignAndMalformedHeaders) {
    for (const auto index : {4U, 5U, 6U, 16U, 18U, 20U}) {
        auto image = kernel_image();
        image[index] = 0;
        expect_rejected(image, ElfError::kUnsupportedImage);
    }
    for (const auto index : {0U, 32U, 52U, 54U, 56U}) {
        auto image = kernel_image();
        image[index] = 0;
        expect_rejected(image, ElfError::kInvalidHeader);
    }
    auto image = kernel_image();
    put_le64(image.data() + 32, kMax - 15);
    expect_rejected(image, ElfError::kInvalidHeader);
}

TEST(CpposElfTest, EntryMustBeAlignedAndBackedByExecutableBytes) {
    for (const auto offset : {0U, 9U, 12U, 16U, 24U, 32U}) {
        auto image = kernel_image();
        put_le64(image.data() + 24, kBase + offset);
        expect_rejected(image, ElfError::kInvalidEntry);
    }
    auto image = kernel_image();
    put_le32(image.data() + kText, 0);
    put_le32(image.data() + kData, 0);
    expect_rejected(image, ElfError::kInvalidEntry);
}

TEST(CpposElfTest, InvalidLaterSegmentDoesNotWriteEarlierTextOrBss) {
    auto image = kernel_image();
    auto* data = image.data() + kData;
    put_le64(data + 40, 1); // p_filesz > p_memsz
    expect_rejected(image, ElfError::kInvalidSegment);
    put_le64(data + 40, 8);
    put_le64(data + 8, kMax);
    expect_rejected(image, ElfError::kInvalidSegment);
    put_le64(data + 8, kPayload + 4);
    put_le64(data + 48, 3);
    expect_rejected(image, ElfError::kInvalidSegment);
    put_le64(data + 48, 8); // vaddr and offset differ modulo p_align
    expect_rejected(image, ElfError::kInvalidSegment);
}

TEST(CpposElfTest, RejectsOutOfRangeAddressesAndOverlappingBss) {
    auto image = kernel_image();
    auto* data = image.data() + kData;
    for (const auto address : {kBase - 1, kBase + 25, kMax - 1}) {
        put_le64(data + 24, address);
        expect_rejected(image, ElfError::kOutOfRam);
    }
    put_le64(data + 24, kBase + 12);
    expect_rejected(image, ElfError::kOverlap);
    put_le64(data + 40, kMax);
    expect_rejected(image, ElfError::kOutOfRam);
    expect_rejected(kernel_image(kMax - 15), ElfError::kOutOfRam, kMax - 15);
}

TEST(CpposElfTest, RejectsImageAliasingALaterDestinationBeforeAnyWrites) {
    const auto image = kernel_image();
    std::vector<std::uint8_t> storage(24 + image.size(), 0xA5);
    std::ranges::copy(image, storage.begin() + 24);
    const auto before = storage;
    const auto result =
        load_cppos(std::span(storage).first(32), kBase, std::span(storage).subspan(24));
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), ElfError::kOverlap);
    EXPECT_EQ(storage, before);
}

TEST(CpposElfTest, ExceedingSegmentLimitDoesNotCommitEarlierSegments) {
    auto image = kernel_image();
    constexpr std::size_t count = 65;
    image.resize(kText);
    image.resize(kText + (count * 56));
    put_le16(image.data() + 56, count);
    for (std::size_t i = 0; i < count; ++i) {
        auto* ph = image.data() + kText + (i * 56);
        put_le32(ph, 1);
        put_le32(ph + 4, 5);
        put_le64(ph + 24, kBase + (i * 2));
        put_le64(ph + 32, 2);
        put_le64(ph + 40, 2);
    }
    std::array<std::uint8_t, count * 2> ram{};
    const auto before = ram;
    const auto result = load_cppos(ram, kBase, image);
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), ElfError::kTooManySegments);
    EXPECT_EQ(ram, before);
}

} // namespace
