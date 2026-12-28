/**
 * @file cppos_virt.cpp
 * @brief Wires the cppos firmware console and physical RAM to the RV64 hart.
 * @version 0.1.0
 */
#include "micro_forge/machines/cppos_virt.hpp"
#include "micro_forge/base/run_result.hpp"

#include <cstdint>
#include <cstring>
#include <span>

namespace micro_forge::machines {

CpposVirt::CpposVirt(uint32_t divisor) : ram_(kRamSize), cpu_(ram_, kBase, serial_, divisor) {
    console_.reserve(4096);
    serial_.set_output([this](uint8_t byte) {
        console_.push_back(static_cast<char>(byte));
        // A single SBI call emits at most two bytes. Grow only between slices.
        if (console_.capacity() - console_.size() < 2) {
            cpu_.request_yield();
        }
    });
}

void CpposVirt::boot(uint64_t entry, uint64_t stack) {
    serial_.reset();
    console_.clear();
    cpu_.reset(entry, stack);
}

bool CpposVirt::load_image(uint64_t address, std::span<const uint8_t> image) {
    if (address < kBase || image.size() > ram_.size() ||
        address - kBase > ram_.size() - image.size()) {
        return false;
    }
    if (!image.empty()) {
        std::memmove(&ram_[address - kBase], image.data(), image.size());
        cpu_.invalidate_reservation();
    }
    return true;
}

RunResult CpposVirt::run_for(uint64_t budget) {
    if (console_.capacity() - console_.size() < 2) {
        console_.reserve(console_.capacity() * 2);
    }
    return cpu_.run(budget);
}

} // namespace micro_forge::machines
