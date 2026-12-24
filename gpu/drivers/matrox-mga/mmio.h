// Register access of Matrox MGA
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"
#include "core/i2c.h"

namespace fb::mga {

inline void mga_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

inline uint8_t r8(uintptr_t mmio, uintptr_t off) {
    return *reinterpret_cast<volatile uint8_t*>(mmio + off);
}
inline uint32_t r32(uintptr_t mmio, uintptr_t off) {
    return mmio_r32(mmio, off);
}
inline void w8(uintptr_t mmio, uintptr_t off, uint8_t v) {
    *reinterpret_cast<volatile uint8_t*>(mmio + off) = v;
    mga_mb();
}
inline void w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    mmio_w32(mmio, off, v);
    mga_mb();
}
inline void w32_fast(uintptr_t mmio, uintptr_t off, uint32_t v) {
    mmio_w32(mmio, off, v);
}

inline void mga_udelay(uint32_t us) { i2c::udelay(us); }
inline void mga_msleep(abi::IoRing* ring, uint32_t ms) { i2c::msleep(ring, ms); }
inline uint64_t mga_now_us() { return i2c::now_us(); }

// Video memory words of the size probe
inline uint16_t vr16(volatile void* fb, size_t off) {
    const uint16_t v = *reinterpret_cast<volatile uint16_t*>(static_cast<volatile uint8_t*>(fb) + off);
    mga_mb();
    return v;
}
inline void vw16(volatile void* fb, size_t off, uint16_t v) {
    *reinterpret_cast<volatile uint16_t*>(static_cast<volatile uint8_t*>(fb) + off) = v;
    mga_mb();
}
inline uint32_t vr32(volatile void* fb, size_t off) {
    const uint32_t v = *reinterpret_cast<volatile uint32_t*>(static_cast<volatile uint8_t*>(fb) + off);
    mga_mb();
    return v;
}
inline void vw32(volatile void* fb, size_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(static_cast<volatile uint8_t*>(fb) + off) = v;
    mga_mb();
}

} // namespace fb::mga
