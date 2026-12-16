// BC6H and BC7 (BPTC) block decoder, one texel at a time
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Bit layouts and tables: Khronos Data Format Specification 1.3, chapter 20 "BPTC Compressed Texture Image Formats".

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace gpu::bptc {

// Subset of texel i: bit i for two subsets, bits 2i+1:2i for three
inline constexpr uint16_t kPart2[64] = {
    0xcccc, 0x8888, 0xeeee, 0xecc8, 0xc880, 0xfeec, 0xfec8, 0xec80, 0xc800, 0xffec, 0xfe80, 0xe800, 0xffe8, 0xff00, 0xfff0, 0xf000,
    0xf710, 0x008e, 0x7100, 0x08ce, 0x008c, 0x7310, 0x3100, 0x8cce, 0x088c, 0x3110, 0x6666, 0x366c, 0x17e8, 0x0ff0, 0x718e, 0x399c,
    0xaaaa, 0xf0f0, 0x5a5a, 0x33cc, 0x3c3c, 0x55aa, 0x9696, 0xa55a, 0x73ce, 0x13c8, 0x324c, 0x3bdc, 0x6996, 0xc33c, 0x9966, 0x0660,
    0x0272, 0x04e4, 0x4e40, 0x2720, 0xc936, 0x936c, 0x39c6, 0x639c, 0x9336, 0x9cc6, 0x817e, 0xe718, 0xccf0, 0x0fcc, 0x7744, 0xee22,
};
inline constexpr uint32_t kPart3[64] = {
    0xaa685050, 0x6a5a5040, 0x5a5a4200, 0x5450a0a8, 0xa5a50000, 0xa0a05050, 0x5555a0a0, 0x5a5a5050,
    0xaa550000, 0xaa555500, 0xaaaa5500, 0x90909090, 0x94949494, 0xa4a4a4a4, 0xa9a59450, 0x2a0a4250,
    0xa5945040, 0x0a425054, 0xa5a5a500, 0x55a0a0a0, 0xa8a85454, 0x6a6a4040, 0xa4a45000, 0x1a1a0500,
    0x0050a4a4, 0xaaa59090, 0x14696914, 0x69691400, 0xa08585a0, 0xaa821414, 0x50a4a450, 0x6a5a0200,
    0xa9a58000, 0x5090a0a8, 0xa8a09050, 0x24242424, 0x00aa5500, 0x24924924, 0x24499224, 0x50a50a50,
    0x500aa550, 0xaaaa4444, 0x66660000, 0xa5a0a5a0, 0x50a050a0, 0x69286928, 0x44aaaa44, 0x66666600,
    0xaa444444, 0x54a854a8, 0x95809580, 0x96969600, 0xa85454a8, 0x80959580, 0xaa141414, 0x96960000,
    0xaaaa1414, 0xa05050a0, 0xa0a5a5a0, 0x96000000, 0x40804080, 0xa9a8a9a8, 0xaaaaaa44, 0x2a4a5254,
};
// Texels whose index lacks its highest bit, a hexadecimal digit per partition: the second of two subsets, the second and
// third of three. In the first subset it is texel 0.
inline constexpr char kAnchors[3][65] = {"fffffffffffffffff282288f28228822ff6828ff28222ff66268ff22fffff22f",
                                         "33ff83ff88666533338f336a588685ff8f356a8ff3f5ffff3f55585a5a8dfc33",
                                         "f883ff38fffffff8f8f3f8f83f6affa8f3faa89a6f8f3668f3ffffffffff3ff8"};
inline constexpr uint8_t kWeights[3][16] = {{0, 21, 43, 64}, {0, 9, 18, 27, 37, 46, 55, 64}, {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64}};

struct Bits {
    uint64_t lo = 0, hi = 0;
    uint32_t pos = 0;

    explicit constexpr Bits(const uint8_t* b) {
        for (uint32_t i = 0; i < 8; ++i) lo |= uint64_t{b[i]} << (8 * i), hi |= uint64_t{b[8 + i]} << (8 * i);
    }
    constexpr uint32_t at(uint32_t p, uint32_t n) const {
        const uint64_t v = p >= 64 ? hi >> (p - 64) : p ? lo >> p | hi << (64 - p) : lo;
        return static_cast<uint32_t>(v) & ((1u << n) - 1);
    }
    constexpr uint32_t get(uint32_t n) { return pos += n, at(pos - n, n); }
};

constexpr uint32_t subset(uint32_t subsets, uint32_t part, uint32_t i) {
    return subsets == 1 ? 0 : subsets == 2 ? kPart2[part] >> i & 1u : kPart3[part] >> (2 * i) & 3u;
}

// Index of texel i in a field of `bits` per texel at pos, where anchors have one less
constexpr uint32_t index(const Bits& b, uint32_t pos, uint32_t bits, uint32_t subsets, uint32_t part, uint32_t i) {
    auto hex = [](char c) { return static_cast<uint32_t>(c <= '9' ? c - '0' : c - 'a' + 10); };
    uint32_t n = bits - (i == 0), skip = i > 0;
    for (uint32_t s = 1; s < subsets; ++s) {
        const uint32_t a = hex(kAnchors[subsets == 2 ? 0 : s][part]);
        skip += i > a, n -= i == a;
    }
    return b.at(pos + bits * i - skip, n);
}

constexpr int32_t mix(int32_t a, int32_t b, uint32_t w) { return (a * static_cast<int32_t>(64 - w) + b * static_cast<int32_t>(w) + 32) >> 6; }

// ---------------------------------------------------------------------------------------------
// BC7

struct Mode7 {
    uint8_t subsets, part, rot, sel, color, alpha, endpoint_p, shared_p, index, index2; // bits, p-bits per endpoint or subset
};
inline constexpr Mode7 kModes7[8] = {{3, 4, 0, 0, 4, 0, 1, 0, 3, 0}, {2, 6, 0, 0, 6, 0, 0, 1, 3, 0}, {3, 6, 0, 0, 5, 0, 0, 0, 2, 0},
                                     {2, 6, 0, 0, 7, 0, 1, 0, 2, 0}, {1, 0, 2, 1, 5, 6, 0, 0, 2, 3}, {1, 0, 2, 0, 7, 8, 0, 0, 2, 2},
                                     {1, 0, 0, 0, 7, 7, 1, 0, 4, 0}, {2, 6, 0, 0, 5, 5, 1, 0, 2, 0}};

// Texel i (row order) of a BC7 block as R, G, B, A; a block without a mode is transparent black
constexpr void decode7(const uint8_t* block, uint32_t i, uint8_t o[4]) {
    o[0] = o[1] = o[2] = o[3] = 0;
    if (!block[0]) return;
    uint32_t mode = 0;
    while (!(block[0] >> mode & 1)) ++mode;
    const Mode7& m = kModes7[mode];
    Bits b(block);
    b.pos = mode + 1;
    const uint32_t part = b.get(m.part), rot = b.get(m.rot), sel = b.get(m.sel), s = subset(m.subsets, part, i);
    const uint32_t p0 = b.pos + 2u * m.subsets * (3u * m.color + m.alpha);
    const uint32_t pbits = m.endpoint_p ? 2u * m.subsets : m.shared_p ? m.subsets : 0u, idx = p0 + pbits;
    uint32_t w[2] = {kWeights[m.index - 2][index(b, idx, m.index, m.subsets, part, i)], 0};
    w[1] = w[0];
    if (m.index2) w[1] = kWeights[m.index2 - 2][index(b, idx + 16u * m.index - 1u, m.index2, 1, 0, i)];
    if (sel) {
        const uint32_t t = w[0];
        w[0] = w[1], w[1] = t;
    }
    for (uint32_t c = 0; c < 4; ++c) {
        const uint32_t n = c < 3 ? m.color : m.alpha;
        uint32_t e[2] = {255, 255};
        for (uint32_t k = 0; k < 2 && n; ++k) {
            uint32_t v = b.at(b.pos + 2u * m.subsets * m.color * c + n * (2u * s + k), n), have = n;
            if (pbits) v = v << 1 | b.at(p0 + (m.endpoint_p ? 2u * s + k : s), 1), ++have;
            v <<= 8u - have;
            e[k] = v | v >> have;
        }
        o[c] = static_cast<uint8_t>(mix(static_cast<int32_t>(e[0]), static_cast<int32_t>(e[1]), w[c == 3]));
    }
    if (rot) {
        const uint8_t t = o[rot - 1];
        o[rot - 1] = o[3], o[3] = t;
    }
}

// ---------------------------------------------------------------------------------------------
// BC6H

// Endpoint bits in block order: component, endpoint (w, x: first subset, y, z: second), highest and lowest bit, from the
// lowest up, or from the highest where the first number is the lower one
struct Mode6 {
    uint8_t id, bits, delta[3]; // endpoint precision, precision of the differences, 0 for plain endpoints
    uint8_t two;                // subsets
    const char* layout;
};
inline constexpr Mode6 kModes6[14] = {
    {0x00, 10, {5, 5, 5}, true, "gy4 by4 bz4 rw9:0 gw9:0 bw9:0 rx4:0 gz4 gy3:0 gx4:0 bz0 gz3:0 bx4:0 bz1 by3:0 ry4:0 bz2 rz4:0 bz3"},
    {0x01, 7, {6, 6, 6}, true, "gy5 gz4 gz5 rw6:0 bz0 bz1 by4 gw6:0 by5 bz2 gy4 bw6:0 bz3 bz5 bz4 rx5:0 gy3:0 gx5:0 gz3:0 bx5:0 by3:0 ry5:0 rz5:0"},
    {0x02, 11, {5, 4, 4}, true, "rw9:0 gw9:0 bw9:0 rx4:0 rw10 gy3:0 gx3:0 gw10 bz0 gz3:0 bx3:0 bw10 bz1 by3:0 ry4:0 bz2 rz4:0 bz3"},
    {0x06, 11, {4, 5, 4}, true, "rw9:0 gw9:0 bw9:0 rx3:0 rw10 gz4 gy3:0 gx4:0 gw10 gz3:0 bx3:0 bw10 bz1 by3:0 ry3:0 bz0 bz2 rz3:0 gy4 bz3"},
    {0x0a, 11, {4, 4, 5}, true, "rw9:0 gw9:0 bw9:0 rx3:0 rw10 by4 gy3:0 gx3:0 gw10 bz0 gz3:0 bx4:0 bw10 by3:0 ry3:0 bz1 bz2 rz3:0 bz4 bz3"},
    {0x0e, 9, {5, 5, 5}, true, "rw8:0 by4 gw8:0 gy4 bw8:0 bz4 rx4:0 gz4 gy3:0 gx4:0 bz0 gz3:0 bx4:0 bz1 by3:0 ry4:0 bz2 rz4:0 bz3"},
    {0x12, 8, {6, 5, 5}, true, "rw7:0 gz4 by4 gw7:0 bz2 gy4 bw7:0 bz3 bz4 rx5:0 gy3:0 gx4:0 bz0 gz3:0 bx4:0 bz1 by3:0 ry5:0 rz5:0"},
    {0x16, 8, {5, 6, 5}, true, "rw7:0 bz0 by4 gw7:0 gy5 gy4 bw7:0 gz5 bz4 rx4:0 gz4 gy3:0 gx5:0 gz3:0 bx4:0 bz1 by3:0 ry4:0 bz2 rz4:0 bz3"},
    {0x1a, 8, {5, 5, 6}, true, "rw7:0 bz1 by4 gw7:0 by5 gy4 bw7:0 bz5 bz4 rx4:0 gz4 gy3:0 gx4:0 bz0 gz3:0 bx5:0 by3:0 ry4:0 bz2 rz4:0 bz3"},
    {0x1e, 6, {0, 0, 0}, true, "rw5:0 gz4 bz0 bz1 by4 gw5:0 gy5 by5 bz2 gy4 bw5:0 gz5 bz3 bz5 bz4 rx5:0 gy3:0 gx5:0 gz3:0 bx5:0 by3:0 ry5:0 rz5:0"},
    {0x03, 10, {0, 0, 0}, false, "rw9:0 gw9:0 bw9:0 rx9:0 gx9:0 bx9:0"},
    {0x07, 11, {9, 9, 9}, false, "rw9:0 gw9:0 bw9:0 rx8:0 rw10 gx8:0 gw10 bx8:0 bw10"},
    {0x0b, 12, {8, 8, 8}, false, "rw9:0 gw9:0 bw9:0 rx7:0 rw10:11 gx7:0 gw10:11 bx7:0 bw10:11"},
    {0x0f, 16, {4, 4, 4}, false, "rw9:0 gw9:0 bw9:0 rx3:0 rw10:15 gx3:0 gw10:15 bx3:0 bw10:15"},
};

constexpr int32_t sign_extend(uint32_t v, uint32_t bits) { return static_cast<int32_t>(v << (32 - bits)) >> (32 - bits); }

// Endpoint of `bits` bits to 16 (unsigned) or 15 bits and sign
constexpr int32_t unquantize(int32_t v, uint32_t bits, bool sgned) {
    if (!sgned) return bits >= 15 || !v ? v : v == (1 << bits) - 1 ? 0xffff : static_cast<int32_t>(((static_cast<uint32_t>(v) << 16) + 0x8000u) >> bits);
    if (bits >= 16 || !v) return v;
    const int32_t m = v < 0 ? -v : v, u = m >= (1 << (bits - 1)) - 1 ? 0x7fff : ((m << 15) + 0x4000) >> (bits - 1);
    return v < 0 ? -u : u;
}

// Texel i (row order) of a BC6H block as half floats R, G, B; reserved modes are black
constexpr void decode6(const uint8_t* block, uint32_t i, bool sgned, uint16_t o[3]) {
    o[0] = o[1] = o[2] = 0;
    Bits b(block);
    const uint32_t id = b.at(0, 2) < 2 ? b.get(2) : b.get(5);
    const Mode6* m = nullptr;
    for (const Mode6& k : kModes6)
        if (k.id == id) m = &k;
    if (!m) return;
    uint32_t e[3][4] = {};
    for (const char* p = m->layout; *p; p += *p == ' ') {
        auto number = [&p] {
            uint32_t v = 0;
            while (*p >= '0' && *p <= '9') v = 10 * v + static_cast<uint32_t>(*p++ - '0');
            return v;
        };
        uint32_t& v = e[p[0] == 'r' ? 0 : p[0] == 'g' ? 1 : 2][p[1] - 'w'];
        p += 2;
        const uint32_t first = number(), last = *p == ':' ? (++p, number()) : first;
        if (first >= last) v |= b.get(first - last + 1) << last;
        else for (uint32_t k = last + 1; k-- > first;) v |= b.get(1) << k;
    }
    const uint32_t subsets = m->two ? 2 : 1, part = b.get(m->two ? 5 : 0), bits = m->two ? 3 : 4;
    const uint32_t s = subset(subsets, part, i), w = kWeights[bits - 2][index(b, b.pos, bits, subsets, part, i)];
    for (uint32_t c = 0; c < 3; ++c) {
        int32_t v[2] = {};
        for (uint32_t k = 0; k < 2; ++k) {
            uint32_t x = e[c][2 * s + k];
            if (m->delta[c] && 2 * s + k) x = e[c][0] + static_cast<uint32_t>(sign_extend(x, m->delta[c]));
            x &= (1u << m->bits) - 1;
            v[k] = unquantize(sgned ? sign_extend(x, m->bits) : static_cast<int32_t>(x), m->bits, sgned);
        }
        const int32_t x = mix(v[0], v[1], w);
        o[c] = static_cast<uint16_t>(!sgned ? x * 31 >> 6 : x < 0 ? 0x8000 | (-x * 31 >> 5) : x * 31 >> 5);
    }
}

} // namespace gpu::bptc
