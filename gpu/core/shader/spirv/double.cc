// SPIR-V frontend: 64-bit floats (Float64)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/fmath.h"
#include "core/shader/spirv/front.h"

namespace gpu::shader::spv {
namespace {

// Register k of v as operand of a double operation: scalars combine with vectors of any size
Src dreg(const DVec& v, uint32_t k) { return v.s[v.n == 1 ? 0 : k]; }
DVec dneg(DVec v) { return v.s[0] = neg(v.s[0]), v.s[1] = neg(v.s[1]), v; }
DVec dabs(DVec v) { return v.s[0] = abs(v.s[0]), v.s[1] = abs(v.s[1]), v; }
DVec dcomp(const DVec& v, uint32_t c) {
    DVec r = v;
    r.n = 1, r.s[0] = v.s[c / 2], r.s[0].swizzle = swz_rep(swz_comp(v.s[c / 2].swizzle, static_cast<uint8_t>(c & 1)));
    return r;
}
// Swizzle for the doubles of register k of components in 32 bits: x and y, or z and w
uint8_t dpair(uint32_t k) { return k ? swz(2, 3, 3, 3) : swz(0, 1, 1, 1); }
uint8_t drows(const Type* t) { return static_cast<uint8_t>((t->comps + 1) / 2); }

} // namespace

// Words in aligned pairs, as every value of doubles has them
Src Front::word_pairs(const Src& s, uint8_t lanes) {
    const bool ok = !s.neg && !s.abs && [&] {
        for (uint8_t i = 0; i < lanes; i = static_cast<uint8_t>(i + 2))
            if (swz_comp(s.swizzle, i) & 1 || swz_comp(s.swizzle, static_cast<uint8_t>(i + 1)) != swz_comp(s.swizzle, i) + 1) return false;
        return true;
    }();
    return ok ? s : op1(Op::kMov, lanes, s);
}

Src Front::dwords(const Src& s) {
    Src r = s;
    r.neg = r.abs = false, r.swizzle = double_swizzle(s.swizzle);
    if (s.abs) r = op2(Op::kAnd, 4, r, imm4(~0u, 0x7fffffffu, ~0u, 0x7fffffffu));
    return s.neg ? op2(Op::kXor, 4, r, imm4(0, 0x80000000u, 0, 0x80000000u)) : r;
}

DVec Front::dsrc(const Src* words, uint8_t n) {
    DVec v;
    v.n = n;
    for (uint32_t k = 0; 2 * k < n; ++k) {
        const uint8_t s = words[k].swizzle, a = static_cast<uint8_t>(swz_comp(s, 0) / 2), b = static_cast<uint8_t>(swz_comp(s, 2) / 2);
        v.s[k] = words[k], v.s[k].swizzle = 2 * k + 1 < n ? swz(a, b, b, b) : swz_rep(a);
    }
    return v;
}

// Value vid from register slot on; those of floats widen, as the operands of 32 bits some functions have
DVec Front::dval(uint32_t vid, uint32_t slot) {
    const Type* t = val_type(vid);
    if (!t || t->slots == kNo) return {};
    const uint8_t n = t->comps;
    if (!t->wide) return t->scalar == kTFloat ? dwiden(Op::kF2D, n, vsrc(vid, slot)) : (fail("operand is not a float", vid), DVec{});
    Src s[2];
    for (uint32_t k = 0; 2 * k < n; ++k) s[k] = vsrc(vid, slot + k);
    return dsrc(s, n);
}

void Front::set_dvec(uint32_t rid, uint32_t type, const DVec& v) {
    const uint32_t n = (v.n + 1u) / 2, b = srcs_alloc(n);
    for (uint32_t k = 0; k < n && ok(); ++k) {
        const Src w = dwords(v.s[k]);
        srcs_[b + k] = w;
    }
    if (ok()) set_val(rid, type, b);
}

DVec Front::dimm(double x) {
    const uint64_t u = fmath::dbits(x);
    const uint32_t lo = static_cast<uint32_t>(u), hi = static_cast<uint32_t>(u >> 32), l[4] = {lo, hi, lo, hi};
    DVec v;
    v.n = 1, v.s[0] = msrc(imm_lookup(l, false), swz_rep(0));
    return v;
}

DVec Front::dop(Op op, uint8_t n, const DVec& a, const DVec& b, const DVec& c, bool sat) {
    DVec r;
    r.n = n;
    const uint8_t srcs = op_info(op).srcs;
    for (uint32_t k = 0; 2 * k < n; ++k) {
        const bool two = 2 * k + 1 < n;
        const uint32_t t = temp();
        emit(op, rdst(t, two ? 3 : 1), dreg(a, k), srcs > 1 ? dreg(b, k) : Src{}, srcs > 2 ? dreg(c, k) : Src{}).dst.sat = sat;
        r.s[k] = rsrc(t, two ? swz(0, 1, 1, 1) : swz_rep(0));
    }
    return r;
}

// Component c of a register, two words for doubles
Src Front::comp_words(const Src& s, uint8_t c, bool wide) { return !wide ? comp(s, c) : swizzled(s, c ? swz(2, 3, 2, 3) : swz(0, 1, 0, 1)); }

// The component p points to of the vector in the registers v
void Front::set_comp(uint32_t rid, uint32_t type, const Ptr& p, const Src* v) {
    const Type* t = ty(type);
    if (!t) return;
    const Src i = p.dcomp != kNo ? rsrc(p.dcomp, swz_rep(p.dcomp_c)) : Src{};
    if (p.comp != 0xff) set_src(rid, type, comp_words(v[0], p.comp, t->wide));
    else if (t->wide) set_dvec(rid, type, dselect(dsrc(v, p.vcomps), i));
    else set_src(rid, type, sel_comp(v[0], i, p.vcomps));
}

// n results of 32 bits each in one register
Src Front::dnarrow(Op op, uint8_t n, const DVec& a, const DVec& b) {
    Src s[4];
    uint8_t c[4];
    for (uint8_t k = 0; 2 * k < n; ++k) {
        const uint32_t t = temp();
        emit(op, rdst(t, 2 * k + 1 < n ? 3 : 1), dreg(a, k), op_info(op).srcs > 1 ? dreg(b, k) : Src{});
        s[2 * k] = s[2 * k + 1] = rsrc(t), c[2 * k] = 0, c[2 * k + 1] = 1;
    }
    return gather(s, c, n);
}

DVec Front::dwiden(Op op, uint8_t n, const Src& a) {
    DVec r;
    r.n = n;
    for (uint32_t k = 0; 2 * k < n; ++k) {
        const uint32_t t = temp();
        emit(op, rdst(t, 2 * k + 1 < n ? 3 : 1), to_plain(swizzled(a, n == 1 ? swz_rep(0) : dpair(k)), 2));
        r.s[k] = rsrc(t, 2 * k + 1 < n ? swz(0, 1, 1, 1) : swz_rep(0));
    }
    return r;
}

Src Front::to_plain(const Src& s, uint8_t n) { return s.neg || s.abs ? op1(Op::kMov, n, s) : s; }

// Conditions c: one for each double, or a scalar
DVec Front::dsel(const Src& c, bool scalar, uint8_t n, const DVec& a, const DVec& b) {
    DVec r;
    r.n = n;
    for (uint32_t k = 0; 2 * k < n; ++k) {
        const uint8_t x = static_cast<uint8_t>(2 * k), y = 2 * k + 1 < n ? static_cast<uint8_t>(2 * k + 1) : x;
        const Src cond = scalar ? comp(c, 0) : swizzled(c, swz(x, x, y, y)), p = dwords(dreg(a, k)), q = dwords(dreg(b, k));
        r.s[k] = op3(Op::kSel, y != x ? 4 : 2, cond, p, q);
        r.s[k].swizzle = y != x ? swz(0, 1, 1, 1) : swz_rep(0);
    }
    return r;
}

// A vector of the scalars v
DVec Front::dpack(const DVec* v, uint8_t n) {
    Src w[2];
    for (uint32_t k = 0; 2 * k < n; ++k) {
        const bool two = 2 * k + 1 < n;
        const Src x = dwords(v[2 * k].s[0]), y = two ? dwords(v[2 * k + 1].s[0]) : x, s[4] = {x, x, y, y};
        static constexpr uint8_t kWord[4] = {0, 1, 0, 1};
        w[k] = gather(s, kWord, two ? 4 : 2);
    }
    return dsrc(w, n);
}

DVec Front::dpick(const DVec& v, uint32_t i, uint32_t j, uint32_t k) {
    const DVec c[3] = {dcomp(v, i), dcomp(v, j), dcomp(v, k)};
    return dpack(c, 3);
}

DVec Front::ddot(const DVec& a, const DVec& b) {
    const uint8_t n = a.n > b.n ? a.n : b.n, first = n > 2 ? 2 : n;
    DVec p = dop(Op::kDMul, first, a, b);
    if (n == 1) return p;
    DVec x = dcomp(p, 0), y = dcomp(p, 1);
    if (n > 2) {
        DVec a1 = a, b1 = b;
        a1.n = b1.n = static_cast<uint8_t>(n - 2), a1.s[0] = dreg(a, 1), b1.s[0] = dreg(b, 1);
        p = dop(Op::kDMad, a1.n, a1, b1, n == 3 ? x : p);
        x = dcomp(p, 0), y = n == 3 ? y : dcomp(p, 1);
    }
    return dop(Op::kDAdd, 1, x, y);
}

DVec Front::dcross(const DVec& a, const DVec& b) {
    const DVec t = dop(Op::kDMul, 3, dpick(a, 1, 2, 0), dpick(b, 2, 0, 1));
    return dop(Op::kDMad, 3, dneg(dpick(a, 2, 0, 1)), dpick(b, 1, 2, 0), t);
}

bool Front::double_arith(const In& in) {
    const uint16_t op = in.op;
    const uint32_t rtype = in[1], rid = in[2];
    const Type* t = ty(rtype);
    if (!t || t->slots == kNo || in.wc < 4) return fail("bad operation on doubles", op);
    const uint8_t n = t->comps;
    if (op == OpSelect) {
        const Type *ct = val_type(in[3]), *at = in.wc >= 6 ? val_type(in[4]) : nullptr, *bt = at ? val_type(in[5]) : nullptr;
        if (!ct || !at || !bt || ct->scalar != kTBool || at->slots != t->slots || bt->slots != t->slots) return fail("bad OpSelect");
        const uint32_t ns = t->slots;
        if (ct->kind == kTBool) {
            const Src c = comp(vsrc(in[3]), 0);
            const uint32_t r = val_temps(rid, rtype, ns);
            for (uint32_t s = 0; s < ns && ok(); ++s) emit(Op::kSel, rdst(r + s, slot_mask(rtype, s)), c, vsrc(in[4], s), vsrc(in[5], s));
            return ok();
        }
        if (t->kind != kTVec || ct->comps != n || at->comps != n || bt->comps != n) return fail("bad OpSelect condition");
        set_dvec(rid, rtype, dsel(vsrc(in[3]), false, n, dval(in[4]), dval(in[5])));
        return ok();
    }
    if (t->kind == kTMat) return fail("arithmetic on composite type", op);
    const Type *at = val_type(in[3]), *bt = in.wc >= 5 ? val_type(in[4]) : nullptr;
    if (!at || !at->wide || (op != OpFNegate && (!bt || !bt->wide))) return fail("bad operation on doubles", op);
    if (op == OpDot ? at->comps != bt->comps : at->comps != n || (bt && op != OpVectorTimesScalar && bt->comps != n)) return fail("bad operand size", op);
    const DVec a = dval(in[3]), b = bt ? dval(in[4]) : DVec{};
    DVec r;
    switch (op) {
    case OpFNegate: r = dneg(a); break;
    case OpFAdd: r = dop(Op::kDAdd, n, a, b); break;
    case OpFSub: r = dop(Op::kDAdd, n, a, dneg(b)); break;
    case OpFMul: r = dop(Op::kDMul, n, a, b); break;
    case OpVectorTimesScalar: r = dop(Op::kDMul, n, a, dcomp(b, 0)); break;
    case OpFDiv: r = dop(Op::kDDiv, n, a, b); break;
    case OpFRem: case OpFMod:
        r = dop(Op::kDMad, n, dneg(dop(op == OpFMod ? Op::kDFloor : Op::kDTrunc, n, dop(Op::kDDiv, n, a, b))), b, a);
        break;
    case OpDot: r = ddot(a, b); break;
    default: return fail("unsupported operation on doubles", op);
    }
    set_dvec(rid, rtype, r);
    return ok();
}

bool Front::double_compare(const In& in) {
    const uint16_t op = in.op;
    const Type *t = ty(in[1]), *at = val_type(in[3]);
    const bool unary = op == OpIsNan || op == OpIsInf;
    const Type* bt = unary ? at : in.wc >= 5 ? val_type(in[4]) : nullptr;
    if (!t || !at || !bt || !bt->wide || at->comps != t->comps || bt->comps != t->comps) return fail("bad comparison", op);
    const uint8_t n = t->comps;
    const DVec a = dval(in[3]), b = unary ? a : dval(in[4]);
    auto is = [&](Op o, const DVec& x, const DVec& y) { return dnarrow(o, n, x, y); };
    auto no = [&](const Src& x) { return op1(Op::kNot, n, x); };
    Src r;
    switch (op) {
    case OpIsNan: r = is(Op::kDNe, a, a); break;
    case OpIsInf: r = is(Op::kDEq, dabs(a), dimm(__builtin_huge_val())); break;
    case OpFOrdEqual: r = is(Op::kDEq, a, b); break;
    case OpFUnordNotEqual: r = is(Op::kDNe, a, b); break;
    case OpFOrdNotEqual: r = op2(Op::kOr, n, is(Op::kDLt, a, b), is(Op::kDLt, b, a)); break;
    case OpFUnordEqual: r = no(op2(Op::kOr, n, is(Op::kDLt, a, b), is(Op::kDLt, b, a))); break;
    case OpFOrdLessThan: r = is(Op::kDLt, a, b); break;
    case OpFOrdGreaterThan: r = is(Op::kDLt, b, a); break;
    case OpFOrdLessThanEqual: r = is(Op::kDGe, b, a); break;
    case OpFOrdGreaterThanEqual: r = is(Op::kDGe, a, b); break;
    case OpFUnordLessThan: r = no(is(Op::kDGe, a, b)); break;
    case OpFUnordGreaterThan: r = no(is(Op::kDGe, b, a)); break;
    case OpFUnordLessThanEqual: r = no(is(Op::kDLt, b, a)); break;
    case OpFUnordGreaterThanEqual: r = no(is(Op::kDLt, a, b)); break;
    default: return fail("unsupported comparison of doubles", op);
    }
    set_src(in[2], in[1], r);
    return ok();
}

bool Front::double_convert(const In& in) {
    const uint16_t op = in.op;
    const Type *t = ty(in[1]), *at = val_type(in[3]);
    if (!t || !at || t->kind > kTVec || at->kind > kTVec) return fail("bad conversion", op);
    const uint8_t n = t->comps;
    if (op == OpBitcast) { // words keep their order
        const uint32_t from = at->comps << at->wide, to = n << t->wide;
        if (from != to) return fail("bad bitcast");
        const uint32_t regs = t->slots, b = srcs_alloc(regs);
        for (uint32_t k = 0; k < regs && ok(); ++k) {
            const Src v = vsrc(in[3], k), w = t->wide ? word_pairs(v, static_cast<uint8_t>(to - 4 * k > 4 ? 4 : to - 4 * k)) : v;
            srcs_[b + k] = w;
        }
        set_val(in[2], in[1], b);
        return ok();
    }
    if (at->comps != n) return fail("bad conversion", op);
    if (t->wide) {
        const Op o = op == OpConvertSToF ? Op::kI2D : op == OpConvertUToF ? Op::kU2D : Op::kF2D;
        if (op != OpConvertSToF && op != OpConvertUToF && op != OpFConvert) return fail("bad conversion", op);
        set_dvec(in[2], in[1], at->wide ? dval(in[3]) : dwiden(o, n, vsrc(in[3])));
        return ok();
    }
    const Op o = op == OpConvertFToU ? Op::kD2U : op == OpConvertFToS ? Op::kD2I : Op::kD2F;
    if (op != OpConvertFToU && op != OpConvertFToS && op != OpFConvert) return fail("bad conversion", op);
    const DVec a = dval(in[3]);
    set_src(in[2], in[1], dnarrow(o, n, a, a));
    return ok();
}

bool Front::double_matrix(const In& in) {
    const uint16_t op = in.op;
    const uint32_t rtype = in[1], rid = in[2], a = in[3], b = in[4];
    const Type *t = ty(rtype), *at = val_type(a), *bt = in.wc >= 5 ? val_type(b) : nullptr;
    if (!t || !at || !at->wide || (op != OpTranspose && (!bt || !bt->wide))) return fail("bad operation on matrices of doubles", op);
    const uint32_t cols = t->kind == kTMat ? t->count : 1, rows = t->comps, cs = drows(t);
    const uint32_t base = srcs_alloc(t->slots);
    auto col = [&](uint32_t m, const Type* mt, uint32_t c) {
        Src s[2];
        for (uint32_t k = 0; k < drows(mt); ++k) s[k] = vsrc(m, c * drows(mt) + k);
        return dsrc(s, mt->comps);
    };
    auto put = [&](uint32_t c, const DVec& v) {
        for (uint32_t k = 0; k < cs && ok(); ++k) {
            const Src w = dwords(v.s[k]);
            srcs_[base + c * cs + k] = w;
        }
    };
    // Columns of m, which has mt, weighted with v
    auto combine = [&](uint32_t m, const Type* mt, const DVec& v) {
        DVec r = dop(Op::kDMul, mt->comps, col(m, mt, 0), dcomp(v, 0));
        for (uint32_t c = 1; c < mt->count; ++c) r = dop(Op::kDMad, mt->comps, col(m, mt, c), dcomp(v, c), r);
        return r;
    };
    if (!ok()) return false;
    switch (op) {
    case OpTranspose:
        if (at->kind != kTMat || t->kind != kTMat || cols != at->comps || rows != at->count) return fail("bad transpose");
        for (uint32_t c = 0; c < cols; ++c) {
            DVec v[4];
            for (uint32_t r = 0; r < rows; ++r) v[r] = dcomp(col(a, at, r), c);
            put(c, dpack(v, static_cast<uint8_t>(rows)));
        }
        break;
    case OpMatrixTimesScalar:
        if (at->kind != kTMat || t->kind != kTMat || at->count != cols || at->comps != rows) return fail("bad matrix times scalar");
        for (uint32_t c = 0; c < cols; ++c) put(c, dop(Op::kDMul, static_cast<uint8_t>(rows), col(a, at, c), dcomp(dval(b), 0)));
        break;
    case OpMatrixTimesVector:
        if (at->kind != kTMat || bt->kind != kTVec || t->kind != kTVec || bt->comps != at->count || rows != at->comps) return fail("bad matrix times vector");
        put(0, combine(a, at, dval(b)));
        break;
    case OpVectorTimesMatrix: {
        if (bt->kind != kTMat || at->kind != kTVec || t->kind != kTVec || at->comps != bt->comps || rows != bt->count) return fail("bad vector times matrix");
        DVec v[4];
        for (uint32_t c = 0; c < rows; ++c) v[c] = ddot(dval(a), col(b, bt, c));
        put(0, dpack(v, static_cast<uint8_t>(rows)));
        break;
    }
    case OpMatrixTimesMatrix:
        if (at->kind != kTMat || bt->kind != kTMat || t->kind != kTMat || at->count != bt->comps || cols != bt->count || rows != at->comps)
            return fail("bad matrix times matrix");
        for (uint32_t c = 0; c < cols; ++c) put(c, combine(a, at, col(b, bt, c)));
        break;
    case OpOuterProduct:
        if (t->kind != kTMat || at->kind != kTVec || bt->kind != kTVec || at->comps != rows || bt->comps != cols) return fail("bad outer product");
        for (uint32_t c = 0; c < cols; ++c) put(c, dop(Op::kDMul, static_cast<uint8_t>(rows), dval(a), dcomp(dval(b), c)));
        break;
    default: return fail("unsupported matrix operation", op);
    }
    if (ok()) set_val(rid, rtype, base);
    return ok();
}

// Vectors of doubles; lists of words go through all registers of the operands
bool Front::double_composite(const In& in) {
    const uint32_t rtype = in[1], rid = in[2];
    const Type* t = ty(rtype);
    if (!t || t->slots == kNo) return false;
    const uint8_t n = t->comps;
    DVec v[4];
    uint32_t m = 0;
    switch (in.op) {
    case OpCompositeConstruct:
        for (uint32_t i = 3; i < in.wc; ++i) {
            const Type* ct = val_type(in[i]);
            if (!ct || !ct->wide || ct->kind > kTVec || m + ct->comps > n) return fail("bad vector constituent");
            const DVec x = dval(in[i]);
            for (uint32_t k = 0; k < x.n; ++k) v[m++] = dcomp(x, k);
        }
        if (m != n) return fail("vector constituent count mismatch");
        break;
    case OpVectorShuffle: {
        const Type *at = val_type(in[3]), *bt = in.wc >= 5 ? val_type(in[4]) : nullptr;
        if (!at || !bt || at->kind != kTVec || bt->kind != kTVec || !at->wide || !bt->wide || in.wc - 5u != n) return fail("bad OpVectorShuffle");
        const DVec a = dval(in[3]), b = dval(in[4]);
        for (; m < n; ++m) {
            const uint32_t k = in[5 + m] == kNo ? 0 : in[5 + m];
            if (k >= uint32_t{a.n} + b.n) return fail("shuffle index out of range");
            v[m] = k < a.n ? dcomp(a, k) : dcomp(b, k - a.n);
        }
        break;
    }
    case OpVectorExtractDynamic: {
        const Type* vt = in.wc >= 5 ? val_type(in[3]) : nullptr;
        if (!vt || vt->kind != kTVec || !vt->wide || !val_type(in[4])) return fail("bad OpVectorExtractDynamic");
        const DVec x = dval(in[3]);
        set_dvec(rid, rtype, dselect(x, vsrc(in[4])));
        return ok();
    }
    case OpVectorInsertDynamic: {
        const Type *ct = in.wc >= 6 ? val_type(in[4]) : nullptr, *vt = ct ? val_type(in[3]) : nullptr;
        if (!ct || !vt || t->kind != kTVec || !ct->wide || !vt->wide || vt->comps != n || !val_type(in[5])) return fail("bad OpVectorInsertDynamic");
        const Src eq = op2(Op::kIEq, 4, comp(vsrc(in[5]), 0), imm4(0, 1, 2, 3));
        set_dvec(rid, rtype, dsel(eq, false, n, dcomp(dval(in[4]), 0), dval(in[3])));
        return ok();
    }
    default: return fail("unsupported composite operation", in.op);
    }
    set_dvec(rid, rtype, dpack(v, n));
    return ok();
}

// v[i]; out of range gives the first one
DVec Front::dselect(const DVec& v, const Src& i) {
    const Src eq = op2(Op::kIEq, 4, comp(i, 0), imm4(0, 1, 2, 3));
    DVec r = dcomp(v, 0);
    for (uint8_t c = 1; c < v.n; ++c) r = dsel(comp(eq, c), true, 1, dcomp(v, c), r);
    return r;
}

// High words, and v with others in their place
Src Front::dhigh(const DVec& v) {
    Src s[4];
    uint8_t c[4];
    for (uint8_t k = 0; k < v.n; ++k) {
        s[k] = v.s[k / 2], s[k].swizzle = double_swizzle(s[k].swizzle);
        c[k] = static_cast<uint8_t>(2 * (k & 1) + 1);
    }
    return gather(s, c, v.n);
}
DVec Front::dwith_high(const DVec& v, const Src& hi) {
    DVec r = v;
    for (uint32_t k = 0; 2 * k < v.n; ++k) {
        const uint32_t t = temp();
        const bool two = 2 * k + 1 < v.n;
        Src low = v.s[k];
        low.swizzle = swz(swz_comp(low.swizzle, 0) * 2, 0, swz_comp(low.swizzle, 1) * 2, 0);
        emit(Op::kMov, rdst(t, two ? 5 : 1), low);
        emit(Op::kMov, rdst(t, two ? 10 : 2), swizzled(hi, k ? swz(0, 2, 0, 3) : swz(0, 0, 0, 1)));
        r.s[k] = rsrc(t, two ? swz(0, 1, 1, 1) : swz_rep(0));
    }
    return r;
}

// Mantissa in [0.5, 1) and exponent; zeros, infinities and NaN stay themselves
DVec Front::dfrexp(const DVec& x, Src& expo) {
    const uint8_t n = x.n;
    auto field = [&](const DVec& v) { return op2(Op::kAnd, n, op2(Op::kUShr, n, dhigh(v), imm_s(20)), imm_s(0x7ff)); };
    const Src den = op2(Op::kIEq, n, field(x), imm_s(0));
    const DVec v = dsel(den, false, n, dop(Op::kDMul, n, x, dimm(0x1p54)), x);
    const Src e = field(v), special = op2(Op::kOr, n, op2(Op::kIEq, n, e, imm_s(0)), op2(Op::kIEq, n, e, imm_s(0x7ff)));
    expo = op3(Op::kSel, n, special, imm_s(0), op2(Op::kISub, n, e, op3(Op::kSel, n, den, imm_s(1022 + 54), imm_s(1022))));
    const Src hi = op2(Op::kOr, n, op2(Op::kAnd, n, dhigh(v), imm_s(0x800fffffu)), imm_s(1022u << 20));
    return dsel(special, false, n, x, dwith_high(v, hi));
}

// x * 2^e: one multiplication by a power of two rounds the results below the normal numbers
DVec Front::dldexp(const DVec& x, const Src& e) {
    const uint8_t n = x.n;
    auto i = [&](int32_t v) { return imm_s(static_cast<uint32_t>(v)); };
    auto field = [&](const DVec& v) { return op2(Op::kAnd, n, op2(Op::kUShr, n, dhigh(v), imm_s(20)), imm_s(0x7ff)); };
    auto with = [&](const DVec& v, const Src& f) {
        return dwith_high(v, op2(Op::kOr, n, op2(Op::kAnd, n, dhigh(v), imm_s(0x800fffffu)), op2(Op::kShl, n, f, imm_s(20))));
    };
    const Src den = op2(Op::kIEq, n, field(x), imm_s(0));
    const DVec v = dsel(den, false, n, dop(Op::kDMul, n, x, dimm(0x1p54)), x);
    const Src from = field(v), by = op2(Op::kIMin, n, op2(Op::kIMax, n, e, i(-2300)), i(2300));
    const Src sum = op2(Op::kIAdd, n, op2(Op::kISub, n, from, op3(Op::kSel, n, den, i(54), i(0))), by);
    const Src low = op2(Op::kILt, n, sum, i(1)), over = op2(Op::kIGe, n, sum, i(0x7ff));
    const Src f = op2(Op::kIMin, n, op2(Op::kIMax, n, op2(Op::kIAdd, n, sum, op3(Op::kSel, n, low, i(128), i(0))), i(1)), i(0x7fe));
    DVec r = with(v, f);
    r = dsel(low, false, n, dop(Op::kDMul, n, r, dimm(0x1p-128)), r);
    r = dsel(over, false, n, dop(Op::kDMul, n, with(v, i(0x7fe)), dimm(4.0)), r); // infinity of that sign
    return dsel(op2(Op::kOr, n, op2(Op::kIEq, n, from, i(0)), op2(Op::kIEq, n, from, i(0x7ff))), false, n, x, r);
}

// Determinant of the columns c, and their inverse in r: the 4x4 one by pairs of columns (Laplace)
DVec Front::ddet(const DVec* c, uint32_t n, DVec* r) {
    auto at = [&](uint32_t i, uint32_t j) { return dcomp(c[i], j); };
    auto pack2 = [&](const DVec& x, const DVec& y) {
        const DVec v[2] = {x, y};
        return dpack(v, 2);
    };
    auto sum = [&](const DVec& v) { return dop(Op::kDAdd, 1, dcomp(v, 0), dcomp(v, 1)); };
    DVec det;
    if (n == 2) {
        det = dop(Op::kDMad, 1, dneg(at(1, 0)), at(0, 1), dop(Op::kDMul, 1, at(0, 0), at(1, 1)));
        if (!r) return det;
        const DVec d = dop(Op::kDRcp, 1, det), s = pack2(d, dneg(d));
        r[0] = dop(Op::kDMul, 2, pack2(at(1, 1), at(0, 1)), s);
        r[1] = dop(Op::kDMul, 2, pack2(at(1, 0), at(0, 0)), pack2(dneg(d), d));
        return det;
    }
    if (n == 3) {
        DVec rows[3]; // of the adjugate
        for (uint32_t i = 0; i < (r ? 3u : 1u); ++i) rows[i] = dcross(c[(i + 1) % 3], c[(i + 2) % 3]);
        det = ddot(c[0], rows[0]);
        if (!r) return det;
        const DVec d = dop(Op::kDRcp, 1, det);
        for (uint32_t j = 0; j < 3; ++j) {
            const DVec v[3] = {dcomp(rows[0], j), dcomp(rows[1], j), dcomp(rows[2], j)};
            r[j] = dop(Op::kDMul, 3, dpack(v, 3), d);
        }
        return det;
    }
    static constexpr uint8_t kP[6] = {0, 0, 0, 1, 1, 2}, kQ[6] = {1, 2, 3, 2, 3, 3};
    DVec s[6], t[6]; // 2x2 determinants of the first and of the last two columns
    for (uint32_t k = 0; k < 12; k += 2) {
        const uint32_t m = k % 6, x = k < 6 ? 0 : 2;
        auto pick = [&](uint32_t i, const uint8_t* row) { return pack2(at(i, row[m]), at(i, row[m + 1])); };
        const DVec d = dop(Op::kDMad, 2, dneg(pick(x + 1, kP)), pick(x, kQ), dop(Op::kDMul, 2, pick(x, kP), pick(x + 1, kQ)));
        (k < 6 ? s : t)[m] = dcomp(d, 0), (k < 6 ? s : t)[m + 1] = dcomp(d, 1);
    }
    DVec e = dop(Op::kDMul, 2, pack2(s[0], s[2]), pack2(t[5], t[3]));
    e = dop(Op::kDMad, 2, pack2(s[3], s[5]), pack2(t[2], t[0]), e);
    det = sum(dop(Op::kDMad, 2, dneg(pack2(s[1], s[4])), pack2(t[4], t[1]), e));
    if (!r) return det;
    const DVec d = dop(Op::kDRcp, 1, det), plus = pack2(d, dneg(d)), minus = pack2(dneg(d), d);
    static constexpr uint8_t kRow[4][3] = {{1, 2, 3}, {0, 2, 3}, {0, 1, 3}, {0, 1, 2}}, kMinor[4][3] = {{5, 4, 3}, {5, 2, 1}, {4, 2, 0}, {3, 1, 0}};
    for (uint32_t i = 0; i < 4; ++i) {
        DVec v[4];
        for (uint32_t h = 0; h < 2; ++h) { // rows 0 and 1, then 2 and 3
            const DVec* w = h ? s : t;
            auto pick = [&](uint32_t k) { return pack2(at(2 * h + 1, kRow[i][k]), at(2 * h, kRow[i][k])); };
            DVec x = dop(Op::kDMul, 2, pick(0), w[kMinor[i][0]]);
            x = dop(Op::kDMad, 2, dneg(pick(1)), w[kMinor[i][1]], x);
            x = dop(Op::kDMul, 2, dop(Op::kDMad, 2, pick(2), w[kMinor[i][2]], x), i & 1 ? minus : plus);
            v[2 * h] = dcomp(x, 0), v[2 * h + 1] = dcomp(x, 1);
        }
        r[i] = dpack(v, 4);
    }
    return det;
}

bool Front::double_ext(const In& in) {
    const uint32_t rtype = in[1], rid = in[2], g = in[4], nargs = in.wc - 5u;
    const Type *t = ty(rtype), *at = nargs ? val_type(in[5]) : nullptr;
    if (!t || !at) return fail("missing extended instruction operand", g);
    for (uint32_t i = 1; i < nargs; ++i) {
        const Type* x = is_value(in[5 + i]) ? val_type(in[5 + i]) : nullptr;
        if (x && x->kind > kTVec) return fail("bad extended instruction operand", g);
    }
    auto arg = [&](uint32_t i) -> DVec { return i < nargs ? dval(in[5 + i]) : (fail("missing extended instruction operand", g), DVec{}); };
    if (at->kind == kTMat) {
        if (!at->wide || at->count != at->comps || (g != GDeterminant && (g != GMatrixInverse || t->slots != at->slots))) return fail("bad operation on a matrix", g);
        const uint32_t n = at->count, cs = drows(at);
        DVec c[4], r[4];
        for (uint32_t i = 0; i < n; ++i) {
            Src s[2];
            for (uint32_t k = 0; k < cs; ++k) s[k] = vsrc(in[5], i * cs + k);
            c[i] = dsrc(s, static_cast<uint8_t>(n));
        }
        const DVec det = ddet(c, n, g == GMatrixInverse ? r : nullptr);
        if (g == GDeterminant) return set_dvec(rid, rtype, det), ok();
        const uint32_t base = srcs_alloc(t->slots);
        for (uint32_t i = 0; i < n * cs && ok(); ++i) {
            const Src w = dwords(r[i / cs].s[i % cs]);
            srcs_[base + i] = w;
        }
        if (ok()) set_val(rid, rtype, base);
        return ok();
    }
    if (at->kind > kTVec) return fail("bad extended instruction operand", g);
    if (g == GPackDouble2x32 || g == GUnpackDouble2x32) {
        if ((at->comps << at->wide) != 2 || (t->comps << t->wide) != 2 || t->slots != 1) return fail("bad packing of a double");
        set_src(rid, rtype, word_pairs(vsrc(in[5]), 2));
        return ok();
    }
    if (!at->wide) return fail("bad extended instruction operand", g);
    const DVec x = arg(0);
    const uint8_t n = x.n;
    // Results in two parts: in a structure, or the second one through a pointer
    auto two = [&](bool structure, const DVec& first, auto&& second) {
        if (structure) {
            const uint32_t regs = (n + 1u) / 2, b = t->kind == kTStruct && t->count == 2 && t->slots > regs ? srcs_alloc(t->slots) : 0;
            if (t->kind != kTStruct || t->count != 2 || t->slots <= regs) return fail("bad struct result");
            for (uint32_t k = 0; k < regs && ok(); ++k) {
                const Src w = dwords(first.s[k]);
                srcs_[b + k] = w;
            }
            ids_[0] = Id{};
            second(0u);
            for (uint32_t k = 0; regs + k < t->slots && ok(); ++k) {
                const Src w = vsrc(0, k);
                srcs_[b + regs + k] = w;
            }
            ids_[0] = Id{};
            if (ok()) set_val(rid, rtype, b);
            return ok();
        }
        const Id* pi = nargs >= 2 ? &id(in[6]) : nullptr;
        if (!ok() || !pi || pi->kind != kIdPtr) return fail("bad result pointer", g);
        const uint32_t pt = ptrs_[pi->a].type;
        ids_[0] = Id{};
        second(pt);
        if (!ok() || !store(in[6], 0)) return false;
        ids_[0] = Id{};
        set_dvec(rid, rtype, first);
        return ok();
    };
    if (g == GModf || g == GModfStruct) {
        const DVec w = dop(Op::kDTrunc, n, x), f = dop(Op::kDAdd, n, x, dneg(w));
        return two(g == GModfStruct, f, [&](uint32_t type) { set_dvec(0, type ? type : members_[t->first + 1].type, w); });
    }
    if (g == GFrexp || g == GFrexpStruct) {
        Src e;
        const DVec m = dfrexp(x, e);
        return two(g == GFrexpStruct, m, [&](uint32_t type) { set_src(0, type ? type : members_[t->first + 1].type, e); });
    }
    const bool scalar = g == GLength || g == GDistance;
    if (!t->wide || t->kind > kTVec || t->comps != (scalar ? 1 : n)) return fail("bad extended instruction result type", g);
    auto less = [&](const DVec& a, const DVec& b) { return dnarrow(Op::kDLt, n, a, b); };
    // The operand that is not a NaN
    auto number = [&](const DVec& a, const DVec& b, bool max) {
        return dsel(op2(Op::kOr, n, dnarrow(Op::kDNe, n, a, a), max ? less(a, b) : less(b, a)), false, n, b, a);
    };
    DVec r;
    switch (g) {
    case GRound: case GRoundEven: r = dop(Op::kDRound, n, x); break;
    case GTrunc: r = dop(Op::kDTrunc, n, x); break;
    case GFAbs: r = dabs(x); break;
    case GFSign: r = dop(Op::kDSign, n, x); break;
    case GFloor: r = dop(Op::kDFloor, n, x); break;
    case GCeil: r = dop(Op::kDCeil, n, x); break;
    case GFract: r = dop(Op::kDFract, n, x); break;
    case GSqrt: r = dop(Op::kDSqrt, n, x); break;
    case GInverseSqrt: r = dop(Op::kDRsq, n, x); break;
    case GFMin: r = dop(Op::kDMin, n, x, arg(1)); break;
    case GFMax: r = dop(Op::kDMax, n, x, arg(1)); break;
    case GFClamp: r = dop(Op::kDMin, n, dop(Op::kDMax, n, x, arg(1)), arg(2)); break;
    case GNMin: r = number(x, arg(1), false); break;
    case GNMax: r = number(x, arg(1), true); break;
    case GNClamp: r = number(number(x, arg(1), true), arg(2), false); break;
    case GFMix: r = dop(Op::kDMad, n, dop(Op::kDAdd, n, arg(1), dneg(x)), arg(2), x); break;
    case GStep: r = dsel(dnarrow(Op::kDGe, n, arg(1), x), false, n, dimm(1.0), dimm(0.0)); break;
    case GSmoothStep: {
        const DVec q = dop(Op::kDDiv, n, dop(Op::kDAdd, n, arg(2), dneg(x)), dop(Op::kDAdd, n, arg(1), dneg(x)), {}, true);
        r = dop(Op::kDMul, n, dop(Op::kDMul, n, q, q), dop(Op::kDMad, n, q, dimm(-2.0), dimm(3.0)));
        break;
    }
    case GFma: r = dop(opt_.double_fma ? Op::kDFma : Op::kDMad, n, x, arg(1), arg(2)); break;
    case GLdexp: {
        const Type* et = nargs >= 2 ? val_type(in[6]) : nullptr;
        if (!et || et->scalar != kTInt || et->comps != n) return fail("bad ldexp operand");
        r = dldexp(x, vsrc(in[6]));
        break;
    }
    case GLength: case GDistance: {
        const DVec v = g == GLength ? x : dop(Op::kDAdd, n, x, dneg(arg(1)));
        r = n == 1 ? dabs(v) : dop(Op::kDSqrt, 1, ddot(v, v));
        break;
    }
    case GCross: {
        const DVec b = arg(1);
        if (n != 3 || b.n != 3) return fail("bad cross product");
        r = dcross(x, b);
        break;
    }
    case GNormalize: r = n == 1 ? dop(Op::kDSign, 1, x) : dop(Op::kDMul, n, x, dop(Op::kDRsq, 1, ddot(x, x))); break;
    case GFaceForward: r = dsel(dnarrow(Op::kDLt, 1, ddot(arg(2), arg(1)), dimm(0.0)), true, n, x, dneg(x)); break;
    case GReflect: {
        const DVec nv = arg(1), d = ddot(nv, x);
        r = dop(Op::kDMad, n, dneg(dop(Op::kDAdd, 1, d, d)), nv, x);
        break;
    }
    case GRefract: {
        const DVec nv = arg(1), eta = dcomp(arg(2), 0), d = ddot(nv, x);
        const DVec k = dop(Op::kDMad, 1, dneg(dop(Op::kDMul, 1, eta, eta)), dop(Op::kDMad, 1, dneg(d), d, dimm(1.0)), dimm(1.0));
        const DVec f = dop(Op::kDMad, 1, eta, d, dop(Op::kDSqrt, 1, k));
        const DVec v = dop(Op::kDMad, n, dneg(f), nv, dop(Op::kDMul, n, x, eta));
        r = dsel(dnarrow(Op::kDLt, 1, k, dimm(0.0)), true, n, dimm(0.0), v);
        break;
    }
    default: return fail("GLSL.std.450 instruction without a form for doubles", g);
    }
    set_dvec(rid, rtype, r);
    return ok();
}

} // namespace gpu::shader::spv
