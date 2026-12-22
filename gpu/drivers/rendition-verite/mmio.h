// Register access of the Rendition Verite
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::verite {

inline uint8_t r8(uintptr_t base, uint32_t off) { return *reinterpret_cast<volatile uint8_t*>(base + off); }
inline uint16_t r16(uintptr_t base, uint32_t off) { return abi::le16_to_cpu(*reinterpret_cast<volatile uint16_t*>(base + off)); }
inline uint32_t r32(uintptr_t base, uint32_t off) { return mmio_r32(base, off); }
inline void w8(uintptr_t base, uint32_t off, uint8_t v) {
    *reinterpret_cast<volatile uint8_t*>(base + off) = v;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
inline void w16(uintptr_t base, uint32_t off, uint16_t v) {
    *reinterpret_cast<volatile uint16_t*>(base + off) = abi::cpu_to_le16(v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
inline void w32(uintptr_t base, uint32_t off, uint32_t v) {
    mmio_w32(base, off, v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

} // namespace fb::verite
