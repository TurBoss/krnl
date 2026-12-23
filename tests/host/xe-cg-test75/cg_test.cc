// intel-xe Gen12 shader compiler host test (see head.inc)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/pipe.h"
#include "head.inc"
#include "gens.inc"
#include "vote.inc"
#include "geom.inc"
#include "wide.inc"
#include "sample.inc"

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

// Pixels in odd columns are demoted, then a loop with a per row count and a discard: derivatives over helpers
static Module demote_loop(bool kill) {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t fc = m.input(Sem::kFragCoord), o = m.output(Sem::kColor), t = m.temp(3);
    m.emit(Op::kF2I, ir::rdst(t), ir::isrc(fc));
    m.emit(Op::kAnd, ir::rdst(t), ir::rsrc(t), immu(m, 7, 7, 0, 0));
    m.emit(Op::kAnd, ir::rdst(t + 1, 1), rep(ir::rsrc(t), 0), immu(m, 1, 1, 1, 1));
    m.emit(Op::kDemote, {}, rep(ir::rsrc(t + 1), 0));
    m.emit(Op::kMov, ir::rdst(t + 1, 2), immu(m, 0, 0, 0, 0));
    m.emit(Op::kMov, ir::rdst(t + 2, 1), imm4(m, 0, 0, 0, 0));
    m.emit(Op::kLoop);
    m.emit(Op::kUGe, ir::rdst(t + 1, 4), rep(ir::rsrc(t + 1), 1), rep(ir::rsrc(t), 1));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 1), 2));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kMad, ir::rdst(t + 2, 1), rep(ir::isrc(fc), 0), imm4(m, 2, 2, 2, 2), rep(ir::rsrc(t + 2), 0));
    m.emit(Op::kMad, ir::rdst(t + 2, 1), rep(ir::isrc(fc), 1), imm4(m, 5, 5, 5, 5), rep(ir::rsrc(t + 2), 0));
    if (kill) {
        m.emit(Op::kAnd, ir::rdst(t + 1, 8), rep(ir::rsrc(t), 0), immu(m, 6, 6, 6, 6));
        m.emit(Op::kIEq, ir::rdst(t + 1, 8), rep(ir::rsrc(t + 1), 3), immu(m, 2, 2, 2, 2));
        m.emit(Op::kKill, {}, rep(ir::rsrc(t + 1), 3));
    }
    m.emit(Op::kIAdd, ir::rdst(t + 1, 2), rep(ir::rsrc(t + 1), 1), immu(m, 1, 1, 1, 1));
    m.emit(Op::kEndLoop);
    m.emit(Op::kDdx, ir::odst(o, 1), rep(ir::rsrc(t + 2), 0));
    m.emit(Op::kDdy, ir::odst(o, 2), rep(ir::rsrc(t + 2), 0));
    m.emit(Op::kMov, ir::odst(o, 12), imm4(m, 1, 1, 1, 1));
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

// Bits of two values joined by complementary masks, at both widths
static Module bit_masks() {
    Module m;
    m.stage = Stage::kVertex;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1), t = m.temp(2);
    uint8_t n = 0;
    for (const uint32_t k : {0xff00ff00u, 1u, 0x00ffff00u}) {
        m.emit(Op::kAnd, ir::rdst(t), ir::isrc(a), immu(m, k, k, k, k));
        m.emit(Op::kAnd, ir::rdst(t + 1), ir::isrc(b), immu(m, ~k, ~k, ~k, k));
        m.emit(Op::kOr, ir::odst(m.output(Sem::kGeneric, n++)), ir::rsrc(t), ir::rsrc(t + 1));
    }
    return as_fragment(static_cast<Module&&>(m));
}

// Two colours for target 0, with or without depth and discarded pixels
static Module dual_source(bool depth, bool kill) {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1), t = m.temp();
    const uint32_t o = m.output(Sem::kColor), o1 = m.output(Sem::kColor1);
    m.emit(Op::kMad, ir::odst(o), ir::isrc(a), ir::isrc(b), ir::isrc(a));
    m.emit(Op::kAdd, ir::odst(o1), ir::isrc(a), ir::isrc(b));
    if (depth) m.emit(Op::kMul, ir::odst(m.output(Sem::kDepth), 1), rep(ir::isrc(a), 0), rep(ir::isrc(b), 1));
    if (kill) {
        m.emit(Op::kSlt, ir::rdst(t, 1), rep(ir::isrc(a), 2), imm4(m, 0, 0, 0, 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t), 0)), m.emit(Op::kKill), m.emit(Op::kEndIf);
    }
    return m;
}

// More outputs than a URB message takes
static Module many_outputs(uint32_t n) {
    Module m;
    m.stage = Stage::kVertex;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1), p = m.output(Sem::kPosition);
    m.emit(Op::kMov, ir::odst(p), ir::isrc(a));
    for (uint32_t k = 0; k < n; ++k) {
        const float f = float(k);
        m.emit(Op::kMad, ir::odst(m.output(Sem::kGeneric, uint8_t(k))), ir::isrc(a), ir::isrc(b), imm4(m, f, f + 1, f + 2, f + 3));
    }
    return m;
}

// LOD queries and gathers; comp selects the channel
static Module query(TexTarget t, Op op, uint32_t comp, const int8_t* off) {
    Module m = fp_tex(t, Op::kTex, 0xf, false, 3, off);
    ir::Inst& i = m.code[m.code.size() - 1];
    i.op = op;
    if (op == Op::kLodq) i.dst.mask = 3;
    if (op == Op::kTg4) {
        const ir::Src c = immu(m, comp, comp, comp, comp);
        m.code[m.code.size() - 1].src[1] = c;
    }
    return m;
}

// A vertex shader without attributes and ids, with constants or just literals
static Module no_inputs(bool constants) {
    Module m;
    m.stage = Stage::kVertex;
    if (constants) m.cbuf(0, 2);
    m.emit(Op::kMov, ir::odst(m.output(Sem::kPosition)), constants ? ir::csrc(0, 1) : imm4(m, 0.5f, -0.5f, 0.25f, 1));
    m.emit(Op::kMov, ir::odst(m.output(Sem::kGeneric, 0)), imm4(m, 1, 2, 3, 4));
    return m;
}

static void gfx6_programs(const RunOpts& o) {
    char n[48];
    for (const uint32_t k : {0u, 1u, 2u, 3u}) {
        std::snprintf(n, sizeof(n), "dual_source%u", k);
        diff_run(n, dual_source(k & 1, k & 2), gen_default, 32, o);
    }
    for (const uint32_t k : {1u, 11u, 12u, 13u, 14u, 25u, 26u, 27u, 32u}) {
        std::snprintf(n, sizeof(n), "many_outputs%u", k);
        diff_run(n, many_outputs(k), gen_default, 8, o);
    }
    RunOpts to = o;
    to.rel = 1e-3f;
    static const int8_t off[3] = {3, -5, 0};
    for (const TexTarget t : {TexTarget::k2D, TexTarget::k2DArray, TexTarget::kCube, TexTarget::kCubeArray, TexTarget::kShadow2D}) {
        std::snprintf(n, sizeof(n), "lodq_t%u", unsigned(t));
        diff_run(n, query(t, Op::kLodq, 0, nullptr), gen_tex, 12, to);
        for (const uint16_t swz : {0, 0xfac, 0xb24, 0x2cc}) // rgba, 0 in a, r in a and 1 in b, g in r
            for (uint32_t c = 0; c < 4; ++c) {
                std::snprintf(n, sizeof(n), "tg4_t%u_%x_%u", unsigned(t), swz, c);
                to.cg.tex_swizzle[3] = g_swz = swz;
                const uint32_t from = swz ? swz >> (3 * c) & 7 : 4 + c;
                to.expect_fail = from > 4;
                if (t != TexTarget::kShadow2D) diff_run(n, query(t, Op::kTg4, c, nullptr), gen_tex, 12, to);
                if (t == TexTarget::k2D) diff_run(n, query(t, Op::kTg4, c, off), gen_tex, 12, to);
                to.expect_fail = false, g_swz = 0, to.cg.tex_swizzle[3] = 0;
            }
    }
    Module it = query(TexTarget::k2D, Op::kTg4, 0, nullptr), st = query(TexTarget::kShadow2D, Op::kTg4, 0, nullptr);
    it.samplers[0].ret = ir::TexRet::kUint;
    to.expect_fail = true;
    diff_run("tg4_uint", it, gen_tex, 1, to);
    diff_run("tg4_shadow", st, gen_tex, 1, to);
}

// Gathers and LOD queries from Gfx7.5 on. Gfx7.5 gathers from surfaces of their own and makes the channels marked in
// bits 12 to 15 of tex_swizzle one; the other bits and generations leave the channel selects to the surface.
static void gathers(const RunOpts& o) {
    char n[48];
    RunOpts to = o;
    to.rel = 1e-3f;
    const bool hsw = g_gen->verx10 >= 70; // gather surfaces
    static const int8_t off[3] = {-8, 7, 0};
    for (const TexTarget t : {TexTarget::k1D, TexTarget::k2D, TexTarget::k3D, TexTarget::kCube, TexTarget::kShadow2D})
        for (const uint8_t unit : {3, 31}) std::snprintf(n, sizeof(n), "lodq_t%u_u%u", unsigned(t), unit), diff_run(n, fp_tex(t, Op::kLodq, 0x3, false, unit), gen_tex, 12, to);
    for (const TexTarget t : {TexTarget::k2D, TexTarget::k2DArray, TexTarget::kCube, TexTarget::kCubeArray, TexTarget::kRect, TexTarget::kShadow2D,
                              TexTarget::kShadow2DArray, TexTarget::kShadowCube})
        for (const uint8_t unit : {0, 3, 16, 31})
            for (uint32_t c = 0; c < 4; ++c)
                for (const bool shifted : {false, true})
                    for (const bool integer : {false, true}) {
                        const bool shadow = tinfo(t).shadow;
                        if ((shifted && !ir::offset_axes(t)) || (shadow && (c || integer))) continue;
                        for (const uint16_t swz : ivb() ? std::initializer_list<uint16_t>{0x0000, 0x2000, 0x2fac, 0x1b24, 0x32cc}
                                                        : std::initializer_list<uint16_t>{0x0000, 0x1000, 0x2fac, 0x4000, 0x8fac, 0xf000}) {
                            Module m = fp_tex(t, Op::kTg4, 0xf, false, unit, shifted ? off : nullptr);
                            const ir::Src comp = immu(m, c, c, c, c);
                            m.code[m.code.size() - 1].src[1] = comp;
                            if (integer) m.samplers[0].ret = ir::TexRet::kUint;
                            to.cg.tex_swizzle[unit] = swz, g_ones = g_gen->verx10 == 75 ? swz >> 12 : 0, to.quiet = swz || unit != 3;
                            if (ivb()) g_swz = swz & 0x1fff, g_blue = swz >> 13 & 1;
                            std::snprintf(n, sizeof(n), "tg4_t%u_u%u_c%u%s%s_%x", unsigned(t), unit, c, shifted ? "_off" : "", integer ? "_int" : "", swz);
                            eu::Program p;
                            diff_run(n, m, gen_tex, 4, to, nullptr, &p);
                            CHECK(p.gather_mask == (hsw ? 1u << unit : 0) && p.tex_mask == 1u << unit, "%s: masks %x %x", n, p.gather_mask, p.tex_mask);
                            to.cg.tex_swizzle[unit] = 0, g_ones = 0, g_swz = 0, g_blue = false;
                        }
                    }
    // a texture that is both sampled and gathered from uses both surfaces
    Module both = fp_tex(TexTarget::k2D, Op::kTg4, 0x3);
    ir::Inst i = both.code[both.code.size() - 1];
    i.op = Op::kTex, i.src[1] = {}, i.dst.mask = 0xc;
    (void)both.code.push(i);
    const uint32_t tex0 = g_slots[0], gather0 = g_slots[1];
    to.quiet = false;
    diff_run("tg4_and_tex", both, gen_tex, 12, to);
    CHECK(g_slots[hsw] > (hsw ? gather0 : tex0) && g_slots[!hsw] == (hsw ? tex0 : gather0), "gathers in the wrong binding table slots");
}

static eu::CgOptions cgopt() {
    eu::CgOptions o;
    o.gen = g_gen;
    return o;
}

// Program info the driver consumes
static void info_checks() {
    eu::Program p;
    const char* err = nullptr;
    CHECK(eu::compile(vp_transform(), cgopt(), p, &err), "vp_transform: %s", err);
    CHECK(p.vs_attrs.size() == 3 && p.vertex_id && !p.instance_id && p.urb_read_regs == 2 && p.point_size && p.clip_mask == 0xf,
          "vp info attrs %zu vid %d rl %u psize %d clip %u", p.vs_attrs.size(), p.vertex_id, p.urb_read_regs, p.point_size,
          p.clip_mask);
    CHECK(p.push.size() == 2 * p.push_regs && p.push.size() && p.push[0].binding == eu::kDriverCb, "vp push layout");
    CHECK(p.vue_slots == 2 + p.vue.size() && p.vue.size() >= 2 && p.vue[0].sem == Sem::kClipDist, "vp vue %u", p.vue_slots);
    CHECK(eu::compile(fp_misc(), cgopt(), p, &err), "fp_misc: %s", err);
    CHECK(p.src_depth && p.src_w && p.writes_depth && p.color_mask == 0x9 && !p.kills, "fp_misc info");
    CHECK(p.bary_mask == ((1u << 0) | (1u << 1) | (1u << 3)), "fp_misc bary modes %x", p.bary_mask);
    bool flat = false;
    for (const eu::FsInput& f : p.fs_inputs) flat |= f.sem == Sem::kGeneric && f.index == 7 && f.flat;
    CHECK(flat && p.fs_inputs.size() == 5, "fp_misc flat generic 7, %zu inputs", p.fs_inputs.size());
    CHECK(eu::compile(fp_flow(2), cgopt(), p, &err) && p.kills, "kill flag");
    Module none;
    none.stage = Stage::kFragment;
    err = nullptr;
    CHECK(eu::compile(none, cgopt(), p, &err) && !p.color_mask, "empty fs compiles to a null RT write: %s mask %x", err ? err : "-", p.color_mask);
    Module bad = vp_transform();
    bad.cbuf(15, 1);
    bad.emit(Op::kMov, ir::odst(0), ir::csrc(15, 0));
    CHECK(eu::compile(bad, cgopt(), p, &err), "second constant buffer: %s", err);
}

#include "storage.inc"
#include "stores.inc"
#include "tess.inc"
#ifdef NO_FP64
static void doubles(unsigned) {}
#else
#include "fp64.inc"
#endif

static RunOpts exact(RunOpts o) { return o.exact = true, o; }

static void gen_special(Rng& r, const Module& m, Inputs& in) {
    static const uint32_t kSpecial[] = {0, 0x80000000u, 0x00000001u, 0x807fffffu, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0xffc00000u, 0x7f800001u, 0xffffffffu,
                                        U(0.99f), U(-0.99f), U(-1.0f), U(1.5f), U(-2.5f), U(8388609.0f), U(-16777216.0f), U(65536.5f), U(1e20f), U(-1e20f),
                                        U(2147483520.0f), U(2147483648.0f), U(-2147483648.0f), U(-2147483904.0f), U(4294967040.0f), U(4294967296.0f), U(3e9f)};
    gen_default(r, m, in);
    for (uint32_t& x : in.v) x = kSpecial[r.next() % (sizeof(kSpecial) / sizeof(*kSpecial))];
}

static Module to_integer(bool fs) {
    Module m;
    m.stage = fs ? ir::Stage::kFragment : ir::Stage::kVertex;
    const uint32_t a = m.input(Sem::kGeneric, 0, ir::Interp::kFlat), t = m.temp(), u = m.temp(), o = m.output(fs ? Sem::kColor : Sem::kPosition);
    m.emit(Op::kF2I, ir::rdst(t), ir::isrc(a));
    m.emit(Op::kF2U, ir::rdst(u), ir::isrc(a));
    m.emit(Op::kIMul, ir::rdst(u), ir::rsrc(u), immu(m, 3, 3, 3, 3));
    m.emit(Op::kXor, ir::rdst(t), ir::rsrc(t), ir::rsrc(u));
    m.emit(Op::kF2I, ir::rdst(u), ir::neg(ir::isrc(a)));
    m.emit(Op::kIMul, ir::rdst(u), ir::rsrc(u), immu(m, 5, 5, 5, 5));
    m.emit(Op::kXor, ir::rdst(t), ir::rsrc(t), ir::rsrc(u));
    m.emit(Op::kF2U, ir::rdst(u), ir::neg(ir::isrc(a)));
    m.emit(Op::kIAdd, ir::rdst(t), ir::rsrc(t), ir::rsrc(u));
    m.emit(Op::kMov, ir::odst(o), ir::rsrc(t));
    return m;
}

static void programs(const RunOpts& o, const std::vector<uint8_t>* cb, const std::vector<uint8_t>* cbt) {
    diff_run("vp_transform", vp_transform(), gen_default, 24, o, cbt);
    {
        RunOpts po = o;
        po.cg.max_push_regs = 1; // driver vec4 + one more: the rest is pulled
        diff_run("vp_transform_pull", vp_transform(), gen_default, 24, po, cbt);
    }
    {
        RunOpts po = o; // a buffer that is never pushed, with and without others that are
        po.cg.pull_bufs = 1;
        diff_run("vp_transform_pull_buf", vp_transform(), gen_default, 24, po, cbt);
        eu::CgOptions co = cgopt();
        eu::Program p;
        const char* err = nullptr;
        size_t before = 0, after = 0, pulls = 0;
        CHECK(eu::compile(vp_transform(), co, p, &err), "pull_bufs base: %s", err);
        for (const eu::PushRef& r : p.push) before += r.binding == 0;
        co.pull_bufs = 1;
        CHECK(eu::compile(vp_transform(), co, p, &err), "pull_bufs: %s", err);
        for (const eu::PushRef& r : p.push) after += r.binding == 0;
        for (uint16_t b : p.pull) pulls += b == 0;
        CHECK(before && !after && pulls == 1, "pull_bufs: %zu pushed before, %zu after, %zu pulled", before, after, pulls);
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
        if (gfx7()) diff_run("fp_bit_masks", bit_masks(), gen_int, 48, io);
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
    diff_run("fp_demote", demote_loop(false), gen_default, 64, o);
    diff_run("fp_demote_kill", demote_loop(true), gen_default, 64, o);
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
        diff_run("vp_two_arrays", vp_two_arrays(), gen_arrays, 48, so);
        diff_run("scratch_order", scratch_order(), gen_default, 16, so);
    }
    diff_run("fp_misc", fp_misc(), gen_misc, 24, o);
    RunOpts part = o;
    part.lit = 0x5a6d;
    diff_run("fp_centroid", fp_centroid(), gen_default, 24, part);
    if (gfx7()) {
        RunOpts ao = o;
        ao.cg.alpha_to_coverage = true;
        diff_run("fp_misc_src0_alpha", fp_misc(), gen_misc, 8, ao);
    }
    diff_run("fp_layer", fp_layer(), gen_int, 24, o);
    geometry(o, cbt);
    if (g_gen->verx10 == 75) tessellation(o, cb);
    wide_inputs(o);
    diff_run("to_integer_fs", to_integer(true), gen_special, 200, exact(o)), diff_run("to_integer_vs", to_integer(false), gen_special, 200, exact(o));
    votes(o), helpers(o);
    sample_programs(o);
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
        {TexTarget::kCube, Op::kTxs, 0x3, false},        {TexTarget::kBuffer, Op::kTxs, 0x1, false},
        {TexTarget::kShadowRect, Op::kTex, 0xf, false},  {TexTarget::kShadowRect, Op::kTxp, 0x1, false},
        {TexTarget::kRect, Op::kTxd, 0xf, false},        {TexTarget::kShadowRect, Op::kTxd, 0xf, false},
    };
    for (const TexCase& c : tex_cases) {
        char n[48];
        std::snprintf(n, sizeof(n), "tex_t%u_%s_m%x", unsigned(c.t), ir::op_info(c.op).name, c.mask);
        RunOpts to = o;
        to.rel = 1e-3f;
        to.exact = c.op == Op::kTxf || c.op == Op::kTxs;
        to.expect_fail = c.fails;
        const bool state = c.op != Op::kTxf && c.op != Op::kTxs; // Gfx6 reaches 16 samplers
        for (const uint8_t unit : {3, 16, 31})
            to.expect_fail = c.fails || (gfx6() && state && unit > 15),
            diff_run(n, fp_tex(c.t, c.op, c.mask, c.op == Op::kTex && c.t == TexTarget::k2D, unit), gen_tex, 12, to);
        if (c.op == Op::kTxs || c.op == Op::kTxp || !ir::offset_axes(c.t)) continue;
        std::snprintf(n, sizeof(n), "tex_off_t%u_%s_m%x", unsigned(c.t), ir::op_info(c.op).name, c.mask);
        static const int8_t offs[3][3] = {{1, -2, 3}, {-8, 7, -1}, {0, 0, 5}};
        for (const auto& off : offs)
            for (const uint8_t unit : {3, 31})
                to.expect_fail = gfx6() && state && unit > 15, diff_run(n, fp_tex(c.t, c.op, c.mask, false, unit, off), gen_tex, 12, to);
    }
    if (g_gen->verx10 < 120)
        for (const TexTarget t : {TexTarget::k2DMS, TexTarget::k2DMSArray}) {
            RunOpts to = o;
            to.exact = true;
            diff_run(t == TexTarget::k2DMS ? "txf_ms" : "txf_ms_array", fp_tex(t, Op::kTxf), gen_tex, 12, to);
        }
    if (gfx6() || ivb())
        for (const uint16_t swz : {0xfac, 0x6db, 0x92c, 0x92b, 0x249, 0x0b4, 0xe08}) // rgba, aaaa, rrr1, ...
            for (const TexCase& c : tex_cases) {
                if (c.op == Op::kTxp) continue;
                RunOpts to = o;
                to.rel = 1e-3f, to.exact = c.op == Op::kTxf || c.op == Op::kTxs;
                to.cg.tex_swizzle[3] = g_swz = swz;
                Module t = fp_tex(c.t, c.op, c.mask);
                if (c.op == Op::kTxf) t.samplers[0].ret = ir::TexRet::kUint;
                char n[48];
                std::snprintf(n, sizeof(n), "tex_swz%x_t%u_%s", swz, unsigned(c.t), ir::op_info(c.op).name);
                diff_run(n, t, gen_tex, 8, to);
                g_swz = 0;
            }
    if (gfx6()) gfx6_programs(o);
    else gathers(o);
    for (const bool k : {false, true}) {
        if (!gfx7()) break;
        eu::Program np;
        diff_run(k ? "vs_no_inputs_const" : "vs_no_inputs", no_inputs(k), gen_default, 8, o, cbt, &np);
        CHECK(np.urb_read_regs == 1 && !np.vs_attrs.size() && !np.vertex_id && !np.instance_id, "no inputs: URB read length %u", np.urb_read_regs);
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
    if (argc > 1) g_gen = eu::gen_for(uint16_t(std::atoi(argv[1])));
    if (!validator_init()) {
        std::printf("validator init failed\n");
        return 1;
    }
    info_checks();
    scratch_setup(g_scratch, 5), scratch_model();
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
    const char* dir = getenv("XE_CG_DIR");
    g_dir = dir ? dir : std::string(argv[0]).substr(0, std::string(argv[0]).rfind('/'));
    for (int k = 2; k < argc; ++k) g_files.push_back(argv[k]);
    if (!g_files.empty()) { // these alone, with all registers and with few
        for (const unsigned grfs : {0u, 6u, 8u, 12u, 20u}) g_max_grfs = grfs, tess_spirv(o);
        scratch_end();
        std::printf("files: %d checks, %d failures, %u programs, %u spilled\n", g_checks, g_fail, g_programs, g_spilled);
        return g_fail ? 1 : 0;
    }
    if (getenv("XE_CG_TESS")) { // these alone
        tessellation(o, cb);
        g_optimize = false, tessellation(o, cb), g_optimize = true;
        for (const unsigned grfs : {6u, 8u, 12u, 20u}) g_max_grfs = grfs, tessellation(o, cb);
        std::printf("tessellation test: %d checks, %d failures, %u programs, %u spilled\n", g_checks, g_fail, g_programs, g_spilled);
        return g_fail ? 1 : 0;
    }
    if (const char* n = getenv("XE_CG_GS")) { // these alone, with that many registers (0: all)
        g_max_grfs = unsigned(std::atoi(n)), geometry(o, cbt);
        std::printf("geometry test: %d checks, %d failures, %u programs, %u spilled\n", g_checks, g_fail, g_programs, g_spilled);
        return g_fail ? 1 : 0;
    }
    if (const char* n = getenv("XE_CG_FP64")) { // these alone
        doubles(unsigned(std::atoi(n)));
        g_optimize = false, doubles(unsigned(std::atoi(n)) / 2), g_optimize = true;
        for (const unsigned grfs : {14u, 20u, 32u}) g_max_grfs = grfs, doubles(unsigned(std::atoi(n)) / 4);
        std::printf("doubles test: %d checks, %d failures, %u programs, %u spilled\n", g_checks, g_fail, g_programs, g_spilled);
        return g_fail ? 1 : 0;
    }
    programs(o, cb, cbt);

    std::printf("storage buffers and images:\n");
    if (!gfx6()) storage_programs(), store_programs();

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
    scratch_end();
    if (gfx7()) std::printf("geometry shaders: %u dual object, %u single\n", g_gs_dual, g_gs_single);
    if (!gfx6()) std::printf("gathers: %u from texture, %u from gather surfaces\n", g_slots[0], g_slots[1]);
    std::printf("cube samples checked for scaled coordinates: %u SIMD8, %u SIMD16 lanes\n", g_cubes[0], g_cubes[1]);
    CHECK(g_cubes[0] && g_cubes[1], "cube coordinates not exercised");
    std::printf("intel-xe cg test: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
