// Broadcom V3D texture formats and the texture and sampler state records of the TMU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/drm.h"
#include "drivers/bcm-v3d/cl.h"

// Texture Data Formats, swizzles and record layouts from Mesa src/broadcom/cle/v3d_packet.xml; which data format
// and return size each format takes after Mesa v3dx_format_table.c
namespace fb::v3d::tex {

enum Swz : uint8_t { kZero = 0, kOne = 1, kR = 2, kG = 3, kB = 4, kA = 5 };

struct Format {
    uint8_t type = 0xff;  // Texture Data Format
    uint8_t swz[4] = {kR, kG, kB, kA};
    uint8_t return_bits = 16; // 16: the TMU returns f16 pairs, 32: one word per channel
    uint8_t return_channels = 0; // with 32-bit returns
    bool filter = true, srgb = false, depth = false;
    bool ok() const { return type != 0xff; }
};

constexpr Format make(uint8_t type, Swz r, Swz g, Swz b, Swz a, uint8_t bits = 16, uint8_t ch = 0, bool filter = true) {
    Format f;
    f.type = type, f.swz[0] = r, f.swz[1] = g, f.swz[2] = b, f.swz[3] = a, f.return_bits = bits;
    f.return_channels = ch, f.filter = filter;
    return f;
}

constexpr Format format(abi::PipeFmt p) {
    using F = abi::PipeFmt;
    Format f;
    switch (p) {
    case F::kB8G8R8A8Unorm: return make(4, kB, kG, kR, kA);
    case F::kX8B8G8R8Unorm: return make(4, kA, kB, kG, kOne); // bytes X, B, G, R
    case F::kR8G8B8A8Unorm: return make(4, kR, kG, kB, kA);
    case F::kB8G8R8A8Srgb: f = make(4, kB, kG, kR, kA), f.srgb = true; return f;
    case F::kR8G8B8A8Srgb: f = make(4, kR, kG, kB, kA), f.srgb = true; return f;
    case F::kR8G8B8A8Snorm: return make(5, kR, kG, kB, kA);
    case F::kR10G10B10A2Unorm: return make(9, kR, kG, kB, kA);
    case F::kR10G10B10A2Uint: return make(114, kR, kG, kB, kA, 16, 0, false);
    case F::kB5G6R5Unorm: return make(6, kR, kG, kB, kOne);
    // RGBA4 holds R in bits 15..12 (Mesa: A4B4G4R4 with XYZW); B4G4R4A4 has B in bits 3..0
    case F::kB4G4R4A4Unorm: return make(7, kG, kB, kA, kR);
    case F::kR8Unorm: return make(0, kR, kZero, kZero, kOne);
    case F::kR8Snorm: return make(1, kR, kZero, kZero, kOne);
    case F::kR8G8Unorm: return make(2, kR, kG, kZero, kOne);
    case F::kR8G8Snorm: return make(3, kR, kG, kZero, kOne);
    case F::kR16Unorm: return make(10, kR, kZero, kZero, kOne, 32, 1);
    case F::kR16Snorm: return make(11, kR, kZero, kZero, kOne, 32, 1);
    case F::kR16G16Unorm: return make(12, kR, kG, kZero, kOne, 32, 2);
    case F::kR16G16Snorm: return make(13, kR, kG, kZero, kOne, 32, 2);
    case F::kR16G16B16A16Unorm: return make(14, kR, kG, kB, kA, 32, 4);
    case F::kR16G16B16A16Snorm: return make(15, kR, kG, kB, kA, 32, 4);
    case F::kR16Float: return make(16, kR, kZero, kZero, kOne);
    case F::kR16G16Float: return make(17, kR, kG, kZero, kOne);
    case F::kR16G16B16A16Float: return make(18, kR, kG, kB, kA);
    case F::kR11G11B10Float: return make(19, kR, kG, kB, kOne);
    case F::kR9G9B9E5Float: return make(20, kR, kG, kB, kOne);
    case F::kR32Float: return make(29, kR, kZero, kZero, kOne, 32, 1, false);
    case F::kR32G32Float: return make(30, kR, kG, kZero, kOne, 32, 2, false);
    case F::kR32G32B32A32Float: return make(31, kR, kG, kB, kA, 32, 4, false);
    case F::kR8Sint: return make(96, kR, kZero, kZero, kOne, 16, 0, false);
    case F::kR8Uint: return make(97, kR, kZero, kZero, kOne, 16, 0, false);
    case F::kR8G8Sint: return make(98, kR, kG, kZero, kOne, 16, 0, false);
    case F::kR8G8Uint: return make(99, kR, kG, kZero, kOne, 16, 0, false);
    case F::kR8G8B8A8Sint: return make(100, kR, kG, kB, kA, 16, 0, false);
    case F::kR8G8B8A8Uint: return make(101, kR, kG, kB, kA, 16, 0, false);
    case F::kR16Sint: return make(102, kR, kZero, kZero, kOne, 16, 0, false);
    case F::kR16Uint: return make(103, kR, kZero, kZero, kOne, 16, 0, false);
    case F::kR16G16Sint: return make(104, kR, kG, kZero, kOne, 16, 0, false);
    case F::kR16G16Uint: return make(105, kR, kG, kZero, kOne, 16, 0, false);
    case F::kR16G16B16A16Sint: return make(106, kR, kG, kB, kA, 16, 0, false);
    case F::kR16G16B16A16Uint: return make(107, kR, kG, kB, kA, 16, 0, false);
    case F::kR32Sint: return make(108, kR, kZero, kZero, kOne, 32, 1, false);
    case F::kR32Uint: return make(109, kR, kZero, kZero, kOne, 32, 1, false);
    case F::kR32G32Sint: return make(110, kR, kG, kZero, kOne, 32, 2, false);
    case F::kR32G32Uint: return make(111, kR, kG, kZero, kOne, 32, 2, false);
    case F::kR32G32B32A32Sint: return make(112, kR, kG, kB, kA, 32, 4, false);
    case F::kR32G32B32A32Uint: return make(113, kR, kG, kB, kA, 32, 4, false);
    case F::kBc1Unorm: return make(48, kR, kG, kB, kA);
    case F::kBc2Unorm: return make(49, kR, kG, kB, kA);
    case F::kBc3Unorm: return make(50, kR, kG, kB, kA);
    case F::kBc1Srgb: f = make(48, kR, kG, kB, kA), f.srgb = true; return f;
    case F::kBc2Srgb: f = make(49, kR, kG, kB, kA), f.srgb = true; return f;
    case F::kBc3Srgb: f = make(50, kR, kG, kB, kA), f.srgb = true; return f;
    case F::kEtc2Rgb8Unorm: return make(32, kR, kG, kB, kOne);
    case F::kEtc2Rgb8Srgb: f = make(32, kR, kG, kB, kOne), f.srgb = true; return f;
    case F::kEtc2Rgb8A1Unorm: return make(33, kR, kG, kB, kA);
    case F::kEtc2Rgb8A1Srgb: f = make(33, kR, kG, kB, kA), f.srgb = true; return f;
    case F::kEtc2Rgba8Unorm: return make(38, kR, kG, kB, kA);
    case F::kEtc2Rgba8Srgb: f = make(38, kR, kG, kB, kA), f.srgb = true; return f;
    case F::kEacR11Unorm: return make(34, kR, kZero, kZero, kOne);
    case F::kEacR11Snorm: return make(35, kR, kZero, kZero, kOne);
    case F::kEacRg11Unorm: return make(36, kR, kG, kZero, kOne);
    case F::kEacRg11Snorm: return make(37, kR, kG, kZero, kOne);
    // Depth is compared or read in the first channel with 32-bit returns
    // Depth reads (d, 0, 0, 1) as GL core; the compiler's shadow lookups expect (cmp, 0, 0, 1)
    case F::kZ16Unorm: f = make(21, kR, kZero, kZero, kOne, 32, 1, false), f.depth = true; return f;
    case F::kZ24UnormS8Uint: f = make(24, kR, kZero, kZero, kOne, 32, 1, false), f.depth = true; return f;
    case F::kZ32Float: f = make(23, kR, kZero, kZero, kOne, 32, 1, false), f.depth = true; return f;
    default: return f;
    }
}

// The format's channels after the view's swizzle (abi kPipeSwz*)
// What the TMU reads of a texture view: the stencil view of D24S8 reads its low byte, the stencil (Mesa S8X24_UINT)
inline Format view_format(abi::PipeFmt fmt, bool stencil) {
    if (!stencil) return format(fmt);
    return fmt == abi::PipeFmt::kZ24UnormS8Uint ? make(101, kR, kZero, kZero, kOne, 16, 0, false) : Format{};
}

inline void view_swizzle(const Format& f, const uint8_t view[4], uint8_t out[4]) {
    for (uint32_t i = 0; i < 4; ++i)
        out[i] = view[i] <= abi::kPipeSwzA ? f.swz[view[i]] : view[i] == abi::kPipeSwz1 ? uint8_t{kOne} : uint8_t{kZero};
}

struct State {
    uint32_t base = 0;          // GPU address of level 0; its low 6 bits are flags
    uint32_t array_stride = 0;  // bytes, 64-byte aligned
    uint32_t width = 1, height = 1, depth = 1;
    uint8_t type = 0;
    uint8_t swz[4] = {kR, kG, kB, kA};
    uint32_t base_level = 0, max_level = 0;
    uint32_t ub_pad = 0;        // level 0 UIF padding in UIF blocks
    bool level0_uif = false, level0_xor = false, xor_disable = false;
    bool srgb = false, flip_y = false, reverse_border = false;
    bool rb_swap = false;       // 7.1.5 and later only
};

constexpr uint32_t kStateBytes = 24;

// The record is zeroed by the caller; 7.1 follows the 7.1.5 layout (see docs/bcm-v3d.md)
inline void texture_state(uint8_t* out, uint32_t ver, const State& s) {
    const cl::Bits p{out};
    p.u32(0, s.base);
    p.put(1, 1, s.flip_y);
    if (ver >= 71) {
        p.put(2, 3, s.srgb ? 1u : 0u), p.put(5, 1, s.reverse_border);
        p.put(32, 1, s.rb_swap), p.put(33, 24, s.array_stride >> 6);
    } else {
        p.put(3, 1, s.srgb), p.put(5, 1, s.reverse_border), p.put(32, 26, s.array_stride >> 6);
    }
    p.put(58, 14, s.width), p.put(72, 14, s.height), p.put(86, 14, s.depth), p.put(100, 7, s.type);
    p.put(107, 1, s.level0_uif || s.xor_disable); // the fields from bit 128 on apply (Mesa v3dx_state.c)
    p.put(108, 3, s.swz[0]), p.put(111, 3, s.swz[1]), p.put(114, 3, s.swz[2]), p.put(117, 3, s.swz[3]);
    p.put(120, 4, s.max_level), p.put(124, 4, s.base_level), p.put(128, 4, s.ub_pad), p.put(132, 1, s.level0_xor);
    p.put(134, 1, s.level0_uif), p.put(135, 1, s.xor_disable);
}

enum Wrap : uint8_t { kRepeat = 0, kClamp = 1, kMirror = 2, kBorder = 3, kMirrorOnce = 4 };

constexpr uint8_t wrap(abi::PipeWrap w) {
    using W = abi::PipeWrap;
    switch (w) {
    case W::kRepeat: return kRepeat;
    case W::kMirroredRepeat: return kMirror;
    case W::kClampToBorder: return kBorder;
    case W::kMirrorClampToEdge: return kMirrorOnce;
    default: return kClamp; // kClamp of GL also clamps to the edge with nearest filtering
    }
}

struct Sampler {
    bool mag_nearest = false, min_nearest = false, mip_nearest = false, aniso = false;
    uint32_t compare = 7; // Compare Function; only with a depth compare in the shader
    bool srgb_disable = false;
    float min_lod = 0.0f, max_lod = 15.0f, bias = 0.0f;
    uint8_t wrap_s = kRepeat, wrap_t = kRepeat, wrap_r = kRepeat;
    bool wrap_i_border = false;
    uint32_t border_mode = 7; // 0000, 0001, 1111 or 7: the words follow
    uint32_t max_aniso = 0;   // log2 of 2..16, minus one
    uint32_t border[4] = {};
};

constexpr uint32_t kSamplerBytes = 24;

inline uint32_t fixed(float v, float lo, float hi, float scale) {
    v = v < lo ? lo : v > hi ? hi : v;
    return static_cast<uint32_t>(static_cast<int32_t>(v * scale));
}

inline void sampler_state(uint8_t* out, const Sampler& s) {
    const cl::Bits p{out};
    p.put(0, 1, s.mag_nearest), p.put(1, 1, s.min_nearest), p.put(2, 1, s.mip_nearest), p.put(3, 1, s.aniso);
    p.put(4, 3, s.compare), p.put(7, 1, s.srgb_disable);
    p.put(8, 12, fixed(s.min_lod, 0.0f, 15.0f, 256.0f)), p.put(20, 12, fixed(s.max_lod, 0.0f, 15.0f, 256.0f));
    p.put(32, 16, fixed(s.bias, -128.0f, 127.99f, 256.0f) & 0xffffu);
    p.put(48, 3, s.wrap_s), p.put(51, 3, s.wrap_t), p.put(54, 3, s.wrap_r), p.put(57, 1, s.wrap_i_border);
    p.put(58, 3, s.border_mode), p.put(61, 2, s.max_aniso);
    for (uint32_t i = 0; i < 4; ++i) p.u32(64 + 32 * i, s.border[i]);
}

} // namespace fb::v3d::tex
