// Register access of AMD R300 to R500
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::r300 {

inline void r300_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

inline uint32_t mmio_rd(uintptr_t mmio, uintptr_t off) { return mmio_r32(mmio, off); }
inline void mmio_wr(uintptr_t mmio, uintptr_t off, uint32_t v) {
    mmio_w32(mmio, off, v);
    r300_mb();
}

} // namespace fb::r300
