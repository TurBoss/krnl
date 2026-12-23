// Broadcom V3D render target and depth formats
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/drm.h"
#include "drivers/bcm-v3d/cl.h"

// Enum values from Mesa src/broadcom/cle/v3d_packet.xml (Output Image Format, Internal Type, Render Target Clamp);
// which tile buffer type and size each output format takes after Mesa v3dx_format_table.c.
namespace fb::v3d {

namespace out {
enum : uint8_t {
    kSrgb8Alpha8 = 0, kRgb10A2Ui = 2, kRgb10A2 = 3, kAbgr1555 = 4, kAbgr4444 = 6, kBgr565 = 7, kR11G11B10F = 8,
    kRgba32F = 9, kRg32F = 10, kR32F = 11, kRgba32I = 12, kRg32I = 13, kR32I = 14, kRgba32Ui = 15, kRg32Ui = 16,
    kR32Ui = 17, kRgba16F = 18, kRg16F = 19, kR16F = 20, kRgba16I = 21, kRg16I = 22, kR16I = 23, kRgba16Ui = 24,
    kRg16Ui = 25, kR16Ui = 26, kRgba8 = 27, kRgb8 = 28, kRg8 = 29, kR8 = 30, kRgba8I = 31, kRg8I = 32, kR8I = 33,
    kRgba8Ui = 34, kRg8Ui = 35, kR8Ui = 36, kD32F = 40, kD24 = 41, kD16 = 42, kD24S8 = 43, kS8 = 44,
};
} // namespace out

enum InternalType : uint8_t { k8I = 0, k8Ui = 1, k8 = 2, k16I = 4, k16Ui = 5, k16F = 6, k32I = 8, k32Ui = 9, k32F = 10 };
enum Numeric : uint8_t { kUnorm, kSnorm, kSrgb, kFloat, kSint, kUint };

struct RtFormat {
    uint8_t out = 0, type = 0, bpp = 0;
    Numeric num = kUnorm;
    bool rb_swap = false; // loads and stores swap R and B: the tile buffer holds RGBA (Mesa v3d_format_needs_tlb_rb_swap)
    bool reverse = false; // loads and stores reverse the channel order
    uint8_t keep = 0; // channels on bytes outside the format, never written
    bool ok() const { return type || out || bpp; }
};

constexpr RtFormat rt_format(abi::PipeFmt f) {
    using F = abi::PipeFmt;
    switch (f) {
    case F::kB8G8R8A8Unorm: return {out::kRgba8, k8, cl::kBpp32, kUnorm, true};
    // Bytes X, B, G, R: reversed RGBA, A on the X byte
    case F::kX8B8G8R8Unorm: return {out::kRgba8, k8, cl::kBpp32, kUnorm, false, true, 8};
    case F::kR8G8B8A8Unorm: return {out::kRgba8, k8, cl::kBpp32, kUnorm, false};
    case F::kB8G8R8A8Srgb: return {out::kSrgb8Alpha8, k16F, cl::kBpp64, kSrgb, true};
    case F::kR8G8B8A8Srgb: return {out::kSrgb8Alpha8, k16F, cl::kBpp64, kSrgb, false};
    case F::kB5G6R5Unorm: return {out::kBgr565, k8, cl::kBpp32, kUnorm, false};
    case F::kR8Unorm: return {out::kR8, k8, cl::kBpp32, kUnorm, false};
    case F::kR8G8Unorm: return {out::kRg8, k8, cl::kBpp32, kUnorm, false};
    case F::kR10G10B10A2Unorm: return {out::kRgb10A2, k16F, cl::kBpp64, kUnorm, false};
    case F::kR10G10B10A2Uint: return {out::kRgb10A2Ui, k16Ui, cl::kBpp64, kUint, false};
    case F::kR11G11B10Float: return {out::kR11G11B10F, k16F, cl::kBpp64, kFloat, false};
    case F::kR16G16B16A16Float: return {out::kRgba16F, k16F, cl::kBpp64, kFloat, false};
    case F::kR16G16Float: return {out::kRg16F, k16F, cl::kBpp64, kFloat, false};
    case F::kR16Float: return {out::kR16F, k16F, cl::kBpp64, kFloat, false};
    case F::kR32G32B32A32Float: return {out::kRgba32F, k32F, cl::kBpp128, kFloat, false};
    case F::kR32G32Float: return {out::kRg32F, k32F, cl::kBpp64, kFloat, false};
    case F::kR32Float: return {out::kR32F, k32F, cl::kBpp32, kFloat, false};
    case F::kR8G8B8A8Uint: return {out::kRgba8Ui, k8Ui, cl::kBpp32, kUint, false};
    case F::kR8G8Uint: return {out::kRg8Ui, k8Ui, cl::kBpp32, kUint, false};
    case F::kR8Uint: return {out::kR8Ui, k8Ui, cl::kBpp32, kUint, false};
    case F::kR8G8B8A8Sint: return {out::kRgba8I, k8I, cl::kBpp32, kSint, false};
    case F::kR8G8Sint: return {out::kRg8I, k8I, cl::kBpp32, kSint, false};
    case F::kR8Sint: return {out::kR8I, k8I, cl::kBpp32, kSint, false};
    case F::kR16G16B16A16Uint: return {out::kRgba16Ui, k16Ui, cl::kBpp64, kUint, false};
    case F::kR16G16Uint: return {out::kRg16Ui, k16Ui, cl::kBpp32, kUint, false};
    case F::kR16Uint: return {out::kR16Ui, k16Ui, cl::kBpp32, kUint, false};
    case F::kR16G16B16A16Sint: return {out::kRgba16I, k16I, cl::kBpp64, kSint, false};
    case F::kR16G16Sint: return {out::kRg16I, k16I, cl::kBpp32, kSint, false};
    case F::kR16Sint: return {out::kR16I, k16I, cl::kBpp32, kSint, false};
    case F::kR32G32B32A32Uint: return {out::kRgba32Ui, k32Ui, cl::kBpp128, kUint, false};
    case F::kR32G32Uint: return {out::kRg32Ui, k32Ui, cl::kBpp64, kUint, false};
    case F::kR32Uint: return {out::kR32Ui, k32Ui, cl::kBpp32, kUint, false};
    case F::kR32G32B32A32Sint: return {out::kRgba32I, k32I, cl::kBpp128, kSint, false};
    case F::kR32G32Sint: return {out::kRg32I, k32I, cl::kBpp64, kSint, false};
    case F::kR32Sint: return {out::kR32I, k32I, cl::kBpp32, kSint, false};
    default: return {};
    }
}

// 4.2: Render Target Clamp; 7.1: Render Target Type Clamp (Mesa v3dvx_cmd_buffer.c clamp_for_format_and_type)
constexpr uint32_t rt_clamp42(const RtFormat& r) { return r.num == kSint || r.num == kUint ? 3u : r.num == kSrgb ? 1u : 0u; }
constexpr uint32_t rt_type_clamp71(const RtFormat& r) {
    switch (r.type) {
    case k8I: return 16;
    case k8Ui: return 20;
    case k8: return 8;
    case k16I: return r.num == kSnorm ? 1u : 17u;
    case k16Ui: return 21;
    case k16F: return r.num == kSrgb ? 24u : 9u;
    case k32I: return 18;
    case k32Ui: return 22;
    default: return 10;
    }
}

inline cl::RtCfg rt_cfg(uint32_t ver, const RtFormat& r) {
    cl::RtCfg c;
    c.bpp = r.bpp;
    c.type = ver >= 71 ? rt_type_clamp71(r) : r.type;
    c.clamp = ver >= 71 ? 0 : rt_clamp42(r);
    return c;
}

// IEEE half from float, round to nearest even
inline uint16_t half(float f) {
    const uint32_t x = __builtin_bit_cast(uint32_t, f), sign = (x >> 16) & 0x8000u;
    const int32_t e = static_cast<int32_t>((x >> 23) & 0xff) - 127 + 15;
    uint32_t m = x & 0x7fffffu;
    if (((x >> 23) & 0xff) == 0xff) return static_cast<uint16_t>(sign | 0x7c00u | (m ? 0x200u : 0u));
    if (e >= 31) return static_cast<uint16_t>(sign | 0x7c00u);
    if (e <= 0) {
        if (e < -10) return static_cast<uint16_t>(sign);
        m |= 0x800000u;
        const uint32_t shift = static_cast<uint32_t>(14 - e), h = m >> shift, rest = m & ((1u << shift) - 1), mid = 1u << (shift - 1);
        return static_cast<uint16_t>(sign | (h + (rest > mid || (rest == mid && (h & 1)))));
    }
    const uint32_t h = (static_cast<uint32_t>(e) << 10) | (m >> 13), rest = m & 0x1fffu;
    return static_cast<uint16_t>(sign | (h + (rest > 0x1000u || (rest == 0x1000u && (h & 1)))));
}

inline float clamp01(float v) { return v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f; }

// Clear colour in the tile buffer's internal format, RGBA order; the hardware does not clamp it (Mesa v3dx_draw.c)
inline void clear_color(const RtFormat& r, const float rgba[4], const uint32_t bits[4], uint32_t out[4]) {
    const float* c = rgba;
    const uint32_t* u = bits;
    out[0] = out[1] = out[2] = out[3] = 0;
    switch (r.type) {
    case k8:
        for (uint32_t i = 0; i < 4; ++i) out[0] |= static_cast<uint32_t>(clamp01(c[i]) * 255.0f + 0.5f) << (8 * i);
        break;
    case k8I: case k8Ui:
        for (uint32_t i = 0; i < 4; ++i) out[0] |= (u[i] & 0xffu) << (8 * i);
        break;
    case k16F:
        for (uint32_t i = 0; i < 4; ++i) {
            const float v = r.num == kUnorm || r.num == kSrgb ? clamp01(c[i]) : c[i];
            out[i / 2] |= uint32_t{half(v)} << (16 * (i & 1));
        }
        break;
    case k16I: case k16Ui:
        out[0] = (u[0] & 0xffffu) | u[1] << 16, out[1] = (u[2] & 0xffffu) | u[3] << 16;
        break;
    default:
        for (uint32_t i = 0; i < 4; ++i) out[i] = r.type == k32F ? __builtin_bit_cast(uint32_t, c[i]) : u[i];
        break;
    }
}

// Depth buffers: tile buffer depth type and output format of the stores
struct ZsFormat {
    uint8_t depth_type = 0, out = 0;
    bool stencil = false, ok = false;
};
constexpr ZsFormat zs_format(abi::PipeFmt f) {
    using F = abi::PipeFmt;
    switch (f) {
    case F::kZ16Unorm: return {cl::kDepth16, out::kD16, false, true};
    case F::kZ24UnormS8Uint: return {cl::kDepth24, out::kD24S8, true, true};
    case F::kZ32Float: return {cl::kDepth32f, out::kD32F, false, true};
    default: return {};
    }
}

} // namespace fb::v3d
