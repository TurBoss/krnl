// Shared PowerPC (32-bit and 64-bit) FPU and AltiVec/VMX register save/restore
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hal/hal.h"

namespace hal::ppc {

#ifdef __powerpc64__
using MsrWord = uint64_t;
#define HAL_PPC_MTMSR "mtmsrd"
#else
using MsrWord = uint32_t;
#define HAL_PPC_MTMSR "mtmsr"
#endif

inline void fpu_save(uint8_t* p) {
    MsrWord msr = 0, msr_fp = 0;
    asm volatile(
        "mfmsr %[msr]\n"
        "ori %[msr_fp], %[msr], 0x2000\n"
        HAL_PPC_MTMSR " %[msr_fp]\nisync\n"
        "stfd 0,   0(%[p])\n"  "stfd 1,   8(%[p])\n"  "stfd 2,  16(%[p])\n"  "stfd 3,  24(%[p])\n"
        "stfd 4,  32(%[p])\n"  "stfd 5,  40(%[p])\n"  "stfd 6,  48(%[p])\n"  "stfd 7,  56(%[p])\n"
        "stfd 8,  64(%[p])\n"  "stfd 9,  72(%[p])\n"  "stfd 10, 80(%[p])\n"  "stfd 11, 88(%[p])\n"
        "stfd 12, 96(%[p])\n"  "stfd 13,104(%[p])\n"  "stfd 14,112(%[p])\n"  "stfd 15,120(%[p])\n"
        "stfd 16,128(%[p])\n"  "stfd 17,136(%[p])\n"  "stfd 18,144(%[p])\n"  "stfd 19,152(%[p])\n"
        "stfd 20,160(%[p])\n"  "stfd 21,168(%[p])\n"  "stfd 22,176(%[p])\n"  "stfd 23,184(%[p])\n"
        "stfd 24,192(%[p])\n"  "stfd 25,200(%[p])\n"  "stfd 26,208(%[p])\n"  "stfd 27,216(%[p])\n"
        "stfd 28,224(%[p])\n"  "stfd 29,232(%[p])\n"  "stfd 30,240(%[p])\n"  "stfd 31,248(%[p])\n"
        "mffs 0\nstfd 0, 256(%[p])\nlfd 0, 0(%[p])\n"
        HAL_PPC_MTMSR " %[msr]\nisync\n"
        : [msr] "=&r"(msr), [msr_fp] "=&r"(msr_fp)
        : [p] "b"(p)
        : "memory");
}

inline void fpu_restore(const uint8_t* p) {
    MsrWord msr = 0, msr_fp = 0;
    asm volatile(
        "mfmsr %[msr]\n"
        "ori %[msr_fp], %[msr], 0x2000\n"
        HAL_PPC_MTMSR " %[msr_fp]\nisync\n"
        "lfd 0, 256(%[p])\nmtfsf 0xFF, 0\n"
        "lfd 0,   0(%[p])\n"  "lfd 1,   8(%[p])\n"  "lfd 2,  16(%[p])\n"  "lfd 3,  24(%[p])\n"
        "lfd 4,  32(%[p])\n"  "lfd 5,  40(%[p])\n"  "lfd 6,  48(%[p])\n"  "lfd 7,  56(%[p])\n"
        "lfd 8,  64(%[p])\n"  "lfd 9,  72(%[p])\n"  "lfd 10, 80(%[p])\n"  "lfd 11, 88(%[p])\n"
        "lfd 12, 96(%[p])\n"  "lfd 13,104(%[p])\n"  "lfd 14,112(%[p])\n"  "lfd 15,120(%[p])\n"
        "lfd 16,128(%[p])\n"  "lfd 17,136(%[p])\n"  "lfd 18,144(%[p])\n"  "lfd 19,152(%[p])\n"
        "lfd 20,160(%[p])\n"  "lfd 21,168(%[p])\n"  "lfd 22,176(%[p])\n"  "lfd 23,184(%[p])\n"
        "lfd 24,192(%[p])\n"  "lfd 25,200(%[p])\n"  "lfd 26,208(%[p])\n"  "lfd 27,216(%[p])\n"
        "lfd 28,224(%[p])\n"  "lfd 29,232(%[p])\n"  "lfd 30,240(%[p])\n"  "lfd 31,248(%[p])\n"
        HAL_PPC_MTMSR " %[msr]\nisync\n"
        : [msr] "=&r"(msr), [msr_fp] "=&r"(msr_fp)
        : [p] "b"(p)
        : "memory");
}

inline void altivec_save(hal::TaskContext::AltiVecState& v) {
    MsrWord msr = 0, msr_v = 0;
    uint32_t vrsave = 0;
    uint8_t* p = v.regs;
    asm volatile(
        ".machine push\n.machine altivec\n"
        "mfmsr %[msr]\n"
        "oris %[msr_v], %[msr], 0x0200\n"
        HAL_PPC_MTMSR " %[msr_v]\nisync\n"
        "stvx 0, 0, %[p]\naddi %[p], %[p], 16\n"  "stvx 1, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 2, 0, %[p]\naddi %[p], %[p], 16\n"  "stvx 3, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 4, 0, %[p]\naddi %[p], %[p], 16\n"  "stvx 5, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 6, 0, %[p]\naddi %[p], %[p], 16\n"  "stvx 7, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 8, 0, %[p]\naddi %[p], %[p], 16\n"  "stvx 9, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 10, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 11, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 12, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 13, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 14, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 15, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 16, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 17, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 18, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 19, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 20, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 21, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 22, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 23, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 24, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 25, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 26, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 27, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 28, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 29, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 30, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 31, 0, %[p]\n"
        "mfvscr 0\nstvx 0, 0, %[vscr]\n"
        "lvx 0, 0, %[v0]\n"
        "mfspr %[vrsave], 256\n"
        HAL_PPC_MTMSR " %[msr]\nisync\n.machine pop\n"
        : [p] "+&b"(p), [msr] "=&r"(msr), [msr_v] "=&r"(msr_v), [vrsave] "=&r"(vrsave)
        : [vscr] "b"(v.vscr), [v0] "b"(v.regs)
        : "memory");
    v.vrsave = vrsave;
    v.valid = 1;
}

inline void altivec_restore(const hal::TaskContext::AltiVecState& v) {
    MsrWord msr = 0, msr_v = 0;
    const uint8_t* p = v.regs;
    asm volatile(
        ".machine push\n.machine altivec\n"
        "mfmsr %[msr]\n"
        "oris %[msr_v], %[msr], 0x0200\n"
        HAL_PPC_MTMSR " %[msr_v]\nisync\n"
        "mtspr 256, %[vrsave]\n"
        "lvx 0, 0, %[vscr]\nmtvscr 0\n"
        "lvx 0, 0, %[p]\naddi %[p], %[p], 16\n"  "lvx 1, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 2, 0, %[p]\naddi %[p], %[p], 16\n"  "lvx 3, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 4, 0, %[p]\naddi %[p], %[p], 16\n"  "lvx 5, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 6, 0, %[p]\naddi %[p], %[p], 16\n"  "lvx 7, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 8, 0, %[p]\naddi %[p], %[p], 16\n"  "lvx 9, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 10, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 11, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 12, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 13, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 14, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 15, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 16, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 17, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 18, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 19, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 20, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 21, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 22, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 23, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 24, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 25, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 26, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 27, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 28, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 29, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 30, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 31, 0, %[p]\n"
        HAL_PPC_MTMSR " %[msr]\nisync\n.machine pop\n"
        : [p] "+&b"(p), [msr] "=&r"(msr), [msr_v] "=&r"(msr_v)
        : [vscr] "b"(v.vscr), [vrsave] "r"(v.vrsave)
        : "memory");
}

#undef HAL_PPC_MTMSR

} // namespace hal::ppc
