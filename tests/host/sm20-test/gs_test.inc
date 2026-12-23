// sm20_test: geometry programs, the emitted vertices of the IR interpreter against the simulated GP
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Included by sm20_test.cc after diff_run; the modules follow g80_test's geometry cases.

struct GsEv {
    bool end;
    unsigned stream;
    std::vector<uint32_t> v; // written output components in module order
};

static bool gs_written(const Module& m, size_t oi, unsigned c) {
    const Sem s = m.outputs[oi].sem;
    if (c && (s == Sem::kPointSize || s == Sem::kFog || s == Sem::kPrimitiveId || s == Sem::kLayer || s == Sem::kViewport))
        return false;
    for (const auto& ins : m.code)
        if (ins.dst.file == File::kOutput && ins.dst.index == oi && ((ins.dst.mask >> c) & 1)) return true;
    return false;
}

struct GsIrRec {
    const Module* m;
    ir::interp::Machine* im;
    std::vector<GsEv> ev[4];
};

static void gs_emit_ir(void* u, uint32_t lanes, bool end, uint32_t stream) {
    GsIrRec& r = *static_cast<GsIrRec*>(u);
    for (unsigned l = 0; l < 4; ++l) {
        if (!((lanes >> l) & 1)) continue;
        GsEv e{end, stream, {}};
        for (size_t oi = 0; !end && oi < r.m->outputs.size(); ++oi)
            for (unsigned c = 0; c < 4; ++c)
                if (gs_written(*r.m, oi, c)) e.v.push_back(r.im->out(uint32_t(oi))->v[c][l]);
        r.ev[l].push_back(e);
    }
}

// Vertices past max_vertices are dropped (ir.h Module::gs_max_vertices)
static std::vector<GsEv> gs_clip(const std::vector<GsEv>& ev, unsigned max) {
    std::vector<GsEv> out;
    unsigned n = 0;
    for (const GsEv& e : ev)
        if (e.end || n++ < max) out.push_back(e);
    return out;
}

// Strip restarts that end no vertices do not change the output
static std::vector<GsEv> gs_strips(const std::vector<GsEv>& ev) {
    std::vector<GsEv> out;
    for (const GsEv& e : ev)
        if (!e.end || (!out.empty() && !out.back().end)) out.push_back(e);
    if (!out.empty() && out.back().end) out.pop_back();
    return out;
}

static bool gs_diff_run(const char* name, const Module& m, unsigned trials, uint32_t lanes = 0xf,
                        const std::vector<uint8_t>* cbufs = nullptr) {
    const char* err = nullptr;
    if (!ir::validate(m, &err)) {
        CHECK(false, "%s: invalid module: %s", name, err);
        return false;
    }
    Sm20Program prog;
    if (!sm20_compile(m, Sm20Options{}, prog, &err)) {
        CHECK(false, "%s: compile failed: %s", name, err);
        return false;
    }
    if (const char* dir = getenv("SM20_DUMP")) {
        char path[512];
        snprintf(path, sizeof(path), "%s/gs_%s.bin", dir, name);
        if (FILE* f = fopen(path, "wb")) {
            fwrite(prog.code.data() + 20, 4, prog.code.size() - 20, f);
            fclose(f);
        }
    }
    const uint32_t* h = prog.code.data();
    const uint32_t want_prim = m.gs_out == ir::GsPrim::kPoints ? 1 : m.gs_out == ir::GsPrim::kLines ? 6 : 7;
    CHECK((h[0] >> 10 & 15) == 4 && (h[3] >> 24 & 15) == want_prim && h[4] == (m.gs_max_vertices ? m.gs_max_vertices : 1u) &&
              h[2] >> 24 == m.gs_invocations && h[0] >> 28 == (want_prim == 1 ? 0xfu : 1u),
          "%s: GP header %08x %08x %08x %08x", name, h[0], h[2], h[3], h[4]);
    ir::interp::Program* ip = ir::interp::create(m);
    ir::interp::Machine im;
    CHECK(ip && im.bind(ip), "%s: interp bind", name);
    if (!ip) return false;
    im.set_tex(ir_tex, nullptr);
    const unsigned nv = ir::gs_prim_vertices(m.gs_in);
    Rng rng{0x2545f4914f6cdd1dull ^ uint64_t(std::strlen(name)) * 0x100000001b3ull};
    bool ok = true;
    for (unsigned trial = 0; trial < trials && ok; ++trial) {
        std::vector<uint8_t> cb[16];
        cb[0].assign(256, 0);
        for (size_t b = 0; b < m.cbufs.size(); ++b) {
            std::vector<uint8_t> bytes(m.cbufs[b].vec4s * 16);
            if (cbufs && cbufs[b].size()) std::memcpy(bytes.data(), cbufs[b].data(), std::min(bytes.size(), cbufs[b].size()));
            cb[m.cbufs[b].binding + 1] = bytes;
            im.set_cbuf(m.cbufs[b].binding, bytes.data(), bytes.size());
        }
        std::vector<uint32_t> vattr[4];
        uint32_t prim_attr[4][256] = {};
        for (unsigned l = 0; l < 4; ++l) vattr[l].assign(nv * 256, 0x7fbad000u);
        uint32_t inv = ~0u;
        for (size_t i = 0; i < m.inputs.size(); ++i) {
            const ir::Io& io = m.inputs[i];
            if (io.sem == Sem::kInvocationId) {
                inv = uint32_t(i);
                continue;
            }
            const uint32_t a = sm20_attr_addr(Stage::kGeometry, false, io.sem, io.index) / 4;
            if (io.sem == Sem::kPrimitiveId) {
                for (unsigned l = 0; l < 4; ++l) {
                    const uint32_t id = rng.next() & 0xffff;
                    prim_attr[l][a] = id;
                    im.in(uint32_t(i))->v[0][l] = id;
                }
                continue;
            }
            for (unsigned v = 0; v < nv; ++v)
                for (unsigned c = 0; c < 4; ++c)
                    for (unsigned l = 0; l < 4; ++l) {
                        const uint32_t x = U(rng.f(-2.0f, 2.0f));
                        im.in(uint32_t(i), v)->v[c][l] = x;
                        if ((io.mask >> c & 1) && a + c < 256) vattr[l][v * 256 + a + c] = x;
                    }
        }
        GsIrRec ri{&m, &im, {}};
        im.set_emit(gs_emit_ir, &ri);
        // each invocation is a thread of its own: max_vertices apiece, strips ending between them
        uint32_t done = lanes;
        std::vector<GsEv> ref[4], got[4];
        for (unsigned r = 0; r < m.gs_invocations && ok; ++r) {
            for (unsigned l = 0; l < 4 && inv != ~0u; ++l) im.in(inv)->v[0][l] = r;
            for (auto& e : ri.ev) e.clear();
            done &= im.run(lanes, false);
            sim::Machine sm;
            sm.geometry = true, sm.gs_verts = nv;
            sm.fallthrough_first = (trial + r) & 1;
            sm.tex = hw_tex;
            for (unsigned b = 0; b < 16; ++b) sm.cbuf[b] = cb[b];
            for (unsigned l = 0; l < 4; ++l) {
                sm.vtx_attr[l] = vattr[l];
                std::memcpy(sm.attr_in[l], prim_attr[l], sizeof(prim_attr[l]));
                sm.invocation[l] = r;
            }
            if (!sm.run(prog.code.data(), prog.code.size(), lanes)) {
                CHECK(false, "%s: sim error: %s at %04x: %016llx", name, sm.error, sm.last_pc, (unsigned long long)sm.last);
                ok = false;
                break;
            }
            for (unsigned l = 0; l < 4; ++l) {
                if (!((lanes >> l) & 1)) continue;
                CHECK(sm.r[l][0] == sm.gs_handle[l], "%s trial %u lane %u: R0 %08x at EXIT, handle %08x", name, trial, l,
                      sm.r[l][0], sm.gs_handle[l]);
                for (const GsEv& e : gs_clip(ri.ev[l], m.gs_max_vertices)) ref[l].push_back(e);
                ref[l].push_back(GsEv{true, 0, {}});
                for (const auto& e : sm.gs_events[l]) {
                    GsEv g{!e.emit, e.stream, {}};
                    for (size_t oi = 0; e.emit && oi < m.outputs.size(); ++oi) {
                        const uint32_t a = sm20_attr_addr(Stage::kGeometry, true, m.outputs[oi].sem, m.outputs[oi].index) / 4;
                        for (unsigned c = 0; c < 4; ++c)
                            if (gs_written(m, oi, c)) g.v.push_back(e.attr[a + c]);
                    }
                    got[l].push_back(g);
                }
                got[l].push_back(GsEv{true, 0, {}});
            }
        }
        CHECK(done == lanes, "%s: interp lanes %x", name, done);
        for (unsigned l = 0; l < 4 && ok; ++l) {
            if (!((lanes >> l) & 1)) continue;
            const std::vector<GsEv> a = gs_strips(ref[l]), b = gs_strips(got[l]);
            if (a.size() != b.size()) {
                CHECK(false, "%s trial %u lane %u: %zu events ir, %zu hw", name, trial, l, a.size(), b.size());
                ok = false;
                break;
            }
            for (size_t k = 0; k < a.size() && ok; ++k) {
                if (a[k].end != b[k].end || a[k].stream != b[k].stream || a[k].v.size() != b[k].v.size()) {
                    CHECK(false, "%s trial %u lane %u: event %zu differs (end %d / %d, stream %u / %u)", name, trial, l, k,
                          a[k].end, b[k].end, a[k].stream, b[k].stream);
                    ok = false;
                    break;
                }
                for (size_t j = 0; j < a[k].v.size(); ++j)
                    if (!close_bits(a[k].v[j], b[k].v[j], 2e-4f, false)) {
                        CHECK(false, "%s trial %u lane %u: vertex %zu value %zu ir %08x (%g) hw %08x (%g)", name, trial, l, k, j,
                              a[k].v[j], double(F(a[k].v[j])), b[k].v[j], double(F(b[k].v[j])));
                        ok = false;
                        break;
                    }
            }
        }
    }
    std::printf("  %-24s insns %4u gprs %2u local %4u spills %u%s\n", name, prog.insns, prog.gprs, prog.local_bytes, prog.spills,
                ok ? "" : "  MISMATCH");
    ir::interp::destroy(ip);
    return ok;
}

// Triangles through: position, a scaled varying, the primitive number and a layer per vertex
static Module gs_triangles() {
    Module m;
    m.stage = Stage::kGeometry, m.gs_in = ir::GsPrim::kTriangles, m.gs_out = ir::GsPrim::kTriangles, m.gs_max_vertices = 3;
    const uint32_t ipos = m.input(Sem::kPosition), icol = m.input(Sem::kGeneric, 0), iid = m.input(Sem::kPrimitiveId, 0, Interp::kFlat, 1);
    const uint32_t opos = m.output(Sem::kPosition), ocol = m.output(Sem::kGeneric, 0), oid = m.output(Sem::kPrimitiveId, 0, 1),
                   olayer = m.output(Sem::kLayer, 0, 1);
    const ir::Src k = imm4(m, 0.5f, -1.0f, 2.0f, 1.0f);
    for (uint32_t v = 0; v < 3; ++v) {
        m.emit(Op::kMov, ir::odst(opos), ir::gsrc(v, ipos));
        m.emit(Op::kMul, ir::odst(ocol), ir::gsrc(v, icol, ir::swz(2, 1, 0, 3)), k);
        m.emit(Op::kMov, ir::odst(oid, 1), ir::isrc(iid, ir::swz_rep(0)));
        m.emit(Op::kIAdd, ir::odst(olayer, 1), ir::isrc(iid, ir::swz_rep(0)), immu(m, v, 0, 0, 0));
        m.emit(Op::kEmit);
    }
    m.emit(Op::kEndPrim);
    m.emit(Op::kRet);
    return m;
}

// A strip of four vertices per point; outputs written once stay in place over the emits
static Module gs_point_quad() {
    Module m;
    m.stage = Stage::kGeometry, m.gs_in = ir::GsPrim::kPoints, m.gs_out = ir::GsPrim::kTriangles, m.gs_max_vertices = 4;
    const uint32_t ipos = m.input(Sem::kPosition), isz = m.input(Sem::kPointSize, 0, Interp::kSmooth, 1);
    const uint32_t opos = m.output(Sem::kPosition), otc = m.output(Sem::kTexCoord, 0), ofog = m.output(Sem::kFog, 0, 1);
    const uint32_t t = m.temp();
    m.emit(Op::kMov, ir::odst(ofog, 1), ir::gsrc(0, isz, ir::swz_rep(0)));
    const float off[4][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    for (uint32_t v = 0; v < 4; ++v) {
        m.emit(Op::kMad, ir::rdst(t, 0x3), imm4(m, off[v][0], off[v][1], 0, 0), ir::gsrc(0, isz, ir::swz_rep(0)), ir::gsrc(0, ipos));
        m.emit(Op::kMov, ir::odst(opos, 0x3), ir::rsrc(t));
        m.emit(Op::kMov, ir::odst(opos, 0xc), ir::gsrc(0, ipos));
        m.emit(Op::kMov, ir::odst(otc, 0x3), imm4(m, off[v][0] * 0.5f + 0.5f, off[v][1] * 0.5f + 0.5f, 0, 0));
        m.emit(Op::kEmit);
    }
    m.emit(Op::kRet);
    return m;
}

// Vertices by a relative index in a loop past the primitive (reads 0), a divergent extra vertex and restarts
static Module gs_adjacency_loop(ir::GsPrim in, unsigned count) {
    Module m;
    m.stage = Stage::kGeometry, m.gs_in = in, m.gs_out = ir::GsPrim::kLines, m.gs_max_vertices = 16;
    const uint32_t ipos = m.input(Sem::kPosition), icol = m.input(Sem::kColor, 0, Interp::kSmooth, 0x7);
    const uint32_t opos = m.output(Sem::kPosition), ocol = m.output(Sem::kColor, 0);
    const uint32_t i = m.temp(), c = m.temp();
    m.emit(Op::kMov, ir::rdst(i, 1), immu(m, 0, 0, 0, 0));
    m.emit(Op::kLoop);
    m.emit(Op::kIGe, ir::rdst(c, 1), ir::rsrc(i, ir::swz_rep(0)), immu(m, count, 0, 0, 0));
    m.emit(Op::kIf, {}, ir::rsrc(c, ir::swz_rep(0)));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    ir::Src p = ir::gsrc(0, ipos), col = ir::gsrc(1, icol, ir::swz(0, 1, 2, 2));
    p.rel = i, p.rel_comp = 0;
    col.rel = i, col.rel_comp = 0; // vertex 1 + i
    m.emit(Op::kMov, ir::odst(opos), p);
    m.emit(Op::kMov, ir::odst(ocol), col);
    m.emit(Op::kEmit);
    m.emit(Op::kSlt, ir::rdst(c, 1), ir::gsrc(0, ipos, ir::swz_rep(0)), imm4(m, 0, 0, 0, 0));
    m.emit(Op::kIf, {}, ir::rsrc(c, ir::swz_rep(0)));
    m.emit(Op::kAdd, ir::odst(opos, 0x1), p, imm4(m, 1, 0, 0, 0));
    m.emit(Op::kMov, ir::odst(ocol), imm4(m, 0.25f, 0.5f, 0.75f, 1));
    m.emit(Op::kEmit);
    m.emit(Op::kEndPrim);
    m.emit(Op::kEndIf);
    m.emit(Op::kIAdd, ir::rdst(i, 1), ir::rsrc(i, ir::swz_rep(0)), immu(m, 1, 0, 0, 0));
    m.emit(Op::kEndLoop);
    m.emit(Op::kEndPrim);
    m.emit(Op::kRet);
    return m;
}

// Vertex addresses across divergent paths: the arms read different vertices
static Module gs_branches() {
    Module m;
    m.stage = Stage::kGeometry, m.gs_in = ir::GsPrim::kTriangles, m.gs_out = ir::GsPrim::kPoints, m.gs_max_vertices = 2;
    const uint32_t ipos = m.input(Sem::kPosition), icol = m.input(Sem::kGeneric, 3);
    const uint32_t opos = m.output(Sem::kPosition), ocol = m.output(Sem::kGeneric, 3);
    const uint32_t c = m.temp();
    m.emit(Op::kMov, ir::odst(opos), ir::gsrc(2, ipos));
    m.emit(Op::kSlt, ir::rdst(c, 1), ir::gsrc(0, icol, ir::swz_rep(0)), imm4(m, 0, 0, 0, 0));
    m.emit(Op::kIf, {}, ir::rsrc(c, ir::swz_rep(0)));
    m.emit(Op::kMov, ir::odst(ocol, 0x3), ir::gsrc(1, icol));
    m.emit(Op::kElse);
    m.emit(Op::kMov, ir::odst(ocol, 0x3), ir::gsrc(2, icol, ir::swz(1, 0, 2, 3)));
    m.emit(Op::kEndIf);
    m.emit(Op::kMov, ir::odst(ocol, 0xc), ir::gsrc(2, icol));
    m.emit(Op::kEmit);
    m.emit(Op::kAdd, ir::odst(opos), ir::gsrc(2, ipos), ir::gsrc(2, icol));
    m.emit(Op::kEmit);
    m.emit(Op::kRet);
    return m;
}

// gs_invocations runs: the invocation number in a varying and a layer, an early return in a loop for some runs
static Module gs_invocations(uint8_t runs, uint16_t max, bool ret_in_loop) {
    Module m;
    m.stage = Stage::kGeometry, m.gs_in = ir::GsPrim::kTriangles, m.gs_out = ir::GsPrim::kTriangles, m.gs_max_vertices = max;
    m.gs_invocations = runs;
    const uint32_t ipos = m.input(Sem::kPosition), iinv = m.input(Sem::kInvocationId, 0, Interp::kFlat, 1);
    const uint32_t opos = m.output(Sem::kPosition), ocol = m.output(Sem::kGeneric, 0), olayer = m.output(Sem::kLayer, 0, 1);
    const uint32_t i = m.temp(), c = m.temp();
    m.emit(Op::kMov, ir::rdst(i, 1), immu(m, 0, 0, 0, 0));
    m.emit(Op::kLoop);
    m.emit(Op::kIGe, ir::rdst(c, 1), ir::rsrc(i, ir::swz_rep(0)), immu(m, 3, 0, 0, 0));
    m.emit(Op::kIf, {}, ir::rsrc(c, ir::swz_rep(0)));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    if (ret_in_loop) { // odd invocations stop after their second vertex
        m.emit(Op::kAnd, ir::rdst(c, 1), ir::isrc(iinv, ir::swz_rep(0)), immu(m, 1, 0, 0, 0));
        m.emit(Op::kIf, {}, ir::rsrc(c, ir::swz_rep(0)));
        m.emit(Op::kIEq, ir::rdst(c, 1), ir::rsrc(i, ir::swz_rep(0)), immu(m, 2, 0, 0, 0));
        m.emit(Op::kIf, {}, ir::rsrc(c, ir::swz_rep(0)));
        m.emit(Op::kRet);
        m.emit(Op::kEndIf);
        m.emit(Op::kEndIf);
    }
    ir::Src p = ir::gsrc(0, ipos);
    p.rel = i, p.rel_comp = 0;
    m.emit(Op::kMov, ir::odst(opos), p);
    m.emit(Op::kI2F, ir::rdst(c, 1), ir::isrc(iinv, ir::swz_rep(0)));
    m.emit(Op::kAdd, ir::odst(ocol), p, ir::rsrc(c, ir::swz_rep(0)));
    m.emit(Op::kIMul, ir::odst(olayer, 1), ir::isrc(iinv, ir::swz_rep(0)), immu(m, 3, 0, 0, 0));
    m.emit(Op::kEmit);
    m.emit(Op::kIAdd, ir::rdst(i, 1), ir::rsrc(i, ir::swz_rep(0)), immu(m, 1, 0, 0, 0));
    m.emit(Op::kEndLoop);
    if (!ret_in_loop) { // a top-level return: invocation 2 adds nothing past this point
        m.emit(Op::kIEq, ir::rdst(c, 1), ir::isrc(iinv, ir::swz_rep(0)), immu(m, 2, 0, 0, 0));
        m.emit(Op::kIf, {}, ir::rsrc(c, ir::swz_rep(0)));
        m.emit(Op::kRet);
        m.emit(Op::kEndIf);
        m.emit(Op::kEndPrim);
        m.emit(Op::kMov, ir::odst(opos), ir::gsrc(2, ipos));
        m.emit(Op::kEmit);
    }
    m.emit(Op::kRet);
    return m;
}

// max_vertices 0: every vertex dropped
static Module gs_none() {
    Module m;
    m.stage = Stage::kGeometry, m.gs_in = ir::GsPrim::kLines, m.gs_out = ir::GsPrim::kPoints, m.gs_max_vertices = 0;
    const uint32_t ipos = m.input(Sem::kPosition), opos = m.output(Sem::kPosition);
    m.emit(Op::kMov, ir::odst(opos), ir::gsrc(1, ipos));
    m.emit(Op::kEmit);
    m.emit(Op::kRet);
    return m;
}

// Points to vertex streams 0 and 2 (GL 4.0 transform feedback 3), restarts per stream
static Module gs_streams() {
    Module m;
    m.stage = Stage::kGeometry, m.gs_in = ir::GsPrim::kPoints, m.gs_out = ir::GsPrim::kPoints, m.gs_max_vertices = 3;
    const uint32_t ipos = m.input(Sem::kPosition), opos = m.output(Sem::kPosition), og = m.output(Sem::kGeneric, 1);
    m.emit(Op::kMov, ir::odst(opos), ir::gsrc(0, ipos));
    m.emit(Op::kMov, ir::odst(og), imm4(m, 1, 2, 3, 4));
    m.emit(Op::kEmit);
    m.emit(Op::kMov, ir::odst(opos), ir::gsrc(0, ipos, ir::swz(3, 2, 1, 0)));
    m.emit(Op::kMov, ir::odst(og), imm4(m, 5, 6, 7, 8));
    m.emit(Op::kEmit).unit = 2;
    m.emit(Op::kEndPrim).unit = 2;
    m.emit(Op::kMov, ir::odst(opos), ir::gsrc(0, ipos));
    m.emit(Op::kMov, ir::odst(og), imm4(m, 9, 10, 11, 12));
    m.emit(Op::kEmit);
    m.emit(Op::kRet);
    return m;
}

static void glsl_gs(const char* name, const char* vs, const char* gs, const char* fs) {
    namespace sl = gpu::shader::glsl;
    sl::Options so;
    so.max_version = 150;
    sl::Shader a, b, c;
    sl::Program p;
    const bool ok = sl::compile(Stage::kVertex, vs, std::strlen(vs), so, a) && sl::compile(Stage::kGeometry, gs, std::strlen(gs), so, c) &&
                    sl::compile(Stage::kFragment, fs, std::strlen(fs), so, b) && sl::link(a, b, nullptr, 0, p, nullptr, 0, {}, &c);
    CHECK(ok, "%s: GLSL build failed: %s%s", name, c.log.size() ? c.log.data() : "", p.log.size() ? p.log.data() : "");
    if (!ok) return;
    std::vector<uint8_t> cb[16];
    for (size_t b2 = 0; b2 < p.gs.cbufs.size() && b2 < 16; ++b2) {
        cb[b2].resize(p.gs.cbufs[b2].vec4s * 16);
        for (size_t k = 0; k < cb[b2].size(); ++k) cb[b2][k] = uint8_t(0x3f * (k % 4 == 3));
    }
    gs_diff_run(name, p.gs, 6, 0xf, cb);
}

static void gs_checks() {
    std::printf("geometry programs:\n");
    gs_diff_run("gs_triangles", gs_triangles(), 6);
    gs_diff_run("gs_point_quad", gs_point_quad(), 6);
    gs_diff_run("gs_lines_adj_loop", gs_adjacency_loop(ir::GsPrim::kLinesAdj, 6), 8);
    gs_diff_run("gs_tris_adj_loop", gs_adjacency_loop(ir::GsPrim::kTrianglesAdj, 5), 8, 0x5);
    gs_diff_run("gs_branches", gs_branches(), 8);
    gs_diff_run("gs_none", gs_none(), 2);
    gs_diff_run("gs_invocations_2", gs_invocations(2, 4, false), 6);
    gs_diff_run("gs_invocations_32", gs_invocations(32, 4, false), 2);
    gs_diff_run("gs_invocations_ret", gs_invocations(5, 3, true), 6, 0xb);
    gs_diff_run("gs_streams", gs_streams(), 4);
    {
        Sm20Program p;
        const char* err = nullptr;
        // header: primitive id input (ATTR_EN bit 24), layer and primitive id outputs (EXPORT_EN 0x064, 0x040)
        CHECK(sm20_compile(gs_triangles(), Sm20Options{}, p, &err) && (p.code[5] >> 24 & 1) && (p.code[13] >> 9 & 1) &&
                  (p.code[13] & 1) && (p.code[0] >> 10 & 15) == 4,
              "gs_triangles: GP header attribute enables (%s)", err ? err : "ok");
        // GP instancing is native: 32 invocations of 33 vertices each
        CHECK(sm20_compile(gs_invocations(32, 33, false), Sm20Options{}, p, &err) && p.code[2] >> 24 == 32 && p.code[4] == 33,
              "gs_invocations: 32 x 33 vertices (%s)", err ? err : "ok");
        Module big = gs_point_quad();
        big.gs_max_vertices = 1024; // 7 components of 1024 vertices
        CHECK(!sm20_compile(big, Sm20Options{}, p, &err) && err && std::strstr(err, "1024"), "gs output components above 1024 refused");
    }
    {   // the primitive number and layer reach the fragment program as flat inputs
        Module m;
        m.stage = Stage::kFragment;
        const uint32_t id = m.input(Sem::kPrimitiveId, 0, Interp::kFlat, 1), layer = m.input(Sem::kLayer, 0, Interp::kFlat, 1),
                       tc = m.input(Sem::kTexCoord, 0);
        const uint32_t out = m.output(Sem::kColor, 0);
        m.emit(Op::kI2F, ir::odst(out, 0x1), ir::isrc(id, ir::swz_rep(0)));
        m.emit(Op::kI2F, ir::odst(out, 0x2), ir::isrc(layer, ir::swz_rep(0)));
        m.emit(Op::kMov, ir::odst(out, 0xc), ir::isrc(tc));
        Sm20Program fp;
        RunOpts o;
        o.exact = true;
        diff_run("fp_primid_layer", m, gen_default, 4, o, nullptr, &fp);
        // INPUT_EN_0 bits 24 + (a - 0x60) / 4 for the system values (Mesa nvc0_fp_gen_header)
        CHECK((fp.code[5] >> 24 & 3) == 3, "fp_primid_layer: input enables %08x", fp.code[5]);
    }
    const char* vs = "#version 150\nin vec4 pos; out vec4 vcol; void main() { gl_Position = pos; vcol = pos.yxwz; }\n";
    const char* fs = "#version 150\nin vec4 col; out vec4 o; void main() { o = col; }\n";
    glsl_gs("glsl_gs_quad", vs,
            "#version 150\nlayout(points) in; layout(triangle_strip, max_vertices = 4) out;\n"
            "uniform vec2 size; in vec4 vcol[]; out vec4 col;\n"
            "void main() { for (int i = 0; i < 4; ++i) { gl_Position = gl_in[0].gl_Position + vec4((vec2(i & 1, i >> 1) - 0.5) * size, 0, 0);\n"
            "  col = vcol[0]; EmitVertex(); } EndPrimitive(); }\n", fs);
    glsl_gs("glsl_gs_prim", vs,
            "#version 150\nlayout(triangles) in; layout(triangle_strip, max_vertices = 3) out; in vec4 vcol[]; out vec4 col;\n"
            "void main() { for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position;\n"
            "  col = gl_PrimitiveIDIn == 0 ? vec4(7, -3, 0, 1) : vcol[2 - i]; EmitVertex(); } }\n", fs);
    glsl_gs("glsl_gs_adj", vs,
            "#version 150\nlayout(lines_adjacency) in; layout(points, max_vertices = 1) out; in vec4 vcol[4]; out vec4 col;\n"
            "void main() { gl_Position = vec4(0, 0, 0, 1); col = vec4(gl_in[0].gl_Position.x, gl_in[1].gl_Position.x,\n"
            "  gl_in[2].gl_Position.x, vcol[3].w); EmitVertex(); }\n", fs);
    glsl_gs("glsl_gs_amp", vs,
            "#version 150\nlayout(points) in; layout(triangle_strip, max_vertices = 8) out; in vec4 vcol[]; out vec4 col;\n"
            "void main() { for (int i = 0; i < 8; ++i) { gl_Position = vec4(i); col = vcol[0] * float(i);\n"
            "  EmitVertex(); if (i == 3) EndPrimitive(); } }\n", fs);
}
