// Adreno 7xx formats of textures, render targets and vertex fetch
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Hardware format numbers from a6xx_enums.xml a6xx_format; pairing with API formats as freedreno's fd6 format table

#include "drivers/qcom-adreno/fmt.h"

namespace fb::adreno::fmt {

namespace {

constexpr Info make(uint8_t hw, uint8_t cpp, uint8_t flags, Swap swap = Swap::kWzyx, uint8_t rt = 0) {
    Info i{};
    i.tex = hw, i.cpp = cpp, i.flags = flags, i.swap = swap;
    i.rt = flags & kRt ? (rt ? rt : hw) : kFmtNone;
    if (flags & kAlphaOne) i.swiz[3] = kOne;
    return i;
}
constexpr Info block(uint8_t hw, uint8_t cpp, uint8_t flags) {
    Info i = make(hw, cpp, flags | kTex);
    i.block_w = i.block_h = 4;
    return i;
}

constexpr uint8_t kTRV = kTex | kRt | kVtx, kTR = kTex | kRt, kTV = kTex | kVtx;

} // namespace

Info info(abi::PipeFmt f) {
    using P = abi::PipeFmt;
    switch (f) {
        case P::kR8Unorm: return make(0x03, 1, kTRV);
        case P::kR8Snorm: return make(0x04, 1, kTRV);
        case P::kR8Uint: return make(0x05, 1, kTRV);
        case P::kR8Sint: return make(0x06, 1, kTRV);
        case P::kB4G4R4A4Unorm: return make(0x08, 2, kTR, Swap::kWxyz);
        case P::kB5G5R5A1Unorm: return make(0x0a, 2, kTR, Swap::kWxyz);
        case P::kB5G6R5Unorm: return make(0x0e, 2, kTR | kAlphaOne, Swap::kWxyz);
        case P::kR8G8Unorm: return make(0x0f, 2, kTRV | kRg8);
        case P::kR8G8Snorm: return make(0x10, 2, kTRV | kRg8);
        case P::kR8G8Uint: return make(0x11, 2, kTRV | kRg8);
        case P::kR8G8Sint: return make(0x12, 2, kTRV | kRg8);
        case P::kR16Unorm: return make(0x15, 2, kTRV);
        case P::kR16Snorm: return make(0x16, 2, kTRV);
        case P::kR16Float: return make(0x17, 2, kTRV);
        case P::kR16Uint: return make(0x18, 2, kTRV);
        case P::kR16Sint: return make(0x19, 2, kTRV);
        // vertex only: no source has 8_8_8 sampled (freedreno fd6_format_table.c:132 V__)
        case P::kB8G8R8Unorm: return make(0x21, 3, kVtx | kAlphaOne, Swap::kWxyz);
        case P::kR8G8B8A8Unorm: return make(0x30, 4, kTRV);
        case P::kR8G8B8A8Srgb: return make(0x30, 4, kTR | kSrgb);
        case P::kB8G8R8A8Unorm: return make(0x30, 4, kTRV, Swap::kWxyz);
        case P::kB8G8R8A8Srgb: return make(0x30, 4, kTR | kSrgb, Swap::kWxyz);
        case P::kX8B8G8R8Unorm: return make(0x30, 4, kTR | kAlphaOne, Swap::kXyzw);
        case P::kR8G8B8A8Snorm: return make(0x32, 4, kTRV);
        case P::kR8G8B8A8Uint: return make(0x33, 4, kTRV);
        case P::kR8G8B8A8Sint: return make(0x34, 4, kTRV);
        case P::kR9G9B9E5Float: return make(0x35, 4, kTex | kAlphaOne);
        case P::kR10G10B10A2Unorm: return make(0x36, 4, kTRV, Swap::kWzyx, 0x37); // render targets: the _DEST format
        case P::kR10G10B10A2Uint: return make(0x3a, 4, kTRV);
        case P::kR11G11B10Float: return make(0x42, 4, kTRV | kAlphaOne);
        case P::kR16G16Unorm: return make(0x43, 4, kTRV);
        case P::kR16G16Snorm: return make(0x44, 4, kTRV);
        case P::kR16G16Float: return make(0x45, 4, kTRV);
        case P::kR16G16Uint: return make(0x46, 4, kTRV);
        case P::kR16G16Sint: return make(0x47, 4, kTRV);
        case P::kR32Float: return make(0x4a, 4, kTRV);
        case P::kR32Uint: return make(0x4b, 4, kTRV);
        case P::kR32Sint: return make(0x4c, 4, kTRV);
        case P::kR16G16B16A16Unorm: return make(0x60, 8, kTRV);
        case P::kR16G16B16A16Snorm: return make(0x61, 8, kTRV);
        case P::kR16G16B16A16Float: return make(0x62, 8, kTRV);
        case P::kR16G16B16A16Uint: return make(0x63, 8, kTRV);
        case P::kR16G16B16A16Sint: return make(0x64, 8, kTRV);
        case P::kR32G32Float: return make(0x67, 8, kTRV);
        case P::kR32G32Uint: return make(0x68, 8, kTRV);
        case P::kR32G32Sint: return make(0x69, 8, kTRV);
        case P::kR32G32B32Uint: return make(0x72, 12, kTV | kAlphaOne);
        case P::kR32G32B32Sint: return make(0x73, 12, kTV | kAlphaOne);
        case P::kR32G32B32Float: return make(0x74, 12, kTV | kAlphaOne);
        case P::kR32G32B32A32Float: return make(0x82, 16, kTRV);
        case P::kR32G32B32A32Uint: return make(0x83, 16, kTRV);
        case P::kR32G32B32A32Sint: return make(0x84, 16, kTRV);

        case P::kZ16Unorm: return make(0x15, 2, kTR | kDepth);
        case P::kZ24UnormS8Uint: return make(0xa0, 4, kTR | kDepth | kStencil);
        case P::kZ32Float: return make(0x4a, 4, kTR | kDepth);
        // Separate stencil planes; the stencil of Z24S8 is sampled through desc::View::z24s8_stencil
        case P::kS8Uint: return make(0x05, 1, kTR | kStencil);

        case P::kBc1Unorm: return block(0xb3, 8, 0);
        case P::kBc1Srgb: return block(0xb3, 8, kSrgb);
        case P::kBc2Unorm: return block(0xb4, 16, 0);
        case P::kBc2Srgb: return block(0xb4, 16, kSrgb);
        case P::kBc3Unorm: return block(0xb5, 16, 0);
        case P::kBc3Srgb: return block(0xb5, 16, kSrgb);
        case P::kBc4Unorm: return block(0xb7, 8, 0); // the _FAST variants, as freedreno samples RGTC
        case P::kBc4Snorm: return block(0xb9, 8, 0);
        case P::kBc5Unorm: return block(0xbb, 16, 0);
        case P::kBc5Snorm: return block(0xbd, 16, 0);
        case P::kBc6hUfloat: return block(0xbe, 16, 0);
        case P::kBc6hSfloat: return block(0xbf, 16, 0);
        case P::kBc7Unorm: return block(0xc0, 16, 0);
        case P::kBc7Srgb: return block(0xc0, 16, kSrgb);
        case P::kEtc2Rgb8Unorm: return block(0xb0, 8, 0);
        case P::kEtc2Rgb8Srgb: return block(0xb0, 8, kSrgb);
        case P::kEtc2Rgb8A1Unorm: return block(0xb2, 8, 0);
        case P::kEtc2Rgb8A1Srgb: return block(0xb2, 8, kSrgb);
        case P::kEtc2Rgba8Unorm: return block(0xb1, 16, 0);
        case P::kEtc2Rgba8Srgb: return block(0xb1, 16, kSrgb);
        case P::kEacR11Unorm: return block(0xad, 8, 0);
        case P::kEacR11Snorm: return block(0xae, 8, 0);
        case P::kEacRg11Unorm: return block(0xab, 16, 0);
        case P::kEacRg11Snorm: return block(0xac, 16, 0);
        default: return Info{};
    }
}

IntInfo int_info(abi::PipeFmt f) {
    using P = abi::PipeFmt;
    switch (f) {
        case P::kR8Uint: case P::kR8G8Uint: case P::kR8G8B8A8Uint: case P::kS8Uint: return {8, false, 8};
        case P::kR8Sint: case P::kR8G8Sint: case P::kR8G8B8A8Sint: return {8, true, 8};
        case P::kR16Uint: case P::kR16G16Uint: case P::kR16G16B16A16Uint: return {16, false, 16};
        case P::kR16Sint: case P::kR16G16Sint: case P::kR16G16B16A16Sint: return {16, true, 16};
        case P::kR32Uint: case P::kR32G32Uint: case P::kR32G32B32Uint: case P::kR32G32B32A32Uint: return {32, false, 32};
        case P::kR32Sint: case P::kR32G32Sint: case P::kR32G32B32Sint: case P::kR32G32B32A32Sint: return {32, true, 32};
        case P::kR10G10B10A2Uint: return {10, false, 2};
        default: return {};
    }
}

bool ubwc_ok(abi::PipeFmt f) {
    switch (info(f).rt) {
        case 0x0a: case 0x0e: case 0x0f: case 0x11: case 0x12: // 5_5_5_1, 5_6_5, 8_8 UNORM/UINT/SINT
        case 0x17: case 0x18: case 0x19:                        // 16 FLOAT/UINT/SINT
        case 0x30: case 0x31: case 0x33: case 0x34:             // 8_8_8_8 UNORM, X8, UINT, SINT
        case 0x37: case 0x3a: case 0x42:                        // 10_10_10_2 UNORM_DEST/UINT, 11_11_10_FLOAT
        case 0x45: case 0x46: case 0x47:                        // 16_16 FLOAT/UINT/SINT
        case 0x62: case 0x63: case 0x64:                        // 16_16_16_16 FLOAT/UINT/SINT
        case 0x68: case 0x69: case 0x83: case 0x84:             // 32_32 and 32_32_32_32 UINT/SINT
        case 0x91: case 0xa0:                                   // Z24_UNORM_S8_UINT (and as R8G8B8A8)
            return true;
        default:
            return false;
    }
}

uint32_t caps(abi::PipeFmt f) {
    const bool split = f == abi::PipeFmt::kZ32FloatS8X24Uint;
    const Info i = info(split ? abi::PipeFmt::kZ32Float : f);
    if (!i.cpp) return 0;
    const bool integer = int_info(f).bits != 0, zs = i.flags & (kDepth | kStencil);
    uint32_t c = 0;
    if (i.flags & kRt || zs || split) c |= abi::kFmtCapRender | abi::kFmtCapMultisample;
    if (i.flags & kRt && !integer && !zs) c |= abi::kFmtCapBlend;
    if (i.flags & kTex && !integer) c |= abi::kFmtCapFilter;
    if (i.flags & kTex && i.block_w == 1 && !zs) c |= abi::kFmtCapTexBuffer;
    if (i.flags & kVtx) c |= abi::kFmtCapVertex;
    if (f == abi::PipeFmt::kS8Uint) c |= abi::kFmtCapTexture; // the S8 plane and the stencil view of Z24S8
    // UNVERIFIED: freedreno fd6_format_table.c:190 X8B8G8R8_UNORM _TC 8_8_8_8 XYZW
    if (f == abi::PipeFmt::kX8B8G8R8Unorm) c |= abi::kFmtCapTexture;
    return c;
}

} // namespace fb::adreno::fmt
