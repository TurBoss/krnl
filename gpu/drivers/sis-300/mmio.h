// Register access of the SiS 300 and 6326 drivers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::sis300 {

inline void sis_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
inline uint32_t r32(uintptr_t mmio, uintptr_t off) { return mmio_r32(mmio, off); }
inline void w32(uintptr_t mmio, uintptr_t off, uint32_t v) { mmio_w32(mmio, off, v); }
inline void w16(uintptr_t mmio, uintptr_t off, uint16_t v) { *reinterpret_cast<volatile uint16_t*>(mmio + off) = abi::cpu_to_le16(v); }
inline void w8(uintptr_t mmio, uintptr_t off, uint8_t v) { *reinterpret_cast<volatile uint8_t*>(mmio + off) = v; }

} // namespace fb::sis300
