// Host test of software 2D composition: every operator and destination format, more spans than any fixed cache holds
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/util/sw_2d.h"
#include <initializer_list>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace usr {
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
void* realloc(void* p, size_t n) { return ::realloc(p, n); }
} // namespace usr

using namespace gpu;
using abi::CompOp;
using abi::Fmt2d;

namespace {

constexpr uint32_t kW = 6, kH = 3;
int g_fail = 0, g_checks = 0;

void check(bool ok, const char* what, uint32_t op, Fmt2d d, Fmt2d s, bool mask) {
    ++g_checks;
    if (!ok && ++g_fail <= 20) printf("FAIL %s: op %u dst %u src %u mask %d\n", what, op, static_cast<uint32_t>(d), static_cast<uint32_t>(s), mask);
}

sw2d::Surf surf(uint8_t* p, Fmt2d f) {
    sw2d::Surf s;
    s.p = p, s.w = kW, s.h = kH, s.fmt = f, s.pitch = fmt2d(f).bpp == 1 ? (kW + 7) / 8 : kW * fmt2d(f).bytes();
    return s;
}

} // namespace

int main() {
    uint8_t dst[kW * kH * 4], src[kW * kH * 4], msk[kW * kH];
    for (uint32_t i = 0; i < sizeof(src); ++i) src[i] = static_cast<uint8_t>(i * 37 + 11);
    for (uint32_t i = 0; i < sizeof(msk); ++i) msk[i] = static_cast<uint8_t>(i * 53 + 7);
    sw2d::Quad q;
    q.w = kW, q.h = kH;
    for (sw2d::Axis* a : {q.s, q.m}) a[0].u0 = a[1].u0 = 0.5, a[0].hi = kW, a[1].hi = kH;
    for (uint32_t op = 0; op < static_cast<uint32_t>(CompOp::kCount); ++op)
        for (uint32_t df = 1; df < static_cast<uint32_t>(Fmt2d::kCount); ++df) {
            const Fmt2d d = static_cast<Fmt2d>(df);
            if (fmt2d(d).bpp < 8) continue;
            for (const Fmt2d s : {Fmt2d::kArgb8888, Fmt2d::kRgb565, Fmt2d::kA8})
                for (const bool mask : {false, true}) {
                    memset(dst, 0x5a, sizeof(dst));
                    sw2d::Paint p;
                    p.op = static_cast<CompOp>(op), p.has_src = true, p.has_mask = mask;
                    const bool ok = sw2d::composite(surf(dst, d), p, surf(src, s), surf(msk, Fmt2d::kA8), &q, 1);
                    check(ok, "composite", op, d, s, mask);
                    if (!ok || op != static_cast<uint32_t>(CompOp::kSrc) || mask || s != Fmt2d::kArgb8888 || d != Fmt2d::kArgb8888) continue;
                    check(!memcmp(dst, src, sizeof(dst)), "a plain copy", op, d, s, mask);
                }
        }
    printf("sw2d_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail != 0;
}
