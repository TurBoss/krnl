// Pieces of the GLINT family card models shared by the Permedia and the Gamma + MX host tests: the command stream,
// Delta unit vertices and triangle rasterization, logic operations and comparisons
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <algorithm>
#include <cmath>
#include <cstring>

namespace emu::glint {

namespace G = fb::glint;

// Commands of a DMA batch or FIFO stream: hold, increment and indexed; exec(tag, data), fail(message, a, b)
template <class Exec, class Fail> bool run_stream(const uint8_t* p, uint32_t n, Exec&& exec, Fail&& fail) {
    auto word = [p](uint32_t i) {
        uint32_t v;
        memcpy(&v, p + i * 4, 4);
        return abi::le32_to_cpu(v);
    };
    for (uint32_t i = 0; i < n;) {
        const uint32_t c = word(i++), t = G::cmd_tag(c);
        if (G::cmd_mode(c) == 2) {
            for (uint32_t m = G::cmd_count(c), k = 0; m; m >>= 1, ++k)
                if (m & 1) {
                    if (i >= n) return fail("indexed command past the batch end", 0, 0), false;
                    exec((t & ~15u) | k, word(i++));
                }
            continue;
        }
        if (G::cmd_mode(c) == 3) return fail("command mode 3: %x", c, 0), false;
        const uint32_t count = G::cmd_count(c) + 1, step = G::cmd_mode(c) == 1;
        if (i + count > n) return fail("command %x past the batch end", c, 0), false;
        for (uint32_t k = 0; k < count; ++k) exec(t + k * step, word(i++));
    }
    return true;
}

// GL logic operation op on source and destination bits (GLINT LogicalOpMode codes are in GL order)
inline uint32_t rop(uint32_t op, uint32_t s, uint32_t d) {
    static const uint8_t kTable[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15}; // bit 2 s + d
    uint32_t r = 0;
    for (uint32_t k = 0; k < 4; ++k)
        if (kTable[op & 15] >> k & 1) r |= (k & 2 ? s : ~s) & (k & 1 ? d : ~d);
    return r;
}

// GL comparison order: a passes against reference b
inline bool compare(uint32_t func, uint32_t a, uint32_t b) {
    switch (func & 7) {
    case 0: return false;
    case 1: return a < b;
    case 2: return a == b;
    case 3: return a <= b;
    case 4: return a > b;
    case 5: return a != b;
    case 6: return a >= b;
    default: return true;
    }
}

// A Delta unit vertex: position, colour, fog and s, t, q of each texture unit
struct Vtx {
    double x, y, z, c[4], f, s[2][3];
};
// Vertex store at `store` of a tag file; the second unit's S, T, Q s1_below tags below it (Permedia 3)
template <class Tags> Vtx vertex(const Tags& f, uint32_t store, uint32_t s1_below) {
    Vtx v{};
    for (int k = 0; k < 4; ++k) v.c[k] = f(store + G::kVsR + k);
    v.f = f(store + G::kVsR + 4), v.x = f(store + G::kVsR + 5), v.y = f(store + G::kVsR + 6), v.z = f(store + G::kVsR + 7);
    for (int k = 0; k < 3; ++k) v.s[0][k] = f(store + G::kVsS + k), v.s[1][k] = s1_below ? f(store - s1_below + G::kVsS + k) : 0;
    return v;
}

// Pixels of a triangle inside [x0, x1) x [y0, y1) by their centres with the top-left rule; frag(x, y, interpolated
// vertex with s, t divided by q and scaled by tex_w / tex_h of the unit, lambda per unit)
template <class Frag>
void rasterize(const Vtx* v, int x0, int y0, int x1, int y1, uint32_t nunits, const double* tex_w, const double* tex_h, Frag&& frag) {
    auto edge = [](const Vtx& a, const Vtx& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
    const double area = edge(v[0], v[1], v[2].x, v[2].y);
    if (area == 0) return;
    x0 = std::max(x0, static_cast<int>(std::floor(std::min({v[0].x, v[1].x, v[2].x}))));
    y0 = std::max(y0, static_cast<int>(std::floor(std::min({v[0].y, v[1].y, v[2].y}))));
    x1 = std::min(x1, static_cast<int>(std::ceil(std::max({v[0].x, v[1].x, v[2].x}))) + 1);
    y1 = std::min(y1, static_cast<int>(std::ceil(std::max({v[0].y, v[1].y, v[2].y}))) + 1);
    auto at = [&](double x, double y) {
        double w[3];
        for (int i = 0; i < 3; ++i) w[i] = edge(v[(i + 1) % 3], v[(i + 2) % 3], x, y) / area;
        Vtx p{};
        p.x = x, p.y = y;
        for (int i = 0; i < 3; ++i) {
            p.z += w[i] * v[i].z, p.f += w[i] * v[i].f;
            for (int k = 0; k < 4; ++k) p.c[k] += w[i] * v[i].c[k];
            for (int u = 0; u < 2; ++u)
                for (int k = 0; k < 3; ++k) p.s[u][k] += w[i] * v[i].s[u][k];
        }
        for (uint32_t u = 0; u < nunits; ++u) {
            const double q = p.s[u][2];
            p.s[u][0] = q != 0 ? p.s[u][0] / q * tex_w[u] : 0, p.s[u][1] = q != 0 ? p.s[u][1] / q * tex_h[u] : 0;
        }
        return p;
    };
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            const double cx = x + 0.5, cy = y + 0.5;
            bool in = true;
            for (int i = 0; i < 3 && in; ++i) {
                const Vtx &a = v[(i + 1) % 3], &b = v[(i + 2) % 3];
                const double w = edge(a, b, cx, cy) / area;
                const double ex = (b.x - a.x) * (area > 0 ? 1 : -1), ey = (b.y - a.y) * (area > 0 ? 1 : -1);
                in = w > 0 || (w == 0 && (ey < 0 || (ey == 0 && ex > 0)));
            }
            if (!in) continue;
            const Vtx p = at(cx, cy);
            double lambda[2] = {0, 0};
            for (uint32_t u = 0; u < nunits; ++u) {
                // one level of detail for 2x2 pixels from their first row and column, as the software pipe has it: the
                // card's per pixel formula is not known
                const double qx = (x & ~1) + 0.5, qy = (y & ~1) + 0.5;
                const Vtx p0 = at(qx, qy), px = at(qx + 1, qy), py = at(qx, qy + 1);
                const double dx = std::hypot(px.s[u][0] - p0.s[u][0], px.s[u][1] - p0.s[u][1]);
                const double dy = std::hypot(py.s[u][0] - p0.s[u][0], py.s[u][1] - p0.s[u][1]);
                lambda[u] = std::log2(std::max(std::max(dx, dy), 1e-12));
            }
            frag(x, y, p, lambda);
        }
}

// The trapezoid DDA of the GLINT 300SX / 500TX rasterizer (500TX PRM 5.3, appendix F): scanlines from StartY by dY,
// fragments from the integer part of the dominant edge to that of the subordinate one without the right one, the edges
// advanced per scanline; colour (9.15), depth (32.16) and fog (10.22) walk the dominant edge by dPdyDom and are taken
// at the fragment centre (subpixel correction), the exact rounding of the card is not known
struct TrapDda {
    int64_t xdom = 0, dxdom = 0, xsub = 0, dxsub = 0, y = 0, dy = 0, bias = 0;
    int64_t p[6] = {}, dpdx[6] = {}, dpdy[6] = {}; // R, G, B, A, Z, F
    static int64_t s32(uint32_t v) { return static_cast<int32_t>(v); }
    static int64_t s24(uint32_t v) { return static_cast<int32_t>(v << 8) >> 8; }
    static int64_t z48(uint32_t u, uint32_t l) { return static_cast<int64_t>(static_cast<uint64_t>(u) << 32 | static_cast<uint64_t>(l)) >> 16; }
    // Render: tag(t) reads the tag file
    template <class Tags> void load(const Tags& tag, uint32_t bias_add) {
        bias = bias_add;
        xdom = s32(tag(G::kStartXDom)) + bias, dxdom = s32(tag(G::kdXDom)), xsub = s32(tag(G::kStartXSub)) + bias;
        dxsub = s32(tag(G::kdXSub)), y = s32(tag(G::kStartY)) + bias, dy = s32(tag(G::kdY));
        for (uint32_t i = 0; i < 4; ++i)
            p[i] = s24(tag(0x0f0 + 3 * i)), dpdx[i] = s24(tag(0x0f1 + 3 * i)), dpdy[i] = s24(tag(0x0f2 + 3 * i));
        p[4] = z48(tag(0x137), tag(0x136)), dpdx[4] = z48(tag(0x139), tag(0x138)), dpdy[4] = z48(tag(0x13b), tag(0x13a));
        p[5] = s32(tag(0x0d4)), dpdx[5] = s32(tag(0x0d5)), dpdy[5] = s32(tag(0x0d6));
    }
    // ContinueNewSub
    template <class Tags> void new_sub(const Tags& tag) { xsub = s32(tag(G::kStartXSub)) + bias, dxsub = s32(tag(G::kdXSub)); }
    // count scanlines; frag(x, y, v) with v[i] in the fixed point format of parameter i
    template <class Frag> void run(uint32_t count, Frag&& frag) {
        for (uint32_t n = 0; n < count; ++n) {
            const int64_t lo = std::min(xdom, xsub) >> 16, hi = std::max(xdom, xsub) >> 16, edge = xdom - bias, row = y >> 16;
            for (int64_t x = lo; x < hi; ++x) {
                int64_t v[6];
                const int64_t dx = x * 65536 + 0x8000 - edge; // 16.16 from the dominant edge to the fragment centre
                for (int i = 0; i < 6; ++i) v[i] = p[i] + static_cast<int64_t>(static_cast<__int128>(dx) * dpdx[i] >> 16);
                frag(static_cast<int>(x), static_cast<int>(row), v);
            }
            xdom += dxdom, xsub += dxsub, y += dy;
            for (int i = 0; i < 6; ++i) p[i] += dpdy[i];
        }
    }
};

} // namespace emu::glint
