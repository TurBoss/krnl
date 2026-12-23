// Fragment shaders that depend on single samples: built-ins, interpolation functions and the sample mask
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static Module fp_sample_vars(bool id, bool pos, bool mask, bool coord) {
    Module m;
    m.stage = ir::Stage::kFragment;
    const uint32_t o = m.output(Sem::kColor), t = m.temp(2);
    m.emit(Op::kMov, ir::rdst(t), ir::isrc(m.input(Sem::kGeneric, 0)));
    if (id) {
        m.emit(Op::kI2F, ir::rdst(t + 1), ir::isrc(m.input(Sem::kSampleId, 0, ir::Interp::kFlat)));
        m.emit(Op::kAdd, ir::rdst(t, 3), ir::rsrc(t), ir::rsrc(t + 1));
    }
    if (pos) m.emit(Op::kAdd, ir::rdst(t, 6), ir::rsrc(t), ir::swizzled(ir::isrc(m.input(Sem::kSamplePos, 0, ir::Interp::kFlat)), ir::swz(0, 0, 1, 1)));
    if (mask) {
        m.emit(Op::kU2F, ir::rdst(t + 1), ir::isrc(m.input(Sem::kSampleMask, 0, ir::Interp::kFlat)));
        m.emit(Op::kAdd, ir::rdst(t, 9), ir::rsrc(t), ir::rsrc(t + 1));
    }
    if (coord) m.emit(Op::kAdd, ir::rdst(t), ir::rsrc(t), ir::isrc(m.input(Sem::kFragCoord)));
    m.emit(Op::kMov, ir::odst(o), ir::rsrc(t));
    return m;
}

// Inputs of every kind at the centroid, a constant and a computed sample, a constant and a computed offset
static Module fp_interp(bool flow, bool mask = false) {
    Module m;
    m.stage = ir::Stage::kFragment;
    const uint32_t o = m.output(Sem::kColor), t = m.temp(4);
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1, ir::Interp::kNoPerspective);
    const uint32_t c = m.input(Sem::kGeneric, 2, ir::Interp::kFlat), d = m.input(Sem::kGeneric, 3);
    m.inputs[d].centroid = true;
    auto add = [&](Op op, uint32_t in, ir::Src at) {
        m.emit(op, ir::rdst(t + 1), ir::isrc(in), at);
        m.emit(Op::kMad, ir::rdst(t), ir::rsrc(t + 1), ir::rsrc(t), imm4(m, 0.5f, 0.75f, -0.5f, 1.0f));
    };
    m.emit(Op::kMul, ir::rdst(t + 2), ir::isrc(a), imm4(m, 8, 8, 8, 8));
    m.emit(Op::kF2I, ir::rdst(t + 2), ir::rsrc(t + 2)); // any integer
    m.emit(Op::kMov, ir::rdst(t), ir::isrc(d));
    if (flow) {
        m.emit(Op::kSlt, ir::rdst(t + 3), rep(ir::isrc(d), 0), imm4(m, 0, 0, 0, 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t + 3), 0));
    }
    for (const uint32_t in : {a, b, c, d}) {
        add(Op::kInterpC, in, {});
        for (uint32_t n = 0; n < 16; n += 5) add(Op::kInterpS, in, ir::msrc(m.imm_u(n, 0, 0, 0)));
        add(Op::kInterpS, in, rep(ir::rsrc(t + 2), in & 3));
        add(Op::kInterpO, in, imm4(m, -0.5f, 0.4375f, 0, 0));
        add(Op::kInterpO, in, ir::swizzled(ir::isrc(b), ir::swz(2, 3, 0, 0)));
    }
    if (flow) m.emit(Op::kEndIf);
    if (mask) {
        m.emit(Op::kU2F, ir::rdst(t + 1), ir::isrc(m.input(Sem::kSampleMask, 0, ir::Interp::kFlat)));
        m.emit(Op::kMad, ir::rdst(t), ir::rsrc(t + 1), imm4(m, 1, 2, 3, 4), ir::rsrc(t));
    }
    m.emit(Op::kInterpO, ir::rdst(t + 1, 6), ir::isrc(b), imm4(m, 0.25f, -0.125f, 0, 0)); // two components, saturated
    m.code.back().dst.sat = true;
    m.emit(Op::kAdd, ir::odst(o), ir::rsrc(t), ir::swizzled(ir::rsrc(t + 1), ir::swz(1, 2, 2, 1)));
    return m;
}

static Module fp_sample_mask(bool color, bool depth, bool kill, uint32_t targets, bool dual) {
    Module m;
    m.stage = ir::Stage::kFragment;
    const uint32_t a = m.input(Sem::kGeneric, 0), t = m.temp();
    if (kill) m.emit(Op::kKill, {}, rep(ir::isrc(a), 2));
    for (uint32_t r = 0; color && r < targets; ++r) m.emit(Op::kMul, ir::odst(m.output(Sem::kColor, uint8_t(r))), ir::isrc(a), imm4(m, 1, 2, float(r), 4));
    if (dual) m.emit(Op::kAdd, ir::odst(m.output(Sem::kColor1)), ir::isrc(a), ir::isrc(a));
    if (depth) m.emit(Op::kMov, ir::odst(m.output(Sem::kDepth), 1), rep(ir::isrc(a), 1));
    m.emit(Op::kMul, ir::rdst(t), ir::isrc(a), imm4(m, 30000, 0, 0, 0));
    m.emit(Op::kF2I, ir::rdst(t), ir::rsrc(t));
    m.emit(Op::kMov, ir::odst(m.output(Sem::kSampleMask), 1), ir::rsrc(t));
    return m;
}

static void sample_programs(const RunOpts& base) {
    char name[64];
    if (!gfx7()) return;
    for (const uint32_t n : {1u, 4u, 8u}) {
        if (gfx6() && n == 8) break;
        RunOpts o = base;
        o.planes = true, o.cg.samples = n, o.cg.sample_pos = gpu::pipe::sample_positions(n);
        for (uint32_t k = 1; k < 16; ++k) {
            std::snprintf(name, sizeof(name), "fp_sample_vars%u_%ux", k, n);
            o.lanes = k & 1 ? 0xff : 0xb7, o.lit = 0x5bd6;
            eu::Program p;
            diff_run(name, fp_sample_vars(k & 1, k & 2, k & 4, k & 8), gen_default, 8, o, nullptr, &p);
            CHECK(p.per_sample == (n > 1 && (k & (gfx6() ? 7 : 3))) && p.at_sample == (n > 1 && (k & 3)) && p.sample_table == (gfx6() && k & 4), "%s: dispatch", name);
        }
        o.lanes = 0xff;
        for (uint32_t ps = 0; ps < 2; ++ps) { // minSampleShading
            o.cg.per_sample = ps;
            std::snprintf(name, sizeof(name), "fp_sample_coord%u_%ux", ps, n);
            diff_run(name, fp_sample_vars(false, false, true, true), gen_default, 8, o);
            for (uint32_t flow = 0; flow < 2; ++flow) {
                std::snprintf(name, sizeof(name), "fp_interp%u%u_%ux", ps, flow, n);
                eu::Program p;
                RunOpts io = o;
                io.lanes = 0xff, io.lit = flow ? 0x5e5e : ~0u, io.rel = 2e-3f;
                diff_run(name, fp_interp(flow), gen_default, 16, io, nullptr, &p);
                CHECK(p.sample_table && p.pulls_bary == !gfx6(), "%s: interpolator", name);
                std::snprintf(name, sizeof(name), "fp_interp_mask%u%u_%ux", ps, flow, n);
                diff_run(name, fp_interp(flow, true), gen_default, 16, io, nullptr, &p);
                CHECK(p.per_sample == (n > 1 && (ps || gfx6())) && p.at_sample == (n > 1 && ps), "%s: dispatch", name);
            }
        }
    }
    for (const uint32_t n : {1u, 4u, 8u})
        for (uint32_t k = 0; k < (gfx6() && n == 8 ? 0 : 8); ++k) {
            RunOpts o = base;
            o.cg.samples = n, o.cg.sample_pos = gpu::pipe::sample_positions(n);
            std::snprintf(name, sizeof(name), "fp_sample_mask%u_%ux", k, n);
            diff_run(name, fp_sample_mask(k & 1, k & 2, k & 4, 1, false), gen_default, 8, o);
            std::snprintf(name, sizeof(name), "fp_sample_mask_dual%u_%ux", k, n);
            diff_run(name, fp_sample_mask(true, k & 2, k & 4, 1, true), gen_default, 8, o);
            for (const bool a0 : {false, true}) {
                o.cg.alpha_to_coverage = a0;
                std::snprintf(name, sizeof(name), "fp_sample_mask_rts%u%u_%ux", k, a0, n);
                diff_run(name, fp_sample_mask(true, k & 2, k & 4, 3, false), gen_default, 8, o);
            }
            const Module m = fp_sample_mask(true, k & 2, k & 4, 1, false);
            eu::CgOptions cg = o.cg;
            eu::Program p;
            cg.gen = g_gen;
            CHECK(eu::compile(m, cg, p, nullptr) && (p.simd == 16 && !p.simd16) == gfx6() && p.sample_mask, "one program of 16 channels on Gfx6");
        }
    if (!gfx6()) return;
    Module gm; // streams need numbers that the lowered programs use for their steps
    gm.stage = Stage::kGeometry, gm.gs_in = gm.gs_out = ir::GsPrim::kPoints, gm.gs_max_vertices = 2;
    gm.emit(Op::kMov, ir::odst(gm.output(Sem::kPosition)), imm4(gm, 0, 0, 0, 1));
    gm.emit(Op::kEmit);
    gm.emit(Op::kEmit).unit = 1;
    eu::CgOptions cg = base.cg;
    const gpu::Vec<eu::VueSlot> vue;
    eu::Program p;
    const char* err = nullptr;
    cg.gen = g_gen, cg.prev_vue = &vue;
    CHECK(!eu::compile(gm, cg, p, &err) && err && std::strstr(err, "vertex streams"), "streams: %s", err ? err : "-");
    gm.code[gm.code.size() - 1].unit = 0;
    err = nullptr;
    CHECK(eu::compile(gm, cg, p, &err), "one stream: %s", err ? err : "-");
}
