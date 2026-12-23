// Products of values known to be below 2^16 (Isel::note_words()): random integer programs with control flow, bit for bit
// against the interpreter. CG_TEST: the cg_test.cc to take the harness from
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main cg_main
#include CG_TEST
#undef main

static Module words(uint32_t seed, Stage stage) {
    Rng r{seed * 2654435761u + 1};
    Module m;
    m.stage = stage;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1);
    const uint32_t o = stage == Stage::kFragment ? m.output(Sem::kColor) : m.output(Sem::kGeneric);
    const uint32_t nt = 6, t0 = m.temp(nt), cnt = m.temp();
    auto src = [&] { return ir::rsrc(t0 + r.next() % nt, uint8_t(r.next())); };
    auto dst = [&] { return ir::rdst(t0 + r.next() % nt, uint8_t(1 + r.next() % 15)); };
    for (uint32_t k = 0; k < nt; ++k) // bits of the floats, all 32 of them differ
        m.emit(Op::kIMul, ir::rdst(t0 + k), ir::isrc(k & 1 ? a : b, uint8_t(r.next())), immu(m, 0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du, 0x27d4eb2fu));
    static const uint32_t kMasks[] = {0xffff, 0x3fff, 0x10000, 0xffffffff, 0, 1, 0x1ffff, 0xfffe};
    static const uint32_t kShifts[] = {16, 15, 18, 31, 0, 48, 47, 17};
    auto pick = [&](const uint32_t* t) { return immu(m, t[r.next() % 8], t[r.next() % 8], t[r.next() % 8], t[r.next() % 8]); };
    auto op = [&] {
        switch (r.next() % 9) {
        case 0: case 1: {
            const bool first = r.next() & 1;
            const ir::Src v = src(), k = pick(kMasks);
            m.emit(Op::kAnd, dst(), first ? k : v, first ? v : k);
            break;
        }
        case 2: m.emit(Op::kUShr, dst(), src(), pick(kShifts)); break;
        case 3: m.emit(Op::kAnd, dst(), src(), src()); break;
        case 4: m.emit(Op::kMov, dst(), src()); break;
        case 5: m.emit(r.next() & 1 ? Op::kIAdd : Op::kXor, dst(), src(), src()); break;
        default: m.emit(Op::kIMul, dst(), src(), src());
        }
    };
    for (uint32_t part = 0; part < 4; ++part) {
        for (uint32_t k = 0; k < 8; ++k) op();
        const uint32_t kind = r.next() % 3;
        if (kind == 0) {
            m.emit(Op::kAnd, ir::rdst(cnt, 1), src(), immu(m, 1, 1, 1, 1));
            m.emit(Op::kIf, {}, ir::rsrc(cnt));
            for (uint32_t k = 0; k < 5; ++k) op();
            m.emit(Op::kElse);
            for (uint32_t k = 0; k < 5; ++k) op();
            m.emit(Op::kEndIf);
        } else if (kind == 1) {
            m.emit(Op::kMov, ir::rdst(cnt, 2), immu(m, 3, 3, 3, 3));
            m.emit(Op::kLoop);
            for (uint32_t k = 0; k < 5; ++k) op();
            m.emit(Op::kIAdd, ir::rdst(cnt, 2), ir::rsrc(cnt), immu(m, ~0u, ~0u, ~0u, ~0u));
            m.emit(Op::kIEq, ir::rdst(cnt, 1), ir::rsrc(cnt, ir::swz(1, 1, 1, 1)), immu(m, 0, 0, 0, 0));
            m.emit(Op::kIf, {}, ir::rsrc(cnt)), m.emit(Op::kBreak), m.emit(Op::kEndIf);
            for (uint32_t k = 0; k < 3; ++k) op();
            m.emit(Op::kEndLoop);
        }
    }
    const uint32_t x = m.temp();
    m.emit(Op::kMov, ir::rdst(x), ir::rsrc(t0));
    for (uint32_t k = 1; k < nt; ++k) m.emit(Op::kXor, ir::rdst(x), ir::rsrc(x), ir::rsrc(t0 + k));
    m.emit(Op::kAnd, ir::rdst(x), ir::rsrc(x), immu(m, 0xffffff, 0xffffff, 0xffffff, 0xffffff)); // exact as floats
    m.emit(Op::kI2F, ir::odst(o), ir::rsrc(x));
    return m;
}

int main(int argc, char** argv) {
#ifdef OLD_GENS
    if (argc > 2) g_gen = eu::gen_for(uint16_t(std::atoi(argv[2])));
    if (gfx6() ? elkcheck_init(0x0116) != 60 : gfx7() ? elkcheck_init(0x0a26) != 75 : brwcheck_init(0x4905) != 0) return 1;
#else
    if (brwcheck_init(0x4905)) return 1;
#endif
    const unsigned n = argc > 1 ? unsigned(std::atoi(argv[1])) : 300;
    RunOpts o;
    o.exact = o.quiet = true;
    for (unsigned k = 0; k < n; ++k)
        for (const Stage s : {Stage::kVertex, Stage::kFragment}) {
            char name[40];
            std::snprintf(name, sizeof(name), "words_%s%u", s == Stage::kVertex ? "v" : "f", k);
            diff_run(name, words(k, s), gen_default, 2, o);
        }
    std::printf("words: %u programs, %u instructions, %d checks, %d failures\n", g_programs, g_insts, g_checks, g_fail);
    return g_fail ? 1 : 0;
}
