// Colours and compressed texels for models of cards in host tests
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdint>

namespace emu {

struct Color {
    double c[4]; // r, g, b, a
};
inline double sat(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
inline Color unpack(uint32_t argb) {
    return {{(argb >> 16 & 255) / 255.0, (argb >> 8 & 255) / 255.0, (argb & 255) / 255.0, (argb >> 24) / 255.0}};
}

// Texel i of a block of DXT1, 3 or 5
inline Color dxt_texel(const uint8_t* block, int dxt, int i) {
    auto load = [](const uint8_t* p) { return p[0] | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 | static_cast<uint32_t>(p[3]) << 24; };
    const uint8_t* color = dxt == 1 ? block : block + 8;
    const uint32_t ends = load(color), a = ends & 0xffff, b = ends >> 16, pick = load(color + 4) >> (2 * i) & 3;
    auto f = [](uint32_t v) { return Color{{(v >> 11) / 31.0, (v >> 5 & 63) / 63.0, (v & 31) / 31.0, 1}}; };
    const Color p = f(a), q = f(b);
    const bool three = dxt == 1 && a <= b;
    Color c = pick == 0 ? p : q;
    if (pick > 1)
        for (int k = 0; k < 3; ++k) c.c[k] = !three ? (pick == 2 ? 2 * p.c[k] + q.c[k] : p.c[k] + 2 * q.c[k]) / 3 : pick == 2 ? (p.c[k] + q.c[k]) / 2 : 0;
    if (three && pick == 3) c.c[3] = 0;
    if (dxt == 3) c.c[3] = (block[i / 2] >> (4 * (i & 1)) & 15) / 15.0;
    if (dxt == 5) {
        const uint64_t v = load(block) | uint64_t{load(block + 4)} << 32;
        const int e0 = block[0], e1 = block[1], s = static_cast<int>(v >> (16 + 3 * i) & 7);
        const double r = s == 0 ? e0 : s == 1 ? e1 : e0 > e1 ? ((8 - s) * e0 + (s - 1) * e1) / 7.0 : s == 6 ? 0 : s == 7 ? 255 : ((6 - s) * e0 + (s - 1) * e1) / 5.0;
        c.c[3] = r / 255;
    }
    return c;
}

} // namespace emu
