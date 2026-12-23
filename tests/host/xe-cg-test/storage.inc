// Storage buffers read by graphics shaders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// v = v * 1.25 + the dwords at the byte address
static void load_mix(Module& m, uint32_t acc, uint32_t tmp, ir::Src at, uint32_t unit, uint8_t mask) {
    m.emit(Op::kMov, ir::rdst(tmp), immu(m, 1, 2, 3, 4));
    m.emit(Op::kLdG, ir::rdst(tmp, mask), at).unit = uint8_t(unit);
    m.emit(Op::kU2F, ir::rdst(tmp), ir::rsrc(tmp));
    m.emit(Op::kMad, ir::rdst(acc), ir::rsrc(acc), imm4(m, 1.25f, 1.25f, 1.25f, 1.25f), ir::rsrc(tmp));
}

// index: an input with integers, acc: a float register; addresses in range, past the end and unbound
static void load_kinds(Module& m, ir::Src index, uint32_t acc, uint32_t t, bool loop) {
    m.emit(Op::kShl, ir::rdst(t), index, immu(m, 2, 4, 5, 8));
    for (uint32_t c = 0; c < 4; ++c) load_mix(m, acc, t + 1, rep(ir::rsrc(t), c), c & 1 ? 15 : 0, uint8_t(15 >> c | 1u << (c / 2)));
    load_mix(m, acc, t + 1, immu(m, 16, 16, 16, 16), 0, 15);
    load_mix(m, acc, t + 1, immu(m, 4, 4, 4, 4), 15, 10);
    load_mix(m, acc, t + 1, rep(ir::rsrc(t), 0), 3, 15); // unbound
    m.emit(Op::kIAdd, ir::rdst(t), ir::rsrc(t), immu(m, 232, 0xfffffff0u, 0, 0));
    load_mix(m, acc, t + 1, rep(ir::rsrc(t), 0), 0, 15);
    load_mix(m, acc, t + 1, rep(ir::rsrc(t), 1), 15, 7);
    if (!loop) return;
    // a list of indices through one buffer into the other, as long as they are not 0
    const uint32_t i = t + 2, c = t + 3;
    m.emit(Op::kAnd, ir::rdst(i), index, immu(m, 31, 0, 0, 0));
    m.emit(Op::kLoop);
    m.emit(Op::kINe, ir::rdst(c, 1), rep(ir::rsrc(i), 0), immu(m, 0, 0, 0, 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(c), 0));
    m.emit(Op::kElse);
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kShl, ir::rdst(i, 2), rep(ir::rsrc(i), 0), immu(m, 2, 2, 2, 2));
    m.emit(Op::kLdG, ir::rdst(c, 1), rep(ir::rsrc(i), 1)).unit = 2;
    load_mix(m, acc, t + 1, rep(ir::rsrc(i), 1), 0, 3);
    m.emit(Op::kUShr, ir::rdst(i, 1), rep(ir::rsrc(i), 0), immu(m, 1, 1, 1, 1));
    m.emit(Op::kUMin, ir::rdst(i, 1), rep(ir::rsrc(i), 0), rep(ir::rsrc(c), 0));
    m.emit(Op::kEndLoop);
}

static void storage_decl(Module& m) {
    for (uint32_t b : {0u, 2u, 3u, 15u}) m.sbuf(b, false);
}

static Module vp_storage(bool loop) {
    Module m;
    m.stage = ir::Stage::kVertex;
    storage_decl(m);
    const uint32_t t = m.temp(6), id = m.input(Sem::kVertexId);
    m.emit(Op::kMov, ir::rdst(t), ir::isrc(m.input(Sem::kGeneric, 0)));
    m.emit(Op::kMov, ir::odst(m.output(Sem::kPosition)), ir::rsrc(t));
    m.emit(Op::kAnd, ir::rdst(t + 5), ir::isrc(id), immu(m, 63, 63, 63, 63));
    load_kinds(m, ir::rsrc(t + 5), t, t + 1, loop);
    m.emit(Op::kMov, ir::odst(m.output(Sem::kGeneric, 0)), ir::rsrc(t));
    return m;
}

static Module fp_storage(bool kill, bool loop) {
    Module m;
    m.stage = ir::Stage::kFragment;
    storage_decl(m);
    const uint32_t t = m.temp(6);
    m.emit(Op::kMov, ir::rdst(t), ir::isrc(m.input(Sem::kGeneric, 0)));
    m.emit(Op::kF2I, ir::rdst(t + 5), ir::isrc(m.input(Sem::kFragCoord)));
    m.emit(Op::kIAdd, ir::rdst(t + 5), ir::swizzled(ir::rsrc(t + 5), ir::swz(0, 1, 0, 1)), ir::swizzled(ir::rsrc(t + 5), ir::swz(1, 1, 0, 0)));
    m.emit(Op::kAnd, ir::rdst(t + 5), ir::rsrc(t + 5), immu(m, 63, 63, 63, 63));
    if (kill) {
        m.emit(Op::kAnd, ir::rdst(t + 1), ir::rsrc(t + 5), immu(m, 1, 1, 1, 1));
        m.emit(Op::kKill, {}, rep(ir::rsrc(t + 1), 0));
    }
    load_kinds(m, ir::rsrc(t + 5), t, t + 1, loop);
    m.emit(Op::kMov, ir::odst(m.output(Sem::kColor)), ir::rsrc(t));
    return m;
}

static Module gs_storage(bool loop) {
    Module m = gs_module(GsPrim::kTriangles, GsPrim::kTriangles, 3);
    storage_decl(m);
    const uint32_t p = m.input(Sem::kPosition), a = m.input(Sem::kGeneric, 7), op = m.output(Sem::kPosition), oa = m.output(Sem::kGeneric, 1);
    const uint32_t t = m.temp(6);
    for (uint32_t v = 0; v < 3; ++v) {
        m.emit(Op::kMov, ir::rdst(t), gsrc(p, v));
        m.emit(Op::kMov, ir::odst(op), ir::rsrc(t));
        m.emit(Op::kIAdd, ir::rdst(t + 5), gsrc(a, v), immu(m, v, 0, 17 * v, 1));
        load_kinds(m, ir::rsrc(t + 5), t, t + 1, loop);
        m.emit(Op::kMov, ir::odst(oa), ir::rsrc(t));
        m.emit(Op::kEmit);
    }
    return m;
}

static void storage_programs() {
    Rng rng{77};
    const size_t size[16] = {1024, 0, 128, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2000};
    for (size_t b = 0; b < 16; ++b) {
        g_sbuf[b].resize(size[b]);
        for (size_t k = 0; k < size[b]; k += 4) {
            const uint32_t v = rng.next() & (b == 2 ? 31 : 0xffff);
            std::memcpy(g_sbuf[b].data() + k, &v, 4);
        }
    }
    RunOpts o;
    const uint32_t before = g_sbuf_reads;
    for (const bool loop : {false, true}) {
        diff_run(loop ? "vp_storage_loop" : "vp_storage", vp_storage(loop), gen_default, 32, o);
        diff_run(loop ? "fp_storage_loop" : "fp_storage", fp_storage(false, loop), gen_default, 32, o);
        diff_run(loop ? "fp_storage_kill_loop" : "fp_storage_kill", fp_storage(true, loop), gen_default, 32, o);
        diff_gs(loop ? "gs_storage_loop" : "gs_storage", gs_storage(loop), 32, o);
    }
    CHECK(g_sbuf_reads - before > 5000, "%u storage buffer messages", g_sbuf_reads - before);
    for (std::vector<uint8_t>& b : g_sbuf) b.clear();
}
