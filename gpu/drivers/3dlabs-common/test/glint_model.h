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

} // namespace emu::glint
