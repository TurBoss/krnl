// Vertex streams of Haswell; part of hsw_test.cc
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Points of a geometry shader to every set of streams, with every set of buffers: declarations, read lengths and counters
void streams(Device& d) {
    P::Query* query[2][S::kMaxVertexStreams];
    for (uint32_t k = 0; k < 2 * S::kMaxVertexStreams; ++k) {
        P::Query*& q = query[k / S::kMaxVertexStreams][k % S::kMaxVertexStreams];
        q = d.pipe_query_create(&d, k < S::kMaxVertexStreams ? abi::PipeQueryType::kPrimsGenerated : abi::PipeQueryType::kPrimsWritten, k % S::kMaxVertexStreams);
        CHECK(q);
        if (!q) return;
    }
    for (uint32_t k = 0; k < 16 * 5; ++k) {
        const uint32_t emits = k % 16 | 1, nbuf = k / 16; // streams that get a point, buffers
        uint32_t count = 0;
        for (uint32_t s = 0; s < S::kMaxVertexStreams; ++s) count = emits >> s & 1 ? s + 1 : count;
        S::Module vs = stage(S::Stage::kVertex, false), fs = stage(S::Stage::kFragment, false), gs;
        gs.stage = S::Stage::kGeometry, gs.gs_in = gs.gs_out = S::GsPrim::kPoints, gs.gs_max_vertices = 4;
        const uint32_t ip = gs.input(S::Sem::kPosition), op = gs.output(S::Sem::kPosition), ov = gs.output(S::Sem::kGeneric, 3);
        for (uint32_t s = 0; s < S::kMaxVertexStreams; ++s) {
            if (!(emits >> s & 1)) continue;
            gs.emit(S::Op::kMov, S::odst(op), S::isrc(ip)), gs.emit(S::Op::kMov, S::odst(ov), S::isrc(ip));
            gs.emit(S::Op::kEmit).unit = static_cast<uint8_t>(s);
        }
        P::State st;
        st.vs = d.pipe_shader_create(&d, vs), st.fs = d.pipe_shader_create(&d, fs), st.gs = d.pipe_shader_create(&d, gs);
        st.vs_ir = &vs, st.fs_ir = &fs, st.gs_ir = &gs;
        CHECK(st.vs && st.fs && st.gs);
        st.ncolor = 1, st.count_prims = true;
        st.color[0] = {.mem = {4u << 20, 256 * 256 * 4}, .width = 256, .height = 256, .pitch = 1024, .fmt = abi::PipeFmt::kB8G8R8A8Unorm};
        st.vp = {0, 0, 256, 256, 0, 1};
        st.vb[0] = {.mem = {6u << 20, 4096}, .stride = 16};
        st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.nattrib = 1;
        // Buffer b takes b + 1 values of stream b, behind a hole of b
        P::StreamDecl decl[4];
        uint32_t ndecl[4] = {}, sel[4] = {};
        for (uint32_t b = 0; b < nbuf; ++b) {
            const auto n = static_cast<uint8_t>(b + 1);
            decl[b] = {S::Sem::kGeneric, 3, 0, n, static_cast<uint8_t>(b), static_cast<uint16_t>(4 * b), static_cast<uint8_t>(b)};
            st.so.buf[b] = {{(8u + b) << 20, 4096}, 4 * (2 * b + 1), b};
            ndecl[b] = b ? 2 : 1, sel[b] = 1u << b;
        }
        for (uint32_t s = 1; s < count; ++s)
            if (!ndecl[s] && nbuf < 4) ndecl[s] = 1, sel[s] = 1u << 3; // counted with a buffer that is off
        st.so.nbuf = st.so.ndecl = nbuf, st.so.decl = decl;
        P::Draw dr;
        dr.count = 3, dr.prim = abi::PipePrim::kPoints;
        const size_t first = g_batch_at.size();
        for (auto& kind : query)
            for (P::Query* q : kind) CHECK(d.pipe_query_begin(&d, q));
        CHECK(d.pipe_draw_supported(&d, st, dr) && d.pipe_draw(&d, st, dr) && draws_submit(d));
        for (auto& kind : query)
            for (P::Query* q : kind) CHECK(d.pipe_query_end(&d, q));
        const uint32_t *out = nullptr, *list = nullptr, *geo = nullptr;
        uint32_t drawn = 0, stored[8] = {};
        for (size_t at = first; at < g_batch_at.size(); ++at) {
            if (!parse(g_batch_at[at]).draws) continue;
            const uint32_t* c = mem_at(g_batch_at[at]);
            for (uint32_t len; c[0] != 0x05000000u; c += len) {
                const uint32_t h = c[0];
                len = h >> 29 == 0 ? (h >> 23 < 0x10 ? 1 : (h & 0x3f) + 2) : h >> 16 == 0x6904 || (h >> 27) == 13 ? 1 : (h & 0xff) + 2;
                if (h >> 16 == 0x781e) out = c;
                if (h >> 16 == 0x7917) list = c;
                if (h >> 16 == 0x7811) geo = c;
                if (h >> 16 == 0x7b00) ++drawn;
                if (h >> 23 == 0x24 && c[1] >= 0x5200 && c[1] < 0x5220) ++stored[(c[1] - 0x5200) / 8];
                if (h >> 23 == 0x24 && c[1] >= 0x5240 && c[1] < 0x5260) ++stored[4 + (c[1] - 0x5240) / 8];
            }
        }
        CHECK(drawn == 1 && out && geo);
        if (!out || !geo) return;
        if (std::getenv("SHOW")) std::printf("streams %x, %u buffers: gs %08x %08x %08x %08x so %08x %08x\n", emits, nbuf, geo[3], geo[4], geo[5], geo[6], out[1], out[2]);
        CHECK((geo[6] >> 31) == (count > 1) && (geo[4] >> 17 & 0x3f) == 1); // stream ids, a list of points
        CHECK((out[1] >> 31) == (nbuf || count > 1) && !(out[1] >> 30 & 1) && !(out[1] >> 27 & 3) && (out[1] >> 8 & 15) == (1u << nbuf) - 1);
        if (std::getenv("SHOW")) std::printf("stored %u %u %u %u, needed %u %u %u %u\n", stored[0], stored[1], stored[2], stored[3], stored[4], stored[5], stored[6], stored[7]);
        for (uint32_t s = 0; s < 4; ++s) CHECK(stored[s] == 4 && stored[4 + s] == (s ? 4u : 0u)); // begin and end, 64 bits
        if (!nbuf && count == 1) continue;
        CHECK(list);
        if (!list) return;
        for (uint32_t s = 0; s < 4; ++s) {
            CHECK((out[2] >> 8 * s & 0x1f) == 1 && (list[2] >> 8 * s & 0xff) == ndecl[s] && (list[1] >> 4 * s & 15) == sel[s]);
            const auto entry = [&](uint32_t i) { return list[3 + 2 * i + s / 2] >> s % 2 * 16 & 0xffff; };
            if (s < nbuf) {
                if (s) CHECK(entry(0) == (s << 12 | 1u << 11 | ((1u << s) - 1)));
                CHECK(entry(s ? 1 : 0) == (s << 12 | 2u << 4 | ((1u << (s + 1)) - 1)));
            } else if (ndecl[s]) {
                CHECK(entry(0) == (3u << 12 | 1u << 11 | 1));
            }
        }
    }
    for (auto& kind : query)
        for (P::Query* q : kind) d.pipe_query_destroy(&d, q);
}
