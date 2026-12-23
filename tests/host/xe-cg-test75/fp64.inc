// Operations on doubles: random programs in all stages of draws, cs_test.cc has those of compute
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "dblgen.inc"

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
    const uint32_t s = g.build(16);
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
    const uint32_t s = g.build(16);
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
    const uint32_t s = g.build(16);
    m.emit(Op::kMov, ir::odst(op), ir::rsrc(s));
    return m;
}

static void doubles(unsigned count) {
    std::vector<uint8_t> cb[16];
    const double k[8] = {1.0 / 3, -2.5, 1e-3, 1234.5678, -0.0, 7, -1e20, 0.1};
    cb[0].resize(64), std::memcpy(cb[0].data(), k, 64);
    const unsigned fails = g_fail, before = g_insts;
    for (unsigned i = 0; i < count; ++i)
        for (const bool all : {false, true}) {
            const uint64_t seed = 0x1234567ull + i * 0x9e3779b97f4a7c15ull;
            RunOpts o;
            o.quiet = o.exact = true;
            char n[48];
            auto name = [&](const char* s) { return std::snprintf(n, sizeof(n), "dbl_%s%u%s", s, i, all ? "_all" : ""), n; };
            const unsigned budget = all ? 12 : 10 + i % 40;
            RunOpts po = o;
            if (i % 5 == 4) po.cg.max_push_regs = 1; // pulled
            diff_run(name("vs"), lowered(dbl_prog(Stage::kVertex, seed, all, budget)), gen_default, 4, po, cb);
            diff_run(name("fs"), lowered(dbl_prog(Stage::kFragment, seed, all, budget)), gen_default, 4, po, cb);
            diff_gs(name("gs"), lowered(dbl_gs(seed, all)), 4, o, cb);
            diff_hs(name("hs"), lowered(dbl_hs(seed, all)), 3, {}, 4, o, cb);
            diff_ds(name("ds"), lowered(dbl_ds(seed, all)), 3, 4, o, cb);
        }
    std::printf("  doubles: %u seeds, %u failures, %u instructions\n", count, g_fail - fails, g_insts - before);
}
