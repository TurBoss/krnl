// Message signalled interrupts of the local APICs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hal/hal.h"

namespace hal::x86 {

constexpr uint32_t kMsiFirstVector = 0x40, kMsiLastVector = 0xEF, kSyscallVector = 0x80;
constexpr uint32_t kMsiPerCpu = kMsiLastVector - kMsiFirstVector + 1u;
constexpr uint32_t kMsiFirstIrq = 256; // above the interrupt lines: each CPU has its own kMsiPerCpu numbers

constexpr bool is_msi_vector(uint64_t v) { return v >= kMsiFirstVector && v <= kMsiLastVector && v != kSyscallVector; }
constexpr IrqId msi_irq(CpuId cpu, uint32_t vector) { return kMsiFirstIrq + cpu * kMsiPerCpu + vector - kMsiFirstVector; }

// Vectors of one CPU that devices use.
class MsiVectors {
public:
    bool alloc(CpuId cpu, uint32_t apic_id, MsiRoute* out) {
        if (apic_id > 0xFEu) return false; // needs interrupt remapping
        for (uint32_t v = kMsiFirstVector; v <= kMsiLastVector; ++v) {
            uint32_t& word = used_[(v - kMsiFirstVector) / 32u];
            const uint32_t bit = 1u << ((v - kMsiFirstVector) % 32u);
            if (!is_msi_vector(v) || (word & bit) != 0) continue;
            word |= bit;
            *out = MsiRoute{.addr = 0xFEE00000u | (apic_id << 12), .data = v, .irq = msi_irq(cpu, v)};
            return true;
        }
        return false;
    }
    void release(IrqId irq) {
        const uint32_t i = (irq - kMsiFirstIrq) % kMsiPerCpu;
        used_[i / 32u] &= ~(1u << (i % 32u));
    }

private:
    uint32_t used_[(kMsiPerCpu + 31u) / 32u];
};

} // namespace hal::x86
