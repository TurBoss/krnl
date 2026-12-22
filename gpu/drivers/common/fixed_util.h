// Helpers the PipeLevel::kFixed drivers share: notes of missing modes, colour packing, plane masks, the scissor and
// logic operations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/fmath.h"
#include "drivers/fb_drv.h"

namespace fb::fixed {

inline void note(const FbDev* dev, const char* mode) {
    if (dev->mode_missing) dev->mode_missing(dev, mode);
}
inline uint32_t unorm8(float v) {
    return static_cast<uint32_t>(static_cast<int32_t>(gpu::fmath::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f));
}
inline uint32_t pack_constant(const float* c) { // 0xAARRGGBB
    return unorm8(c[3]) << 24 | unorm8(c[0]) << 16 | unorm8(c[1]) << 8 | unorm8(c[2]);
}
inline uint32_t log2_floor(uint32_t v) { return 31u - static_cast<uint32_t>(__builtin_clz(v | 1u)); }
inline bool pow2(uint32_t v) { return !(v & (v - 1u)); }
inline uint32_t align_to(uint32_t v, uint32_t a) { return (v + a - 1u) & ~(a - 1u); } // a: a power of two

// Mip levels packed one after the other at multiples of 32 bytes, rows of their width (Mesa mach64 and r128)
inline uint32_t mip_dim(uint32_t d, uint32_t l) { return d >> l ? d >> l : 1u; }
inline uint32_t packed_level_offset(const gpu::pipe::Texture& t, uint32_t l) {
    const uint32_t cpp = gpu::pipe::fmt_info(t.fmt).bytes;
    uint32_t o = 0;
    for (uint32_t i = 0; i < l; ++i) o += align_to(mip_dim(t.width, i) * mip_dim(t.height, i) * cpp, 32u);
    return o;
}

// Bits of a pixel the colour mask (bit 0 red) lets through, repeated to 32 bits for 16-bit formats
inline uint32_t plane_mask(abi::PipeFmt f, uint32_t m) {
    const bool r = m & 1u, g = m & 2u, b = m & 4u, a = m & 8u;
    uint32_t p;
    switch (f) {
    case abi::PipeFmt::kB5G6R5Unorm: p = (r ? 0xf800u : 0u) | (g ? 0x7e0u : 0u) | (b ? 0x1fu : 0u); break;
    case abi::PipeFmt::kB5G5R5A1Unorm: p = (a ? 0x8000u : 0u) | (r ? 0x7c00u : 0u) | (g ? 0x3e0u : 0u) | (b ? 0x1fu : 0u); break;
    case abi::PipeFmt::kB4G4R4A4Unorm: p = (a ? 0xf000u : 0u) | (r ? 0xf00u : 0u) | (g ? 0xf0u : 0u) | (b ? 0xfu : 0u); break;
    default: return (r ? 0xff0000u : 0u) | (g ? 0xff00u : 0u) | (b ? 0xffu : 0u) | (a ? 0xff000000u : 0u);
    }
    return p | p << 16;
}

// Part of a w x h target inside the scissor, false: none
inline bool clip_rect(const gpu::pipe::State& st, uint32_t w, uint32_t h, gpu::pipe::Rect& r) {
    r = {0, 0, w, h};
    if (!st.scissor_en) return w && h;
    const gpu::pipe::Rect& s = st.scissor;
    if (s.x >= w || s.y >= h || !s.w || !s.h) return false;
    r = {s.x, s.y, s.w < w - s.x ? s.w : w - s.x, s.h < h - s.y ? s.h : h - s.y};
    return true;
}

// A GL logic operation as the truth table of source and destination bits most cards take: bit 2s+d
inline uint32_t logic_rop(abi::PipeLogicOp op) {
    constexpr uint8_t kRop[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
    return kRop[static_cast<uint32_t>(op) & 15u];
}

} // namespace fb::fixed
