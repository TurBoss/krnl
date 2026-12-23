// Random programs with operations on doubles and control flow
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static ir::Src immd(Module& m, double x, double y) {
    uint32_t w[4];
    std::memcpy(w, &x, 8), std::memcpy(w + 2, &y, 8);
    return immu(m, w[0], w[1], w[2], w[3]);
}
// Doubles the hardware of the tested generation computes (none on Gfx7.0)
static uint32_t native() { return eu::cg::native_doubles(*g_gen); }

struct RandDbl {
    Module& m;
    Rng r;
    ir::Src a, b;  // floats around 1 of the stage
    bool all;      // operations that have to be lowered, too
    uint32_t t0 = 0, nt = 0, x = 0, arr = 0, cnt = 0, depth = 0, ncnt = 0;
    static constexpr uint32_t kArr = 4, kLoops = 12;

    uint32_t pick() { return t0 + r.next() % nt; }
    double number() {
        static const double k[] = {0.0, -0.0, 1.0, -1.0, 0.5, 2.0, 1.0 / 3, -3.1415926535897931, 1e10, -1e-10, 4294967296.5, 1e300, 5e-310, -3e-320, 1e-200, 0x1p-1022};
        return k[r.next() % 16];
    }
    ir::Src dsrc() {
        const uint32_t k = r.next() % 12;
        ir::Src s = k < 8 ? ir::rsrc(pick()) : k < 10 ? ir::csrc(5, r.next() % 4) : immd(m, number(), number());
        if (k == 8) s.rel = x + 1, s.rel_comp = 0;
        if (k == 7) s = ir::rsrc(arr), s.rel = x + 1, s.rel_comp = 1;
        s.swizzle = uint8_t(r.next() & 5); // doubles 0 or 1
        s.neg = r.next() % 4 == 0, s.abs = r.next() % 6 == 0;
        return s;
    }
    ir::Dst ddst() {
        ir::Dst d = ir::rdst(pick(), uint8_t(1 + r.next() % 3));
        if (r.next() % 12 == 0) d.index = arr, d.rel = x + 1, d.rel_comp = 1;
        d.sat = r.next() % 10 == 0;
        return d;
    }
    ir::Src word(ir::Src s) { return s.swizzle = uint8_t(r.next()), s; }
    // NaN have no defined words, so these are read of numbers only
    uint32_t number_in(uint32_t from) {
        const uint32_t t = x + 2;
        m.emit(Op::kDMin, ir::rdst(t, 3), ir::rsrc(from, ir::swz(0, 1, 0, 0)), immd(m, 1e200, 1e200));
        m.emit(Op::kDMax, ir::rdst(t, 3), ir::rsrc(t, ir::swz(0, 1, 0, 0)), immd(m, -1e200, -1e200));
        return t;
    }
    void op() {
        static const Op kOps[] = {Op::kDAdd, Op::kDMul, Op::kDMad, Op::kDMin, Op::kDMax, Op::kDAdd, Op::kDMul, Op::kDMad,
                                  Op::kDDiv, Op::kDRcp, Op::kDSqrt, Op::kDRsq, Op::kDFloor, Op::kDCeil, Op::kDTrunc, Op::kDRound, Op::kDFract, Op::kDSign};
        const uint32_t k = r.next() % 20;
        if (k < 11) {
            const Op o = kOps[r.next() % (all ? 18 : 8)];
            const uint32_t n = ir::op_info(o).srcs;
            m.emit(o, ddst(), dsrc(), n > 1 ? dsrc() : ir::Src{}, n > 2 ? dsrc() : ir::Src{});
        } else if (k == 11) {
            static const Op kFrom[] = {Op::kF2D, Op::kI2D, Op::kU2D};
            const Op o = kFrom[r.next() % 3];
            ir::Src s = o == Op::kF2D ? word(r.next() & 1 ? a : b) : word(ir::rsrc(x));
            m.emit(o, ddst(), s);
        } else if (k == 12) {
            static const Op kTo[] = {Op::kD2I, Op::kD2U};
            m.emit(kTo[r.next() % 2], ir::rdst(x, uint8_t(1 + r.next() % 3)), dsrc());
        } else if (k == 13) { // through a float, which may land in the words it comes from
            const uint32_t t = number_in(pick());
            m.emit(Op::kD2F, ir::rdst(t, 3), ir::rsrc(t, ir::swz(0, 1, 0, 0)));
            m.emit(Op::kF2D, ddst(), ir::rsrc(t, uint8_t(r.next() & 5)));
        } else if (k < 16) { // copies of doubles, also exchanged ones and halves
            ir::Src s = r.next() % 5 ? ir::rsrc(pick()) : r.next() & 1 ? immd(m, number(), number()) : ir::csrc(5, r.next() % 4);
            const uint32_t w = r.next() % 4;
            s.swizzle = w == 0 ? ir::kSwzId : w == 1 ? ir::swz(2, 3, 0, 1) : w == 2 ? ir::swz(2, 3, 2, 3) : ir::swz(0, 1, 0, 1);
            m.emit(Op::kMov, ir::rdst(pick(), r.next() & 1 ? 15 : r.next() & 1 ? 3 : 12), s);
        } else if (k == 16) { // sign and exponent as integers
            const uint32_t t = number_in(pick());
            m.emit(Op::kXor, ir::rdst(t, 2), ir::rsrc(t), immu(m, 0, 0x80000000u, 0, 0));
            m.emit(Op::kAnd, ir::rdst(t, 8), ir::rsrc(t), immu(m, 0, 0, 0, 0xc00fffffu));
            m.emit(Op::kOr, ir::rdst(t, 8), ir::rsrc(t), immu(m, 0, 0, 0, 0x3ff00000u & ~0u << 20));
            m.emit(Op::kMov, ir::rdst(pick()), ir::rsrc(t));
        } else if (k == 17) { // a double from the words of two
            const uint32_t t = number_in(pick()), to = pick();
            m.emit(Op::kMov, ir::rdst(to, 5), ir::rsrc(t, ir::swz(2, 0, 0, 0)));
            m.emit(Op::kDAdd, ir::rdst(to, 3), ir::rsrc(to, ir::swz(0, 1, 0, 0)), immd(m, 1, 1));
        } else {
            cond();
            m.emit(Op::kSel, ir::rdst(pick()), ir::rsrc(x + 3, ir::swz(0, 0, 1, 1)), ir::rsrc(pick()), ir::rsrc(pick()));
        }
    }
    void cond() {
        static const Op kCmp[] = {Op::kDLt, Op::kDGe, Op::kDEq, Op::kDNe};
        m.emit(kCmp[r.next() % 4], ir::rdst(x + 3, 3), dsrc(), dsrc());
    }
    void block(unsigned budget) {
        while (budget > 0) {
            const uint32_t k = r.next() % 10;
            if (k < 6 || depth >= 3 || (k >= 8 && ncnt >= kLoops)) {
                for (uint32_t n = 1 + r.next() % 3; n--;) op();
                budget = budget > 3 ? budget - 3 : 0;
            } else if (k < 8) {
                ++depth;
                cond();
                m.emit(Op::kIf, {}, ir::rsrc(x + 3, ir::swz_rep(r.next() & 1)));
                block(budget / 2);
                if (r.next() & 1) m.emit(Op::kElse), block(budget / 3);
                m.emit(Op::kEndIf);
                --depth, budget /= 2;
            } else {
                const uint32_t c = cnt + ncnt++, lim = 1 + r.next() % 3;
                m.emit(Op::kMov, ir::rdst(c, 1), immu(m, 0, 0, 0, 0));
                ++depth;
                m.emit(Op::kLoop);
                m.emit(Op::kIGe, ir::rdst(c, 2), ir::rsrc(c, ir::swz_rep(0)), immu(m, lim, lim, lim, lim));
                m.emit(Op::kIf, {}, ir::rsrc(c, ir::swz_rep(1)));
                m.emit(Op::kBreak);
                m.emit(Op::kEndIf);
                m.emit(Op::kIAdd, ir::rdst(c, 1), ir::rsrc(c, ir::swz_rep(0)), immu(m, 1, 1, 1, 1));
                block(budget / 2);
                if (r.next() % 3 == 0) {
                    cond();
                    m.emit(Op::kIf, {}, ir::rsrc(x + 3, ir::swz_rep(0)));
                    m.emit(r.next() & 1 ? Op::kCont : Op::kBreak);
                    m.emit(Op::kEndIf);
                    block(budget / 4);
                }
                m.emit(Op::kEndLoop);
                --depth, budget /= 2;
            }
        }
    }
    // Leaves the words of two doubles in a temp, 0 for NaN
    uint32_t build(unsigned budget) {
        m.cbuf(5, 4);
        nt = 2 + r.next() % 6;
        t0 = m.temp(nt), x = m.temp(4), arr = m.temp(kArr), cnt = m.temp(kLoops);
        m.array(arr, kArr);
        m.emit(Op::kF2I, ir::rdst(x), a);
        m.emit(Op::kAnd, ir::rdst(x + 1), ir::rsrc(x), immu(m, 3, 3, 3, 3));
        for (uint32_t k = 0; k < nt; ++k) {
            m.emit(Op::kF2D, ir::rdst(t0 + k, 3), k & 1 ? a : b);
            m.emit(Op::kDMul, ir::rdst(t0 + k, 3), ir::rsrc(t0 + k, ir::swz(0, 1, 0, 0)), immd(m, 1.0 / 3 + k, -1.0 / 7));
        }
        for (uint32_t k = 0; k < kArr; ++k) m.emit(Op::kMov, ir::rdst(arr + k), ir::rsrc(pick()));
        block(budget);
        // all values count
        const uint32_t s = m.temp(2);
        m.emit(Op::kMov, ir::rdst(s), ir::rsrc(t0));
        for (uint32_t k = 1; k < nt; ++k) {
            m.emit(Op::kDMad, ir::rdst(s, 3), ir::rsrc(s, ir::swz(0, 1, 0, 0)), immd(m, 0.25, 0.25), ir::rsrc(t0 + k, ir::swz(0, 1, 0, 0)));
        }
        m.emit(Op::kDEq, ir::rdst(s + 1, 3), ir::rsrc(s, ir::swz(0, 1, 0, 0)), ir::rsrc(s, ir::swz(0, 1, 0, 0)));
        m.emit(Op::kAnd, ir::rdst(s), ir::rsrc(s), ir::rsrc(s + 1, ir::swz(0, 0, 1, 1)));
        return s;
    }
};

// The interpreter computes what is to be lowered with other rounding, so both run the lowered module
template <class G, class M> static bool lower_as_driver(const G& g, const M& m, M& l) {
    if constexpr (requires { start_error(g); }) return lower_doubles(m, native(), l, false, start_error(g));
    else return lower_doubles(m, native(), l);
}
static Module lowered(const Module& m) {
    Module l;
    if (!lower_as_driver(*g_gen, m, l)) std::printf("FAIL: out of memory\n"), ++g_fail;
    CHECK(!(ir::double_ops(l) & ~native()), "operations left");
    if (native() & ir::double_bit(Op::kDFma)) // MAD rounds once, which the interpreter does for this one only
        for (auto& i : l.code)
            if (i.op == Op::kDMad) i.op = Op::kDFma;
    return l;
}

