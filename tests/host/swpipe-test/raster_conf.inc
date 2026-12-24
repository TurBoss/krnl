// Geometry and rasterization conformance cases of the software pipe: expected values from the GL 4.6 and GL 2.1 texts
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Pixel lists of a target: value of channel 0 above zero
static std::vector<std::pair<uint32_t, uint32_t>> lit(const Scene& sc) {
    std::vector<std::pair<uint32_t, uint32_t>> v;
    for (uint32_t y = 0; y < sc.h; ++y)
        for (uint32_t x = 0; x < sc.w; ++x) {
            float o[4];
            sc.c(x, y, o);
            if (o[0] > 0) v.push_back({x, y});
        }
    return v;
}

// A polygon of zero area is back-facing (GL 4.6 section 14.6.1: front-facing only for a positive sign of a), so it is
// culled with CullFace BACK and, in polygon modes LINE and POINT, drawn otherwise (section 14.6.4)
static void test_degenerate_polygon() {
    auto P = [](float x, float y) { return std::vector<float>{x / 16 - 1, y / 16 - 1, 0, 1}; };
    std::vector<float> v = P(4.5f, 4.5f), b = P(20.5f, 4.5f), c = P(12.5f, 4.5f);
    v.insert(v.end(), b.begin(), b.end()), v.insert(v.end(), c.begin(), c.end());
    struct Case { abi::PipePolyMode mode; uint32_t flags; abi::PipeCull cull; size_t expect; };
    const Case cases[] = {
        {abi::PipePolyMode::kLine, abi::kPipeRsFrontCcw, abi::PipeCull::kNone, 17}, // columns 4 to 20 of row 4
        {abi::PipePolyMode::kLine, abi::kPipeRsFrontCcw, abi::PipeCull::kFront, 17},
        {abi::PipePolyMode::kLine, abi::kPipeRsFrontCcw, abi::PipeCull::kBack, 0},
        {abi::PipePolyMode::kLine, 0, abi::PipeCull::kBack, 0},
        {abi::PipePolyMode::kLine, 0, abi::PipeCull::kFront, 17},
        {abi::PipePolyMode::kPoint, abi::kPipeRsFrontCcw, abi::PipeCull::kNone, 3},
        {abi::PipePolyMode::kFill, abi::kPipeRsFrontCcw, abi::PipeCull::kNone, 0},
    };
    for (const Case& k : cases) {
        Scene sc(32, 32, PipeFmt::kR32Float);
        sc.shaders(vs_pass(0), fs_custom([](Module& m) { // 1 for back faces, 2 for front faces
            const uint32_t ff = m.input(Sem::kFrontFace), o = m.output(Sem::kColor, 0);
            m.emit(Op::kSel, odst(o), isrc(ff, swz_rep(0)), msrc(m.imm_f(2, 0, 0, 1)), msrc(m.imm_f(1, 0, 0, 1)));
        }));
        sc.verts(v, 1);
        sc.st.rs.flags = k.flags, sc.st.rs.cull = k.cull, sc.st.rs.poly_front = sc.st.rs.poly_back = k.mode;
        sc.draw(abi::PipePrim::kTriangles, 3);
        const auto px = lit(sc);
        int bad = 0;
        for (auto [x, y] : px) {
            float o[4];
            sc.c(x, y, o);
            bad += y != 4 || x < 4 || x > 20 || o[0] != 1.0f;
        }
        CHECKM(px.size() == k.expect && bad == 0, "mode %u flags %u cull %u: %zu pixels, %d wrong", unsigned(k.mode), k.flags,
               unsigned(k.cull), px.size(), bad);
    }
}

// The restart index is compared with the index as fetched (GL 4.6 section 10.3.6): one that the index type cannot hold
// never restarts, it is not reduced to the type's bits
static void test_restart_index() {
    for (uint32_t bytes : {1u, 2u}) {
        Scene sc(32, 32, PipeFmt::kR32Float);
        sc.shaders(vs_pass(0), fs_const(1, 0, 0, 1));
        sc.verts({-1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1, 1, 1, 0, 1}, 1); // a strip of two triangles over the target
        const uint8_t i8[] = {0, 1, 2, 3};
        const uint16_t i16[] = {0, 1, 2, 3};
        sc.st.ib.mem = bytes == 1 ? buf(i8, sizeof i8) : buf(i16, sizeof i16), sc.st.ib.index_bytes = bytes, sc.st.ib.restart = true;
        sc.st.ib.restart_index = (bytes == 1 ? 0x100u : 0x10000u) | 2u;
        pipe::Draw d;
        d.prim = abi::PipePrim::kTriangleStrip, d.indexed = true, d.count = 4;
        CHECK(sw::sw_pipe_draw(vram.data(), vram.size(), sc.st, d));
        CHECKM(lit(sc).size() == 32 * 32, "%u-byte indices: %zu pixels", bytes, lit(sc).size());
    }
}

static void test_raster_conformance() {
    test_degenerate_polygon();
    test_restart_index();
}
