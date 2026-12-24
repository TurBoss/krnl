// VMware SVGA3D: geometry shaders of the driver for primitives D3D10 rasterizes differently from GL
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/vmware-svga/expand.h"

// Wide points, point sprites and wide or stippled lines become triangle strips in window coordinates, clipped and
// shaped as GL 3.2 sections 3.4 and 3.5 ask (the rules of the shared software pipe), then given in the clip space of
// D3D's viewport over the whole target. D3D clips nothing of them; the scissor bounds them as in GL.
namespace fb::svga {
namespace {

namespace S = gpu::shader;
using S::Op;
using S::Sem;

constexpr float kWMin = 1e-30f, kMaxWide = 4096.0f;

struct Gen {
    const ExpandKey& k;
    S::Module& m;
    gpu::Vec<uint32_t> in, out; // IR input and output of each VS output register, ~0 for none
    uint32_t pos = ~0u, psize = ~0u, prim_in = ~0u, prim_out = ~0u, sprite = ~0u, stip = ~0u;
    gpu::Vec<uint32_t> clips, culls; // VS output registers of clip and cull distances

    Gen(const ExpandKey& key, S::Module& mod) : k(key), m(mod) {}
    S::Src c(uint32_t row, uint8_t s = S::kSwzId) { return S::csrc(kSm4DriverCb, row, s); }
    S::Src f(float x, float y, float z, float w) { return S::msrc(m.imm_f(x, y, z, w)); }
    S::Src f1(float x) { return f(x, x, x, x); }
    S::Src u(uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return S::msrc(m.imm_u(x, y, z, w)); }
    S::Src u1(uint32_t x) { return u(x, x, x, x); }
    static S::Src rep(S::Src s, uint8_t comp) { return S::swizzled(s, S::swz_rep(comp)); }
    void op(Op o, S::Dst d, S::Src a, S::Src b = {}, S::Src cc = {}) { m.emit(o, d, a, b, cc); }

    // The VS outputs pass on, but the point size and the distances, which apply here
    bool io(S::GsPrim gs_in) {
        m.stage = S::Stage::kGeometry, m.gs_in = gs_in, m.gs_out = S::GsPrim::kTriangles, m.gs_max_vertices = 4;
        m.cbuf(kSm4DriverCb, kSm4DriverVec4s);
        if (!in.resize(k.vin.size()) || !out.resize(k.vin.size())) return false;
        for (uint32_t r = 0; r < k.vin.size(); ++r) {
            const ExpandIn& v = k.vin[r];
            in[r] = out[r] = ~0u;
            if (v.sem == Sem::kLayer || v.sem == Sem::kViewport || v.sem == Sem::kPrimitiveId) continue;
            in[r] = m.input(v.sem, v.index);
            if (v.sem == Sem::kPosition) pos = r, out[r] = m.output(Sem::kPosition);
            else if (v.sem == Sem::kPointSize) psize = r;
            else if (v.sem == Sem::kClipDist) (void)clips.push(r);
            else if (v.sem == Sem::kCullDist) (void)culls.push(r);
            else out[r] = m.output(v.sem, v.index);
        }
        if (k.prim_id) prim_in = m.input(Sem::kPrimitiveId), prim_out = m.output(Sem::kPrimitiveId);
        if (k.sprite) sprite = m.output(kSm4SpriteVar.sem, kSm4SpriteVar.index);
        if (k.stipple) stip = m.output(kSm4StippleVar.sem, kSm4StippleVar.index, 0x7);
        return pos != ~0u && !m.failed();
    }

    // x of bools b becomes the AND of its components
    void all(uint32_t b) {
        op(Op::kAnd, S::rdst(b, 0x3), S::rsrc(b), S::rsrc(b, S::swz(2, 3, 2, 3)));
        op(Op::kAnd, S::rdst(b, 0x1), S::rsrc(b), S::rsrc(b, S::swz_rep(1)));
    }
    void any(uint32_t b) {
        op(Op::kOr, S::rdst(b, 0x3), S::rsrc(b), S::rsrc(b, S::swz(2, 3, 2, 3)));
        op(Op::kOr, S::rdst(b, 0x1), S::rsrc(b), S::rsrc(b, S::swz_rep(1)));
    }
    // Distances of a VS output register at a vertex: unwritten components 0, disabled clip distances 1 (no plane)
    void distances(uint32_t t, uint32_t vtx, uint32_t r, bool clip) {
        const uint8_t mk = k.vin[r].mask;
        op(Op::kMov, S::rdst(t), f1(0));
        if (mk) op(Op::kMov, S::rdst(t, mk), S::gsrc(vtx, in[r]));
        if (clip) op(Op::kSel, S::rdst(t), c(kSm4RowClip + k.vin[r].index), S::rsrc(t), f1(1));
    }
    // The view volume planes (x, y within w, line_dist of the software pipe) and near, far, w at a position
    void planes(uint32_t xy, uint32_t zw, S::Src p) {
        op(Op::kMul, S::rdst(xy), S::swizzled(p, S::swz(0, 0, 1, 1)), f(1, -1, 1, -1));
        op(Op::kAdd, S::rdst(xy), S::rsrc(xy), rep(p, 3));
        op(Op::kMul, S::rdst(zw, 0x1), rep(p, 3), c(kSm4RowGs + 2, S::swz_rep(2)));
        op(Op::kAdd, S::rdst(zw, 0x1), S::rsrc(zw, S::swz_rep(0)), rep(p, 2));
        op(Op::kAdd, S::rdst(zw, 0x2), rep(p, 3), S::neg(rep(p, 2)));
        op(Op::kSel, S::rdst(zw, 0x3), c(kSm4RowGs + 2, S::swz_rep(3)), f1(1), S::rsrc(zw)); // depth clamp
        op(Op::kAdd, S::rdst(zw, 0x4), rep(p, 3), f1(-kWMin));
        op(Op::kMov, S::rdst(zw, 0x8), f1(1));
    }
    // Window coordinates as the software pipe's to_window(): (x, y, z / w) in win, 1 / w in win.w
    void window(S::Src p, uint32_t win) {
        op(Op::kDiv, S::rdst(win, 0x8), f1(1.0f), rep(p, 3));
        op(Op::kMul, S::rdst(win, 0x7), p, S::rsrc(win, S::swz_rep(3)));
        op(Op::kMul, S::rdst(win, 0x3), S::rsrc(win), c(kSm4RowGs, S::swz(2, 3, 2, 3)));
        op(Op::kAdd, S::rdst(win, 0x3), S::rsrc(win), c(kSm4RowGs));
    }
    // The output position: window (x, y) at normalized depth zn and clip w in D3D's clip space of the whole target
    void place(S::Src xy, S::Src zn, S::Src w) {
        const uint32_t t = m.temp();
        op(Op::kMul, S::rdst(t, 0x3), xy, c(kSm4RowGs + 1));
        op(Op::kAdd, S::rdst(t, 0x3), S::rsrc(t), f(-1.0f, 1.0f, 0, 0));
        op(Op::kMul, S::rdst(t, 0x4), zn, c(kSm4RowGs + 2, S::swz_rep(0)));
        op(Op::kAdd, S::rdst(t, 0x4), S::rsrc(t), c(kSm4RowGs + 2, S::swz_rep(1)));
        op(Op::kMul, S::rdst(t, 0x7), S::rsrc(t), w);
        op(Op::kMov, S::rdst(t, 0x8), w);
        op(Op::kMov, S::odst(out[pos]), S::rsrc(t));
    }
};

// A point: the square of its size around the centre's window position, dropped when the centre is outside the view
// volume, near, far, w or an enabled clip plane (point_prim and point of the software pipe); values of the centre
const char* points(const ExpandKey& k, S::Module& m) {
    Gen g(k, m);
    if (!g.io(S::GsPrim::kPoints)) return "geometry shader inputs";
    const S::Src p = S::gsrc(0, g.in[g.pos]);
    const uint32_t vis = m.temp(), d = m.temp(), e = m.temp(), win = m.temp(), h = m.temp(), q = m.temp();
    g.planes(d, e, p);
    g.op(Op::kSge, S::rdst(vis), S::rsrc(d), g.f1(0));
    g.op(Op::kSge, S::rdst(e), S::rsrc(e), g.f1(0));
    g.op(Op::kAnd, S::rdst(vis), S::rsrc(vis), S::rsrc(e));
    for (uint32_t r : g.clips) {
        g.distances(d, 0, r, true);
        g.op(Op::kSge, S::rdst(d), S::rsrc(d), g.f1(0));
        g.op(Op::kAnd, S::rdst(vis), S::rsrc(vis), S::rsrc(d));
    }
    for (uint32_t r : g.culls) { // culled when a written distance is negative
        g.op(Op::kMov, S::rdst(d), g.f1(1));
        g.op(Op::kMov, S::rdst(d, k.vin[r].mask), S::gsrc(0, g.in[r]));
        g.op(Op::kSge, S::rdst(d), S::rsrc(d), g.f1(0));
        g.op(Op::kAnd, S::rdst(vis), S::rsrc(vis), S::rsrc(d));
    }
    g.all(vis);
    m.emit(Op::kIf, {}, S::rsrc(vis, S::swz_rep(0)));
    g.window(p, win);
    if (k.prog_size && g.psize != ~0u) {
        g.op(Op::kMax, S::rdst(h, 0x1), Gen::rep(S::gsrc(0, g.in[g.psize]), 0), g.f1(1.0f));
        g.op(Op::kMin, S::rdst(h, 0x1), S::rsrc(h, S::swz_rep(0)), g.f1(kMaxWide));
    } else {
        g.op(Op::kMov, S::rdst(h, 0x1), g.c(kSm4RowGs + 1, S::swz_rep(2)));
    }
    g.op(Op::kMul, S::rdst(h, 0x1), S::rsrc(h, S::swz_rep(0)), g.f1(0.5f));
    // Corners right top, left top, right bottom, left bottom: the strip's diagonal is the software pipe's
    static constexpr float kSx[4] = {1, -1, 1, -1}, kSy[4] = {-1, -1, 1, 1};
    for (uint32_t v = 0; v < 4; ++v) {
        g.op(Op::kMul, S::rdst(q, 0x3), S::rsrc(h, S::swz_rep(0)), g.f(kSx[v], kSy[v], 0, 0));
        g.op(Op::kAdd, S::rdst(q, 0x3), S::rsrc(win), S::rsrc(q));
        g.place(S::rsrc(q), Gen::rep(S::rsrc(win), 2), Gen::rep(p, 3));
        for (uint32_t r = 0; r < k.vin.size(); ++r)
            if (g.out[r] != ~0u && r != g.pos) g.op(Op::kMov, S::odst(g.out[r]), S::gsrc(0, g.in[r]));
        if (g.prim_out != ~0u) g.op(Op::kMov, S::odst(g.prim_out), S::isrc(g.prim_in));
        if (g.sprite != ~0u) {
            const float s = kSx[v] > 0 ? 1.0f : 0.0f, t = kSy[v] > 0 ? 1.0f : 0.0f;
            g.op(Op::kMov, S::odst(g.sprite), g.f(s, k.sprite_lower ? 1.0f - t : t, 0, 1));
        }
        m.emit(Op::kEmit);
    }
    m.emit(Op::kEndIf);
    return m.failed() ? "out of memory" : nullptr;
}

// A line: clipped to the view volume, near, far, w and the enabled clip planes, then the parallelogram of its width
// along the minor axis with both ends one sub-pixel back along the major axis (line_prim and line of the software
// pipe). Flat values of the provoking vertex, the others of the clipped ends.
const char* lines(const ExpandKey& k, S::Module& m) {
    Gen g(k, m);
    if (!g.io(S::GsPrim::kLines)) return "geometry shader inputs";
    const S::Src pa = S::gsrc(0, g.in[g.pos]), pb = S::gsrc(1, g.in[g.pos]);
    const uint32_t t01 = m.temp(), rej = m.temp(), da = m.temp(), db = m.temp(), ea = m.temp(), eb = m.temp();
    const uint32_t oa = m.temp(), ob = m.temp(), tt = m.temp(), q = m.temp();
    g.op(Op::kMov, S::rdst(t01, 0x3), g.f(0, 1, 0, 0));
    g.op(Op::kMov, S::rdst(rej, 0x1), g.u1(0));
    // Four planes with the distances da at a and db at b: rejected when both are out, else t0 the latest entry, t1
    // the earliest exit
    auto clip4 = [&]() {
        g.op(Op::kSlt, S::rdst(oa), S::rsrc(da), g.f1(0));
        g.op(Op::kSlt, S::rdst(ob), S::rsrc(db), g.f1(0));
        g.op(Op::kAnd, S::rdst(q), S::rsrc(oa), S::rsrc(ob));
        g.any(q);
        g.op(Op::kOr, S::rdst(rej, 0x1), S::rsrc(rej), S::rsrc(q));
        g.op(Op::kAdd, S::rdst(tt), S::rsrc(da), S::neg(S::rsrc(db)));
        g.op(Op::kDiv, S::rdst(tt), S::rsrc(da), S::rsrc(tt));
        g.op(Op::kSel, S::rdst(q), S::rsrc(oa), S::rsrc(tt), g.f1(0));
        g.op(Op::kMax, S::rdst(q, 0x3), S::rsrc(q), S::rsrc(q, S::swz(2, 3, 2, 3)));
        g.op(Op::kMax, S::rdst(q, 0x1), S::rsrc(q), S::rsrc(q, S::swz_rep(1)));
        g.op(Op::kMax, S::rdst(t01, 0x1), S::rsrc(t01), S::rsrc(q, S::swz_rep(0)));
        g.op(Op::kNot, S::rdst(oa), S::rsrc(oa));
        g.op(Op::kAnd, S::rdst(ob), S::rsrc(ob), S::rsrc(oa));
        g.op(Op::kSel, S::rdst(q), S::rsrc(ob), S::rsrc(tt), g.f1(1));
        g.op(Op::kMin, S::rdst(q, 0x3), S::rsrc(q), S::rsrc(q, S::swz(2, 3, 2, 3)));
        g.op(Op::kMin, S::rdst(q, 0x1), S::rsrc(q), S::rsrc(q, S::swz_rep(1)));
        g.op(Op::kMin, S::rdst(t01, 0x2), S::rsrc(t01), S::rsrc(q, S::swz_rep(0)));
    };
    g.planes(da, ea, pa), g.planes(db, eb, pb);
    clip4();
    g.op(Op::kMov, S::rdst(da), S::rsrc(ea)), g.op(Op::kMov, S::rdst(db), S::rsrc(eb));
    clip4();
    for (uint32_t r : g.clips) {
        g.distances(da, 0, r, true), g.distances(db, 1, r, true);
        clip4();
    }
    for (uint32_t r : g.culls) { // culled when a distance is negative at both ends
        g.distances(da, 0, r, false), g.distances(db, 1, r, false);
        g.op(Op::kSlt, S::rdst(oa), S::rsrc(da), g.f1(0));
        g.op(Op::kSlt, S::rdst(ob), S::rsrc(db), g.f1(0));
        g.op(Op::kAnd, S::rdst(q), S::rsrc(oa), S::rsrc(ob));
        g.any(q);
        g.op(Op::kOr, S::rdst(rej, 0x1), S::rsrc(rej), S::rsrc(q));
    }
    g.op(Op::kSlt, S::rdst(q, 0x1), S::rsrc(t01, S::swz_rep(0)), S::rsrc(t01, S::swz_rep(1)));
    g.op(Op::kNot, S::rdst(rej, 0x1), S::rsrc(rej));
    g.op(Op::kAnd, S::rdst(rej, 0x1), S::rsrc(rej), S::rsrc(q));
    m.emit(Op::kIf, {}, S::rsrc(rej, S::swz_rep(0)));

    // The ends: a + (b - a) t at t0 > 0 and t1 < 1; values without perspective at the parameter of the window
    // positions (lerp_vtx); flat ones not at all
    gpu::Vec<uint32_t> va, vb;
    if (!va.resize(k.vin.size()) || !vb.resize(k.vin.size())) return "out of memory";
    const uint32_t cut = m.temp(), us = m.temp();
    g.op(Op::kSlt, S::rdst(cut, 0x1), g.f1(0), S::rsrc(t01, S::swz_rep(0)));
    g.op(Op::kSlt, S::rdst(cut, 0x2), S::rsrc(t01, S::swz_rep(1)), g.f1(1));
    if (k.nopersp) { // us = t wb / ((1 - t) wa + t wb), or t where that is 0
        for (uint8_t e = 0; e < 2; ++e) {
            const S::Src t = S::rsrc(t01, S::swz_rep(e));
            const uint8_t mk = static_cast<uint8_t>(1u << e);
            g.op(Op::kAdd, S::rdst(q, 0x1), g.f1(1), S::neg(t));
            g.op(Op::kMul, S::rdst(q, 0x1), S::rsrc(q, S::swz_rep(0)), Gen::rep(pa, 3));
            g.op(Op::kMul, S::rdst(q, 0x2), t, Gen::rep(pb, 3));
            g.op(Op::kAdd, S::rdst(q, 0x1), S::rsrc(q, S::swz_rep(0)), S::rsrc(q, S::swz_rep(1)));
            g.op(Op::kDiv, S::rdst(q, 0x4), S::rsrc(q, S::swz_rep(1)), S::rsrc(q, S::swz_rep(0)));
            g.op(Op::kSne, S::rdst(q, 0x8), S::rsrc(q, S::swz_rep(0)), g.f1(0));
            g.op(Op::kSel, S::rdst(us, mk), S::rsrc(q, S::swz_rep(3)), S::rsrc(q, S::swz_rep(2)), t);
        }
    }
    for (uint32_t r = 0; r < k.vin.size(); ++r) {
        va[r] = vb[r] = ~0u;
        if (g.out[r] == ~0u || (k.flat >> r & 1 && r != g.pos)) continue;
        const S::Src A = S::gsrc(0, g.in[r]), B = S::gsrc(1, g.in[r]);
        const bool np = k.nopersp >> r & 1 && r != g.pos;
        va[r] = m.temp(), vb[r] = m.temp();
        g.op(Op::kAdd, S::rdst(q), B, S::neg(A));
        g.op(Op::kMul, S::rdst(va[r]), S::rsrc(q), S::rsrc(np ? us : t01, S::swz_rep(0)));
        g.op(Op::kAdd, S::rdst(va[r]), A, S::rsrc(va[r]));
        g.op(Op::kSel, S::rdst(va[r]), S::rsrc(cut, S::swz_rep(0)), S::rsrc(va[r]), A);
        g.op(Op::kMul, S::rdst(vb[r]), S::rsrc(q), S::rsrc(np ? us : t01, S::swz_rep(1)));
        g.op(Op::kAdd, S::rdst(vb[r]), A, S::rsrc(vb[r]));
        g.op(Op::kSel, S::rdst(vb[r]), S::rsrc(cut, S::swz_rep(1)), S::rsrc(vb[r]), B);
    }
    const uint32_t wa = m.temp(), wb = m.temp(), dd = m.temp(), o = m.temp(), sh = m.temp(), cw = m.temp(), xm = m.temp();
    g.window(S::rsrc(va[g.pos]), wa), g.window(S::rsrc(vb[g.pos]), wb);
    g.op(Op::kAdd, S::rdst(dd, 0x3), S::rsrc(wb), S::neg(S::rsrc(wa)));
    g.op(Op::kSne, S::rdst(q, 0x3), S::rsrc(dd), g.f1(0));
    g.op(Op::kOr, S::rdst(q, 0x1), S::rsrc(q, S::swz_rep(0)), S::rsrc(q, S::swz_rep(1)));
    m.emit(Op::kIf, {}, S::rsrc(q, S::swz_rep(0)));
    // x major: the offset (0, h) and the ends a sub-pixel back along x; else (h, 0) and along y
    g.op(Op::kSge, S::rdst(xm, 0x1), S::abs(S::rsrc(dd, S::swz_rep(0))), S::abs(S::rsrc(dd, S::swz_rep(1))));
    g.op(Op::kSel, S::rdst(o, 0x1), S::rsrc(xm, S::swz_rep(0)), g.f1(0), g.c(kSm4RowGs + 1, S::swz_rep(2)));
    g.op(Op::kSel, S::rdst(o, 0x2), S::rsrc(xm, S::swz_rep(0)), g.c(kSm4RowGs + 1, S::swz_rep(2)), g.f1(0));
    g.op(Op::kSlt, S::rdst(sh, 0x3), g.f1(0), S::rsrc(dd));
    g.op(Op::kSel, S::rdst(sh, 0x3), S::rsrc(sh), g.c(kSm4RowGs + 1, S::swz_rep(3)), S::neg(g.c(kSm4RowGs + 1, S::swz_rep(3))));
    g.op(Op::kSel, S::rdst(sh, 0x1), S::rsrc(xm, S::swz_rep(0)), S::rsrc(sh, S::swz_rep(0)), g.f1(0));
    g.op(Op::kSel, S::rdst(sh, 0x2), S::rsrc(xm, S::swz_rep(0)), g.f1(0), S::rsrc(sh, S::swz_rep(1)));
    const uint32_t sp = m.temp();
    if (g.stip != ~0u) { // the centre of the first pixel the rasteriser lights along the major axis (geom_rules.h line_span)
        g.op(Op::kSel, S::rdst(sp, 0x1), S::rsrc(xm, S::swz_rep(0)), S::rsrc(wa, S::swz_rep(0)), S::rsrc(wa, S::swz_rep(1)));
        g.op(Op::kSel, S::rdst(sp, 0x2), S::rsrc(xm, S::swz_rep(0)), S::rsrc(dd, S::swz_rep(0)), S::rsrc(dd, S::swz_rep(1)));
        g.op(Op::kMax, S::rdst(sp, 0x1), S::rsrc(sp, S::swz_rep(0)), g.f1(-131072.0f));
        g.op(Op::kMin, S::rdst(sp, 0x1), S::rsrc(sp, S::swz_rep(0)), g.f1(131072.0f));
        // snapped to sub-pixels, halves away from zero
        g.op(Op::kMad, S::rdst(sp, 0x4), S::abs(S::rsrc(sp, S::swz_rep(0))), g.f1(256.0f), g.f1(0.5f));
        g.op(Op::kFloor, S::rdst(sp, 0x4), S::rsrc(sp, S::swz_rep(2)));
        g.op(Op::kSlt, S::rdst(sp, 0x8), S::rsrc(sp, S::swz_rep(0)), g.f1(0));
        g.op(Op::kSel, S::rdst(sp, 0x4), S::rsrc(sp, S::swz_rep(3)), S::neg(S::rsrc(sp, S::swz_rep(2))), S::rsrc(sp, S::swz_rep(2)));
        // the end a sub-pixel back: forward ceil((s - 129) / 256), backward floor((s - 128) / 256)
        g.op(Op::kSlt, S::rdst(sp, 0x8), g.f1(0), S::rsrc(sp, S::swz_rep(1)));
        g.op(Op::kSel, S::rdst(sp, 0x2), S::rsrc(sp, S::swz_rep(3)), g.f1(-129.0f), g.f1(-128.0f));
        g.op(Op::kAdd, S::rdst(sp, 0x2), S::rsrc(sp, S::swz_rep(2)), S::rsrc(sp, S::swz_rep(1)));
        g.op(Op::kMul, S::rdst(sp, 0x2), S::rsrc(sp, S::swz_rep(1)), g.f1(1.0f / 256.0f));
        g.op(Op::kCeil, S::rdst(sp, 0x4), S::rsrc(sp, S::swz_rep(1)));
        g.op(Op::kFloor, S::rdst(sp, 0x1), S::rsrc(sp, S::swz_rep(1)));
        g.op(Op::kSel, S::rdst(sp, 0x1), S::rsrc(sp, S::swz_rep(3)), S::rsrc(sp, S::swz_rep(2)), S::rsrc(sp, S::swz_rep(0)));
        g.op(Op::kAdd, S::rdst(sp, 0x1), S::rsrc(sp, S::swz_rep(0)), g.f1(0.5f));
    }
    // b - o, a - o, b + o, a + o
    const uint32_t prov = k.first ? 0 : 1;
    for (uint32_t v = 0; v < 4; ++v) {
        const bool at_b = !(v & 1);
        g.op(Op::kMul, S::rdst(cw, 0x3), S::rsrc(o), g.f1(v < 2 ? -1.0f : 1.0f));
        g.op(Op::kAdd, S::rdst(cw, 0x3), S::rsrc(at_b ? wb : wa), S::rsrc(cw));
        g.op(Op::kAdd, S::rdst(cw, 0x3), S::rsrc(cw), S::neg(S::rsrc(sh)));
        g.place(S::rsrc(cw), Gen::rep(S::rsrc(at_b ? wb : wa), 2), Gen::rep(S::rsrc(at_b ? vb[g.pos] : va[g.pos]), 3));
        for (uint32_t r = 0; r < k.vin.size(); ++r) {
            if (g.out[r] == ~0u || r == g.pos) continue;
            if (va[r] == ~0u) g.op(Op::kMov, S::odst(g.out[r]), S::gsrc(prov, g.in[r]));
            else g.op(Op::kMov, S::odst(g.out[r]), S::rsrc(at_b ? vb[r] : va[r]));
        }
        if (g.prim_out != ~0u) g.op(Op::kMov, S::odst(g.prim_out), S::isrc(g.prim_in));
        if (g.sprite != ~0u) g.op(Op::kMov, S::odst(g.sprite), g.f(0, 0, 0, 1)); // kPointCoord of lines
        if (g.stip != ~0u) { // the start along the major axis, y major, the counter there: 0, each line restarts it
            g.op(Op::kMov, S::rdst(cw, 0x1), S::rsrc(sp, S::swz_rep(0)));
            g.op(Op::kNot, S::rdst(cw, 0x2), S::rsrc(xm, S::swz_rep(0)));
            g.op(Op::kMov, S::rdst(cw, 0x4), g.u1(0));
            g.op(Op::kMov, S::odst(g.stip, 0x7), S::rsrc(cw));
        }
        m.emit(Op::kEmit);
    }
    m.emit(Op::kEndIf);
    m.emit(Op::kEndIf);
    return m.failed() ? "out of memory" : nullptr;
}

} // namespace

bool ExpandKey::same(const ExpandKey& o) const {
    if (kind != o.kind || prog_size != o.prog_size || sprite != o.sprite || sprite_lower != o.sprite_lower ||
        prim_id != o.prim_id || first != o.first || stipple != o.stipple || flat != o.flat || nopersp != o.nopersp ||
        vin.size() != o.vin.size())
        return false;
    for (size_t i = 0; i < vin.size(); ++i)
        if (vin[i].sem != o.vin[i].sem || vin[i].index != o.vin[i].index || vin[i].mask != o.vin[i].mask) return false;
    return true;
}

bool ExpandKey::copy(const ExpandKey& o) {
    kind = o.kind, prog_size = o.prog_size, sprite = o.sprite, sprite_lower = o.sprite_lower, prim_id = o.prim_id;
    first = o.first, stipple = o.stipple, flat = o.flat, nopersp = o.nopersp;
    vin.clear();
    return vin.append(o.vin.data(), o.vin.size());
}

const char* expand_gs(const ExpandKey& k, S::Module& m) {
    m = S::Module{};
    const char* e = k.kind == kExpandPoints ? points(k, m) : k.kind == kExpandLines ? lines(k, m) : "expansion kind";
    const char* verr = nullptr;
    if (!e && !S::validate(m, &verr)) e = verr ? verr : "invalid geometry shader";
    return e;
}

} // namespace fb::svga
