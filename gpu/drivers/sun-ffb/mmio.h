// Register and frame buffer access of Sun FFB/AFB: big-endian words on UPA
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "abi/endian.h"

namespace fb::ffb {

inline void io_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

inline uint32_t rd(uintptr_t a) { return abi::be32_to_cpu(*reinterpret_cast<volatile uint32_t*>(a)); }
inline void wr(uintptr_t a, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(a) = abi::cpu_to_be32(v); }
inline uint8_t rd8(uintptr_t a) { return *reinterpret_cast<volatile uint8_t*>(a); }
// Two pixels per bus transaction, the first one in the high word
inline uint64_t rd64(uintptr_t a) { return abi::be64_to_cpu(*reinterpret_cast<volatile uint64_t*>(a)); }
inline void wr64(uintptr_t a, uint64_t v) { *reinterpret_cast<volatile uint64_t*>(a) = abi::cpu_to_be64(v); }

// One 64-byte VIS block store (ASI_BLK_P) of 16 words; swap: the two words of each double word exchanged, as the
// Elite3D float SRAM port takes them
inline void block_store(uintptr_t a, const uint32_t* w, bool swap) {
#if defined(__sparc__) && defined(__arch64__)
    alignas(64) uint32_t b[16];
    for (uint32_t i = 0; i < 16; ++i) b[i] = w[swap ? i ^ 1u : i];
    asm volatile("wr %%g0, 4, %%fprs\n\t"
                 "ldda [%0] 0xf0, %%f0\n\t"
                 "membar #Sync\n\t"
                 "stda %%f0, [%1] 0xf0\n\t"
                 "membar #Sync"
                 : : "r"(b), "r"(a)
                 : "f0", "f1", "f2", "f3", "f4", "f5", "f6", "f7", "f8", "f9", "f10", "f11", "f12", "f13", "f14", "f15", "memory");
#else
    for (uint32_t i = 0; i < 16; i += 2) wr64(a + i * 4u, uint64_t{w[swap ? i + 1 : i]} << 32 | w[swap ? i : i + 1]);
#endif
}

// One 64-byte VIS block load, for its side effect of waiting for earlier block stores to the same port
inline void block_load(uintptr_t a) {
#if defined(__sparc__) && defined(__arch64__)
    asm volatile("wr %%g0, 4, %%fprs\n\t"
                 "ldda [%0] 0xf0, %%f0\n\t"
                 "membar #Sync"
                 : : "r"(a)
                 : "f0", "f1", "f2", "f3", "f4", "f5", "f6", "f7", "f8", "f9", "f10", "f11", "f12", "f13", "f14", "f15", "memory");
#else
    (void)rd64(a);
#endif
}

} // namespace fb::ffb
