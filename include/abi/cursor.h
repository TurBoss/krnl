// Portable binary mouse cursor (.cur) format decoder and encoder
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

// Generic freestanding mouse cursor asset decoder & hardware-format encoder.
// Cursor bitmaps live in assets/cursor.cur (mounted at /boot/cursor.cur),
// NOT hardcoded in drivers or kernel headers.

namespace abi::cursor {

constexpr uint32_t kCursorSize = 64u;
constexpr size_t   kAssetHdrBytes = 8u;

enum class Shape : uint8_t {
    kArrow     = 0,
    kIbeam     = 1,
    kCrosshair = 2,
    kWait      = 3,
};

// Binary asset format (assets/cursor.cur):
//   [0..3]  = "KCUR"
//   [4]     = shape count (4)
//   [5]     = glyph width/height (16)
//   [6..7]  = reserved (0)
//   Per shape (4 + size*size bytes):
//     [0]   = hot_x
//     [1]   = hot_y
//     [2..3]= reserved (0)
//     [4..] = size*size bytes (0 = transparent, 1 = outline, 2 = fill)

inline bool valid_asset(const uint8_t* data, size_t len, uint8_t* out_count = nullptr, uint8_t* out_dim = nullptr) {
    if (!data || len < kAssetHdrBytes) return false;
    if (__builtin_memcmp(data, "KCUR", 4) != 0) return false;
    const uint8_t cnt = data[4];
    const uint8_t dim = data[5];
    if (cnt == 0 || dim == 0 || dim > kCursorSize) return false;
    const size_t stride = 4u + static_cast<size_t>(dim) * dim;
    if (len < kAssetHdrBytes + static_cast<size_t>(cnt) * stride) return false;
    if (out_count) *out_count = cnt;
    if (out_dim) *out_dim = dim;
    return true;
}

inline uint8_t sample_asset(const uint8_t* data, size_t len, Shape shape, uint32_t x, uint32_t y) {
    uint8_t cnt = 0, dim = 0;
    if (!valid_asset(data, len, &cnt, &dim)) return 0u;
    const uint8_t idx = static_cast<uint8_t>(shape);
    if (idx >= cnt || x >= dim || y >= dim) return 0u;
    const size_t stride = 4u + static_cast<size_t>(dim) * dim;
    const uint8_t* entry = data + kAssetHdrBytes + static_cast<size_t>(idx) * stride;
    return entry[4u + y * dim + x];
}

inline bool decode_asset_argb64x64(const uint8_t* data, size_t len, Shape shape,
                                   uint32_t* out_argb, uint32_t* out_hot_x, uint32_t* out_hot_y,
                                   uint32_t outline_argb = 0xFF000000u,
                                   uint32_t fill_argb    = 0xFFFFFFFFu) {
    uint8_t cnt = 0, dim = 0;
    if (!out_argb || !valid_asset(data, len, &cnt, &dim)) return false;
    const uint8_t idx = (static_cast<uint8_t>(shape) < cnt) ? static_cast<uint8_t>(shape) : 0u;
    const size_t stride = 4u + static_cast<size_t>(dim) * dim;
    const uint8_t* entry = data + kAssetHdrBytes + static_cast<size_t>(idx) * stride;
    if (out_hot_x) *out_hot_x = entry[0];
    if (out_hot_y) *out_hot_y = entry[1];
    for (uint32_t y = 0; y < kCursorSize; ++y) {
        for (uint32_t x = 0; x < kCursorSize; ++x) {
            uint32_t col = 0x00000000u;
            if (x < dim && y < dim) {
                const uint8_t px = entry[4u + y * dim + x];
                if (px == 1u) col = outline_argb;
                else if (px == 2u) col = fill_argb;
            }
            out_argb[y * kCursorSize + x] = col;
        }
    }
    return true;
}

inline uint8_t classify_argb(uint32_t px) {
    if ((px >> 24) < 128u) return 0u;
    const uint32_t lum = ((px >> 16) & 0xFFu) + ((px >> 8) & 0xFFu) + (px & 0xFFu);
    return (lum >= 384u) ? 2u : 1u;
}

// Encode 64x64 ARGB8888 cursor into 2bpp interleaved planes MSB-first (1024 bytes).
// Used by Matrox MGA1064 RAMDAC XGA 3-color hardware cursor.
inline void encode_2bpp_planes_msb(const uint32_t* argb64x64, uint8_t out[1024]) {
    for (uint32_t y = 0; y < kCursorSize; ++y) {
        uint8_t p0[8]{};
        uint8_t p1[8]{};
        for (uint32_t x = 0; x < kCursorSize; ++x) {
            const uint8_t k = argb64x64 ? classify_argb(argb64x64[y * kCursorSize + x]) : 0u;
            const uint8_t code = (k == 1u) ? 0u : ((k == 2u) ? 1u : 2u);
            const uint8_t bit = static_cast<uint8_t>(1u << (7u - (x & 7u)));
            if (code & 1u) p0[x >> 3] |= bit;
            if (code & 2u) p1[x >> 3] |= bit;
        }
        for (uint32_t b = 0; b < 8u; ++b) {
            out[y * 16u + b]      = p0[b];
            out[y * 16u + 8u + b] = p1[b];
        }
    }
}

// Encode 64x64 ARGB8888 cursor into 2bpp AND/XOR masks (1024 bytes): per row 8 bytes AND (1 = transparent), then
// 8 bytes XOR (1 = colour 1, the fill); the first pixel of a byte in bit 7 (msb) or bit 0
inline void encode_2bpp_and_xor(const uint32_t* argb64x64, uint8_t out[1024], bool msb) {
    for (uint32_t y = 0; y < kCursorSize; ++y) {
        uint8_t and_m[8];
        uint8_t xor_m[8]{};
        for (uint32_t b = 0; b < 8u; ++b) and_m[b] = 0xFFu;
        for (uint32_t x = 0; x < kCursorSize; ++x) {
            const uint8_t k = argb64x64 ? classify_argb(argb64x64[y * kCursorSize + x]) : 0u;
            if (k != 0u) {
                const uint8_t bit = static_cast<uint8_t>(msb ? 0x80u >> (x & 7u) : 1u << (x & 7u));
                and_m[x >> 3] &= static_cast<uint8_t>(~bit);
                if (k == 2u) xor_m[x >> 3] |= bit;
            }
        }
        for (uint32_t b = 0; b < 8u; ++b) {
            out[y * 16u + b]      = and_m[b];
            out[y * 16u + 8u + b] = xor_m[b];
        }
    }
}

// ATI Radeon RV100/R100 CRTC1 hardware cursor
inline void encode_2bpp_and_xor_lsb(const uint32_t* argb64x64, uint8_t out[1024]) { encode_2bpp_and_xor(argb64x64, out, false); }
// ATI Rage 128 hardware cursor (xf86-video-r128: HARDWARE_CURSOR_BIT_ORDER_MSBFIRST)
inline void encode_2bpp_and_xor_msb(const uint32_t* argb64x64, uint8_t out[1024]) { encode_2bpp_and_xor(argb64x64, out, true); }

// Encode 64x64 ARGB8888 cursor into packed 2bpp codes, first pixel in the low bits of a byte (1024 bytes):
// 00 colour 0 (outline), 01 colour 1 (fill), 10 transparent. Used by the ATI Mach64 hardware cursor.
inline void encode_2bpp_packed_lsb(const uint32_t* argb64x64, uint8_t out[1024]) {
    for (uint32_t i = 0; i < kCursorSize * kCursorSize / 4u; ++i) {
        uint8_t b = 0;
        for (uint32_t k = 0; k < 4u; ++k) {
            const uint8_t c = argb64x64 ? classify_argb(argb64x64[i * 4u + k]) : 0u;
            b |= static_cast<uint8_t>((c == 1u ? 0u : c == 2u ? 1u : 2u) << (k * 2u));
        }
        out[i] = b;
    }
}

} // namespace abi::cursor
