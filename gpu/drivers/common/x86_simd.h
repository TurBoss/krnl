// Runtime-dispatched x86 MMX / 3DNow! fast paths (e.g. AMD K6-III)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace fb::simd {

struct Caps {
    bool mmx = false;
    bool dnow = false;
};

#if defined(__i386__)

inline Caps detect_caps() {
    Caps c;
    uint32_t eax, ebx, ecx, edx;
    // Standard CPUID leaf 1: EDX bit 23 = MMX.
    asm volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1u));
    c.mmx = (edx & (1u << 23)) != 0u;
    // Extended CPUID leaf 0x80000000 -> 0x80000001: EDX bit 31 = 3DNow!.
    asm volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0x80000000u));
    if (eax >= 0x80000001u) {
        asm volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0x80000001u));
        c.dnow = (edx & (1u << 31)) != 0u;
    }
    return c;
}

inline const Caps& caps() {
    static const Caps c = detect_caps();
    return c;
}

// 64-byte unrolled MMX copy (8 x movq per iteration), ~1.5-2x faster than rep movsb/movsd on K6-III.
inline void memcpy_fast(void* dst, const void* src, size_t n) {
    if (n < 64u || !caps().mmx) {
        __builtin_memcpy(dst, src, n);
        return;
    }
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);
    size_t chunks = n >> 6;
    asm volatile(
        "1:\n\t"
        "movq  0(%1), %%mm0\n\t"
        "movq  8(%1), %%mm1\n\t"
        "movq 16(%1), %%mm2\n\t"
        "movq 24(%1), %%mm3\n\t"
        "movq 32(%1), %%mm4\n\t"
        "movq 40(%1), %%mm5\n\t"
        "movq 48(%1), %%mm6\n\t"
        "movq 56(%1), %%mm7\n\t"
        "movq %%mm0,  0(%0)\n\t"
        "movq %%mm1,  8(%0)\n\t"
        "movq %%mm2, 16(%0)\n\t"
        "movq %%mm3, 24(%0)\n\t"
        "movq %%mm4, 32(%0)\n\t"
        "movq %%mm5, 40(%0)\n\t"
        "movq %%mm6, 48(%0)\n\t"
        "movq %%mm7, 56(%0)\n\t"
        "addl $64, %1\n\t"
        "addl $64, %0\n\t"
        "decl %2\n\t"
        "jnz 1b\n\t"
        : "+r"(d), "+r"(s), "+r"(chunks)
        :
        : "memory", "cc", "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
    if (caps().dnow) asm volatile("femms" ::: "memory");
    else asm volatile("emms" ::: "memory");
    const size_t rem = n & 63u;
    if (rem) __builtin_memcpy(d, s, rem);
}

// Column-major 4x4 matrix * (x, y, z, 1) using 3DNow! 2-wide float SIMD.
inline void mul3_3dnow(const float* m, const float* v, float* o) {
    asm volatile(
        "movd  0(%1), %%mm0\n\t"
        "movd  4(%1), %%mm1\n\t"
        "movd  8(%1), %%mm2\n\t"
        "punpckldq %%mm0, %%mm0\n\t"
        "punpckldq %%mm1, %%mm1\n\t"
        "punpckldq %%mm2, %%mm2\n\t"
        // Low pair: o[0], o[1]
        "movq  0(%0), %%mm3\n\t"
        "movq 16(%0), %%mm4\n\t"
        "movq 32(%0), %%mm5\n\t"
        "pfmul %%mm0, %%mm3\n\t"
        "pfmul %%mm1, %%mm4\n\t"
        "pfmul %%mm2, %%mm5\n\t"
        "pfadd %%mm4, %%mm3\n\t"
        "pfadd 48(%0), %%mm5\n\t"
        "pfadd %%mm5, %%mm3\n\t"
        "movq %%mm3, 0(%2)\n\t"
        // High pair: o[2], o[3]
        "movq  8(%0), %%mm3\n\t"
        "movq 24(%0), %%mm4\n\t"
        "movq 40(%0), %%mm5\n\t"
        "pfmul %%mm0, %%mm3\n\t"
        "pfmul %%mm1, %%mm4\n\t"
        "pfmul %%mm2, %%mm5\n\t"
        "pfadd %%mm4, %%mm3\n\t"
        "pfadd 56(%0), %%mm5\n\t"
        "pfadd %%mm5, %%mm3\n\t"
        "movq %%mm3, 8(%2)\n\t"
        "femms\n\t"
        :
        : "r"(m), "r"(v), "r"(o)
        : "memory", "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
}

// Column-major 4x4 matrix * (x, y, z, w) using 3DNow! 2-wide float SIMD.
inline void mul4_3dnow(const float* m, const float* v, float* o) {
    asm volatile(
        "movd   0(%1), %%mm0\n\t"
        "movd   4(%1), %%mm1\n\t"
        "movd   8(%1), %%mm2\n\t"
        "movd  12(%1), %%mm6\n\t"
        "punpckldq %%mm0, %%mm0\n\t"
        "punpckldq %%mm1, %%mm1\n\t"
        "punpckldq %%mm2, %%mm2\n\t"
        "punpckldq %%mm6, %%mm6\n\t"
        // Low pair: o[0], o[1]
        "movq  0(%0), %%mm3\n\t"
        "movq 16(%0), %%mm4\n\t"
        "movq 32(%0), %%mm5\n\t"
        "movq 48(%0), %%mm7\n\t"
        "pfmul %%mm0, %%mm3\n\t"
        "pfmul %%mm1, %%mm4\n\t"
        "pfmul %%mm2, %%mm5\n\t"
        "pfmul %%mm6, %%mm7\n\t"
        "pfadd %%mm4, %%mm3\n\t"
        "pfadd %%mm7, %%mm5\n\t"
        "pfadd %%mm5, %%mm3\n\t"
        "movq %%mm3, 0(%2)\n\t"
        // High pair: o[2], o[3]
        "movq  8(%0), %%mm3\n\t"
        "movq 24(%0), %%mm4\n\t"
        "movq 40(%0), %%mm5\n\t"
        "movq 56(%0), %%mm7\n\t"
        "pfmul %%mm0, %%mm3\n\t"
        "pfmul %%mm1, %%mm4\n\t"
        "pfmul %%mm2, %%mm5\n\t"
        "pfmul %%mm6, %%mm7\n\t"
        "pfadd %%mm4, %%mm3\n\t"
        "pfadd %%mm7, %%mm5\n\t"
        "pfadd %%mm5, %%mm3\n\t"
        "movq %%mm3, 8(%2)\n\t"
        "femms\n\t"
        :
        : "r"(m), "r"(v), "r"(o)
        : "memory", "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
}

// Full 24-bit IEEE float reciprocal 1/x via 3DNow! pfrcp + Newton-Raphson (~6 cycles vs ~39 for x87 fdiv).
inline float rcp_3dnow(float x) {
    float out;
    asm volatile(
        "movd %1, %%mm0\n\t"
        "pfrcp %%mm0, %%mm1\n\t"
        "pfrcpit1 %%mm1, %%mm0\n\t"
        "pfrcpit2 %%mm1, %%mm0\n\t"
        "movd %%mm0, %0\n\t"
        "femms\n\t"
        : "=m"(out)
        : "m"(x)
        : "memory", "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
    return out;
}

struct VpSimd {
    float lim_lo[2];  // 0:  {lim[0], lim[2]}
    float lim_hi[2];  // 8:  {lim[1], lim[3]}
    float scale[2];   // 16: {sx, sy}
    float bias[2];    // 24: {cx, cy}
    float z_lo_hi[2]; // 32: {half_z ? 0.0f : -1.0f, 1.0f}
    float z_sb[2];    // 40: {sz, cz}
    float eps[2];     // 48: {1e-20f, 1e-20f}
};

// Fused 3DNow! MVP transform (x,y,z,1) + 6-plane frustum clip code + perspective divide + viewport mapping in one femms.
inline uint32_t mul3_win_3dnow(const float* m, const float* v, const VpSimd* vp, float* clip, float* win) {
    uint32_t mask[6];
    asm volatile(
        "movd  0(%1), %%mm0\n\t"
        "movd  4(%1), %%mm1\n\t"
        "movd  8(%1), %%mm2\n\t"
        "punpckldq %%mm0, %%mm0\n\t"
        "punpckldq %%mm1, %%mm1\n\t"
        "punpckldq %%mm2, %%mm2\n\t"
        // clip[0..1] -> mm3
        "movq  0(%0), %%mm3\n\t"
        "movq 16(%0), %%mm4\n\t"
        "movq 32(%0), %%mm5\n\t"
        "pfmul %%mm0, %%mm3\n\t"
        "pfmul %%mm1, %%mm4\n\t"
        "pfmul %%mm2, %%mm5\n\t"
        "pfadd %%mm4, %%mm3\n\t"
        "pfadd 48(%0), %%mm5\n\t"
        "pfadd %%mm5, %%mm3\n\t"
        "movq %%mm3, 0(%3)\n\t"
        // clip[2..3] -> mm6
        "movq  8(%0), %%mm6\n\t"
        "movq 24(%0), %%mm4\n\t"
        "movq 40(%0), %%mm5\n\t"
        "pfmul %%mm0, %%mm6\n\t"
        "pfmul %%mm1, %%mm4\n\t"
        "pfmul %%mm2, %%mm5\n\t"
        "pfadd %%mm4, %%mm6\n\t"
        "pfadd 56(%0), %%mm5\n\t"
        "pfadd %%mm5, %%mm6\n\t"
        "movq %%mm6, 8(%3)\n\t"
        // Frustum clip masks in 3DNow! (zero x87 transitions): mm7 = {w, w}
        "movq %%mm6, %%mm7\n\t"
        "psrlq $32, %%mm7\n\t"
        "punpckldq %%mm7, %%mm7\n\t"
        // xy_lo: {cx >= lim[0]*w, cy >= lim[2]*w} -> mask[0..1]
        "movq  0(%2), %%mm4\n\t"
        "pfmul %%mm7, %%mm4\n\t"
        "movq %%mm3, %%mm5\n\t"
        "pfcmpge %%mm4, %%mm5\n\t"
        "movq %%mm5, 0(%5)\n\t"
        // xy_hi: {lim[1]*w >= cx, lim[3]*w >= cy} -> mask[2..3]
        "movq  8(%2), %%mm4\n\t"
        "pfmul %%mm7, %%mm4\n\t"
        "pfcmpge %%mm3, %%mm4\n\t"
        "movq %%mm4, 8(%5)\n\t"
        // z_lo_hi: {cz >= z_lo*w, w >= cz} -> mask[4..5]
        "movq 32(%2), %%mm4\n\t"
        "pfmul %%mm7, %%mm4\n\t"     // mm4 = {z_lo*w, w}
        "punpckldq %%mm6, %%mm4\n\t" // mm4 = {z_lo*w, cz}
        "movq %%mm6, %%mm5\n\t"      // mm5 = {cz, w}
        "pfcmpge %%mm4, %%mm5\n\t"   // {cz >= z_lo*w, w >= cz}
        "movq %%mm5, 16(%5)\n\t"
        // iw = rcp(max(clip[3], 1e-20f)) -> mm0 = {iw, iw}
        "movq %%mm7, %%mm0\n\t"
        "pfmax 48(%2), %%mm0\n\t"
        "pfrcp %%mm0, %%mm1\n\t"
        "pfrcpit1 %%mm1, %%mm0\n\t"
        "pfrcpit2 %%mm1, %%mm0\n\t"
        "punpckldq %%mm0, %%mm0\n\t"
        // win[0..1] = bias + clamp(clip[0..1] * iw, lim_lo, lim_hi) * scale
        "pfmul %%mm0, %%mm3\n\t"
        "pfmax  0(%2), %%mm3\n\t"
        "pfmin  8(%2), %%mm3\n\t"
        "pfmul 16(%2), %%mm3\n\t"
        "pfadd 24(%2), %%mm3\n\t"
        "movq %%mm3, 0(%4)\n\t"
        // win[2] = cz + clamp(clip[2] * iw, z_lo, 1.0) * sz; win[3] = max(iw, 1e-20f)
        "pfmul %%mm0, %%mm6\n\t"
        "movd 32(%2), %%mm1\n\t"
        "movd 36(%2), %%mm2\n\t"
        "pfmax %%mm1, %%mm6\n\t"
        "pfmin %%mm2, %%mm6\n\t"
        "movd 40(%2), %%mm1\n\t"
        "movd 44(%2), %%mm2\n\t"
        "pfmul %%mm1, %%mm6\n\t"
        "pfadd %%mm2, %%mm6\n\t"
        "pfmax 48(%2), %%mm0\n\t"
        "punpckldq %%mm0, %%mm6\n\t"
        "movq %%mm6, 8(%4)\n\t"
        "femms\n\t"
        :
        : "r"(m), "r"(v), "r"(vp), "r"(clip), "r"(win), "r"(mask)
        : "memory", "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
    return (~mask[4] & 1u) | (~mask[5] & 2u) | (~mask[0] & 4u) | (~mask[2] & 8u) | (~mask[1] & 16u) | (~mask[3] & 32u);
}

#else

struct VpSimd {
    float lim_lo[2], lim_hi[2], scale[2], bias[2], z_lo_hi[2], z_sb[2], eps[2];
};

inline const Caps& caps() {
    static const Caps c{};
    return c;
}

inline void memcpy_fast(void* dst, const void* src, size_t n) { __builtin_memcpy(dst, src, n); }
inline void mul3_3dnow(const float*, const float*, float*) {}
inline void mul4_3dnow(const float*, const float*, float*) {}
inline float rcp_3dnow(float x) { return 1.0f / x; }
inline uint32_t mul3_win_3dnow(const float*, const float*, const VpSimd*, float*, float*) { return 0u; }

#endif

} // namespace fb::simd
