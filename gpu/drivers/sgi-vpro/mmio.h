// Register access of the SGI VPro: big-endian XIO registers, 64-bit stores to the ports
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include <stdint.h>

namespace fb::vpro {

inline uint32_t r32(uintptr_t base, uint32_t off) { return abi::be32_to_cpu(*reinterpret_cast<volatile uint32_t*>(base + off)); }
inline void w32(uintptr_t base, uint32_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(base + off) = abi::cpu_to_be32(v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
// The high word reaches the board first
inline void w64(uintptr_t base, uint32_t off, uint64_t v) {
    *reinterpret_cast<volatile uint64_t*>(base + off) = abi::cpu_to_be64(v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

} // namespace fb::vpro
