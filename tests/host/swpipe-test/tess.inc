// Tessellation: domain points through both stages, control shader barriers, geometry shaders and patch assembly
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/util/sw_tess.h"

static pipe::Shader* stage_custom(Stage st, const std::function<void(Module&)>& body) {
    auto s = std::make_unique<Sh>();
    s->m->stage = st;
    body(*s->m);
    return finish(std::move(s));
}
// Control shader: positions and generic 0 pass, constant levels
static pipe::Shader* tc_levels(uint32_t nv, const float* o, const float* i) {
    return stage_custom(Stage::kTessCtrl, [&](Module& m) {
        m.patch_vertices = uint8_t(nv);
        const uint32_t id = m.temp();
        m.emit(Op::kMov, rdst(id, 1), isrc(m.input(Sem::kInvocationId), 0));
        Src p = isrc(m.input(Sem::kPosition));
        p.rel = id;
        m.emit(Op::kMov, odst(m.output(Sem::kPosition)), p);
        m.emit(Op::kMov, odst(m.output(Sem::kTessOuter)), msrc(m.imm_f(o[0], o[1], o[2], o[3])));
        m.emit(Op::kMov, odst(m.output(Sem::kTessInner, 0, 3), 3), msrc(m.imm_f(i[0], i[1], 0, 0)));
    });
}
// Evaluation shader: bilinear or barycentric position, the coordinate and the primitive number in generic 0
static pipe::Shader* te_pos(Domain d, Spacing s, bool ccw, bool points) {
    return stage_custom(Stage::kTessEval, [&](Module& m) {
        m.domain = d, m.spacing = s, m.ccw = ccw, m.point_mode = points;
        const uint32_t p = m.input(Sem::kPosition), tc = m.input(Sem::kTessCoord), t = m.temp(3), o = m.output(Sem::kPosition);
        if (d == Domain::kTriangles) {
            m.emit(Op::kMul, rdst(t), gsrc(0, p), isrc(tc, swz_rep(0)));
            m.emit(Op::kMad, rdst(t), gsrc(1, p), isrc(tc, swz_rep(1)), rsrc(t));
            m.emit(Op::kMad, odst(o), gsrc(2, p), isrc(tc, swz_rep(2)), rsrc(t));
        } else {
            const uint32_t one = m.imm_f(1, 1, 1, 1);
            m.emit(Op::kAdd, rdst(t, 3), msrc(one), neg(isrc(tc)));
            m.emit(Op::kMul, rdst(t + 1), gsrc(0, p), rsrc(t, swz_rep(0)));
            m.emit(Op::kMad, rdst(t + 1), gsrc(1, p), isrc(tc, swz_rep(0)), rsrc(t + 1));
            m.emit(Op::kMul, rdst(t + 2), gsrc(3, p), rsrc(t, swz_rep(0)));
            m.emit(Op::kMad, rdst(t + 2), gsrc(2, p), isrc(tc, swz_rep(0)), rsrc(t + 2));
            m.emit(Op::kMul, rdst(t + 1), rsrc(t + 1), rsrc(t, swz_rep(1)));
            m.emit(Op::kMad, odst(o), rsrc(t + 2), isrc(tc, swz_rep(1)), rsrc(t + 1));
        }
        const uint32_t g = m.output(Sem::kGeneric, 0);
        m.emit(Op::kMov, odst(g, 7), isrc(tc));
        m.emit(Op::kMov, odst(g, 8), isrc(m.input(Sem::kPrimitiveId), swz_rep(0)));
    });
}

static void test_tessellation() {
    const std::vector<float> quad = {-1, -1, 0, 1, 1, -1, 0, 1, 1, 1, 0, 1, -1, 1, 0, 1};
    const float levels[][6] = {{1, 1, 1, 1, 1, 1}, {3, 5, 2, 4, 6, 3}, {2.5f, 7.1f, 1, 9.9f, 5.3f, 1}, {64, 64, 64, 64, 64, 64}, {4, 0, 4, 4, 4, 4}};
    for (uint32_t d = 0; d < 3; ++d)
        for (uint32_t s = 0; s < 3; ++s)
            for (const float* lv : levels)
                for (uint32_t pt = 0; pt < 2; ++pt) {
                    Scene sc(64, 64, PipeFmt::kR32Float);
                    const uint32_t nv = d ? 4 : 3;
                    tess::Patch ref;
                    CHECK(tess::tessellate(Domain(d), Spacing(s), true, pt, lv, lv + 4, ref));
                    sc.shaders(vs_pass(0), fs_const(1, 0, 0, 1));
                    sc.st.tcs = tc_levels(nv, lv, lv + 4), sc.st.tes = te_pos(Domain(d), Spacing(s), true, pt);
                    sc.st.patch_vertices = nv;
                    sc.st.blend[0].enable = true, sc.st.blend[0].dst_rgb = abi::PipeBlendFactor::kOne;
                    std::vector<float> v = quad;
                    v.insert(v.end(), quad.begin(), quad.end());
                    if (!d) v = {-1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1, -1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1};
                    sc.verts(v, 1);
                    const size_t n = ref.index.size();
                    const std::vector<float> zero(n * 8 + 4);
                    const pipe::Mem so = buf(zero.data(), zero.size() * 4);
                    const pipe::StreamDecl dec{Sem::kGeneric, 0, 0, 4, 0, 0};
                    sc.st.so.nbuf = sc.st.so.ndecl = 1, sc.st.so.decl = &dec, sc.st.so.buf[0] = {so, 16};
                    CHECK(sc.draw(abi::PipePrim::kPatches, 2 * nv + 1));
                    const float* o = reinterpret_cast<const float*>(vram.data() + so.vram);
                    int bad = 0;
                    for (size_t i = 0; i < 2 * n; ++i) {
                        const tess::Point& p = ref.points[ref.index[i % n]];
                        bad += o[4 * i] != p.u || o[4 * i + 1] != p.v || o[4 * i + 2] != (d ? 0 : 1 - p.u - p.v) || f2u(o[4 * i + 3]) != i / n;
                    }
                    CHECKM(!bad && f2u(o[8 * n]) == 0, "domain %u spacing %u points %u: %d of %zu", d, s, pt, bad, 2 * n);
                    if (pt || d == 2) continue;
                    // interior pixels once per patch
                    int miss = 0;
                    for (uint32_t y = 0; y < 64; ++y)
                        for (uint32_t x = 0; x < 64; ++x) {
                            float c[4];
                            sc.c(x, y, c);
                            if (d || x + y < 62) miss += c[0] != (n ? 2.0f : 0.0f);
                            else if (x + y > 64) miss += c[0] != 0;
                        }
                    CHECKM(!miss, "domain %u spacing %u: %d pixels", d, s, miss);
                }
}

// 3 input and 7 output vertices, neighbours read after a barrier in two rounds, a sum for the patch by the last one
static void test_tess_barrier() {
    Scene sc(16, 16, PipeFmt::kNone);
    sc.shaders(vs_pass(0), nullptr);
    sc.st.tcs = stage_custom(Stage::kTessCtrl, [](Module& m) {
        m.patch_vertices = 7;
        const uint32_t id = m.input(Sem::kInvocationId), np = m.input(Sem::kPatchVertices), t = m.temp(4), g = m.output(Sem::kGeneric, 0),
                       h = m.output(Sem::kGeneric, 1), p = m.output(Sem::kPatch, 3), k = m.imm_u(1, 7, 6, 0);
        m.emit(Op::kIAdd, rdst(t, 1), isrc(id, 0), msrc(k, 0));
        m.emit(Op::kI2F, odst(g, 1), rsrc(t, 0));
        m.emit(Op::kBarrier);
        m.emit(Op::kUMod, rdst(t, 1), rsrc(t, 0), msrc(k, swz_rep(1)));
        Src next = vosrc(0, g, 0);
        next.rel = t;
        m.emit(Op::kMov, odst(h, 1), next); // 2 3 .. 7 1
        m.emit(Op::kBarrier);
        Src far = vosrc(0, h, 0);
        far.rel = t;
        m.emit(Op::kMov, odst(g, 2), far); // 3 4 .. 1 2
        m.emit(Op::kBarrier);
        m.emit(Op::kIEq, rdst(t + 1, 1), isrc(id, 0), msrc(k, swz_rep(2)));
        m.emit(Op::kIf, {}, rsrc(t + 1, 0));
        m.emit(Op::kMov, rdst(t + 2, 1), vosrc(0, g, swz_rep(1)));
        for (uint32_t i = 1; i < 7; ++i) {
            m.emit(Op::kAdd, rdst(t + 2, 1), rsrc(t + 2, 0), vosrc(i, g, swz_rep(1)));
        }
        m.emit(Op::kMov, odst(p, 2), rsrc(t + 2, 0));
        m.emit(Op::kI2F, odst(p, 4), isrc(np, 0));
        m.emit(Op::kEndIf);
        const uint32_t two = m.imm_f(2, 2, 2, 2);
        m.emit(Op::kMov, odst(m.output(Sem::kTessOuter)), msrc(two));
    });
    sc.st.tes = stage_custom(Stage::kTessEval, [](Module& m) {
        m.domain = Domain::kIsolines;
        m.emit(Op::kMov, odst(m.output(Sem::kPosition)), msrc(m.imm_f(0, 0, 0, 1)));
        const uint32_t o = m.output(Sem::kGeneric, 0);
        m.emit(Op::kMov, odst(o, 1), isrc(m.input(Sem::kPatch, 3), swz_rep(1)));
        m.emit(Op::kMov, odst(o, 2), isrc(m.input(Sem::kPatch, 3), swz_rep(2)));
        m.emit(Op::kMov, odst(o, 4), gsrc(6, m.input(Sem::kGeneric, 0), swz_rep(1)));
        m.emit(Op::kI2F, odst(o, 8), isrc(m.input(Sem::kPatchVertices), 0));
    });
    sc.verts(std::vector<float>(4 * 3), 1);
    const std::vector<float> zero(2 * 2 * 2 * 4);
    const pipe::Mem so = buf(zero.data(), zero.size() * 4);
    const pipe::StreamDecl dec{Sem::kGeneric, 0, 0, 4, 0, 0};
    sc.st.so.nbuf = sc.st.so.ndecl = 1, sc.st.so.decl = &dec, sc.st.so.buf[0] = {so, 16};
    CHECK(sc.draw(abi::PipePrim::kPatches, 3));
    const float* o = reinterpret_cast<const float*>(vram.data() + so.vram);
    int bad = 0;
    for (int i = 0; i < 8; ++i) bad += o[4 * i] != 28 || o[4 * i + 1] != 3 || o[4 * i + 2] != 2 || o[4 * i + 3] != 7;
    CHECKM(!bad, "%g %g %g %g", o[0], o[1], o[2], o[3]);
}

// Patches of 32 vertices across shading batches, the passthrough control shader and a geometry shader behind
static void test_tess_geometry() {
    Scene sc(16, 16, PipeFmt::kNone);
    const uint32_t patches = 100;
    std::vector<float> v;
    for (uint32_t i = 0; i < patches * 32; ++i) v.insert(v.end(), {float(i), 0, 0, 1});
    sc.verts(v, 1);
    sc.shaders(vs_pass(0), nullptr);
    sc.st.patch_vertices = 32;
    auto tes = std::make_unique<Sh>();
    Module& m = *tes->m;
    m.stage = Stage::kTessEval;
    m.emit(Op::kMov, odst(m.output(Sem::kPosition)), msrc(m.imm_f(0, 0, 0, 1)));
    const uint32_t o = m.output(Sem::kGeneric, 2), p = m.input(Sem::kPosition);
    m.emit(Op::kMov, odst(o, 1), gsrc(0, p, 0)), m.emit(Op::kMov, odst(o, 2), gsrc(31, p, 0));
    auto tcs = std::make_unique<Sh>();
    CHECK(!passthrough_control(m, 32, *tcs->m));
    sc.st.tes = finish(std::move(tes)), sc.st.tcs = finish(std::move(tcs));
    const float lv[8] = {1, 1, 1, 1, 1, 1};
    sc.st.cb[pipe::kStageTcs][0].cpu = reinterpret_cast<const uint8_t*>(lv), sc.st.cb[pipe::kStageTcs][0].bytes = sizeof(lv);
    sc.st.gs = stage_custom(Stage::kGeometry, [](Module& g) {
        g.gs_in = GsPrim::kTriangles, g.gs_out = GsPrim::kPoints, g.gs_max_vertices = 1;
        const uint32_t go = g.output(Sem::kGeneric, 0);
        g.emit(Op::kMov, odst(go, 3), gsrc(1, g.input(Sem::kGeneric, 2)));
        g.emit(Op::kMov, odst(go, 4), isrc(g.input(Sem::kPrimitiveId), swz_rep(0)));
        g.emit(Op::kMov, odst(g.output(Sem::kPosition)), gsrc(0, g.input(Sem::kPosition)));
        g.emit(Op::kEmit);
    });
    const std::vector<float> zero(patches * 4);
    const pipe::Mem so = buf(zero.data(), zero.size() * 4);
    const pipe::StreamDecl dec{Sem::kGeneric, 0, 0, 4, 0, 0};
    sc.st.so.nbuf = sc.st.so.ndecl = 1, sc.st.so.decl = &dec, sc.st.so.buf[0] = {so, 16};
    CHECK(sc.draw(abi::PipePrim::kPatches, patches * 32));
    const float* r = reinterpret_cast<const float*>(vram.data() + so.vram);
    int bad = 0;
    for (uint32_t i = 0; i < patches; ++i) bad += r[4 * i] != 32 * i || r[4 * i + 1] != 32 * i + 31 || f2u(r[4 * i + 2]) != i;
    CHECKM(!bad, "%d wrong", bad);
}

// Stores and images of control and evaluation shaders: a control shader counts its invocations and leaves their sum for the
// evaluation shader, which writes a texel per domain point
static void test_tess_stores() {
    Scene sc(16, 16, PipeFmt::kNone);
    const uint32_t patches = 5, nv = 7, level = 4;
    const std::vector<uint32_t> zero(64);
    const pipe::Mem count = buf(zero.data(), 16), sum = buf(zero.data(), patches * 4), im = buf(zero.data(), 25 * 4);
    sc.shaders(vs_pass(0), nullptr);
    sc.st.gfx_sbuf[pipe::kStageTcs][1] = count, sc.st.gfx_sbuf[pipe::kStageTcs][4] = sum, sc.st.gfx_sbuf[pipe::kStageTes][4] = sum;
    pipe::Texture& t = sc.st.gfx_img[pipe::kStageTes][2].tex;
    t.mem = im, t.fmt = PipeFmt::kR32Uint, t.target = abi::PipeTexTarget::k2D, t.width = t.height = 5, t.depth = t.levels = 1;
    sc.st.tcs = stage_custom(Stage::kTessCtrl, [&](Module& m) {
        m.patch_vertices = nv;
        m.sbuf(1, true), m.sbuf(4, true);
        const uint32_t id = m.input(Sem::kInvocationId), pr = m.input(Sem::kPrimitiveId), r = m.temp(2), one = m.imm_u(1, 2, 0, 0);
        Inst& a = m.emit(Op::kAtomG, rdst(r, 1), msrc(one, swz_rep(2)), msrc(one, 0), msrc(one, 0));
        a.unit = 1, a.atom = AtomOp::kAdd;
        m.emit(Op::kShl, rdst(r + 1, 1), isrc(pr, 0), msrc(one, swz_rep(1)));
        Inst& b = m.emit(Op::kAtomG, rdst(r, 1), rsrc(r + 1, 0), isrc(id, 0), isrc(id, 0));
        b.unit = 4, b.atom = AtomOp::kAdd;
        m.emit(Op::kBarrier);
        m.emit(Op::kLdG, rdst(r, 1), rsrc(r + 1, 0)).unit = 4;
        m.emit(Op::kU2F, odst(m.output(Sem::kGeneric, 0), 1), rsrc(r, 0));
        const uint32_t lv = m.imm_f(level, level, level, level);
        m.emit(Op::kMov, odst(m.output(Sem::kTessOuter)), msrc(lv)), m.emit(Op::kMov, odst(m.output(Sem::kTessInner, 0, 3), 3), msrc(lv));
    });
    sc.st.tes = stage_custom(Stage::kTessEval, [&](Module& m) {
        m.domain = Domain::kQuads;
        m.sbuf(4, false), m.image(2, TexTarget::k2D, TexRet::kUint, true);
        const uint32_t r = m.temp(3), o = m.output(Sem::kGeneric, 0);
        m.emit(Op::kMul, rdst(r), isrc(m.input(Sem::kTessCoord)), msrc(m.imm_f(level, level, 0, 0)));
        m.emit(Op::kF2I, rdst(r), rsrc(r));
        m.emit(Op::kIAdd, rdst(r + 1), rsrc(r), msrc(m.imm_u(10, 20, 0, 0)));
        m.emit(Op::kIAdd, rdst(r + 1), rsrc(r + 1, swz_rep(0)), rsrc(r + 1, swz_rep(1)));
        Inst& i = m.emit(Op::kStImg, {File::kNone, 15, false, 0, 0, kNoRel}, rsrc(r), rsrc(r + 1));
        i.unit = 2, i.target = TexTarget::k2D;
        m.emit(Op::kShl, rdst(r + 2, 1), isrc(m.input(Sem::kPrimitiveId), 0), msrc(m.imm_u(2, 2, 2, 2)));
        m.emit(Op::kLdG, rdst(r + 2, 1), rsrc(r + 2, 0)).unit = 4;
        m.emit(Op::kU2F, odst(o, 1), rsrc(r + 2, 0)), m.emit(Op::kMov, odst(o, 2), gsrc(nv - 1, m.input(Sem::kGeneric, 0), 0));
        m.emit(Op::kMov, odst(m.output(Sem::kPosition)), msrc(m.imm_f(0, 0, 0, 1)));
    });
    sc.st.patch_vertices = 3;
    sc.verts(std::vector<float>(4 * 3 * patches), 1);
    const uint32_t points = patches * level * level * 6;
    const std::vector<float> none(points * 4);
    const pipe::Mem so = buf(none.data(), none.size() * 4);
    const pipe::StreamDecl dec{Sem::kGeneric, 0, 0, 4, 0, 0};
    sc.st.so.nbuf = sc.st.so.ndecl = 1, sc.st.so.decl = &dec, sc.st.so.buf[0] = {so, 16};
    CHECK(sc.draw(abi::PipePrim::kPatches, 3 * patches));
    const uint32_t* w = reinterpret_cast<const uint32_t*>(vram.data() + sum.vram);
    uint32_t bad = 0;
    for (uint32_t p = 0; p < patches; ++p) bad += w[p] != nv * (nv - 1) / 2;
    CHECKM(!bad && *reinterpret_cast<const uint32_t*>(vram.data() + count.vram) == nv * patches, "%u sums wrong, %u invocations", bad,
           *reinterpret_cast<const uint32_t*>(vram.data() + count.vram));
    const float* o = reinterpret_cast<const float*>(vram.data() + so.vram);
    for (uint32_t i = 0; i < points; ++i) bad += o[4 * i] != 21 || o[4 * i + 1] != 21;
    w = reinterpret_cast<const uint32_t*>(vram.data() + im.vram);
    for (uint32_t i = 0; i < 25; ++i) bad += w[i] != i % 5 + i / 5 + 30;
    CHECKM(!bad, "%u values wrong", bad);
}
