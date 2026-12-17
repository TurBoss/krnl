// Depth and stencil test of a fragment shader in the shader itself
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/fragtest.h"

namespace gpu::shader {

namespace {

using Cmp = abi::PipeCompare;
using Sop = abi::PipeStencilOp;

constexpr uint8_t kX = swz_rep(0), kY = swz_rep(1), kZ = swz_rep(2);

struct Writer {
    const FragmentTests& t;
    Module& m;
    uint32_t pos = 0, face = 0, layer = 0, sample = 0, view = 0; // inputs

    Src num(uint32_t v) { return msrc(m.imm_u(v, v, v, v), kX); }
    Src real(float v) { return msrc(m.imm_f(v, v, v, v), kX); }
    Src state(uint32_t k, uint8_t s) { return csrc(t.state, t.first + k, s); }
    Src op(Op o, Src a, Src b = {}, Src c = {}) {
        const uint32_t r = m.temp();
        m.emit(o, rdst(r, 0x1), a, b, c);
        return rsrc(r, kX);
    }

    void inputs() {
        pos = m.input(Sem::kFragCoord);
        if (t.stencil) face = m.input(Sem::kFrontFace);
        if (t.layered) layer = m.input(Sem::kLayer, 0, Interp::kFlat);
        if (t.samples > 1) sample = m.input(Sem::kSampleId, 0, Interp::kFlat);
        if (t.ranges > 1) view = m.input(Sem::kViewport, 0, Interp::kFlat);
        m.cbuf(t.state, t.first + test_state_vec4s(t.ranges));
        if (t.depth || t.stencil) m.image(t.unit, target(), TexRet::kUint, true);
        if (t.count) m.sbuf(t.unit, true);
    }
    TexTarget target() const {
        if (t.samples > 1) return t.layered ? TexTarget::k2DMSArray : TexTarget::k2DMS;
        return t.layered ? TexTarget::k2DArray : TexTarget::k2D;
    }

    Src compare(Cmp f, Src a, Src b, bool real) {
        const Op lt = real ? Op::kSlt : Op::kULt, ge = real ? Op::kSge : Op::kUGe;
        switch (f) {
        case Cmp::kNever: return num(0);
        case Cmp::kLess: return op(lt, a, b);
        case Cmp::kEqual: return op(real ? Op::kSeq : Op::kIEq, a, b);
        case Cmp::kLessEqual: return op(ge, b, a);
        case Cmp::kGreater: return op(lt, b, a);
        case Cmp::kNotEqual: return op(real ? Op::kSne : Op::kINe, a, b);
        case Cmp::kGreaterEqual: return op(ge, a, b);
        default: return num(~0u);
        }
    }

    Src stencil_op(Sop o, Src s, Src ref) {
        switch (o) {
        case Sop::kZero: return num(0);
        case Sop::kReplace: return ref;
        case Sop::kIncrSat: return op(Op::kUMin, op(Op::kIAdd, s, num(1)), num(255));
        case Sop::kDecrSat: return op(Op::kISub, op(Op::kUMax, s, num(1)), num(1));
        case Sop::kInvert: return op(Op::kXor, s, num(255));
        case Sop::kIncrWrap: return op(Op::kAnd, op(Op::kIAdd, s, num(1)), num(255));
        case Sop::kDecrWrap: return op(Op::kAnd, op(Op::kISub, s, num(1)), num(255));
        default: return s;
        }
    }

    // Samples outside of the masks. mask: that of the shader, alpha: of its first colour
    void cover(const Src* mask, const Src* alpha) {
        const Src one = t.samples > 1 ? isrc(sample, kX) : num(0);
        if (mask || t.samples > 1) {
            const Src all = mask ? op(Op::kAnd, state(0, kZ), *mask) : state(0, kZ);
            m.emit(Op::kDemote, {}, op(Op::kIEq, op(Op::kAnd, op(Op::kUShr, all, one), num(1)), num(0)));
        }
        if (!alpha) return;
        const Src n = op(Op::kF2U, op(Op::kMad, *alpha, real(t.samples), real(0.5f)));
        m.emit(Op::kDemote, {}, op(Op::kUGe, one, n));
    }

    Src clamped(Src z) {
        if (!t.ranges) return op(Op::kMin, op(Op::kMax, z, real(0)), real(1));
        const uint32_t r = m.temp();
        m.emit(Op::kMov, rdst(r, 0x3), state(2, swz(0, 1, 0, 1)));
        for (uint32_t k = 1; k < t.ranges; ++k)
            m.emit(Op::kSel, rdst(r, 0x3), op(Op::kIEq, isrc(view, kX), num(k)), state(2 + k / 2, k & 1 ? swz(2, 3, 2, 3) : swz(0, 1, 0, 1)), rsrc(r));
        return op(Op::kMin, op(Op::kMax, z, rsrc(r, kX)), rsrc(r, kY));
    }

    // floor(z * (n - 1) + 0.5) for n = 2^depth_bits: z * n is exact, z * (n - 1) is not
    Src stored(Src z) {
        if (t.depth_bits == 32) return z;
        const Src s = op(Op::kMul, z, real(static_cast<float>(1u << t.depth_bits))), i = op(Op::kFloor, s), f = op(Op::kAdd, s, neg(i));
        const Src up = op(Op::kSge, op(Op::kAdd, f, real(-0.5f)), z), down = op(Op::kSlt, op(Op::kAdd, f, real(0.5f)), z);
        return op(Op::kIAdd, op(Op::kISub, op(Op::kF2U, i), up), down);
    }

    void test(Src depth) {
        if (t.depth || t.stencil) test_texel(depth);
        if (t.count) op(Op::kAtomG, num(8), num(1), num(1)), m.code.back().unit = t.unit;
    }

    void test_texel(Src depth) {
        const bool real = t.depth_bits == 32;
        const uint32_t at = m.temp(), old = m.temp(), now = m.temp();
        m.emit(Op::kF2I, rdst(at, 0x1), isrc(pos, kX));
        m.emit(Op::kF2I, rdst(at, 0x2), op(Op::kMul, op(Op::kAdd, isrc(pos, kY), neg(state(1, kY))), state(1, kX)));
        if (t.layered) m.emit(Op::kMov, rdst(at, 0x4), isrc(layer, kX));
        if (t.samples > 1) m.emit(Op::kMov, rdst(at, t.layered ? 0x8 : 0x4), isrc(sample, kX));
        m.emit(Op::kOrder);
        Inst& load = m.emit(Op::kLdImg, rdst(old, real ? 0x3 : 0x1), rsrc(at));
        load.unit = t.unit, load.target = target();

        const uint32_t bits = real ? 0 : (1u << t.depth_bits) - 1;
        const Src was = real ? rsrc(old, kX) : op(Op::kAnd, rsrc(old, kX), num(bits));
        Src z = was, near = num(~0u);
        if (t.depth) z = stored(clamped(depth)), near = compare(t.func, z, was, real);
        Src pass = near, s = real ? rsrc(old, kY) : t.depth_bits == 24 ? op(Op::kUShr, rsrc(old, kX), num(24)) : num(0);
        if (t.stencil) {
            const Src front = isrc(face, kX), w = op(Op::kSel, front, state(0, kX), state(0, kY));
            const Src ref = op(Op::kAnd, w, num(255)), mask = op(Op::kAnd, op(Op::kUShr, w, num(8)), num(255));
            const Src a = op(Op::kAnd, ref, mask), b = op(Op::kAnd, s, mask);
            Src ok[2], next[2];
            const uint32_t n = t.face[0] == t.face[1] ? 1 : 2;
            for (uint32_t k = 0; k < n; ++k) {
                const FragmentTests::Face& f = t.face[k];
                ok[k] = compare(f.func, a, b, false);
                const Src passed = op(Op::kSel, near, stencil_op(f.zpass, s, ref), stencil_op(f.zfail, s, ref));
                next[k] = op(Op::kSel, ok[k], passed, stencil_op(f.fail, s, ref));
            }
            const Src in = n > 1 ? op(Op::kSel, front, ok[0], ok[1]) : ok[0], to = n > 1 ? op(Op::kSel, front, next[0], next[1]) : next[0];
            pass = op(Op::kAnd, in, near);
            s = op(Op::kXor, s, op(Op::kAnd, op(Op::kXor, s, to), op(Op::kUShr, w, num(16))));
        }
        z = t.depth && t.depth_write ? op(Op::kSel, pass, z, was) : was;
        m.emit(Op::kMov, rdst(now), num(0));
        m.emit(Op::kMov, rdst(now, 0x1), t.depth_bits == 24 ? op(Op::kOr, z, op(Op::kShl, s, num(24))) : z);
        if (real) m.emit(Op::kMov, rdst(now, 0x2), s);
        Src other = op(Op::kINe, rsrc(now, kX), rsrc(old, kX));
        if (real) other = op(Op::kOr, other, op(Op::kINe, rsrc(now, kY), rsrc(old, kY)));
        m.emit(Op::kIf, {}, other);
        Inst& put = m.emit(Op::kStImg, {File::kNone, kMaskAll}, rsrc(at), rsrc(now));
        put.unit = t.unit, put.target = target();
        m.emit(Op::kEndIf);
        m.emit(Op::kDemote, {}, op(Op::kNot, pass));
    }
};

} // namespace

bool test_fragments(const Module& in, const FragmentTests& t, Module& out) {
    if (!out.copy_header(in)) return false;
    out.code.clear(), out.outputs.clear(), out.early_depth = false;
    // Depth is for the tests alone and so is the sample mask after the shader, which the tests then take from temps
    Vec<uint32_t> place;
    uint32_t depth = kNoRel, mask = kNoRel, alpha = kNoRel;
    for (const Io& o : in.outputs) {
        const bool z = o.sem == Sem::kDepth, sm = o.sem == Sem::kSampleMask && !t.early;
        const bool a = t.coverage && o.sem == Sem::kColor && !o.index;
        if (z || sm || a) (z ? depth : sm ? mask : alpha) = out.temp();
        if (!place.push(z ? depth : sm ? mask : static_cast<uint32_t>(out.outputs.size())) || (!(z || sm) && !out.outputs.push(o))) return false;
    }
    const auto moved = [&](uint32_t k) { return in.outputs[k].sem == Sem::kDepth || (in.outputs[k].sem == Sem::kSampleMask && !t.early); };
    const auto colour = [&](uint32_t k) { return alpha != kNoRel && in.outputs[k].sem == Sem::kColor && !in.outputs[k].index; };
    Writer w{t, out};
    w.inputs();
    const Src own = isrc(w.pos, kZ);
    const auto tests = [&] {
        const Src z = rsrc(depth, kX), sm = rsrc(mask, kX), a = rsrc(alpha, swz_rep(3));
        w.cover(mask != kNoRel ? &sm : nullptr, alpha != kNoRel ? &a : nullptr);
        w.test(depth != kNoRel && !t.early ? z : own);
    };
    if (t.early) tests();
    for (Inst i : in.code) {
        if (i.op == Op::kRet && !t.early) tests();
        const bool out_alpha = i.dst.file == File::kOutput && colour(i.dst.index) && i.dst.mask & 8;
        const uint32_t to = i.dst.index;
        if (i.dst.file == File::kOutput) {
            if (moved(to)) i.dst.file = File::kTemp;
            i.dst.index = place[to];
        }
        for (Src& s : i.src)
            if (s.file == File::kOutput) s.file = moved(s.index) ? File::kTemp : File::kOutput, s.index = place[s.index];
        out.code.push(i);
        if (out_alpha) out.emit(Op::kMov, rdst(alpha, 0x8), {File::kOutput, kSwzId, false, false, 0, 0, place[to], kNoRel});
    }
    if (!t.early) tests();
    return !out.failed();
}

} // namespace gpu::shader
