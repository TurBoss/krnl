// SPIR-V frontend: GLSL.std.450 extended instructions lowered to IR sequences
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/spirv/front.h"

namespace gpu::shader::spv {
namespace {

constexpr float kPi = 3.14159265358979f, kHalfPi = 1.57079632679490f, kQuarterPi = 0.785398163397448f;
constexpr float kLog2E = 1.44269504088896f, kLn2 = 0.693147180559945f;

} // namespace

// atan(x) for x >= 0 (Cephes atanf range reduction, ~1 ulp)
Src Front::atan_poly(const Src& ax, uint8_t n) {
    const Src big = op2(Op::kSgt, n, ax, imm_f(2.414213562373095f));
    const Src mid = op2(Op::kSgt, n, ax, imm_f(0.4142135623730950f));
    const Src xb = op2(Op::kDiv, n, imm_f(-1.0f), ax);
    const Src xm = op2(Op::kDiv, n, op2(Op::kAdd, n, ax, imm_f(-1.0f)), op2(Op::kAdd, n, ax, imm_f(1.0f)));
    const Src xr = op3(Op::kSel, n, big, xb, op3(Op::kSel, n, mid, xm, ax));
    const Src yo = op3(Op::kSel, n, big, imm_f(kHalfPi), op3(Op::kSel, n, mid, imm_f(kQuarterPi), imm_f(0.0f)));
    const Src z = op2(Op::kMul, n, xr, xr);
    Src p = op3(Op::kMad, n, z, imm_f(8.05374449538e-2f), imm_f(-1.38776856032e-1f));
    p = op3(Op::kMad, n, p, z, imm_f(1.99777106478e-1f));
    p = op3(Op::kMad, n, p, z, imm_f(-3.33329491539e-1f));
    p = op2(Op::kMul, n, p, z);
    const Src r = op3(Op::kMad, n, p, xr, xr);
    return op2(Op::kAdd, n, r, yo);
}

Src Front::atan2_core(const Src& y, const Src& x, uint8_t n) {
    const Src ay = op2(Op::kMul, n, abs(y), imm_f(1.0f)), ax = op2(Op::kMul, n, abs(x), imm_f(1.0f));
    const Src mn = op2(Op::kMin, n, ax, ay), mx = op2(Op::kMax, n, ax, ay);
    const Src q = op2(Op::kDiv, n, mn, mx);
    const Src t = op3(Op::kSel, n, op2(Op::kSeq, n, mx, imm_f(0.0f)), imm_f(0.0f), q);
    Src a = atan_poly(t, n);
    a = op3(Op::kSel, n, op2(Op::kSgt, n, ay, ax), op2(Op::kAdd, n, imm_f(kHalfPi), neg(a)), a);
    a = op3(Op::kSel, n, op2(Op::kSlt, n, x, imm_f(0.0f)), op2(Op::kAdd, n, imm_f(kPi), neg(a)), a);
    // copysign(a, y)
    return op2(Op::kOr, n, op2(Op::kAnd, n, a, imm_s(0x7fffffffu)), op2(Op::kAnd, n, y, imm_s(0x80000000u)));
}

Src Front::det(const Src* c, uint32_t n) {
    if (n == 2) {
        const Src t = op2(Op::kMul, 1, comp(c[0], 0), comp(c[1], 1));
        return op3(Op::kMad, 1, neg(comp(c[1], 0)), comp(c[0], 1), t);
    }
    auto det3 = [&](const Src& a, const Src& b, const Src& d, uint8_t sw, bool negate, const Dst& dst) {
        // dot(a, cross(b, d)) over the three rows selected by sw
        const Src bs = swizzled(b, sw), ds = swizzled(d, sw), as = swizzled(a, sw);
        const Src t = op2(Op::kMul, 3, swizzled(bs, swz(1, 2, 0, 0)), swizzled(ds, swz(2, 0, 1, 0)));
        const Src cr = op3(Op::kMad, 3, neg(swizzled(bs, swz(2, 0, 1, 0))), swizzled(ds, swz(1, 2, 0, 0)), t);
        emit(Op::kDp3, dst, negate ? neg(as) : as, cr);
    };
    if (n == 3) {
        const uint32_t r = temp();
        det3(c[0], c[1], c[2], kSwzId, false, rdst(r, 1));
        return rsrc(r);
    }
    // 4x4: expansion along column 0 with signed 3x3 minors
    static constexpr uint8_t kRows[4] = {swz(1, 2, 3, 3), swz(0, 2, 3, 3), swz(0, 1, 3, 3), swz(0, 1, 2, 2)};
    const uint32_t cof = temp();
    for (uint8_t i = 0; i < 4; ++i) det3(c[1], c[2], c[3], kRows[i], i & 1, rdst(cof, static_cast<uint8_t>(1u << i)));
    return op2(Op::kDp4, 1, c[0], rsrc(cof));
}

bool Front::inverse(uint32_t rid, uint32_t type, uint32_t mid) {
    const Type* t = ty(type);
    if (!t || t->kind != kTMat || t->count != t->comps) return fail("bad matrix inverse");
    const uint32_t n = t->count;
    Src c[4];
    for (uint32_t i = 0; i < n; ++i) c[i] = vsrc(mid, i);
    const uint32_t r = val_temps(rid, type, n);
    if (!ok()) return false;
    if (n == 2) {
        const Src d = det(c, 2);
        const Src rd = op1(Op::kRcp, 1, comp(d, 0));
        // col0 = (d, -c) / det, col1 = (-b, a) / det with c0 = (a, c), c1 = (b, d)
        emit(Op::kMul, rdst(r, 1), comp(c[1], 1), comp(rd, 0));
        emit(Op::kMul, rdst(r, 2), neg(comp(c[0], 1)), comp(rd, 0));
        emit(Op::kMul, rdst(r + 1, 1), neg(comp(c[1], 0)), comp(rd, 0));
        emit(Op::kMul, rdst(r + 1, 2), comp(c[0], 0), comp(rd, 0));
        return ok();
    }
    if (n == 3) {
        // rows of the inverse are cross products of the columns
        Src rows[3];
        for (uint32_t i = 0; i < 3; ++i) {
            const Src& b = c[(i + 1) % 3];
            const Src& d = c[(i + 2) % 3];
            const Src tt = op2(Op::kMul, 3, swizzled(b, swz(1, 2, 0, 0)), swizzled(d, swz(2, 0, 1, 0)));
            rows[i] = op3(Op::kMad, 3, neg(swizzled(b, swz(2, 0, 1, 0))), swizzled(d, swz(1, 2, 0, 0)), tt);
        }
        const Src dt = op2(Op::kDp3, 1, c[0], rows[0]);
        const Src rd = op1(Op::kRcp, 1, comp(dt, 0));
        for (uint8_t j = 0; j < 3; ++j) {
            const Src s[3] = {rows[0], rows[1], rows[2]};
            const uint8_t k[3] = {j, j, j};
            emit(Op::kMul, rdst(r + j, 7), gather(s, k, 3), comp(rd, 0));
        }
        return ok();
    }
    // 4x4 adjugate: inverse column cc, row rr = (-1)^(cc+rr) det(M without row cc and column rr) / det
    static constexpr uint8_t kRows[4] = {swz(1, 2, 3, 3), swz(0, 2, 3, 3), swz(0, 1, 3, 3), swz(0, 1, 2, 2)};
    uint32_t adj[4];
    for (uint8_t cc = 0; cc < 4; ++cc) {
        adj[cc] = temp();
        for (uint8_t rr = 0; rr < 4; ++rr) {
            Src cols[3];
            uint8_t k = 0;
            for (uint8_t j = 0; j < 4; ++j)
                if (j != rr) cols[k++] = c[j];
            const Src bs = swizzled(cols[1], kRows[cc]), ds = swizzled(cols[2], kRows[cc]), as = swizzled(cols[0], kRows[cc]);
            const Src tt = op2(Op::kMul, 3, swizzled(bs, swz(1, 2, 0, 0)), swizzled(ds, swz(2, 0, 1, 0)));
            const Src cr = op3(Op::kMad, 3, neg(swizzled(bs, swz(2, 0, 1, 0))), swizzled(ds, swz(1, 2, 0, 0)), tt);
            emit(Op::kDp3, rdst(adj[cc], static_cast<uint8_t>(1u << rr)), ((cc + rr) & 1) ? neg(as) : as, cr);
        }
    }
    const Src s[4] = {rsrc(adj[0]), rsrc(adj[1]), rsrc(adj[2]), rsrc(adj[3])};
    const uint8_t k0[4] = {0, 0, 0, 0};
    const Src row0 = gather(s, k0, 4);
    const Src dt = op2(Op::kDp4, 1, c[0], row0);
    const Src rd = op1(Op::kRcp, 1, comp(dt, 0));
    for (uint32_t j = 0; j < 4; ++j) emit(Op::kMul, rdst(r + j), rsrc(adj[j]), comp(rd, 0));
    return ok();
}

// f32 -> f16 bits per lane (round to nearest even, denormals, inf / NaN)
Src Front::f2h(const Src& f) {
    const uint8_t n = 4;
    const Src sign = op2(Op::kAnd, n, f, imm_s(0x80000000u));
    const Src a = op2(Op::kXor, n, f, sign);
    const Src odd = op2(Op::kAnd, n, op2(Op::kUShr, n, a, imm_s(13)), imm_s(1));
    const Src nt = op2(Op::kIAdd, n, op2(Op::kIAdd, n, a, imm_s(0xc8000fffu)), odd);
    const Src normal = op2(Op::kUShr, n, nt, imm_s(13));
    const Src den = op2(Op::kISub, n, op2(Op::kAdd, n, a, imm_f(0.5f)), imm_s(0x3f000000u));
    const Src nan = op3(Op::kSel, n, op2(Op::kULt, n, imm_s(0x7f800000u), a), imm_s(0x7e00), imm_s(0x7c00));
    Src r = op3(Op::kSel, n, op2(Op::kULt, n, a, imm_s(0x38800000u)), den, normal);
    r = op3(Op::kSel, n, op2(Op::kUGe, n, a, imm_s(0x47800000u)), nan, r);
    return op2(Op::kOr, n, r, op2(Op::kUShr, n, sign, imm_s(16)));
}

// f16 bits (low 16 of each lane) -> f32
Src Front::h2f(const Src& h) {
    const uint8_t n = 4;
    const Src o = op2(Op::kShl, n, op2(Op::kAnd, n, h, imm_s(0x7fff)), imm_s(13));
    const Src e = op2(Op::kAnd, n, o, imm_s(0x0f800000u));
    const Src ob = op2(Op::kIAdd, n, o, imm_s(0x38000000u));
    const Src inf = op2(Op::kIAdd, n, ob, imm_s(0x38000000u));
    const Src den = op2(Op::kAdd, n, op2(Op::kIAdd, n, ob, imm_s(0x00800000u)), neg(imm_s(0x38800000u)));
    Src r = op3(Op::kSel, n, op2(Op::kIEq, n, e, imm_s(0)), den, ob);
    r = op3(Op::kSel, n, op2(Op::kIEq, n, e, imm_s(0x0f800000u)), inf, r);
    return op2(Op::kOr, n, r, op2(Op::kShl, n, op2(Op::kAnd, n, h, imm_s(0x8000)), imm_s(16)));
}

Src Front::umsb(const Src& v, uint8_t n) {
    Src x = v;
    for (uint32_t s = 1; s <= 16; s *= 2) x = op2(Op::kOr, n, x, op2(Op::kUShr, n, x, imm_s(s)));
    const Src top = op2(Op::kXor, n, x, op2(Op::kUShr, n, x, imm_s(1)));
    const Src e = op2(Op::kISub, n, op2(Op::kUShr, n, op1(Op::kU2F, n, top), imm_s(23)), imm_s(127));
    return op3(Op::kSel, n, op2(Op::kIEq, n, v, imm_s(0)), imm_s(~0u), e);
}

bool Front::ext_inst(const In& in) {
    if (in.wc < 5) return fail("short instruction", in.op);
    const Id& set = id(in[3]);
    if (!ok()) return false;
    if (set.kind == kIdIgnore) {
        ids_[in[2]].kind = kIdIgnore;
        return true;
    }
    if (set.kind != kIdGlsl) return fail("unknown extended instruction set");
    const uint32_t rtype = in[1], rid = in[2], g = in[4];
    const Type* t = ty(rtype);
    if (!t) return false;
    if (const Type* at = in.wc > 5 && is_value(in[5]) ? val_type(in[5]) : nullptr; t->wide || (at && at->wide)) return double_ext(in);
    const uint8_t n = t->kind == kTVec ? t->comps : 1;
    const uint32_t nargs = in.wc - 5u;
    auto arg = [&](uint32_t i) -> Src {
        if (i >= nargs) {
            fail("missing extended instruction operand");
            return {};
        }
        return vsrc(in[5 + i]);
    };
    auto arg_comps = [&](uint32_t i) -> uint8_t {
        const Type* at = i < nargs ? val_type(in[5 + i]) : nullptr;
        return at ? (at->kind == kTVec ? at->comps : 1) : 1;
    };
    // Scalar operands combined with vector ones (clamp / mix / step) are broadcast.
    auto argb = [&](uint32_t i) -> Src {
        const Src s = arg(i);
        return arg_comps(i) == 1 && n > 1 ? comp(s, 0) : s;
    };
    if (g == GDeterminant) {
        const Type* mt = val_type(in[5]);
        if (!mt || mt->kind != kTMat || mt->count != mt->comps) return fail("bad determinant");
        Src c[4];
        for (uint32_t i = 0; i < mt->count; ++i) c[i] = vsrc(in[5], i);
        set_src(rid, rtype, det(c, mt->count));
        return ok();
    }
    if (g == GMatrixInverse) return nargs >= 1 && inverse(rid, rtype, in[5]);
    if (g >= GInterpolateAtCentroid && g <= GInterpolateAtOffset) {
        if (!opt_.sample_shading || nargs < (g == GInterpolateAtCentroid ? 1 : 2)) return fail("unsupported interpolation function", g);
        const Op op = g == GInterpolateAtCentroid ? Op::kInterpC : g == GInterpolateAtSample ? Op::kInterpS : Op::kInterpO;
        Src at = op == Op::kInterpC ? Src{} : arg(1);
        if (op == Op::kInterpO && opt_.opengl && upper_left_) at = op2(Op::kMul, 2, at, imm4f(1.0f, -1.0f, 0.0f, 0.0f)); // y of the offset points up
        return interpolate(rid, rtype, in[5], op, at);
    }
    if (g == GModfStruct || g == GFrexpStruct) {
        if (t->kind != kTStruct || t->count != 2) return fail("bad struct result");
    } else if (t->slots != 1) {
        return fail("bad extended instruction result type", g);
    }
    const uint8_t nn = g == GModfStruct || g == GFrexpStruct ? arg_comps(0) : n;
    Src r;
    switch (g) {
    case GRound: case GRoundEven: r = op1(Op::kRound, n, arg(0)); break;
    case GTrunc: r = op1(Op::kTrunc, n, arg(0)); break;
    case GFAbs: r = op2(Op::kMul, n, abs(arg(0)), imm_f(1.0f)); break;
    case GSAbs: r = op1(Op::kIAbs, n, arg(0)); break;
    case GFSign: r = op1(Op::kSign, n, arg(0)); break;
    case GSSign: r = op2(Op::kIMax, n, op2(Op::kIMin, n, arg(0), imm_s(1)), imm_s(~0u)); break;
    case GFloor: r = op1(Op::kFloor, n, arg(0)); break;
    case GCeil: r = op1(Op::kCeil, n, arg(0)); break;
    case GFract: r = op1(Op::kFract, n, arg(0)); break;
    case GRadians: r = op2(Op::kMul, n, arg(0), imm_f(kPi / 180.0f)); break;
    case GDegrees: r = op2(Op::kMul, n, arg(0), imm_f(180.0f / kPi)); break;
    case GSin: r = op1(Op::kSin, n, arg(0)); break;
    case GCos: r = op1(Op::kCos, n, arg(0)); break;
    case GTan: r = op2(Op::kDiv, n, op1(Op::kSin, n, arg(0)), op1(Op::kCos, n, arg(0))); break;
    case GAsin:
    case GAcos: {
        const Src x = arg(0);
        const Src s = op1(Op::kSqrt, n, op2(Op::kMul, n, op2(Op::kAdd, n, imm_f(1.0f), neg(x)), op2(Op::kAdd, n, imm_f(1.0f), x)));
        r = g == GAsin ? atan2_core(x, s, n) : atan2_core(s, x, n);
        break;
    }
    case GAtan: {
        const Src x = arg(0);
        const Src a = atan_poly(op2(Op::kMul, n, abs(x), imm_f(1.0f)), n);
        r = op2(Op::kOr, n, op2(Op::kAnd, n, a, imm_s(0x7fffffffu)), op2(Op::kAnd, n, x, imm_s(0x80000000u)));
        break;
    }
    case GAtan2: r = atan2_core(arg(0), arg(1), n); break;
    case GSinh:
    case GCosh: {
        const Src e = op1(Op::kExp2, n, op2(Op::kMul, n, arg(0), imm_f(kLog2E)));
        const Src em = op1(Op::kRcp, n, e);
        r = op2(Op::kMul, n, op2(Op::kAdd, n, e, g == GSinh ? neg(em) : em), imm_f(0.5f));
        break;
    }
    case GTanh: {
        const Src x = op2(Op::kMin, n, op2(Op::kMax, n, arg(0), imm_f(-10.0f)), imm_f(10.0f));
        const Src e = op1(Op::kExp2, n, op2(Op::kMul, n, x, imm_f(2.0f * kLog2E)));
        r = op2(Op::kDiv, n, op2(Op::kAdd, n, e, imm_f(-1.0f)), op2(Op::kAdd, n, e, imm_f(1.0f)));
        break;
    }
    case GAsinh: {
        const Src x = arg(0);
        const Src ax = op2(Op::kMul, n, abs(x), imm_f(1.0f));
        const Src s = op1(Op::kSqrt, n, op3(Op::kMad, n, x, x, imm_f(1.0f)));
        const Src l = op2(Op::kMul, n, op1(Op::kLog2, n, op2(Op::kAdd, n, ax, s)), imm_f(kLn2));
        r = op2(Op::kOr, n, l, op2(Op::kAnd, n, x, imm_s(0x80000000u)));
        break;
    }
    case GAcosh: {
        const Src x = arg(0);
        const Src s = op1(Op::kSqrt, n, op3(Op::kMad, n, x, x, imm_f(-1.0f)));
        r = op2(Op::kMul, n, op1(Op::kLog2, n, op2(Op::kAdd, n, x, s)), imm_f(kLn2));
        break;
    }
    case GAtanh: {
        const Src x = arg(0);
        const Src q = op2(Op::kDiv, n, op2(Op::kAdd, n, imm_f(1.0f), x), op2(Op::kAdd, n, imm_f(1.0f), neg(x)));
        r = op2(Op::kMul, n, op1(Op::kLog2, n, q), imm_f(0.5f * kLn2));
        break;
    }
    case GPow: r = op2(Op::kPow, n, arg(0), arg(1)); break;
    case GExp: r = op1(Op::kExp2, n, op2(Op::kMul, n, arg(0), imm_f(kLog2E))); break;
    case GLog: r = op2(Op::kMul, n, op1(Op::kLog2, n, arg(0)), imm_f(kLn2)); break;
    case GExp2: r = op1(Op::kExp2, n, arg(0)); break;
    case GLog2: r = op1(Op::kLog2, n, arg(0)); break;
    case GSqrt: r = op1(Op::kSqrt, n, arg(0)); break;
    case GInverseSqrt: r = op1(Op::kRsq, n, arg(0)); break;
    case GModf:
    case GModfStruct: {
        const Src x = arg(0);
        const Src w = op1(Op::kTrunc, nn, x);
        const Src f = op2(Op::kAdd, nn, x, neg(w));
        if (g == GModfStruct) {
            const uint32_t b = srcs_alloc(2);
            if (!ok()) return false;
            srcs_[b] = f, srcs_[b + 1] = w;
            set_val(rid, rtype, b);
            return ok();
        }
        ids_[0] = Id{};
        ids_[0].local = 1;
        set_src(0, rtype, w);
        if (nargs < 2 || !store(in[6], 0)) return false;
        ids_[0] = Id{};
        r = f;
        break;
    }
    case GFMin: case GNMin: r = op2(Op::kMin, n, arg(0), argb(1)); break;
    case GFMax: case GNMax: r = op2(Op::kMax, n, arg(0), argb(1)); break;
    case GUMin: r = op2(Op::kUMin, n, arg(0), argb(1)); break;
    case GUMax: r = op2(Op::kUMax, n, arg(0), argb(1)); break;
    case GSMin: r = op2(Op::kIMin, n, arg(0), argb(1)); break;
    case GSMax: r = op2(Op::kIMax, n, arg(0), argb(1)); break;
    case GFClamp: case GNClamp: r = op2(Op::kMin, n, op2(Op::kMax, n, arg(0), argb(1)), argb(2)); break;
    case GUClamp: r = op2(Op::kUMin, n, op2(Op::kUMax, n, arg(0), argb(1)), argb(2)); break;
    case GSClamp: r = op2(Op::kIMin, n, op2(Op::kIMax, n, arg(0), argb(1)), argb(2)); break;
    case GFMix: {
        const Src x = arg(0);
        r = op3(Op::kMad, n, op2(Op::kAdd, n, arg(1), neg(x)), argb(2), x);
        break;
    }
    case GStep: r = op2(Op::kAnd, n, op2(Op::kSge, n, arg(1), argb(0)), imm_s(0x3f800000u)); break;
    case GSmoothStep: {
        const Src e0 = argb(0);
        const uint32_t tt = temp();
        emit(Op::kDiv, rdst(tt, mask_n(n)), op2(Op::kAdd, n, arg(2), neg(e0)), op2(Op::kAdd, n, argb(1), neg(e0))).dst.sat = true;
        const Src x = rsrc(tt);
        r = op2(Op::kMul, n, op2(Op::kMul, n, x, x), op3(Op::kMad, n, x, imm_f(-2.0f), imm_f(3.0f)));
        break;
    }
    case GFma: r = op3(Op::kMad, n, arg(0), arg(1), arg(2)); break;
    case GFrexp:
    case GFrexpStruct: {
        const Src x = arg(0);
        const Src big = op2(Op::kMul, nn, x, imm_f(33554432.0f));
        const Src ex0 = op2(Op::kAnd, nn, op2(Op::kUShr, nn, x, imm_s(23)), imm_s(0xff));
        const Src den = op2(Op::kIEq, nn, ex0, imm_s(0));
        const Src xs = op3(Op::kSel, nn, den, big, x);
        const Src ex = op2(Op::kAnd, nn, op2(Op::kUShr, nn, xs, imm_s(23)), imm_s(0xff));
        const Src e = op2(Op::kISub, nn, ex, op3(Op::kSel, nn, den, imm_s(151), imm_s(126)));
        const Src m = op2(Op::kOr, nn, op2(Op::kAnd, nn, xs, imm_s(0x807fffffu)), imm_s(0x3f000000u));
        const Src special = op2(Op::kOr, nn, op2(Op::kIEq, nn, ex, imm_s(0)), op2(Op::kIEq, nn, ex, imm_s(0xff)));
        const Src frac = op3(Op::kSel, nn, special, x, m);
        const Src expo = op3(Op::kSel, nn, special, imm_s(0), e);
        if (g == GFrexpStruct) {
            const uint32_t b = srcs_alloc(2);
            if (!ok()) return false;
            srcs_[b] = frac, srcs_[b + 1] = expo;
            set_val(rid, rtype, b);
            return ok();
        }
        if (nargs < 2) return fail("missing frexp operand");
        const Id& pi = id(in[6]);
        if (!ok() || pi.kind != kIdPtr) return fail("bad frexp pointer");
        ids_[0] = Id{};
        ids_[0].local = 1;
        set_src(0, ptrs_[pi.a].type, expo);
        if (!store(in[6], 0)) return false;
        ids_[0] = Id{};
        r = frac;
        break;
    }
    case GLdexp: {
        const Src x = arg(0), e = argb(1);
        const Src e1 = op2(Op::kIShr, n, e, imm_s(1));
        const Src e2 = op2(Op::kISub, n, e, e1);
        auto pw = [&](const Src& k) {
            const Src c = op2(Op::kIMin, n, op2(Op::kIMax, n, k, imm_s(static_cast<uint32_t>(-126))), imm_s(127));
            return op2(Op::kShl, n, op2(Op::kIAdd, n, c, imm_s(127)), imm_s(23));
        };
        r = op2(Op::kMul, n, op2(Op::kMul, n, x, pw(e1)), pw(e2));
        break;
    }
    case GPackSnorm4x8:
    case GPackUnorm4x8:
    case GPackSnorm2x16:
    case GPackUnorm2x16: {
        const bool snorm = g == GPackSnorm4x8 || g == GPackSnorm2x16, b8 = g == GPackSnorm4x8 || g == GPackUnorm4x8;
        const uint8_t k = b8 ? 4 : 2;
        const float scale = b8 ? (snorm ? 127.0f : 255.0f) : (snorm ? 32767.0f : 65535.0f);
        const Src c = op2(Op::kMin, k, op2(Op::kMax, k, arg(0), imm_f(snorm ? -1.0f : 0.0f)), imm_f(1.0f));
        const Src q = op1(Op::kRound, k, op2(Op::kMul, k, c, imm_f(scale)));
        Src v = op1(snorm ? Op::kF2I : Op::kF2U, k, q);
        v = op2(Op::kAnd, k, v, imm_s(b8 ? 0xffu : 0xffffu));
        v = op2(Op::kShl, k, v, b8 ? imm4(0, 8, 16, 24) : imm4(0, 16, 0, 0));
        r = op2(Op::kOr, 1, comp(v, 0), comp(v, 1));
        if (b8) r = op2(Op::kOr, 1, r, op2(Op::kOr, 1, comp(v, 2), comp(v, 3)));
        break;
    }
    case GPackHalf2x16: {
        const Src h = f2h(arg(0));
        r = op2(Op::kOr, 1, comp(h, 0), op2(Op::kShl, 1, comp(h, 1), imm_s(16)));
        break;
    }
    case GUnpackSnorm2x16:
    case GUnpackUnorm2x16:
    case GUnpackSnorm4x8:
    case GUnpackUnorm4x8: {
        const bool snorm = g == GUnpackSnorm2x16 || g == GUnpackSnorm4x8, b8 = g == GUnpackSnorm4x8 || g == GUnpackUnorm4x8;
        const uint8_t k = b8 ? 4 : 2;
        const Src u = comp(arg(0), 0);
        Src v;
        if (snorm) v = op2(Op::kIShr, k, op2(Op::kShl, k, u, b8 ? imm4(24, 16, 8, 0) : imm4(16, 0, 0, 0)), imm_s(b8 ? 24 : 16));
        else v = op2(Op::kAnd, k, op2(Op::kUShr, k, u, b8 ? imm4(0, 8, 16, 24) : imm4(0, 16, 0, 0)), imm_s(b8 ? 0xffu : 0xffffu));
        const Src f = op1(snorm ? Op::kI2F : Op::kU2F, k, v);
        const float inv = b8 ? (snorm ? 1.0f / 127.0f : 1.0f / 255.0f) : (snorm ? 1.0f / 32767.0f : 1.0f / 65535.0f);
        r = op2(Op::kMul, k, f, imm_f(inv));
        if (snorm) r = op2(Op::kMax, k, r, imm_f(-1.0f));
        break;
    }
    case GUnpackHalf2x16: {
        const Src u = comp(arg(0), 0);
        r = h2f(op2(Op::kAnd, 2, op2(Op::kUShr, 2, u, imm4(0, 16, 0, 0)), imm_s(0xffff)));
        break;
    }
    case GLength:
    case GDistance: {
        const uint8_t k = arg_comps(0);
        const Src v = g == GLength ? arg(0) : op2(Op::kAdd, k, arg(0), neg(arg(1)));
        if (k == 1) r = op2(Op::kMul, 1, abs(v), imm_f(1.0f));
        else r = op1(Op::kSqrt, 1, op2(k == 2 ? Op::kDp2 : k == 3 ? Op::kDp3 : Op::kDp4, 1, v, v));
        break;
    }
    case GCross: {
        const Src a = arg(0), b = arg(1);
        const Src tt = op2(Op::kMul, 3, swizzled(a, swz(1, 2, 0, 0)), swizzled(b, swz(2, 0, 1, 0)));
        r = op3(Op::kMad, 3, neg(swizzled(a, swz(2, 0, 1, 0))), swizzled(b, swz(1, 2, 0, 0)), tt);
        break;
    }
    case GNormalize: {
        const Src v = arg(0);
        if (n == 1) r = op1(Op::kSign, 1, v);
        else r = op2(Op::kMul, n, v, comp(op1(Op::kRsq, 1, comp(op2(n == 2 ? Op::kDp2 : n == 3 ? Op::kDp3 : Op::kDp4, 1, v, v), 0)), 0));
        break;
    }
    case GFaceForward: {
        const Src nv = arg(0), i = arg(1), nr = arg(2);
        const Src d = n == 1 ? op2(Op::kMul, 1, nr, i) : op2(n == 2 ? Op::kDp2 : n == 3 ? Op::kDp3 : Op::kDp4, 1, nr, i);
        const Src c = op2(Op::kSlt, 1, comp(d, 0), imm_f(0.0f));
        r = op3(Op::kSel, n, comp(c, 0), nv, op2(Op::kMul, n, nv, imm_f(-1.0f)));
        break;
    }
    case GReflect: {
        const Src i = arg(0), nv = arg(1);
        const Src d = n == 1 ? op2(Op::kMul, 1, nv, i) : op2(n == 2 ? Op::kDp2 : n == 3 ? Op::kDp3 : Op::kDp4, 1, nv, i);
        const Src t2 = op2(Op::kMul, 1, comp(d, 0), imm_f(2.0f));
        r = op3(Op::kMad, n, neg(nv), comp(t2, 0), i);
        break;
    }
    case GRefract: {
        const Src i = arg(0), nv = arg(1), eta = comp(arg(2), 0);
        const Src d = comp(n == 1 ? op2(Op::kMul, 1, nv, i) : op2(n == 2 ? Op::kDp2 : n == 3 ? Op::kDp3 : Op::kDp4, 1, nv, i), 0);
        const Src om = op3(Op::kMad, 1, neg(d), d, imm_f(1.0f));
        const Src e2 = op2(Op::kMul, 1, eta, eta);
        const Src k = op3(Op::kMad, 1, neg(e2), om, imm_f(1.0f));
        const Src tt = op3(Op::kMad, 1, eta, d, op1(Op::kSqrt, 1, k));
        const Src v = op3(Op::kMad, n, neg(nv), comp(tt, 0), op2(Op::kMul, n, i, eta));
        r = op3(Op::kSel, n, comp(op2(Op::kSlt, 1, k, imm_f(0.0f)), 0), imm_f(0.0f), v);
        break;
    }
    case GFindILsb: {
        const Src x = arg(0);
        const Src lsb = op2(Op::kAnd, n, x, op1(Op::kINeg, n, x));
        const Src e = op2(Op::kISub, n, op2(Op::kUShr, n, op1(Op::kU2F, n, lsb), imm_s(23)), imm_s(127));
        r = op3(Op::kSel, n, op2(Op::kIEq, n, x, imm_s(0)), imm_s(~0u), e);
        break;
    }
    case GFindUMsb: r = umsb(arg(0), n); break;
    case GFindSMsb: {
        const Src x = arg(0);
        r = umsb(op2(Op::kXor, n, x, op2(Op::kIShr, n, x, imm_s(31))), n);
        break;
    }
    default: return fail("unsupported GLSL.std.450 instruction", g);
    }
    set_src(rid, rtype, r);
    return ok();
}

} // namespace gpu::shader::spv
