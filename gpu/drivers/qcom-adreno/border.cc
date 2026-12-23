// Adreno 7xx border colour table entries
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Entry layout as freedreno's fd6_bcolor_entry: fp32[4] @0, ui16[4] @16, si16[4] @24, fp16[4] @32, rgb565 @40,
// rgb5a1 @42, rgba4 @44, ui8[4] @48, si8[4] @52, rgb10a2 @56, z24 @60, srgb (clamped fp16)[4] @64

#include "drivers/qcom-adreno/border.h"

#include "drivers/qcom-adreno/fmt.h"

namespace fb::adreno::border {

namespace {

void put16(uint8_t* p, uint32_t off, uint16_t v) { p[off] = uint8_t(v), p[off + 1] = uint8_t(v >> 8); }
void put32(uint8_t* p, uint32_t off, uint32_t v) {
    for (uint32_t i = 0; i < 4; ++i) p[off + i] = uint8_t(v >> (8 * i));
}
uint32_t get32(const uint8_t* p, uint32_t off) {
    return p[off] | p[off + 1] << 8 | p[off + 2] << 16 | uint32_t(p[off + 3]) << 24;
}
float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
int64_t clampi(int64_t v, int64_t lo, int64_t hi) { return v < lo ? lo : v > hi ? hi : v; }

// Integer formats: bits per channel and signedness, 0 for float and normalized formats
struct IntInfo {
    uint8_t bits = 0;
    bool sint = false;
    uint8_t alpha_bits = 0;
};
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

} // namespace

uint16_t float_to_half(float f) {
    const uint32_t x = __builtin_bit_cast(uint32_t, f);
    const uint32_t sign = x >> 16 & 0x8000u;
    const uint32_t exp = x >> 23 & 0xff, man = x & 0x7fffffu;
    if (exp == 0xff) return uint16_t(sign | 0x7c00u | (man ? 0x200u : 0));
    const int32_t e = int32_t(exp) - 127 + 15;
    if (e >= 0x1f) return uint16_t(sign | 0x7c00u);
    if (e <= 0) {
        if (e < -10) return uint16_t(sign);
        // Subnormal: shift the mantissa with its implicit one, round to nearest even
        const uint32_t m = man | 0x800000u;
        const uint32_t shift = uint32_t(14 - e);
        uint32_t h = m >> shift;
        const uint32_t rem = m & ((1u << shift) - 1), half = 1u << (shift - 1);
        if (rem > half || (rem == half && (h & 1))) ++h;
        return uint16_t(sign | h);
    }
    uint32_t h = uint32_t(e) << 10 | man >> 13;
    const uint32_t rem = man & 0x1fffu;
    if (rem > 0x1000u || (rem == 0x1000u && (h & 1))) ++h; // may carry into the exponent, also to infinity
    return uint16_t(sign | h);
}

bool entry(uint8_t out[kEntryBytes], abi::PipeFmt format, const uint32_t color[4]) {
    const fmt::Info fi = fmt::info(format);
    if (!fi.cpp) return false;
    for (uint32_t i = 0; i < kEntryBytes; ++i) out[i] = 0;
    const IntInfo ii = int_info(format);
    // The stencil view samples X of an XYZW 8 bit format: its value goes there
    const bool stencil = format == abi::PipeFmt::kS8Uint;
    for (uint32_t j = 0; j < 4; ++j) {
        const uint32_t c = stencil ? (j ? 4u : 0u) : uint32_t(fi.swiz[j]);
        if (c >= 4) continue;
        if (ii.bits) {
            const uint8_t bits = c == 3 ? ii.alpha_bits : ii.bits;
            int64_t v;
            if (bits >= 32) v = 0;
            else if (ii.sint) v = clampi(int32_t(color[j]), -(int64_t(1) << (bits - 1)), (int64_t(1) << (bits - 1)) - 1);
            else v = clampi(color[j], 0, (int64_t(1) << bits) - 1);
            put32(out, 4 * c, color[j]);
            put16(out, 32 + 2 * c, uint16_t(v));
            continue;
        }
        const float f = __builtin_bit_cast(float, color[j]);
        const float u = clampf(f, 0, 1), s = clampf(f, -1, 1);
        put32(out, 4 * c, color[j]);
        put16(out, 16 + 2 * c, uint16_t(u * 0xffff + 0.5f));
        put16(out, 24 + 2 * c, uint16_t(int16_t(s * 0x7fff + (s < 0 ? -0.5f : 0.5f))));
        put16(out, 32 + 2 * c, float_to_half(f));
        put16(out, 64 + 2 * c, float_to_half(u));
        out[48 + c] = uint8_t(u * 0xff + 0.5f);
        out[52 + c] = uint8_t(int8_t(s * 0x7f + (s < 0 ? -0.5f : 0.5f)));
        const uint16_t rgb565 = out[40] | out[41] << 8, rgb5a1 = out[42] | out[43] << 8, rgba4 = out[44] | out[45] << 8;
        const uint32_t rgb10a2 = get32(out, 56);
        if (c < 3) put16(out, 40, uint16_t(rgb565 | (c == 1 ? uint32_t(u * 0x3f + 0.5f) << 5 : uint32_t(u * 0x1f + 0.5f) << (c ? 11 : 0))));
        put16(out, 42, uint16_t(rgb5a1 | (c == 3 ? (u > 0.5f ? 0x8000u : 0) : uint32_t(u * 0x1f + 0.5f) << (5 * c))));
        put16(out, 44, uint16_t(rgba4 | uint32_t(u * 0xf + 0.5f) << (4 * c)));
        put32(out, 56, rgb10a2 | (c == 3 ? uint32_t(u * 3 + 0.5f) << 30 : uint32_t(u * 0x3ff + 0.5f) << (10 * c)));
        if (c == 0) put32(out, 60, uint32_t(double(u) * 0xffffff + 0.5));
    }
    return true;
}

} // namespace fb::adreno::border
