// Register access of the VISUALIZE-FX: big-endian words on the bus, as the raw stores of the PA-RISC drivers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"

#include <stdint.h>

namespace fb::visfx {

// True when w64 is one bus doubleword: then the FIFO counts 4 entries per pair
#if __SIZEOF_POINTER__ == 8 || defined(__hppa__)
constexpr bool wide_stores() { return true; }
#else
constexpr bool wide_stores() { return false; }
#endif

inline uint8_t r8(uintptr_t base, uintptr_t off) { return *reinterpret_cast<volatile uint8_t*>(base + off); }
inline uint32_t r32(uintptr_t base, uintptr_t off) { return abi::be32_to_cpu(*reinterpret_cast<volatile uint32_t*>(base + off)); }
inline void w32(uintptr_t base, uintptr_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(base + off) = abi::cpu_to_be32(v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
// first to off, second to off + 4 in one store where the CPU has it (HP's fstd,o on 32-bit PA-RISC)
inline void w64(uintptr_t base, uintptr_t off, uint32_t first, uint32_t second) {
#if __SIZEOF_POINTER__ == 8
    *reinterpret_cast<volatile uint64_t*>(base + off) = abi::cpu_to_be64(uint64_t{first} << 32 | second);
#elif defined(__hppa__)
    const uint64_t q = uint64_t{first} << 32 | second;
    double d;
    __builtin_memcpy(&d, &q, sizeof(d));
    asm volatile("fstds %0,0(%1)" : : "f"(d), "r"(base + off) : "memory");
#else
    *reinterpret_cast<volatile uint32_t*>(base + off) = abi::cpu_to_be32(first);
    *reinterpret_cast<volatile uint32_t*>(base + off + 4) = abi::cpu_to_be32(second);
#endif
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

} // namespace fb::visfx
