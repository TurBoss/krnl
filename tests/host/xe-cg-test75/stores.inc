// Stores, atomics and images of graphics shaders: only live pixels write, before and after discards and in loops
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

struct StoreOpts {
    bool kill = false, loop = false, unique = false; // unique: the index of a channel is its own
};

static void stores_decl(Module& m) {
    for (uint32_t b : {0u, 3u, 15u}) m.sbuf(b, true);
    for (uint32_t u : {0u, 2u}) m.image(u, TexTarget::k2D, ir::TexRet::kUint, true);
}

static ir::Inst& on_image(Module& m, Op op, ir::Dst d, ir::Src at, ir::Src v, uint8_t unit) {
    ir::Inst& i = op == Op::kLdImg ? m.emit(op, d, at) : m.emit(op, d, at, v, op == Op::kAtomImg ? v : ir::Src{});
    i.unit = unit, i.target = TexTarget::k2D;
    return i;
}

// idx: a register with two small integers in x and y; results are added to the float register acc
static void store_kinds(Module& m, uint32_t idx, uint32_t acc, uint32_t t, const StoreOpts& o, uint32_t salt) {
    auto add = [&](ir::Src v) {
        m.emit(Op::kU2F, ir::rdst(t + 4), v);
        m.emit(Op::kAdd, ir::rdst(acc), ir::rsrc(acc), ir::rsrc(t + 4));
    };
    const ir::Dst none{ir::File::kNone, 15, false, 0, 0, ir::kNoRel}, runs{ir::File::kNone, 11, false, 0, 0, ir::kNoRel};
    // t: n = x + 8 y, byte address of a vec4 and of a dword
    m.emit(Op::kShl, ir::rdst(t, 1), rep(ir::rsrc(idx), 1), immu(m, 3, 3, 3, 3));
    m.emit(Op::kIAdd, ir::rdst(t, 1), rep(ir::rsrc(t), 0), rep(ir::rsrc(idx), 0));
    m.emit(Op::kShl, ir::rdst(t, 6), rep(ir::rsrc(t), 0), immu(m, 0, 4, 2, 0));
    m.emit(Op::kIAdd, ir::rdst(t + 1), rep(ir::rsrc(t), 1), immu(m, salt, salt + 1, 7 * salt, 99));
    m.emit(Op::kStG, runs, rep(ir::rsrc(t), 1), ir::rsrc(t + 1)).unit = 0; // a run of two and one, partly beyond the end
    ir::Inst& a = m.emit(Op::kAtomG, ir::rdst(t + 3, 1), rep(ir::rsrc(t), 2), rep(ir::rsrc(t + 1), 0), rep(ir::rsrc(t + 1), 0));
    a.unit = 3, a.atom = ir::AtomOp::kAdd;
    on_image(m, Op::kStImg, none, ir::rsrc(idx), ir::rsrc(t + 1), 0); // also beyond the edges
    on_image(m, Op::kAtomImg, ir::rdst(t + 3, 2), ir::rsrc(idx), rep(ir::rsrc(t), 1), 2).atom = ir::AtomOp::kAdd;
    if (!o.unique) return;
    ir::Inst& x = m.emit(Op::kAtomG, ir::rdst(t + 2, 1), rep(ir::rsrc(t), 2), rep(ir::rsrc(t + 1), 1), rep(ir::rsrc(t + 1), 1));
    x.unit = 15, x.atom = ir::AtomOp::kXchg;
    add(rep(ir::rsrc(t + 2), 0));
    ir::Inst& c = m.emit(Op::kAtomG, ir::rdst(t + 2, 1), rep(ir::rsrc(t), 2), rep(ir::rsrc(t), 0), rep(ir::rsrc(t + 1), 1));
    c.unit = 15, c.atom = ir::AtomOp::kCmpXchg;
    add(rep(ir::rsrc(t + 2), 0));
    on_image(m, Op::kAtomImg, ir::rdst(t + 2, 1), ir::rsrc(idx), rep(ir::rsrc(t), 2), 2).atom = ir::AtomOp::kXchg;
    add(rep(ir::rsrc(t + 2), 0));
    on_image(m, Op::kLdImg, ir::rdst(t + 2), ir::rsrc(idx), {}, 0);
    add(ir::rsrc(t + 2));
    m.emit(Op::kMemBar);
    m.emit(Op::kLdG, ir::rdst(t + 2), rep(ir::rsrc(t), 1)).unit = 0;
    add(ir::rsrc(t + 2));
}

static void store_body(Module& m, uint32_t idx, uint32_t acc, uint32_t t, const StoreOpts& o) {
    const uint32_t k = t + 5;
    store_kinds(m, idx, acc, t, o, 5);
    if (o.kill) {
        m.emit(Op::kAnd, ir::rdst(k, 1), rep(ir::rsrc(idx), 0), immu(m, 2, 2, 2, 2));
        m.emit(Op::kKill, {}, rep(ir::rsrc(k), 0));
        store_kinds(m, idx, acc, t, o, 1000);
    }
    if (!o.loop) return;
    m.emit(Op::kMov, ir::rdst(k), immu(m, 0, 0, 0, 0));
    m.emit(Op::kLoop);
    m.emit(Op::kULt, ir::rdst(k, 2), rep(ir::rsrc(k), 0), rep(ir::rsrc(idx), 1));
    m.emit(Op::kIf, {}, rep(ir::rsrc(k), 1));
    store_kinds(m, idx, acc, t, o, 77);
    m.emit(Op::kElse);
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    if (o.kill) {
        m.emit(Op::kIEq, ir::rdst(k, 4), rep(ir::rsrc(k), 0), immu(m, 1, 1, 1, 1));
        m.emit(Op::kKill, {}, rep(ir::rsrc(k), 2));
    }
    m.emit(Op::kIAdd, ir::rdst(k, 1), rep(ir::rsrc(k), 0), immu(m, 1, 1, 1, 1));
    m.emit(Op::kEndLoop);
}

static Module fp_stores(const StoreOpts& o, bool color) {
    Module m;
    m.stage = ir::Stage::kFragment;
    stores_decl(m);
    const uint32_t t = m.temp(8);
    m.emit(Op::kMov, ir::rdst(t), imm4(m, 0, 0, 0, 0));
    m.emit(Op::kF2I, ir::rdst(t + 1), ir::isrc(m.input(Sem::kFragCoord)));
    m.emit(Op::kAnd, ir::rdst(t + 1), ir::rsrc(t + 1), immu(m, 7, 7, 0, 0));
    store_body(m, t + 1, t, t + 2, o);
    if (color) m.emit(Op::kMov, ir::odst(m.output(Sem::kColor)), ir::rsrc(t));
    return m;
}

// Vertices of a run with an index each: what atomics return does not depend on the order
static void gen_ids(Rng& r, const Module& m, Inputs& in) {
    static uint32_t next = 0;
    gen_default(r, m, in);
    for (size_t i = 0; i < m.inputs.size(); ++i)
        for (uint32_t k = 0; k < 16 && m.inputs[i].sem == Sem::kVertexId; ++k) in.v[i * 16 + k] = gfx7() ? next & 63 : (next * 4 + k % 4) & 63;
    ++next;
}

static Module vp_stores(bool loop, bool unique) {
    Module m;
    m.stage = ir::Stage::kVertex;
    stores_decl(m);
    const uint32_t t = m.temp(8), id = m.input(Sem::kVertexId);
    m.emit(Op::kMov, ir::rdst(t), ir::isrc(m.input(Sem::kGeneric, 0)));
    m.emit(Op::kUShr, ir::rdst(t + 1), rep(ir::isrc(id), 0), immu(m, 0, 3, 31, 31));
    m.emit(Op::kAnd, ir::rdst(t + 1), ir::rsrc(t + 1), immu(m, 7, 7, 0, 0));
    store_body(m, t + 1, t, t + 2, {false, loop, unique});
    m.emit(Op::kMov, ir::odst(m.output(Sem::kPosition)), ir::rsrc(t));
    return m;
}

// Counts in memory until the answer says that it is enough: all channels have to get it to leave the loop
static Module vp_count(bool image) {
    Module m;
    m.stage = ir::Stage::kVertex;
    stores_decl(m);
    const uint32_t t = m.temp(4), id = m.input(Sem::kVertexId);
    m.emit(Op::kAnd, ir::rdst(t), ir::isrc(id), immu(m, 7, 7, 7, 7));
    m.emit(Op::kShl, ir::rdst(t + 1), ir::rsrc(t), immu(m, 2, 2, 2, 2));
    m.emit(Op::kLoop);
    if (image) on_image(m, Op::kAtomImg, ir::rdst(t + 2, 1), ir::rsrc(t), immu(m, 1, 1, 1, 1), 2).atom = ir::AtomOp::kAdd;
    else {
        ir::Inst& a = m.emit(Op::kAtomG, ir::rdst(t + 2, 1), rep(ir::rsrc(t + 1), 0), immu(m, 1, 1, 1, 1), immu(m, 1, 1, 1, 1));
        a.unit = 3, a.atom = ir::AtomOp::kAdd;
    }
    m.emit(Op::kUGe, ir::rdst(t + 2, 2), rep(ir::rsrc(t + 2), 0), immu(m, 40, 40, 40, 40));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 1));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kEndLoop);
    m.emit(Op::kU2F, ir::odst(m.output(Sem::kPosition)), rep(ir::rsrc(t + 2), 0));
    return m;
}

static Module gs_stores() {
    Module m = gs_module(GsPrim::kTriangles, GsPrim::kTriangles, 3);
    stores_decl(m);
    const uint32_t p = m.input(Sem::kPosition), a = m.input(Sem::kGeneric, 7), op = m.output(Sem::kPosition), t = m.temp(8);
    for (uint32_t v = 0; v < 3; ++v) {
        m.emit(Op::kMov, ir::rdst(t), gsrc(p, v));
        m.emit(Op::kAnd, ir::rdst(t + 1), gsrc(a, v), immu(m, 7, 7, 0, 0));
        store_body(m, t + 1, t, t + 2, {});
        m.emit(Op::kMov, ir::odst(op), ir::rsrc(t));
        m.emit(Op::kEmit);
    }
    return m;
}

static void store_programs() {
    const size_t size[16] = {900, 0, 0, 200, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 256};
    for (size_t b = 0; b < 16; ++b) g_sbuf[b].assign(size[b], 0);
    for (uint32_t u : {0u, 2u}) g_img[u].texel.assign((TestImage::kHeight - 1) * TestImage::kRow + TestImage::kWidth, 3 * u);
    const uint32_t before = g_store_msgs;
    char n[48];
    for (uint32_t k = 0; k < 16; ++k) {
        RunOpts o;
        if (k & 4) o.lanes = 0x6d;
        std::snprintf(n, sizeof(n), "fp_stores%s%s%s%s", k & 1 ? "_kill" : "", k & 2 ? "_loop" : "", k & 4 ? "_lanes" : "", k & 8 ? "_nocolor" : "");
        eu::Program p;
        diff_run(n, fp_stores({(k & 1) != 0, (k & 2) != 0, true}, !(k & 8)), gen_default, 16, o, nullptr, &p);
        CHECK(p.stores && !p.early_tests && p.kills == (k & 1), "%s info", n);
    }
    Module early = fp_stores({true, false, true}, true);
    early.early_depth = true;
    early.emit(Op::kMov, ir::odst(early.output(Sem::kDepth)), imm4(early, 0.5f, 0.5f, 0.5f, 0.5f)); // without effect
    eu::Program p;
    const char* err = nullptr;
    CHECK(eu::compile(early, cgopt(), p, &err) && p.early_tests && !p.writes_depth && p.simd16, "early tests");
    for (const bool loop : {false, true}) {
        diff_run(loop ? "vp_stores_loop" : "vp_stores", vp_stores(loop, false), gen_default, 16, RunOpts{});
        diff_run(loop ? "vp_stores_loop_ids" : "vp_stores_ids", vp_stores(loop, true), gen_ids, 16, RunOpts{});
    }
    for (const bool image : {false, true}) {
        for (size_t b = 0; b < 16; ++b) g_sbuf[b].assign(size[b], 0);
        for (uint32_t u : {0u, 2u}) std::fill(g_img[u].texel.begin(), g_img[u].texel.end(), 0);
        diff_run(image ? "vp_count_image" : "vp_count", vp_count(image), gen_ids, 8, RunOpts{});
    }
    diff_gs("gs_stores", gs_stores(), 16, RunOpts{});
    CHECK(g_store_msgs - before > 2000, "%u messages that store", g_store_msgs - before);
    for (std::vector<uint8_t>& b : g_sbuf) b.clear();
    for (TestImage& i : g_img) i.texel.clear();
}
