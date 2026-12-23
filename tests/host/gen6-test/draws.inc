// Draws with and without tessellation in any order, and what a small draw takes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// The stages at each primitive, with state that stays as the batches before left it
void mixed_draws(Device& d) {
    S::Module vs = stage(S::Stage::kVertex, false), fs = stage(S::Stage::kFragment, false), hs = control(3, false, false), ds = evaluation(1, false);
    P::State st;
    st.vs = d.pipe_shader_create(&d, vs), st.fs = d.pipe_shader_create(&d, fs), st.vs_ir = &vs, st.fs_ir = &fs;
    st.ncolor = 1;
    st.color[0] = {.mem = {4u << 20, 256 * 256 * 4}, .width = 256, .height = 256, .pitch = 1024, .fmt = abi::PipeFmt::kB8G8R8A8Unorm};
    st.vp = {0, 0, 256, 256, 0, 1};
    st.vb[0] = {.mem = {6u << 20, 4096}, .stride = 16};
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.nattrib = 1;
    P::State tess = st;
    tess.tcs = d.pipe_shader_create(&d, hs), tess.tes = d.pipe_shader_create(&d, ds), tess.tcs_ir = &hs, tess.tes_ir = &ds, tess.patch_vertices = 3;
    P::Draw tri, patch;
    tri.count = patch.count = 3, patch.prim = abi::PipePrim::kPatches;
    uint32_t on[5] = {}, seen = 0, packets = 0, opened = 0; // HS, TE, DS, push constants of HS and DS
    for (uint32_t pattern = 0; pattern < 256; ++pattern) {
        const size_t first = g_batch_at.size();
        for (uint32_t k = 0; k < 8; ++k) {
            const bool t = pattern >> k & 1;
            CHECK(d.pipe_draw(&d, t ? tess : st, t ? patch : tri));
        }
        CHECK(draws_submit(d));
        uint32_t k = 0;
        for (size_t at = first; at < g_batch_at.size(); ++at) {
            if (!parse(g_batch_at[at]).draws) continue;
            ++opened;
            const uint32_t* c = mem_at(g_batch_at[at]);
            for (uint32_t len; c[0] != 0x05000000u; c += len) {
                const uint32_t w = c[0];
                len = w >> 23 == 0x19 ? 2 : w >> 29 == 0 ? (w >> 23 < 0x10 ? 1 : (w & 0x3f) + 2) : w >> 16 == 0x6904 || (w >> 27) == 13 ? 1 : (w & 0xff) + 2;
                if (w >> 16 == 0x781b) on[0] = c[2] >> 31, ++packets;
                if (w >> 16 == 0x781c) on[1] = c[1] & 1;
                if (w >> 16 == 0x781d) on[2] = c[5] & 1;
                if (w >> 16 != 0x7b00) continue;
                const uint32_t t = pattern >> k++ & 1;
                CHECK(on[0] == t && on[1] == t && on[2] == t), ++seen;
            }
        }
        CHECK(k == 8);
    }
    CHECK(seen == 2048);
    std::printf("%u draws in mixed orders, %u batches, the stages set %u times\n", seen, opened, packets);

    constexpr uint32_t kDraws = 100;
    S::Module vc = stage(S::Stage::kVertex, false);
    const size_t first = g_batch_at.size();
    const auto t0 = std::chrono::steady_clock::now();
    uint32_t rounds = 0; // few, as the memory of batches is used again
    for (; rounds < 8; ++rounds) {
        for (uint32_t k = 0; k < kDraws; ++k) tri.first = 3 * k, (void)d.pipe_draw(&d, st, tri);
        (void)draws_submit(d);
    }
    const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
    uint64_t dwords = 0, draws = 0;
    std::map<uint32_t, uint64_t> kinds;
    for (size_t at = first; at < g_batch_at.size(); ++at) {
        if (!parse(g_batch_at[at]).draws) continue;
        const uint32_t *b = mem_at(g_batch_at[at]), *c = b;
        for (uint32_t len; c[0] != 0x05000000u; c += len) {
            const uint32_t w = c[0];
            len = w >> 23 == 0x19 ? 2 : w >> 29 == 0 ? (w >> 23 < 0x10 ? 1 : (w & 0x3f) + 2) : w >> 16 == 0x6904 || (w >> 27) == 13 ? 1 : (w & 0xff) + 2;
            draws += w >> 16 == 0x7b00;
            kinds[w >> 16] += len;
        }
        dwords += static_cast<uint64_t>(c - b);
    }
    std::printf("small draws: %.1f dwords of commands, %.2f batches for %u draws, %.0f ns\n", double(dwords) / double(draws), double(g_batch_at.size() - first) / rounds, kDraws, ns / rounds / kDraws);
    if (std::getenv("KINDS")) for (const auto& [k, n] : kinds) std::printf("  %04x %.2f\n", k, double(n) / double(draws));
}
