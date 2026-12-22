// 2D pixel format descriptions shared by the gpu-srv composite paths
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/drm.h"
#include <stdint.h>

namespace gpu {

// Channel position inside the little-endian pixel word; bits 0 = absent.
struct Chan2d {
    uint8_t shift, bits;
};

struct Fmt2dInfo {
    uint8_t bpp;         // bits per pixel
    Chan2d r, g, b, a;
    abi::PipeFmt pipe;   // sampled and rendered as; kR8Unorm stands for the bytes of kRgb888, kBgr888 and kA1; kNone: CPU only
    bool swap_rb;        // pipe format holds red and blue exchanged
    uint32_t bytes() const { return bpp >= 8 ? bpp / 8u : 1u; }
    uint64_t row_bytes(uint32_t w) const { return (uint64_t{w} * bpp + 7) / 8; }
};

constexpr bool fmt2d_valid(abi::Fmt2d f) { return f > abi::Fmt2d::kNative && f < abi::Fmt2d::kCount; }

inline constexpr Fmt2dInfo kFmt2d[static_cast<uint32_t>(abi::Fmt2d::kCount)] = {
    {},
    {16, {11, 5}, {5, 6}, {0, 5}, {0, 0}, abi::PipeFmt::kB5G6R5Unorm, false},
    {16, {0, 5}, {5, 6}, {11, 5}, {0, 0}, abi::PipeFmt::kB5G6R5Unorm, true},
    {16, {10, 5}, {5, 5}, {0, 5}, {0, 0}, abi::PipeFmt::kB5G5R5A1Unorm, false},
    {16, {10, 5}, {5, 5}, {0, 5}, {15, 1}, abi::PipeFmt::kB5G5R5A1Unorm, false},
    {16, {8, 4}, {4, 4}, {0, 4}, {12, 4}, abi::PipeFmt::kB4G4R4A4Unorm, false},
    {24, {16, 8}, {8, 8}, {0, 8}, {0, 0}, abi::PipeFmt::kR8Unorm, false},
    {24, {0, 8}, {8, 8}, {16, 8}, {0, 0}, abi::PipeFmt::kR8Unorm, true},
    {32, {16, 8}, {8, 8}, {0, 8}, {0, 0}, abi::PipeFmt::kB8G8R8A8Unorm, false},
    {32, {16, 8}, {8, 8}, {0, 8}, {24, 8}, abi::PipeFmt::kB8G8R8A8Unorm, false},
    {32, {0, 8}, {8, 8}, {16, 8}, {0, 0}, abi::PipeFmt::kR8G8B8A8Unorm, false},
    {32, {0, 8}, {8, 8}, {16, 8}, {24, 8}, abi::PipeFmt::kR8G8B8A8Unorm, false},
    {32, {20, 10}, {10, 10}, {0, 10}, {0, 0}, abi::PipeFmt::kR10G10B10A2Unorm, true},
    {32, {20, 10}, {10, 10}, {0, 10}, {30, 2}, abi::PipeFmt::kR10G10B10A2Unorm, true},
    {8, {0, 0}, {0, 0}, {0, 0}, {0, 8}, abi::PipeFmt::kR8Unorm, false},
    {1, {0, 0}, {0, 0}, {0, 0}, {0, 1}, abi::PipeFmt::kR8Unorm, false},
    {8, {5, 3}, {2, 3}, {0, 2}, {0, 0}, abi::PipeFmt::kB2G3R3Unorm, false},
    {32, {24, 8}, {16, 8}, {8, 8}, {0, 0}, abi::PipeFmt::kX8B8G8R8Unorm, false},
};
constexpr const Fmt2dInfo& fmt2d(abi::Fmt2d f) { return kFmt2d[static_cast<uint32_t>(f)]; }

// Screen depths (FbDev::depths, hw_set_mode, kModeSetCrtc) and their formats; kNative for others
constexpr abi::Fmt2d depth_fmt(uint32_t depth) {
    using F = abi::Fmt2d;
    return depth == 8 ? F::kRgb332 : depth == 15 ? F::kXrgb1555 : depth == 16 ? F::kRgb565 : depth == 24 ? F::kRgb888
         : depth == 32 ? F::kXrgb8888 : F::kNative;
}
constexpr uint32_t kDepths[] = {8, 15, 16, 24, 32};
constexpr uint32_t fmt_depth(abi::Fmt2d f) {
    if (f == abi::Fmt2d::kXbgr8888 || f == abi::Fmt2d::kRgbx8888) return 32; // displays of other channel orders
    for (uint32_t d : kDepths)
        if (depth_fmt(d) == f) return d;
    return 0;
}

// Pipe format a colour buffer of format f renders and samples as; kNone for formats only 2D commands draw
constexpr abi::PipeFmt fmt2d_color(abi::Fmt2d f) {
    if (!fmt2d_valid(f) || !fmt2d(f).r.bits || fmt2d(f).swap_rb || fmt2d(f).pipe == abi::PipeFmt::kNone) return abi::PipeFmt::kNone;
    return fmt2d(f).bpp == 24 ? abi::PipeFmt::kB8G8R8Unorm : fmt2d(f).pipe;
}

// Same colour bits: a copy keeps every component both formats have.
constexpr bool fmt2d_same_layout(abi::Fmt2d a, abi::Fmt2d b) {
    const Fmt2dInfo &x = fmt2d(a), &y = fmt2d(b);
    return a == b || (x.bpp == y.bpp && x.bpp > 8 && x.r.shift == y.r.shift && x.r.bits == y.r.bits && x.g.bits == y.g.bits);
}

// 0x00RRGGBB as a pixel word with the alpha bits cleared; kA8 takes bits 7..0.
constexpr uint32_t fmt2d_pack_rgb(abi::Fmt2d f, uint32_t rgb) {
    const Fmt2dInfo& i = fmt2d(f);
    if (!i.r.bits) return rgb & 0xffu;
    auto ch = [](uint32_t v, Chan2d c) {
        const uint32_t max = (1u << c.bits) - 1u;
        return ((v & 0xffu) * max + 127u) / 255u << c.shift;
    };
    return ch(rgb >> 16, i.r) | ch(rgb >> 8, i.g) | ch(rgb, i.b);
}

// The colour bits of a pixel word as 0x00RRGGBB, each channel the 8-bit value nearest to it: a GPU that converts
// it back, rounding or through 8 bits truncated, writes the same bits.
constexpr uint32_t fmt2d_expand_rgb(abi::Fmt2d f, uint32_t px) {
    const Fmt2dInfo& i = fmt2d(f);
    if (!i.r.bits) return px & 0xffu;
    auto ch = [px](Chan2d c, uint32_t at) {
        const uint32_t max = (1u << c.bits) - 1u;
        return ((px >> c.shift & max) * 255u + max / 2u) / max << at;
    };
    return ch(i.r, 16) | ch(i.g, 8) | ch(i.b, 0);
}

// Channel k (0 red, 1 green, 2 blue) of a pixel word as unorm at the centre of its code: a GPU converting it back to
// the channel's bits with less than exact precision still rounds to the same code (8.8 makes 10-bit channels exact)
constexpr float fmt2d_unorm(abi::Fmt2d f, uint32_t px, int k) {
    const Fmt2dInfo& i = fmt2d(f);
    const Chan2d c = k == 0 ? i.r : k == 1 ? i.g : i.b;
    const uint32_t max = (1u << c.bits) - 1u;
    return c.bits ? static_cast<float>(px >> c.shift & max) / static_cast<float>(max) : 0.0f;
}

} // namespace gpu
