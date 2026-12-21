// C99 floating-point environment (<fenv.h>) for x86, x86-64, AArch64 and RISC-V
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/fenv.h"

#include <stdint.h>

namespace {

#if defined(__x86_64__) || defined(__i386__)
struct X87Env {
    uint32_t control, status, tag, ip, cs, dp, ds;
};

inline uint16_t x87_cw() {
    uint16_t cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    return cw;
}
inline void x87_set_cw(uint16_t cw) { __asm__ volatile("fldcw %0" : : "m"(cw)); }
inline uint16_t x87_sw() {
    uint16_t sw;
    __asm__ volatile("fnstsw %0" : "=m"(sw));
    return sw;
}
inline void x87_modify_status(uint32_t clear, uint32_t set) {
    X87Env env;
    __asm__ volatile("fnstenv %0" : "=m"(env));
    env.status = (env.status & ~clear) | set;
    __asm__ volatile("fldenv %0" : : "m"(env));
}
#if defined(__x86_64__) || defined(__SSE__)
#define KRNL_HAS_MXCSR 1
inline uint32_t mxcsr() {
    uint32_t v;
    __asm__ volatile("stmxcsr %0" : "=m"(v));
    return v;
}
inline void set_mxcsr(uint32_t v) { __asm__ volatile("ldmxcsr %0" : : "m"(v)); }
#endif

unsigned get_flags() {
    unsigned f = x87_sw() & FE_ALL_EXCEPT;
#ifdef KRNL_HAS_MXCSR
    f |= mxcsr() & FE_ALL_EXCEPT;
#endif
    return f;
}
void set_flags(unsigned clear, unsigned set) {
    x87_modify_status(clear & FE_ALL_EXCEPT, set & FE_ALL_EXCEPT);
#ifdef KRNL_HAS_MXCSR
    set_mxcsr((mxcsr() & ~(clear & FE_ALL_EXCEPT)) | (set & FE_ALL_EXCEPT));
#endif
}
int get_round() { return x87_cw() & 0xC00; }
bool set_round(int r) {
    if (r & ~0xC00) return false;
    x87_set_cw(static_cast<uint16_t>((x87_cw() & ~0xC00) | r));
#ifdef KRNL_HAS_MXCSR
    set_mxcsr((mxcsr() & ~0x6000u) | (static_cast<uint32_t>(r) << 3));
#endif
    return true;
}
#elif defined(__aarch64__)
inline uint64_t fpcr() { uint64_t v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); return v; }
inline void set_fpcr(uint64_t v) { __asm__ volatile("msr fpcr, %0" : : "r"(v)); }
inline uint64_t fpsr() { uint64_t v; __asm__ volatile("mrs %0, fpsr" : "=r"(v)); return v; }
inline void set_fpsr(uint64_t v) { __asm__ volatile("msr fpsr, %0" : : "r"(v)); }
unsigned get_flags() { return static_cast<unsigned>(fpsr()) & FE_ALL_EXCEPT; }
void set_flags(unsigned clear, unsigned set) {
    set_fpsr((fpsr() & ~static_cast<uint64_t>(clear & FE_ALL_EXCEPT)) | (set & FE_ALL_EXCEPT));
}
int get_round() { return static_cast<int>(fpcr() & 0xC00000u); }
bool set_round(int r) {
    if (r & ~0xC00000) return false;
    set_fpcr((fpcr() & ~static_cast<uint64_t>(0xC00000u)) | static_cast<uint64_t>(r));
    return true;
}
#elif defined(__arm__) && defined(__VFP_FP__)
inline uint32_t fpscr() { uint32_t v; __asm__ volatile("vmrs %0, fpscr" : "=r"(v)); return v; }
inline void set_fpscr(uint32_t v) { __asm__ volatile("vmsr fpscr, %0" : : "r"(v)); }
unsigned get_flags() { return fpscr() & FE_ALL_EXCEPT; }
void set_flags(unsigned clear, unsigned set) {
    set_fpscr((fpscr() & ~(clear & FE_ALL_EXCEPT)) | (set & FE_ALL_EXCEPT));
}
int get_round() { return static_cast<int>(fpscr() & 0xC00000u); }
bool set_round(int r) {
    if (r & ~0xC00000) return false;
    set_fpscr((fpscr() & ~0xC00000u) | static_cast<uint32_t>(r));
    return true;
}
#elif defined(__riscv) && defined(__riscv_flen)
unsigned get_flags() { unsigned long v; __asm__ volatile("frflags %0" : "=r"(v)); return static_cast<unsigned>(v) & FE_ALL_EXCEPT; }
void set_flags(unsigned clear, unsigned set) {
    unsigned long v;
    __asm__ volatile("frflags %0" : "=r"(v));
    v = (v & ~static_cast<unsigned long>(clear & FE_ALL_EXCEPT)) | (set & FE_ALL_EXCEPT);
    __asm__ volatile("fsflags %0" : : "r"(v));
}
int get_round() { unsigned long v; __asm__ volatile("frrm %0" : "=r"(v)); return static_cast<int>(v); }
bool set_round(int r) {
    if (r < 0 || r > 3) return false;
    __asm__ volatile("fsrm %0" : : "r"(static_cast<unsigned long>(r)));
    return true;
}
#elif defined(__ia64__)
inline uint64_t ia64_fpsr() {
    uint64_t v;
    __asm__ volatile("mov %0 = ar.fpsr" : "=r"(v));
    return v;
}
inline void ia64_set_fpsr(uint64_t v) { __asm__ volatile("mov ar.fpsr = %0" : : "r"(v)); }
// IA-64 ar.fpsr sf0: rc in bits [11:10] (0=nearest, 1=down, 2=up, 3=zero),
// sticky exception flags in bits [18:13] (bit13=V, bit15=Z, bit16=O, bit17=U, bit18=I).
unsigned get_flags() { return static_cast<unsigned>(ia64_fpsr() >> 13) & FE_ALL_EXCEPT; }
void set_flags(unsigned clear, unsigned set) {
    uint64_t v = ia64_fpsr();
    v &= ~(static_cast<uint64_t>(clear & FE_ALL_EXCEPT) << 13);
    v |= static_cast<uint64_t>(set & FE_ALL_EXCEPT) << 13;
    ia64_set_fpsr(v);
}
int get_round() { return static_cast<int>(ia64_fpsr() & 0xC00u); }
bool set_round(int r) {
    if (r & ~0xC00) return false;
    ia64_set_fpsr((ia64_fpsr() & ~0xC00ULL) | static_cast<uint64_t>(r));
    return true;
}
#else
// No accessible FPU environment: round-to-nearest only, exception flags are not tracked.
__thread unsigned t_soft_flags;
unsigned get_flags() { return t_soft_flags; }
void set_flags(unsigned clear, unsigned set) { t_soft_flags = (t_soft_flags & ~clear) | (set & FE_ALL_EXCEPT); }
int get_round() { return FE_TONEAREST; }
bool set_round(int r) { return r == FE_TONEAREST; }
#endif

} // namespace

extern "C" {

int feclearexcept(int excepts) {
    set_flags(static_cast<unsigned>(excepts), 0);
    return 0;
}

int fegetexceptflag(fexcept_t* flagp, int excepts) {
    if (!flagp) return -1;
    *flagp = get_flags() & static_cast<unsigned>(excepts);
    return 0;
}

int feraiseexcept(int excepts) {
    set_flags(0, static_cast<unsigned>(excepts));
    return 0;
}

int fesetexceptflag(const fexcept_t* flagp, int excepts) {
    if (!flagp) return -1;
    set_flags(static_cast<unsigned>(excepts), *flagp & static_cast<unsigned>(excepts));
    return 0;
}

int fetestexcept(int excepts) { return static_cast<int>(get_flags() & static_cast<unsigned>(excepts)); }

int fegetround(void) { return get_round(); }

int fesetround(int round) { return set_round(round) ? 0 : -1; }

int fegetenv(fenv_t* envp) {
    if (!envp) return -1;
    envp->control = static_cast<unsigned>(get_round());
    envp->status = get_flags();
    return 0;
}

int feholdexcept(fenv_t* envp) {
    if (fegetenv(envp) != 0) return -1;
    set_flags(FE_ALL_EXCEPT, 0);
    return 0;
}

int fesetenv(const fenv_t* envp) {
    if (envp == FE_DFL_ENV) {
        set_round(FE_TONEAREST);
        set_flags(FE_ALL_EXCEPT, 0);
        return 0;
    }
    if (!envp || !set_round(static_cast<int>(envp->control))) return -1;
    set_flags(FE_ALL_EXCEPT, envp->status);
    return 0;
}

int feupdateenv(const fenv_t* envp) {
    const unsigned raised = get_flags();
    if (fesetenv(envp) != 0) return -1;
    set_flags(0, raised);
    return 0;
}

} // extern "C"
