// Tessellation of Haswell; part of hsw_test.cc
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

constexpr UrbRows kMost{10, 305, 10, 409}; // of programs within the announced limits, see largest()

// URB of every GT with every set of entry sizes: stages in order inside of it, the limits of 3DSTATE_URB_*, and the semaphores
// behind the last entry of the control shader
void urb_splits(const Device& d) {
    uint32_t splits = 0, refused = 0, least[3] = {~0u, ~0u, ~0u};
    for (uint32_t gt = 1; gt <= 3; ++gt) {
        const uint32_t one = gt == 1;
        const UrbLimits l{64u << gt, one ? 16u : gt == 2 ? 16u : 32u, one ? 32u : 64u, one ? 640u : 1664u, 2, one ? 256u : 640u,
                          1, one ? 64u : 128u, 10, one ? 384u : 960u, 1024};
        for (uint32_t vs = 8; vs <= 10; ++vs)
            for (uint32_t ds = 8; ds <= 10; ++ds)
                for (uint32_t hs = 1; hs <= kMaxGsRows; ++hs)
                    for (uint32_t gs : {0u, 1u, 8u, 9u, 64u, 257u, 409u, 512u}) {
                        const UrbRows rows{vs, hs, ds, gs};
                        const UrbSplit u = urb_split(l, rows);
                        ++splits;
                        uint32_t need = 0;
                        const auto chunks = [](uint32_t n, uint32_t r, uint32_t more) { return (((r < 9 ? (n + 7) & ~7u : n) * r * 64) + more + 8191) / 8192; };
                        need = chunks(l.vs_min, vs, 0) + chunks(1, hs, 1024) + chunks(10, ds, 0) + (gs ? chunks(l.gs_min, gs, 0) : 0);
                        CHECK(u.fits == (need <= (l.kb - l.push_kb) / 8));
                        CHECK(u.fits || vs > kMost.vs || hs > kMost.hs || ds > kMost.ds || gs > kMost.gs);
                        if (!u.fits) { ++refused; continue; }
                        const auto end = [](uint32_t start, uint32_t n, uint32_t r) { return start * 8192 + n * r * 64; };
                        const uint32_t sem = u.semaphores * 64;
                        CHECK(u.vs_start * 8 == l.push_kb && end(u.vs_start, u.vs, vs) <= u.hs_start * 8192);
                        CHECK(end(u.hs_start, u.hs, hs) <= sem && sem + 1024 <= u.ds_start * 8192 && !(sem & 63));
                        CHECK(end(u.ds_start, u.ds, ds) <= (gs ? u.gs_start * 8192 : l.kb * 1024));
                        if (gs) CHECK(end(u.gs_start, u.gs, gs) <= l.kb * 1024 && u.gs >= l.gs_min && u.gs <= l.gs_max);
                        CHECK(u.vs >= l.vs_min && u.vs <= l.vs_max && u.hs >= 1 && u.hs <= (gt == 1 ? 64u : 128u));
                        CHECK(u.ds >= 10 && u.ds <= (gt == 1 ? 384u : 960u));
                        CHECK((vs >= 9 || !(u.vs & 7)) && (hs >= 9 || !(u.hs & 7)) && (ds >= 9 || !(u.ds & 7)) && (!gs || gs >= 9 || !(u.gs & 7)));
                        least[0] = std::min(least[0], u.vs), least[1] = std::min(least[1], u.hs), least[2] = std::min(least[2], u.ds);
                    }
    }
    std::printf("%u URB splits, %u do not fit, least entries %u %u %u\n", splits, refused, least[0], least[1], least[2]);
}

S::Module control(uint32_t vertices, bool stores, bool spill) {
    S::Module m;
    m.stage = S::Stage::kTessCtrl, m.patch_vertices = static_cast<uint8_t>(vertices);
    const uint32_t ip = m.input(S::Sem::kPosition), op = m.output(S::Sem::kPosition), id = m.input(S::Sem::kInvocationId, 0, S::Interp::kFlat);
    const uint32_t a = m.temp();
    m.emit(S::Op::kMov, S::rdst(a), S::isrc(id));
    S::Src in = S::isrc(ip);
    in.rel = static_cast<uint16_t>(a), in.rel_comp = 0;
    if (spill) { // more values than registers, all in use at the end
        std::vector<uint32_t> t;
        for (uint32_t k = 0; k < 150; ++k) {
            t.push_back(m.temp());
            m.emit(S::Op::kAdd, S::rdst(t[k]), k ? S::rsrc(t[k - 1]) : in, S::msrc(m.imm_f(static_cast<float>(k), 1, 2, 3)));
        }
        const uint32_t sum = m.temp();
        m.emit(S::Op::kMov, S::rdst(sum), in);
        for (uint32_t k = 0; k < 150; ++k) m.emit(S::Op::kMul, S::rdst(sum), S::rsrc(sum), S::rsrc(t[149 - k]));
        S::Dst o = S::odst(op);
        o.rel = static_cast<uint16_t>(a), o.rel_comp = 0;
        m.emit(S::Op::kMov, o, S::rsrc(sum));
    } else {
        S::Dst o = S::odst(op);
        o.rel = static_cast<uint16_t>(a), o.rel_comp = 0;
        m.emit(S::Op::kMov, o, in);
    }
    m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kTessOuter)), S::msrc(m.imm_f(3, 4, 5, 6)));
    m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kTessInner), 3), S::msrc(m.imm_f(2, 7, 0, 0)));
    if (stores) add_stores(m);
    return m;
}

S::Module evaluation(uint32_t k, bool stores) {
    S::Module m;
    m.stage = S::Stage::kTessEval;
    m.domain = static_cast<S::Domain>(k % 3), m.spacing = static_cast<S::Spacing>(k / 3 % 3), m.ccw = k / 9 & 1, m.point_mode = k / 18 & 1;
    const uint32_t ip = m.input(S::Sem::kPosition), c = m.input(S::Sem::kTessCoord), t = m.temp();
    S::Src v = S::isrc(ip);
    v.buf = 0;
    m.emit(S::Op::kMul, S::rdst(t), v, S::isrc(c));
    m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kPosition)), S::rsrc(t));
    if (stores) add_stores(m);
    return m;
}

// Every domain, spacing, winding and point mode, with and without a geometry shader, stores and scratch memory
void tessellation(Device& d) {
    uint32_t cases = 0, spilled = 0;
    const bool gt1 = d.chip->gt == 1;
    for (uint32_t k = 0; k < 36 * 8; ++k) {
        const bool geom = k / 36 & 1, hw = k / 36 & 2, dw = k / 36 & 4, spill = k % 36 == 7;
        const uint32_t out = 1 + k % 32, in = 1 + k * 7 % 32;
        S::Module vs = stage(S::Stage::kVertex, false), fs = stage(S::Stage::kFragment, false), gs = stage(S::Stage::kGeometry, false);
        S::Module hs = control(out, hw, spill), ds = evaluation(k % 36, dw);
        const bool lines = ds.domain == S::Domain::kIsolines, tri = ds.domain == S::Domain::kTriangles;
        gs.gs_in = ds.point_mode ? S::GsPrim::kPoints : lines ? S::GsPrim::kLines : S::GsPrim::kTriangles;
        if (geom && (ds.point_mode || lines)) continue; // the program reads three vertices
        P::State st;
        st.vs = d.pipe_shader_create(&d, vs), st.fs = d.pipe_shader_create(&d, fs), st.vs_ir = &vs, st.fs_ir = &fs;
        st.tcs = d.pipe_shader_create(&d, hs), st.tes = d.pipe_shader_create(&d, ds), st.tcs_ir = &hs, st.tes_ir = &ds;
        if (geom) st.gs = d.pipe_shader_create(&d, gs), st.gs_ir = &gs;
        CHECK(st.vs && st.fs && st.tcs && st.tes && (st.gs || !geom));
        st.patch_vertices = static_cast<uint8_t>(in);
        st.ncolor = 1;
        st.color[0] = {.mem = {4u << 20, 256 * 256 * 4}, .width = 256, .height = 256, .pitch = 1024, .fmt = abi::PipeFmt::kB8G8R8A8Unorm};
        st.vp = {0, 0, 256, 256, 0, 1};
        st.vb[0] = {.mem = {6u << 20, 4096}, .stride = 16};
        st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.nattrib = 1;
        for (uint32_t s : {P::kStageTcs, P::kStageTes}) {
            st.gfx_sbuf[s][2] = {(20u + s) << 20, 4096};
            P::Image& i = st.gfx_img[s][1];
            i.tex.fmt = abi::PipeFmt::kR32Uint, i.tex.target = abi::PipeTexTarget::k2D, i.tex.width = i.tex.height = 64, i.tex.levels = 1;
            i.tex.mem = {(28u + s) << 20, 64 * 64 * 4};
        }
        P::Draw dr;
        dr.count = 2 * in, dr.prim = abi::PipePrim::kPatches;
        const size_t first = g_batch_at.size();
        d.pipe_reason = nullptr;
        // a draw without the stages behind it: everything off again
        P::State plain = st;
        plain.tcs = plain.tes = nullptr, plain.tcs_ir = plain.tes_ir = nullptr;
        P::Draw tris;
        tris.count = 3;
        const bool ok = d.pipe_draw_supported(&d, st, dr) && d.pipe_draw(&d, st, dr) && d.pipe_draw(&d, plain, tris) && draws_submit(d);
        if (!ok) std::printf("case %u: %s\n", k, d.pipe_reason ? d.pipe_reason : "no reason");
        CHECK(ok);
        if (!ok) return;
        const uint32_t *urb[4] = {}, *clear = nullptr, *prim = nullptr, *h = nullptr, *t = nullptr, *e = nullptr, *g = nullptr;
        uint64_t state = 0;
        uint32_t bt[2] = {}, drawn = 0, clears = 0;
        bool stalled = false;
        for (size_t at = first; at < g_batch_at.size(); ++at) {
            if (!parse(g_batch_at[at]).draws) continue;
            const uint32_t *c = mem_at(g_batch_at[at]), *now[4] = {};
            uint32_t tab[2] = {};
            for (uint32_t len; c[0] != 0x05000000u; c += len) {
                const uint32_t w = c[0];
                len = w >> 23 == 0x19 ? 2 : w >> 29 == 0 ? (w >> 23 < 0x10 ? 1 : (w & 0x3f) + 2) : w >> 16 == 0x6904 || (w >> 27) == 13 ? 1 : (w & 0xff) + 2;
                if (w >> 16 == 0x6101) state = c[2] & ~0xfffu;
                if (w >> 16 == 0x7a00 && c[1] & 1u << 20) stalled = true;
                if (w >> 16 >= 0x7830 && w >> 16 <= 0x7833) urb[(w >> 16) - 0x7830] = c;
                if (w >> 23 == 0x19) {
                    ++clears, clear = c;
                    CHECK(stalled && urb[1] && !now[0]); // pipeline flushed, before the draws
                }
                if (w >> 16 == 0x781b) now[0] = c;
                if (w >> 16 == 0x781c) now[1] = c;
                if (w >> 16 == 0x781d) now[2] = c;
                if (w >> 16 == 0x7811) now[3] = c;
                if (w >> 16 == 0x7827) tab[0] = c[1];
                if (w >> 16 == 0x7828) tab[1] = c[1];
                if (w >> 16 != 0x7b00) continue;
                if (++drawn == 1) {
                    h = now[0], t = now[1], e = now[2], g = now[3], prim = c, bt[0] = tab[0], bt[1] = tab[1];
                } else {
                    CHECK(now[0] && !(now[0][2] >> 31) && !(now[1][1] & 1) && !(now[2][5] & 1)); // all three off
                }
            }
        }
        CHECK(drawn == 2 && clears >= 1 && h && t && e && g && prim && urb[1] && urb[2]);
        if (!h || !t || !e || !g || !prim || !clear) return;
        if (std::getenv("SHOW")) std::printf("case %u: hs %08x %08x %08x %08x %08x %08x te %08x ds %08x %08x %08x %08x clear %08x\n", k, h[1], h[2], h[3], h[4], h[5], h[6], t[1], e[2], e[3], e[4], e[5], clear[1]);
        CHECK((prim[1] & 0x3f) == 0x20 + in - 1);
        // enabled, statistics, an instance for each pair of vertices, handles instead of data
        CHECK((h[2] >> 31) && (h[2] >> 29 & 1) && (h[2] & 15) == (out + 1) / 2 - 1 && (h[1] & 0xff) == (gt1 ? 69u : 255u));
        CHECK((h[5] >> 24 & 1) && !(h[5] >> 11 & 0x3f) && (h[5] >> 19 & 0x1f) == 5);
        CHECK((h[5] >> 25 & 1) == hw && (e[2] >> 14 & 1) == dw);
        // the semaphores lie behind the entries, and the clear has their place
        const uint32_t row = h[6] & 0x1fff, entries = urb[1][1] & 0xffff, size = (urb[1][1] >> 16 & 0x1ff) + 1, start = urb[1][1] >> 25;
        CHECK(entries && entries <= (gt1 ? 64u : 128u) && row * 64 + 1024 <= (gt1 ? 128u : 256u) << 10 && row * 64 >= start * 8192 + entries * size * 64 && row * 64 + 1024 <= (urb[2][1] >> 25) * 8192);
        CHECK(clear[1] == (32u << 16 | row * 2));
        CHECK((t[1] & 1) && (t[1] >> 4 & 3) == (lines ? 2u : tri ? 1u : 0u));
        const uint32_t spacing[] = {0, 1, 2};
        CHECK((t[1] >> 12 & 3) == spacing[ds.spacing == S::Spacing::kEqual ? 0 : ds.spacing == S::Spacing::kFractionalOdd ? 1 : 2]);
        CHECK((t[1] >> 8 & 3) == (ds.point_mode ? 0u : lines ? 1u : ds.ccw ? 2u : 3u) && as_float(t[2]) == 63 && as_float(t[3]) == 64);
        CHECK((e[5] & 1) && (e[5] >> 2 & 1) == tri && (e[5] >> 10 & 1) && (e[5] >> 21 & 0x1ff) == (gt1 ? 69u : 279u) && (e[4] >> 11 & 0x7f) >= 1);
        CHECK((g[5] & 1) == geom);
        if (h[4] & 15) ++spilled;
        CHECK(!(h[4] >> 4) && bool(h[4] & 15) == spill);
        for (uint32_t s = 0; s < 2; ++s)
            if (s ? dw : hw) {
                Found f;
                f.state = state, f.bt[0] = bt[s];
                const uint32_t which = s ? P::kStageTes : P::kStageTcs;
                check_table(d, f, 0, st.gfx_sbuf[which][2], st.gfx_img[which][1]);
            }
        ++cases;
    }
    std::printf("GT%u: %u draws with tessellation, %u with scratch memory\n", d.chip->gt, cases, spilled);
}

// Output of one component; slots are what counts in the URB, components are what the limits count
void scalar_out(S::Module& m, S::Sem sem, uint8_t index, uint8_t mask, uint32_t rel, uint32_t& comps) {
    const uint32_t o = m.output(sem, index);
    m.outputs[o].mask = mask;
    S::Dst d = S::odst(o);
    d.mask = mask;
    if (rel != ~0u) d.rel = static_cast<uint16_t>(rel), d.rel_comp = 0;
    m.emit(S::Op::kMov, d, S::msrc(m.imm_f(1, 1, 1, 1)));
    comps += static_cast<uint32_t>(__builtin_popcount(mask));
}

// Everything a vertex can have: all generics with one component, and all built-ins; 5 clip and 3 cull distances take most slots
uint32_t full_vertex(S::Module& m, uint32_t generics, uint32_t rel) {
    uint32_t comps = 0;
    scalar_out(m, S::Sem::kPosition, 0, 15, rel, comps), scalar_out(m, S::Sem::kPointSize, 0, 1, rel, comps);
    scalar_out(m, S::Sem::kClipDist, 0, 15, rel, comps), scalar_out(m, S::Sem::kClipDist, 1, 1, rel, comps);
    scalar_out(m, S::Sem::kCullDist, 0, 7, rel, comps);
    for (uint32_t k = 0; k < generics; ++k) scalar_out(m, S::Sem::kGeneric, static_cast<uint8_t>(k), 1, rel, comps);
    return comps;
}

// Draws at all announced maxima at once, in the packing that needs most of the URB: no draw may be refused
void largest(Device& d, const abi::PipeCaps& c) {
    UrbRows most{0, 0, 0, 0};
    uint32_t draws = 0;
    S::Module vs = stage(S::Stage::kVertex, false), fs = stage(S::Stage::kFragment, false), hs, ds;
    (void)full_vertex(vs, c.max_varyings, ~0u);
    hs.stage = S::Stage::kTessCtrl, hs.patch_vertices = static_cast<uint8_t>(c.max_patch_vertices);
    const uint32_t id = hs.input(S::Sem::kInvocationId, 0, S::Interp::kFlat), a = hs.temp();
    hs.emit(S::Op::kMov, S::rdst(a), S::isrc(id));
    uint32_t patch = 0;
    const uint32_t vertex = full_vertex(hs, c.max_tess_vec4s, a);
    for (uint32_t k = 0; k < c.max_patch_vec4s; ++k) scalar_out(hs, S::Sem::kPatch, static_cast<uint8_t>(k), 15, ~0u, patch);
    CHECK(vertex * c.max_patch_vertices + patch <= c.max_tess_total_vec4s * 4);
    hs.emit(S::Op::kMov, S::odst(hs.output(S::Sem::kTessOuter)), S::msrc(hs.imm_f(3, 4, 5, 6)));
    hs.emit(S::Op::kMov, S::odst(hs.output(S::Sem::kTessInner)), S::msrc(hs.imm_f(2, 7, 1, 1)));
    ds.stage = S::Stage::kTessEval;
    (void)full_vertex(ds, c.max_tess_vec4s, ~0u);
    // The geometry shader has as many vertices as its components allow, with each number of them
    for (uint32_t domain = 0; domain < 3; ++domain)
        for (uint32_t k = 0; k <= c.max_gs_outputs; ++k) {
            ds.domain = static_cast<S::Domain>(domain);
            S::Module gs;
            gs.stage = S::Stage::kGeometry, gs.gs_out = S::GsPrim::kTriangles;
            gs.gs_in = domain == static_cast<uint32_t>(S::Domain::kIsolines) ? S::GsPrim::kLines : S::GsPrim::kTriangles;
            uint32_t n = k ? c.max_gs_vec4s * 4 / k : c.max_gs_vertices;
            if (n > c.max_gs_vertices) n = c.max_gs_vertices;
            gs.gs_max_vertices = static_cast<uint16_t>(n);
            for (uint32_t v = 0; v < n; ++v) {
                uint32_t comps = 0;
                for (uint32_t i = 0; i < k; ++i) scalar_out(gs, S::Sem::kGeneric, static_cast<uint8_t>(i), 1, ~0u, comps);
                CHECK(comps * n <= c.max_gs_vec4s * 4);
                gs.emit(S::Op::kEmit);
                if (v == n / 2) gs.emit(S::Op::kEndPrim);
            }
            P::State st;
            st.vs = d.pipe_shader_create(&d, vs), st.fs = d.pipe_shader_create(&d, fs), st.vs_ir = &vs, st.fs_ir = &fs;
            st.tcs = d.pipe_shader_create(&d, hs), st.tes = d.pipe_shader_create(&d, ds), st.tcs_ir = &hs, st.tes_ir = &ds;
            st.gs = d.pipe_shader_create(&d, gs), st.gs_ir = &gs;
            CHECK(st.vs && st.fs && st.tcs && st.tes && st.gs);
            st.patch_vertices = static_cast<uint8_t>(c.max_patch_vertices), st.ncolor = 1;
            st.color[0] = {.mem = {4u << 20, 256 * 256 * 4}, .width = 256, .height = 256, .pitch = 1024, .fmt = abi::PipeFmt::kB8G8R8A8Unorm};
            st.vp = {0, 0, 256, 256, 0, 1}, st.vb[0] = {.mem = {6u << 20, 4096}, .stride = 16};
            st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.nattrib = 1;
            P::Draw dr;
            dr.count = c.max_patch_vertices, dr.prim = abi::PipePrim::kPatches;
            const size_t first = g_batch_at.size();
            d.pipe_reason = nullptr;
            const bool ok = d.pipe_draw_supported(&d, st, dr) && d.pipe_draw(&d, st, dr) && draws_submit(d);
            if (!ok) std::printf("domain %u, %u vertices of %u components\n", domain, n, k);
            CHECK(ok);
            for (P::Shader* x : {st.vs, st.fs, st.tcs, st.tes, st.gs}) d.pipe_shader_destroy(&d, x);
            if (!ok) return;
            ++draws;
            for (size_t at = first; at < g_batch_at.size(); ++at) {
                if (!parse(g_batch_at[at]).draws) continue;
                const uint32_t* q = mem_at(g_batch_at[at]);
                for (uint32_t len; q[0] != 0x05000000u; q += len) {
                    const uint32_t w = q[0];
                    len = w >> 23 == 0x19 ? 2 : w >> 29 == 0 ? (w >> 23 < 0x10 ? 1 : (w & 0x3f) + 2) : w >> 16 == 0x6904 || (w >> 27) == 13 ? 1 : (w & 0xff) + 2;
                    if (w >> 16 < 0x7830 || w >> 16 > 0x7833) continue;
                    uint32_t& r = w >> 16 == 0x7830 ? most.vs : w >> 16 == 0x7831 ? most.hs : w >> 16 == 0x7832 ? most.ds : most.gs;
                    r = std::max(r, (q[1] >> 16 & 0x1ff) + 1);
                }
            }
        }
    std::printf("GT%u: %u draws at the limits, rows %u %u %u %u\n", d.chip->gt, draws, most.vs, most.hs, most.ds, most.gs);
    CHECK(most.vs == kMost.vs && most.hs == kMost.hs && most.ds == kMost.ds && most.gs == kMost.gs);
}
