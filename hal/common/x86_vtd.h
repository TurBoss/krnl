// Intel VT-d: turns off the remapping of DMA and interrupts that the firmware left on
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace hal::x86 {

// Calls f(register base) for every remapping unit of the ACPI DMAR table.
template <class F> void vtd_units(const uint8_t* dmar, uint32_t len, F&& f) {
    for (uint32_t off = 48; dmar && off + 4u <= len;) {
        const uint8_t* e = dmar + off;
        const uint32_t type = e[0] | static_cast<uint32_t>(e[1]) << 8, n = e[2] | static_cast<uint32_t>(e[3]) << 8;
        if (n < 4u || n > len - off) return;
        uint64_t base = 0;
        for (uint32_t i = 0; type == 0u && n >= 16u && i < 8u; ++i) base |= static_cast<uint64_t>(e[8 + i]) << (8u * i);
        if (base) f(base);
        off += n;
    }
}

// Drivers hand physical addresses to their devices, which an active unit would reject. True if it was active.
inline bool vtd_disable(uint64_t base) {
    constexpr uint32_t kCommand = 0x18, kStatus = 0x1C, kProtected = 0x64;
    constexpr uint32_t kTranslation = 1u << 31, kInterrupts = 1u << 25, kPersistent = 0x96FFFFFFu;
    auto reg = [&](uint32_t off) -> volatile uint32_t& { return *reinterpret_cast<volatile uint32_t*>(base + off); };
    auto settle = [&](uint32_t off, uint32_t bit) { for (uint32_t i = 0; i < 1000000u && (reg(off) & bit); ++i) {} };
    uint32_t state = reg(kStatus);
    if (state == ~0u) return false;
    bool active = false;
    const uint32_t cap = reg(0x08);
    if ((cap & (3u << 5)) && (reg(kProtected) & 1u)) { // memory regions closed to DMA
        reg(kProtected) = reg(kProtected) & ~(1u << 31);
        settle(kProtected, 1u);
        active = true;
    }
    constexpr uint32_t kBits[] = {kTranslation, kInterrupts};
    for (const uint32_t bit : kBits) {
        if (!(state & bit)) continue;
        reg(kCommand) = state & kPersistent & ~bit;
        settle(kStatus, bit);
        state = reg(kStatus);
        active = true;
    }
    return active;
}

} // namespace hal::x86
