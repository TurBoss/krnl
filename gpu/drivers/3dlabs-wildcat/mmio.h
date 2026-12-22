// Register access of the 3Dlabs Wildcat II
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::wildcat {

inline void wc_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

// 0x4010 and the configuration block are read as bytes: a 32 bit read of 0x4010 while the GA works bus-errors
inline uint8_t r8(uintptr_t mmio, uintptr_t off) { return mmio_r8(mmio, off); }
inline uint32_t r32(uintptr_t mmio, uintptr_t off) { return mmio_r32(mmio, off); }
inline void w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    mmio_w32(mmio, off, v);
    wc_mb();
}
// FIFO words: ordered by the fence of the next register access
inline void w32_fast(uintptr_t mmio, uintptr_t off, uint32_t v) { mmio_w32(mmio, off, v); }

} // namespace fb::wildcat
