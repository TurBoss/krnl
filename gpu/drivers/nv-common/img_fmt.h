// Storage image texel layouts the G80 and GF100 shader compilers convert in the shader
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include <stdint.h>

namespace fb::nv {

// Storage image texel layout of the bound format: components from bit 0 in memory order
enum ImgKind : uint8_t { kImgUnorm, kImgSnorm, kImgUint, kImgSint, kImgFloat };
struct ImgFmt {
    uint8_t bits[4] = {}; // per component; 16 float: half, 11 / 10 float: unsigned small floats; 0 ends
    uint8_t kind = kImgUnorm;
    bool bgra = false; // memory order B, G, R, A
    bool srgb = false; // unorm R, G, B sRGB encoded
    bool operator==(const ImgFmt&) const = default;
    uint32_t bytes() const { return (bits[0] + bits[1] + bits[2] + bits[3]) / 8u; }
    uint32_t comps() const {
        uint32_t n = 0;
        while (n < 4 && bits[n]) ++n;
        return n;
    }
};

// Storage image texel layout of a format, bits[0] 0 when the shader cannot convert it
inline ImgFmt img_fmt(abi::PipeFmt f) {
    using abi::PipeFmt;
    namespace P = gpu::pipe;
    ImgFmt r;
    switch (f) {
    case PipeFmt::kR11G11B10Float: r.bits[0] = r.bits[1] = 11, r.bits[2] = 10, r.kind = kImgFloat; return r;
    case PipeFmt::kR10G10B10A2Unorm: r.bits[0] = r.bits[1] = r.bits[2] = 10, r.bits[3] = 2; return r;
    case PipeFmt::kR10G10B10A2Uint: r.bits[0] = r.bits[1] = r.bits[2] = 10, r.bits[3] = 2, r.kind = kImgUint; return r;
    case PipeFmt::kB5G6R5Unorm: r.bits[0] = r.bits[2] = 5, r.bits[1] = 6, r.bgra = true; return r;
    case PipeFmt::kB5G5R5A1Unorm: r.bits[0] = r.bits[1] = r.bits[2] = 5, r.bits[3] = 1, r.bgra = true; return r;
    case PipeFmt::kB4G4R4A4Unorm: r.bits[0] = r.bits[1] = r.bits[2] = r.bits[3] = 4, r.bgra = true; return r;
    case PipeFmt::kB8G8R8A8Unorm: r.bits[0] = r.bits[1] = r.bits[2] = r.bits[3] = 8, r.bgra = true; return r;
    case PipeFmt::kB8G8R8A8Srgb: r.bits[0] = r.bits[1] = r.bits[2] = r.bits[3] = 8, r.bgra = r.srgb = true; return r;
    case PipeFmt::kR8G8B8A8Srgb: r.bits[0] = r.bits[1] = r.bits[2] = r.bits[3] = 8, r.srgb = true; return r;
    case PipeFmt::kNone: case PipeFmt::kCount: case PipeFmt::kR9G9B9E5Float: return r;
    default: break;
    }
    const P::FmtInfo& fi = P::fmt_info(f);
    const uint32_t b = fi.comps ? fi.bytes * 8u / fi.comps : 0;
    if (!fi.comps || fi.compressed || fi.srgb || fi.bgra || fi.bytes % fi.comps || (b != 8 && b != 16 && b != 32)) return r;
    static constexpr uint8_t kKind[] = {kImgUnorm, kImgSnorm, kImgUint, kImgSint, kImgFloat};
    if (fi.kind > P::kFloat || (fi.kind == P::kFloat && b == 8) || ((fi.kind == P::kUnorm || fi.kind == P::kSnorm) && b == 32))
        return r;
    r.kind = kKind[fi.kind];
    for (uint32_t i = 0; i < fi.comps; ++i) r.bits[i] = static_cast<uint8_t>(b);
    return r;
}

} // namespace fb::nv
