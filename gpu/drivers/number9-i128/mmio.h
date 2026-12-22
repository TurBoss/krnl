// Register access of the Number Nine Revolution IV
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::i128 {

inline uint32_t r32(uintptr_t regs, uintptr_t off) { return mmio_r32(regs, off); }
inline void w32(uintptr_t regs, uintptr_t off, uint32_t v) {
    mmio_w32(regs, off, v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

} // namespace fb::i128
