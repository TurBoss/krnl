// intel-xe Gen12 shader compiler host test (see head.inc)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "head.inc"
#include "gens.inc"
#include "geom.inc"
#include "cull.inc"
#include "wide.inc"
#include "vote.inc"
#include "sample.inc"
#include "storage.inc"
#include "stores.inc"
#include "tess.inc"
#include "fp64.inc"

static void random_programs(unsigned count) {
    unsigned bad = 0, total = 0, fallback = 0;
    for (unsigned i = 0; i < count; ++i) {
        RandProg g;
        const Module m = g.build(0x1234567ull + i * 0x9e3779b97f4a7c15ull, i & 1);
        RunOpts o;
        o.quiet = true;
        o.rel = 1e-5f;
        char n[48];
        std::snprintf(n, sizeof(n), "random%u", i);
        eu::Program p;
        if (!diff_run(n, m, gen_default, 4, o, nullptr, &p)) ++bad;
        total += p.insts;
    }
    std::printf("  %u random programs: %u failing, %u fall back, %u instructions\n", count, bad, fallback, total);
}

// RET inside nested loops and branches: returned lanes stay off until the end of the program
static Module ret_flow(bool vs) {
    Module m;
    m.stage = vs ? Stage::kVertex : Stage::kFragment;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1);
    const uint32_t o = m.output(vs ? Sem::kGeneric : Sem::kColor), o1 = m.output(vs ? Sem::kGeneric : Sem::kColor, 1);
    const uint32_t t = m.temp(4);
    m.emit(Op::kMov, ir::odst(o1), ir::isrc(a));
    m.emit(Op::kMov, ir::rdst(t, 1), immu(m, 0, 0, 0, 0));
    m.emit(Op::kLoop);
    m.emit(Op::kUGe, ir::rdst(t + 1, 1), rep(ir::rsrc(t), 0), immu(m, 4, 0, 0, 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 1), 0));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kMov, ir::rdst(t, 2), immu(m, 0, 0, 0, 0));
    m.emit(Op::kLoop);
    m.emit(Op::kUGe, ir::rdst(t + 1, 1), rep(ir::rsrc(t), 1), immu(m, 3, 0, 0, 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 1), 0));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kAdd, ir::odst(o, 1), ir::Src{File::kOutput, ir::swz_rep(0), false, false, 0, 0, o, ir::kNoRel}, rep(ir::isrc(a), 2));
    m.emit(Op::kSgt, ir::rdst(t + 2, 1), ir::Src{File::kOutput, ir::swz_rep(0), false, false, 0, 0, o, ir::kNoRel},
           rep(ir::isrc(b), 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 0));
    m.emit(Op::kMov, ir::odst(o, 2), imm4(m, 9, 9, 9, 9));
    m.emit(Op::kRet);
    m.emit(Op::kEndIf);
    m.emit(Op::kIAdd, ir::rdst(t, 2), rep(ir::rsrc(t), 1), immu(m, 1, 1, 1, 1));
    m.emit(Op::kEndLoop);
    m.emit(Op::kMov, ir::odst(o, 4), rep(ir::isrc(b), 1));
    m.emit(Op::kIAdd, ir::rdst(t, 1), rep(ir::rsrc(t), 0), immu(m, 1, 0, 0, 0));
    m.emit(Op::kEndLoop);
    m.emit(Op::kSlt, ir::rdst(t + 3, 1), rep(ir::isrc(b), 2), imm4(m, 0, 0, 0, 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 3), 0));
    m.emit(Op::kMov, ir::odst(o1, 2), imm4(m, 7, 7, 7, 7));
    m.emit(Op::kRet);
    m.emit(Op::kElse);
    m.emit(Op::kMov, ir::odst(o1, 4), imm4(m, 5, 5, 5, 5));
    m.emit(Op::kEndIf);
    m.emit(Op::kMov, ir::odst(o, 8), ir::Src{File::kOutput, ir::swz_rep(0), false, false, 0, 0, o, ir::kNoRel});
    m.emit(Op::kRet);
    m.emit(Op::kMov, ir::odst(o, 8), imm4(m, 3, 3, 3, 3));
    return m;
}

// KILL in a loop whose counter only advances on the pixels that stay: discarded ones never reach its end
static Module kill_loop(bool nested) {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t a = m.input(Sem::kGeneric, 0), o = m.output(Sem::kColor), t = m.temp(3);
    m.emit(Op::kMov, ir::rdst(t), immu(m, 0, 1, 0, 0));
    if (nested) m.emit(Op::kLoop);
    m.emit(Op::kLoop);
    m.emit(Op::kUGe, ir::rdst(t + 1, 1), rep(ir::rsrc(t), 0), immu(m, 5, 0, 0, 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 1), 0));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kSlt, ir::rdst(t + 2, 1), rep(ir::isrc(a), 0), imm4(m, 0, 0, 0, 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 0));
    m.emit(Op::kMov, ir::rdst(t, 2), immu(m, 0, 0, 0, 0)); // no progress from here on
    m.emit(Op::kKill);
    m.emit(Op::kElse);
    m.emit(Op::kAdd, ir::odst(o), ir::Src{File::kOutput, ir::kSwzId, false, false, 0, 0, o, ir::kNoRel}, ir::isrc(a));
    m.emit(Op::kEndIf);
    m.emit(Op::kIAdd, ir::rdst(t, 1), rep(ir::rsrc(t), 0), rep(ir::rsrc(t), 1));
    m.emit(Op::kEndLoop);
    if (nested) m.emit(Op::kBreak), m.emit(Op::kEndLoop);
    m.emit(Op::kAdd, ir::odst(o, 8), ir::Src{File::kOutput, ir::kSwzId, false, false, 0, 0, o, ir::kNoRel}, imm4(m, 1, 1, 1, 1));
    return m;
}

// 700 element scalar array filled in a loop, then read and updated under lane-varying control flow
static Module big_array() {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t a = m.input(Sem::kGeneric, 0), o = m.output(Sem::kColor);
    const uint32_t arr = m.temp(700), t = m.temp(3);
    m.array(arr, 700);
    m.emit(Op::kMov, ir::rdst(t, 1), immu(m, 0, 0, 0, 0));
    m.emit(Op::kLoop);
    m.emit(Op::kUGe, ir::rdst(t + 1, 1), rep(ir::rsrc(t), 0), immu(m, 700, 0, 0, 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 1), 0));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    ir::Dst d = ir::rdst(arr, 2);
    d.rel = t, d.rel_comp = 0;
    m.emit(Op::kI2F, d, rep(ir::rsrc(t), 0));
    m.emit(Op::kIAdd, ir::rdst(t, 1), rep(ir::rsrc(t), 0), immu(m, 1, 0, 0, 0));
    m.emit(Op::kEndLoop);
    m.emit(Op::kF2I, ir::rdst(t), ir::isrc(a)); // out of range lanes read 0
    m.emit(Op::kSgt, ir::rdst(t + 1, 1), rep(ir::isrc(a), 1), imm4(m, 0, 0, 0, 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 1), 0));
    m.emit(Op::kMov, d, rep(ir::isrc(a), 2));
    m.emit(Op::kMov, ir::rdst(arr + 5, 2), rep(ir::isrc(a), 3));
    m.emit(Op::kEndIf);
    ir::Src s = rep(ir::rsrc(arr), 1);
    s.rel = t, s.rel_comp = 0;
    m.emit(Op::kMov, ir::odst(o, 1), s);
    m.emit(Op::kMov, ir::odst(o, 2), rep(ir::rsrc(arr + 5), 1));
    m.emit(Op::kMov, ir::odst(o, 4), rep(ir::rsrc(arr + 699), 1));
    return m;
}

// Program info the driver consumes
static void info_checks() {
    eu::Program p;
    const char* err = nullptr;
    CHECK(eu::compile(vp_transform(), eu::CgOptions{}, p, &err), "vp_transform: %s", err);
    CHECK(p.vs_attrs.size() == 3 && p.vertex_id && !p.instance_id && p.urb_read_regs == 2 && p.point_size && p.clip_mask == 0xf,
          "vp info attrs %zu vid %d rl %u psize %d clip %u", p.vs_attrs.size(), p.vertex_id, p.urb_read_regs, p.point_size,
          p.clip_mask);
    CHECK(p.push.size() == 2 * p.push_regs && p.push.size() && p.push[0].binding == eu::kDriverCb, "vp push layout");
    CHECK(p.vue_slots == 2 + p.vue.size() && p.vue.size() >= 2 && p.vue[0].sem == Sem::kClipDist, "vp vue %u", p.vue_slots);
    CHECK(eu::compile(fp_misc(), eu::CgOptions{}, p, &err), "fp_misc: %s", err);
    CHECK(p.src_depth && p.src_w && p.writes_depth && p.color_mask == 0x9 && !p.kills, "fp_misc info");
    CHECK(p.bary_mask == ((1u << 0) | (1u << 1) | (1u << 3)), "fp_misc bary modes %x", p.bary_mask);
    bool flat = false;
    for (const eu::FsInput& f : p.fs_inputs) flat |= f.sem == Sem::kGeneric && f.index == 7 && f.flat;
    CHECK(flat && p.fs_inputs.size() == 5, "fp_misc flat generic 7, %zu inputs", p.fs_inputs.size());
    CHECK(eu::compile(fp_flow(2), eu::CgOptions{}, p, &err) && p.kills, "kill flag");
    Module none;
    none.stage = Stage::kFragment;
    err = nullptr;
    CHECK(eu::compile(none, eu::CgOptions{}, p, &err) && !p.color_mask, "empty fs compiles to a null RT write: %s mask %x", err ? err : "-", p.color_mask);
    Module bad = vp_transform();
    bad.cbuf(15, 1);
    bad.emit(Op::kMov, ir::odst(0), ir::csrc(15, 0));
    CHECK(eu::compile(bad, eu::CgOptions{}, p, &err), "second constant buffer: %s", err);
}

static void programs(const RunOpts& o, const std::vector<uint8_t>* cb, const std::vector<uint8_t>* cbt) {
    diff_run("vp_transform", vp_transform(), gen_default, 24, o, cbt);
    {
        RunOpts po = o;
        po.cg.max_push_regs = 1; // driver vec4 + one more: the rest is pulled
        diff_run("vp_transform_pull", vp_transform(), gen_default, 24, po, cbt);
    }
    {
        std::vector<uint8_t> cl[16];
        const float v[16] = {0.3f, 0.5f, 0.8f, 0, 0.2f, 0.3f, 0.4f, 1, 0.05f, 0.05f, 0.1f, 0, 0.9f, 0.8f, 0.7f, 12};
        cl[0].assign(sizeof(v), 0);
        std::memcpy(cl[0].data(), v, sizeof(v));
        RunOpts lo = o;
        lo.rel = 2e-3f;
        diff_run("vp_lighting", vp_lighting(), gen_default, 24, lo, cl);
    }
    for (unsigned k = 0; k < 5; ++k) {
        char n[32];
        std::snprintf(n, sizeof(n), "fp_alu%u", k);
        RunOpts ao = o;
        ao.rel = k == 2 ? 2e-3f : 2e-4f;
        diff_run(n, fp_alu2(k), gen_default, 24, ao, cb);
    }
    for (unsigned k = 0; k < 5; ++k) {
        char n[32];
        std::snprintf(n, sizeof(n), "int_ops%u", k);
        RunOpts io = o;
        io.exact = true;
        diff_run(n, int_ops(k), gen_int, 48, io);
        std::snprintf(n, sizeof(n), "fp_int_ops%u", k);
        diff_run(n, as_fragment(int_ops(k)), gen_int, 96, io);
    }
    {
        RunOpts io = o;
        io.exact = true;
        diff_run("bit_fields", bit_fields(), gen_int, 48, io);
    }
    for (unsigned k = 0; k < 4; ++k) {
        char n[32];
        std::snprintf(n, sizeof(n), "fp_flow%u", k);
        diff_run(n, fp_flow(k), gen_default, 64, o);
        RunOpts po = o;
        po.lanes = 0x6e; // partially covered subspans
        std::snprintf(n, sizeof(n), "fp_flow%u_partial", k);
        diff_run(n, fp_flow(k), gen_default, 16, po);
    }
    diff_run("fp_kill_loop", kill_loop(false), gen_default, 64, o);
    diff_run("fp_kill_nested_loop", kill_loop(true), gen_default, 64, o);
    diff_run("vp_ret_flow", ret_flow(true), gen_default, 32, o);
    diff_run("fp_ret_flow", ret_flow(false), gen_default, 32, o);
    {
        std::vector<uint8_t> ca[16];
        float v[64];
        for (unsigned k = 0; k < 64; ++k) v[k] = float(k) * 0.25f;
        ca[0].assign(sizeof(v), 0);
        std::memcpy(ca[0].data(), v, sizeof(v));
        diff_run("vp_arrays", vp_arrays(), gen_arrays, 48, o, ca);
        RunOpts so = o;
        so.cg.max_array_regs = 0;
        eu::Program sp;
        diff_run("vp_arrays_scratch", vp_arrays(), gen_arrays, 48, so, ca, &sp);
        CHECK(sp.spilled || sp.scratch == 8 * 4 * 32, "vp_arrays scratch bytes %u", sp.scratch);
        diff_run("fp_big_array", big_array(), gen_default, 8, o, nullptr, &sp);
        CHECK(sp.spilled || sp.scratch == 700 * 32, "fp_big_array scratch bytes %u", sp.scratch);
    }
    for (const bool loop : {false, true})
        for (const uint32_t live : {1u, 2u, 5u, 8u, 12u}) {
            RunOpts so = o;
            so.cg.max_array_regs = 0;
            char n[48];
            std::snprintf(n, sizeof(n), "masked_header_%s%u", loop ? "loop" : "if", live);
            diff_run(n, masked_header(loop, live), gen_default, 16, so);
        }
    {
        RunOpts so = o;
        so.cg.max_array_regs = 0;
        diff_run("scratch_order", scratch_order(), gen_default, 16, so);
    }
    diff_run("fp_misc", fp_misc(), gen_misc, 24, o);
    diff_run("fp_layer", fp_layer(), gen_int, 24, o);
    diff_run("vp_layer", vp_layer(false), gen_int, 24, o);
    diff_run("vp_layer_psize", vp_layer(true), gen_int, 24, o);
    diff_run("fp_dual", fp_dual(false, false, false), gen_default, 16, o);
    diff_run("fp_dual_depth", fp_dual(true, false, false), gen_default, 16, o);
    diff_run("fp_dual_kill", fp_dual(true, true, false), gen_default, 16, o);
    diff_run("fp_dual_only", fp_dual_only(false, false), gen_default, 16, o);
    diff_run("fp_dual_only_depth_kill", fp_dual_only(true, true), gen_default, 16, o);
    diff_run("fp_dual_2rt", fp_dual(true, true, true), gen_default, 16, o);
    geometry(o, cbt);
    tessellation(o, cbt);
    distances(o);
    wide_inputs(o);
    votes(o), helpers(o);
    sample_programs(o);
    storage_programs();
    store_programs();
    {
        RunOpts fo = o;
        fo.cg.flatshade = true;
        diff_run("fp_misc_flatshade", fp_misc(), gen_misc, 8, fo);
    }

    struct TexCase {
        TexTarget t;
        Op op;
        uint8_t mask;
        bool fails;
    };
    const TexCase tex_cases[] = {
        {TexTarget::k2D, Op::kTex, 0xf, false},          {TexTarget::k2D, Op::kTxp, 0xb, false},
        {TexTarget::k2D, Op::kTxb, 0xf, false},          {TexTarget::k2D, Op::kTxl, 0x6, false},
        {TexTarget::k1D, Op::kTex, 0x9, false},          {TexTarget::k3D, Op::kTex, 0xf, false},
        {TexTarget::kRect, Op::kTex, 0x3, false},        {TexTarget::kCube, Op::kTex, 0xf, false},
        {TexTarget::kCube, Op::kTxl, 0xf, false},        {TexTarget::k1DArray, Op::kTex, 0xf, false},
        {TexTarget::k2DArray, Op::kTxb, 0xf, false},     {TexTarget::kCubeArray, Op::kTex, 0xf, false},
        {TexTarget::kShadow1D, Op::kTex, 0xf, false},    {TexTarget::kShadow2D, Op::kTxp, 0x9, false},
        {TexTarget::kShadow2D, Op::kTxl, 0x1, false},    {TexTarget::kShadowCube, Op::kTex, 0xf, false},
        {TexTarget::kShadow2DArray, Op::kTex, 0xf, false}, {TexTarget::k2D, Op::kTxd, 0xf, false},
        {TexTarget::k1DArray, Op::kTxd, 0x3, false},     {TexTarget::k3D, Op::kTxd, 0xf, false},
        {TexTarget::kCube, Op::kTxd, 0x7, false},        {TexTarget::kShadow2D, Op::kTxd, 0x1, false},
        {TexTarget::kShadow1D, Op::kTxd, 0xf, false},    {TexTarget::kShadow2DArray, Op::kTxd, 0xf, false},
        {TexTarget::kShadowCube, Op::kTxd, 0xf, false},  {TexTarget::kCubeArray, Op::kTxd, 0xf, false},
        {TexTarget::kCubeArray, Op::kTxs, 0xf, false},
        {TexTarget::k2D, Op::kTxf, 0xf, false},          {TexTarget::k2DArray, Op::kTxf, 0x5, false},
        {TexTarget::k3D, Op::kTxf, 0xf, false},          {TexTarget::k2D, Op::kTxs, 0xf, false},
        {TexTarget::kCube, Op::kTxs, 0x3, false},
        {TexTarget::kShadowRect, Op::kTex, 0xf, false},  {TexTarget::kShadowRect, Op::kTxp, 0x1, false},
        {TexTarget::kRect, Op::kTxd, 0xf, false},        {TexTarget::kShadowRect, Op::kTxd, 0xf, false},
        {TexTarget::k2D, Op::kTg4, 0xf, false},          {TexTarget::k2DArray, Op::kTg4, 0xd, false},
        {TexTarget::kCube, Op::kTg4, 0xf, false},        {TexTarget::kRect, Op::kTg4, 0xf, false},
        {TexTarget::kShadow2D, Op::kTg4, 0xf, false},    {TexTarget::kShadow2DArray, Op::kTg4, 0xf, false},
        {TexTarget::k1D, Op::kLodq, 0x3, false},         {TexTarget::k2D, Op::kLodq, 0xf, false},
        {TexTarget::k3D, Op::kLodq, 0x3, false},         {TexTarget::kCube, Op::kLodq, 0x2, false},
        {TexTarget::kShadow2D, Op::kLodq, 0x3, false},
    };
    for (const TexCase& c : tex_cases) {
        char n[48];
        std::snprintf(n, sizeof(n), "tex_t%u_%s_m%x", unsigned(c.t), ir::op_info(c.op).name, c.mask);
        RunOpts to = o;
        to.rel = 1e-3f;
        to.exact = c.op == Op::kTxf || c.op == Op::kTxs;
        to.expect_fail = c.fails;
        for (const uint8_t unit : {3, 16, 31})
            diff_run(n, fp_tex(c.t, c.op, c.mask, c.op == Op::kTex && c.t == TexTarget::k2D, unit), gen_tex, 12, to);
        if (c.op == Op::kTxs || c.op == Op::kTxp || c.op == Op::kLodq || !ir::offset_axes(c.t)) continue;
        std::snprintf(n, sizeof(n), "tex_off_t%u_%s_m%x", unsigned(c.t), ir::op_info(c.op).name, c.mask);
        static const int8_t offs[3][3] = {{1, -2, 3}, {-8, 7, -1}, {0, 0, 5}};
        for (const auto& off : offs)
            for (const uint8_t unit : {3, 31}) diff_run(n, fp_tex(c.t, c.op, c.mask, false, unit, off), gen_tex, 12, to);
    }
    for (const Op op : {Op::kTxf, Op::kTxd, Op::kTxl, Op::kTxb})
        for (const bool scratch : {false, true}) {
            RunOpts to = o;
            to.rel = 1e-3f;
            to.cg.max_push_regs = 0, to.cg.max_array_regs = 0;
            char n[48];
            std::snprintf(n, sizeof(n), "tex_%s_%s", ir::op_info(op).name, scratch ? "scratch" : "pulled");
            diff_run(n, fp_tex_operands(op, scratch), gen_default, 8, to, cbt);
        }
    {
        Module vt = fp_tex(TexTarget::k2DArray, Op::kTxb, 0xf); // vertex stage: bias treated as lod
        vt.stage = Stage::kVertex;
        vt.inputs.clear();
        vt.input(Sem::kGeneric, 0), vt.input(Sem::kGeneric, 4), vt.input(Sem::kGeneric, 5);
        vt.outputs[0].sem = Sem::kGeneric;
        RunOpts to = o;
        to.rel = 1e-3f;
        diff_run("vp_tex_2darray_txb", vt, gen_tex, 8, to);
    }
}

int main(int argc, char** argv) {
    if (brwcheck_init(0x4905)) {
        std::printf("brwcheck_init failed\n");
        return 1;
    }
    info_checks();
    RunOpts o;
    std::vector<uint8_t> cb[16];

    std::printf("differential runs:\n");
    gen_cbuf_alu(cb);
    std::vector<uint8_t> cbt[16];
    {
        float v[32];
        for (unsigned k = 0; k < 32; ++k) v[k] = 0.1f * float(k) - 1.0f;
        cbt[0].assign(sizeof(v), 0);
        std::memcpy(cbt[0].data(), v, sizeof(v));
    }
    if (const char* only = getenv("XE_CG_ONLY"); only && !std::strcmp(only, "fp64")) { // seeds, "turn"
        const unsigned n = argc > 1 ? unsigned(std::atoi(argv[1])) : 24;
        g_turn = argc > 2;
        doubles(n);
        g_max_grfs = 20, doubles(n / 4 + 1), g_max_grfs = 0;
        g_optimize = false, doubles(n / 4 + 1), g_optimize = true;
        std::printf("%u programs, %u spilled: %d checks, %d failures\n", g_programs, g_spilled, g_checks, g_fail);
        return g_fail ? 1 : 0;
    }
    if (const char* only = getenv("XE_CG_ONLY"); only && !std::strcmp(only, "tess")) { // in all the ways programs() runs below
        tessellation(o, cbt);
        g_optimize = false, tessellation(o, cbt), g_optimize = true;
        for (const unsigned grfs : {6u, 8u, 12u, 20u}) g_max_grfs = grfs, tessellation(o, cbt);
        std::printf("%u programs, %u spilled: %d checks, %d failures\n", g_programs, g_spilled, g_checks, g_fail);
        return g_fail ? 1 : 0;
    }
    if (const char* only = getenv("XE_CG_ONLY"); only && !std::strcmp(only, "vote")) {
        votes(o), helpers(o);
        std::printf("%u programs, %u spilled: %d checks, %d failures\n", g_programs, g_spilled, g_checks, g_fail);
        return g_fail ? 1 : 0;
    }
    programs(o, cb, cbt);

    std::printf("register pressure:\n");
    for (unsigned live : {8u, 16u, 20u, 48u, 200u}) {
        RunOpts so = o;
        so.rel = 1e-3f;
        char n[32];
        std::snprintf(n, sizeof(n), "vp_pressure%u", live);
        eu::Program sp;
        diff_run(n, vp_pressure(live), gen_default, 8, so, nullptr, &sp);
        CHECK(!sp.spilled == (live <= 20), "%s: %u values spilled", n, sp.spilled);
    }

    std::printf("random programs:\n");
    random_programs(400);
    g_optimize = false;
    programs(o, cb, cbt);
    random_programs(200);
    g_optimize = true;
    // every program again with registers for little more than the spill cache
    for (const unsigned grfs : {6u, 8u, 12u, 20u}) {
        g_max_grfs = grfs;
        programs(o, cb, cbt);
        random_programs(200);
    }

    std::printf("%u programs (%u instructions) Mesa-validated: %u, SWSB hazard-checked (loop free): %u\n", g_programs, g_insts,
                g_validated, g_hazard_checked);
    std::printf("%u programs spilled\n", g_spilled);
    std::printf("cube samples checked for scaled coordinates: %u SIMD8, %u SIMD16 lanes\n", g_cubes[0], g_cubes[1]);
    CHECK(g_cubes[0] && g_cubes[1], "cube coordinates not exercised");
    std::printf("intel-xe cg test: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
