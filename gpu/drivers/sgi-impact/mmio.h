// Register access of the SGI IMPACT: big-endian XIO/GIO registers, 64-bit FIFO stores
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include <stdint.h>

namespace fb::impact {

inline uint32_t r32(uintptr_t base, uint32_t off) { return abi::be32_to_cpu(*reinterpret_cast<volatile uint32_t*>(base + off)); }
inline uint8_t r8(uintptr_t base, uint32_t off) { return *reinterpret_cast<volatile uint8_t*>(base + off); }
inline uint16_t r16(uintptr_t base, uint32_t off) { return abi::be16_to_cpu(*reinterpret_cast<volatile uint16_t*>(base + off)); }
inline void w32(uintptr_t base, uint32_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(base + off) = abi::cpu_to_be32(v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
inline void w64(uintptr_t base, uint32_t off, uint64_t v) {
    *reinterpret_cast<volatile uint64_t*>(base + off) = abi::cpu_to_be64(v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
inline void w16(uintptr_t base, uint32_t off, uint16_t v) {
    *reinterpret_cast<volatile uint16_t*>(base + off) = abi::cpu_to_be16(v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
inline void w8(uintptr_t base, uint32_t off, uint8_t v) {
    *reinterpret_cast<volatile uint8_t*>(base + off) = v;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

} // namespace fb::impact
