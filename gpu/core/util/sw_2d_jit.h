// ISA-agnostic native JIT span compiler for 2D software rendering using librivr
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/fmt2d.h"
#include <stdint.h>

namespace gpu::sw2d::jit {

// Bit flags baked into the compiled span kernel key.
enum Flags : uint8_t {
    kFlagHasSrc = 1 << 0,
    kFlagHasMask = 1 << 1,
    kFlagModColor = 1 << 2,
    kFlagStraightSrc = 1 << 3,
};

// Native JIT-compiled scanline kernel:
//   dst:   destination row pointer at x
//   src:   source row pointer at sx (or nullptr if solid)
//   mask:  A8 mask row pointer at mx (or nullptr if no mask)
//   color: premultiplied ARGB8888 (0xAARRGGBB) solid or modulation color
//   n:     pixel count
using SpanFn = void (*)(volatile uint8_t* dst, const volatile uint8_t* src, const volatile uint8_t* mask,
                        uint32_t color, uint32_t n);

// Returns a cached (or freshly JIT-compiled) native span kernel for the given
// (op, dst_fmt, src_fmt, mask_fmt, flags) specialization, or nullptr if
// unsupported (caller falls back to the generic C++ path in sw_2d.cc).
SpanFn lookup_or_compile(abi::CompOp op, abi::Fmt2d dst_fmt, abi::Fmt2d src_fmt, abi::Fmt2d mask_fmt, uint8_t flags);

} // namespace gpu::sw2d::jit
