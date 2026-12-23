// Operations on doubles: random programs with control flow in all stages
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static bool g_turn = false;
static ir::Src immd(Module& m, double x, double y) {
    uint32_t w[4];
    std::memcpy(w, &x, 8), std::memcpy(w + 2, &y, 8);
    return immu(m, w[0], w[1], w[2], w[3]);
}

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

// Drivers without doubles lower them, where each operation rounds correctly and denormals become 0: the interpreter runs
// lowered modules, the compiler gets the original ones
static Module lowered(const Module& m) {
    Module l;
    if (!ir::lower_doubles(m, 0, l)) std::printf("FAIL: out of memory\n"), ++g_fail;
    CHECK(!ir::double_ops(l), "operations left");
    return l;
}

static Module dbl_prog(Stage st, uint64_t seed, bool all, unsigned budget) {
    Module m;
    m.stage = st;
    const bool fs = st == Stage::kFragment;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1), o = m.output(fs ? Sem::kColor : Sem::kGeneric);
    RandDbl g{m, {seed}, ir::isrc(a), ir::isrc(b), all};
    const uint32_t s = g.build(budget);
    m.emit(Op::kMov, ir::odst(o), ir::rsrc(s));
    return m;
}
static Module dbl_gs(uint64_t seed, bool all) {
    Module m = gs_module(GsPrim::kLines, GsPrim::kLines, 2);
    const uint32_t a = m.input(Sem::kGeneric, 3), op = m.output(Sem::kPosition);
    RandDbl g{m, {seed}, gsrc(a, 0), gsrc(a, 1), all};
    const uint32_t s = g.build(5);
    m.emit(Op::kMov, ir::odst(op), ir::rsrc(s));
    m.emit(Op::kEmit);
    m.emit(Op::kMov, ir::odst(op), ir::rsrc(s, ir::swz(3, 2, 1, 0)));
    m.emit(Op::kEmit);
    return m;
}
static Module dbl_hs(uint64_t seed, bool all) {
    Module m;
    m.stage = Stage::kTessCtrl, m.patch_vertices = 3;
    const uint32_t a = m.input(Sem::kGeneric, 1), o = m.output(Sem::kGeneric, 0);
    RandDbl g{m, {seed}, vsrc(ir::isrc(a), 0), vsrc(ir::isrc(a), 1), all};
    const uint32_t s = g.build(5);
    // doubles to the output of this invocation and back
    const uint32_t id = m.temp();
    m.emit(Op::kMov, ir::rdst(id, 1), ir::isrc(m.input(Sem::kInvocationId)));
    m.emit(Op::kDAdd, ir::odst(o, 3), ir::rsrc(s, ir::swz(0, 1, 0, 0)), immd(m, 0.5, 2));
    m.emit(Op::kDMul, ir::odst(o, 2), vsrc(osrc(o), 0, id, 0), ir::rsrc(s, ir::swz(0, 1, 0, 0)));
    return m;
}
static Module dbl_ds(uint64_t seed, bool all) {
    Module m;
    m.stage = Stage::kTessEval, m.domain = Domain::kTriangles;
    const uint32_t a = m.input(Sem::kGeneric, 1), tc = m.input(Sem::kTessCoord), op = m.output(Sem::kPosition), t = m.temp();
    m.emit(Op::kMad, ir::rdst(t), ir::isrc(tc), imm4(m, 6, 6, -6, 3), vsrc(ir::isrc(a), 1));
    RandDbl g{m, {seed}, ir::rsrc(t), vsrc(ir::isrc(a), 0), all};
    const uint32_t s = g.build(5);
    m.emit(Op::kMov, ir::odst(op), ir::rsrc(s));
    return m;
}

// n times dmat4 * dvec4, the largest common use
static Module dbl_mat(unsigned n) {
    Module m;
    m.stage = Stage::kVertex;
    m.cbuf(5, 8);
    const uint32_t a = m.input(Sem::kGeneric, 0), o = m.output(Sem::kGeneric), v = m.temp(2), r = m.temp(2);
    const ir::Src vw = ir::isrc(a, ir::swz(2, 3, 2, 3));
    m.emit(Op::kF2D, ir::rdst(v, 3), ir::isrc(a));
    m.emit(Op::kF2D, ir::rdst(v + 1, 3), vw);
    for (unsigned k = 0; k < n; ++k) {
        for (uint32_t c = 0; c < 4; ++c)
            for (uint32_t h = 0; h < 2; ++h) {
                const ir::Src x = ir::rsrc(v + c / 2, c & 1 ? ir::swz(1, 1, 0, 0) : ir::swz(0, 0, 0, 0));
                m.emit(Op::kDMad, ir::rdst(r + h, 3), x, ir::csrc(5, c * 2 + h, ir::swz(0, 1, 0, 0)), c ? ir::rsrc(r + h, ir::swz(0, 1, 0, 0)) : immd(m, 0, 0));
            }
        m.emit(Op::kMov, ir::rdst(v), ir::rsrc(r)), m.emit(Op::kMov, ir::rdst(v + 1), ir::rsrc(r + 1));
    }
    m.emit(Op::kDAdd, ir::rdst(r, 3), ir::rsrc(v, ir::swz(0, 1, 0, 0)), ir::rsrc(v + 1, ir::swz(0, 1, 0, 0)));
    m.emit(Op::kMov, ir::odst(o), ir::rsrc(r));
    return m;
}

static void doubles(unsigned count) {
    std::vector<uint8_t> cb[16];
    const double k[8] = {1.0 / 3, -2.5, 1e-3, 1234.5678, -0.0, 7, -1e20, 0.1};
    cb[0].resize(64), std::memcpy(cb[0].data(), k, 64);
    const unsigned fails = g_fail, before = g_insts, programs = g_programs;
    const uint64_t steps = eusim::Machine::executed;
    std::vector<uint8_t> mat[16];
    double e[16];
    for (unsigned k = 0; k < 16; ++k) e[k] = 1.0 / (k + 3) - 0.1;
    mat[0].resize(128), std::memcpy(mat[0].data(), e, 128);
    for (const unsigned n : {1u, 4u}) {
        const Module m = dbl_mat(n), l = lowered(m);
        for (const bool turn : {false, true}) {
            Module low;
            CHECK(ir::lower_doubles(m, 0, low, turn), "lowering");
            RunOpts o;
            o.quiet = o.exact = true, o.hw = &low;
            const uint64_t at = eusim::Machine::executed, size = g_insts;
            diff_run("dbl_mat", l, gen_default, 4, o, mat);
            std::printf("  dmat4 * dvec4 %u times%s: %u instructions, %.0f executed\n", n, turn ? " in turn" : "", unsigned(g_insts - size), double(eusim::Machine::executed - at) / 4);
        }
    }
    for (unsigned i = 0; i < count; ++i)
        for (const bool all : {false, true}) {
            const uint64_t seed = 0x1234567ull + i * 0x9e3779b97f4a7c15ull;
            RunOpts o;
            o.quiet = o.exact = true;
            char n[48];
            const unsigned budget = all ? 4 : 5 + i % 10;
            if (i % 5 == 4) o.cg.max_push_regs = 1; // pulled
            const auto run = [&](const char* s, const Module& m, auto&& f) {
                const Module l = lowered(m);
                Module low; // as compile() does it, or in turn whatever the size
                if (g_turn ? !ir::lower_doubles(m, 0, low, true) : eu::cg::integer_doubles(m, low) != nullptr) CHECK(false, "lowering");
                o.hw = &low;
                std::snprintf(n, sizeof(n), "dbl_%s%u%s", s, i, all ? "_all" : "");
                f(l);
            };
            run("vs", dbl_prog(Stage::kVertex, seed, all, budget), [&](const Module& l) { diff_run(n, l, gen_default, 3, o, cb); });
            run("fs", dbl_prog(Stage::kFragment, seed, all, budget), [&](const Module& l) { diff_run(n, l, gen_default, 3, o, cb); });
            if (i % 4) continue;
            run("gs", dbl_gs(seed, all), [&](const Module& l) { diff_gs(n, l, 3, o, cb); });
            run("hs", dbl_hs(seed, all), [&](const Module& l) { diff_hs(n, l, 3, {}, 3, o, cb); });
            run("ds", dbl_ds(seed, all), [&](const Module& l) { diff_ds(n, l, 3, 3, o, cb); });
        }
    std::printf("  doubles: %u seeds, %u programs, %u failures, %u instructions, %.2f M executed\n", count, g_programs - programs, g_fail - fails, g_insts - before, double(eusim::Machine::executed - steps) / 1e6);
}
