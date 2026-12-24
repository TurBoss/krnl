// Register, PCI configuration and delay access of the 3dfx Voodoo driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/pci_client.h"
#include "core/i2c.h"
#include "drivers/common/gpu_util.h"

namespace fb::voodoo {

inline void vd_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
inline uint32_t r32(uintptr_t mmio, uintptr_t off) { return mmio_r32(mmio, off); }
inline void w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    mmio_w32(mmio, off, v);
    vd_mb();
}
// SST-1 and Voodoo2: 16-bit pixels of the linear frame buffer in BAR0
inline uint16_t r16(uintptr_t mmio, uintptr_t off) { return abi::le16_to_cpu(*reinterpret_cast<volatile uint16_t*>(mmio + off)); }
inline void w16(uintptr_t mmio, uintptr_t off, uint16_t v) { *reinterpret_cast<volatile uint16_t*>(mmio + off) = abi::cpu_to_le16(v); }
inline uint32_t cfg_r32(abi::IoRing* ring, uint32_t bdf, uint16_t off) {
    uint32_t v = 0;
    if (ring) (void)usr::pci_cfg_read32(*ring, bdf, off, &v);
    return v;
}
inline void cfg_w32(abi::IoRing* ring, uint32_t bdf, uint16_t off, uint32_t v) {
    if (ring) (void)usr::pci_cfg_write_masked(*ring, bdf, off, v, ~0u);
}
inline void delay_us(uint32_t us) { i2c::udelay(us); }

} // namespace fb::voodoo
