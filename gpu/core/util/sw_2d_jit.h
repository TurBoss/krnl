// ISA-agnostic native JIT span compiler for 2D software rendering using librivr
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/fmt2d.h"
#include <stdint.h>

namespace gpu::sw2d::jit {

// Source/mask tap for scaled nearest or bilinear sampling (matches sw_2d.cc).
struct Tap {
    uint32_t i0, i1, f;
};

// Bit flags baked into the compiled span kernel key.
enum Flags : uint16_t {
    kFlagHasSrc = 1 << 0,
    kFlagHasMask = 1 << 1,
    kFlagModColor = 1 << 2,
    kFlagStraightSrc = 1 << 3,
    kFlagSrcSampled = 1 << 4,
    kFlagSrcLinear = 1 << 5,
    kFlagMskSampled = 1 << 6,
    kFlagMskLinear = 1 << 7,
    kFlagTextBg = 1 << 8,
};

struct SpanArgs {
    volatile uint8_t* dst;
    const volatile uint8_t* src0;
    const volatile uint8_t* src1;
    const volatile uint8_t* msk0;
    const volatile uint8_t* msk1;
    const Tap* sx;
    const Tap* mx;
    uint32_t sy_f;
    uint32_t my_f;
    uint32_t color;    // premultiplied ARGB8888 (solid, modulation, or text fg)
    uint32_t bg_color; // premultiplied ARGB8888 (text bg when kFlagTextBg is set)
    uint32_t n;        // pixel count
    uint32_t src_x0;   // starting pixel index for 1bpp 1:1 source
    uint32_t msk_x0;   // starting pixel index for 1bpp 1:1 mask
};

using SpanFn = void (*)(const SpanArgs* args);

// Returns a cached (or freshly JIT-compiled) native span kernel for the given
// (op, dst_fmt, src_fmt, mask_fmt, flags) specialization.
SpanFn lookup_or_compile(abi::CompOp op, abi::Fmt2d dst_fmt, abi::Fmt2d src_fmt, abi::Fmt2d mask_fmt, uint16_t flags);

} // namespace gpu::sw2d::jit
