// glsl_test: operations on doubles in the optimizer, GL_ARB_gpu_shader_fp64
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static uint64_t d_seed = 0x2545f4914f6cdd1du;
static uint32_t d_rnd(uint32_t n) {
    d_seed ^= d_seed << 13, d_seed ^= d_seed >> 7, d_seed ^= d_seed << 17;
    return static_cast<uint32_t>((d_seed * 0x9e3779b97f4a7c15u) >> 33) % n;
}
static double d_value() {
    static const double k[] = {0.0, -0.0, 1.0, -1.0, 2.0, 0.5, -0.5, 1.5, 3.7, -2.5, 1e10, -1e300, 1e-200, 4294967296.5, INFINITY};
    return d_rnd(4) ? k[d_rnd(sizeof k / sizeof *k)] : (d_rnd(1u << 30) - 5e8) / (1 + d_rnd(1000));
}

// Temps 0-5 hold doubles and 6-8 32-bit values; a NaN may differ in sign, so its words are never taken apart
static void d_module(Module& m, uint32_t len) {
    constexpr uint32_t kD = 6, kW = 3;
    m.stage = Stage::kVertex;
    for (uint8_t i = 0; i < 3; ++i) m.input(Sem::kGeneric, i);
    for (uint8_t i = 0; i < kD + kW; ++i) m.output(Sem::kGeneric, i);
    m.cbuf(0, 2);
    m.temp(kD + kW);
    auto imm = [&] {
        uint32_t w[4];
        put_double(w, d_value()), put_double(w + 2, d_value());
        return msrc(m.imm_u(w[0], w[1], w[2], w[3]));
    };
    auto outer = [&] { // a source that is no temp
        const uint32_t k = d_rnd(3);
        return k == 0 ? isrc(d_rnd(3)) : k == 1 ? csrc(0, d_rnd(2)) : imm();
    };
    auto dsrc = [&] {
        Src s = d_rnd(3) ? rsrc(d_rnd(kD)) : outer();
        s.swizzle = swz(static_cast<uint8_t>(d_rnd(2)), static_cast<uint8_t>(d_rnd(2)), static_cast<uint8_t>(d_rnd(4)), static_cast<uint8_t>(d_rnd(4)));
        s.neg = !d_rnd(4), s.abs = !d_rnd(6);
        return s;
    };
    auto wsrc = [&] { return rsrc(kD + d_rnd(kW), swz(static_cast<uint8_t>(d_rnd(2)), static_cast<uint8_t>(d_rnd(2)), 0, 0)); };
    for (uint32_t t = 0; t < kD; ++t) m.emit(Op::kMov, rdst(t), d_rnd(2) ? imm() : outer());
    for (uint32_t t = 0; t < kW; ++t) m.emit(Op::kMov, rdst(kD + t), msrc(m.imm_u(d_rnd(100), d_rnd(2) ? ~0u : 0, fb(1.5f), 0x80000000u)));
    uint32_t depth = 0;
    for (uint32_t i = 0; i < len; ++i) {
        const uint8_t mask = static_cast<uint8_t>(1 + d_rnd(3));
        switch (d_rnd(12)) {
        case 0: { // pairs of words, in one instruction or two
            const uint8_t a = static_cast<uint8_t>(2 * d_rnd(2)), b = static_cast<uint8_t>(2 * d_rnd(2)), a1 = a + 1, b1 = b + 1;
            m.emit(Op::kMov, rdst(d_rnd(kD), double_words(mask)), rsrc(d_rnd(kD), swz(a, a1, b, b1)));
            break;
        }
        case 1: {
            const Src s = outer();
            const uint32_t t = d_rnd(kD);
            const uint8_t d = static_cast<uint8_t>(2 * d_rnd(2));
            m.emit(Op::kMov, rdst(t, static_cast<uint8_t>(1u << d)), swizzled(s, swz_rep(static_cast<uint8_t>(d_rnd(4)))));
            m.emit(Op::kMov, rdst(t, static_cast<uint8_t>(2u << d)), swizzled(s, swz_rep(static_cast<uint8_t>(d_rnd(4)))));
            break;
        }
        case 2: {
            static const Op k[] = {Op::kDLt, Op::kDGe, Op::kDEq, Op::kDNe, Op::kD2F, Op::kD2I, Op::kD2U};
            m.emit(k[d_rnd(7)], rdst(kD + d_rnd(kW), mask), dsrc(), dsrc());
            if (op_info(m.code.back().op).srcs < 2) m.code.back().src[1] = Src{};
            break;
        }
        case 3: {
            static const Op k[] = {Op::kF2D, Op::kI2D, Op::kU2D};
            m.emit(k[d_rnd(3)], rdst(d_rnd(kD), mask), wsrc());
            break;
        }
        case 4: {
            Src c = wsrc();
            c.swizzle = swz(swz_comp(c.swizzle, 0), swz_comp(c.swizzle, 0), swz_comp(c.swizzle, 1), swz_comp(c.swizzle, 1));
            m.emit(Op::kSel, rdst(d_rnd(kD), double_words(mask)), c, rsrc(d_rnd(kD)), outer());
            break;
        }
        case 5:
            if (depth < 3 && d_rnd(2)) m.emit(Op::kIf, Dst{}, wsrc()), ++depth;
            else if (depth) m.emit(Op::kEndIf), --depth;
            break;
        default: {
            const Op op = static_cast<Op>(static_cast<uint32_t>(Op::kDAdd) + d_rnd(static_cast<uint32_t>(Op::kDSign) - static_cast<uint32_t>(Op::kDAdd) + 1));
            Src s[3];
            for (uint8_t k = 0; k < op_info(op).srcs; ++k) s[k] = dsrc();
            m.emit(op, rdst(d_rnd(kD), mask), s[0], s[1], s[2]).dst.sat = !d_rnd(8);
        }
        }
    }
    while (depth--) m.emit(Op::kEndIf);
    for (uint32_t t = 0; t < kD + kW; ++t) m.emit(Op::kMov, odst(t), rsrc(t));
}

static bool d_run(const Module& m, const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    interp::Program* p = interp::create(m);
    interp::Machine mc;
    if (!p || !mc.bind(p)) return false;
    mc.set_cbuf(0, reinterpret_cast<const uint8_t*>(in.data() + 12), 32);
    for (uint32_t i = 0; i < 12; ++i)
        for (uint32_t l = 0; l < 4; ++l) mc.in(i / 4)->v[i % 4][l] = in[i];
    mc.run(0xf, false);
    out.clear();
    for (uint32_t o = 0; o < m.outputs.size(); ++o)
        for (uint32_t c = 0; c < 4; ++c) out.push_back(mc.out(o)->v[c][1]);
    interp::destroy(p);
    return true;
}

// The interpreter (inline and helper doubles of the JIT) and the folder agree where the IR leaves results open:
// min and max of a NaN give the other operand, sat of a NaN is 0
static void run_fp64_nan() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    struct C { Op op; bool sat; double a, b, expect; };
    const C cases[] = {{Op::kDMin, false, 1.0, nan, 1.0},  {Op::kDMin, false, nan, 1.0, 1.0}, {Op::kDMax, false, 2.0, nan, 2.0},
                       {Op::kDMax, false, nan, 2.0, 2.0},  {Op::kDMin, false, 1.0, -3.0, -3.0}, {Op::kDMax, false, 1.0, -3.0, 1.0},
                       {Op::kDRsq, true, -2.5, 0.0, 0.0},  {Op::kDAdd, true, nan, 1.0, 0.0}, {Op::kDMul, true, -nan, 1.0, 0.0},
                       {Op::kDAdd, true, 0.25, 0.5, 0.75}, {Op::kDAdd, true, 2.0, 0.5, 1.0}, {Op::kDMin, true, nan, 4.0, 1.0}};
    for (const C& c : cases) {
        Module m;
        m.stage = Stage::kVertex;
        for (uint8_t i = 0; i < 3; ++i) m.input(Sem::kGeneric, i);
        m.output(Sem::kGeneric, 0);
        m.cbuf(0, 2);
        uint32_t w[4];
        put_double(w, c.a), put_double(w + 2, c.b);
        const Src s = msrc(m.imm_u(w[0], w[1], w[2], w[3]));
        m.emit(c.op, odst(0, 1), s, swizzled(s, swz(1, 1, 1, 1))).dst.sat = c.sat;
        Module o;
        o.copy_header(m);
        for (const Inst& i : m.code) o.code.push(i);
        optimize(o);
        std::vector<uint32_t> in(20), a, b;
        const bool ran = d_run(m, in, a) && d_run(o, in, b);
        CHECK(ran && get_double(&a[0]) == c.expect && std::signbit(get_double(&a[0])) == std::signbit(c.expect),
              "%s%s(%g, %g) interpreted: %g expected %g", op_info(c.op).name, c.sat ? "_SAT" : "", c.a, c.b, ran ? get_double(&a[0]) : 0.0, c.expect);
        CHECK(ran && get_double(&b[0]) == c.expect, "%s%s(%g, %g) folded: %g expected %g", op_info(c.op).name, c.sat ? "_SAT" : "", c.a, c.b,
              ran ? get_double(&b[0]) : 0.0, c.expect);
    }
}

static void run_fp64_opt() {
    size_t before = 0, after = 0;
    for (uint32_t n = 0; n < 4000; ++n) {
        Module m;
        d_module(m, 4 + d_rnd(40));
        const char* err = nullptr;
        CHECK(validate(m, &err), "random module: %s", err);
        std::vector<uint32_t> in(20), a, b;
        for (uint32_t i = 0; i < 10; ++i) put_double(&in[2 * i], d_value());
        const bool ran = d_run(m, in, a);
        before += m.code.size();
        Module o;
        o.copy_header(m);
        for (const Inst& i : m.code) o.code.push(i);
        optimize(o);
        after += o.code.size();
        CHECK(validate(o, &err), "optimized module %u: %s", n, err);
        bool same = ran && d_run(o, in, b) && a.size() == b.size();
        for (size_t i = 0; i + 1 < a.size() && same; i += 2) {
            if (i < 24) same = (a[i] == b[i] && a[i + 1] == b[i + 1]) || (std::isnan(get_double(&a[i])) && std::isnan(get_double(&b[i])));
            else
                for (size_t k = i; k < i + 2; ++k) same = same && (a[k] == b[k] || (std::isnan(bf(a[k])) && std::isnan(bf(b[k]))));
        }
        CHECK(same, "module %u computes something else once optimized", n);
        if (!same) {
            dump_module("before", m), dump_module("after", o);
            return;
        }
    }
    printf("doubles: %zu instructions became %zu\n", before, after);
}
