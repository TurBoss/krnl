// Built-in shaders of the gpu-srv 2D commands
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gpu-srv/draw2d_fs.h"

namespace gpusrv::draw2d {

using namespace gpu::shader;

namespace {

constexpr uint8_t kX = swz_rep(0), kY = swz_rep(1), kZ = swz_rep(2), kW = swz_rep(3);
constexpr uint8_t kHi = swz(2, 3, 2, 3);

struct Fs {
    Module& m;
    const Variant v;
    uint32_t in[4] = {}; // varyings
    uint32_t f = 0, i = 0; // immediates: 0, 1/2, 1, 3 and 0, 3, 7, 1
    uint32_t sub = 0;    // kBytes24 target: .x = byte of the pixel, .y = distance to the pixel centre in pixels

    void sample(Op op, uint32_t dst, uint32_t coord, uint32_t unit) {
        Inst& t = m.emit(op, rdst(dst), rsrc(coord), op == Op::kTxf ? msrc(i, kX) : Src{});
        t.unit = static_cast<uint8_t>(unit), t.target = TexTarget::k2D;
    }

    void byte_of_pixel() {
        const uint32_t fc = m.input(Sem::kFragCoord), third = m.imm_f(1.0f / 3.0f, 0.0f, 0.0f, 0.0f), t = m.temp();
        sub = m.temp();
        m.emit(Op::kFloor, rdst(t, 1), isrc(fc, kX));
        m.emit(Op::kAdd, rdst(t, 2), rsrc(t, kX), msrc(f, kY));
        m.emit(Op::kMul, rdst(t, 2), rsrc(t, kY), msrc(third, kX));
        m.emit(Op::kFloor, rdst(t, 2), rsrc(t, kY));
        m.emit(Op::kMul, rdst(t, 2), rsrc(t, kY), msrc(f, kW));
        m.emit(Op::kAdd, rdst(sub, 1), rsrc(t, kX), neg(rsrc(t, kY)));
        m.emit(Op::kAdd, rdst(sub, 2), msrc(f, kZ), neg(rsrc(sub, kX)));
        m.emit(Op::kMul, rdst(sub, 2), rsrc(sub, kY), msrc(third, kX));
    }

    // Surface position at the destination pixel centre, moving x by step per pixel.
    uint32_t position(const Src& at, const Src& step) {
        const uint32_t t = m.temp();
        m.emit(Op::kMov, rdst(t, 3), at);
        if (v.out == Out::kBytes24) m.emit(Op::kMad, rdst(t, 1), rsrc(sub, kY), step, rsrc(t, kX));
        return t;
    }

    void clamp(uint32_t t, uint32_t bounds) {
        m.emit(Op::kMax, rdst(t, 3), rsrc(t), isrc(bounds));
        m.emit(Op::kMin, rdst(t, 3), rsrc(t), isrc(bounds, kHi));
    }

    // Packed 24-bit pixel at integer position `at`, colour to dst.rgb.
    void pixel24(uint32_t dst, uint32_t at) {
        const uint32_t c = m.temp(), r = m.temp();
        m.emit(Op::kIMul, rdst(c, 1), rsrc(at, kX), msrc(i, kY));
        m.emit(Op::kMov, rdst(c, 2), rsrc(at, kY));
        m.emit(Op::kMov, rdst(c, 0xc), msrc(i, kX));
        for (uint32_t b = 0; b < 3; ++b) {
            sample(Op::kTxf, r, c, 0);
            m.emit(Op::kMov, rdst(dst, static_cast<uint8_t>(1u << (v.src_bgr ? b : 2 - b))), rsrc(r, kX));
            if (b < 2) m.emit(Op::kIAdd, rdst(c, 1), rsrc(c, kX), msrc(i, kW));
        }
    }

    // Source at position t, which is clamped to pixel centres.
    void source(uint32_t s, uint32_t t) {
        m.sampler(0, TexTarget::k2D);
        if (v.src == Source::kTex) {
            m.emit(Op::kMul, rdst(t, 3), rsrc(t), csrc(0, 1));
            sample(Op::kTex, s, t, 0);
            return;
        }
        const uint32_t lo = m.temp();
        if (v.linear) m.emit(Op::kAdd, rdst(t, 3), rsrc(t), neg(msrc(f, kY)));
        m.emit(Op::kFloor, rdst(lo, 3), rsrc(t));
        if (v.linear) {
            const uint32_t w = m.temp(), hi = m.temp(), p = m.temp(4);
            m.emit(Op::kAdd, rdst(w, 3), rsrc(t), neg(rsrc(lo)));
            m.emit(Op::kAdd, rdst(hi, 3), rsrc(lo), msrc(f, kZ));
            m.emit(Op::kMin, rdst(hi, 3), rsrc(hi), isrc(in[1], kHi)); // last pixel centre, floored below
            m.emit(Op::kF2I, rdst(hi, 3), rsrc(hi));
            m.emit(Op::kF2I, rdst(lo, 3), rsrc(lo));
            for (uint32_t k = 0; k < 4; ++k) {
                const uint32_t c = m.temp();
                m.emit(Op::kMov, rdst(c, 1), rsrc(k & 1 ? hi : lo, kX));
                m.emit(Op::kMov, rdst(c, 2), rsrc(k & 2 ? hi : lo, kY));
                pixel24(p + k, c);
            }
            auto mix = [&](uint32_t d, uint32_t a, uint32_t b, uint8_t c) {
                m.emit(Op::kAdd, rdst(b, 7), rsrc(b), neg(rsrc(a)));
                m.emit(Op::kMad, rdst(d, 7), rsrc(b), rsrc(w, c), rsrc(a));
            };
            mix(p, p, p + 1, kX), mix(p + 2, p + 2, p + 3, kX), mix(s, p, p + 2, kY);
        } else {
            m.emit(Op::kF2I, rdst(lo, 3), rsrc(lo));
            pixel24(s, lo);
        }
        m.emit(Op::kMov, rdst(s, 8), msrc(f, kZ));
    }

    // Mask or glyph coverage at position t in c.x.
    void coverage(uint32_t c, uint32_t t) {
        m.sampler(1, TexTarget::k2D);
        if (v.cover == Cover::kTex) {
            m.emit(Op::kMul, rdst(t, 3), rsrc(t), csrc(0, 2));
            sample(Op::kTex, c, t, 1);
            m.emit(Op::kMov, rdst(c, 1), rsrc(c, kW));
            return;
        }
        const uint32_t p = m.temp(), bit = m.temp(), k = m.imm_f(255.0f, 0.0f, 0.0f, 0.0f);
        m.emit(Op::kFloor, rdst(p, 3), rsrc(t));
        m.emit(Op::kF2I, rdst(p, 3), rsrc(p));
        m.emit(Op::kAnd, rdst(bit, 1), rsrc(p, kX), msrc(i, kZ));
        m.emit(Op::kISub, rdst(bit, 1), msrc(i, kZ), rsrc(bit, kX)); // bit 7 is the leftmost pixel
        m.emit(Op::kUShr, rdst(p, 1), rsrc(p, kX), msrc(i, kY));
        m.emit(Op::kMov, rdst(p, 0xc), msrc(i, kX));
        sample(Op::kTxf, c, p, 1);
        m.emit(Op::kMad, rdst(c, 1), rsrc(c, kX), msrc(k, kX), msrc(f, kY));
        m.emit(Op::kF2U, rdst(c, 1), rsrc(c, kX));
        m.emit(Op::kUShr, rdst(c, 1), rsrc(c, kX), rsrc(bit, kX));
        m.emit(Op::kAnd, rdst(c, 1), rsrc(c, kX), msrc(i, kW));
        m.emit(Op::kU2F, rdst(c, 1), rsrc(c, kX));
    }

    void output(uint32_t s) {
        const uint32_t o = m.output(Sem::kColor);
        if (v.out != Out::kBytes24) {
            m.emit(Op::kMov, odst(o), rsrc(s, v.out == Out::kRgba ? kSwzId : v.out == Out::kAlpha ? kW : swz(2, 1, 0, 3)));
            return;
        }
        // the byte selects its channel; alpha still drives the blend factors
        const uint32_t sel = m.temp(), r = m.temp(), one = m.imm_f(0.0f, 1.0f, 0.0f, 0.0f);
        m.emit(Op::kSeq, rdst(sel, 3), rsrc(sub, kX), msrc(one));
        m.emit(Op::kSel, rdst(r, 1), rsrc(sel, kY), rsrc(s, kY), rsrc(s, v.dst_bgr ? kZ : kX));
        m.emit(Op::kSel, rdst(r, 1), rsrc(sel, kX), rsrc(s, v.dst_bgr ? kX : kZ), rsrc(r, kX));
        m.emit(Op::kMov, odst(o, 7), rsrc(r, kX));
        m.emit(Op::kMov, odst(o, 8), rsrc(s, kW));
    }

    bool build() {
        const bool text = v.src == Source::kText, tex = !text && v.src != Source::kSolid;
        const uint32_t nin = text ? 3 : v.cover != Cover::kNone ? 4 : tex ? (v.out == Out::kBytes24 ? 3 : 2) : 0;
        m.stage = Stage::kFragment;
        for (uint32_t a = 0; a < nin; ++a) in[a] = m.input(Sem::kGeneric, static_cast<uint8_t>(a));
        m.cbuf(0, 3);
        f = m.imm_f(0.0f, 0.5f, 1.0f, 3.0f), i = m.imm_u(0, 3, 7, 1);
        if (v.out == Out::kBytes24) byte_of_pixel();
        const uint32_t s = m.temp(), c = m.temp();
        if (text) {
            coverage(c, position(isrc(in[0], kHi), msrc(f, kZ)));
            m.emit(Op::kMul, rdst(s), isrc(in[1]), rsrc(c, kX));
            m.emit(Op::kAdd, rdst(c, 1), msrc(f, kZ), neg(rsrc(s, kW)));
            m.emit(Op::kMad, rdst(s), isrc(in[2]), rsrc(c, kX), rsrc(s));
            output(s);
            return !m.failed();
        }
        if (tex) {
            const uint32_t t = position(isrc(in[0], kHi), nin > 2 ? isrc(in[2], kZ) : msrc(f, kX));
            clamp(t, in[1]);
            source(s, t);
            // rgb *= straight ? a : 1
            m.emit(Op::kAdd, rdst(c, 1), rsrc(s, kW), neg(msrc(f, kZ)));
            m.emit(Op::kMad, rdst(c, 1), rsrc(c, kX), csrc(0, 1, kZ), msrc(f, kZ));
            m.emit(Op::kMul, rdst(s, 7), rsrc(s), rsrc(c, kX));
            m.emit(Op::kMul, rdst(s), rsrc(s), csrc(0, 0));
        } else {
            m.emit(Op::kMov, rdst(s), csrc(0, 0));
        }
        if (v.cover != Cover::kNone) {
            const uint32_t t = position(isrc(in[2]), isrc(in[2], kW));
            clamp(t, in[3]);
            coverage(c, t);
            m.emit(Op::kMul, rdst(s), rsrc(s), rsrc(c, kX));
        }
        output(s);
        return !m.failed();
    }
};

} // namespace

bool build_vs(Layout l, Module& m) {
    m.stage = Stage::kVertex;
    const uint32_t pos = m.input(Sem::kGeneric, 0), opos = m.output(Sem::kPosition);
    const uint32_t k = m.imm_f(0.0f, 1.0f, 0.0f, 0.0f);
    m.emit(Op::kMov, odst(opos, 3), isrc(pos));
    m.emit(Op::kMov, odst(opos, 0xc), msrc(k, swz(0, 0, 0, 1)));
    if (l == Layout::kPos) return !m.failed();
    m.emit(Op::kMov, odst(m.output(Sem::kGeneric, 0)), isrc(pos));
    for (uint32_t a = 1; a < attr_count(l); ++a) {
        const uint32_t i = m.input(Sem::kGeneric, static_cast<uint8_t>(a));
        const uint32_t o = m.output(Sem::kGeneric, static_cast<uint8_t>(a));
        if (l == Layout::kText) m.emit(Op::kMul, odst(o, 7), isrc(i), isrc(i, kW)); // premultiplies the colours
        m.emit(Op::kMov, odst(o, l == Layout::kText ? 8 : 0xf), isrc(i));
    }
    return !m.failed();
}

bool build_fs(const Variant& v, Module& m) { return Fs{m, v}.build(); }

} // namespace gpusrv::draw2d
