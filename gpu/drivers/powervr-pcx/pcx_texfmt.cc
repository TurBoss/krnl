// PowerVR PCX2 twiddled texture maps (Source/txmops.c, Source/texapi.c layouts)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/powervr-pcx/pcx_texfmt.h"

#include "core/shader/fmath.h"

namespace fb::pcx {

namespace {

// kSpread[x]: the bits of x at the even positions
struct Spread {
    uint16_t v[256];
    constexpr Spread() : v{} {
        for (uint32_t x = 0; x < 256; ++x)
            for (uint32_t i = 0; i < 8; ++i) v[x] = static_cast<uint16_t>(v[x] | ((x >> i) & 1u) << (2 * i));
    }
};
constexpr Spread kSpread;

// Map coordinate to image coordinate for one direction; -1 border, below: GL_CLAMP half way of edge texel -2 - x
int place(uint32_t mode, uint32_t X, uint32_t w, uint32_t n) {
    switch (mode) {
    case kPlaceMirror: {
        const uint32_t x = X % (2 * w);
        return x < w ? static_cast<int>(x) : static_cast<int>(2 * w - 1 - x);
    }
    case kPlaceEdge:
        if (X < w) return static_cast<int>(X);
        return X < w + (n - w) / 2 ? static_cast<int>(w) - 1 : 0;
    case kPlaceBorder: return X < w ? static_cast<int>(X) : -1;
    case kPlaceEdgeHalf:
        if (X < w) return static_cast<int>(X);
        return X < w + (n - w) / 2 ? -2 - static_cast<int>(w - 1) : -2;
    default: return static_cast<int>(X % w);
    }
}

void modify(uint8_t c[4], TexMod mod, uint8_t ref) {
    uint32_t m = c[0] > c[1] ? c[0] : c[1];
    m = m > c[2] ? m : c[2];
    switch (mod) {
    case kModAdd:
    case kModAddAlpha:
        if (m)
            for (uint32_t i = 0; i < 3; ++i) c[i] = static_cast<uint8_t>((c[i] * 255 + m / 2) / m);
        c[3] = static_cast<uint8_t>(mod == kModAdd ? m : (m * c[3] + 127) / 255);
        break;
    case kModModulate:
        c[3] = static_cast<uint8_t>(255 - ((c[0] * 77 + c[1] * 150 + c[2] * 29) >> 8));
        c[0] = c[1] = c[2] = 0;
        break;
    case kModModulateInv:
        c[3] = static_cast<uint8_t>((c[0] * 77 + c[1] * 150 + c[2] * 29) >> 8);
        c[0] = c[1] = c[2] = 0;
        break;
    case kModUnpremul:
        if (c[3])
            for (uint32_t i = 0; i < 3; ++i) {
                const uint32_t v = (c[i] * 255 + c[3] / 2) / c[3];
                c[i] = static_cast<uint8_t>(v > 255 ? 255 : v);
            }
        break;
    case kModAtest:
        if (c[3] < ref) c[3] = 0;
        break;
    case kModAtestOpaque: c[3] = c[3] < ref ? 0 : 255; break;
    default: break;
    }
}

uint16_t texel(const uint8_t* c, TexFmt fmt) {
    switch (fmt) {
    case kTf4444: return static_cast<uint16_t>((15 - (c[3] >> 4)) << 12 | (c[0] >> 4) << 8 | (c[1] >> 4) << 4 | c[2] >> 4);
    case kTf444: return static_cast<uint16_t>((c[0] >> 4) << 8 | (c[1] >> 4) << 4 | c[2] >> 4);
    case kTf1555: return static_cast<uint16_t>((c[3] < 128 ? 0x8000 : 0) | (c[0] >> 3) << 10 | (c[1] >> 3) << 5 | c[2] >> 3);
    case kTf332: return static_cast<uint16_t>((c[0] & 0xe0) | ((c[1] >> 3) & 0x1c) | c[2] >> 6);
    default: return static_cast<uint16_t>((c[0] >> 3) << 10 | (c[1] >> 3) << 5 | c[2] >> 3);
    }
}

} // namespace

void tex_layout(TexLayout& l, uint32_t log2, bool mipmap, TexFmt fmt) {
    const uint32_t n2 = 1u << (2 * log2);
    l = {};
    l.log2 = log2, l.fmt = fmt, l.mipmap = mipmap && fmt != kTf332;
    if (!l.mipmap) {
        l.span = fmt == kTf332 ? n2 / 2 : n2;
        return;
    }
    for (uint32_t i = 0; i <= log2; ++i) l.level_off[i] = kMipAlignU16 + kMapOffset[i], l.level_bank[i] = i & 1;
    l.span = kMipAlignU16 + kMapOffset[log2] + n2;
}

uint32_t tex_control(const TexLayout& l, uint32_t base_u16) {
    uint32_t w = (l.log2 - kMinTexLog2) << kTexSizeShift;
    if (l.fmt != kTf332) w |= kTex16Bit;
    if (l.fmt == kTf4444 || l.fmt == kTf444) w |= kTex4444;
    if (l.mipmap) w |= kTexMipmapped, base_u16 += kMipAlignU16;
    return w | (base_u16 & kTexAddrMask);
}

// Twid(): x in the odd bits, y in the even bits
uint32_t twiddle(uint32_t x, uint32_t y) { return uint32_t{kSpread.v[x & 0xff]} << 1 | kSpread.v[y & 0xff]; }

void tex_build_level(const TexPlace& pl, const uint8_t* rgba, uint32_t stride, TexFmt fmt, TexMod mod, uint8_t ref, uint16_t* out) {
    const uint32_t n = pl.n;
    uint8_t bc[4];
    __builtin_memcpy(bc, &pl.border, 4);
    if (fmt == kTf332) __builtin_memset(out, 0, size_t{n} * n);
    for (uint32_t Y = 0; Y < n; ++Y) {
        const int y = place(pl.place_t, Y, pl.h, n);
        for (uint32_t X = 0; X < n; ++X) {
            const int x = place(pl.place_s, X, pl.w, n);
            uint8_t c[4];
            if (x == -1 || y == -1) {
                __builtin_memcpy(c, bc, 4);
            } else if (x < -1 || y < -1) { // GL_CLAMP pad: the clamped edge texel half way to the border
                const int ex = x < -1 ? -2 - x : x, ey = y < -1 ? -2 - y : y;
                const uint8_t* e = rgba + size_t(ey) * stride + 4 * size_t(ex);
                for (uint32_t k = 0; k < 4; ++k) c[k] = static_cast<uint8_t>((e[k] + bc[k] + 1) >> 1);
            } else {
                __builtin_memcpy(c, rgba + size_t(y) * stride + 4 * size_t(x), 4);
            }
            modify(c, mod, ref);
            if (fmt == kTf332) {
                uint16_t& w = out[twiddle(X >> 1, Y)];
                w = static_cast<uint16_t>(w | ((X & 1) ? texel(c, fmt) : texel(c, fmt) << 8));
            } else {
                out[twiddle(X, Y)] = texel(c, fmt);
            }
        }
    }
}

void tex_build_block(const uint8_t* rgba, uint32_t stride, uint32_t b, TexFmt fmt, TexMod mod, uint8_t ref, bool white, uint16_t* out) {
    for (uint32_t y = 0; y < b; ++y)
        for (uint32_t x = 0; x < b; ++x) {
            uint8_t c[4];
            __builtin_memcpy(c, rgba + size_t{y} * stride + 4 * x, 4);
            if (white) c[0] = c[1] = c[2] = 255;
            modify(c, mod, ref);
            out[twiddle(x, y)] = texel(c, fmt);
        }
}

void tex_pack_dwords(const uint16_t* words, uint32_t count, volatile uint32_t* dst) {
    for (uint32_t i = 0; i + 1 < count; i += 2) dst[i >> 1] = abi::cpu_to_le32(uint32_t{words[i]} << 16 | words[i + 1]);
    if (count & 1) dst[count >> 1] = abi::cpu_to_le32(uint32_t{words[count - 1]} << 16);
}

void tex_box(const uint8_t* src, uint32_t w, uint32_t h, uint32_t stride, uint8_t* dst) {
    const uint32_t dw = w > 1 ? w / 2 : 1, dh = h > 1 ? h / 2 : 1, sx = w > 1, sy = h > 1;
    for (uint32_t y = 0; y < dh; ++y) {
        const uint8_t* r0 = src + size_t{y << sy} * stride;
        const uint8_t* r1 = r0 + (sy ? stride : 0);
        for (uint32_t x = 0; x < dw; ++x) {
            const uint32_t a = (x << sx) * 4, b = a + (sx ? 4 : 0);
            for (uint32_t i = 0; i < 4; ++i)
                dst[(y * dw + x) * 4 + i] = static_cast<uint8_t>((r0[a + i] + r0[b + i] + r1[a + i] + r1[b + i] + 2) >> 2);
        }
    }
}

void tex_resample(const uint8_t* src, uint32_t w, uint32_t h, uint32_t stride, uint8_t* dst, uint32_t dw, uint32_t dh) {
    namespace fm = gpu::fmath;
    for (uint32_t y = 0; y < dh; ++y) {
        const float fy = fm::max((static_cast<float>(y) + 0.5f) * static_cast<float>(h) / static_cast<float>(dh) - 0.5f, 0.0f);
        const uint32_t y0 = static_cast<uint32_t>(fy), y1 = y0 + 1 < h ? y0 + 1 : y0;
        const uint32_t wy = static_cast<uint32_t>((fy - static_cast<float>(y0)) * 256.0f);
        for (uint32_t x = 0; x < dw; ++x) {
            const float fx = fm::max((static_cast<float>(x) + 0.5f) * static_cast<float>(w) / static_cast<float>(dw) - 0.5f, 0.0f);
            const uint32_t x0 = static_cast<uint32_t>(fx), x1 = x0 + 1 < w ? x0 + 1 : x0;
            const uint32_t wx = static_cast<uint32_t>((fx - static_cast<float>(x0)) * 256.0f);
            const uint8_t* a = src + size_t{y0} * stride + 4 * x0;
            const uint8_t* b = src + size_t{y0} * stride + 4 * x1;
            const uint8_t* c = src + size_t{y1} * stride + 4 * x0;
            const uint8_t* d = src + size_t{y1} * stride + 4 * x1;
            for (uint32_t i = 0; i < 4; ++i) {
                const uint32_t t = a[i] * (256 - wx) + b[i] * wx, u = c[i] * (256 - wx) + d[i] * wx;
                dst[(size_t{y} * dw + x) * 4 + i] = static_cast<uint8_t>((t * (256 - wy) + u * wy + 32768) >> 16);
            }
        }
    }
}

} // namespace fb::pcx
