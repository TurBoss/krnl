// Register and frame buffer access of the TGA driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::tga {

// Each store reaches the card before the next: in fill, copy and span modes stores are engine commands
inline uint32_t r32(uintptr_t base, uintptr_t off) { return mmio_r32(base, off); }
inline void w32(uintptr_t base, uintptr_t off, uint32_t v) {
    mmio_w32(base, off, v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
// Register pairs (Z value and increment) as one 64-bit store where the CPU has them, as the vendor's Alpha code
inline void w64(uintptr_t base, uintptr_t off, uint32_t lo, uint32_t hi) {
#if __SIZEOF_POINTER__ == 8
    *reinterpret_cast<volatile uint64_t*>(base + off) = abi::cpu_to_le64(uint64_t{hi} << 32 | lo);
#else
    mmio_w32(base, off, lo);
    mmio_w32(base, off + 4, hi);
#endif
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

} // namespace fb::tga
