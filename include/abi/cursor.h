#pragma once

#include <stddef.h>
#include <stdint.h>

// Generic freestanding mouse cursor glyph & pixel-format library.
// Shared across GPU hardware cursor drivers (Matrox MGA, VirtIO-GPU, ATI Radeon)
// and user-space graphical clients (wm-srv, fbterm, GL/Vulkan apps).

namespace abi::cursor {

constexpr uint32_t kCursorSize = 64u;
constexpr uint32_t kGlyphSize  = 16u;

enum class Shape : uint8_t {
    kArrow     = 0,
    kIbeam     = 1,
    kCrosshair = 2,
    kWait      = 3,
};

// 16x16 cursor bitmaps: '.' = transparent, '1' = outline (black), '2' = fill (white)
inline constexpr const char* kArrow16[kGlyphSize] = {
    "1...............",
    "11..............",
    "121.............",
    "1221............",
    "12221...........",
    "122221..........",
    "1222221.........",
    "12222221........",
    "122222221.......",
    "1222222221......",
    "12222211111.....",
    "1221221.........",
    "121.1221........",
    "11..1221........",
    "1....1221.......",
    ".....111........",
};

inline constexpr const char* kIbeam16[kGlyphSize] = {
    "....111.111.....",
    "....1211121.....",
    ".....11211......",
    "......121.......",
    "......121.......",
    "......121.......",
    "......121.......",
    "......121.......",
    "......121.......",
    "......121.......",
    "......121.......",
    "......121.......",
    "......121.......",
    ".....11211......",
    "....1211121.....",
    "....111.111.....",
};

inline constexpr const char* kCrosshair16[kGlyphSize] = {
    "......111.......",
    "......121.......",
    "......121.......",
    "......121.......",
    "......121.......",
    "......121.......",
    "111111121111111.",
    "122222222222221.",
    "111111121111111.",
    "......121.......",
    "......121.......",
    "......121.......",
    "......121.......",
    "......121.......",
    "......121.......",
    "......111.......",
};

inline constexpr const char* kWait16[kGlyphSize] = {
    "..11111111111...",
    "..12222222221...",
    "..11111111111...",
    "...122222221....",
    "...121111121....",
    "....1211121.....",
    ".....12121......",
    "......121.......",
    "......121.......",
    ".....12121......",
    "....1221221.....",
    "...122212221....",
    "...121111121....",
    "..11111111111...",
    "..12222222221...",
    "..11111111111...",
};

inline void default_hotspot(Shape shape, uint32_t* out_x, uint32_t* out_y) {
    if (shape == Shape::kArrow) {
        if (out_x) *out_x = 0u;
        if (out_y) *out_y = 0u;
    } else {
        if (out_x) *out_x = 7u;
        if (out_y) *out_y = 7u;
    }
}

// Returns 0 = transparent, 1 = outline (black), 2 = fill (white).
inline uint8_t sample_shape(Shape shape, uint32_t x, uint32_t y) {
    if (x >= kGlyphSize || y >= kGlyphSize) return 0u;
    const char* const* bmp = (shape == Shape::kIbeam)     ? kIbeam16
                           : (shape == Shape::kCrosshair) ? kCrosshair16
                           : (shape == Shape::kWait)      ? kWait16
                                                          : kArrow16;
    const char c = bmp[y][x];
    if (c == '1') return 1u;
    if (c == '2') return 2u;
    return 0u;
}

// Classify a pixel from an optional 64x64 ARGB8888 source (or fallback Shape):
// returns 0 = transparent, 1 = dark/outline, 2 = light/fill.
inline uint8_t classify_pixel(const uint32_t* argb64x64, Shape fallback, uint32_t x, uint32_t y) {
    if (argb64x64 != nullptr) {
        const uint32_t px = argb64x64[y * kCursorSize + x];
        if ((px >> 24) < 128u) return 0u;
        const uint32_t lum = ((px >> 16) & 0xFFu) + ((px >> 8) & 0xFFu) + (px & 0xFFu);
        return (lum >= 384u) ? 2u : 1u;
    }
    return sample_shape(fallback, x, y);
}

// Render a built-in Shape into a 64x64 ARGB8888 buffer (host byte order).
inline void render_argb64x64(Shape shape, uint32_t* out_argb,
                             uint32_t outline_argb = 0xFF000000u,
                             uint32_t fill_argb    = 0xFFFFFFFFu) {
    if (!out_argb) return;
    for (uint32_t y = 0; y < kCursorSize; ++y) {
        for (uint32_t x = 0; x < kCursorSize; ++x) {
            const uint8_t s = sample_shape(shape, x, y);
            out_argb[y * kCursorSize + x] = (s == 1u) ? outline_argb
                                          : (s == 2u) ? fill_argb : 0x00000000u;
        }
    }
}

// Encode 64x64 cursor into 2bpp interleaved planes MSB-first (1024 bytes):
// Per row (16B): bytes 0..7 = plane 0 (LSB), bytes 8..15 = plane 1 (MSB).
// Codes: 00 = outline (color0), 01 = fill (color1), 10 = transparent.
// Used by Matrox MGA1064 RAMDAC XGA 3-color hardware cursor.
inline void encode_2bpp_planes_msb(const uint32_t* argb64x64, Shape fallback, uint8_t out[1024]) {
    for (uint32_t y = 0; y < kCursorSize; ++y) {
        uint8_t p0[8]{};
        uint8_t p1[8]{};
        for (uint32_t x = 0; x < kCursorSize; ++x) {
            const uint8_t k = classify_pixel(argb64x64, fallback, x, y);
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

// Encode 64x64 cursor into 2bpp AND/XOR masks LSB-first (1024 bytes):
// Per row (16B): bytes 0..7 = AND mask, bytes 8..15 = XOR color.
// AND=1,XOR=0 -> transparent; AND=0,XOR=0 -> color0 (outline); AND=0,XOR=1 -> color1 (fill).
// Used by ATI Radeon RV100/R100 CRTC1 hardware cursor.
inline void encode_2bpp_and_xor_lsb(const uint32_t* argb64x64, Shape fallback, uint8_t out[1024]) {
    for (uint32_t y = 0; y < kCursorSize; ++y) {
        uint8_t and_m[8];
        uint8_t xor_m[8]{};
        for (uint32_t b = 0; b < 8u; ++b) and_m[b] = 0xFFu;
        for (uint32_t x = 0; x < kCursorSize; ++x) {
            const uint8_t k = classify_pixel(argb64x64, fallback, x, y);
            if (k != 0u) {
                const uint8_t bit = static_cast<uint8_t>(1u << (x & 7u));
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

} // namespace abi::cursor
