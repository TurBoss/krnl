// Gfx6 geometry programs of the intel-xe compiler host test: vertices and stream output against the IR interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static uint32_t g_gs6_streamed, g_gs6_full, g_gs6_verts;
struct Gs6Opts {
    uint32_t type = 0;       // topology of the input primitive for pass-through programs
    bool counted = false;    // must use the temp arrays
};
static Gs6Opts g_gs6;

static bool diff_gs6(const char* name, const Module& m, unsigned trials, const RunOpts& o, const std::vector<uint8_t>* cbufs, eu::Program* info) {
    const char* err = nullptr;
    if (!ir::validate(m, &err)) {
        CHECK(false, "%s: invalid module: %s", name, err);
        return false;
    }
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
    cg.optimize = g_optimize, cg.prev_vue = &vue, cg.gen = g_gen;
    if (g_max_grfs) cg.max_grfs = g_max_grfs;
    err = eu::cg::compile_width(m, cg, 8, prog, &list, true);
    if (o.expect_fail) {
        CHECK(err, "%s: compile expected to fail", name);
        return err != nullptr;
    }
    if (err) {
        CHECK(false, "%s: compile failed: %s", name, err);
        return false;
    }
    ++g_programs, g_insts += prog.insts, g_spilled += prog.spilled != 0;
    scratch_entry(name, m, prog);
    std::vector<uint32_t> code(prog.code.begin(), prog.code.end());
    bool ok = mesa_validate(name, code);
    CHECK(ok, "%s: Mesa validator", name);
    if (hash_only()) return ok;
    if (getenv("XE_CG_DUMP") && !std::strcmp(getenv("XE_CG_DUMP"), name)) {
        std::vector<char> txt(1 << 20);
        disasm(code, txt);
        std::printf("--- %s\n%s", name, txt.data());
    }
    std::vector<eu::Inst> insts(list.begin(), list.end());
    ir::interp::Program* ip = ir::interp::create(m);
    ir::interp::Machine im;
    CHECK(ip && im.bind(ip), "%s: interp bind", name);
    if (!ip) return false;
    im.set_tex(ir_tex, nullptr);
    g_hw.m = &m, g_hw.fs = false;
    Rng rng{0x9e3779b97f4a7c15ull ^ uint64_t(std::strlen(name)) * 0x100000001b3ull};
    std::vector<std::vector<uint8_t>> cb(m.cbufs.size());
    for (size_t b = 0; b < m.cbufs.size(); ++b) {
        cb[b].assign(m.cbufs[b].vec4s * 16, 0);
        if (cbufs && cbufs[b].size()) std::memcpy(cb[b].data(), cbufs[b].data(), std::min(cb[b].size(), cbufs[b].size()));
        im.set_cbuf(m.cbufs[b].binding, cb[b].data(), cb[b].size());
    }
    const uint32_t nv = ir::gs_prim_vertices(m.gs_in), ni = uint32_t(m.inputs.size()), no = uint32_t(m.outputs.size());
    const uint32_t np = m.gs_out == GsPrim::kPoints ? 1 : m.gs_out == GsPrim::kLines ? 2 : 3;
    const uint32_t nd = cg.streams ? uint32_t(cg.streams->size()) : 0;
    CHECK(prog.gs_entry_rows * 4 >= prog.vue_slots && prog.grf_start == 2, "%s: URB entry of %u rows", name, prog.gs_entry_rows);
    for (unsigned trial = 0; trial < trials && ok; ++trial) {
        eusim::Machine sm;
        sm.dispatch = trial & 1 ? 0xff : 0x0f, sm.gs = sm.gfx7 = sm.gfx6 = true, sm.tex = hw_tex, g_hw.rect = prog.rect_mask;
        const uint32_t id = rng.next() & 0xffff, junk = rng.next() & 0xfffffce0u, edges = cg.gs_polygon ? trial & 3 : 3;
        const bool adj = m.gs_in == GsPrim::kTrianglesAdj, odd_in = cg.gs_strip && (adj ? id & 1 : trial / 2 & 1);
        const uint32_t type = cg.gs_pass ? g_gs6.type : !cg.gs_strip ? 4 : adj ? 12 : odd_in ? 13 : 5;
        // place in the payload of vertex v of an odd triangle, as measured on a Sandy Bridge GT2
        auto place = [&](uint32_t v) -> uint32_t {
            constexpr uint8_t kAdj[] = {4, 5, 0, 1, 2, 3}, kLast[] = {1, 0, 2}, kFirst[] = {0, 2, 1};
            return !odd_in ? v : adj ? (cg.pv_first ? v : kAdj[v]) : (cg.pv_first ? kFirst : kLast)[v];
        };
        sm.svbi6 = nd ? rng.next() % 1000 : 0;
        for (uint32_t l = 0; l < 8; ++l) sm.set(0, l, 0x55aa0000u + l), sm.set(1, l, 0x7fc0dead);
        sm.set(0, 1, id), sm.set(0, 2, junk | type | edges << 8);
        sm.scratch_space(g_scratch[2], prog.scratch, 28, g_scratch[2].next_id());
        std::vector<uint32_t> in(ni * nv * 4);
        std::vector<std::vector<uint32_t>> u(nv, std::vector<uint32_t>((2 + vue.size()) * 4 + 8, 0x7fc0dead));
        for (uint32_t i = 0; i < ni; ++i) {
            const ir::Io& io = m.inputs[i];
            for (uint32_t v = 0; v < nv; ++v)
                for (uint32_t c = 0; c < 4; ++c) {
                    uint32_t& x = in[(i * nv + v) * 4 + c];
                    x = io.sem == Sem::kPrimitiveId ? id : io.sem == Sem::kGeneric && io.index == 7 ? rng.next() % 8 : U(rng.f(-2, 2));
                    uint32_t s = 0;
                    if (ir::prim_input(io.sem)) continue;
                    if (io.sem == Sem::kPointSize) {
                        if (c) x = 0;
                        else u[v][3] = x;
                        continue;
                    }
                    if (io.sem == Sem::kPosition) s = 1;
                    else {
                        while (vue[s].sem != io.sem || vue[s].index != io.index) ++s;
                        s += 2;
                    }
                    u[v][s * 4 + c] = x;
                }
        }
        const uint32_t slots = prog.urb_read_regs * 2, at = 2 + prog.push_regs;
        for (uint32_t v = 0; v < nv; ++v)
            for (uint32_t s = 0; s < slots * 4; ++s)
                sm.set(at + (place(v) * slots * 4 + s) / 8, s % 8, s < u[v].size() ? u[v][s] : 0x7fc0dead);
        for (size_t k = 0; k < prog.push.size(); ++k)
            for (size_t b = 0; b < m.cbufs.size(); ++b)
                if (m.cbufs[b].binding == prog.push[k].binding)
                    std::memcpy(sm.g + (2 + k / 2) * 32 + k % 2 * 16, cb[b].data() + prog.push[k].vec4 * 16, 16);
        for (size_t k = 0; k < prog.pull.size(); ++k)
            for (size_t b = 0; b < m.cbufs.size(); ++b)
                if (m.cbufs[b].binding == prog.pull[k]) sm.buf[k] = cb[b];
        GsLane want;
        for (uint32_t r = 0; r < m.gs_invocations; ++r) { // each on its own, in their order
            GsCapture cap;
            cap.m = &m, cap.im = &im;
            im.set_emit(gs_capture, &cap);
            for (uint32_t i = 0; i < ni; ++i)
                for (uint32_t v = 0; v < (ir::prim_input(m.inputs[i].sem) ? 1 : nv); ++v)
                    for (uint32_t c = 0; c < 4; ++c)
                        for (uint32_t l = 0; l < 4; ++l) im.in(i, v)->v[c][l] = m.inputs[i].sem == Sem::kInvocationId ? r : in[(i * nv + v) * 4 + c];
            im.run(0xf, false);
            const uint32_t before = uint32_t(want.verts.size());
            for (const auto& v : cap.lane[0].verts) want.verts.push_back(v);
            for (const uint32_t e : cap.lane[0].ends) want.ends.push_back(before + e);
            want.ends.push_back(uint32_t(want.verts.size()));
        }
        const uint32_t n = uint32_t(want.verts.size());
        // first vertex of every primitive and whether the strip has it turned
        struct Prim {
            uint32_t at;
            bool odd;
        };
        std::vector<Prim> prims;
        std::vector<uint32_t> flags(n);
        auto ends = [&](uint32_t v) { return np == 1 || v + 1 == n || std::find(want.ends.begin(), want.ends.end(), v + 1) != want.ends.end(); };
        for (uint32_t v = 0, pos = 0; v < n; ++v, ++pos) {
            if (v && ends(v - 1)) pos = 0;
            flags[v] = (pos ? 0 : 2) | (ends(v) ? 1 : 0);
            if (pos + 1 >= np) prims.push_back({v + 1 - np, bool((pos + 1 - np) & 1)});
        }
        const uint32_t room = trial % 4 == 3 ? rng.next() % uint32_t(prims.size() * np + 2) : 100000, fit = std::min(room / np, uint32_t(prims.size()));
        if (nd) {
            sm.set(1, 0, 0xbad), sm.set(1, 4, sm.svbi6 + room);
            g_gs6_streamed += fit, g_gs6_full += fit < prims.size();
        }
        sm.run(insts);
        CHECK(sm.error.empty(), "%s trial %u: simulator: %s", name, trial, sm.error.c_str());
        if (!sm.error.empty()) return ir::interp::destroy(ip), false;
        const uint32_t np_all = uint32_t(prims.size());
        CHECK(sm.sync6 == 1 && sm.sync_prims == np_all && sm.sync_sizes == (np_all * np << 16 | np_all), "%s trial %u: FF_SYNC %x for %u of %u",
              name, trial, sm.sync_sizes, sm.sync_prims, np_all);
        std::vector<uint32_t> sent; // vertices expected in the URB
        for (uint32_t v = 0; v < n; ++v)
            if (!cg.gs_polygon || v == 2 || edges & 1) sent.push_back(v);
        const uint32_t got = uint32_t(sm.verts6.size()) - 1;
        CHECK(got == sent.size(), "%s trial %u: %u vertices, ir %zu", name, trial, got, sent.size());
        if (got != sent.size()) {
            ok = false;
            break;
        }
        g_gs6_verts += got;
        for (uint32_t k = 0; k < got; ++k) {
            const uint32_t v = sent[k];
            const uint32_t topo = cg.gs_pass ? type : np == 1 ? 1 : np == 2 ? 3 : 5;
            const uint32_t fl = topo << 2 | (cg.gs_polygon && v == 2 && !(edges & 2) ? flags[v] & 2 : flags[v]);
            CHECK(sm.verts6[k].flags == fl && sm.verts6[k].done, "%s trial %u vertex %u of %u: flags %x, not %x", name, trial, v, n, sm.verts6[k].flags, fl);
            ok &= sm.verts6[k].flags == fl;
            for (uint32_t oi = 0; oi < no; ++oi) {
                const ir::Io& io = m.outputs[oi];
                uint32_t slot = 0, a = 0;
                const bool one = io.sem == Sem::kPointSize || io.sem == Sem::kLayer;
                if (io.sem == Sem::kPosition) slot = 1;
                else if (one) a = io.sem == Sem::kLayer ? 1 : 3;
                else {
                    while (slot < prog.vue.size() && (prog.vue[slot].sem != io.sem || prog.vue[slot].index != io.index)) ++slot;
                    slot += 2;
                }
                for (uint32_t c = 0; c < (one ? 1 : 4); ++c) {
                    const uint32_t w = want.verts[v][oi * 4 + c], h = sm.verts6[k].data[slot * 4 + a + c];
                    if (sm.verts6[k].set[slot * 4 + a + c] && close_bits(w, h, o.rel, o.exact)) continue;
                    CHECK(false, "%s trial %u vertex %u: %s %u.%c: ir %08x hw %08x", name, trial, v, sem_name(io.sem), io.index, "xyzw"[c], w, h);
                    ok = false;
                }
            }
        }
        // stream output: whole primitives in order, every element written once
        CHECK(sm.streamed6 == (nd ? fit : 0) && sm.stream6.size() == size_t(nd) * fit * np, "%s trial %u: %u primitives in %zu writes, not %u", name,
              trial, sm.streamed6, sm.stream6.size(), fit);
        if (sm.stream6.size() != size_t(nd) * fit * np) ok = false;
        for (uint32_t p = 0; p < fit && ok && nd; ++p)
            for (uint32_t v = 0; v < np; ++v) {
                const bool odd = cg.gs_pass ? type == 13 : prims[p].odd;
                // GL order: (1, 0, 2) keeps the last vertex in its place, (0, 2, 1) the first
                const uint32_t to = !odd || np < 3 ? v : cg.pv_first ? (v == 0 ? 0 : 3 - v) : v == 2 ? 2 : 1 - v;
                for (uint32_t j = 0; j < nd; ++j) {
                    const eu::StreamOut& e = (*cg.streams)[j];
                    uint32_t oi = 0, hits = 0;
                    while (oi < no && (m.outputs[oi].sem != e.sem || m.outputs[oi].index != e.index)) ++oi;
                    for (const auto& s : sm.stream6) {
                        if (s.bti != eu::kBtStream + j || s.index != sm.svbi6 + p * np + to) continue;
                        ++hits;
                        for (uint32_t c = 0; c + e.first < 4; ++c) {
                            const uint32_t w = oi < no ? want.verts[prims[p].at + v][oi * 4 + e.first + c] : 0;
                            const bool same = close_bits(w, s.data[c], o.rel, o.exact);
                            CHECK(same, "%s trial %u primitive %u vertex %u stream %u.%u: ir %08x hw %08x", name, trial, p, v, j, c, w, s.data[c]);
                            ok &= same;
                        }
                    }
                    CHECK(hits == 1, "%s trial %u primitive %u vertex %u stream %u: %u writes", name, trial, p, v, j, hits);
                    ok &= hits == 1;
                }
            }
    }
    if (!o.quiet && !g_max_grfs && g_optimize)
        std::printf("  %-28s gs     insts %4u push %2u entry rows %u scratch %u streams %u%s\n", name, prog.insts, prog.push_regs, prog.gs_entry_rows,
                    prog.scratch, nd, ok ? "" : "  MISMATCH");
    ir::interp::destroy(ip);
    if (info) *info = static_cast<eu::Program&&>(prog);
    return ok;
}
