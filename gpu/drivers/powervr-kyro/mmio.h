// Register, PCI configuration and time access of the KYRO driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/pci_client.h"
#include "common/ring_client.h"
#include "drivers/common/gpu_util.h"
#include "core/i2c.h"

namespace fb::kyro {

inline uint32_t r32(uintptr_t regs, uint32_t off) { return mmio_r32(regs, off); }
inline void w32(uintptr_t regs, uint32_t off, uint32_t v) {
    mmio_w32(regs, off, v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
// The I2C ports are 16-bit registers
inline uint16_t r16(uintptr_t regs, uint32_t off) { return abi::le16_to_cpu(*reinterpret_cast<volatile uint16_t*>(regs + off)); }
inline void w16(uintptr_t regs, uint32_t off, uint16_t v) {
    *reinterpret_cast<volatile uint16_t*>(regs + off) = abi::cpu_to_le16(v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
inline void cfg_w16(abi::IoRing* ring, uint32_t bdf, uint16_t off, uint16_t v) {
    const uint32_t shift = 8u * (off & 2u);
    if (ring) (void)usr::pci_cfg_write_masked(*ring, bdf, off, uint32_t{v} << shift, 0xffffu << shift);
}
inline uint64_t now_us(abi::IoRing* ring) { return ring ? usr::clock_us(*ring) : 0; }
inline void sleep_ms(abi::IoRing* ring, uint32_t ms) {
    if (ring) usr::sleep_ms(*ring, ms);
}
inline void delay_us(abi::IoRing*, uint32_t us) { i2c::udelay(us); }

} // namespace fb::kyro
