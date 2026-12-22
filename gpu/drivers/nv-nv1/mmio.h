// Register and local memory access of the NV1 driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::nv1 {

inline uint32_t r32(uintptr_t regs, uint32_t off) { return mmio_r32(regs, off); }
inline void w32(uintptr_t regs, uint32_t off, uint32_t v) {
    mmio_w32(regs, off, v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
// Words of local memory for the probes, which see aliases and missing memory
inline uint32_t fb_r32(volatile uint32_t* fb, uint32_t off) { return abi::le32_to_cpu(fb[off / 4]); }
inline void fb_w32(volatile uint32_t* fb, uint32_t off, uint32_t v) {
    fb[off / 4] = abi::cpu_to_le32(v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

} // namespace fb::nv1
