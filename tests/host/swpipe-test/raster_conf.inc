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

// Values along a line (GL 4.6 section 14.5.1): t = (pr - pa) . (pb - pa) / |pb - pa|^2 at the fragment centre pr,
// perspective-correct by equation 14.6, noperspective values and the depth linear in t by equation 14.7; wide and smooth
// lines may use the same t for every fragment (section 14.5.2.2, 14.5.2.3)
static void test_line_interp() {
    const float xa = 4.25f, ya = 10.25f, xb = 50.75f, yb = 31.875f, wa = 1.0f, wb = 3.0f, za = -0.5f, zb = 0.6f, fa = 0.2f, fb = 0.9f;
    struct Case { Interp in; float width; bool smooth; bool persp; };
    const Case cases[] = {{Interp::kNoPerspective, 1, false, false}, {Interp::kSmooth, 1, false, true}, {Interp::kSmooth, 3, false, true},
                          {Interp::kNoPerspective, 1, true, false}, {Interp::kSmooth, 2, true, true}, {Interp::kSmooth, 1, false, false}};
    for (const Case& k : cases) {
        Scene sc(64, 64);
        sc.shaders(vs_pass(1), fs_custom([&](Module& m) {
            const uint32_t v = m.input(Sem::kGeneric, 0, k.in), fc = m.input(Sem::kFragCoord), o = m.output(Sem::kColor, 0);
            m.emit(Op::kMov, odst(o, 0x1), isrc(v));
            m.emit(Op::kMov, odst(o, 0x2), isrc(fc, swz_rep(2)));
            m.emit(Op::kMov, odst(o, 0xc), msrc(m.imm_f(0, 0, 0, 1)));
        }));
        const float w0 = k.persp ? wa : 1.0f, w1 = k.persp ? wb : 1.0f;
        sc.verts({(xa / 32 - 1) * w0, (ya / 32 - 1) * w0, za * w0, w0, fa, 0, 0, 1, (xb / 32 - 1) * w1, (yb / 32 - 1) * w1, zb * w1, w1, fb, 0, 0, 1}, 2);
        sc.st.rs.line_width = k.width;
        if (k.smooth) sc.st.rs.flags |= abi::kPipeRsLineSmooth;
        sc.draw(abi::PipePrim::kLines, 2);
        const double dx = xb - xa, dy = yb - ya, l2 = dx * dx + dy * dy;
        int bad = 0, n = 0;
        double worst = 0;
        for (uint32_t y = 0; y < 64; ++y)
            for (uint32_t x = 0; x < 64; ++x) {
                float o[4];
                sc.c(x, y, o);
                if (o[3] <= 0) continue;
                const double t = ((x + 0.5 - xa) * dx + (y + 0.5 - ya) * dy) / l2;
                if (t < 0 || t > 1) continue; // smooth lines cover squares beyond the ends
                const double f = k.in == Interp::kNoPerspective ? fa + (fb - fa) * t : ((1 - t) * fa / w0 + t * fb / w1) / ((1 - t) / w0 + t / w1);
                const double z = (za + 1) / 2 + ((zb + 1) / 2 - (za + 1) / 2) * t;
                const double e = std::fmax(std::fabs(o[0] - f), std::fabs(o[1] - z));
                ++n, worst = std::fmax(worst, e), bad += e > 2e-5;
            }
        CHECKM(bad == 0 && n > 40, "width %g smooth %d persp %d: %d of %d off, worst %g", k.width, k.smooth, k.persp, bad, n, worst);
    }
}

// Clipping introduces edges along the planes, which are boundary edges, and the cut edges keep their flags at the new
// vertices (GL 4.6 compatibility section 13.7); polygon modes LINE and POINT draw them (section 14.6.4)
static void test_clip_edges() {
    auto P = [](float x, float y) { return std::vector<float>{(x - 16) / 16 - 1, (y - 16) / 16 - 1, 0, 1}; };
    // The viewport (16, 16) to (48, 48) cuts the triangle at x = 48 from y = 20.5 to 26.58
    std::vector<float> v = P(20.5f, 20.5f), b = P(60.0f, 20.5f), c = P(20.5f, 40.5f);
    v.insert(v.end(), b.begin(), b.end()), v.insert(v.end(), c.begin(), c.end());
    for (int mode = 0; mode < 2; ++mode) {
        Scene sc(64, 64, PipeFmt::kR32Float);
        sc.shaders(vs_pass(0), fs_const(1, 0, 0, 1));
        sc.st.vp = {16, 16, 32, 32, 0, 1};
        sc.st.rs.poly_front = sc.st.rs.poly_back = mode ? abi::PipePolyMode::kPoint : abi::PipePolyMode::kLine;
        sc.st.rs.flags |= abi::kPipeRsPointSprite; // centred on the vertex: GL 2.1 points on x = 48 take column 47 or 48
        sc.verts(v, 1);
        sc.draw(abi::PipePrim::kTriangles, 3);
        float o[4];
        if (!mode) {
            int col = 0;
            for (uint32_t y = 21; y < 26; ++y) sc.c(47, y, o), col += o[0] > 0;
            CHECKM(col == 5, "clip edge along the viewport: %d of 5 pixels", col);
        } else {
            sc.c(47, 20, o); // the vertex where the polygon leaves starts the edge along the plane
            const float a = o[0];
            sc.c(47, 26, o); // the one where it enters starts the rest of the hypotenuse
            CHECKM(a > 0 && o[0] > 0 && lit(sc).size() == 4, "clip vertices as points: %g %g, %zu pixels", a, o[0], lit(sc).size());
        }
    }
    // A clip distance cuts the triangle at window x = 32 from y = 8.5 to 32.5: the edge along it is drawn
    Scene sc(64, 64, PipeFmt::kR32Float);
    sc.shaders(vs_pass(0, [](Module& m, uint32_t pin) { m.emit(Op::kMov, odst(m.output(Sem::kClipDist, 0)), isrc(pin, swz_rep(0))); }),
               fs_const(1, 0, 0, 1));
    sc.st.rs.clip_mask = 1, sc.st.rs.poly_front = sc.st.rs.poly_back = abi::PipePolyMode::kLine;
    auto Q = [](float x, float y) { return std::vector<float>{x / 32 - 1, y / 32 - 1, 0, 1}; };
    v = Q(8.5f, 8.5f), b = Q(56.5f, 8.5f), c = Q(8.5f, 56.5f);
    v.insert(v.end(), b.begin(), b.end()), v.insert(v.end(), c.begin(), c.end());
    sc.verts(v, 1);
    sc.draw(abi::PipePrim::kTriangles, 3);
    int col = 0;
    for (uint32_t y = 10; y < 30; ++y) {
        float o[4], q[4];
        sc.c(31, y, o), sc.c(32, y, q);
        col += o[0] > 0 || q[0] > 0;
    }
    CHECKM(col == 20, "edge along the clip distance plane: %d of 20 rows", col);
}

// Raster batches of converted lines (sw::RasterBatch::prims): every corner carries the values of equation 14.6 and 14.7
// at its own t, so the driver's interpolation across the rectangles gives them at each fragment centre
static void test_line_batch_interp() {
    const float xa = 4.25f, ya = 10.25f, xb = 50.75f, yb = 31.875f, wa = 1.0f, wb = 3.0f, za = -0.5f, zb = 0.6f, fa = 0.2f, fb = 0.9f;
    for (int smooth = 0; smooth < 2; ++smooth) {
        Scene sc(64, 64);
        sc.shaders(vs_pass(1), fs_vary(0));
        sc.verts({(xa / 32 - 1) * wa, (ya / 32 - 1) * wa, za * wa, wa, fa, 0, 0, 1, (xb / 32 - 1) * wb, (yb / 32 - 1) * wb, zb * wb, wb, fb, 0, 0, 1}, 2);
        sc.st.vb[0].mem.vram += reinterpret_cast<uintptr_t>(vram.data()); // batches take CPU addresses
        if (smooth) sc.st.rs.flags |= abi::kPipeRsLineSmooth;
        sw::RasterBatch b;
        b.prims = true, b.limit = 1u << 16;
        pipe::Draw d;
        d.prim = abi::PipePrim::kLines, d.count = 2;
        CHECK(sw::prepare_triangles(sc.st, d, b));
        const double dx = xb - xa, dy = yb - ya, l2 = dx * dx + dy * dy;
        int bad = 0;
        for (const sw::RasterVertex& v : b.vertices) {
            const double t = ((v.x - xa) * dx + (v.y - ya) * dy) / l2, f = ((1 - t) * fa / wa + t * fb / wb) / ((1 - t) / wa + t / wb);
            const double q = (1 - t) / wa + t / wb, z = (za + 1) / 2 + ((zb + 1) / 2 - (za + 1) / 2) * t;
            bad += std::fabs(v.value[0] - f) > 2e-5 || std::fabs(v.inv_w - q) > 2e-5 || std::fabs(v.z - z) > 2e-5;
        }
        CHECKM(bad == 0 && b.vertices.size() >= 6, "smooth %d: %d of %zu corners off", smooth, bad, b.vertices.size());
    }
}

// A quad, quad strip quad or polygon is one polygon (GL 4.6 compatibility sections 10.1.13 to 10.1.15): in polygon mode
// LINE its edges follow its vertices, and the line stipple counter is reset at the first edge only (section 14.6.4)
static void test_polygon_stipple_counter() {
    auto P = [](float x, float y) { return std::vector<float>{x / 16 - 1, y / 16 - 1, 0, 1}; };
    const float q[4][2] = {{4.5f, 4.5f}, {24.5f, 4.5f}, {24.5f, 20.5f}, {4.5f, 20.5f}};
    const abi::PipePrim prims[3] = {abi::PipePrim::kQuads, abi::PipePrim::kQuadStrip, abi::PipePrim::kPolygon};
    for (abi::PipePrim prim : prims) {
        Scene sc(32, 32, PipeFmt::kR32Float);
        sc.shaders(vs_pass(0), fs_const(1, 0, 0, 1));
        std::vector<float> v;
        const int order[4] = {0, 1, prim == abi::PipePrim::kQuadStrip ? 3 : 2, prim == abi::PipePrim::kQuadStrip ? 2 : 3};
        for (int i : order) { auto p = P(q[i][0], q[i][1]); v.insert(v.end(), p.begin(), p.end()); }
        sc.verts(v, 1);
        sc.st.rs.poly_front = sc.st.rs.poly_back = abi::PipePolyMode::kLine;
        sc.st.rs.flags |= abi::kPipeRsLineStipple, sc.st.rs.line_factor = 1, sc.st.rs.line_pattern = 0x00ff;
        sc.draw(prim, 4);
        // the counter of each pixel of the outline, edge after edge from vertex 0
        auto counter = [](uint32_t x, uint32_t y) -> int {
            if (y == 4 && x >= 4 && x <= 23) return int(x) - 4;
            if (x == 24 && y >= 4 && y <= 19) return 20 + int(y) - 4;
            if (y == 20 && x >= 5 && x <= 24) return 36 + 24 - int(x);
            if (x == 4 && y >= 5 && y <= 20) return 56 + 20 - int(y);
            return -1;
        };
        int bad = 0;
        for (uint32_t y = 0; y < 32; ++y)
            for (uint32_t x = 0; x < 32; ++x) {
                float o[4];
                sc.c(x, y, o);
                const int k = counter(x, y);
                bad += (o[0] > 0) != (k >= 0 && (k & 15) < 8);
            }
        CHECKM(bad == 0, "prim %u: %d pixels differ from the stipple of one counter", unsigned(prim), bad);
    }
}

// Fragment depth is clamped to [0, 1] after the polygon offset is added, also for a floating-point depth buffer (GL 4.6
// section 14.6.5), and gl_FragCoord.z is that depth (section 15.2.2)
static void test_offset_depth_clamp() {
    for (PipeFmt zf : {PipeFmt::kZ16Unorm, PipeFmt::kZ32Float}) {
        for (float units : {1e8f, -1e8f}) {
            Scene sc(16, 16, PipeFmt::kR32G32B32A32Float, zf);
            sc.shaders(vs_pass(0), fs_custom([](Module& m) {
                const uint32_t fc = m.input(Sem::kFragCoord), o = m.output(Sem::kColor, 0);
                m.emit(Op::kMov, odst(o), isrc(fc, swz_rep(2)));
            }));
            sc.verts({-1, -1, 0.8f, 1, 3, -1, 0.8f, 1, -1, 3, 0.8f, 1}, 1); // window depth 0.9
            sc.st.ds.depth_test = true, sc.st.ds.depth_write = true, sc.st.ds.depth_func = abi::PipeCompare::kAlways;
            sc.st.rs.flags |= abi::kPipeRsOffsetFill, sc.st.rs.offset_units = units;
            sc.clear(0, 0, 0, 0, 0.5f);
            sc.draw(abi::PipePrim::kTriangles, 3);
            float o[4];
            sc.c(8, 8, o);
            const float want = units > 0 ? 1.0f : 0.0f;
            CHECKM(o[0] == want && rdz(sc.st.zs, 8, 8) == want, "depth format %u units %g: FragCoord.z %g, stored %g", unsigned(zf), units, o[0],
                   rdz(sc.st.zs, 8, 8));
        }
    }
}

// Points without kPipeRsPointSprite (GL 2.1 section 3.4.1): integer width, centre floor(xw) + 1/2 (odd) or floor(xw + 1/2)
// in GL window coordinates (y against the rows with kPipeRsWindowLowerLeft); sprites: the unrounded square (GL 4.6 14.4.1)
static void test_point_rules() {
    constexpr uint32_t kH = 32;
    struct Pt { float x, y, size; };
    const Pt pts[] = {{10.5f, 10.5f, 3}, {20, 20, 2}, {7.25f, 12.75f, 2}, {7.25f, 12.75f, 3}, {15.5f, 15, 4}, {15, 15.5f, 4},
                      {9.5f, 9.5f, 2.4f}, {9.5f, 9.5f, 2.6f}, {12.3f, 18.7f, 0.5f}, {16, 16, 5}, {16.5f, 16.5f, 6}};
    for (const uint32_t flags : {0u, uint32_t(abi::kPipeRsWindowLowerLeft), uint32_t(abi::kPipeRsPointSprite)}) {
        for (const Pt& p : pts) {
            Scene sc(32, kH, PipeFmt::kR32Float);
            sc.shaders(vs_pass(0), fs_const(1, 0, 0, 1));
            sc.st.rs.flags = abi::kPipeRsFrontCcw | flags, sc.st.rs.point_size = p.size;
            sc.verts({p.x / 16 - 1, p.y / 16 - 1, 0, 1}, 1);
            sc.draw(abi::PipePrim::kPoints, 1);
            const bool lower = flags & abi::kPipeRsWindowLowerLeft, sprite = flags & abi::kPipeRsPointSprite;
            const double w = sprite ? p.size : std::max(1.0, std::nearbyint(double(p.size))), yw = lower ? kH - double(p.y) : p.y;
            const bool odd = int(w) & 1;
            const double cx = sprite ? p.x : odd ? std::floor(double(p.x)) + 0.5 : std::floor(double(p.x) + 0.5);
            const double cy = sprite ? yw : odd ? std::floor(yw) + 0.5 : std::floor(yw + 0.5);
            int bad = 0, n = 0;
            for (uint32_t y = 0; y < kH; ++y)
                for (uint32_t x = 0; x < 32; ++x) {
                    float o[4];
                    sc.c(x, y, o);
                    const double gy = lower ? kH - y - 0.5 : y + 0.5; // pixel centre in GL window coordinates
                    const double dx = std::fabs(x + 0.5 - cx), dy = std::fabs(gy - cy);
                    if (sprite && (dx == w / 2 || dy == w / 2)) continue; // a centre on the edge: the fill rule decides
                    bad += (dx < w / 2 && dy < w / 2) != (o[0] > 0), n += o[0] > 0;
                }
            CHECKM(bad == 0, "point %g %g size %g flags %#x: %d pixels differ, %d lit", p.x, p.y, p.size, flags, bad, n);
        }
    }
}

static void test_raster_conformance() {
    test_point_rules();
    test_degenerate_polygon();
    test_restart_index();
    test_line_interp();
    test_line_batch_interp();
    test_clip_edges();
    test_polygon_stipple_counter();
    test_offset_depth_clamp();
}
