// Smooth and stippled lines without a geometry stage: the vertex stage of segment instances, fragment variants
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/util/line_vs.h"
#include "core/util/prim_aa.h"

namespace gpu::core::util {

namespace S = gpu::shader;
using S::Op;

namespace {

constexpr float kWMin = 1e-30f;    // the software pipe's w clip plane
constexpr float kSnapMax = 131072.0f; // window coordinates are clamped there before snapping

uint32_t bits(float f) {
    uint32_t u;
    __builtin_memcpy(&u, &f, 4);
    return u;
}

S::Src rep(S::Src s, uint8_t c) { return S::swizzled(s, S::swz_rep(c)); }
S::Src rs(uint32_t t, uint8_t c) { return S::rsrc(t, S::swz_rep(c)); }

// One run of the user's code: inputs replaced by the sources of in_map, temps from tbase, outputs into the temps of out_tmp
bool inline_run(const S::Module& vs, S::Module& m, uint32_t tbase, const gpu::Vec<S::Src>& in_map, const gpu::Vec<uint32_t>& out_tmp) {
    size_t end = vs.code.size();
    while (end && vs.code[end - 1].op == Op::kRet) --end;
    // returns before the end leave a loop around the run; inside the user's loops they would leave those only
    bool wrap = false;
    int32_t loops = 0;
    for (size_t i = 0; i < end; ++i) {
        const Op op = vs.code[i].op;
        loops += op == Op::kLoop, loops -= op == Op::kEndLoop;
        if (op == Op::kRet && loops) return false;
        wrap |= op == Op::kRet;
        if (S::op_info(op).cls == S::OpClass::kMem || op == Op::kEmit || op == Op::kEndPrim) return false;
    }
    if (wrap) m.emit(Op::kLoop);
    for (size_t i = 0; i < end; ++i) {
        S::Inst t = vs.code[i];
        if (t.op == Op::kRet) {
            m.emit(Op::kBreak);
            continue;
        }
        if (t.dst.file == S::File::kOutput) {
            if (t.dst.rel != S::kNoRel || t.dst.index >= out_tmp.size()) return false;
            t.dst.file = S::File::kTemp, t.dst.index = out_tmp[t.dst.index];
        } else if (t.dst.file == S::File::kTemp) {
            t.dst.index += tbase;
            if (t.dst.rel != S::kNoRel) t.dst.rel += tbase;
        }
        for (S::Src& s : t.src) {
            if (s.file == S::File::kInput) {
                if (s.rel != S::kNoRel || s.index >= in_map.size()) return false;
                const S::Src& r = in_map[s.index];
                uint8_t sw = 0;
                for (uint8_t c = 0; c < 4; ++c) sw |= static_cast<uint8_t>(S::swz_comp(r.swizzle, S::swz_comp(s.swizzle, c)) << 2 * c);
                s.file = r.file, s.buf = r.buf, s.index = r.index, s.swizzle = sw;
                continue;
            } else if (s.file == S::File::kOutput) {
                return false;
            } else if (s.file == S::File::kTemp) {
                s.index += tbase;
            }
            if (s.file != S::File::kNone && s.file != S::File::kInput && s.rel != S::kNoRel) s.rel += tbase;
        }
        if (!m.code.push(t)) return false;
    }
    if (wrap) m.emit(Op::kBreak), m.emit(Op::kEndLoop);
    return true;
}

// dst = sign(v) floor(|v| + 1/2), the software pipe's iround
void round_away(S::Module& m, uint32_t dst, uint32_t v, uint32_t tmp, S::Src half) {
    m.emit(Op::kAdd, S::rdst(dst), S::abs(S::rsrc(v)), half);
    m.emit(Op::kFloor, S::rdst(dst), S::rsrc(dst));
    m.emit(Op::kSlt, S::rdst(tmp), S::rsrc(v), S::msrc(m.imm_f(0.0f, 0.0f, 0.0f, 0.0f)));
    m.emit(Op::kSel, S::rdst(dst), S::rsrc(tmp), S::neg(S::rsrc(dst)), S::rsrc(dst));
}

} // namespace

void line_vs_params(const pipe::Viewport& vp, float width, uint32_t* w, uint32_t instance) {
    const float sx = vp.w * 0.5f, sy = vp.h * 0.5f;
    w[0] = bits(sx), w[1] = bits(sy), w[2] = bits(vp.x + sx), w[3] = bits(vp.y + sy);
    w[4] = bits(1.0f / sx), w[5] = bits(1.0f / sy), w[6] = bits((width < 1.0f ? 1.0f : width) * 0.5f), w[7] = instance;
}

bool line_vs(const S::Module& vs, const LineVs& o, S::Module& m) {
    m = S::Module{};
    if (vs.stage != S::Stage::kVertex || !m.copy_header(vs)) return false;
    for (const S::Io& io : vs.inputs)
        if (io.sem == S::Sem::kGeneric ? io.index >= kLineVidLoc : io.sem != S::Sem::kVertexId && io.sem != S::Sem::kInstanceId)
            return false;
    for (const S::ConstBuf& cb : vs.cbufs)
        if (cb.binding == o.binding) return false;
    uint32_t pos = S::kNoRel;
    for (uint32_t i = 0; i < vs.outputs.size(); ++i) {
        const S::Sem s = vs.outputs[i].sem;
        if (s == S::Sem::kLayer || s == S::Sem::kViewport || s == S::Sem::kClipDist || s == S::Sem::kCullDist) return false;
        if (s == S::Sem::kGeneric && vs.outputs[i].index == kLineSegVarying) return false;
        if (s == S::Sem::kPosition) pos = i;
    }
    if (pos == S::kNoRel || vs.outputs.size() + 1 > S::kMaxIo || vs.inputs.size() * 2 + 1 > S::kMaxIo) return false;
    // the end's run has temps and arrays of its own
    const uint32_t T = vs.temps;
    m.temp(T);
    for (const S::TempArray& a : vs.arrays) m.array(a.first + T, a.len);
    // the inputs anew: generic ones at the start's and the end's location, the ids
    gpu::Vec<S::Src> amap, bmap;
    gpu::Vec<uint32_t> oa, ob;
    uint32_t vid[2] = {S::kNoRel, S::kNoRel};
    m.inputs.clear();
    for (uint32_t i = 0; i < vs.inputs.size(); ++i) {
        const S::Io& io = vs.inputs[i];
        S::Src a, b;
        if (io.sem == S::Sem::kInstanceId) {
            a = b = S::csrc(o.binding, 1, S::swz_rep(3));
        } else if (io.sem == S::Sem::kVertexId) {
            for (uint32_t e = 0; e < 2; ++e)
                if (vid[e] == S::kNoRel) vid[e] = m.input(S::Sem::kGeneric, static_cast<uint8_t>(kLineVidLoc | (e ? kLineEndLoc : 0)), S::Interp::kSmooth, 0x1);
        } else {
            a = S::isrc(m.input(S::Sem::kGeneric, io.index, S::Interp::kSmooth, io.mask));
            b = i < 64 && (o.same >> i & 1) ? a : S::isrc(m.input(S::Sem::kGeneric, static_cast<uint8_t>(io.index | kLineEndLoc), S::Interp::kSmooth, io.mask));
        }
        if (!amap.push(a) || !bmap.push(b)) return false;
    }
    // the ids as integers
    if (vid[0] != S::kNoRel) {
        const uint32_t t = m.temp();
        for (uint32_t e = 0; e < 2; ++e) m.emit(Op::kF2I, S::rdst(t, static_cast<uint8_t>(1u << e)), S::isrc(vid[e], S::swz_rep(0)));
        for (uint32_t i = 0; i < vs.inputs.size(); ++i)
            if (vs.inputs[i].sem == S::Sem::kVertexId) amap[i] = S::rsrc(t, S::swz_rep(0)), bmap[i] = S::rsrc(t, S::swz_rep(1));
    }
    const uint32_t corner = m.input(S::Sem::kGeneric, kLineCornerLoc, S::Interp::kSmooth, 0x1);
    const uint32_t seg = m.output(S::Sem::kGeneric, kLineSegVarying);
    m.cbuf(o.binding, kLineVsVec4s);
    for (uint32_t i = 0; i < vs.outputs.size(); ++i)
        if (!oa.push(m.temp()) || !ob.push(m.temp())) return false;
    if (!inline_run(vs, m, 0, amap, oa) || !inline_run(vs, m, T, bmap, ob)) return false;

    const S::Src c0 = S::csrc(o.binding, 0), c1 = S::csrc(o.binding, 1);
    const S::Src pa = S::rsrc(oa[pos]), pb = S::rsrc(ob[pos]);
    const uint32_t k01 = m.imm_f(0.0f, 1.0f, 0.5f, -1.0f), ksg = m.imm_f(1.0f, -1.0f, 1.0f, -1.0f);
    const S::Src zero = S::msrc(k01, S::swz_rep(0)), one = S::msrc(k01, S::swz_rep(1)), half = S::msrc(k01, S::swz_rep(2));
    const uint32_t da = m.temp(), db = m.temp(), t = m.temp(), c = m.temp(), x = m.temp(), lo = m.temp(), hi = m.temp(), rj = m.temp();
    // Plane distances of both ends, (x + w, w - x, y + w, w - y), then (near, far, w - min, w - min); a segment
    // outside one plane is rejected, else clipped to [lo, hi] along it (the software pipe's line_prim)
    for (uint32_t g = 0; g < 2; ++g) {
        for (uint32_t e = 0; e < 2; ++e) {
            const S::Src p = e ? pb : pa;
            const uint32_t d = e ? db : da;
            if (!g) {
                m.emit(Op::kMad, S::rdst(d), S::swizzled(p, S::swz(0, 0, 1, 1)), S::msrc(ksg), rep(p, 3));
                continue;
            }
            if (o.zclip && o.halfz) m.emit(Op::kMov, S::rdst(d, 0x1), rep(p, 2));
            else if (o.zclip) m.emit(Op::kAdd, S::rdst(d, 0x1), rep(p, 2), rep(p, 3));
            if (o.zclip) m.emit(Op::kAdd, S::rdst(d, 0x2), rep(p, 3), S::neg(rep(p, 2)));
            else m.emit(Op::kMov, S::rdst(d, 0x3), one);
            m.emit(Op::kAdd, S::rdst(d, 0xc), rep(p, 3), S::msrc(m.imm_f(-kWMin, -kWMin, -kWMin, -kWMin)));
        }
        m.emit(Op::kMax, S::rdst(x), S::rsrc(da), S::rsrc(db));
        m.emit(Op::kSlt, S::rdst(x), S::rsrc(x), zero);
        m.emit(Op::kSel, S::rdst(x), S::rsrc(x), one, zero);
        if (g) m.emit(Op::kMax, S::rdst(rj), S::rsrc(rj), S::rsrc(x));
        else m.emit(Op::kMov, S::rdst(rj), S::rsrc(x));
        m.emit(Op::kAdd, S::rdst(c), S::rsrc(da), S::neg(S::rsrc(db)));
        m.emit(Op::kDiv, S::rdst(c), S::rsrc(da), S::rsrc(c));
        m.emit(Op::kSlt, S::rdst(x), S::rsrc(da), zero);
        m.emit(Op::kSel, S::rdst(x), S::rsrc(x), S::rsrc(c), zero);
        if (g) m.emit(Op::kMax, S::rdst(lo), S::rsrc(lo), S::rsrc(x));
        else m.emit(Op::kMov, S::rdst(lo), S::rsrc(x));
        m.emit(Op::kSlt, S::rdst(x), S::rsrc(db), zero);
        m.emit(Op::kSel, S::rdst(x), S::rsrc(x), S::rsrc(c), one);
        if (g) m.emit(Op::kMin, S::rdst(hi), S::rsrc(hi), S::rsrc(x));
        else m.emit(Op::kMov, S::rdst(hi), S::rsrc(x));
    }
    // t.x = start parameter, t.y = end parameter; rj.x > 0 rejects
    m.emit(Op::kMax, S::rdst(lo, 0x3), S::rsrc(lo), S::rsrc(lo, S::swz(2, 3, 2, 3)));
    m.emit(Op::kMax, S::rdst(t, 0x1), rs(lo, 0), rs(lo, 1));
    m.emit(Op::kMin, S::rdst(hi, 0x3), S::rsrc(hi), S::rsrc(hi, S::swz(2, 3, 2, 3)));
    m.emit(Op::kMin, S::rdst(t, 0x2), rs(hi, 0), rs(hi, 1));
    m.emit(Op::kMax, S::rdst(rj, 0x3), S::rsrc(rj), S::rsrc(rj, S::swz(2, 3, 2, 3)));
    m.emit(Op::kMax, S::rdst(rj, 0x1), rs(rj, 0), rs(rj, 1));
    m.emit(Op::kSlt, S::rdst(x, 0x1), rs(t, 0), rs(t, 1));
    m.emit(Op::kSel, S::rdst(x, 0x1), rs(x, 0), zero, one);
    m.emit(Op::kMax, S::rdst(rj, 0x1), rs(rj, 0), rs(x, 0));
    // clipped: lo.zw / hi.zw say whether the start / end moved
    m.emit(Op::kSlt, S::rdst(lo, 0x4), zero, rs(t, 0));
    m.emit(Op::kSlt, S::rdst(hi, 0x4), rs(t, 1), one);
    // a + (b - a) t of each value at the clipped ends, else the end
    auto lerp = [&](uint32_t dst, S::Src a, S::Src b, uint32_t at, uint32_t moved, uint8_t mask) {
        m.emit(Op::kAdd, S::rdst(x, mask), b, S::neg(a));
        m.emit(Op::kMul, S::rdst(x, mask), S::rsrc(x), rs(t, static_cast<uint8_t>(at)));
        m.emit(Op::kAdd, S::rdst(x, mask), S::rsrc(x), a);
        m.emit(Op::kSel, S::rdst(dst, mask), rs(moved, 2), S::rsrc(x), at ? b : a);
    };
    const uint32_t q0 = m.temp(), q1 = m.temp(), w = m.temp(), r = m.temp();
    lerp(q0, pa, pb, 0, lo, 0xf);
    lerp(q1, pa, pb, 1, hi, 0xf);
    // window positions (o + c (1 / w) s) w.xy start, w.zw end, clamped and on the grid; 1 / w divided, as reciprocals
    // may be approximate, and window positions on a tie of the grid snap either way
    m.emit(Op::kDiv, S::rdst(x, 0x1), one, rs(q0, 3));
    m.emit(Op::kDiv, S::rdst(x, 0x2), one, rs(q1, 3));
    m.emit(Op::kMul, S::rdst(w, 0x3), S::rsrc(q0), rs(x, 0));
    m.emit(Op::kMul, S::rdst(w, 0xc), S::rsrc(q1, S::swz(0, 1, 0, 1)), rs(x, 1));
    m.emit(Op::kMul, S::rdst(w), S::rsrc(w), S::swizzled(c0, S::swz(0, 1, 0, 1)));
    m.emit(Op::kAdd, S::rdst(w), S::rsrc(w), S::swizzled(c0, S::swz(2, 3, 2, 3)));
    const uint32_t kc = m.imm_f(kSnapMax, -kSnapMax, 0.0f, 0.0f);
    m.emit(Op::kMin, S::rdst(w), S::rsrc(w), S::msrc(kc, S::swz_rep(0)));
    m.emit(Op::kMax, S::rdst(w), S::rsrc(w), S::msrc(kc, S::swz_rep(1)));
    const float grid = static_cast<float>(1u << (o.subpixel_bits >= 1 && o.subpixel_bits <= 7 ? o.subpixel_bits : 8));
    const uint32_t kg = m.imm_f(grid, 1.0f / grid, 0.0f, 0.0f);
    m.emit(Op::kMul, S::rdst(x), S::rsrc(w), S::msrc(kg, S::swz_rep(0)));
    round_away(m, w, x, r, half);
    m.emit(Op::kMul, S::rdst(w), S::rsrc(w), S::msrc(kg, S::swz_rep(1)));
    m.emit(Op::kMov, S::odst(seg), S::rsrc(w));

    // corner: e.x end, e.y side (quads: c = end + 2 side), as booleans
    const uint32_t e = m.temp();
    if (o.quad) {
        m.emit(Op::kMul, S::rdst(e, 0x3), S::isrc(corner, S::swz_rep(0)), half);
        m.emit(Op::kFract, S::rdst(e, 0x1), rs(e, 0));
        m.emit(Op::kAdd, S::rdst(e, 0x1), rs(e, 0), rs(e, 0));
        m.emit(Op::kFloor, S::rdst(e, 0x2), rs(e, 1));
        m.emit(Op::kSlt, S::rdst(e, 0x3), half, S::rsrc(e));
    } else {
        m.emit(Op::kSlt, S::rdst(e, 0x1), half, S::isrc(corner, S::swz_rep(0)));
    }
    const S::Src end = rs(e, 0);
    // quads: k.x = the corner's t along the clipped segment, k.y = its 1 / w, k.z = its clip parameter, k.w = its w
    const uint32_t k = m.temp();
    if (o.quad) {
        // u = unit direction, n = normal times (half width + 1); no length rejects
        const uint32_t d = m.temp(), n = m.temp(), p = m.temp();
        m.emit(Op::kAdd, S::rdst(d, 0x3), S::rsrc(w, S::swz(2, 3, 2, 3)), S::neg(S::rsrc(w)));
        m.emit(Op::kDp2, S::rdst(d, 0x4), S::rsrc(d), S::rsrc(d));
        m.emit(Op::kSeq, S::rdst(x, 0x1), rs(d, 2), zero);
        m.emit(Op::kSel, S::rdst(x, 0x1), rs(x, 0), one, zero);
        m.emit(Op::kMax, S::rdst(rj, 0x1), rs(rj, 0), rs(x, 0));
        m.emit(Op::kSqrt, S::rdst(d, 0x4), rs(d, 2));
        m.emit(Op::kDiv, S::rdst(d, 0x3), S::rsrc(d), rs(d, 2));
        m.emit(Op::kAdd, S::rdst(x, 0x1), S::swizzled(c1, S::swz_rep(2)), one);
        m.emit(Op::kMul, S::rdst(n, 0x3), S::rsrc(d, S::swz(1, 0, 1, 0)), rs(x, 0));
        m.emit(Op::kMov, S::rdst(n, 0x1), S::neg(rs(n, 0)));
        // 1 / w (iw.x start, iw.y end) and normalized z (iw.z start, iw.w end) of the clipped ends
        const uint32_t iw = m.temp();
        m.emit(Op::kDiv, S::rdst(iw, 0x1), one, rs(q0, 3));
        m.emit(Op::kDiv, S::rdst(iw, 0x2), one, rs(q1, 3));
        m.emit(Op::kMul, S::rdst(iw, 0x4), rs(q0, 2), rs(iw, 0));
        m.emit(Op::kMul, S::rdst(iw, 0x8), rs(q1, 2), rs(iw, 1));
        // window corner: end + u or start - u, then -n (right) or +n (left), on the grid; not past an end where 1 / w
        // falls below 1/64 of the end's (w > 0 clip) or, with clipped quads, the depth leaves the clip range
        const bool zcut = o.zclip && !o.zclamped;
        const uint32_t zt = m.temp(), kh = m.imm_f(1.0f / 64.0f, o.halfz ? 0.0f : -1.0f, 1.0f, 0.0f);
        m.emit(Op::kSel, S::rdst(x, 0x3), end, S::rsrc(d), S::neg(S::rsrc(d)));
        m.emit(Op::kDiv, S::rdst(zt, 0x1), one, rs(d, 2));
        m.emit(Op::kAdd, S::rdst(zt, 0x2), rs(zt, 0), one);
        m.emit(Op::kSel, S::rdst(zt, 0x1), end, rs(zt, 1), S::neg(rs(zt, 0)));
        m.emit(Op::kAdd, S::rdst(zt, 0x2), rs(iw, 1), S::neg(rs(iw, 0)));
        m.emit(Op::kMad, S::rdst(zt, 0x2), rs(zt, 0), rs(zt, 1), rs(iw, 0));
        m.emit(Op::kSel, S::rdst(zt, 0x4), end, rs(iw, 1), rs(iw, 0));
        m.emit(Op::kMul, S::rdst(zt, 0x4), rs(zt, 2), S::msrc(kh, S::swz_rep(0)));
        m.emit(Op::kSlt, S::rdst(zt, 0x8), rs(zt, 1), rs(zt, 2));
        if (zcut) {
            m.emit(Op::kAdd, S::rdst(zt, 0x2), rs(iw, 3), S::neg(rs(iw, 2)));
            m.emit(Op::kMad, S::rdst(zt, 0x1), rs(zt, 0), rs(zt, 1), rs(iw, 2));
            m.emit(Op::kSlt, S::rdst(zt, 0x2), rs(zt, 0), S::msrc(kh, S::swz_rep(1)));
            m.emit(Op::kSlt, S::rdst(zt, 0x4), S::msrc(kh, S::swz_rep(2)), rs(zt, 0));
            // or by selects: booleans only as conditions on cores without integers
            m.emit(Op::kSel, S::rdst(zt, 0x8), rs(zt, 3), one, zero);
            m.emit(Op::kSel, S::rdst(zt, 0x8), rs(zt, 1), one, rs(zt, 3));
            m.emit(Op::kSel, S::rdst(zt, 0x8), rs(zt, 2), one, rs(zt, 3));
        }
        m.emit(Op::kSel, S::rdst(x, 0x3), rs(zt, 3), zero, S::rsrc(x));
        m.emit(Op::kSel, S::rdst(p, 0x3), end, S::rsrc(w, S::swz(2, 3, 2, 3)), S::rsrc(w));
        m.emit(Op::kAdd, S::rdst(p, 0x3), S::rsrc(p), S::rsrc(x));
        m.emit(Op::kSel, S::rdst(x, 0x3), rs(e, 1), S::rsrc(n), S::neg(S::rsrc(n)));
        m.emit(Op::kAdd, S::rdst(p, 0x3), S::rsrc(p), S::rsrc(x));
        m.emit(Op::kMul, S::rdst(x), S::rsrc(p, S::swz(0, 1, 0, 1)), S::msrc(kg, S::swz_rep(0)));
        round_away(m, p, x, r, half);
        m.emit(Op::kMul, S::rdst(p, 0x3), S::rsrc(p), S::msrc(kg, S::swz_rep(1)));
        // the corner's t = (p - start).u / length (GL 4.6 equation 14.5); 1 / w and window z are linear in t, the
        // values at the clip parameter t (1 / w end) / (1 / w corner)
        m.emit(Op::kAdd, S::rdst(x, 0x3), S::rsrc(p), S::neg(S::rsrc(w)));
        m.emit(Op::kDp2, S::rdst(k, 0x1), S::rsrc(x), S::rsrc(d));
        m.emit(Op::kDiv, S::rdst(k, 0x1), rs(k, 0), rs(d, 2));
        m.emit(Op::kAdd, S::rdst(x, 0x1), rs(iw, 1), S::neg(rs(iw, 0)));
        m.emit(Op::kMad, S::rdst(k, 0x2), rs(k, 0), rs(x, 0), rs(iw, 0));
        m.emit(Op::kMul, S::rdst(x, 0x1), rs(k, 0), rs(iw, 1));
        m.emit(Op::kDiv, S::rdst(k, 0x4), rs(x, 0), rs(k, 1));
        m.emit(Op::kDiv, S::rdst(k, 0x8), one, rs(k, 1));
        m.emit(Op::kAdd, S::rdst(x, 0x1), rs(iw, 3), S::neg(rs(iw, 2)));
        m.emit(Op::kMad, S::rdst(iw, 0x4), rs(k, 0), rs(x, 0), rs(iw, 2));
        // the grid may leave such a corner just past the plane
        if (zcut) {
            m.emit(Op::kMax, S::rdst(iw, 0x4), rs(iw, 2), S::msrc(kh, S::swz_rep(1)));
            m.emit(Op::kMin, S::rdst(iw, 0x4), rs(iw, 2), S::msrc(kh, S::swz_rep(2)));
        }
        // clip position of the corner at its own z and w
        m.emit(Op::kAdd, S::rdst(p, 0x3), S::rsrc(p), S::neg(S::swizzled(c0, S::swz(2, 3, 2, 3))));
        m.emit(Op::kMul, S::rdst(p, 0x3), S::rsrc(p), c1);
        m.emit(Op::kMul, S::rdst(p, 0x3), S::rsrc(p), rs(k, 3));
        m.emit(Op::kMul, S::rdst(p, 0x4), rs(iw, 2), rs(k, 3));
        m.emit(Op::kMov, S::rdst(p, 0x8), rs(k, 3));
        m.emit(Op::kSlt, S::rdst(x, 0x1), zero, rs(rj, 0));
        m.emit(Op::kSel, S::odst(pos), rs(x, 0), S::msrc(k01, S::swz(0, 0, 0, 3)), S::rsrc(p));
    } else {
        m.emit(Op::kSel, S::odst(pos), end, pb, pa);
    }
    for (uint32_t i = 0; i < vs.outputs.size(); ++i) {
        const S::Io& io = vs.outputs[i];
        if (i == pos || io.sem == S::Sem::kPointSize) continue;
        if (i < 64 && (o.flat >> i & 1)) {
            m.emit(Op::kMov, S::odst(i, io.mask), S::rsrc(o.first ? oa[i] : ob[i]));
            continue;
        }
        if (!o.quad) {
            m.emit(Op::kSel, S::odst(i, io.mask), end, S::rsrc(ob[i]), S::rsrc(oa[i]));
            continue;
        }
        lerp(r, S::rsrc(oa[i]), S::rsrc(ob[i]), 0, lo, io.mask);
        lerp(c, S::rsrc(oa[i]), S::rsrc(ob[i]), 1, hi, io.mask);
        m.emit(Op::kAdd, S::rdst(x, io.mask), S::rsrc(c), S::neg(S::rsrc(r)));
        m.emit(Op::kMad, S::odst(i, io.mask), S::rsrc(x), rs(k, io.interp == S::Interp::kNoPerspective ? 0 : 2), S::rsrc(r));
    }
    return !m.failed();
}

void line_fs_params(uint32_t factor, uint32_t pattern, float width, uint32_t* w) {
    const uint32_t f = factor ? factor : 1u;
    for (uint32_t i = 0; i < 16; ++i) w[i] = bits(pattern >> i & 1u ? 1.0f : 0.0f);
    w[16] = bits(static_cast<float>(f)), w[17] = bits(1.0f / static_cast<float>(f));
    w[18] = bits((width < 1.0f ? 1.0f : width) * 0.5f), w[19] = 0;
}

namespace {

struct FsCtx {
    uint16_t bind;
    bool quad, stipple;
};

// dst.x = pattern bit of the integer in idx.x (0 to 15) as 0.0 / 1.0: compared with each index, no integers
void pattern_bit(S::Module& o, uint16_t bind, uint32_t dst, S::Src idx, uint32_t tmp) {
    o.emit(Op::kMov, S::rdst(dst), S::msrc(o.imm_f(0.0f, 0.0f, 0.0f, 0.0f)));
    for (uint32_t j = 0; j < 4; ++j) {
        const float b = static_cast<float>(4 * j);
        o.emit(Op::kSeq, S::rdst(tmp), idx, S::msrc(o.imm_f(b, b + 1.0f, b + 2.0f, b + 3.0f)));
        o.emit(Op::kSel, S::rdst(dst), S::rsrc(tmp), S::csrc(bind, j), S::rsrc(dst));
    }
    o.emit(Op::kDp4, S::rdst(dst, 0x1), S::rsrc(dst), S::msrc(o.imm_f(1.0f, 1.0f, 1.0f, 1.0f)));
}

// idx.x = q - 16 floor(q / 16)
void mod16(S::Module& o, uint32_t idx, S::Src q) {
    o.emit(Op::kMul, S::rdst(idx, 0x1), q, S::msrc(o.imm_f(0.0625f, 0.0625f, 0.0625f, 0.0625f)));
    o.emit(Op::kFloor, S::rdst(idx, 0x1), rs(idx, 0));
    o.emit(Op::kMad, S::rdst(idx, 0x1), rs(idx, 0), S::msrc(o.imm_f(-16.0f, -16.0f, -16.0f, -16.0f)), q);
}

uint32_t line_cov(S::Module& o, const void* ctx) {
    const FsCtx& x = *static_cast<const FsCtx*>(ctx);
    o.cbuf(x.bind, kLineFsVec4s);
    const uint32_t fci = o.input(S::Sem::kFragCoord, 0, S::Interp::kSmooth, 0x3);
    const uint32_t sgi = o.input(S::Sem::kGeneric, kLineSegVarying, S::Interp::kFlat, 0xf);
    const S::Src fc = S::isrc(fci), sg = S::isrc(sgi), c4 = S::csrc(x.bind, 4);
    const uint32_t kh = o.imm_f(0.5f, -0.5f, 0.0f, 1.0f);
    const S::Src half = S::msrc(kh, S::swz_rep(0)), zero = S::msrc(kh, S::swz_rep(2)), one = S::msrc(kh, S::swz_rep(3));
    const uint32_t cov = o.temp(), d = o.temp(), p = o.temp(), a = o.temp(), s = o.temp(), k = o.temp(), b = o.temp(), tmp = o.temp();
    if (!x.quad) {
        // the pixel's counter (k - first) step along the major axis of the snapped ends (geom_rules line_span)
        o.emit(Op::kAdd, S::rdst(d, 0x3), S::swizzled(sg, S::swz(2, 3, 2, 3)), S::neg(sg));
        o.emit(Op::kSlt, S::rdst(d, 0x4), S::abs(rep(S::rsrc(d), 0)), S::abs(rep(S::rsrc(d), 1)));
        o.emit(Op::kSel, S::rdst(a, 0x7), rs(d, 2), S::swizzled(sg, S::swz(1, 3, 1, 1)), S::swizzled(sg, S::swz(0, 2, 0, 0)));
        o.emit(Op::kSel, S::rdst(a, 0x4), rs(d, 2), rep(fc, 1), rep(fc, 0));
        o.emit(Op::kAdd, S::rdst(a, 0x4), rs(a, 2), S::msrc(kh, S::swz_rep(1)));
        // step > 0: first = ceil(a - 129 / 256); else floor(a - 1 / 2)
        o.emit(Op::kSlt, S::rdst(s, 0x1), rs(a, 0), rs(a, 1));
        o.emit(Op::kAdd, S::rdst(p, 0x1), rs(a, 0), S::msrc(o.imm_f(-129.0f / 256.0f, 0.0f, 0.0f, 0.0f), S::swz_rep(0)));
        o.emit(Op::kCeil, S::rdst(p, 0x1), rs(p, 0));
        o.emit(Op::kAdd, S::rdst(p, 0x2), rs(a, 0), S::msrc(kh, S::swz_rep(1)));
        o.emit(Op::kFloor, S::rdst(p, 0x2), rs(p, 1));
        o.emit(Op::kSel, S::rdst(p, 0x1), rs(s, 0), rs(p, 0), rs(p, 1));
        o.emit(Op::kAdd, S::rdst(p, 0x1), rs(a, 2), S::neg(rs(p, 0)));
        o.emit(Op::kSel, S::rdst(p, 0x1), rs(s, 0), rs(p, 0), S::neg(rs(p, 0)));
        if (!x.stipple) {
            o.emit(Op::kMov, S::rdst(cov, 0x1), one);
            return cov;
        }
        // bit floor(i / factor) & 15 of the pattern; i + 1/2 keeps the quotient off the integers
        o.emit(Op::kAdd, S::rdst(p, 0x1), rs(p, 0), half);
        o.emit(Op::kMul, S::rdst(p, 0x1), rs(p, 0), rep(c4, 1));
        o.emit(Op::kFloor, S::rdst(p, 0x1), rs(p, 0));
        mod16(o, k, rs(p, 0));
        pattern_bit(o, x.bind, cov, rs(k, 0), tmp);
        return cov;
    }
    // Coverage of the pixel square in the frame of the line (the software pipe's line_coverage): across [-hw, hw],
    // along [0, length]
    o.emit(Op::kAdd, S::rdst(d, 0x3), S::swizzled(sg, S::swz(2, 3, 2, 3)), S::neg(sg));
    o.emit(Op::kDp2, S::rdst(d, 0x4), S::rsrc(d), S::rsrc(d));
    o.emit(Op::kSqrt, S::rdst(d, 0x4), rs(d, 2));
    o.emit(Op::kDiv, S::rdst(d, 0x3), S::rsrc(d), rs(d, 2));
    o.emit(Op::kAdd, S::rdst(p, 0x3), fc, S::neg(sg));
    o.emit(Op::kDp2, S::rdst(p, 0x4), S::rsrc(p), S::rsrc(d));
    o.emit(Op::kMul, S::rdst(a, 0x3), S::rsrc(p, S::swz(1, 0, 1, 0)), S::rsrc(d));
    o.emit(Op::kAdd, S::rdst(p, 0x8), rs(a, 0), S::neg(rs(a, 1)));
    // across: min(d + 1/2, hw) - max(d - 1/2, -hw), saturated
    o.emit(Op::kAdd, S::rdst(a, 0x3), rs(p, 3), S::msrc(kh));
    o.emit(Op::kMin, S::rdst(a, 0x1), rs(a, 0), rep(c4, 2));
    o.emit(Op::kMax, S::rdst(a, 0x2), rs(a, 1), S::neg(rep(c4, 2)));
    S::Inst& ac = o.emit(Op::kAdd, S::rdst(a, 0x4), rs(a, 0), S::neg(rs(a, 1)));
    ac.dst.sat = true;
    // along: [lo, hi] = [max(c - 1/2, 0), min(c + 1/2, length)]
    o.emit(Op::kAdd, S::rdst(s, 0x3), rs(p, 2), S::msrc(kh, S::swz(1, 0, 1, 0)));
    o.emit(Op::kMax, S::rdst(s, 0x1), rs(s, 0), zero);
    o.emit(Op::kMin, S::rdst(s, 0x2), rs(s, 1), rs(d, 2));
    if (!x.stipple) {
        o.emit(Op::kAdd, S::rdst(s, 0x4), rs(s, 1), S::neg(rs(s, 0)));
        o.emit(Op::kMax, S::rdst(s, 0x4), rs(s, 2), zero);
    } else {
        // the at most two pattern units k0, k0 + 1 the range meets, each weighted by its share
        o.emit(Op::kMul, S::rdst(k, 0x1), rs(s, 0), rep(c4, 1));
        o.emit(Op::kFloor, S::rdst(k, 0x1), rs(k, 0));
        o.emit(Op::kAdd, S::rdst(k, 0x2), rs(k, 0), one);
        o.emit(Op::kMul, S::rdst(k, 0x4), rs(k, 1), rep(c4, 0));
        o.emit(Op::kMin, S::rdst(b, 0x1), rs(k, 2), rs(s, 1));
        o.emit(Op::kAdd, S::rdst(b, 0x1), rs(b, 0), S::neg(rs(s, 0)));
        o.emit(Op::kAdd, S::rdst(b, 0x2), rs(s, 1), S::neg(rs(k, 2)));
        o.emit(Op::kMax, S::rdst(s, 0xc), S::rsrc(b, S::swz(0, 0, 0, 1)), zero);
        mod16(o, b, rs(k, 0));
        pattern_bit(o, x.bind, p, rs(b, 0), tmp);
        mod16(o, b, rs(k, 1));
        pattern_bit(o, x.bind, k, rs(b, 0), tmp);
        o.emit(Op::kMul, S::rdst(s, 0x4), rs(p, 0), rs(s, 2));
        o.emit(Op::kMad, S::rdst(s, 0x4), rs(k, 0), rs(s, 3), rs(s, 2));
    }
    o.emit(Op::kMul, S::rdst(cov, 0x1), rs(a, 2), rs(s, 2));
    return cov;
}

} // namespace

bool line_fs(const S::Module& in, bool quad, bool stipple, S::Module& out, uint16_t* b) {
    out = S::Module{};
    if (in.stage != S::Stage::kFragment || !out.copy_header(in)) return false;
    for (const S::Io& io : in.inputs)
        if (io.sem == S::Sem::kGeneric && io.index == kLineSegVarying) return false;
    uint16_t bind = 0;
    for (const S::ConstBuf& cb : in.cbufs)
        if (cb.binding >= bind) bind = static_cast<uint16_t>(cb.binding + 1);
    *b = bind;
    const FsCtx ctx{bind, quad, stipple};
    CovVariant cv;
    cv.front_true = true, cv.scale = quad, cv.kill = quad || stipple;
    return coverage_variant(in, out, cv, line_cov, &ctx);
}

} // namespace gpu::core::util
