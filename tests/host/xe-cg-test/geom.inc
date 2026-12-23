// Geometry shaders of the intel-xe compiler host test: URB entries against the vertices the IR interpreter emits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

using ir::GsPrim;

static ir::Src gsrc(uint32_t input, uint32_t vertex) {
    ir::Src s = ir::isrc(input);
    s.buf = uint16_t(vertex);
    return s;
}

struct GsLane {
    std::vector<std::vector<uint32_t>> verts; // outputs * 4
    std::vector<uint32_t> ends;               // vertex counts at EndPrimitive
    std::vector<uint32_t> streams;            // of the vertices
};
struct GsCapture {
    const Module* m;
    ir::interp::Machine* im;
    GsLane lane[4];
};
static void gs_capture(void* user, uint32_t lanes, bool end, uint32_t stream) {
    GsCapture& c = *static_cast<GsCapture*>(user);
    for (uint32_t l = 0; l < 4; ++l) {
        if (!(lanes >> l & 1)) continue;
        GsLane& g = c.lane[l];
        if (end) {
            g.ends.push_back(uint32_t(g.verts.size()));
            continue;
        }
        if (g.verts.size() >= c.m->gs_max_vertices) continue;
        std::vector<uint32_t> v;
        for (uint32_t o = 0; o < c.m->outputs.size(); ++o)
            for (uint32_t k = 0; k < 4; ++k) v.push_back(c.im->out(o)->v[k][l]);
        g.verts.push_back(v), g.streams.push_back(stream);
    }
}

static uint32_t g_gs_fixed, g_gs_counted, g_gs_cut, g_gs_verts, g_gs_streamed;

static bool diff_gs(const char* name, const Module& m, unsigned trials, const RunOpts& o, const std::vector<uint8_t>* cbufs = nullptr,
                    eu::Program* info = nullptr) {
    const char* err = nullptr;
    if (!ir::validate(m, &err)) {
        CHECK(false, "%s: invalid module: %s", name, err);
        return false;
    }
    // The vertex shader writes the inputs in reverse order, with one in between that nobody reads
    gpu::Vec<eu::VueSlot> vue;
    for (size_t i = m.inputs.size(); i-- > 0;) {
        const ir::Io& io = m.inputs[i];
        if (io.sem == Sem::kPosition || io.sem == Sem::kPointSize || ir::prim_input(io.sem)) continue;
        vue.push({io.sem, io.index});
        vue.push({Sem::kFog, uint8_t(i + 40)});
    }
    eu::Program prog;
    gpu::Vec<eu::Inst> list;
    eu::CgOptions cg = o.cg;
    cg.optimize = g_optimize, cg.prev_vue = &vue;
    if (g_max_grfs) cg.max_grfs = g_max_grfs;
    err = eu::cg::compile_width(o.hw ? *o.hw : m, cg, 8, prog, &list);
    if (o.expect_fail) {
        CHECK(err, "%s: compile expected to fail", name);
        return err != nullptr;
    }
    if (err) {
        CHECK(false, "%s: compile failed: %s", name, err);
        return false;
    }
    ++g_programs, g_insts += prog.insts, g_spilled += prog.spilled != 0;
    (prog.gs_fixed ? g_gs_fixed : g_gs_counted)++, g_gs_cut += prog.gs_ctl_hwords != 0;
    std::vector<uint32_t> code(prog.code.begin(), prog.code.end());
    bool ok = mesa_validate(name, code);
    CHECK(ok, "%s: Mesa validator", name);
    if (getenv("XE_CG_DUMP") && !std::strcmp(getenv("XE_CG_DUMP"), name)) {
        std::vector<char> txt(1 << 20);
        brwcheck_disasm(code.data(), code.size() * 4, txt.data(), txt.size());
        std::printf("--- %s\n%s", name, txt.data());
    }
    std::vector<eu::Inst> insts(list.begin(), list.end());
    bool loops = false;
    for (const eu::Inst& i : list) loops |= i.op == eu::Op::kWhile;
    if (!loops) {
        ++g_hazard_checked;
        std::string why;
        const bool hz = hazard_check(list, why);
        CHECK(hz, "%s: SWSB hazard: %s", name, why.c_str());
    }
    ir::interp::Program* ip = ir::interp::create(m);
    ir::interp::Machine im;
    CHECK(ip && im.bind(ip), "%s: interp bind", name);
    if (!ip) return false;
    im.set_tex(ir_tex, nullptr);
    im.set_mem(ir_mem, nullptr);
    g_hw.m = &m, g_hw.fs = false;
    Rng rng{0x9e3779b97f4a7c15ull ^ uint64_t(std::strlen(name)) * 0x100000001b3ull};
    std::vector<std::vector<uint8_t>> cb(m.cbufs.size());
    for (size_t b = 0; b < m.cbufs.size(); ++b) {
        cb[b].assign(m.cbufs[b].vec4s * 16, 0);
        if (cbufs && cbufs[b].size()) std::memcpy(cb[b].data(), cbufs[b].data(), std::min(cb[b].size(), cbufs[b].size()));
        im.set_cbuf(m.cbufs[b].binding, cb[b].data(), cb[b].size());
    }
    const uint32_t nv = ir::gs_prim_vertices(m.gs_in), ni = uint32_t(m.inputs.size()), no = uint32_t(m.outputs.size());
    const uint32_t stride = (prog.vue_slots + 1) / 2 * 2, first = (prog.gs_fixed ? 0 : 2) + prog.gs_ctl_hwords * 2;
    CHECK(prog.gs_entry_rows * 4 >= first + stride * m.gs_max_vertices, "%s: URB entry of %u rows", name, prog.gs_entry_rows);
    for (unsigned trial = 0; trial < trials && ok; ++trial) {
        eusim::Machine sm;
        eusim::Compute mem;
        MemState hw = MemState::now();
        hw.swap(), sm.cs = storage(m, mem), hw.swap();
        const uint32_t lanes = trial & 1 ? 0xff : trial & 2 ? 0x6d : 0x01;
        sm.dispatch = lanes, sm.gs = true, sm.gs_inst = m.gs_invocations > 1, sm.tex = hw_tex, g_hw.rect = prog.rect_mask;
        for (uint32_t l = 0; l < 8; ++l) sm.set(0, l, 0x55aa0000u + l);
        sm.set(0, 3, 0xabcd0005u), sm.set(0, 5, eusim::Machine::kScratchAt | 0x2au);
        sm.scratch.assign(prog.scratch, 0xcc);
        std::vector<uint32_t> in(ni * nv * 4 * 8);
        auto V = [&](uint32_t i, uint32_t v, uint32_t c, uint32_t l) -> uint32_t& { return in[((i * nv + v) * 4 + c) * 8 + l]; };
        const bool inst = m.gs_invocations > 1; // the channels are invocations of one primitive
        for (uint32_t l = 0; l < 8; ++l) sm.set(1, l, (inst ? l << 27 : rng.next() & 0xf8000000u) | (0x100 + l));
        uint32_t next = 2;
        if (prog.gs_prim_id) ++next;
        for (uint32_t v = 0; v < nv; ++v)
            for (uint32_t l = 0; l < 8; ++l) {
                if (!inst) sm.set(next + v, l, 0x200 + v * 8 + l);
                else if (!l) sm.set(next + v / 8, v % 8, 0x200 + v * 8);
                auto& u = sm.vin[v][l];
                u.resize((2 + vue.size()) * 4);
                for (uint32_t& x : u) x = 0x7fc0dead;
            }
        for (uint32_t i = 0; i < ni; ++i) {
            const ir::Io& io = m.inputs[i];
            for (uint32_t l = 0; l < 8; ++l) {
                const uint32_t id = io.sem == Sem::kInvocationId ? l : rng.next() & 0xffff;
                if (io.sem == Sem::kPrimitiveId) sm.set(2, l, id);
                for (uint32_t v = 0; v < nv; ++v)
                    for (uint32_t c = 0; c < 4; ++c) {
                        uint32_t& x = V(i, v, c, l);
                        // generic 7 holds small integers: counts and indices
                        x = ir::prim_input(io.sem) ? id : io.sem == Sem::kGeneric && io.index == 7 ? rng.next() % 8 : U(rng.f(-2, 2));
                        uint32_t s = 0;
                        if (io.sem == Sem::kPosition) s = 1;
                        else if (io.sem == Sem::kPointSize) {
                            if (c) x = 0;
                            else sm.vin[v][l][3] = x;
                            continue;
                        } else if (!ir::prim_input(io.sem)) {
                            while (vue[s].sem != io.sem || vue[s].index != io.index) ++s;
                            s += 2;
                        } else continue;
                        sm.vin[v][l][s * 4 + c] = x;
                    }
            }
        }
        for (uint32_t i = 0; i < ni && inst; ++i)
            for (uint32_t x = 0; x < nv * 4 * 8; ++x)
                if (m.inputs[i].sem != Sem::kInvocationId) in[i * nv * 4 * 8 + x] = in[i * nv * 4 * 8 + x / 8 * 8];
        for (uint32_t l = 1; l < 8 && inst; ++l) {
            if (prog.gs_prim_id) sm.set(2, l, sm.reg(2, 0));
            for (uint32_t v = 0; v < nv; ++v) sm.vin[v][l] = sm.vin[v][0];
        }
        next += nv;
        CHECK(next == prog.grf_start, "%s: payload of %u registers, grf_start %u", name, next, prog.grf_start);
        for (size_t k = 0; k < prog.push.size(); ++k)
            for (uint32_t c = 0; c < 4 && prog.push[k].binding == eu::kDriverCb; ++c)
                sm.wr32(uint32_t(next + k / 2) * 32 + uint32_t(k % 2) * 16 + c * 4, image_word(prog.push[k], c));
        for (size_t k = 0; k < prog.push.size(); ++k)
            for (size_t b = 0; b < m.cbufs.size(); ++b)
                if (m.cbufs[b].binding == prog.push[k].binding)
                    std::memcpy(sm.g + (next + k / 2) * 32 + k % 2 * 16, cb[b].data() + prog.push[k].vec4 * 16, 16);
        for (size_t k = 0; k < prog.pull.size(); ++k)
            for (size_t b = 0; b < m.cbufs.size(); ++b)
                if (m.cbufs[b].binding == prog.pull[k]) sm.buf[k] = cb[b];
        for (uint32_t l = 0; l < 8; ++l) {
            sm.entry[l].assign(prog.gs_entry_rows * 16, 0xdeadbeefu), sm.entry_set[l].assign(prog.gs_entry_rows * 16, false);
        }
        GsCapture cap[2];
        for (uint32_t q = 0; q < 2; ++q) {
            cap[q].m = &m, cap[q].im = &im;
            im.set_emit(gs_capture, &cap[q]);
            for (uint32_t i = 0; i < ni; ++i)
                for (uint32_t v = 0; v < (ir::prim_input(m.inputs[i].sem) ? 1 : nv); ++v)
                    for (uint32_t c = 0; c < 4; ++c)
                        for (uint32_t l = 0; l < 4; ++l) im.in(i, v)->v[c][l] = V(i, v, c, q * 4 + l);
            im.run(lanes >> (q * 4) & 0xf, false);
        }
        sm.run(insts);
        g_sbuf_reads += mem.reads, g_store_msgs += mem.writes + mem.atomics;
        CHECK(hw.same(), "%s: memory differs", name);
        CHECK(sm.error.empty(), "%s trial %u: simulator: %s", name, trial, sm.error.c_str());
        if (!sm.error.empty()) return ir::interp::destroy(ip), false;
        for (uint32_t l = 0; l < 8; ++l) {
            if (!(lanes >> l & 1)) {
                bool any = false;
                for (const bool b : sm.entry_set[l]) any |= b;
                CHECK(!any, "%s: lane %u is off but writes", name, l);
                continue;
            }
            const GsLane& want = cap[l / 4].lane[l % 4];
            const uint32_t n = uint32_t(want.verts.size()), got = prog.gs_fixed ? prog.gs_vertices : sm.entry[l][0];
            CHECK(got == n, "%s trial %u lane %u: %u vertices, ir %u", name, trial, l, got, n);
            if (got != n) {
                ok = false;
                continue;
            }
            g_gs_verts += n;
            for (uint32_t v = 0; v + 1 < n && m.gs_out != GsPrim::kPoints; ++v) {
                const uint32_t dw = (prog.gs_fixed ? 0 : 8) + v / 32;
                const bool cut = std::find(want.ends.begin(), want.ends.end(), v + 1) != want.ends.end();
                const bool hw = prog.gs_ctl_hwords && sm.entry[l][dw] >> v % 32 & 1;
                const bool set = !prog.gs_ctl_hwords || sm.entry_set[l][dw];
                CHECK(hw == cut && set, "%s trial %u lane %u: strip end after vertex %u of %u: ir %d hw %d, header %s", name, trial, l, v, n,
                      cut, hw, set ? "written" : "missing");
                ok &= hw == cut && set;
            }
            for (uint32_t v = 0; v < n && prog.gs_streams > 1; ++v) {
                const uint32_t dw = (prog.gs_fixed ? 0 : 8) + v / 16;
                const uint32_t hw = prog.gs_ctl_hwords ? sm.entry[l][dw] >> v % 16 * 2 & 3 : 0;
                const bool same = prog.gs_ctl_hwords && hw == want.streams[v] && sm.entry_set[l][dw];
                CHECK(same, "%s trial %u lane %u: vertex %u of %u: stream %u, hw %u", name, trial, l, v, n, want.streams[v], hw);
                ok &= same, g_gs_streamed += want.streams[v] != 0;
            }
            for (uint32_t v = 0; v < n; ++v)
                ok &= check_dists(name, m, prog, [&](uint32_t i, uint32_t c) { return want.verts[v][i * 4 + c]; }, &sm.entry[l][(first + v * stride) * 4], o);
            for (uint32_t v = 0; v < n; ++v)
                for (uint32_t oi = 0; oi < no; ++oi) {
                    const ir::Io& io = m.outputs[oi];
                    uint32_t slot = 0, at = 0;
                    const bool one = io.sem == Sem::kPointSize || io.sem == Sem::kLayer || io.sem == Sem::kViewport;
                    if (io.sem == Sem::kPosition) slot = 1;
                    else if (one) at = io.sem == Sem::kLayer ? 1 : io.sem == Sem::kViewport ? 2 : 3;
                    else {
                        while (slot < prog.vue.size() && (prog.vue[slot].sem != io.sem || prog.vue[slot].index != io.index)) ++slot;
                        slot += 2;
                    }
                    for (uint32_t c = 0; c < (one ? 1 : 4); ++c) {
                        if (!(io.mask >> c & 1)) continue;
                        const uint32_t dw = (first + v * stride + slot) * 4 + at + c;
                        const uint32_t w = want.verts[v][oi * 4 + c], h = sm.entry[l][dw];
                        if (sm.entry_set[l][dw] && close_bits(w, h, o.rel, o.exact)) continue;
                        CHECK(false, "%s trial %u lane %u vertex %u: %s %u.%c: ir %08x hw %08x", name, trial, l, v, sem_name(io.sem),
                              io.index, "xyzw"[c], w, h);
                        ok = false;
                    }
                }
        }
    }
    if (!o.quiet && !g_max_grfs && g_optimize)
        std::printf("  %-28s gs     insts %4u push %2u rows %3u %s %u vertices%s%s\n", name, prog.insts, prog.push_regs, prog.gs_entry_rows,
                    prog.gs_fixed ? "fixed" : "up to", prog.gs_vertices, prog.gs_ctl_hwords ? ", strip ends" : "", ok ? "" : "  MISMATCH");
    ir::interp::destroy(ip);
    if (info) *info = static_cast<eu::Program&&>(prog);
    return ok;
}

static Module gs_module(GsPrim in, GsPrim out, uint16_t max) {
    Module m;
    m.stage = Stage::kGeometry, m.gs_in = in, m.gs_out = out, m.gs_max_vertices = max;
    return m;
}

// Every input vertex passed through, with all kinds of outputs
static Module gs_pass(GsPrim in, GsPrim out) {
    const uint32_t nv = ir::gs_prim_vertices(in);
    Module m = gs_module(in, out, uint16_t(nv));
    const uint32_t p = m.input(Sem::kPosition), a = m.input(Sem::kGeneric, 2), c = m.input(Sem::kColor, 0), id = m.input(Sem::kPrimitiveId);
    const uint32_t ps = m.input(Sem::kPointSize);
    const uint32_t op = m.output(Sem::kPosition), oa = m.output(Sem::kGeneric, 0), oc = m.output(Sem::kColor, 0), oi = m.output(Sem::kPrimitiveId);
    const uint32_t ol = m.output(Sem::kLayer), os = m.output(Sem::kPointSize), od = m.output(Sem::kClipDist, 0);
    for (uint32_t v = 0; v < nv; ++v) {
        m.emit(Op::kMov, ir::odst(op), gsrc(p, v));
        m.emit(Op::kMul, ir::odst(oa), gsrc(a, v), gsrc(a, (v + 1) % nv));
        m.emit(Op::kMov, ir::odst(oc), gsrc(c, v));
        m.emit(Op::kIAdd, ir::odst(oi), rep(gsrc(id, 0), 0), immu(m, v, v, v, v));
        m.emit(Op::kMov, ir::odst(ol), rep(gsrc(id, 0), 0));
        m.emit(Op::kMov, ir::odst(os), rep(gsrc(ps, v), 0));
        m.emit(Op::kMov, ir::odst(od), gsrc(p, v));
        m.emit(Op::kEmit);
    }
    m.emit(Op::kEndPrim);
    return m;
}

// Fixed number of strips of len vertices each, and code after the last one
static Module gs_strips(uint32_t strips, uint32_t len, uint16_t max) {
    Module m = gs_module(GsPrim::kPoints, GsPrim::kTriangles, max);
    const uint32_t p = m.input(Sem::kPosition), op = m.output(Sem::kPosition), oa = m.output(Sem::kGeneric, 1);
    for (uint32_t s = 0; s < strips; ++s) {
        for (uint32_t k = 0; k < len; ++k) {
            m.emit(Op::kAdd, ir::odst(op), gsrc(p, 0), imm4(m, float(s), float(k), 0, 0));
            m.emit(Op::kMov, ir::odst(oa), immu(m, s, k, 7, 8));
            m.emit(Op::kEmit);
        }
        m.emit(Op::kEndPrim);
    }
    m.emit(Op::kMov, ir::odst(op), imm4(m, 1, 2, 3, 4));
    return m;
}

// A loop of n = base + input vertices, with the strip ended after every per of them; lanes differ in both
static Module gs_loop(uint16_t max, uint32_t base, uint32_t per, GsPrim out, bool indexed) {
    Module m = gs_module(GsPrim::kTriangles, out, max);
    const uint32_t p = m.input(Sem::kPosition), a = m.input(Sem::kGeneric, 7), op = m.output(Sem::kPosition), oa = m.output(Sem::kGeneric, 1);
    const uint32_t t = m.temp(4);
    m.emit(Op::kMov, ir::rdst(t), immu(m, 0, 0, 0, 0)); // i, vertices in the strip, vertex index
    m.emit(Op::kIAdd, ir::rdst(t + 1), gsrc(a, 1), immu(m, base, per, 0, 0));
    m.emit(Op::kLoop);
    m.emit(Op::kUGe, ir::rdst(t + 2, 1), rep(ir::rsrc(t), 0), rep(ir::rsrc(t + 1), 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 0));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    ir::Src v = gsrc(p, 0);
    if (indexed) v.rel = t, v.rel_comp = 2;
    m.emit(Op::kU2F, ir::rdst(t + 3), ir::rsrc(t));
    m.emit(Op::kAdd, ir::odst(op), v, ir::rsrc(t + 3));
    m.emit(Op::kMov, ir::odst(oa), ir::rsrc(t));
    m.emit(Op::kEmit);
    m.emit(Op::kIAdd, ir::rdst(t, 3), ir::rsrc(t), immu(m, 1, 1, 0, 0));
    m.emit(Op::kUMod, ir::rdst(t, 4), rep(ir::rsrc(t), 0), immu(m, 3, 3, 3, 3));
    m.emit(Op::kUGe, ir::rdst(t + 2, 1), rep(ir::rsrc(t), 1), rep(ir::rsrc(t + 1), 1));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 0));
    m.emit(Op::kEndPrim);
    m.emit(Op::kMov, ir::rdst(t, 2), immu(m, 0, 0, 0, 0));
    m.emit(Op::kEndIf);
    m.emit(Op::kEndLoop);
    return m;
}

// Points to streams in turn, outside of control flow
static Module gs_stream_points(uint32_t n, uint16_t max, uint32_t streams) {
    Module m = gs_module(GsPrim::kPoints, GsPrim::kPoints, max);
    const uint32_t p = m.input(Sem::kPosition), op = m.output(Sem::kPosition), oa = m.output(Sem::kGeneric, 1);
    for (uint32_t k = 0; k < n; ++k) {
        const uint8_t to = uint8_t((k * 7 + k / 5 + 1) % streams);
        m.emit(Op::kAdd, ir::odst(op), gsrc(p, 0), imm4(m, float(k), 1, 0, 0));
        m.emit(Op::kMov, ir::odst(oa), immu(m, k, to, 7, 8));
        m.emit(Op::kEmit).unit = to;
        if (k % 3 == 0) m.emit(Op::kEndPrim).unit = to;
    }
    return m;
}

// A loop of base + input vertices whose stream is index & 3, a branch for each
static Module gs_stream_loop(uint16_t max, uint32_t base, uint8_t runs) {
    Module m = gs_module(GsPrim::kTriangles, GsPrim::kPoints, max);
    m.gs_invocations = runs;
    const uint32_t p = m.input(Sem::kPosition), a = m.input(Sem::kGeneric, 7), op = m.output(Sem::kPosition), oa = m.output(Sem::kGeneric, 1);
    const uint32_t t = m.temp(3);
    m.emit(Op::kMov, ir::rdst(t), immu(m, 0, 0, 0, 0));
    m.emit(Op::kIAdd, ir::rdst(t + 1), gsrc(a, 1), immu(m, base, 0, 0, 0));
    if (runs > 1) { // the first invocations start at other streams and output other counts
        const uint32_t inv = m.input(Sem::kInvocationId);
        m.emit(Op::kIAdd, ir::rdst(t, 2), ir::rsrc(t), rep(gsrc(inv, 0), 0));
        m.emit(Op::kIAdd, ir::rdst(t + 1), ir::rsrc(t + 1), rep(gsrc(inv, 0), 0));
    }
    m.emit(Op::kLoop);
    m.emit(Op::kUGe, ir::rdst(t + 2, 1), rep(ir::rsrc(t), 0), rep(ir::rsrc(t + 1), 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 0));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kMov, ir::odst(op), gsrc(p, 1));
    m.emit(Op::kMov, ir::odst(oa), ir::rsrc(t));
    for (uint32_t s = 0; s < 4; ++s) {
        m.emit(Op::kAnd, ir::rdst(t + 2, 2), rep(ir::rsrc(t), 1), immu(m, 3, 3, 3, 3));
        m.emit(Op::kIEq, ir::rdst(t + 2, 1), rep(ir::rsrc(t + 2), 1), immu(m, s, s, s, s));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 0));
        m.emit(Op::kEmit).unit = uint8_t(s);
        m.emit(Op::kEndPrim).unit = uint8_t(s);
        m.emit(Op::kEndIf);
    }
    m.emit(Op::kIAdd, ir::rdst(t, 3), ir::rsrc(t), immu(m, 1, 1, 0, 0));
    m.emit(Op::kEndLoop);
    return m;
}

// Vertices and strip ends in branches, and a return inside of one
static Module gs_branches(bool ret) {
    Module m = gs_module(GsPrim::kLinesAdj, GsPrim::kLines, 6);
    const uint32_t p = m.input(Sem::kPosition), a = m.input(Sem::kGeneric, 3), op = m.output(Sem::kPosition), t = m.temp(1);
    m.emit(Op::kEndPrim); // without a vertex
    for (uint32_t v = 0; v < 4; ++v) {
        m.emit(Op::kSgt, ir::rdst(t), gsrc(a, v), imm4(m, 0, 0.5f, 0, 1));
        m.emit(Op::kMov, ir::odst(op), gsrc(p, v));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t), 0));
        m.emit(Op::kEmit);
        m.emit(Op::kElse);
        m.emit(Op::kAdd, ir::odst(op, 3), gsrc(p, v), gsrc(a, v));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t), 2));
        m.emit(Op::kEmit);
        m.emit(Op::kEndIf);
        m.emit(Op::kIf, {}, rep(ir::rsrc(t), 1));
        m.emit(Op::kEndPrim);
        m.emit(Op::kEndIf);
        m.emit(Op::kEndIf);
        if (ret && v == 1) {
            m.emit(Op::kIf, {}, rep(ir::rsrc(t), 3));
            m.emit(Op::kRet);
            m.emit(Op::kEndIf);
        }
        m.emit(Op::kEmit);
    }
    return m;
}

// More input vec4s than are kept in registers, constants and a texture
static Module gs_many_inputs(uint32_t n) {
    Module m = gs_module(GsPrim::kTrianglesAdj, GsPrim::kTriangles, 3);
    m.cbuf(0, 4), m.sampler(5, TexTarget::k2D);
    const uint32_t op = m.output(Sem::kPosition), oa = m.output(Sem::kGeneric, 0), t = m.temp(2);
    std::vector<uint32_t> in;
    for (uint32_t i = 0; i < n; ++i) in.push_back(m.input(Sem::kGeneric, uint8_t(i + 8)));
    for (uint32_t k = 0; k < 3; ++k) {
        m.emit(Op::kMov, ir::rdst(t), ir::csrc(0, k));
        for (uint32_t i = 0; i < n; ++i) m.emit(Op::kMad, ir::rdst(t), gsrc(in[i], k * 2), ir::csrc(0, 3), ir::rsrc(t));
        m.emit(Op::kMov, ir::odst(op), ir::rsrc(t));
        m.emit(Op::kTxl, ir::odst(oa), ir::rsrc(t), imm4(m, 1, 1, 1, 1)).unit = 5;
        m.emit(Op::kEmit);
    }
    return m;
}

// Nothing is output
static Module gs_silent(bool dynamic, uint16_t max) {
    Module m = gs_module(GsPrim::kPoints, GsPrim::kPoints, max);
    const uint32_t p = m.input(Sem::kPosition), op = m.output(Sem::kPosition), t = m.temp(1);
    m.emit(Op::kMov, ir::odst(op), gsrc(p, 0));
    if (!dynamic) return m;
    m.emit(Op::kSgt, ir::rdst(t, 1), gsrc(p, 0), imm4(m, 5, 5, 5, 5));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t), 0));
    m.emit(Op::kEmit);
    m.emit(Op::kEndIf);
    return m;
}

// Runs of one primitive: a strip per invocation, vertices chosen by its id
static Module gs_instanced(GsPrim in, uint8_t runs, bool indexed) {
    Module m = gs_module(in, GsPrim::kTriangles, 3);
    m.gs_invocations = runs;
    const uint32_t p = m.input(Sem::kPosition), a = m.input(Sem::kGeneric, 2), inv = m.input(Sem::kInvocationId), nv = ir::gs_prim_vertices(in);
    const uint32_t id = m.input(Sem::kPrimitiveId), op = m.output(Sem::kPosition), oa = m.output(Sem::kGeneric, 0), ol = m.output(Sem::kLayer), t = m.temp(2);
    const uint32_t ow = m.output(Sem::kViewport);
    m.emit(Op::kMov, ir::rdst(t), rep(gsrc(inv, 0), 0));
    for (uint32_t v = 0; v < 3; ++v) {
        ir::Src s = gsrc(a, indexed ? 0 : v % nv);
        m.emit(Op::kUMod, ir::rdst(t + 1), ir::rsrc(t), immu(m, nv, nv, nv, nv));
        if (indexed) s.rel = t + 1, s.rel_comp = 1;
        m.emit(Op::kMov, ir::odst(oa), s);
        m.emit(Op::kMov, ir::odst(op), gsrc(p, v % nv));
        m.emit(Op::kIAdd, ir::odst(ol), rep(gsrc(id, 0), 0), ir::rsrc(t));
        m.emit(Op::kAnd, ir::odst(ow), ir::rsrc(t), immu(m, 15, 15, 15, 15));
        m.emit(Op::kEmit);
    }
    return m;
}

// Layer and viewport index from a vertex shader, with the point size in the same header
static Module vp_layer(bool psize) {
    Module m;
    const uint32_t a = m.input(Sem::kGeneric, 0), id = m.input(Sem::kInstanceId), t = m.temp();
    m.emit(Op::kMov, ir::odst(m.output(Sem::kPosition)), ir::isrc(a));
    m.emit(Op::kUShr, ir::rdst(t), rep(ir::isrc(id), 0), immu(m, 4, 4, 4, 4));
    m.emit(Op::kMov, ir::odst(m.output(Sem::kLayer), 1), ir::rsrc(t));
    m.emit(Op::kAnd, ir::odst(m.output(Sem::kViewport), 1), rep(ir::isrc(id), 0), immu(m, 15, 15, 15, 15));
    if (psize) m.emit(Op::kMov, ir::odst(m.output(Sem::kPointSize), 1), rep(ir::isrc(a), 2));
    m.emit(Op::kMov, ir::odst(m.output(Sem::kGeneric, 0)), ir::isrc(a));
    return m;
}

static Module fp_layer() {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t l = m.input(Sem::kLayer), id = m.input(Sem::kPrimitiveId), o = m.output(Sem::kColor);
    const uint32_t v = m.input(Sem::kViewport);
    m.inputs[l].interp = m.inputs[id].interp = m.inputs[v].interp = Interp::kFlat;
    m.emit(Op::kI2F, ir::odst(o, 1), rep(ir::isrc(l), 0));
    m.emit(Op::kMov, ir::odst(o, 2), rep(ir::isrc(id), 0));
    m.emit(Op::kI2F, ir::odst(o, 4), rep(ir::isrc(v), 0));
    return m;
}

static void geometry(const RunOpts& o, const std::vector<uint8_t>* cb) {
    char n[48];
    eu::Program p;
    for (const GsPrim in : {GsPrim::kPoints, GsPrim::kLines, GsPrim::kLinesAdj, GsPrim::kTriangles, GsPrim::kTrianglesAdj}) {
        std::snprintf(n, sizeof(n), "gs_pass%u", unsigned(in));
        diff_gs(n, gs_pass(in, GsPrim::kTriangles), 8, o, nullptr, &p);
        CHECK(p.gs_fixed && !p.gs_ctl_hwords && p.gs_prim_id && p.layer && p.point_size && p.clip_mask == 0xf, "%s info", n);
    }
    for (const uint32_t s : {1u, 2u, 7u, 40u}) {
        std::snprintf(n, sizeof(n), "gs_strips%u", s);
        diff_gs(n, gs_strips(s, 4, uint16_t(s * 4)), 4, o, nullptr, &p);
        CHECK(p.gs_fixed && p.gs_vertices == s * 4 && p.gs_ctl_hwords == (s == 1 ? 0 : 1), "%s info: header %u", n, p.gs_ctl_hwords);
    }
    diff_gs("gs_strips_dropped", gs_strips(3, 4, 9), 4, o);
    for (const uint16_t max : {1, 3, 31, 32, 33, 64, 100, 128, 129, 200, 256, 300})
        for (const uint32_t per : {1u, 3u, 9u}) {
            std::snprintf(n, sizeof(n), "gs_loop%u_%u", max, per);
            RunOpts q = o;
            q.quiet = per != 3;
            diff_gs(n, gs_loop(max, max > 4 ? max - 4u : 0u, per, GsPrim::kTriangles, false), 8, q, nullptr, &p);
            CHECK(!p.gs_fixed && p.gs_ctl_hwords == (max + 255) / 256, "%s info", n);
        }
    diff_gs("gs_loop_points", gs_loop(40, 30, 2, GsPrim::kPoints, false), 8, o, nullptr, &p);
    CHECK(!p.gs_ctl_hwords, "points have no strip ends");
    for (const uint32_t k : {1u, 4u, 16u, 17u, 100u, 130u}) {
        std::snprintf(n, sizeof(n), "gs_streams%u", k);
        diff_gs(n, gs_stream_points(k, uint16_t(k), 4), 4, o, nullptr, &p);
        CHECK(p.gs_fixed && p.gs_streams > 1 && p.gs_ctl_hwords == (k * 2 + 255) / 256, "%s info: header %u", n, p.gs_ctl_hwords);
    }
    diff_gs("gs_streams_dropped", gs_stream_points(20, 18, 2), 4, o);
    for (const uint16_t max : {1, 3, 15, 16, 17, 32, 33, 64, 65, 100, 128, 129, 200, 256, 300}) {
        std::snprintf(n, sizeof(n), "gs_stream_loop%u", max);
        diff_gs(n, gs_stream_loop(max, max > 4 ? max - 4u : 0u, 1), 8, o, nullptr, &p);
        CHECK(!p.gs_fixed && p.gs_streams == 4 && p.gs_ctl_hwords == (max * 2 + 255) / 256, "%s info", n);
    }
    diff_gs("gs_stream_runs", gs_stream_loop(40, 30, 8), 8, o);
    CHECK(g_gs_streamed > 1000, "%u vertices in streams", g_gs_streamed);
    diff_gs("gs_loop_indexed", gs_loop(20, 5, 4, GsPrim::kLines, true), 8, o);
    for (const GsPrim in : {GsPrim::kPoints, GsPrim::kLinesAdj, GsPrim::kTriangles, GsPrim::kTrianglesAdj}) {
        std::snprintf(n, sizeof(n), "gs_runs%u", unsigned(in));
        diff_gs(n, gs_instanced(in, 8, false), 8, o, nullptr, &p);
        CHECK(p.gs_invocations == 8, "%s info", n);
        std::snprintf(n, sizeof(n), "gs_runs_indexed%u", unsigned(in));
        diff_gs(n, gs_instanced(in, 32, true), 8, o);
    }
    diff_gs("gs_branches", gs_branches(false), 48, o);
    diff_gs("gs_branches_ret", gs_branches(true), 48, o);
    diff_gs("gs_inputs4", gs_many_inputs(4), 8, o, cb);
    diff_gs("gs_inputs9", gs_many_inputs(9), 8, o, cb);
    diff_gs("gs_silent", gs_silent(false, 4), 4, o);
    diff_gs("gs_silent_dynamic", gs_silent(true, 4), 4, o);
    diff_gs("gs_silent_max0", gs_silent(true, 0), 4, o);
    RunOpts f = o;
    f.expect_fail = true;
    diff_gs("gs_entry_size", gs_loop(1024, 1, 1, GsPrim::kTriangles, false), 1, f);
}
