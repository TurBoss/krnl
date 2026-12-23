// Clip and cull distances of the intel-xe compiler host test: what the clipper tests and what later stages read
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static void dist_outputs(Module& m, Sem sem, uint32_t n, uint32_t out[2]) {
    for (uint32_t k = 0; k < n; k += 4) out[k / 4] = m.output(sem, uint8_t(k / 4), uint8_t((1u << std::min(n - k, 4u)) - 1));
}

// n clip and c cull distances, cull ones declared first or last, some of them from a shared register
static Module vp_distances(uint32_t n, uint32_t c, bool cull_first) {
    Module m;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1);
    uint32_t clip[2] = {}, cull[2] = {};
    if (cull_first) dist_outputs(m, Sem::kCullDist, c, cull);
    m.emit(Op::kMov, ir::odst(m.output(Sem::kPosition)), ir::isrc(a));
    dist_outputs(m, Sem::kClipDist, n, clip);
    if (!cull_first) dist_outputs(m, Sem::kCullDist, c, cull);
    m.emit(Op::kMov, ir::odst(m.output(Sem::kGeneric, 3)), ir::isrc(b));
    auto write = [&](uint32_t o, uint32_t k, float f) {
        const ir::Dst d = ir::odst(o, m.outputs[o].mask);
        m.emit(Op::kMad, d, ir::isrc(k / 4 ? a : b), imm4(m, f, f, f, f), ir::isrc(a));
    };
    for (uint32_t k = 0; k < n; k += 4) write(clip[k / 4], k, 1.5f);
    for (uint32_t k = 0; k < c; k += 4) write(cull[k / 4], k, 2.5f);
    return m;
}

static Module gs_distances(uint32_t n, uint32_t c) {
    Module m = gs_module(GsPrim::kTriangles, GsPrim::kTriangles, 3);
    const uint32_t p = m.input(Sem::kPosition), d0 = m.input(Sem::kClipDist, 0), c0 = m.input(Sem::kCullDist, 0), c1 = m.input(Sem::kCullDist, 1);
    const uint32_t op = m.output(Sem::kPosition);
    uint32_t clip[2] = {}, cull[2] = {};
    dist_outputs(m, Sem::kClipDist, n, clip), dist_outputs(m, Sem::kCullDist, c, cull);
    for (uint32_t v = 0; v < 3; ++v) {
        m.emit(Op::kMov, ir::odst(op), gsrc(p, v));
        for (uint32_t k = 0; k < n; k += 4) m.emit(Op::kMul, ir::odst(clip[k / 4], m.outputs[clip[k / 4]].mask), gsrc(d0, v), gsrc(k ? c1 : p, v));
        for (uint32_t k = 0; k < c; k += 4) m.emit(Op::kMul, ir::odst(cull[k / 4], m.outputs[cull[k / 4]].mask), gsrc(k ? c1 : c0, v), gsrc(p, v));
        m.emit(Op::kEmit);
    }
    return m;
}

static Module fp_cull() {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t a = m.input(Sem::kCullDist, 0), b = m.input(Sem::kCullDist, 1);
    m.emit(Op::kMad, ir::odst(m.output(Sem::kColor)), ir::isrc(a), imm4(m, 2, 3, 4, 5), ir::isrc(b));
    return m;
}

static uint32_t g_dist_runs;

static void distances(const RunOpts& o) {
    char name[48];
    eu::Program p;
    const char* err = nullptr;
    for (uint32_t n = 0; n <= 8; ++n)
        for (uint32_t c = 0; n + c <= 8; ++c)
            for (const bool first : {false, true}) {
                std::snprintf(name, sizeof(name), "vp_dist%u_%u%s", n, c, first ? "_first" : "");
                diff_run(name, vp_distances(n, c, first), gen_default, 4, o, nullptr, &p);
                CHECK(p.clip_mask == (1u << n) - 1 && __builtin_popcount(p.cull_mask) == int(c) && !(p.clip_mask & p.cull_mask), "%s: masks %x %x",
                      name, p.clip_mask, p.cull_mask);
                ++g_dist_runs;
            }
    for (const auto& k : {std::pair{0u, 4u}, {3u, 5u}, {4u, 4u}, {1u, 2u}, {0u, 8u}, {5u, 3u}, {2u, 6u}}) {
        std::snprintf(name, sizeof(name), "gs_dist%u_%u", k.first, k.second);
        diff_gs(name, gs_distances(k.first, k.second), 8, o, nullptr, &p);
        CHECK(p.clip_mask == (1u << k.first) - 1 && __builtin_popcount(p.cull_mask) == int(k.second), "%s: masks %x %x", name, p.clip_mask, p.cull_mask);
    }
    diff_run("fp_cull", fp_cull(), gen_default, 8, o, nullptr, &p);
    CHECK(p.fs_inputs.size() == 2 && p.fs_inputs[0].sem == Sem::kCullDist && p.fs_inputs[1].index == 1, "fp_cull inputs");
    for (const auto& k : {std::pair{8u, 1u}, {5u, 4u}, {1u, 8u}})
        CHECK(!eu::compile(vp_distances(k.first, k.second, false), eu::CgOptions{}, p, &err) && err, "%u clip and %u cull distances", k.first, k.second);
}
