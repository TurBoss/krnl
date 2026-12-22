// Register access of ATI Mach64 (3D Rage Pro, Rage LT Pro, Rage XL/XC, Rage Mobility)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::mach64 {

inline void m64_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

// The register window: block 1 at 0x000, block 0 at 0x400, little-endian on any host
inline uint32_t r32(uintptr_t mmio, uintptr_t off) { return mmio_r32(mmio, off); }
inline void w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    mmio_w32(mmio, off, v);
    m64_mb();
}
inline uint8_t r8(uintptr_t mmio, uintptr_t off) { return *reinterpret_cast<volatile uint8_t*>(mmio + off); }
inline void w8(uintptr_t mmio, uintptr_t off, uint8_t v) {
    *reinterpret_cast<volatile uint8_t*>(mmio + off) = v;
    m64_mb();
}

} // namespace fb::mach64
