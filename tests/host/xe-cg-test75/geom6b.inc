// Gfx6 stream output programs: pass-through for vertex shaders, and user programs with strips
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Every input vertex in its order
static Module gs_turned(GsPrim in, bool indexed) {
    const uint32_t nv = ir::gs_prim_vertices(in);
    Module m = gs_module(in, GsPrim::kPoints, uint8_t(nv));
    const uint32_t a = m.input(Sem::kGeneric, 2), id = m.input(Sem::kPrimitiveId), oa = m.output(Sem::kGeneric, 0), ob = m.output(Sem::kGeneric, 1), t = m.temp(1);
    for (uint32_t v = 0; v < nv; ++v) {
        ir::Src s = gsrc(a, indexed ? (v > 1 ? 2 : 0) : v);
        if (indexed) m.emit(Op::kMov, ir::rdst(t), immu(m, v > 1 ? v - 2 : v, 0, 0, 0)), s.rel = t, s.rel_comp = 0;
        m.emit(Op::kMov, ir::odst(oa), s);
        m.emit(Op::kMov, ir::odst(ob), rep(gsrc(id, 0), 0));
        m.emit(Op::kEmit);
    }
    return m;
}

static void geometry6(const RunOpts& o) {
    char n[64];
    eu::Program p;
    gs_invocations_refused(GsPrim::kTriangles);
    for (const GsPrim in : {GsPrim::kPoints, GsPrim::kLinesAdj, GsPrim::kTriangles, GsPrim::kTrianglesAdj})
        for (const uint8_t runs : {uint8_t(2), uint8_t(8), uint8_t(32)})
            for (const bool indexed : {false, true}) {
                RunOpts q = o;
                q.quiet = runs != 8;
                std::snprintf(n, sizeof(n), "gs6_runs%u_%u%s", unsigned(in), runs, indexed ? "_indexed" : "");
                diff_gs(n, gs_instanced(in, runs, indexed), 8, q);
            }
    gpu::Vec<eu::StreamOut> si;
    si.push({Sem::kGeneric, 1, 0}), si.push({Sem::kPosition, 0, 0});
    for (const uint16_t max : {uint16_t(3), uint16_t(8), uint16_t(32)}) // the loop emits 8 to 15: too many for the first two
        for (const GsPrim out : {GsPrim::kPoints, GsPrim::kLines, GsPrim::kTriangles})
            for (const bool so : {false, true}) {
                Module m = gs_loop(max, 8, 3, out, false);
                m.gs_invocations = 4;
                RunOpts q = o;
                q.quiet = max != 8;
                if (so) q.cg.streams = &si;
                std::snprintf(n, sizeof(n), "gs6_runs_loop%u_%u%s", max, unsigned(out), so ? "_stream" : "");
                diff_gs(n, m, 16, q);
            }
    Module back = gs_branches(true), full = gs_loop(32, 32, 5, GsPrim::kTriangles, false);
    back.gs_invocations = 5, full.gs_invocations = 32; // 1024 vertices
    diff_gs("gs6_runs_return", back, 48, o);
    diff_gs("gs6_runs_full", full, 2, o);
    Module vs;
    vs.output(Sem::kGeneric, 3), vs.output(Sem::kPosition), vs.output(Sem::kColor, 0), vs.output(Sem::kBackColor, 0);
    vs.output(Sem::kClipDist, 0), vs.output(Sem::kPointSize, 0, 1), vs.output(Sem::kGeneric, 11);
    gpu::Vec<eu::StreamOut> st;
    st.push({Sem::kPosition, 0, 0}), st.push({Sem::kGeneric, 3, 1}), st.push({Sem::kPointSize, 0, 0}), st.push({Sem::kGeneric, 11, 2});
    st.push({Sem::kGeneric, 30, 0}); // an output that does not exist
    for (const GsPrim prim : {GsPrim::kPoints, GsPrim::kLines, GsPrim::kTriangles})
        for (const uint32_t type : {1u, 3u, 4u, 5u, 13u, 6u, 14u})
            for (const bool first : {false, true}) for (const bool id : {false, true}) {
                if ((prim == GsPrim::kPoints) != (type == 1) || (prim == GsPrim::kLines) != (type == 3)) continue;
                RunOpts q = o;
                q.cg.streams = &st, q.cg.gs_pass = true, q.cg.pv_first = first, q.cg.gs_polygon = type == 14, q.quiet = first || type > 5;
                g_gs6.type = type;
                Module m;
                CHECK(eu::stream_pass(vs, prim, id, m), "stream_pass");
                std::snprintf(n, sizeof(n), "stream_pass%u_%u%s%s", unsigned(prim), type, first ? "_first" : "", id ? "_id" : "");
                diff_gs(n, m, 16, q, nullptr, &p);
                CHECK((g_max_grfs || !p.scratch) && p.point_size && p.vue_slots == 8u + id && p.gs_prim_id == id, "%s info: %u slots", n, p.vue_slots);
            }
    gpu::Vec<eu::StreamOut> su;
    su.push({Sem::kGeneric, 1, 0}), su.push({Sem::kPosition, 0, 0});
    for (const bool first : {false, true}) {
        RunOpts q = o;
        q.cg.streams = &su, q.cg.pv_first = first, q.quiet = first;
        diff_gs(first ? "stream_strips_first" : "stream_strips", gs_strips(2, 5, 10), 16, q);
        diff_gs(first ? "stream_dropped_first" : "stream_dropped", gs_strips(3, 4, 9), 16, q);
        for (const GsPrim out : {GsPrim::kPoints, GsPrim::kLines, GsPrim::kTriangles})
            for (const uint32_t per : {1u, 3u, 6u}) {
                std::snprintf(n, sizeof(n), "stream_loop%u_%u%s", unsigned(out), per, first ? "_first" : "");
                q.quiet = first || per != 3;
                diff_gs(n, gs_loop(16, 8, per, out, false), 16, q);
            }
        diff_gs(first ? "stream_branches_first" : "stream_branches", gs_branches(true), 48, q);
        diff_gs(first ? "stream_silent_first" : "stream_silent", gs_silent(true, 4), 4, q);
    }
    for (const GsPrim in : {GsPrim::kTriangles, GsPrim::kTrianglesAdj})
        for (const bool first : {false, true})
            for (const bool indexed : {false, true}) {
                RunOpts q = o;
                q.cg.gs_strip = true, q.cg.pv_first = first, q.quiet = first;
                std::snprintf(n, sizeof(n), "gs_strip_in%u%s%s", unsigned(in), indexed ? "_indexed" : "", first ? "_first" : "");
                diff_gs(n, gs_turned(in, indexed), 32, q);
            }
    diff_gs("gs6_scratch", gs_loop(1024, 1, 1, GsPrim::kTriangles, false), 1, o);
    std::printf("geometry shaders: %u vertices, %u primitives streamed out, %u times without room for all\n", g_gs6_verts, g_gs6_streamed, g_gs6_full);
}
