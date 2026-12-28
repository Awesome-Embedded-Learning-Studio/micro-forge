/**
 * @file exports.cpp
 * @brief cppos-virt standalone reactor. Guest addresses start at kBase, not zero.
 * @version 0.1.0
 */
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "cppos/cppos_loader.hpp"
#include "micro_forge/base/run_result.hpp"
#include "micro_forge/kernel/le_access.hpp"
#include "micro_forge/kernel/snapshot.hpp"
#include "micro_forge/machines/cppos_virt.hpp"
#include "micro_forge/version.hpp"

namespace {
using micro_forge::StopReason;
using micro_forge::machines::CpposVirt;

// ABI v1 uses the same low byte as the PC engine. SBI shutdown maps to
// loupe ExitKind.Exit (2), code 0. WFI yields Running (0), never Halt.
uint64_t exit_kind(StopReason reason) {
    switch (reason) {
    case StopReason::kBudgetExhausted:
        return 0;
    case StopReason::kHalted:
        return 1;
    case StopReason::kExited:
        return 2;
    case StopReason::kDebugExit:
        return 3;
    case StopReason::kDecodeError:
        return 4;
    case StopReason::kUnsupported:
        return 5;
    case StopReason::kFault:
        return 6;
    }
    return 6;
}

struct Instances {
    std::vector<std::unique_ptr<CpposVirt>> machines{1};
    uint32_t selected = 0;
};

Instances& instances() {
    static Instances table;
    return table;
}

CpposVirt& current() {
    auto& table = instances();
    auto& machine = table.machines[table.selected];
    if (!machine) {
        machine = std::make_unique<CpposVirt>();
    }
    return *machine;
}

// Host buffers are malloc offsets, not guest physical addresses. Check the
// entire range before forming a span, including sums that wrap a wasm32 word.
bool valid_buffer(const void* ptr, uint32_t len) {
    const uint64_t end = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ptr)) + len;
    return ptr != nullptr && end <= static_cast<uint64_t>(__builtin_wasm_memory_size(0)) * 65536U;
}

std::span<const uint8_t> view(uint32_t address, uint32_t len) {
    if (address < CpposVirt::kBase || len > CpposVirt::kRamSize ||
        address - CpposVirt::kBase > CpposVirt::kRamSize - len) {
        return {};
    }
    return std::as_const(current()).ram().subspan(address - CpposVirt::kBase, len);
}
} // namespace

extern "C" {

/// @brief Reports the common micro-forge calling convention.
/// @return ABI version, independent of machine-specific optional exports.
uint32_t mf_abi_version() {
    return 1;
}
/// @brief Reports the engine release.
/// @return Packed major, minor and patch versions.
uint32_t mf_engine_version() {
    return micro_forge::kernel::pack_engine_version(
        micro_forge::kVersionMajor, micro_forge::kVersionMinor, micro_forge::kVersionPatch);
}
/// @brief Queries the fixed RAM allocation per instance.
/// @return RAM size in bytes.
uint32_t mf_guest_ram_size() {
    return CpposVirt::kRamSize;
}
/// @brief Queries the beginning of the physical window.
/// @return First physical address, not a linear-memory offset.
uint32_t mf_guest_ram_base() {
    return CpposVirt::kBase;
}
/// @brief Queries the framebuffer location.
/// @return Zero for a serial-only machine.
uint32_t mf_lfb_base() {
    return 0;
}
/// @brief Queries the framebuffer size.
/// @return Zero for a serial-only machine.
uint32_t mf_lfb_size() {
    return 0;
}

/// @brief Creates an independent hart and RAM without changing the selection.
/// @param[in] size Zero or the machine's configured RAM size.
/// @param[in] window Must be zero because cppos owns its RAM.
/// @return A nonzero handle, or zero for unsupported parameters.
uint32_t mf_instance_create(uint32_t size, uint32_t window) {
    if ((size != 0 && size != CpposVirt::kRamSize) || window != 0) {
        return 0;
    }
    auto& machines = instances().machines;
    machines.push_back(std::make_unique<CpposVirt>());
    return static_cast<uint32_t>(machines.size() - 1);
}

/// @brief Selects the machine for subsequent operations.
/// @param[in] handle A live handle or zero for the permanent default instance.
/// @return One for a valid selection, zero otherwise.
uint32_t mf_instance_use(uint32_t handle) {
    auto& table = instances();
    if (handle >= table.machines.size() || (handle != 0 && !table.machines[handle])) {
        return 0;
    }
    table.selected = handle;
    return 1;
}

/// @brief Releases an instance and restores the default if it was selected.
/// @param[in] handle Instance handle. Zero and invalid handles are ignored.
void mf_instance_destroy(uint32_t handle) {
    auto& table = instances();
    if (handle != 0 && handle < table.machines.size()) {
        if (table.selected == handle) {
            table.selected = 0;
        }
        table.machines[handle].reset();
    }
}

/// @brief Loads an ELF64 from the caller's arena and enters S mode at e_entry.
/// @param[in] image Uploaded ELF bytes, released by the caller after return.
/// @param[in] len Length of the image in bytes.
/// @return 1 on success, 0 if the image was rejected.
uint32_t mf_boot_elf(const uint8_t* image, uint32_t len) {
    if (!valid_buffer(image, len)) {
        return 0;
    }
    auto& machine = current();
    const auto entry =
        micro_forge::loader::load_cppos(machine.ram(), CpposVirt::kBase, {image, len});
    if (!entry) {
        return 0;
    }
    machine.boot(*entry);
    return 1;
}

/// @brief Starts a raw program with the existing contents of RAM.
/// @param[in] entry Initial physical PC.
/// @param[in] stack Initial stack pointer.
void mf_reset(uint32_t entry, uint32_t stack) {
    current().boot(entry, stack);
}

/// @brief Executes up to the given instruction budget.
/// @param[in] budget Maximum instruction attempts.
/// @return ABI v1 stop kind in the low byte, code in the remaining bits.
uint64_t mf_run(uint64_t budget) {
    const auto result = current().run_for(budget);
    return (result.code << 8U) | exit_kind(result.reason);
}

/// @brief Reads the instruction counter.
/// @return Instructions retired since boot, excluding idle time and guest traps.
uint64_t mf_icount() {
    return current().registers().icount;
}
/// @brief Reads the current RISC-V PC via the common diagnostic ABI.
/// @return Low 32 bits of the PC.
uint32_t mf_rip_low() {
    return static_cast<uint32_t>(current().registers().pc);
}
/// @brief Reads the current RISC-V PC via the common diagnostic ABI.
/// @return High 32 bits of the PC.
uint32_t mf_rip_high() {
    return static_cast<uint32_t>(current().registers().pc >> 32U);
}
/// @brief Queues input for SBI getchar.
/// @param[in] byte Low eight bits of the character.
void mf_inject_serial(uint32_t byte) {
    current().inject_serial(static_cast<uint8_t>(byte));
}
/// @brief Counts serial output bytes.
/// @return Total transcript size since boot.
uint64_t mf_serial_tx() {
    return current().console().size();
}

/// @brief Copies a prefix of the transcript without consuming it.
/// @param[out] dst Buffer allocated by the caller in linear memory.
/// @param[in] capacity Maximum number of bytes to copy.
/// @return Bytes copied, or zero for an invalid buffer.
uint64_t mf_read_console(char* dst, uint32_t capacity) {
    const auto text = current().console();
    const auto count = std::min<size_t>(capacity, text.size());
    if (count == 0 || !valid_buffer(dst, count)) {
        return 0;
    }
    std::memmove(dst, text.data(), count);
    return count;
}

/// @brief Copies a buffer into guest RAM.
/// @param[in] address Guest physical destination.
/// @param[in] src Source in linear memory.
/// @param[in] len Byte count.
/// @return One on success, zero for an invalid range.
uint32_t mf_write_guest(uint32_t address, const uint8_t* src, uint32_t len) {
    return valid_buffer(src, len) && current().load_image(address, {src, len}) ? 1U : 0U;
}

/// @brief Copies guest RAM to a caller-owned buffer.
/// @param[in] address Guest physical source.
/// @param[out] dst Destination in linear memory.
/// @param[in] len Byte count.
/// @return One on success, zero for an invalid range.
uint32_t mf_read_guest(uint32_t address, uint8_t* dst, uint32_t len) {
    const auto bytes = view(address, len);
    if (bytes.size() != len || !valid_buffer(dst, len)) {
        return 0;
    }
    if (!bytes.empty()) {
        std::memmove(dst, bytes.data(), len);
    }
    return 1;
}

/// @brief Reads a little-endian word from guest RAM.
/// @param[in] address Guest physical source.
/// @return The word, or zero for an invalid range.
uint32_t mf_peek32(uint32_t address) {
    const auto bytes = view(address, 4);
    return bytes.empty() ? 0 : micro_forge::kernel::get_le32(bytes.data());
}

} // extern "C"
