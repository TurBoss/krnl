// Apple AGX (G13) pixel formats of textures, render targets and the tile buffer
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/format.h"

namespace fb::apple_agx::fmt {

namespace {

using abi::PipeFmt;
using desc::Channel;
using desc::TexType;
using isa::MemFmt;
namespace ch = desc::channels;

// Sampling swizzle patterns
enum class Swz : uint8_t { kRgba, kBgra, kRgb1, kBgr1, kRg01, kR001, kXbgr };

struct Row {
    uint8_t channels;
    TexType type;
    Swz swz;
    uint8_t comps; // logical components
    uint8_t bytes, block;
    int8_t tib; // MemFmt, -1: not renderable
    bool srgb;
};

constexpr int8_t kNo = -1;
constexpr int8_t T(MemFmt f) { return static_cast<int8_t>(f); }
constexpr TexType U = TexType::kUnorm, S = TexType::kSnorm, UI = TexType::kUint, SI = TexType::kSint,
                  F = TexType::kFloat;

// Entries of Mesa 26.2.7 src/asahi/layout/formats.c:17-275
bool row(PipeFmt f, Row& r) {
    switch (f) {
        case PipeFmt::kB8G8R8A8Unorm: r = {ch::kR8G8B8A8, U, Swz::kBgra, 4, 4, 1, T(MemFmt::kU8Norm), false}; return true;
        case PipeFmt::kR8G8B8A8Unorm: r = {ch::kR8G8B8A8, U, Swz::kRgba, 4, 4, 1, T(MemFmt::kU8Norm), false}; return true;
        case PipeFmt::kX8B8G8R8Unorm: r = {ch::kR8G8B8A8, U, Swz::kXbgr, 3, 4, 1, T(MemFmt::kU8Norm), false}; return true;
        case PipeFmt::kB8G8R8A8Srgb: r = {ch::kR8G8B8A8, U, Swz::kBgra, 4, 4, 1, T(MemFmt::kSrgba8), true}; return true;
        case PipeFmt::kR8G8B8A8Srgb: r = {ch::kR8G8B8A8, U, Swz::kRgba, 4, 4, 1, T(MemFmt::kSrgba8), true}; return true;
        case PipeFmt::kB5G6R5Unorm: r = {ch::kR5G6B5, U, Swz::kBgr1, 3, 2, 1, T(MemFmt::kF16), false}; return true;
        case PipeFmt::kB4G4R4A4Unorm: r = {ch::kR4G4B4A4, U, Swz::kBgra, 4, 2, 1, T(MemFmt::kF16), false}; return true;
        case PipeFmt::kB5G5R5A1Unorm: r = {ch::kR5G5B5A1, U, Swz::kBgra, 4, 2, 1, T(MemFmt::kF16), false}; return true;
        case PipeFmt::kR8Unorm: r = {ch::kR8, U, Swz::kR001, 1, 1, 1, T(MemFmt::kU8Norm), false}; return true;
        case PipeFmt::kR8G8Unorm: r = {ch::kR8G8, U, Swz::kRg01, 2, 2, 1, T(MemFmt::kU8Norm), false}; return true;
        case PipeFmt::kR8Snorm: r = {ch::kR8, S, Swz::kR001, 1, 1, 1, T(MemFmt::kS8Norm), false}; return true;
        case PipeFmt::kR8G8Snorm: r = {ch::kR8G8, S, Swz::kRg01, 2, 2, 1, T(MemFmt::kS8Norm), false}; return true;
        case PipeFmt::kR8G8B8A8Snorm: r = {ch::kR8G8B8A8, S, Swz::kRgba, 4, 4, 1, T(MemFmt::kS8Norm), false}; return true;
        case PipeFmt::kR8Uint: r = {ch::kR8, UI, Swz::kR001, 1, 1, 1, T(MemFmt::kI8), false}; return true;
        case PipeFmt::kR8G8Uint: r = {ch::kR8G8, UI, Swz::kRg01, 2, 2, 1, T(MemFmt::kI8), false}; return true;
        case PipeFmt::kR8G8B8A8Uint: r = {ch::kR8G8B8A8, UI, Swz::kRgba, 4, 4, 1, T(MemFmt::kI8), false}; return true;
        case PipeFmt::kR8Sint: r = {ch::kR8, SI, Swz::kR001, 1, 1, 1, T(MemFmt::kI8), false}; return true;
        case PipeFmt::kR8G8Sint: r = {ch::kR8G8, SI, Swz::kRg01, 2, 2, 1, T(MemFmt::kI8), false}; return true;
        case PipeFmt::kR8G8B8A8Sint: r = {ch::kR8G8B8A8, SI, Swz::kRgba, 4, 4, 1, T(MemFmt::kI8), false}; return true;
        case PipeFmt::kR16Unorm: r = {ch::kR16, U, Swz::kR001, 1, 2, 1, T(MemFmt::kU16Norm), false}; return true;
        case PipeFmt::kR16G16Unorm: r = {ch::kR16G16, U, Swz::kRg01, 2, 4, 1, T(MemFmt::kU16Norm), false}; return true;
        case PipeFmt::kR16G16B16A16Unorm: r = {ch::kR16G16B16A16, U, Swz::kRgba, 4, 8, 1, T(MemFmt::kU16Norm), false}; return true;
        case PipeFmt::kR16Snorm: r = {ch::kR16, S, Swz::kR001, 1, 2, 1, T(MemFmt::kS16Norm), false}; return true;
        case PipeFmt::kR16G16Snorm: r = {ch::kR16G16, S, Swz::kRg01, 2, 4, 1, T(MemFmt::kS16Norm), false}; return true;
        case PipeFmt::kR16G16B16A16Snorm: r = {ch::kR16G16B16A16, S, Swz::kRgba, 4, 8, 1, T(MemFmt::kS16Norm), false}; return true;
        case PipeFmt::kR16Uint: r = {ch::kR16, UI, Swz::kR001, 1, 2, 1, T(MemFmt::kI16), false}; return true;
        case PipeFmt::kR16G16Uint: r = {ch::kR16G16, UI, Swz::kRg01, 2, 4, 1, T(MemFmt::kI16), false}; return true;
        case PipeFmt::kR16G16B16A16Uint: r = {ch::kR16G16B16A16, UI, Swz::kRgba, 4, 8, 1, T(MemFmt::kI16), false}; return true;
        case PipeFmt::kR16Sint: r = {ch::kR16, SI, Swz::kR001, 1, 2, 1, T(MemFmt::kI16), false}; return true;
        case PipeFmt::kR16G16Sint: r = {ch::kR16G16, SI, Swz::kRg01, 2, 4, 1, T(MemFmt::kI16), false}; return true;
        case PipeFmt::kR16G16B16A16Sint: r = {ch::kR16G16B16A16, SI, Swz::kRgba, 4, 8, 1, T(MemFmt::kI16), false}; return true;
        case PipeFmt::kR16Float: r = {ch::kR16, F, Swz::kR001, 1, 2, 1, T(MemFmt::kF16), false}; return true;
        case PipeFmt::kR16G16Float: r = {ch::kR16G16, F, Swz::kRg01, 2, 4, 1, T(MemFmt::kF16), false}; return true;
        case PipeFmt::kR16G16B16A16Float: r = {ch::kR16G16B16A16, F, Swz::kRgba, 4, 8, 1, T(MemFmt::kF16), false}; return true;
        case PipeFmt::kR32Float: r = {ch::kR32, F, Swz::kR001, 1, 4, 1, T(MemFmt::kI32), false}; return true;
        case PipeFmt::kR32G32Float: r = {ch::kR32G32, F, Swz::kRg01, 2, 8, 1, T(MemFmt::kI32), false}; return true;
        case PipeFmt::kR32G32B32A32Float: r = {ch::kR32G32B32A32, F, Swz::kRgba, 4, 16, 1, T(MemFmt::kI32), false}; return true;
        case PipeFmt::kR32Uint: r = {ch::kR32, UI, Swz::kR001, 1, 4, 1, T(MemFmt::kI32), false}; return true;
        case PipeFmt::kR32G32Uint: r = {ch::kR32G32, UI, Swz::kRg01, 2, 8, 1, T(MemFmt::kI32), false}; return true;
        case PipeFmt::kR32G32B32A32Uint: r = {ch::kR32G32B32A32, UI, Swz::kRgba, 4, 16, 1, T(MemFmt::kI32), false}; return true;
        case PipeFmt::kR32Sint: r = {ch::kR32, SI, Swz::kR001, 1, 4, 1, T(MemFmt::kI32), false}; return true;
        case PipeFmt::kR32G32Sint: r = {ch::kR32G32, SI, Swz::kRg01, 2, 8, 1, T(MemFmt::kI32), false}; return true;
        case PipeFmt::kR32G32B32A32Sint: r = {ch::kR32G32B32A32, SI, Swz::kRgba, 4, 16, 1, T(MemFmt::kI32), false}; return true;
        case PipeFmt::kR10G10B10A2Unorm: r = {ch::kR10G10B10A2, U, Swz::kRgba, 4, 4, 1, T(MemFmt::kRgb10a2), false}; return true;
        case PipeFmt::kR10G10B10A2Uint: r = {ch::kR10G10B10A2, UI, Swz::kRgba, 4, 4, 1, T(MemFmt::kI16), false}; return true;
        case PipeFmt::kR11G11B10Float: r = {ch::kR11G11B10, F, Swz::kRgb1, 3, 4, 1, T(MemFmt::kRg11b10f), false}; return true;
        case PipeFmt::kR9G9B9E5Float: r = {ch::kR9G9B9E5, F, Swz::kRgb1, 3, 4, 1, T(MemFmt::kRgb9e5), false}; return true;
        case PipeFmt::kZ16Unorm: r = {ch::kR16, U, Swz::kR001, 1, 2, 1, kNo, false}; return true;
        case PipeFmt::kZ32Float: r = {ch::kR32, F, Swz::kR001, 1, 4, 1, kNo, false}; return true;
        case PipeFmt::kZ24UnormS8Uint: r = {ch::kR32, F, Swz::kR001, 1, 4, 1, kNo, false}; return true;
        case PipeFmt::kZ32FloatS8X24Uint: r = {ch::kR32, F, Swz::kR001, 1, 4, 1, kNo, false}; return true;
        case PipeFmt::kS8Uint: r = {ch::kR8, UI, Swz::kR001, 1, 1, 1, kNo, false}; return true;
        case PipeFmt::kBc1Unorm: r = {ch::kBc1, U, Swz::kRgba, 4, 8, 4, kNo, false}; return true;
        case PipeFmt::kBc1Srgb: r = {ch::kBc1, U, Swz::kRgba, 4, 8, 4, kNo, true}; return true;
        case PipeFmt::kBc2Unorm: r = {ch::kBc2, U, Swz::kRgba, 4, 16, 4, kNo, false}; return true;
        case PipeFmt::kBc2Srgb: r = {ch::kBc2, U, Swz::kRgba, 4, 16, 4, kNo, true}; return true;
        case PipeFmt::kBc3Unorm: r = {ch::kBc3, U, Swz::kRgba, 4, 16, 4, kNo, false}; return true;
        case PipeFmt::kBc3Srgb: r = {ch::kBc3, U, Swz::kRgba, 4, 16, 4, kNo, true}; return true;
        case PipeFmt::kBc4Unorm: r = {ch::kBc4, U, Swz::kR001, 1, 8, 4, kNo, false}; return true;
        case PipeFmt::kBc4Snorm: r = {ch::kBc4, S, Swz::kR001, 1, 8, 4, kNo, false}; return true;
        case PipeFmt::kBc5Unorm: r = {ch::kBc5, U, Swz::kRg01, 2, 16, 4, kNo, false}; return true;
        case PipeFmt::kBc5Snorm: r = {ch::kBc5, S, Swz::kRg01, 2, 16, 4, kNo, false}; return true;
        case PipeFmt::kBc6hSfloat: r = {ch::kBc6h, F, Swz::kRgb1, 3, 16, 4, kNo, false}; return true;
        case PipeFmt::kBc6hUfloat: r = {ch::kBc6hUfloat, F, Swz::kRgb1, 3, 16, 4, kNo, false}; return true;
        case PipeFmt::kBc7Unorm: r = {ch::kBc7, U, Swz::kRgba, 4, 16, 4, kNo, false}; return true;
        case PipeFmt::kBc7Srgb: r = {ch::kBc7, U, Swz::kRgba, 4, 16, 4, kNo, true}; return true;
        case PipeFmt::kEtc2Rgb8Unorm: r = {ch::kEtc2Rgb8, U, Swz::kRgb1, 3, 8, 4, kNo, false}; return true;
        case PipeFmt::kEtc2Rgb8Srgb: r = {ch::kEtc2Rgb8, U, Swz::kRgb1, 3, 8, 4, kNo, true}; return true;
        case PipeFmt::kEtc2Rgb8A1Unorm: r = {ch::kEtc2Rgb8A1, U, Swz::kRgba, 4, 8, 4, kNo, false}; return true;
        case PipeFmt::kEtc2Rgb8A1Srgb: r = {ch::kEtc2Rgb8A1, U, Swz::kRgba, 4, 8, 4, kNo, true}; return true;
        case PipeFmt::kEtc2Rgba8Unorm: r = {ch::kEtc2Rgba8, U, Swz::kRgba, 4, 16, 4, kNo, false}; return true;
        case PipeFmt::kEtc2Rgba8Srgb: r = {ch::kEtc2Rgba8, U, Swz::kRgba, 4, 16, 4, kNo, true}; return true;
        case PipeFmt::kEacR11Unorm: r = {ch::kEacR11, U, Swz::kR001, 1, 8, 4, kNo, false}; return true;
        case PipeFmt::kEacR11Snorm: r = {ch::kEacR11, S, Swz::kR001, 1, 8, 4, kNo, false}; return true;
        case PipeFmt::kEacRg11Unorm: r = {ch::kEacRg11, U, Swz::kRg01, 2, 16, 4, kNo, false}; return true;
        case PipeFmt::kEacRg11Snorm: r = {ch::kEacRg11, S, Swz::kRg01, 2, 16, 4, kNo, false}; return true;
        default: return false;
    }
}

// Bits of the memory channels R, G, B, A of a layout
void channel_bits(uint8_t c, uint8_t out[4]) {
    auto set = [&](uint8_t r, uint8_t g, uint8_t b, uint8_t a) { out[0] = r, out[1] = g, out[2] = b, out[3] = a; };
    switch (c) {
    case ch::kR8: set(8, 0, 0, 0); break;
    case ch::kR8G8: set(8, 8, 0, 0); break;
    case ch::kR8G8B8A8: set(8, 8, 8, 8); break;
    case ch::kR16: set(16, 0, 0, 0); break;
    case ch::kR16G16: set(16, 16, 0, 0); break;
    case ch::kR16G16B16A16: set(16, 16, 16, 16); break;
    case ch::kR32: set(32, 0, 0, 0); break;
    case ch::kR32G32: set(32, 32, 0, 0); break;
    case ch::kR32G32B32A32: set(32, 32, 32, 32); break;
    case ch::kR5G6B5: set(5, 6, 5, 0); break;
    case ch::kR4G4B4A4: set(4, 4, 4, 4); break;
    case ch::kR5G5B5A1: set(5, 5, 5, 1); break;
    case ch::kR10G10B10A2: set(10, 10, 10, 2); break;
    case ch::kR11G11B10: set(11, 11, 10, 0); break;
    case ch::kR9G9B9E5: set(9, 9, 9, 0); break;
    default: set(0, 0, 0, 0); break;
    }
}

// Tile buffer bytes of a physical format; packed ones hold all components (layout.h:396-420)
uint32_t tib_unit(MemFmt f, bool& packed) {
    packed = f == MemFmt::kRgb10a2 || f == MemFmt::kSrgba8 || f == MemFmt::kRg11b10f || f == MemFmt::kRgb9e5;
    if (packed) return 4;
    return f == MemFmt::kI8 || f == MemFmt::kU8Norm || f == MemFmt::kS8Norm ? 1u : f == MemFmt::kI32 ? 4u : 2u;
}

constexpr Channel kSwz[7][4] = {
    {Channel::kR, Channel::kG, Channel::kB, Channel::kA}, {Channel::kB, Channel::kG, Channel::kR, Channel::kA},
    {Channel::kR, Channel::kG, Channel::kB, Channel::k1}, {Channel::kB, Channel::kG, Channel::kR, Channel::k1},
    {Channel::kR, Channel::kG, Channel::k0, Channel::k1}, {Channel::kR, Channel::k0, Channel::k0, Channel::k1},
    {Channel::kA, Channel::kB, Channel::kG, Channel::k1},
};

} // namespace

bool info(abi::PipeFmt f, Info& out) {
    Row r;
    if (!row(f, r)) return false;
    out = Info{};
    out.channels = r.channels, out.type = r.type, out.srgb = r.srgb;
    out.bytes = r.bytes, out.block_w = out.block_h = r.block;
    out.block_compressed = r.block > 1;
    out.depth = f == PipeFmt::kZ16Unorm || f == PipeFmt::kZ32Float || f == PipeFmt::kZ24UnormS8Uint ||
                f == PipeFmt::kZ32FloatS8X24Uint;
    out.stencil = f == PipeFmt::kS8Uint || f == PipeFmt::kZ24UnormS8Uint || f == PipeFmt::kZ32FloatS8X24Uint;
    out.z_as_z32f = f == PipeFmt::kZ24UnormS8Uint;
    for (uint32_t c = 0; c < 4; ++c) out.swz[c] = kSwz[static_cast<uint32_t>(r.swz)][c];
    uint8_t mem[4];
    channel_bits(r.channels, mem);
    for (uint32_t c = 0; c < 4; ++c) out.bits[c] = static_cast<uint32_t>(out.swz[c]) < 4 ? mem[static_cast<uint32_t>(out.swz[c])] : 0;
    // Memory channel m holds the shader component whose sampling swizzle reads m (hk_image_view.c:403-414)
    for (uint32_t c = 0; c < 4; ++c) out.pbe_swz[c] = static_cast<Channel>(c);
    for (uint32_t comp = 0; comp < 4; ++comp) {
        const uint32_t m = static_cast<uint32_t>(out.swz[comp]);
        if (m < 4) out.pbe_swz[m] = static_cast<Channel>(comp);
    }
    if (r.tib != kNo) {
        out.renderable = true;
        out.tib = static_cast<MemFmt>(r.tib);
        bool packed;
        const uint32_t unit = tib_unit(out.tib, packed);
        out.tib_bytes = static_cast<uint8_t>(packed ? unit : unit * r.comps); // agx_tilebuffer.c:65-68
        out.tib_align = static_cast<uint8_t>(unit);
    }
    return true;
}

void compose(const Info& i, const uint8_t view[4], Channel out[4]) {
    for (uint32_t c = 0; c < 4; ++c) {
        const uint8_t v = view[c];
        out[c] = v < 4 ? i.swz[v] : v == abi::kPipeSwz1 ? Channel::k1 : Channel::k0;
    }
}

} // namespace fb::apple_agx::fmt
