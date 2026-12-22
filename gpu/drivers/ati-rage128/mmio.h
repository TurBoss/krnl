// Register access of ATI Rage 128 (Rage 128 GL/VR, 4X, Pro, Pro Ultra, Mobility M3/M4)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::r128 {

inline void r128_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

// BAR2: 16 KB of registers, little-endian on any host
inline uint32_t r32(uintptr_t mmio, uintptr_t off) { return mmio_r32(mmio, off); }
inline void w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    mmio_w32(mmio, off, v);
    r128_mb();
}
inline uint8_t r8(uintptr_t mmio, uintptr_t off) { return *reinterpret_cast<volatile uint8_t*>(mmio + off); }
inline void w8(uintptr_t mmio, uintptr_t off, uint8_t v) {
    *reinterpret_cast<volatile uint8_t*>(mmio + off) = v;
    r128_mb();
}

} // namespace fb::r128
