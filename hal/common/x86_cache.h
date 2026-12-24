// x86 write-back of CPU cache lines for devices that do not snoop (i810 GTT, Intel IGPs)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace hal::x86 {

inline uint32_t g_clflush_line = ~0u; // bytes per CLFLUSH, 0 without the instruction

// From CPUID leaf 1 EBX/EDX: CLFLUSH (EDX bit 19) and its line size in 8 byte units (EBX bits 15:8)
constexpr uint32_t clflush_line_of(uint32_t ebx, uint32_t edx) {
    return (edx & (1u << 19)) ? ((ebx >> 8 & 0xffu) ? (ebx >> 8 & 0xffu) * 8u : 64u) : 0u;
}

inline uint32_t clflush_line() {
    if (g_clflush_line == ~0u) {
        uint32_t a = 1, b = 0, c = 0, d = 0;
        asm volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
        g_clflush_line = clflush_line_of(b, d);
    }
    return g_clflush_line;
}

// HalOps::cache_wb_cpu: WBINVD reaches the caches of the calling CPU only
inline void wb_cpu() { asm volatile("wbinvd" ::: "memory"); }

// Without CLFLUSH the kernel writes back the other CPUs' caches through cache_wb_cpu
using WbCpu = void (*)();
constexpr WbCpu cache_wb_cpu_for(uint32_t line) { return line ? nullptr : wb_cpu; }

// Writes back [va, va + len): CLFLUSH between MFENCEs, which reaches every CPU's cache, where CPUID has it, else WBINVD
// (i586, Pentium III, Athlon MP), which the kernel repeats on the other CPUs through cache_wb_cpu
inline void cache_clean_va(uintptr_t va, size_t len) {
    if (!clflush_line() || !va) return wb_cpu();
    asm volatile("mfence" ::: "memory");
    for (uintptr_t p = va & ~static_cast<uintptr_t>(g_clflush_line - 1u); p < va + len; p += g_clflush_line)
        asm volatile("clflush (%0)" : : "r"(p) : "memory");
    asm volatile("mfence" ::: "memory");
}

} // namespace hal::x86
