/**
 * @file exports.cpp
 * @brief The engine's C ABI surface over a single assembled machine.
 * @version 0.1.0
 *
 * Compiled only into the wasm artifact (scripts/build-wasm.sh); the
 * native build never links this translation unit. One static machine:
 * consumers are one-page-one-engine (loupe), and multi-instance needs
 * would bump the ABI version.
 *
 * Memory contract (spec 5.4): the exported linear memory IS guest
 * physical memory from offset 0. Hosts read and write guest memory
 * directly through the memory buffer; no load-image call exists on
 * purpose. Engine statics and heap live above the guest window
 * (global-base), so no host-visible guest address ever aliases engine
 * state.
 *
 * Addresses in this ABI are uint32: wasm32 linear offsets cover the
 * whole 4 GiB guest physical space by construction.
 */

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

#include "micro_forge/arch/x86_64/cpu.hpp"
#include "micro_forge/arch/x86_64/decoded.hpp"
#include "micro_forge/arch/x86_64/decoder.hpp"
#include "micro_forge/wasm/wasm_block.hpp"
#include "micro_forge/wasm/wasm_block_detail.hpp"
#include "micro_forge/wasm/wasm_emit.hpp"
#include "micro_forge/kernel/snapshot.hpp"
#include "cinux/cinux_loader.hpp"
#include "micro_forge/machine.hpp"
#include "micro_forge/version.hpp"

#include "guest_ram.hpp"
#include "instance_table.hpp"

using micro_forge::wasm::current;
using micro_forge::wasm::kGuestRam;

// ---------------------------------------------------------------------------
// ABI contract (v1). Every convention consumers depend on, in one place:
//   - mf_run packs the exit as: kind in the low byte (Cpu ExitStatus
//     ordinals, pinned by the static_asserts below), code in bits 8+.
//   - mf_restore returns 0 on success, else SnapshotError ordinal + 1.
//   - mf_snapshot returns the needed length when cap is too small and
//     writes nothing; a successful call returns the bytes written.
//   - Addresses are uint32 linear-memory offsets (the 4 GiB envelope).
//   - The memory layout (RAM size, LFB base/size) is a property of the
//     artifact: query it, do not assume it (the harnesses derive every
//     expectation from these exports).
// An enum reorder below changes the wire contract: bump mf_abi_version.
// ---------------------------------------------------------------------------
static_assert(static_cast<int>(micro_forge::arch::x86_64::ExitStatus::Kind::kRunning) == 0);
static_assert(static_cast<int>(micro_forge::arch::x86_64::ExitStatus::Kind::kHalt) == 1);
static_assert(static_cast<int>(micro_forge::arch::x86_64::ExitStatus::Kind::kExit) == 2);
static_assert(static_cast<int>(micro_forge::arch::x86_64::ExitStatus::Kind::kDebugExit) == 3);
static_assert(static_cast<int>(micro_forge::arch::x86_64::ExitStatus::Kind::kDecodeError) == 4);
static_assert(static_cast<int>(micro_forge::arch::x86_64::ExitStatus::Kind::kUnsupported) == 5);
static_assert(static_cast<int>(micro_forge::arch::x86_64::ExitStatus::Kind::kFault) == 6);
// The build recipe's 0x400000 LFB constant and this artifact's layout
// must stay one number (batch-5 review F3).
static_assert(micro_forge::Machine::kLfbSize == 0x400000);

// The wasm guest RAM size comes from the machine description; the
// and the constant live in guest_ram.hpp so instance_table.cpp sees the
// same number. The recipe's 0x400000 LFB constant and this artifact's
// layout must stay one number (batch-5 review F3).
static_assert(micro_forge::Machine::kLfbSize == 0x400000);

namespace {

// All guest-memory traffic from this surface goes through the machine's
// RAM region helpers (copy_in / view): they carry the integer-base
// discipline that keeps window-mode stores away from null-constant
// pointer arithmetic, which the optimizer is free to delete.

/// Packs an exit status into the u64 the ABI returns: kind in the low
/// byte, code in the upper 56.
uint64_t pack_exit(const micro_forge::arch::x86_64::ExitStatus& status) {
    return (status.code << 8U) | static_cast<uint64_t>(status.kind);
}

} // namespace

extern "C" {

/// @brief ABI version of this export surface; bumps on breaking changes.
uint32_t mf_abi_version(void) {
    return 1;
}

/// @brief Packed engine version (major<<16 | minor<<8 | patch).
uint32_t mf_engine_version(void) {
    return micro_forge::kernel::pack_engine_version(
        static_cast<unsigned>(micro_forge::kVersionMajor),
        static_cast<unsigned>(micro_forge::kVersionMinor),
        static_cast<unsigned>(micro_forge::kVersionPatch));
}

/// @brief Snapshot format version this engine writes and reads.
uint32_t mf_snapshot_format_version(void) {
    return micro_forge::kernel::kSnapshotFormatVersion;
}

/// @brief Guest RAM size of this artifact in bytes (the memory layout is
///        a property of the artifact, not of the instance).
uint32_t mf_guest_ram_size(void) {
    return static_cast<uint32_t>(kGuestRam);
}

/// @brief Guest-physical base of the LFB reservation.
uint32_t mf_lfb_base(void) {
    return static_cast<uint32_t>(current().lfb_base());
}

/// @brief LFB reservation size in bytes (geometry lands in batch 8).
uint32_t mf_lfb_size(void) {
    return static_cast<uint32_t>(micro_forge::Machine::kLfbSize);
}

/// @brief Resets the machine to an entry point (clears CPU state,
///        console, latched exit; memory keeps its contents).
void mf_reset(uint32_t entry, uint32_t stack_top) {
    current().boot(entry, stack_top);
}

/// @brief Runs up to @p max_instructions instructions.
/// @return Packed exit: kind in the low byte (Cpu ExitStatus order),
///         exit code in the upper bits.
uint64_t mf_run(uint64_t max_instructions) {
    return pack_exit(current().run(max_instructions));
}

/// @brief Boots a Cinux kernel image with an ext2 root volume.
///
/// The two blobs live in the wasm linear memory at the caller's arena
/// (allocate with the exported malloc). The boot shim validates the
/// image header, places the image, builds the page tables and hands
/// control to the kernel.
///
/// @param[in] kernel_ptr Host pointer of the kernel.bin bytes.
/// @param[in] kernel_len kernel.bin length.
/// @param[in] disk_ptr Host pointer of the ext2.img bytes.
/// @param[in] disk_len ext2.img length.
/// @return 1 on success, 0 when the boot shim refused the image.
uint32_t mf_boot_cinux(uint32_t kernel_ptr, uint32_t kernel_len, uint32_t disk_ptr,
                       uint32_t disk_len) {
    // NOLINTNEXTLINE(performance-no-int-to-ptr) -- wasm ABI hands out linear offsets
    const auto* kernel = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(kernel_ptr));
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    const auto* disk = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(disk_ptr));
    const std::span<const uint8_t> image{kernel, kernel_len};
    std::vector<uint8_t> volume(disk, disk + disk_len);
    current().attach_disk(std::move(volume));
    return micro_forge::loader::boot_cinux(current().ram(), current().cpu(), image).has_value()
               ? 1U
               : 0U;
}

/// @brief Queues one byte on the COM1 receiver (typed input).
/// @param[in] byte The byte as typed on the serial line.
void mf_inject_serial(uint32_t byte) {
    current().inject_serial(static_cast<uint8_t>(byte));
}

/// @brief Guest RIP (diagnostic: where the guest is executing).
uint32_t mf_rip_low(void) {
    return static_cast<uint32_t>(current().cpu().rip());
}

/// @brief Guest RIP high 32 bits.
uint32_t mf_rip_high(void) {
    return static_cast<uint32_t>(current().cpu().rip() >> 32U);
}

/// @brief Bytes the guest wrote to COM1 THR (diagnostic).
uint64_t mf_serial_tx(void) {
    return current().serial_tx_count();
}

/// @brief Guest-physical 32-bit read (diagnostic).
uint32_t mf_peek32(uint32_t paddr) {
    const auto bytes = current().ram().view(paddr, 4);
    if (bytes.size() != 4) {
        return 0;
    }
    return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8U) |
           (static_cast<uint32_t>(bytes[2]) << 16U) | (static_cast<uint32_t>(bytes[3]) << 24U);
}

/// @brief Retired instruction count (virtual time).
uint64_t mf_icount(void) {
    return current().cpu().icount();
}

/// @brief Copies the serial console out to a wasm linear-memory address.
///
/// @p dst is a host pointer (malloc arena), NOT a guest physical address:
/// the console lives in engine memory outside the guest window, and the
/// embedder reads it through an ordinary wasm pointer.
///
/// @return Bytes copied (the whole console when it fits).
uint64_t mf_read_console(uint32_t dst, uint32_t cap) {
    const std::span<const char> console = current().console();
    const uint64_t n = std::min<uint64_t>(console.size(), cap);
    if (n != 0) {
        // NOLINTNEXTLINE(performance-no-int-to-ptr) -- dst is a malloc'd wasm pointer
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(dst)), console.data(),
                    static_cast<std::size_t>(n));
    }
    return n;
}

/// @brief Writes a snapshot blob to @p dst (linear-memory offset).
/// @return Bytes written, or the needed length when @p cap is too small
///         (nothing is written in that case; the host retries).
uint64_t mf_snapshot(uint32_t dst, uint32_t cap) {
    const std::vector<uint8_t> blob = current().snapshot();
    if (blob.size() > cap) {
        return blob.size();
    }
    if (blob.size() != 0U && dst != 0U) {
        // NOLINTNEXTLINE(performance-no-int-to-ptr) -- dst is a malloc'd wasm pointer
        std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(dst)), blob.data(),
                    static_cast<std::size_t>(blob.size()));
    }
    return blob.size();
}

/// @brief Copies bytes into guest physical RAM.
/// @param[in] paddr Destination guest-physical address.
/// @param[in] src Source pointer (wasm linear memory).
/// @param[in] len Byte count.
/// @return 1 on success, 0 when the range does not fit.
uint32_t mf_write_guest(uint32_t paddr, uint32_t src, uint32_t len) {
    // In wasm32 a linear-memory address equals the byte offset.
    // NOLINTNEXTLINE(performance-no-int-to-ptr) -- wasm32 offsets are pointers
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(src));
    return current().ram().copy_in(paddr, std::span<const std::uint8_t>(bytes, len)) ? 1 : 0;
}

/// @brief Copies bytes out of guest physical RAM (the mirror of
///        mf_write_guest; the debugger harness reads state back this way).
/// @param[in] paddr Source guest-physical address.
/// @param[out] dst Destination pointer (wasm linear memory).
/// @param[in] len Byte count.
/// @return 1 on success, 0 when the range does not fit.
uint32_t mf_read_guest(uint32_t paddr, uint32_t dst, uint32_t len) {
    const std::span<const uint8_t> bytes = current().ram().view(paddr, len);
    if (bytes.size() != len) {
        return 0;
    }
    // NOLINTNEXTLINE(performance-no-int-to-ptr) -- wasm32 offsets are pointers
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(dst)), bytes.data(), len);
    return 1;
}

/// @brief Compiles the guest block at @p rip into a wasm module.
///
/// Returns a malloc'd module (the caller frees it) and writes its length
/// to @p out_len; 0 when the block cannot be lowered (the caller must
/// fall back to the interpreter).
/// @param[in] rip_lo Low 32 bits of the guest block address.
/// @param[in] rip_hi High 32 bits of the guest block address.
/// @param[in] max_insns Upper bound on instructions per block.
/// @param[out] out_len Module byte length.
/// @param[out] out_insns Where to store the lowered instruction count.
/// @return Pointer to the module bytes, or 0.
uint32_t mf_gpr_bridge_base(void);

uint32_t mf_wasm_block2(uint32_t rip_lo, uint32_t rip_hi, uint32_t max_insns, uint32_t* out_len,
                        uint32_t* out_insns, uint32_t* out_masks) {
    if (out_insns != nullptr) {
        *out_insns = 0;
    }
    if (out_masks != nullptr) {
        out_masks[0] = 0;
        out_masks[1] = 0;
    }
    struct InsnsSaver { // scope guard style: capture count on every return
        uint32_t* slot = nullptr;
        uint32_t count = 0;
        ~InsnsSaver() {
            if (slot != nullptr) {
                *slot = count;
            }
        }
    } saver{.slot = out_insns};
    const uint64_t rip = (static_cast<uint64_t>(rip_hi) << 32U) | rip_lo;
    using namespace micro_forge;
    *out_len = 0;
    std::vector<arch::x86_64::DecodedInsn> insns;
    uint64_t pc = rip;
    for (uint32_t step = 0; step < max_insns; ++step) {
        // Instruction fetch goes through the CPU MMU (pass-through until
        // paging is enabled), so kernel high-half rips and the page-side
        // low-paddr debug programs both resolve.
        // Virtual fetch: consecutive vaddr bytes may live on different
        // physical pages; a flat physical window would read the next
        // physical page's bytes (wrong imm/displacement across a page
        // boundary). Translate page by page.
        std::array<std::uint8_t, 16> vbuf{};
        for (unsigned i = 0; i < vbuf.size();) {
            const uint64_t va = pc + i;
            const auto base = current().cpu().fetch_paddr(va & ~0xFFFULL);
            if (base == 0) {
                *out_len = 0x102; // translation refused
                return 0;
            }
            const auto in_page = static_cast<unsigned>(va & 0xFFFULL);
            const auto want = static_cast<unsigned>(vbuf.size()) - i;
            const auto chunk = std::min(want, 0x1000U - in_page);
            const auto bytes =
                current().ram().view(static_cast<std::uint32_t>(base + in_page), chunk);
            if (bytes.size() != chunk) {
                if (!insns.empty()) {
                    break; // keep what already decoded, stop the slice here
                }
                *out_len = 0x102; // physical view out of range
                return 0;
            }
            std::ranges::copy(bytes, vbuf.begin() + static_cast<long>(i));
            i += chunk;
        }
        const std::span<const std::uint8_t> bytes{vbuf.data(), vbuf.size()};
        const auto decoded = arch::x86_64::decode_one(bytes);
        if (!decoded) {
            if (!insns.empty()) {
                break; // fall path ran into undecodable bytes: stop here
            }
            *out_len = 0x103; // decode refused the bytes
            return 0;
        }
        const bool imm_branch =
            decoded->ops[0].kind == micro_forge::arch::x86_64::Operand::Kind::kImm &&
            (decoded->mnemonic == arch::x86_64::Mnemonic::kJmp ||
             decoded->mnemonic == arch::x86_64::Mnemonic::kJcc);
        if (decoded->mnemonic == arch::x86_64::Mnemonic::kRet) {
            insns.push_back(*decoded); // ret ends the block; nothing follows
            break;
        }
        if (imm_branch) {
            insns.push_back(*decoded);
            if (decoded->mnemonic == arch::x86_64::Mnemonic::kJmp) {
                break;
            }
            pc += decoded->length;
            continue;
        }
        if (decoded->length == 0) {
            break;
        }
        insns.push_back(*decoded);
        pc += decoded->length;
    }
    if (insns.empty()) {
        *out_len = 0x104; // no instruction lowered
        return 0;
    }
    std::vector<std::uint8_t> body;
    const auto info = base::append_wasm_block(insns, rip, body, mf_gpr_bridge_base(),
                                              static_cast<std::uint32_t>(kGuestRam));
    if (info.lowered == 0) {
        *out_len = 0x105; // append_wasm_block produced nothing
        return 0;
    }
    saver.count = static_cast<uint32_t>(info.lowered);
    if (out_masks != nullptr) {
        // NOLINTNEXTLINE(bugprone-signed-bitwise) -- bit 31 packs flags liveness
        out_masks[0] = info.used_mask | (info.flags_used ? 1U << 31U : 0U);
        // NOLINTNEXTLINE(bugprone-signed-bitwise) -- bit 31 packs flags liveness
        out_masks[1] = info.dirty_mask | (info.flags_dirty ? 1U << 31U : 0U);
        // diagnostic extension slot: how many instructions the block holds
        // and which terminator stopped it (kNext/kStep/kJump/kBranch).
        out_masks[2] = static_cast<uint32_t>(info.term);
        out_masks[3] = info.stopped_at;
    }
    base::WasmModule module;
    module.add_memory(1);
    static constexpr std::array<base::WasmModule::ValType, 0> no_params = {};
    // The block returns the next guest rip (all-ones sentinel on ret).
    static constexpr std::array<base::WasmModule::ValType, 1> rip_result = {
        base::WasmModule::ValType::kI64,
    };
    using LocalDecl = std::pair<std::uint32_t, base::WasmModule::ValType>;
    static constexpr std::array<LocalDecl, 3> gpr_locals = {
        LocalDecl{16U, base::WasmModule::ValType::kI64},
        LocalDecl{9U, base::WasmModule::ValType::kI64},
        LocalDecl{3U, base::WasmModule::ValType::kI32},
    };
    const auto index = module.add_function(no_params, rip_result, body, gpr_locals);
    module.export_function("block", index);
    module.import_memory("e", "memory"); // blocks share the engine memory
    const auto bytes = module.bytes();
    auto* buffer = static_cast<std::uint8_t*>(std::malloc(bytes.size()));
    if (buffer == nullptr) {
        *out_len = 0x106; // allocator refused
        return 0;
    }
    std::memcpy(buffer, bytes.data(), bytes.size());
    *out_len = static_cast<std::uint32_t>(bytes.size());
    return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(buffer));
}

/// @brief Legacy single-out-param variant of mf_wasm_block2.
std::uint32_t mf_wasm_block(std::uint32_t rip_lo, std::uint32_t rip_hi, std::uint32_t max_insns,
                            std::uint32_t* out_len) {
    return mf_wasm_block2(rip_lo, rip_hi, max_insns, out_len, nullptr, nullptr);
}

/// @brief Reads one guest GPR slot (0-15) for the block run loop.
/// @param[in] index Register index (raw Reg value).
/// @return The 64-bit register content.
uint64_t mf_gpr_get(uint32_t index) {
    if (index >= 16) {
        return 0;
    }
    return current().cpu().gpr(static_cast<micro_forge::arch::x86_64::Reg>(index));
}

/// @brief Writes one guest GPR slot (0-15) for the block run loop.
/// @param[in] index Register index (raw Reg value).
/// @param[in] value The 64-bit register content.
void mf_gpr_set(uint32_t index, uint64_t value) {
    if (index < 16) {
        current().cpu().set_gpr(static_cast<micro_forge::arch::x86_64::Reg>(index), value);
    }
}

/// @brief Sets the guest RIP (the block loop advances it from block returns).
void mf_set_rip(uint64_t rip) {
    current().cpu().set_rip(rip);
}

/// @brief Guest instructions left before the next device event must surface.
/// @return The chain budget; the wasm run loop must stay on the interpreter
///         once a block would outlive it.
uint64_t mf_event_budget(void) {
    return current().cpu().event_budget();
}

/// @brief Retires block instructions through the interpreter accounting.
/// @param[in] count Instructions the caller executed in wasm form; feeds
///            the scheduler and interrupt recognition like Cpu::retire.
void mf_retire(uint32_t count) {
    current().cpu().retire(count);
}

/// @brief Translation generation: changes on every CR3 write or INVLPG.
uint32_t mf_tlb_epoch(void) {
    return current().cpu().tlb_epoch();
}

/// @brief Reads the six arithmetic flags packed cf|zf<<1|sf<<2|of<<3|pf<<4|af<<5.
uint32_t mf_gpr_bridge_base(void) {
    static const std::uint32_t bridge = [] {
        // 16 qword slots + flags/cr3/cr0/cpl cells for the block bridge
        // NOLINTNEXTLINE(performance-no-int-to-ptr) -- wasm32 offset of the mirror
        return static_cast<std::uint32_t>(
            reinterpret_cast<std::uintptr_t>(std::malloc(micro_forge::base::detail::kMirrorBytes)));
    }();
    return bridge;
}

/// @brief Publishes CR3/CR0/CPL for the block walk.
void mf_bridge_cpu_state(void) {
    const std::uint32_t base = mf_gpr_bridge_base();
    const auto& cpu = current().cpu();
    auto& cr = *reinterpret_cast<std::uint64_t*>( // NOLINT(performance-no-int-to-ptr)
        static_cast<std::uintptr_t>(base + 264));
    cr = cpu.control_register(2);                 // compact bank: CR0/CR2/CR3/CR4
    auto& wp = *reinterpret_cast<std::uint64_t*>( // NOLINT(performance-no-int-to-ptr)
        static_cast<std::uintptr_t>(base + 272));
    wp = cpu.control_register(0);
    auto& ring = *reinterpret_cast<std::uint8_t*>( // NOLINT(performance-no-int-to-ptr)
        static_cast<std::uintptr_t>(base + 280));
    ring = static_cast<std::uint8_t>(cpu.cpl());
}

void mf_gprs_flush(uint32_t mask) {
    const std::uint32_t base = mf_gpr_bridge_base();
    // NOLINTNEXTLINE(performance-no-int-to-ptr) -- wasm32 offset of the mirror
    auto* slots = reinterpret_cast<std::uint64_t*>(static_cast<std::uintptr_t>(base));
    const auto& cpu = current().cpu();
    // Walk the set bits only: a typical block touches three or four GPRs, so
    // this beats a fixed 16-iteration sweep.
    for (std::uint32_t bits = mask & 0xFFFFU; bits != 0U; bits &= bits - 1U) {
        const auto i = static_cast<unsigned>(std::countr_zero(bits));
        slots[i] = cpu.gpr(static_cast<micro_forge::arch::x86_64::Reg>(i));
    }
    if ((mask & (1U << 31U)) != 0U) {
        // NOLINTNEXTLINE(performance-no-int-to-ptr) -- flags cell lives in the mirror
        *reinterpret_cast<std::uint32_t*>(static_cast<std::uintptr_t>(base + 256)) =
            cpu.flags_code();
    }
    mf_bridge_cpu_state();
}

/// @brief Forwards a guest-store paddr to the decode-cache invalidator.
/// @param[in] paddr Physical address a wasm block stored to.
extern "C" void mf_note_store(uint64_t paddr) {
    current().cpu().note_store(paddr);
}

/// @brief Monotonic count of decode-cache flushes (self-modifying code).
/// @return External block caches must recompile when this value changes.
extern "C" uint64_t mf_code_epoch(void) {
    return current().cpu().code_epoch();
}

/// @brief Reads dirty GPRs/flags back from the mirror after a block ran.
/// @param[in] mask Bit i set commits GPR i; bit 31 commits the flags cell.
void mf_gprs_commit(uint32_t mask) {
    const std::uint32_t base = mf_gpr_bridge_base();
    // NOLINTNEXTLINE(performance-no-int-to-ptr) -- wasm32 offset of the mirror
    const auto* slots = reinterpret_cast<const std::uint64_t*>(static_cast<std::uintptr_t>(base));
    auto& cpu = current().cpu();
    for (std::uint32_t bits = mask & 0xFFFFU; bits != 0U; bits &= bits - 1U) {
        const auto i = static_cast<unsigned>(std::countr_zero(bits));
        cpu.set_gpr(static_cast<micro_forge::arch::x86_64::Reg>(i), slots[i]);
    }
    if ((mask & (1U << 31U)) != 0U) {
        const auto* const flags =
            reinterpret_cast<const std::uint32_t*>( // NOLINT(performance-no-int-to-ptr)
                static_cast<std::uintptr_t>(base + 256));
        cpu.set_flags_code(*flags);
    }
}

/// @brief Reads up to 8 guest code bytes at a virtual address (diagnostic).
/// @param[in] rip_hi High 32 bits of the virtual address.
/// @param[in] rip_lo Low 32 bits.
/// @return The first 4 bytes at the translated physical address, or 0.
uint32_t mf_fetch_peek(uint32_t rip_hi, uint32_t rip_lo) {
    const auto paddr = current().cpu().fetch_paddr((static_cast<uint64_t>(rip_hi) << 32U) | rip_lo);
    const auto bytes = current().ram().view(static_cast<uint32_t>(paddr), 4);
    if (bytes.size() != 4) {
        return 0;
    }
    return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8U) |
           (static_cast<uint32_t>(bytes[2]) << 16U) | (static_cast<uint32_t>(bytes[3]) << 24U);
}

uint32_t mf_flags_get(void) {
    return current().cpu().flags_code();
}

/// @brief Writes the six arithmetic flags from the packed layout.
/// @param[in] code Packed flags (see mf_flags_get).
void mf_flags_set(uint32_t code) {
    current().cpu().set_flags_code(code);
}

/// @brief Restores the machine from a blob at @p src (linear-memory offset).
/// @return 0 on success, else the SnapshotError ordinal + 1.
uint32_t mf_restore(uint32_t src, uint32_t len) {
    // NOLINTNEXTLINE(performance-no-int-to-ptr) -- src is a malloc'd wasm pointer
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(src));
    const std::span<const std::uint8_t> blob{bytes, static_cast<std::size_t>(len)};
    const auto refused = current().restore(blob);
    return !refused.has_value() ? static_cast<uint32_t>(refused.error()) + 1U : 0U;
}
}
