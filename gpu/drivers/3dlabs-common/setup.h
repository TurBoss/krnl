// Host triangle setup for the GLINT 300SX / 500TX rasterizer without a Delta: a triangle as a lower and an upper
// trapezoid from the dominant edge, start values moved to the first scanline centre, the rasterizer adding nearly a
// half to the start coordinates and correcting in X (GLINT 500TX PRM appendix F, register formats of appendix A).
// Colour, depth and fog; no texture coordinates. Never tried on hardware.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/3dlabs-common/glint.h"

namespace fb::glint {

// Parameter DDA tags (500TX PRM appendix A)
enum SetupTag : uint32_t {
    kFStart = 0x0d4, kdFdx = 0x0d5, kdFdyDom = 0x0d6, kRStart = 0x0f0, kZStartL = 0x136, kZStartU = 0x137,
};
constexpr uint32_t kRmBiasNearlyHalf = 2u << 4; // RasterizerMode BiasCoordinates: 0x7fff onto the start coordinates
constexpr uint32_t kSetupBias = 0x7fff;
constexpr uint32_t kSetupFracCoord = 16, kSetupFracColor = 15, kSetupFracDepth = 16, kSetupFracFog = 22;

// A vertex in window coordinates, colour, depth and fog coefficient in 0..1 (the Delta's float vertex words)
struct SetupVtx {
    float x, y, z, c[4], f;
};

// Register values of one triangle: rasterizer, colour (R, G, B, A of 9.15), depth (32.16 as U, L) and fog (10.22)
// as start, X derivative, dominant edge derivative
struct TriSetup {
    uint32_t xdom, dxdom, xsub, dxsub, y, count; // lower trapezoid
    uint32_t xsub2, dxsub2, count2;              // upper trapezoid, ContinueNewSub
    uint32_t c[4][3], zu[3], zl[3], f[3];
};

// Nearest value of frac fraction bits, saturated to bits wide: appendix F's FloatToCoordinate and FloatToColor
// truncate, which walks the edges and parameters away in one direction over long triangles
inline int64_t setup_fixed(double v, uint32_t frac, uint32_t bits) {
    const double s = v * static_cast<double>(1ull << frac) + 0.5, lim = static_cast<double>((1ull << (bits - 1)) - 1);
    if (!(s == s)) return 0;
    return s >= lim ? static_cast<int64_t>(lim) : s <= -lim - 1 ? -static_cast<int64_t>(lim) - 1 : static_cast<int64_t>(__builtin_floor(s));
}
inline uint32_t setup_word(double v, uint32_t frac, uint32_t bits) { return static_cast<uint32_t>(setup_fixed(v, frac, bits)); }
// 32.16 depth: U the integer part, L the fraction in bits 16-31 (FloatToDepth)
inline void setup_depth(double v, uint32_t& u, uint32_t& l) {
    const int64_t q = setup_fixed(v, kSetupFracDepth, 48);
    u = static_cast<uint32_t>(q >> 16), l = static_cast<uint32_t>((q & 0xffff) << 16);
}
// First scanline at or below a y: y + nearly a half, integer part
inline int32_t setup_row(float y) { return static_cast<int32_t>((setup_fixed(y, kSetupFracCoord, 32) + kSetupBias) >> 16); }

// RenderTriangle of appendix F (pp.307-311) with fog, depth scaled to zmax; false for a triangle without area
inline bool setup_triangle(const SetupVtx* v, double zmax, TriSetup& s) {
    const SetupVtx *a = &v[0], *b = &v[1], *c = &v[2];
    if (a->y > b->y) { const SetupVtx* t = a; a = b, b = t; }
    if (b->y > c->y) { const SetupVtx* t = b; b = c, c = t; }
    if (a->y > b->y) { const SetupVtx* t = a; a = b, b = t; }
    const double dxAC = a->x - c->x, dxBC = b->x - c->x, dyAC = a->y - c->y, dyBC = b->y - c->y;
    const double area = dxAC * dyBC - dxBC * dyAC;
    if (area == 0.0 || dyAC == 0.0) return false;
    const double dxAB = a->x - b->x, dyAB = a->y - b->y, inv_ac = 1.0 / dyAC;
    // signed area: appendix F (p.308) makes it positive, which turns d/dx around for one of the two windings
    const double t1 = dyAC / area, t2 = dyBC / area;
    double p[6][3]; // start, d/dx, d/dyDom of R, G, B, A, Z, F
    const SetupVtx* w[3] = {a, b, c};
    double pv[3][6];
    for (int k = 0; k < 3; ++k) {
        for (int i = 0; i < 4; ++i) pv[k][i] = 255.0 * w[k]->c[i];
        pv[k][4] = zmax * w[k]->z, pv[k][5] = w[k]->f;
    }
    const double *pa = pv[0], *pb = pv[1], *pc = pv[2];
    const int32_t iy0 = setup_row(a->y), iy1 = setup_row(b->y), iy2 = setup_row(c->y);
    const double err = iy0 + 0.5 - a->y, dxdy_ac = dxAC * inv_ac, dxdy_ab = dxAB / (dyAB != 0.0 ? dyAB : 1.17549435e-38);
    s.xdom = setup_word(a->x + err * dxdy_ac, kSetupFracCoord, 32), s.dxdom = setup_word(dxdy_ac, kSetupFracCoord, 32);
    // the rasterizer corrects in X from its stored edge, which walks by the rounded dXDom: start and dPdyDom on that
    // edge, else the edge's rounding adds up over the scanlines and moves every fragment of a row by it times dPdx
    const double xq = static_cast<int32_t>(s.xdom) / 65536.0, dxq = static_cast<int32_t>(s.dxdom) / 65536.0;
    for (int i = 0; i < 6; ++i) {
        const double dac = pa[i] - pc[i], dbc = pb[i] - pc[i], dpdx = dac * t2 - dbc * t1, dpdy = dac * inv_ac - dpdx * dxdy_ac;
        // colour and depth: the rasterizer takes the integer part, half a step on top rounds
        p[i][2] = dpdy + dpdx * dxq, p[i][1] = dpdx, p[i][0] = pa[i] + dpdx * (xq - a->x) + dpdy * err + (i < 5 ? 0.5 : 0.0);
    }
    s.xsub = setup_word(a->x + err * dxdy_ab, kSetupFracCoord, 32), s.dxsub = setup_word(dxdy_ab, kSetupFracCoord, 32);
    s.y = static_cast<uint32_t>(iy0) << 16, s.count = static_cast<uint32_t>(iy1 - iy0);
    const double err_b = iy1 + 0.5 - b->y, dxdy_bc = dxBC / (dyBC != 0.0 ? dyBC : 1.17549435e-38);
    s.xsub2 = setup_word(b->x + err_b * dxdy_bc, kSetupFracCoord, 32), s.dxsub2 = setup_word(dxdy_bc, kSetupFracCoord, 32);
    s.count2 = static_cast<uint32_t>(iy2 - iy1);
    for (int k = 0; k < 3; ++k) {
        for (int i = 0; i < 4; ++i) s.c[i][k] = setup_word(p[i][k], kSetupFracColor, 24);
        setup_depth(p[4][k], s.zu[k], s.zl[k]);
        s.f[k] = setup_word(p[5][k], kSetupFracFog, 32);
    }
    return true;
}

// The registers of a set up triangle through put(tag, value): what selects colour (Gouraud), depth and fog DDAs
constexpr uint32_t kSetupColor = 1u, kSetupDepth = 2u, kSetupFog = 4u;
constexpr uint32_t kSetupMaxRegs = 7 + 12 + 6 + 3 + 1 + 3;
template <class Put> void setup_regs(const TriSetup& s, uint32_t what, uint32_t render, Put&& put) {
    put(kStartXDom, s.xdom), put(kdXDom, s.dxdom), put(kStartXSub, s.xsub), put(kdXSub, s.dxsub);
    put(kStartY, s.y), put(kdY, 1u << 16), put(kCount, s.count);
    for (uint32_t i = 0; (what & kSetupColor) && i < 4; ++i)
        for (uint32_t k = 0; k < 3; ++k) put(kRStart + 3 * i + k, s.c[i][k]);
    for (uint32_t k = 0; (what & kSetupDepth) && k < 3; ++k) put(kZStartL + 2 * k, s.zl[k]), put(kZStartU + 2 * k, s.zu[k]);
    for (uint32_t k = 0; (what & kSetupFog) && k < 3; ++k) put(kFStart + k, s.f[k]);
    put(kRender, render);
    put(kStartXSub, s.xsub2), put(kdXSub, s.dxsub2), put(kContinueNewSub, s.count2);
}

} // namespace fb::glint
