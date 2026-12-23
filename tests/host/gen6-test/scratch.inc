// Scratch memory of Haswell as a surface: entry, size and area of every stage against what the commands say; part of hsw_test.cc
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// More values than registers, all in use at the end: 600 registers of 32 bytes, 128 of them in the thread
constexpr uint32_t kHeavy = (600 - 128) * 32;
uint32_t heavy(S::Module& m, const S::Src& in) {
    std::vector<uint32_t> t;
    for (uint32_t k = 0; k < 150; ++k) {
        t.push_back(m.temp());
        m.emit(S::Op::kAdd, S::rdst(t[k]), k ? S::rsrc(t[k - 1]) : in, S::msrc(m.imm_f(static_cast<float>(k), 1, 2, 3)));
    }
    const uint32_t sum = m.temp();
    m.emit(S::Op::kMov, S::rdst(sum), in);
    for (uint32_t k = 0; k < 150; ++k) m.emit(S::Op::kMul, S::rdst(sum), S::rsrc(sum), S::rsrc(t[149 - k]));
    return sum;
}

// The table has 256 entries: the scratch memory at 240, where others may not be, and null surfaces from 152 on.
void check_scratch(Device& d, uint64_t state, uint32_t bt, ScratchStage k, uint64_t size, uint32_t threads) {
    const uint32_t* t = mem_at(state + bt);
    const Mem& area = d.r3d->scratch[k];
    const uint32_t* s = mem_at(state + t[240]);
    const uint64_t bytes = (s[2] & 0x7f) + ((s[2] >> 16 & 0x3fff) << 7) + (uint64_t{s[3] >> 21} << 21) + 1;
    CHECK(s[0] >> 29 == 4 && (s[0] >> 18 & 0x1ff) == 511 && s[1] == area.gtt);
    CHECK(size >= kHeavy && size == d.r3d->scratch_thread[k] && bytes >= size * threads && bytes <= area.size);
    for (uint32_t i = eu::kBtGather + eu::kMaxImageUnits; i < 256; ++i) CHECK(i == 240 || *mem_at(state + t[i]) >> 29 == 7);
}

void scratch_memory(Device& d) {
    uint32_t stages = 0, computes = 0;
    for (uint32_t k = 0; k < kScratchStages; ++k) d.r3d->scratch[k] = {}, d.r3d->scratch_thread[k] = 0; // of another chip
    for (uint32_t mask = 0; mask < 32; ++mask) {
        const auto on = [&](uint32_t k) { return bool(mask >> k & 1); };
        S::Module vs, fs, gs = stage(S::Stage::kGeometry, false), hs = control(4, false, on(kScratchHs)), ds;
        vs.stage = S::Stage::kVertex, fs.stage = S::Stage::kFragment, ds.stage = S::Stage::kTessEval, ds.domain = S::Domain::kTriangles;
        const S::Src a = S::isrc(vs.input(S::Sem::kGeneric, 0)), b = S::isrc(fs.input(S::Sem::kFragCoord)), c = S::isrc(ds.input(S::Sem::kTessCoord));
        vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kPosition)), on(kScratchVs) ? S::rsrc(heavy(vs, a)) : a);
        fs.emit(S::Op::kMov, S::odst(fs.output(S::Sem::kColor)), on(kScratchFs) ? S::rsrc(heavy(fs, b)) : b);
        ds.emit(S::Op::kMov, S::odst(ds.output(S::Sem::kPosition)), on(kScratchDs) ? S::rsrc(heavy(ds, c)) : c);
        if (on(kScratchGs)) {
            S::Src p = S::isrc(gs.input(S::Sem::kPosition));
            p.buf = 0;
            gs.emit(S::Op::kMov, S::odst(gs.output(S::Sem::kPosition)), S::rsrc(heavy(gs, p))), gs.emit(S::Op::kEmit), gs.gs_max_vertices = 4;
        }
        P::State st;
        st.vs = d.pipe_shader_create(&d, vs), st.fs = d.pipe_shader_create(&d, fs), st.vs_ir = &vs, st.fs_ir = &fs;
        st.tcs = d.pipe_shader_create(&d, hs), st.tes = d.pipe_shader_create(&d, ds), st.tcs_ir = &hs, st.tes_ir = &ds;
        st.gs = d.pipe_shader_create(&d, gs), st.gs_ir = &gs;
        CHECK(st.vs && st.fs && st.tcs && st.tes && st.gs);
        st.patch_vertices = 4, st.ncolor = 1;
        st.color[0] = {.mem = {4u << 20, 256 * 256 * 4}, .width = 256, .height = 256, .pitch = 1024, .fmt = abi::PipeFmt::kB8G8R8A8Unorm};
        st.vp = {0, 0, 256, 256, 0, 1};
        st.vb[0] = {.mem = {6u << 20, 4096}, .stride = 16};
        st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.nattrib = 1;
        P::Draw dr;
        dr.count = 8, dr.prim = abi::PipePrim::kPatches;
        const size_t first = g_batch_at.size();
        CHECK(d.pipe_draw_supported(&d, st, dr) && d.pipe_draw(&d, st, dr) && draws_submit(d));
        for (size_t at = first; at < g_batch_at.size(); ++at) {
            if (!parse(g_batch_at[at]).draws) continue;
            const uint32_t* c0 = mem_at(g_batch_at[at]);
            std::map<uint32_t, const uint32_t*> cmd;
            for (uint32_t len; c0[0] != 0x05000000u; c0 += len) {
                const uint32_t w = c0[0];
                len = w >> 23 == 0x19 ? 2 : w >> 29 == 0 ? (w >> 23 < 0x10 ? 1 : (w & 0x3f) + 2) : w >> 16 == 0x6904 || (w >> 27) == 13 ? 1 : (w & 0xff) + 2;
                if (w >> 16 != 0x7b00 && w >> 29 == 3) { cmd[w >> 16] = c0; continue; }
                if (w >> 16 != 0x7b00) continue;
                const uint64_t state = cmd[0x6101][2] & ~0xfffu;
                const uint32_t *v = cmd[0x7810], *g = cmd[0x7811], *h = cmd[0x781b], *e = cmd[0x781d], *p = cmd[0x7820];
                struct { uint32_t code, threads, table; } x[5];
                x[kScratchVs] = {v[3], (v[5] >> 23) + 1, 0x7826}, x[kScratchFs] = {p[3], (p[4] >> 23) + 1, 0x782a};
                x[kScratchGs] = {g[3], (g[5] >> 24) + 1, 0x7829}, x[kScratchHs] = {h[4], (h[1] & 0xff) + 1, 0x7827};
                x[kScratchDs] = {e[3], (e[5] >> 21 & 0x1ff) + 1, 0x7828};
                for (uint32_t k = 0; k < 5; ++k) {
                    CHECK(!(x[k].code >> 4) && bool(x[k].code) == on(k));
                    if (!on(k)) continue;
                    check_scratch(d, state, cmd[x[k].table][1], static_cast<ScratchStage>(k), 1024ull << (x[k].code & 15), x[k].threads), ++stages;
                }
            }
        }
    }
    // compute: 128 thread numbers a subslice
    S::Module m;
    m.stage = S::Stage::kCompute, m.local_size[0] = 16, m.local_size[1] = m.local_size[2] = 1, m.sbuf(0, true);
    const uint32_t sum = heavy(m, S::isrc(m.input(S::Sem::kLocalId, 0, S::Interp::kFlat)));
    m.emit(S::Op::kStG, S::Dst{S::File::kNone, 15, false, 0, 0, S::kNoRel}, S::msrc(m.imm_u(0, 0, 0, 0)), S::rsrc(sum)).unit = 0;
    P::State st;
    st.cs = d.pipe_shader_create(&d, m), st.cs_ir = &m, st.sbuf[0] = {20u << 20, 4096};
    P::Dispatch q{};
    q.groups[0] = q.groups[1] = q.groups[2] = 1;
    const size_t first = g_batch_at.size();
    CHECK(st.cs && d.pipe_dispatch(&d, st, q) && draws_submit(d));
    for (size_t at = first; at < g_batch_at.size(); ++at) {
        uint64_t state = 0;
        const uint32_t *vfe = nullptr, *c = mem_at(g_batch_at[at]);
        for (uint32_t len; c[0] != 0x05000000u; c += len) {
            const uint32_t w = c[0];
            len = w >> 29 == 0 ? (w >> 23 < 0x10 ? 1 : (w & 0x3f) + 2) : w >> 16 == 0x6904 || (w >> 27) == 13 ? 1 : w >> 24 == 0x70 ? (w & 0xffff) + 2 : (w & 0xff) + 2;
            if (w >> 16 == 0x6101) state = c[2] & ~0xfffu;
            if (w >> 16 == 0x7000) vfe = c;
            if (w >> 16 != 0x7002) continue;
            const uint32_t* idd = mem_at(state + c[3]);
            CHECK(vfe && !(vfe[1] >> 4) && vfe[1]);
            check_scratch(d, state, idd[3] & 0xffe0, kScratchCs, 2048ull << (vfe[1] & 15), 128 * (d.chip->gt == 3 ? 4 : d.chip->gt == 2 ? 2 : 1)), ++computes;
        }
    }
    CHECK(stages == 80 && computes == 1);
    std::printf("GT%u: scratch memory of %u stages and %u dispatches\n", d.chip->gt, stages, computes);
}
