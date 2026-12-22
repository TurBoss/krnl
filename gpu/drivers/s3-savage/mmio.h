// Register access of S3 Savage
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::savage {

inline void sav_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

inline uint32_t r32(uintptr_t mmio, uintptr_t off) { return mmio_r32(mmio, off); }
inline void w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    mmio_w32(mmio, off, v);
    sav_mb();
}
inline void bci_w32(uintptr_t mmio, uintptr_t off, uint32_t v) { mmio_w32(mmio, off, v); } // the caller fences a run
inline void w16(uintptr_t mmio, uintptr_t off, uint16_t v) {
    *reinterpret_cast<volatile uint16_t*>(mmio + off) = abi::cpu_to_le16(v);
    sav_mb();
}

} // namespace fb::savage
