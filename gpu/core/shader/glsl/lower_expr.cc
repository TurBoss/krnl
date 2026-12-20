// GLSL lowering: expressions, operators, constructors, built-in intrinsics and calls
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/glsl/lower_internal.h"

namespace gpu::shader::glsl {

bool Lower::pure(uint32_t id) const { return pure_expr(sh, id); }


bool Lower::reads_writable_global(uint32_t id) const {
    if (id == kNone) return false;
    const Node& n = sh.nodes[id];
    switch (n.kind) {
    case NK::kConst: return false;
    case NK::kVar: {
        const Symbol& s = sh.syms[n.a];
        return (s.flags & kSymGlobal) && s.qual != Qual::kUniform && s.qual != Qual::kAttribute &&
               !(s.flags & kSymReadOnly) && s.qual != Qual::kVertIn && s.qual != Qual::kPatchIn && !(s.qual == Qual::kVarying && sh.stage == Stage::kFragment);
    }
    case NK::kField: case NK::kSwizzle: return reads_writable_global(n.a);
    case NK::kCall: case NK::kIntrin: case NK::kCtor:
        for (uint32_t i = 0; i < n.c; ++i)
            if (reads_writable_global(list_at(sh, n, i))) return true;
        return false;
    default: return reads_writable_global(n.a) || reads_writable_global(n.b) || reads_writable_global(n.c);
    }
}

Val Lower::compare(const Val& a0, const Val& b0, bool eq) {
    Vec<SlotDesc> sl;
    slot_list(sh, a0.t, sl);
    Val acc;
    for (uint32_t k = 0; k < sl.size(); ++k) {
        Val a = a0, b = b0;
        if (sl[k].base == Base::kDouble) {
            auto pair = [&](const Val& v) {
                Src s = src(v, k);
                s.swizzle = swz(swz_comp(s.swizzle, 0) / 2, swz_comp(s.swizzle, 2) / 2, 0, 0);
                return s;
            };
            const Val e = tmp(mk(Base::kBool, sl[k].n / 2));
            const Src sa = pair(a), sb = pair(b);
            emit(Op::kDEq, dst(e, 0, mask_n(e.t.rows)), sa, sb);
            const Val r = reduce(e, Op::kAnd);
            acc = k ? alu(Op::kAnd, mk(Base::kBool), acc, r) : r;
            continue;
        }
        const uint8_t n = sl[k].n;
        const Op op = sl[k].base == Base::kFloat ? Op::kSeq : Op::kIEq;
        Val e = tmp(mk(Base::kBool, n));
        if (op == Op::kIEq) a = plain(a), b = plain(b);
        Src sa = src(a, k), sb = src(b, k);
        Val na, nb;
        if (sl[k].base == Base::kBool && a.file == File::kConst) {
            na = tmp(mk(Base::kBool, n));
            emit(Op::kINe, dst(na, 0, mask_n(n)), sa, src(iimm(0)));
            sa = src(na);
        }
        if (sl[k].base == Base::kBool && b.file == File::kConst) {
            nb = tmp(mk(Base::kBool, n));
            emit(Op::kINe, dst(nb, 0, mask_n(n)), sb, src(iimm(0)));
            sb = src(nb);
        }
        emit(op, dst(e, 0, mask_n(n)), sa, sb);
        Val r = reduce(e, Op::kAnd);
        if (!k) acc = r;
        else acc = alu(Op::kAnd, mk(Base::kBool), acc, r);
    }
    if (!eq) acc = alu(Op::kNot, mk(Base::kBool), acc);
    return acc;
}

// Product of matrices of doubles, or of one and a vector
Val Lower::product(const Val& a, const Val& b, const Type& rt) {
    auto column = [&](const Val& v, uint32_t k) {
        Val c = v;
        if (v.t.matrix()) static_index(c, k);
        return c;
    };
    const Val r = tmp(rt);
    if (!a.t.matrix()) {
        for (uint8_t j = 0; j < b.t.cols; ++j) put(r, 0, j, dot(a, column(b, j)));
        return r;
    }
    const Type c = mk(rt.base, rt.rows);
    for (uint32_t j = 0; j < rt.cols; ++j) {
        const Val bj = column(b, j);
        Val sum = alu(Op::kMul, c, column(a, 0), comp(bj, 0));
        for (uint8_t k = 1; k < a.t.cols; ++k) sum = alu(Op::kMad, c, column(a, k), comp(bj, k), sum);
        if (!rt.matrix()) return sum;
        store(column(r, j), sum);
    }
    return r;
}

Val Lower::binary(uint8_t op, const Val& a, const Val& b, const Type& rt) {
    const bool fl = a.t.real(), un = a.t.base == Base::kUint;
    switch (op) {
    case kAdd: return alu(fl ? Op::kAdd : Op::kIAdd, rt, a, b);
    case kSub: return fl ? alu(Op::kAdd, rt, a, neg(b)) : alu(Op::kISub, rt, a, b);
    case kDiv: return alu(fl ? Op::kDiv : un ? Op::kUDiv : Op::kIDiv, rt, a, b);
    case kMul:
        if (!fl) return alu(Op::kIMul, rt, a, b);
        if (a.t.dbl() && (a.t.matrix() ? b.t.matrix() || b.t.vector() : a.t.vector() && b.t.matrix())) return product(a, b, rt);
        if (a.t.matrix() && b.t.matrix()) {
            Val r = tmp(rt);
            for (uint8_t j = 0; j < b.t.cols; ++j) {
                Val bj = b;
                static_index(bj, j);
                for (uint8_t k = 0; k < a.t.cols; ++k) {
                    Val ak = a;
                    static_index(ak, k);
                    if (!k) emit(Op::kMul, dst(r, j, mask_n(rt.rows)), src(ak), src(bcast(comp(bj, 0), 4)));
                    else emit(Op::kMad, dst(r, j, mask_n(rt.rows)), src(ak), src(bcast(comp(bj, k), 4)), src(with_type(r, rt), j));
                }
            }
            return r;
        }
        if (a.t.matrix() && b.t.vector()) {
            Val r = tmp(rt);
            for (uint8_t k = 0; k < a.t.cols; ++k) {
                Val ak = a;
                static_index(ak, k);
                if (!k) emit(Op::kMul, dst(r, 0, mask_n(rt.rows)), src(ak), src(comp(b, 0)));
                else emit(Op::kMad, dst(r, 0, mask_n(rt.rows)), src(ak), src(comp(b, k)), src(r));
            }
            return r;
        }
        if (a.t.vector() && b.t.matrix()) {
            Val r = tmp(rt);
            const Op dp = a.t.rows == 2 ? Op::kDp2 : a.t.rows == 3 ? Op::kDp3 : Op::kDp4;
            for (uint8_t j = 0; j < b.t.cols; ++j) {
                Val bj = b;
                static_index(bj, j);
                emit(dp, dst(r, 0, static_cast<uint8_t>(1u << j)), src(a), src(bj));
            }
            return r;
        }
        return alu(Op::kMul, rt, a, b);
    case kLt: return alu(fl ? Op::kSlt : un ? Op::kULt : Op::kILt, rt, a, b);
    case kGt: return fl ? alu(Op::kSgt, rt, a, b) : alu(un ? Op::kULt : Op::kILt, rt, b, a);
    case kLe: return fl ? alu(Op::kSle, rt, a, b) : alu(un ? Op::kUGe : Op::kIGe, rt, b, a);
    case kGe: return alu(fl ? Op::kSge : un ? Op::kUGe : Op::kIGe, rt, a, b);
    case kEq: return compare(a, b, true);
    case kNe: return compare(a, b, false);
    case kXor: case kBitXor: return alu(Op::kXor, rt, a, b);
    case kMod: return alu(un ? Op::kUMod : Op::kIMod, rt, a, b);
    case kShl: return alu(Op::kShl, rt, a, b);
    case kShr: return alu(un ? Op::kUShr : Op::kIShr, rt, a, b);
    case kBitAnd: return alu(Op::kAnd, rt, a, b);
    case kBitOr: return alu(Op::kOr, rt, a, b);
    default: fail("internal error: bad binary operator"); return a;
    }
}

Val Lower::assign(const Node& n, bool want) {
    const Val d = ref(n.a);
    Val v = expr(n.b);
    if (n.op != kAssignOp) v = binary(n.op, load(d), v, n.type);
    store(d, v);
    (void)want;
    return v;
}

Val Lower::incdec(const Node& n, bool want) {
    const Val d = ref(n.a);
    Val cur = load(d);
    const bool post = (n.op == kPostInc || n.op == kPostDec) && want;
    if (post) cur = materialize(cur);
    const bool inc = n.op == kPreInc || n.op == kPostInc;
    const Val one = n.type.real() ? fimm(inc ? 1.0f : -1.0f) : iimm(inc ? 1 : -1);
    const Val v = alu(n.type.real() ? Op::kAdd : Op::kIAdd, n.type, cur, one);
    store(d, v);
    return post ? cur : v;
}

// Columns from first on of matrix r of doubles: x on the diagonal, zeros elsewhere
void Lower::diagonal(const Val& r, uint32_t first, const Val& x) {
    const Val s = plain(x);
    for (uint32_t j = first; j < r.t.cols; ++j) {
        Val d = r;
        static_index(d, j);
        store(d, with_type(dimm(0.0), d.t));
        if (j < r.t.rows) store(comp(d, static_cast<uint8_t>(j)), s);
    }
}

Val Lower::ctor(const Node& n) {
    const Type t = n.type;
    if (!basic(t) && !t.matrix()) {
        Val r = tmp(t);
        uint32_t off = 0;
        for (uint32_t i = 0; i < n.c; ++i) {
            const Val a = expr(list_at(sh, n, i));
            Val d = r;
            d.index += off, d.t = a.t, d.fresh = false;
            copy(d, a);
            off += slots(sh, a.t);
        }
        return r;
    }
    // Convert each argument to the target base type, then gather components
    Vec<Val> args;
    for (uint32_t i = 0; i < n.c; ++i) args.push(convert(load(expr(list_at(sh, n, i))), t.base));
    const Val a0 = args[0];
    if (t.scalar()) return with_type(comp(a0, 0), t);
    if (args.size() == 1 && a0.t.scalar()) {
        if (!t.matrix()) return with_type(bcast(a0, t.rows), t);
        Val r = tmp(t);
        if (t.dbl()) return diagonal(r, 0, a0), r;
        for (uint8_t j = 0; j < t.cols; ++j) {
            uint32_t e[4] = {0, 0, 0, 0};
            e[j < 4 ? j : 0] = j < t.rows ? f2u(1.0f) : 0;
            emit(Op::kMul, dst(r, j, mask_n(t.rows)), src(bcast(a0, 4)), src(vimm(e, 4, Base::kFloat)));
        }
        return r;
    }
    if (args.size() == 1 && a0.t.matrix() && t.matrix()) {
        Val r = tmp(t);
        if (t.dbl()) {
            const uint8_t rows = a0.t.rows < t.rows ? a0.t.rows : t.rows;
            diagonal(r, rows < t.rows ? 0 : a0.t.cols, dimm(1.0));
            for (uint32_t j = 0; j < t.cols && j < a0.t.cols; ++j) {
                Val c = a0, d = r;
                static_index(c, j), static_index(d, j);
                c.t.rows = d.t.rows = rows;
                store(d, c);
            }
            return r;
        }
        for (uint8_t j = 0; j < t.cols; ++j) {
            uint32_t e[4] = {0, 0, 0, 0};
            if (j < 4) e[j] = f2u(1.0f);
            const uint8_t rows = a0.t.rows < t.rows ? a0.t.rows : t.rows;
            if (j >= a0.t.cols || rows < t.rows) emit(Op::kMov, dst(r, j, mask_n(t.rows)), src(vimm(e, 4, Base::kFloat)));
            if (j < a0.t.cols) {
                Val c = a0;
                static_index(c, j);
                mov(dst(r, j, mask_n(rows)), c);
            }
        }
        return r;
    }
    // General gather: (argument, slot, component) for every scalar in order
    struct Piece {
        uint32_t arg, slot;
        uint8_t comp;
    };
    Vec<Piece> pieces;
    for (uint32_t i = 0; i < args.size(); ++i) {
        const Type& at = args[i].t;
        for (uint8_t c = 0; c < at.cols; ++c)
            for (uint8_t r = 0; r < at.rows; ++r) pieces.push({i, c, r});
    }
    const uint32_t need = t.rows * t.cols;
    // Single destination slot fed from one source slot: just a swizzle
    if (t.cols == 1) {
        bool one = true;
        for (uint32_t p = 1; p < need; ++p)
            one = one && pieces[p].arg == pieces[0].arg && pieces[p].slot == pieces[0].slot;
        if (one) {
            Val v = args[pieces[0].arg];
            if (v.t.matrix()) static_index(v, pieces[0].slot);
            uint8_t c[4];
            for (uint8_t i = 0; i < 4; ++i) c[i] = swz_comp(v.swz, pieces[i < need ? i : need - 1].comp);
            v.swz = swz(c[0], c[1], c[2], c[3]);
            v.t = t;
            return v;
        }
    }
    Val r = tmp(t);
    for (uint32_t p = 0; p < need;) {
        const uint32_t col = p / t.rows;
        uint32_t q = p;
        uint8_t mask = 0, sw[4] = {0, 0, 0, 0};
        Val sv = args[pieces[p].arg];
        if (sv.t.matrix()) static_index(sv, pieces[p].slot);
        while (q < need && q / t.rows == col && pieces[q].arg == pieces[p].arg && pieces[q].slot == pieces[p].slot) {
            const uint8_t dc = static_cast<uint8_t>(q % t.rows);
            mask |= static_cast<uint8_t>(1u << dc);
            sw[dc] = swz_comp(sv.swz, pieces[q].comp);
            ++q;
        }
        if (t.dbl()) {
            Val d = r;
            if (t.matrix()) static_index(d, col);
            uint8_t to[4] = {0, 0, 0, 0}, from[4] = {0, 0, 0, 0};
            for (uint32_t i = p; i < q; ++i) to[i - p] = static_cast<uint8_t>(i % t.rows), from[i - p] = swz_comp(sv.swz, pieces[i].comp);
            d.swz = swz(to[0], to[1], to[2], to[3]), sv.swz = swz(from[0], from[1], from[2], from[3]);
            d.t.rows = sv.t.rows = static_cast<uint8_t>(q - p);
            store(d, sv);
            p = q;
            continue;
        }
        sv.swz = swz(sw[0], sw[1], sw[2], sw[3]);
        // Lanes follow the destination mask, so a constant must resolve all four of them
        if (sv.file == File::kImm) sv.t = mk(sv.t.base, 4);
        mov(dst(r, col, mask), sv);
        p = q;
    }
    return r;
}

Val Lower::sym_by_name(const char* name) {
    for (uint32_t i = 0; i < sh.prelude_syms; ++i)
        if (str_eq(sh.names.str(sh.syms[i].name), name)) return load(var(i));
    fail("internal error: missing built-in");
    return {};
}

// atan(t) for t in [0, 1]: reduction around tan(pi/6), odd series to t^11
Val Lower::atan01(const Val& t) {
    const Type ft = t.t;
    const Val big = alu(Op::kSgt, ft.with(Base::kBool), t, fimm(0.26794919f));
    const Val num = f2(Op::kAdd, t, fimm(-0.57735027f));
    const Val den = alu(Op::kMad, ft, t, fimm(0.57735027f), fimm(1.0f));
    const Val red = f2(Op::kDiv, num, den);
    const Val x = sel(big, red, t);
    const Val z = f2(Op::kMul, x, x);
    constexpr float kC[] = {-1.0f / 11, 1.0f / 9, -1.0f / 7, 1.0f / 5, -1.0f / 3, 1.0f};
    Val p = alu(Op::kMad, ft, z, fimm(kC[0]), fimm(kC[1]));
    for (int i = 2; i < 6; ++i) p = alu(Op::kMad, ft, p, z, fimm(kC[i]));
    p = f2(Op::kMul, p, x);
    const Val off = sel(big, with_type(bcast(fimm(kPi / 6), ft.rows), ft), with_type(bcast(fimm(0.0f), ft.rows), ft));
    return f2(Op::kAdd, p, off);
}

// acos via Abramowitz-Stegun 4.4.46 (|err| < 2e-8)
Val Lower::acos_(const Val& x) {
    const Type ft = x.t;
    Val a = x;
    a.abs = true, a.neg = false;
    constexpr float kC[] = {-0.0012624911f, 0.0066700901f, -0.0170881256f, 0.0308918810f,
                            -0.0501743046f, 0.0889789874f, -0.2145988016f, 1.5707963050f};
    Val p = alu(Op::kMad, ft, a, fimm(kC[0]), fimm(kC[1]));
    for (int i = 2; i < 8; ++i) p = alu(Op::kMad, ft, p, a, fimm(kC[i]));
    const Val s = f1(Op::kSqrt, f2(Op::kAdd, neg(a), fimm(1.0f)));
    const Val r = f2(Op::kMul, s, p);
    const Val ltz = alu(Op::kSlt, ft.with(Base::kBool), x, fimm(0.0f));
    return sel(ltz, f2(Op::kAdd, neg(r), fimm(kPi)), r);
}

// Biased exponents of doubles, and doubles with others in their place
Val Lower::exponent(const Val& v) {
    const Type U = v.t.with(Base::kUint);
    return alu(Op::kAnd, U, alu(Op::kUShr, U, high_words(v), uimm(20, mk(Base::kUint))), uimm(0x7ff, mk(Base::kUint)));
}
Val Lower::high_words(const Val& v) {
    const Val r = tmp(v.t.with(Base::kUint)), p = plain(v);
    for (uint8_t j = 0; j < v.t.rows; ++j) {
        const Val w = words(p, j, false);
        emit(Op::kMov, dst(r, 0, static_cast<uint8_t>(1u << j)), src(comp(w, 1)));
    }
    return r;
}
Val Lower::with_exponent(const Val& v, const Val& e) {
    const Type U = v.t.with(Base::kUint), S = mk(Base::kUint);
    const Val hi = alu(Op::kOr, U, alu(Op::kAnd, U, high_words(v), uimm(0x800fffff, S)), alu(Op::kShl, U, e, uimm(20, S)));
    const Val r = gathered(plain(v));
    for (uint8_t j = 0; j < v.t.rows; ++j) {
        const Val w = words(r, j, false);
        emit(Op::kMov, dst(w, 0, static_cast<uint8_t>(2u << 2 * (j & 1))), src(bcast(comp(hi, j), 4)));
    }
    return r;
}

// v * 2^e: one multiplication by a power of two rounds the results below the normal numbers
Val Lower::ldexp_doubles(const Val& v, const Val& e) {
    const Type I = v.t.with(Base::kInt), U = v.t.with(Base::kUint), B = v.t.with(Base::kBool);
    auto wide = [&](int32_t x) { return with_type(iimm(x), I); };
    const Val e0 = exponent(v), den = alu(Op::kIEq, B, e0, iimm(0)), x = sel(den, f2(Op::kMul, v, dimm(0x1p54)), v);
    const Val from = exponent(x), by = alu(Op::kIMin, I, alu(Op::kIMax, I, e, iimm(-2300)), iimm(2300));
    const Val sum = alu(Op::kIAdd, I, alu(Op::kISub, I, with_type(from, I), sel(den, wide(54), wide(0))), by);
    const Val low = alu(Op::kILt, B, sum, iimm(1)), over = alu(Op::kIGe, B, sum, iimm(0x7ff));
    const Val field = alu(Op::kIMin, I, alu(Op::kIMax, I, alu(Op::kIAdd, I, sum, sel(low, wide(128), wide(0))), iimm(1)), iimm(0x7fe));
    Val r = with_exponent(x, with_type(field, U));
    r = sel(low, f2(Op::kMul, r, dimm(0x1p-128)), r);
    r = sel(over, f2(Op::kMul, with_exponent(x, with_type(wide(0x7fe), U)), dimm(4.0)), r); // infinity of that sign
    const Val special = alu(Op::kOr, B, alu(Op::kIEq, B, from, iimm(0)), alu(Op::kIEq, B, from, iimm(0x7ff)));
    return sel(special, v, r); // zeros, infinities and NaN
}

// Results in two parts: the first or both are stored through d, the other is returned
Val Lower::split(In in, const Val* a, const Val* d) {
    const Type t = a[0].t, B = t.with(Base::kBool), U = t.with(Base::kUint);
    auto u = [&](uint32_t x) { return uimm(x, mk(Base::kUint)); };
    if (in == In::kModf) {
        const Val w = f1(Op::kTrunc, a[0]), r = f2(Op::kAdd, a[0], neg(w));
        store(d[0], w);
        return r;
    }
    if (in == In::kFrexp && t.dbl()) {
        const Val v = plain(a[0]), e0 = exponent(v), den = alu(Op::kIEq, B, e0, u(0));
        const Val x = sel(den, f2(Op::kMul, v, dimm(0x1p54)), v), e = exponent(x);
        const Val special = alu(Op::kOr, B, alu(Op::kIEq, B, e, u(0)), alu(Op::kIEq, B, e, u(0x7ff)));
        const Val bias = sel(den, with_type(u(1022 + 54), U), with_type(u(1022), U));
        store(d[0], with_type(sel(special, with_type(u(0), U), alu(Op::kISub, U, e, bias)), t.with(Base::kInt)));
        return sel(special, v, with_exponent(x, with_type(u(1022), U)));
    }
    if (in == In::kFrexp) { // zeros, infinities and NaN stay themselves
        auto expo = [&](const Val& v) { return alu(Op::kAnd, U, alu(Op::kUShr, U, with_type(v, U), u(23)), u(0xff)); };
        const Val den = alu(Op::kIEq, B, expo(a[0]), u(0)), x = sel(den, f2(Op::kMul, a[0], fimm(0x1p25f)), a[0]), e = expo(x);
        const Val special = alu(Op::kOr, B, alu(Op::kIEq, B, e, u(0)), alu(Op::kIEq, B, e, u(0xff)));
        const Val m = alu(Op::kOr, U, alu(Op::kAnd, U, with_type(x, U), u(0x807fffff)), u(0x3f000000));
        const Val zero = with_type(u(0), U), bias = sel(den, with_type(u(126 + 25), U), with_type(u(126), U));
        store(d[0], with_type(sel(special, zero, alu(Op::kISub, U, e, bias)), t.with(Base::kInt)));
        return sel(special, a[0], with_type(m, t));
    }
    if (in == In::kUaddCarry || in == In::kUsubBorrow) {
        const bool add = in == In::kUaddCarry;
        const Val r = alu(add ? Op::kIAdd : Op::kISub, t, a[0], a[1]);
        store(d[0], with_type(alu(Op::kAnd, t, add ? alu(Op::kULt, B, r, a[0]) : alu(Op::kULt, B, a[0], a[1]), u(1)), t));
        return r;
    }
    // High word of the product from 16-bit halves
    auto lo = [&](const Val& v) { return alu(Op::kAnd, U, v, u(0xffff)); };
    auto hi = [&](const Val& v) { return alu(Op::kUShr, U, v, u(16)); };
    auto add = [&](const Val& x, const Val& y) { return alu(Op::kIAdd, U, x, y); };
    auto mul = [&](const Val& x, const Val& y) { return alu(Op::kIMul, U, x, y); };
    const Val al = lo(a[0]), ah = hi(a[0]), bl = lo(a[1]), bh = hi(a[1]), lh = mul(al, bh), hl = mul(ah, bl);
    const Val mid = add(hi(mul(al, bl)), add(lo(lh), lo(hl)));
    Val h = add(add(mul(ah, bh), hi(lh)), add(hi(hl), hi(mid)));
    if (in == In::kImulExtended) {
        const Val zero = with_type(iimm(0), t);
        for (int k = 0; k < 2; ++k) h = alu(Op::kISub, U, h, sel(alu(Op::kILt, B, a[k], iimm(0)), a[1 - k], zero));
    }
    const Val low = alu(Op::kIMul, t, a[0], a[1]);
    store(d[0], with_type(h, t));
    store(d[1], low);
    return {};
}

// Number of the highest set bit, -1 without one: the exponent of it as a float
Val Lower::msb(const Val& v, const Type& rt) {
    auto u = [&](uint32_t x) { return uimm(x, mk(Base::kUint)); };
    const Type U = rt.with(Base::kUint);
    Val x = v;
    for (uint32_t s = 1; s <= 16; s *= 2) x = alu(Op::kOr, U, x, alu(Op::kUShr, U, x, u(s)));
    const Val top = alu(Op::kXor, U, x, alu(Op::kUShr, U, x, u(1)));
    const Val e = alu(Op::kISub, rt, alu(Op::kUShr, U, with_type(alu(Op::kU2F, rt.with(Base::kFloat), top), U), u(23)), iimm(127));
    return sel(alu(Op::kIEq, rt.with(Base::kBool), v, iimm(0)), with_type(iimm(-1), rt), e);
}

Val Lower::bit_op(In in, const Type& rt, const Val* a) {
    const Type S = mk(Base::kUint), B = mk(Base::kBool);
    auto u = [&](uint32_t x) { return uimm(x, S); };
    const Val v = plain(a[0]);
    switch (in) {
    case In::kBitCount: {
        Val x = alu(Op::kISub, rt, v, alu(Op::kAnd, rt, alu(Op::kUShr, rt, v, u(1)), u(0x55555555)));
        x = alu(Op::kIAdd, rt, alu(Op::kAnd, rt, x, u(0x33333333)), alu(Op::kAnd, rt, alu(Op::kUShr, rt, x, u(2)), u(0x33333333)));
        x = alu(Op::kAnd, rt, alu(Op::kIAdd, rt, x, alu(Op::kUShr, rt, x, u(4))), u(0x0f0f0f0f));
        return alu(Op::kUShr, rt, alu(Op::kIMul, rt, x, u(0x01010101)), u(24));
    }
    case In::kBitfieldReverse: {
        constexpr uint32_t kMask[5] = {0x55555555u, 0x33333333u, 0x0f0f0f0fu, 0x00ff00ffu, 0x0000ffffu};
        Val x = v;
        for (uint32_t i = 0; i < 5; ++i)
            x = alu(Op::kOr, rt, alu(Op::kAnd, rt, alu(Op::kUShr, rt, x, u(1u << i)), u(kMask[i])), alu(Op::kShl, rt, alu(Op::kAnd, rt, x, u(kMask[i])), u(1u << i)));
        return x;
    }
    case In::kFindLsb: return msb(alu(Op::kAnd, rt, v, alu(Op::kINeg, rt, v)), rt);
    case In::kFindMsb: return msb(v.t.base == Base::kInt ? alu(Op::kXor, rt, v, alu(Op::kIShr, rt, v, u(31))) : v, rt);
    case In::kBitfieldInsert: {
        const Val ones = alu(Op::kISub, S, alu(Op::kShl, S, u(1), a[3]), u(1)), all = sel(alu(Op::kIGe, B, a[3], iimm(32)), u(~0u), ones);
        const Val mask = alu(Op::kShl, S, all, a[2]);
        return alu(Op::kOr, rt, alu(Op::kAnd, rt, v, alu(Op::kNot, S, mask)), alu(Op::kAnd, rt, alu(Op::kShl, rt, a[1], a[2]), mask));
    }
    default: { // kBitfieldExtract: the field to the top, then down with sign or zeros
        const Val up = alu(Op::kISub, S, alu(Op::kISub, S, u(32), a[1]), a[2]), down = alu(Op::kISub, S, u(32), a[2]);
        const Val x = alu(rt.base == Base::kInt ? Op::kIShr : Op::kUShr, rt, alu(Op::kShl, rt, v, up), down);
        return sel(alu(Op::kIEq, B, a[2], iimm(0)), with_type(iimm(0), rt), x);
    }
    }
}

// Input arg at another place of the pixel: the centroid, sample at.x or at.xy from the centre. Its components may be
// spread over registers shared with other inputs
Val Lower::interp_at(In in, uint32_t arg, const Type& rt, const Val& at) {
    const Type I = mk(Base::kInt);
    uint32_t slot = 0, step = 0, id = arg;
    Val dyn;
    auto scan = [&](auto& self, uint32_t n) -> Type {
        const Node& x = sh.nodes[n];
        if (x.kind == NK::kVar) return id = x.a, eff_type(x.a);
        const Type t = self(self, x.a);
        if (x.kind == NK::kField) {
            for (uint32_t k = 0; k < x.b; ++k) slot += slots(sh, sh.members[sh.structs[t.strct].first + k].type);
            return sh.members[sh.structs[t.strct].first + x.b].type;
        }
        const Type e = t.arr() ? t.elem() : t.col();
        const uint32_t n1 = t.arr() ? slots(sh, e) : 1;
        if (sh.nodes[x.b].kind == NK::kConst) return slot += sh.consts[sh.nodes[x.b].a] * n1, e;
        const Val o = alu(Op::kIMul, I, load(expr(x.b)), iimm(static_cast<int32_t>(n1)));
        dyn = step ? alu(Op::kIAdd, I, dyn, o) : o;
        step = divisor(step, n1);
        return e;
    };
    scan(scan, arg);
    if (!ok) return {};
    const Symbol& s = sh.syms[id];
    const SymLink& l = links[id];
    Vec<SlotDesc> sl;
    slot_list(sh, eff_type(id), sl);
    uint8_t sidx = 0;
    const bool user = s.bi == Bi::kNone, dist = is_distance(s.bi);
    const Sem sem = user || dist ? Sem::kGeneric : out_sem(s.bi, sidx);
    const Interp ip = s.flags & kSymFlat ? Interp::kFlat : s.flags & kSymNoPersp ? Interp::kNoPerspective : Interp::kSmooth;
    const Op op = in == In::kInterpCentroid ? Op::kInterpC : in == In::kInterpSample ? Op::kInterpS : Op::kInterpO;
    Val where = at;
    if (in == In::kInterpOffset && (sh.flags & kShUpperLeft)) { // the axes of kFragCoord, while y of the offset points up
        const Val up = materialize(at);
        emit(Op::kMov, dst(up, 0, 2), src(neg(at)));
        where = up;
    }
    const Src place = where.file == File::kNone ? Src{} : src(where);
    auto value = [&](uint32_t k) {
        const Val r = tmp(rt);
        if ((user || dist) && l.slot == kNone) return emit(Op::kMov, dst(r, 0, mask_n(rt.rows)), src(fimm(0.0f))), r;
        for (uint8_t c = 0; c < rt.rows;) {
            auto find = [&](uint8_t j) { // register * 4 + component
                if (dist) return l.slot * 4 + k;
                if (user && l.packed && !l.aligned) return l.slot + sl[k].comp + j;
                return ((user ? l.slot : sidx) + k) * 4 + (user && l.aligned ? l.comp : 0u) + j;
            };
            const uint32_t from = find(c), reg = from / 4;
            uint8_t m1 = 0, sw[4] = {};
            for (; c < rt.rows && find(c) / 4 == reg; ++c) m1 |= static_cast<uint8_t>(1u << c), sw[c] = static_cast<uint8_t>(find(c) & 3);
            uint8_t lanes = 0;
            for (uint8_t j = 0; j < 4; ++j) lanes |= m1 >> j & 1 ? static_cast<uint8_t>(1u << sw[j]) : uint8_t{0};
            const uint32_t i = m.input(sem, static_cast<uint8_t>(reg), ip, lanes);
            m.inputs[i].mask |= lanes;
            emit(op, dst(r, 0, m1), isrc(i, swz(sw[0], sw[1], sw[2], sw[3])), place);
        }
        return r;
    };
    if (!step) return value(slot);
    const Val idx = reg(dyn);
    Val r = value(slot % step);
    for (uint32_t k = slot % step + step; k < sl.size(); k += step)
        r = sel(alu(Op::kIEq, mk(Base::kBool), idx, iimm(static_cast<int32_t>(k) - static_cast<int32_t>(slot))), value(k), r);
    return r;
}

// a: sampler, coordinates, then bias, lod or gradients, then the texel offset
Val Lower::sample(In in, const Type& rt, const Val* a) {
    if (a[0].samp == kNone) {
        fail("sampler not bound");
        return a[0];
    }
    if (a[0].samp_dyn == kNone) return sample_unit(in, rt, a);
    // Dynamically indexed sampler array: fetch from every unit, keep the one the index names
    const Val idx{.t = mk(Base::kInt), .file = File::kTemp, .swz = swz_rep(a[0].samp_dyn_comp), .index = a[0].samp_dyn};
    Val one[5] = {a[0], a[1], a[2], a[3], a[4]};
    one[0].samp_dyn = kNone;
    Val r = sample_unit(in, rt, one);
    for (uint32_t k = a[0].samp_step; k < a[0].samp_n; k += a[0].samp_step) {
        one[0].samp = a[0].samp + k;
        r = sel(alu(Op::kIEq, mk(Base::kBool), idx, iimm(static_cast<int32_t>(k))), sample_unit(in, rt, one), r);
    }
    return r;
}

// Size query: width, height, depth or layers, levels; 1D arrays have the layers in .y
Val Lower::txs(const Val& sv, const Val& lod) {
    Val r = tmp(mk(Base::kInt, 4));
    Inst& i = emit(Op::kTxs, dst(r, 0, kMaskAll), src(bcast(plain(lod), 4)));
    i.unit = static_cast<uint8_t>(sv.samp), i.target = samp_target(sv.t.samp);
    return r;
}

// The IR has no texel offsets: they become a coordinate offset in texels of the level that is sampled. Between two
// levels this uses the nearer one, where hardware offsets each level by its own texels.
Val Lower::offset_coord(const Val& sv, Val coord, uint8_t mode, const Val* extra, const Val& off) {
    const SampShape ss = samp_shape(sv.t.samp);
    const Type ft = mk(Base::kFloat, ss.dims);
    Val size = txs(sv, iimm(0));
    const bool vs = sh.stage != Stage::kFragment;
    if (mode != kTexImplicit || !vs) {
        Val lod;
        if (mode == kTexLod) {
            lod = extra[0];
        } else {
            // Level of detail from the longer screen space derivative in texels of the base level
            Val c = coord, sz = size;
            c.t = ft, sz.t = mk(Base::kInt, ss.dims);
            const Val fs = convert(sz, Base::kFloat);
            const Val dx = f2(Op::kMul, mode == kTexGrad ? extra[0] : f1(Op::kDdx, c), fs);
            const Val dy = f2(Op::kMul, mode == kTexGrad ? extra[1] : f1(Op::kDdy, c), fs);
            const Val rho2 = f2(Op::kMax, f2(Op::kMax, dot(dx, dx), dot(dy, dy)), fimm(1e-20f));
            lod = f2(Op::kMul, f1(Op::kLog2, rho2), fimm(0.5f));
            if (mode == kTexBias) lod = f2(Op::kAdd, lod, extra[0]);
        }
        // The sampler's LOD bias and range (GL 2.1 equations 3.17 and 3.18)
        const Val st{.t = mk(Base::kFloat, 4), .file = File::kConst, .index = sampler_lod + sv.samp};
        lod = f2(Op::kMin, f2(Op::kMax, f2(Op::kAdd, lod, comp(st, 0)), comp(st, 1)), comp(st, 2));
        Val level = alu(Op::kF2I, mk(Base::kInt), f1(Op::kRound, lod));
        const Val last = alu(Op::kIAdd, mk(Base::kInt), comp(size, 3), iimm(-1));
        level = alu(Op::kIMax, level.t, alu(Op::kIMin, level.t, level, last), iimm(0));
        size = txs(sv, level);
    }
    size.t = mk(Base::kInt, ss.dims);
    const Val d = alu(Op::kDiv, ft, convert(off, Base::kFloat), convert(size, Base::kFloat));
    Val r = materialize(coord);
    Val rc = r;
    rc.t = ft;
    emit(Op::kAdd, dst(r, 0, mask_n(ss.dims)), src(rc), src(bcast(d, ss.dims)));
    return r;
}

// Constant offsets within the IR range go into the instruction when the driver takes them
bool Lower::native_offset(const Val& off, TexTarget tt, int8_t out[3]) const {
    if (!sh.opt.tex_offsets || off.file != File::kImm || off.cv == kNone || off.t.rows > offset_axes(tt)) return false;
    for (uint8_t c = 0; c < off.t.rows; ++c) {
        const int32_t v = static_cast<int32_t>(sh.consts[off.cv + swz_comp(off.swz, c)]);
        if (v < kMinTexelOffset || v > kMaxTexelOffset) return false;
        out[c] = static_cast<int8_t>(v);
    }
    return true;
}

// a: sampler, coordinates, shadow reference, offsets, component of a sampler without reference
Val Lower::gather(In in, const Val* a) {
    const Val& sv = a[0];
    const Samp sk = sv.t.samp;
    const SampShape ss = samp_shape(sk);
    const TexTarget tt = samp_target(sk);
    const uint8_t unit = static_cast<uint8_t>(sv.samp);
    const Val c = plain(a[1]), ref = ss.shadow ? plain(a[2]) : Val{}, &off = a[2 + ss.shadow], &cv = a[(in == In::kTexGather ? 2 : 3) + ss.shadow];
    if (ss.shadow) scalar_shadow |= 1u << unit; // the results of the comparison themselves
    Val coord = c, s1 = iimm(cv.file == File::kNone || ss.shadow ? 0 : static_cast<int32_t>(sh.consts[cv.cv + swz_comp(cv.swz, 0)]));
    if (sk == Samp::kCubeArrayShadow) {
        s1 = tmp(mk(Base::kFloat, 2));
        emit(Op::kMov, dst(s1, 0, 1), src(fimm(0.0f)));
        emit(Op::kMov, dst(s1, 0, 2), src(bcast(ref, 4)));
    } else if (ss.shadow) {
        coord = tmp(mk(Base::kFloat, 4));
        emit(Op::kMov, dst(coord, 0, mask_n(c.t.rows)), src(c));
        emit(Op::kMov, dst(coord, 0, static_cast<uint8_t>(1u << c.t.rows)), src(bcast(ref, 4)));
    }
    const Val r = tmp(mk(sv.t.ret, 4));
    const bool constant = off.file == File::kImm && off.cv != kNone;
    if (in == In::kTexGatherOffset && !constant) { // in texels of the base level
        Val o = convert(off, Base::kFloat);
        if (!((1u << static_cast<uint32_t>(tt)) & (1u << static_cast<uint32_t>(TexTarget::kRect) | 1u << static_cast<uint32_t>(TexTarget::kShadowRect)))) {
            Val size = txs(sv, iimm(0));
            size.t = mk(Base::kInt, 2);
            o = alu(Op::kDiv, o.t, o, convert(size, Base::kFloat));
        }
        const Val n = materialize(coord);
        emit(Op::kAdd, dst(n, 0, 3), src(coord), src(o));
        coord = n;
    }
    const uint32_t runs = in == In::kTexGatherOffsets ? 4 : 1;
    for (uint32_t k = 0; k < runs; ++k) {
        const Val t = runs > 1 ? tmp(r.t) : r;
        Inst& i = emit(Op::kTg4, dst(t, 0, kMaskAll), src(coord), src(s1));
        i.unit = unit, i.target = tt;
        // Results of offsets beyond the limits are undefined
        for (uint8_t d = 0; in != In::kTexGather && constant && d < 2; ++d) {
            const int32_t v = static_cast<int32_t>(sh.consts[off.cv + (runs > 1 ? k * 2u + d : swz_comp(off.swz, d))]);
            i.offset[d] = static_cast<int8_t>(v < kMinTexelOffset ? kMinTexelOffset : v > kMaxTexelOffset ? kMaxTexelOffset : v);
        }
        if (runs > 1) emit(Op::kMov, dst(r, 0, static_cast<uint8_t>(1u << k)), src(bcast(comp(t, 3), 4))); // texel i0, j0
    }
    return r;
}

Val Lower::sample_unit(In in, const Type& rt, const Val* a) {
    const Val& sv = a[0];
    const Samp sk = sv.t.samp;
    const SampShape ss = samp_shape(sk);
    const TexTarget tt = samp_target(sk);
    const uint8_t unit = static_cast<uint8_t>(sv.samp);
    m.sampler(unit, tt, samp_ret(sv.t.ret));
    if (ss.shadow && rt.rows == 1) scalar_shadow |= 1u << unit;
    const bool one = sk == Samp::k2DRect || sk == Samp::k2DRectShadow || sk == Samp::kBuffer; // a single level
    if (in == In::kTexSize) return with_type(txs(sv, is_ms(tt) || one ? iimm(0) : a[1]), rt);
    if (in == In::kTexSamples) return Val{.t = rt, .file = File::kConst, .swz = swz_rep(unit & 3), .index = tex_samples + unit / 4u};
    if (in == In::kTexLevels) return with_type(comp(txs(sv, iimm(0)), 3), rt);
    if (in == In::kTexLodq) {
        const Val q = tmp(mk(Base::kFloat, 4));
        Inst& i = emit(Op::kLodq, dst(q, 0, kMaskAll), src(plain(a[1])));
        i.unit = unit, i.target = tt;
        return with_type(q, rt);
    }
    if (is_gather(in)) return with_type(gather(in, a), rt);
    Val r = tmp(mk(sv.t.ret, 4));
    if (in == In::kTexelFetch || in == In::kTexelFetchOffset) {
        Val c = a[1];
        int8_t fo[3] = {0, 0, 0};
        if (in == In::kTexelFetchOffset && !native_offset(a[one ? 2 : 3], tt, fo)) {
            c = materialize(c);
            Val t = c;
            t.t = mk(Base::kInt, ss.dims);
            emit(Op::kIAdd, dst(c, 0, mask_n(ss.dims)), src(t), src(a[one ? 2 : 3]));
        }
        Inst& i = emit(Op::kTxf, dst(r, 0, kMaskAll), src(c), src(bcast(one ? iimm(0) : a[2], 4)));
        i.unit = unit, i.target = tt;
        for (int k = 0; k < 3; ++k) i.offset[k] = fo[k];
        return with_type(r, rt);
    }
    const uint32_t form = static_cast<uint32_t>(in) - static_cast<uint32_t>(In::kTex);
    const bool proj = form & kTexProj, vs = sh.stage != Stage::kFragment;
    const uint8_t mode = form & 3;
    Val extra[2];
    for (int i = 0; i < (mode == kTexGrad ? 2 : mode != kTexImplicit ? 1 : 0); ++i) extra[i] = plain(a[2 + i]);
    const uint32_t oi = tex_offset_arg(in, a[0].t.samp);
    Val off;
    if (oi) {
        off = a[mode == kTexBias ? 2 : oi];
        if (mode == kTexBias) extra[0] = plain(a[3]);
        bool zero = off.file == File::kImm && off.cv != kNone;
        for (uint8_t c = 0; c < off.t.rows && zero; ++c) zero = !sh.consts[off.cv + swz_comp(off.swz, c)];
        if (zero) off.file = File::kNone;
    }
    int8_t no[3] = {0, 0, 0};
    const bool native = off.file != File::kNone && native_offset(off, tt, no);
    const Val c = plain(a[1]);
    const uint8_t n = c.t.rows;
    Op op = Op::kTex;
    Val coord = c;
    if (proj && mode == kTexImplicit && !vs && off.file == File::kNone) {
        op = Op::kTxp;
        uint8_t s[4] = {0, 1, 2, 3};
        if (n == 2) s[1] = s[2] = s[3] = 1;  // 1D: (s, q)
        else if (n == 3) s[3] = 2;           // 2D / rect: (s, t, q)
        if (sk == Samp::k1DShadow) s[1] = 2; // (s, _, r, q)
        coord.swz = swz(swz_comp(c.swz, s[0]), swz_comp(c.swz, s[1]), swz_comp(c.swz, s[2]), swz_comp(c.swz, s[3]));
    } else {
        if (proj) coord = alu(Op::kMul, c.t, c, f1(Op::kRcp, comp(c, static_cast<uint8_t>(n - 1))));
        // The shadow reference follows the coordinates in the IR; 1D shadow coordinates skip .y in GLSL
        if (sk == Samp::k1DShadow)
            coord.swz = swz(swz_comp(coord.swz, 0), swz_comp(coord.swz, 2), swz_comp(coord.swz, 2), swz_comp(coord.swz, 3));
        if (off.file != File::kNone && !native) {
            if (one) {
                coord = materialize(coord);
                Val t = coord;
                t.t = mk(Base::kFloat, 2);
                emit(Op::kAdd, dst(coord, 0, 3), src(t), src(convert(off, Base::kFloat)));
            } else {
                coord = offset_coord(sv, coord, mode, extra, off);
            }
        }
    }
    Src s1, s2;
    if (mode == kTexBias) op = Op::kTxb, s1 = src(bcast(extra[0], 4));
    else if (mode == kTexLod) op = Op::kTxl, s1 = src(bcast(extra[0], 4));
    else if (mode == kTexGrad) op = Op::kTxd, s1 = src(bcast(extra[0], 4)), s2 = src(bcast(extra[1], 4));
    else if (vs) op = Op::kTxl, s1 = src(fimm(0.0f));
    if (sk == Samp::kCubeArrayShadow) { // TXB or TXL of level 0, the reference in .y
        const Val lr = tmp(mk(Base::kFloat, 2));
        emit(Op::kMov, dst(lr, 0, 1), src(fimm(0.0f)));
        emit(Op::kMov, dst(lr, 0, 2), src(bcast(plain(a[2]), 4)));
        op = vs ? Op::kTxl : Op::kTxb, s1 = src(lr);
    }
    Inst& ins = emit(op, dst(r, 0, kMaskAll), src(coord), s1, s2);
    ins.unit = unit, ins.target = tt;
    for (int k = 0; k < 3; ++k) ins.offset[k] = no[k];
    return rt.rows == 1 ? comp(r, 0) : r;
}

Val Lower::intrin(const Node& n) {
    const In in = static_cast<In>(n.op);
    Val a[5];
    const bool tex = is_texture(in), opaque = tex || is_counter(in) || is_image(in);
    const Type rt = n.type;
    if (in == In::kBufLen) return buffer_length(ref(list_at(sh, n, 0)));
    if (in == In::kMemoryBarrier || in == In::kBarrier) {
        emit(in == In::kBarrier ? Op::kBarrier : Op::kMemBar, {});
        return {};
    }
    if (is_mem_atomic(in)) {
        const Val d = ref(list_at(sh, n, 0)), x = load(expr(list_at(sh, n, 1))), y = n.c > 2 ? load(expr(list_at(sh, n, 2))) : Val{};
        return mem_atomic(static_cast<uint32_t>(in) - static_cast<uint32_t>(In::kAtomicAdd), d, x, y);
    }
    if (is_emit(in)) {
        const bool vertex = in == In::kEmitVertex || in == In::kEmitStreamVertex;
        const uint32_t stream = n.c ? sh.consts[sh.nodes[list_at(sh, n, 0)].a] : 0;
        if (vertex) epilogue();
        emit(vertex ? Op::kEmit : Op::kEndPrim, {}).unit = static_cast<uint8_t>(stream);
        return {};
    }
    if (is_interpolate(in)) return interp_at(in, list_at(sh, n, 0), rt, n.c > 1 ? plain(load(expr(list_at(sh, n, 1)))) : Val{});
    if (const uint32_t first = out_args(in); first != kNone) {
        Val d[2];
        for (uint32_t i = 0; i < n.c; ++i) (i < first ? a[i] : d[i - first]) = i < first ? plain(load(expr(list_at(sh, n, i)))) : ref(list_at(sh, n, i));
        return split(in, a, d);
    }
    for (uint32_t i = 0; i < n.c && i < 5; ++i) a[i] = opaque && i == 0 ? ref(list_at(sh, n, i)) : load(expr(list_at(sh, n, i)));
    if (is_counter(in)) return counter(in, a);
    if (is_image(in)) return image(in, rt, a);
    if (tex) return sample(in, rt, a);
    // Float, signed or unsigned variant of an operation by the result type
    auto pick = [&](Op f, Op i, Op u) { return rt.real() ? f : rt.base == Base::kInt ? i : u; };
    auto ln = [&](const Val& x) { return f2(Op::kMul, f1(Op::kLog2, x), fimm(0.69314718f)); };
    auto exp = [&](const Val& x) { return f1(Op::kExp2, f2(Op::kMul, x, fimm(1.44269504f))); };
    const Type bt = rt.with(Base::kBool);
    // Derivatives of a constant are zero, which also makes them constant expressions
    if ((in == In::kDFdx || in == In::kDFdy || in == In::kFwidth) && a[0].file == File::kImm) return with_type(fimm(0.0f), rt);
    switch (in) {
    case In::kRadians: return f2(Op::kMul, a[0], fimm(kPi / 180.0f));
    case In::kDegrees: return f2(Op::kMul, a[0], fimm(180.0f / kPi));
    case In::kSin: return f1(Op::kSin, a[0]);
    case In::kCos: return f1(Op::kCos, a[0]);
    case In::kTan: return f2(Op::kDiv, f1(Op::kSin, a[0]), f1(Op::kCos, a[0]));
    case In::kAcos: return acos_(a[0]);
    case In::kAsin: {
        // Odd symmetry keeps asin(0) exactly 0
        Val ax = a[0];
        ax.abs = true, ax.neg = false;
        return f2(Op::kMul, f2(Op::kAdd, neg(acos_(ax)), fimm(kPi / 2)), f1(Op::kSign, a[0]));
    }
    case In::kAtan: {
        Val ax = a[0];
        ax.abs = true, ax.neg = false;
        const Val t = f2(Op::kDiv, f2(Op::kMin, ax, fimm(1.0f)), f2(Op::kMax, ax, fimm(1.0f)));
        Val p = atan01(t);
        const Val gt = alu(Op::kSgt, bt, ax, fimm(1.0f));
        p = sel(gt, f2(Op::kAdd, neg(p), fimm(kPi / 2)), p);
        return f2(Op::kMul, p, f1(Op::kSign, a[0]));
    }
    case In::kAtan2: {
        Val ay = a[0], ax = a[1];
        ay.abs = ax.abs = true, ay.neg = ax.neg = false;
        const Val t = f2(Op::kDiv, f2(Op::kMin, ax, ay), f2(Op::kMax, ax, ay));
        Val p = atan01(t);
        p = sel(alu(Op::kSgt, bt, ay, ax), f2(Op::kAdd, neg(p), fimm(kPi / 2)), p);
        p = sel(alu(Op::kSlt, bt, a[1], fimm(0.0f)), f2(Op::kAdd, neg(p), fimm(kPi)), p);
        return sel(alu(Op::kSlt, bt, a[0], fimm(0.0f)), f2(Op::kMul, p, fimm(-1.0f)), p);
    }
    case In::kPow: return f2(Op::kPow, a[0], a[1]);
    case In::kExp: return exp(a[0]);
    case In::kLog: return ln(a[0]);
    case In::kExp2: return f1(Op::kExp2, a[0]);
    case In::kLog2: return f1(Op::kLog2, a[0]);
    case In::kSqrt: return f1(Op::kSqrt, a[0]);
    case In::kInvSqrt: return f1(Op::kRsq, a[0]);
    case In::kAbs: {
        if (rt.base == Base::kInt) return alu(Op::kIAbs, rt, a[0]);
        Val v = a[0];
        v.abs = true, v.neg = false, v.fresh = false;
        return v;
    }
    case In::kSign:
        if (rt.base == Base::kInt) return alu(Op::kIMax, rt, alu(Op::kIMin, rt, a[0], iimm(1)), iimm(-1));
        return f1(Op::kSign, a[0]);
    case In::kFloor: return f1(Op::kFloor, a[0]);
    case In::kCeil: return f1(Op::kCeil, a[0]);
    case In::kFract: return f1(Op::kFract, a[0]);
    case In::kMod: {
        const Val f = f1(Op::kFloor, f2(Op::kDiv, a[0], a[1]));
        return alu(Op::kMad, rt, neg(a[1]), f, a[0]);
    }
    case In::kMin: return alu(pick(Op::kMin, Op::kIMin, Op::kUMin), rt, a[0], a[1]);
    case In::kMax: return alu(pick(Op::kMax, Op::kIMax, Op::kUMax), rt, a[0], a[1]);
    case In::kClamp:
        return alu(pick(Op::kMin, Op::kIMin, Op::kUMin), rt, alu(pick(Op::kMax, Op::kIMax, Op::kUMax), rt, a[0], a[1]), a[2]);
    case In::kMixSel: return sel(a[2], a[1], a[0]);
    case In::kBitcast: return with_type(a[0].neg || a[0].abs ? alu(Op::kMov, a[0].t, a[0]) : a[0], rt);
    case In::kTrunc: return f1(Op::kTrunc, a[0]);
    case In::kRound: return f1(Op::kRound, a[0]);
    case In::kIsnan: return alu(Op::kSne, rt, a[0], a[0]);
    case In::kIsinf: {
        Val x = a[0];
        x.abs = true, x.neg = false;
        return alu(Op::kSeq, rt, x, uimm(0x7f800000u, mk(Base::kFloat)));
    }
    case In::kSinh: case In::kCosh: {
        // Half the exponential of each sign; splitting off the factor keeps large arguments finite
        const Val p = exp(f2(Op::kAdd, a[0], fimm(-0.69314718f))), q = exp(f2(Op::kAdd, neg(a[0]), fimm(-0.69314718f)));
        return f2(Op::kAdd, p, in == In::kSinh ? neg(q) : q);
    }
    case In::kTanh: {
        // 1 - 2 / (e^2x + 1) is exact to single precision beyond |x| = 10
        const Val x = f2(Op::kMin, f2(Op::kMax, a[0], fimm(-10.0f)), fimm(10.0f));
        const Val e = exp(f2(Op::kAdd, x, x));
        return f2(Op::kDiv, f2(Op::kAdd, e, fimm(-1.0f)), f2(Op::kAdd, e, fimm(1.0f)));
    }
    case In::kAsinh: {
        Val x = a[0];
        x.abs = true, x.neg = false;
        const Val r = alu(Op::kMad, rt, a[0], a[0], fimm(1.0f));
        return f2(Op::kMul, ln(f2(Op::kAdd, x, f1(Op::kSqrt, r))), f1(Op::kSign, a[0]));
    }
    case In::kAcosh: return ln(f2(Op::kAdd, a[0], f1(Op::kSqrt, alu(Op::kMad, rt, a[0], a[0], fimm(-1.0f)))));
    case In::kAtanh: {
        const Val q = f2(Op::kDiv, f2(Op::kAdd, a[0], fimm(1.0f)), f2(Op::kAdd, neg(a[0]), fimm(1.0f)));
        return f2(Op::kMul, ln(q), fimm(0.5f));
    }
    case In::kMix: return alu(Op::kMad, rt, alu(Op::kAdd, rt, a[1], neg(a[0])), a[2], a[0]);
    case In::kStep:
        if (rt.dbl()) return sel(alu(Op::kDGe, bt, a[1], a[0]), with_type(dimm(1.0), rt), with_type(dimm(0.0), rt));
        return alu(Op::kAnd, rt, alu(Op::kSge, bt, a[1], a[0]), uimm(f2u(1.0f), mk(Base::kInt)));
    case In::kSmoothstep: {
        const Val num = alu(Op::kAdd, rt, a[2], neg(a[0]));
        const Val den = alu(Op::kAdd, rt, a[1], neg(a[0]));
        Val t = tmp(rt);
        if (rt.dbl()) {
            const size_t at = m.code.size();
            t = alu(Op::kDiv, rt, num, den);
            for (size_t i = at; i < m.code.size(); ++i) m.code[i].dst.sat = m.code[i].op == Op::kDDiv;
        } else {
            emit(Op::kDiv, dst(t, 0, mask_n(rt.rows)), src(num), src(bcast(den, rt.rows))).dst.sat = true;
        }
        const Val u = alu(Op::kMad, rt, t, fimm(-2.0f), fimm(3.0f));
        return alu(Op::kMul, rt, alu(Op::kMul, rt, t, t), u);
    }
    case In::kLength:
        if (a[0].t.rows == 1) {
            Val v = a[0];
            v.abs = true, v.neg = false;
            return v;
        }
        return f1(Op::kSqrt, dot(a[0], a[0]));
    case In::kDistance: {
        const Val d = f2(Op::kAdd, a[0], neg(a[1]));
        if (d.t.rows == 1) {
            Val v = d;
            v.abs = true;
            return v;
        }
        return f1(Op::kSqrt, dot(d, d));
    }
    case In::kDot: return dot(a[0], a[1]);
    case In::kCross: {
        Val ax = a[0], bx = a[1];
        auto sw = [](Val v, uint8_t x, uint8_t y, uint8_t z) {
            v.swz = swz(swz_comp(v.swz, x), swz_comp(v.swz, y), swz_comp(v.swz, z), swz_comp(v.swz, z));
            return v;
        };
        const Val t = alu(Op::kMul, rt, sw(ax, 2, 0, 1), sw(bx, 1, 2, 0));
        return alu(Op::kMad, rt, sw(ax, 1, 2, 0), sw(bx, 2, 0, 1), neg(t));
    }
    case In::kNormalize:
        if (a[0].t.rows == 1) return f1(Op::kSign, a[0]);
        return f2(Op::kMul, a[0], f1(Op::kRsq, dot(a[0], a[0])));
    case In::kFtransform:
        return binary(kMul, sym_by_name("gl_ModelViewProjectionMatrix"), sym_by_name("gl_Vertex"), rt);
    case In::kFaceforward: {
        const Val d = dot(a[2], a[1]);
        const Val s = sel(alu(Op::kSlt, mk(Base::kBool), d, fimm(0.0f)), rimm(rt.base, 1.0f), rimm(rt.base, -1.0f));
        return alu(Op::kMul, rt, a[0], s);
    }
    case In::kReflect: {
        const Val d = dot(a[1], a[0]);
        const Val d2 = f2(Op::kAdd, d, d);
        return alu(Op::kMad, rt, neg(d2), a[1], a[0]);
    }
    case In::kRefract: {
        const Val d = dot(a[1], a[0]);
        const Type S = mk(rt.base);
        const Val t1 = alu(Op::kMad, S, neg(d), d, rimm(rt.base, 1.0f));
        const Val k = f2(Op::kAdd, neg(f2(Op::kMul, f2(Op::kMul, a[2], a[2]), t1)), fimm(1.0f));
        const Val f = alu(Op::kMad, S, a[2], d, f1(Op::kSqrt, k));
        Val r = alu(Op::kMul, rt, a[0], a[2]);
        r = alu(Op::kMad, rt, neg(f), a[1], r);
        return sel(alu(Op::kSlt, mk(Base::kBool), k, fimm(0.0f)), with_type(bcast(rimm(rt.base, 0.0f), rt.rows), rt), r);
    }
    case In::kMatrixCompMult: return alu(Op::kMul, rt, a[0], a[1]);
    case In::kOuterProduct: {
        Val r = tmp(rt);
        for (uint8_t j = 0; j < rt.cols && rt.dbl(); ++j) {
            Val c = r;
            static_index(c, j);
            store(c, alu(Op::kMul, c.t, a[0], comp(a[1], j)));
        }
        if (rt.dbl()) return r;
        for (uint8_t j = 0; j < rt.cols; ++j) emit(Op::kMul, dst(r, j, mask_n(rt.rows)), src(a[0]), src(comp(a[1], j)));
        return r;
    }
    case In::kTranspose: {
        Val r = tmp(rt);
        const Val mt = plain(a[0]);
        for (uint8_t i = 0; i < rt.cols; ++i)
            for (uint8_t j = 0; j < rt.rows; ++j) {
                Val c = mt;
                static_index(c, j);
                if (rt.dbl()) put(r, i, j, comp(c, i));
                else emit(Op::kMov, dst(r, i, static_cast<uint8_t>(1u << j)), src(bcast(comp(c, i), 4)));
            }
        return r;
    }
    case In::kDeterminant: {
        const uint8_t all = static_cast<uint8_t>((1u << a[0].t.cols) - 1u);
        return minor_det(plain(a[0]), all, all);
    }
    case In::kInverse: {
        // adj(M) / det(M): element (column c, row r) is the cofactor of row c, column r
        const Val m = plain(a[0]);
        const uint8_t all = static_cast<uint8_t>((1u << rt.cols) - 1u);
        const Val rd = f1(Op::kRcp, minor_det(m, all, all));
        Val r = tmp(rt);
        for (uint8_t c = 0; c < rt.cols; ++c)
            for (uint8_t w = 0; w < rt.rows; ++w) {
                const Val cof = minor_det(m, static_cast<uint8_t>(all & ~(1u << w)), static_cast<uint8_t>(all & ~(1u << c)));
                if (rt.dbl()) put(r, c, w, f2(Op::kMul, (c + w) & 1 ? neg(cof) : cof, rd));
                else emit(Op::kMul, dst(r, c, static_cast<uint8_t>(1u << w)), src(bcast((c + w) & 1 ? neg(cof) : cof, 4)), src(bcast(rd, 4)));
            }
        return r;
    }
    case In::kFma: return alu(rt.dbl() && sh.opt.double_fma ? Op::kDFma : Op::kMad, rt, a[0], a[1], a[2]);
    case In::kPackDouble2x32: case In::kUnpackDouble2x32: {
        const Val r = tmp(rt);
        emit(Op::kMov, dst(r, 0, 3), src(plain(a[0])));
        return r;
    }
    case In::kLdexp: { // on the exponent; denormal results and operands are zero, as where the hardware flushes them
        if (rt.dbl()) return ldexp_doubles(plain(a[0]), a[1]);
        const Type ti = rt.with(Base::kInt), tb = rt.with(Base::kBool), tu = rt.with(Base::kUint);
        auto u = [&](uint32_t x) { return uimm(x, mk(Base::kUint)); };
        const Val bits = with_type(a[0], tu), sign = alu(Op::kAnd, tu, bits, u(0x80000000u));
        const Val from = with_type(alu(Op::kAnd, tu, alu(Op::kUShr, tu, bits, u(23)), u(0xff)), ti);
        const Val e = alu(Op::kIAdd, ti, from, alu(Op::kIMin, ti, alu(Op::kIMax, ti, a[1], iimm(-512)), iimm(512)));
        Val r = alu(Op::kOr, tu, alu(Op::kAnd, tu, bits, u(0x807fffffu)), alu(Op::kShl, tu, e, u(23)));
        r = sel(alu(Op::kIGe, tb, e, iimm(255)), alu(Op::kOr, tu, sign, u(0x7f800000u)), r);
        r = sel(alu(Op::kOr, tb, alu(Op::kILt, tb, e, iimm(1)), alu(Op::kIEq, tb, from, iimm(0))), sign, r);
        return with_type(sel(alu(Op::kIEq, tb, from, iimm(255)), bits, r), rt); // infinities and NaN
    }
    case In::kBitfieldExtract: case In::kBitfieldInsert: case In::kBitfieldReverse: case In::kBitCount: case In::kFindLsb: case In::kFindMsb:
        return bit_op(in, rt, a);
    case In::kPackUnorm2x16: return pack_norm(a[0], 2, 16, false);
    case In::kPackSnorm2x16: return pack_norm(a[0], 2, 16, true);
    case In::kPackUnorm4x8: return pack_norm(a[0], 4, 8, false);
    case In::kPackSnorm4x8: return pack_norm(a[0], 4, 8, true);
    case In::kUnpackUnorm2x16: return unpack_norm(a[0], 2, 16, false);
    case In::kUnpackSnorm2x16: return unpack_norm(a[0], 2, 16, true);
    case In::kUnpackUnorm4x8: return unpack_norm(a[0], 4, 8, false);
    case In::kUnpackSnorm4x8: return unpack_norm(a[0], 4, 8, true);
    case In::kPackHalf2x16: {
        const Val v = plain(a[0]);
        const Val lo = half_bits(comp(v, 0)), hi = half_bits(comp(v, 1));
        return alu(Op::kOr, rt, lo, alu(Op::kShl, rt, hi, uimm(16, rt)));
    }
    case In::kUnpackHalf2x16: {
        Val r = tmp(rt);
        const Val p = plain(a[0]);
        for (uint8_t k = 0; k < 2; ++k)
            emit(Op::kMov, dst(r, 0, static_cast<uint8_t>(1u << k)), src(bcast(half_float(p, k * 16u), 4)));
        return r;
    }
    case In::kLessThan: return binary(kLt, a[0], a[1], rt);
    case In::kLessThanEqual: return binary(kLe, a[0], a[1], rt);
    case In::kGreaterThan: return binary(kGt, a[0], a[1], rt);
    case In::kGreaterThanEqual: return binary(kGe, a[0], a[1], rt);
    case In::kEqual:
    case In::kNotEqual: {
        const bool eq = in == In::kEqual;
        if (a[0].t.real()) return alu(eq ? Op::kSeq : Op::kSne, rt, a[0], a[1]);
        return alu(eq ? Op::kIEq : Op::kINe, rt, a[0], a[1]);
    }
    case In::kAny: return reduce(a[0], Op::kOr);
    case In::kAll: return reduce(a[0], Op::kAnd);
    case In::kNot: return alu(Op::kNot, rt, a[0]);
    case In::kVoteAny: case In::kVoteAll: case In::kVoteEqual: {
        if (!sh.opt.group_vote) return in == In::kVoteEqual ? with_type(iimm(-1), rt) : a[0];
        const Val v = plain(a[0]);
        if (in == In::kVoteAny) return alu(Op::kVoteAny, rt, v);
        const Val all = alu(Op::kNot, rt, alu(Op::kVoteAny, rt, alu(Op::kNot, rt, v)));
        return in == In::kVoteAll ? all : alu(Op::kOr, rt, all, alu(Op::kNot, rt, alu(Op::kVoteAny, rt, v)));
    }
    case In::kDFdx: return f1(Op::kDdx, a[0]);
    case In::kDFdy: {
        Val y = f1(Op::kDdy, a[0]);
        y.neg = !y.neg;
        return y;
    }
    case In::kFwidth: {
        Val x = f1(Op::kDdx, a[0]), y = f1(Op::kDdy, a[0]);
        x.abs = y.abs = true;
        return f2(Op::kAdd, x, y);
    }
    case In::kNoise1: case In::kNoise2: case In::kNoise3: case In::kNoise4:
        return with_type(bcast(fimm(0.0f), rt.rows), rt);
    default: fail("internal error: unexpected built-in function"); return {};
    }
}

Val Lower::call(const Node& n) {
    const Function& fn = sh.fns[n.a];
    if (fn.body == kNone) {
        Str s;
        s << "function '" << sh.names.str(fn.name) << "' is declared but not defined";
        fail(s.c_str());
        return {};
    }
    Vec<Val> av;
    Vec<Val> outs;
    for (uint32_t i = 0; i < n.c; ++i) {
        const uint32_t ps = sh.lists[fn.params + i];
        const Qual q = sh.syms[ps].qual;
        const uint32_t an = list_at(sh, n, i);
        av.push(q == Qual::kOut || q == Qual::kInout ? pinned(ref(an)) : has_sampler(sh, sh.syms[ps].type) ? ref(an) : expr(an));
    }
    for (uint32_t i = 0; i < n.c; ++i) {
        const uint32_t ps = sh.lists[fn.params + i];
        const Symbol& p = sh.syms[ps];
        const Val v = av[i];
        if (p.qual == Qual::kOut || p.qual == Qual::kInout) {
            Val t = tmp(p.type);
            if (p.qual == Qual::kInout) copy(t, load(v));
            bind(ps, t);
            continue;
        }
        const bool direct = !(p.flags & kSymWritten) && v.dyn == kNone &&
                            !((fn.flags & kFnWritesGlobals) && reads_writable_global(list_at(sh, n, i)));
        if (direct || has_sampler(sh, p.type)) {
            bind(ps, v);
        } else {
            Val t = tmp(p.type);
            copy(t, load(v));
            bind(ps, t);
        }
    }
    Val r;
    const bool has = fn.ret.base != Base::kVoid;
    if (has) r = tmp(fn.ret);
    inline_body(fn.body, has ? &r : nullptr);
    for (uint32_t i = 0; i < n.c; ++i) {
        const uint32_t ps = sh.lists[fn.params + i];
        const Symbol& p = sh.syms[ps];
        if (p.qual != Qual::kOut && p.qual != Qual::kInout) continue;
        Val v = vars[ps];
        v.fresh = false;
        if (v.t.base != av[i].t.base && basic(v.t)) v = convert(v, av[i].t.base);
        store(av[i], v);
    }
    r.fresh = true;
    return r;
}

Val Lower::expr(uint32_t id) {
    const Node n = sh.nodes[id];
    switch (n.kind) {
    case NK::kConst: return constant(n);
    case NK::kVar: case NK::kIndex: case NK::kField: case NK::kSwizzle: return load(ref(id));
    case NK::kUnary:
        if (n.op == kNeg) {
            Val v = load(expr(n.a));
            if (n.type.real()) {
                v.neg = !v.neg;
                v.fresh = false;
                return v;
            }
            return alu(Op::kINeg, n.type, v);
        }
        if (n.op == kNot || n.op == kBitNot) return alu(Op::kNot, n.type, load(expr(n.a)));
        return incdec(n, true);
    case NK::kBinary: {
        const Val a = load(expr(n.a)); // before b, whichever argument the compiler evaluates first
        return binary(n.op, a, load(expr(n.b)), n.type);
    }
    case NK::kAssign: return assign(n, true);
    case NK::kComma: expr_void(n.a); return expr(n.b);
    case NK::kAnd:
    case NK::kOr: {
        const bool is_and = n.kind == NK::kAnd;
        const Val a = load(expr(n.a));
        if (pure(n.b)) return alu(is_and ? Op::kAnd : Op::kOr, n.type, a, load(expr(n.b)));
        Val r = tmp(mk(Base::kBool));
        emit(Op::kMov, dst(r, 0, 1), src(plain(a)));
        emit(Op::kIf, {}, src(bcast(r, 4)));
        if (!is_and) emit(Op::kElse, {});
        const Val b = load(expr(n.b));
        emit(Op::kMov, dst(r, 0, 1), src(plain(b)));
        emit(Op::kEndIf, {});
        return r;
    }
    case NK::kCond: {
        const Val c = load(expr(n.a));
        if (c.file == File::kImm) {
            const uint32_t cv = c.cv != kNone ? sh.consts[c.cv] : m.imm[c.index * 4];
            return expr(cv ? n.b : n.c);
        }
        if (n.type.base == Base::kVoid) {
            emit(Op::kIf, {}, src(bcast(plain(c), 4)));
            expr_void(n.b);
            emit(Op::kElse, {});
            expr_void(n.c);
            emit(Op::kEndIf, {});
            return {};
        }
        if (pure(n.b) && pure(n.c)) return sel(c, load(expr(n.b)), load(expr(n.c)));
        Val r = tmp(n.type);
        emit(Op::kIf, {}, src(bcast(plain(c), 4)));
        copy(r, load(expr(n.b)));
        emit(Op::kElse, {});
        copy(r, load(expr(n.c)));
        emit(Op::kEndIf, {});
        return r;
    }
    case NK::kCall: return call(n);
    case NK::kIntrin: return intrin(n);
    case NK::kCtor: return ctor(n);
    default: fail("internal error: unexpected node in expression"); return {};
    }
}

void Lower::expr_void(uint32_t id) {
    const Node n = sh.nodes[id];
    if (n.kind == NK::kUnary && is_incdec(n.op)) incdec(n, false);
    else if (n.kind == NK::kAssign) assign(n, false);
    else if (n.kind == NK::kComma) expr_void(n.a), expr_void(n.b);
    else if (!pure(id)) expr(id);
}

} // namespace gpu::shader::glsl
