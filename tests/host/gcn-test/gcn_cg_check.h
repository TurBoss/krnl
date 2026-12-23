// amd-gcn compiler checks: generated IR programs run on the GFX8 emulator and the IR interpreter must agree;
// large programs (spills, scratch arrays, long branches, uniform SGPRs) must compile with valid register counts
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/shader/interp.h"
#include "gcn_emu.h"
#include <cmath>
#include <random>

namespace cgcheck {

namespace S = gpu::shader;
namespace I = gpu::shader::interp;

struct Opts {
    uint32_t temps = 16, ops = 60, depth = 3, cbuf_vec4s = 32, array_len = 0, uniforms = 0;
    bool loops = true, kill = true, ret = true, ints = true, rel_cbuf = true, keep_live = true;
    uint32_t big_loop_ops = 0; // one loop with this many straight-line ops in its body
};

struct Gen {
    std::mt19937 rng;
    Opts o;
    S::Module m;
    uint32_t in0 = 0, in1 = 0, out = 0, pool = 0, npool = 0, ipool = 0, nipool = 0, arr = 0, cond = 0, idx = 0, uni = 0;
    uint32_t iimm = 0;
    uint32_t imms = 0;
    explicit Gen(uint32_t seed, const Opts& op) : rng(seed), o(op) {}
    uint32_t r(uint32_t n) { return static_cast<uint32_t>(rng() % n); }
    uint8_t rswz() { return S::swz(static_cast<uint8_t>(r(4)), static_cast<uint8_t>(r(4)), static_cast<uint8_t>(r(4)), static_cast<uint8_t>(r(4))); }
    S::Src rsrc_any(bool allow_rel) {
        S::Src s;
        const uint32_t k = r(10);
        if (k < 6) s = S::rsrc(pool + r(npool), rswz());
        else if (k == 6) s = S::isrc(r(2) ? in0 : in1, rswz());
        else if (k == 7) s = S::msrc(r(imms), rswz());
        else if (k == 8 && o.uniforms) s = S::rsrc(uni + r(o.uniforms), rswz());
        else {
            s = S::csrc(0, r(o.cbuf_vec4s), rswz());
            if (allow_rel && o.rel_cbuf && r(3) == 0) {
                s.index = r(4), s.rel = idx, s.rel_comp = static_cast<uint8_t>(r(4));
            }
        }
        if (o.array_len && allow_rel && r(8) == 0) {
            s = S::rsrc(arr + r(o.array_len), rswz());
            if (r(2)) s.index = arr + r(2), s.rel = idx, s.rel_comp = static_cast<uint8_t>(r(4));
        }
        if (r(6) == 0) s.neg = true;
        if (r(8) == 0) s.abs = true;
        return s;
    }
    S::Dst rdst_any() {
        S::Dst d = S::rdst(pool + r(npool), static_cast<uint8_t>(1 + r(15)));
        if (o.array_len && r(6) == 0) {
            d = S::rdst(arr + r(o.array_len), static_cast<uint8_t>(1 + r(15)));
            if (r(2)) d.index = arr + r(2), d.rel = idx, d.rel_comp = static_cast<uint8_t>(r(4));
        }
        if (r(10) == 0) d.sat = true;
        return d;
    }
    S::Src isrc_any() {
        const uint32_t k = r(8);
        if (k < 5) return S::rsrc(ipool + r(nipool), rswz());
        if (k < 7) return S::msrc(iimm + r(3), rswz());
        return S::rsrc(idx, rswz());
    }
    // Typed programs: float ops on the float pool, integer ops and booleans on the integer pool
    void alu() {
        static const S::Op fops[] = {S::Op::kAdd,  S::Op::kMul,   S::Op::kMad,   S::Op::kMin,  S::Op::kMax,
                                     S::Op::kMov,  S::Op::kDp3,   S::Op::kDp4,   S::Op::kFloor, S::Op::kFract,
                                     S::Op::kTrunc, S::Op::kRound, S::Op::kSign, S::Op::kSel,  S::Op::kMov,
                                     S::Op::kI2F};
        static const S::Op iops[] = {S::Op::kIAdd, S::Op::kISub, S::Op::kAnd,  S::Op::kOr,   S::Op::kXor,
                                     S::Op::kShl,  S::Op::kUShr, S::Op::kIShr, S::Op::kIMin, S::Op::kUMax,
                                     S::Op::kF2I,  S::Op::kIMul, S::Op::kNot,  S::Op::kILt,  S::Op::kIEq,
                                     S::Op::kINeg, S::Op::kUDiv, S::Op::kIMod, S::Op::kSlt,  S::Op::kSge,
                                     S::Op::kSne};
        const bool in = o.ints && r(3) == 0;
        const S::Op op = in ? iops[r(sizeof iops / sizeof *iops)] : fops[r(sizeof fops / sizeof *fops)];
        const uint8_t ns = S::op_info(op).srcs;
        const bool fsrc = op == S::Op::kF2I || op == S::Op::kSlt || op == S::Op::kSge || op == S::Op::kSne ||
                          (!in && op != S::Op::kI2F);
        S::Src s[3];
        for (uint8_t k = 0; k < ns; ++k) s[k] = fsrc ? rsrc_any(true) : isrc_any();
        if (op == S::Op::kSel) s[0] = isrc_any();
        if (op == S::Op::kUDiv || op == S::Op::kIMod) { // small operands: the float reciprocal estimate is exact
            for (uint8_t k = 0; k < 2; ++k) {
                m.emit(S::Op::kAnd, S::rdst(cond + 1 + k), s[k], S::msrc(m.imm_u(1023, 255, 4095, 77)));
                s[k] = S::rsrc(cond + 1 + k);
            }
        }
        S::Dst d = in ? S::rdst(ipool + r(nipool), static_cast<uint8_t>(1 + r(15))) : rdst_any();
        if (in) d.sat = false;
        m.emit(op, d, s[0], s[1], s[2]);
    }
    void mkcond() {
        m.emit(S::Op::kSlt, S::rdst(cond, 1), rsrc_any(false), rsrc_any(false));
    }
    void block(uint32_t depth, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t k = r(100);
            if (depth < o.depth && k < 8) {
                mkcond();
                m.emit(S::Op::kIf, {}, S::rsrc(cond, S::kSwzId));
                block(depth + 1, 1 + r(6));
                if (r(2)) {
                    m.emit(S::Op::kElse);
                    block(depth + 1, 1 + r(6));
                }
                m.emit(S::Op::kEndIf);
            } else if (depth < o.depth && o.loops && k < 13) {
                // per-lane trip count 1..4 from an input: divergent loop with BREAK and CONT
                const uint32_t c = m.temp(), lim = m.temp();
                m.emit(S::Op::kMov, S::rdst(c, 1), S::msrc(m.imm_u(0, 0, 0, 0)));
                m.emit(S::Op::kF2I, S::rdst(lim, 1), S::isrc(in0));
                m.emit(S::Op::kAnd, S::rdst(lim, 1), S::rsrc(lim), S::msrc(m.imm_u(3, 3, 3, 3)));
                m.emit(S::Op::kLoop);
                m.emit(S::Op::kIAdd, S::rdst(c, 1), S::rsrc(c), S::msrc(m.imm_u(1, 1, 1, 1)));
                m.emit(S::Op::kIGe, S::rdst(cond, 1), S::rsrc(c, S::kSwzId), S::rsrc(lim, S::kSwzId));
                m.emit(S::Op::kIf, {}, S::rsrc(cond));
                m.emit(S::Op::kBreak);
                m.emit(S::Op::kEndIf);
                block(depth + 1, 1 + r(5));
                if (r(2)) {
                    mkcond();
                    m.emit(S::Op::kIf, {}, S::rsrc(cond));
                    m.emit(S::Op::kCont);
                    m.emit(S::Op::kEndIf);
                }
                block(depth + 1, 1 + r(4));
                m.emit(S::Op::kEndLoop);
            } else if (o.kill && k < 15) {
                mkcond();
                m.emit(S::Op::kKill, {}, S::rsrc(cond));
            } else if (o.ret && k < 16 && depth > 0) {
                m.emit(S::Op::kRet);
            } else {
                alu();
            }
        }
    }
    bool build() {
        m.stage = S::Stage::kFragment;
        in0 = m.input(S::Sem::kGeneric, 0);
        in1 = m.input(S::Sem::kGeneric, 1);
        out = m.output(S::Sem::kColor, 0);
        m.cbuf(0, o.cbuf_vec4s);
        for (uint32_t i = 0; i < 6; ++i)
            m.imm_f(static_cast<float>(r(17)) * 0.25f - 2.0f, 0.5f, static_cast<float>(r(9)) - 4.0f, 1.0f + static_cast<float>(i));
        imms = 6;
        cond = m.temp(3);
        idx = m.temp();
        npool = o.temps;
        pool = m.temp(npool);
        nipool = npool / 2 < 2 ? 2 : npool / 2;
        ipool = m.temp(nipool);
        iimm = m.imm_u(5, 17, 0xFFFFFFF0u, 3);
        m.imm_u(1, 0x80000000u, 31, 7);
        m.imm_u(2, 33, 0xFFFFFFFFu, 12);
        if (o.uniforms) uni = m.temp(o.uniforms);
        if (o.array_len) {
            arr = m.temp(o.array_len);
            m.array(arr, o.array_len);
        }
        // index -2 .. len + 1: in range and out of range lanes
        m.emit(S::Op::kMul, S::rdst(idx), S::isrc(in1), S::msrc(m.imm_f(3, 2, 5, 1)));
        m.emit(S::Op::kF2I, S::rdst(idx), S::rsrc(idx));
        if (o.array_len) m.emit(S::Op::kIAdd, S::rdst(idx), S::rsrc(idx), S::msrc(m.imm_u(o.array_len / 2, 1, 2, 3)));
        for (uint32_t t = 0; t < npool; ++t)
            m.emit(S::Op::kMad, S::rdst(pool + t), S::isrc(t & 1 ? in0 : in1, rswz()), S::csrc(0, t % o.cbuf_vec4s),
                   S::msrc(r(imms)));
        for (uint32_t t = 0; t < nipool; ++t) m.emit(S::Op::kF2I, S::rdst(ipool + t), S::rsrc(pool + t, rswz()));
        for (uint32_t t = 0; t < o.uniforms; ++t) m.emit(S::Op::kMov, S::rdst(uni + t), S::csrc(0, r(o.cbuf_vec4s)));
        for (uint32_t t = 0; t < o.array_len; ++t) m.emit(S::Op::kMov, S::rdst(arr + t), S::csrc(0, (t * 3) % o.cbuf_vec4s));
        block(0, o.ops);
        if (o.big_loop_ops) {
            const uint32_t c = m.temp();
            m.emit(S::Op::kMov, S::rdst(c, 1), S::msrc(m.imm_u(0, 0, 0, 0)));
            m.emit(S::Op::kLoop);
            m.emit(S::Op::kIAdd, S::rdst(c, 1), S::rsrc(c), S::msrc(m.imm_u(1, 1, 1, 1)));
            m.emit(S::Op::kIGe, S::rdst(cond, 1), S::rsrc(c, S::kSwzId), S::msrc(m.imm_u(2, 2, 2, 2)));
            m.emit(S::Op::kIf, {}, S::rsrc(cond));
            m.emit(S::Op::kBreak);
            m.emit(S::Op::kEndIf);
            for (uint32_t i = 0; i < o.big_loop_ops; ++i) alu();
            m.emit(S::Op::kEndLoop);
        }
        // every pool temp (and uniform) reaches the output: all stay live to the end
        const uint32_t acc = m.temp();
        m.emit(S::Op::kMov, S::rdst(acc), S::rsrc(pool));
        const uint32_t live = o.keep_live ? npool : (npool < 4 ? npool : 4);
        for (uint32_t t = 1; t < live; ++t) m.emit(S::Op::kAdd, S::rdst(acc), S::rsrc(acc), S::rsrc(pool + t));
        for (uint32_t t = 0; t < o.uniforms; ++t) m.emit(S::Op::kAdd, S::rdst(acc), S::rsrc(acc), S::rsrc(uni + t));
        for (uint32_t t = 0; t < nipool; ++t) {
            m.emit(S::Op::kI2F, S::rdst(cond + 1), S::rsrc(ipool + t));
            m.emit(S::Op::kAdd, S::rdst(acc), S::rsrc(acc), S::rsrc(cond + 1));
        }
        for (uint32_t t = 0; t < o.array_len; t += 3) m.emit(S::Op::kAdd, S::rdst(acc), S::rsrc(acc), S::rsrc(arr + t));
        m.emit(S::Op::kMov, S::odst(out), S::rsrc(acc));
        const char* err = nullptr;
        if (!S::validate(m, &err)) {
            std::printf("generated module invalid: %s\n", err ? err : "?");
            return false;
        }
        return true;
    }
};

// Copy of m without instructions [skip, skip_end]
inline S::Module clone(const S::Module& m, uint32_t skip, uint32_t skip_end = 0) {
    if (skip_end < skip) skip_end = skip;
    S::Module t;
    t.stage = m.stage, t.early_depth = m.early_depth, t.color0_all = m.color0_all, t.temps = m.temps;
    for (const auto& x : m.inputs) t.inputs.push(x);
    for (const auto& x : m.outputs) t.outputs.push(x);
    for (const auto& x : m.cbufs) t.cbufs.push(x);
    for (const auto& x : m.samplers) t.samplers.push(x);
    for (const auto& x : m.arrays) t.arrays.push(x);
    for (const auto& x : m.imm) t.imm.push(x);
    for (uint32_t j = 0; j < m.code.size(); ++j)
        if (j < skip || j > skip_end) t.code.push(m.code[j]);
    return t;
}

// Last instruction of the structure starting at i (If/Loop to their end, else i)
inline uint32_t struct_end(const S::Module& m, uint32_t i) {
    const S::Op op = m.code[i].op;
    if (op != S::Op::kIf && op != S::Op::kLoop) return i;
    int depth = 0;
    for (uint32_t j = i; j < m.code.size(); ++j) {
        const S::Op o = m.code[j].op;
        if (o == S::Op::kIf || o == S::Op::kLoop) ++depth;
        if (o == S::Op::kEndIf || o == S::Op::kEndLoop) --depth;
        if (depth == 0) return j;
    }
    return i;
}

// Same bits, or floats within a relative 1e-4 when both are normal numbers
inline bool close(uint32_t a, uint32_t b) {
    if (a == b) return true;
    const float x = GcnEmu::f(a), y = GcnEmu::f(b);
    if (std::isnan(x) && std::isnan(y)) return true;
    if (!std::isnormal(x) || !std::isnormal(y)) return std::fabs(x - y) < 1e-30f && ((a >> 23) & 0xFF) && ((b >> 23) & 0xFF);
    return std::fabs(x - y) <= 1e-4f * std::fmax(1.0f, std::fmax(std::fabs(x), std::fabs(y)));
}

struct Result {
    bool compiled = false, ran = false, match = false, long_jump = false;
    uint32_t vgprs = 0, sgprs = 0, dwords = 0, scratch = 0, lanes_checked = 0;
    uint64_t steps = 0, movs = 0;
    std::string why;
};

struct Stats {
    uint32_t scratch = 0, max_v = 0, max_s = 0, max_dw = 0, max_scratch = 0;
    uint64_t sum_v = 0, sum_dw = 0, steps = 0, movs = 0;
    bool long_jumps = false;
    void add(const Result& r) {
        sum_v += r.vgprs, sum_dw += r.dwords, steps += r.steps, movs += r.movs;
        scratch += r.scratch > 0;
        max_v = r.vgprs > max_v ? r.vgprs : max_v, max_s = r.sgprs > max_s ? r.sgprs : max_s;
        max_dw = r.dwords > max_dw ? r.dwords : max_dw;
        max_scratch = r.scratch > max_scratch ? r.scratch : max_scratch;
        long_jumps |= r.long_jump;
    }
};

// Compiles for GFX8, runs 64 lanes on the emulator and 16 quads on the interpreter; fixed_cb: constants recorded by
// tmp/piglit-host/ir_dump.cc instead of random ones
inline Result run(const S::Module& m, uint32_t seed, const std::vector<uint8_t>* fixed_cb = nullptr) {
    Result res;
    fb::gcn::GcnShaderProg pg;
    fb::gcn::GcnPipeShader mt;
    fb::gcn::GcnCgOpts co;
    co.exp_f32 = true;
    if (!fb::gcn::gcn_compile_pipe_shader(fb::gcn::GcnGen::kVi, m, pg, mt, co)) return res.why = "compile", res;
    {
        // GFX6/7 encodings and the Tonga SGPR limit compile too (no GFX6/7 disassembler to check them against)
        fb::gcn::GcnShaderProg p2;
        fb::gcn::GcnPipeShader m2;
        fb::gcn::GcnCgOpts bug = co;
        bug.sgpr_init_bug = true;
        if (!fb::gcn::gcn_compile_pipe_shader(fb::gcn::GcnGen::kSi, m, p2, m2, co) || m2.num_sgprs > 104 ||
            !fb::gcn::gcn_compile_pipe_shader(fb::gcn::GcnGen::kCik, m, p2, m2, co) ||
            !fb::gcn::gcn_compile_pipe_shader(fb::gcn::GcnGen::kVi, m, p2, m2, bug) || m2.num_sgprs != 96)
            return res.why = "GFX6/7 or SGPR init bug compile", res;
    }
    res.compiled = true, res.vgprs = mt.num_vgprs, res.sgprs = mt.num_sgprs, res.dwords = pg.count;
    res.scratch = mt.scratch_lane_bytes;
    for (uint32_t i = 0; i < pg.count; ++i)
        res.long_jump |= (pg.code[i] & 0xFF80FF00u) == 0xBE801D00u; // s_setpc_b64 (GFX8 SOP1 op 0x1D)
    std::mt19937 rng(seed * 7919u + 1u);
    GcnEmu e;
    e.code.assign(pg.code.data(), pg.code.data() + pg.count);
    // memory: cbuf at 0x1000, cb table at 0x100, tex table at 0x200 (scratch V# at kGcnScratchDescDw), scratch at 0x10000
    const uint32_t cbytes = m.cbufs.empty() ? 16u : m.cbufs[0].vec4s * 16u;
    const uint64_t scr = 0x10000 + ((cbytes + 0xFFFFu) & ~0xFFFFu);
    e.mem.assign(scr + 64ull * mt.scratch_lane_bytes + 4096, 0);
    std::vector<uint8_t> cb(cbytes);
    for (uint32_t i = 0; i < cbytes / 4; ++i) {
        // normal floats only: the hardware flushes f32 denormals, the interpreter keeps them
        uint32_t v = GcnEmu::u(static_cast<float>(static_cast<int>(rng() % 33) - 16) * 0.125f);
        if (fixed_cb) {
            v = 0;
            if (i * 4u + 4u <= fixed_cb->size()) std::memcpy(&v, fixed_cb->data() + i * 4u, 4);
        }
        std::memcpy(&cb[i * 4], &v, 4);
        e.wr32(0x1000 + i * 4, v);
    }
    auto vsharp = [&](uint64_t at, uint64_t base, uint32_t w1, uint32_t num, uint32_t w3) {
        e.wr32(at, static_cast<uint32_t>(base));
        e.wr32(at + 4, static_cast<uint32_t>(base >> 32) | w1);
        e.wr32(at + 8, num);
        e.wr32(at + 12, w3);
    };
    vsharp(0x100, 0x1000, 0, cbytes, 0);
    // scratch: swizzled, ADD_TID, INDEX_STRIDE 64, ELEMENT_SIZE 4 (Mesa load_scratch_resource on GFX8)
    vsharp(0x200 + fb::gcn::kGcnScratchDescDw * 4, scr, 1u << 31, 0xFFFFFFFFu, (1u << 23) | (3u << 21) | (1u << 19));
    e.s[0] = 0x200, e.s[1] = 0, e.s[2] = 0x100, e.s[3] = 0, e.s[6] = 0, e.s[7] = 0;
    for (int l = 0; l < 64; ++l)
        for (int c = 0; c < 4; ++c) {
            e.interp[0][c][l] = static_cast<float>(static_cast<int>(rng() % 41) - 20) * 0.1f;
            e.interp[1][c][l] = static_cast<float>(static_cast<int>(rng() % 41) - 20) * 0.1f;
        }
    e.trace = std::getenv("GCN_EMU_TRACE") != nullptr;
    if (e.trace) e.trace_lane = std::atoi(std::getenv("GCN_EMU_TRACE"));
    if (!e.run()) return res.why = "emu: " + e.err, res;
    res.ran = true, res.steps = e.steps, res.movs = e.movs;
    const GcnEmu::Export* ex = nullptr;
    GcnEmu::Export none{}; // all lanes killed: the NULL export (target 9) with EXEC 0 stands for the colour
    for (const auto& x : e.exports)
        if (x.target == 0 || (x.target == 9 && !x.exec && !ex)) ex = &x;
    if (ex && ex->target == 9) none.exec = 0, ex = &none;
    if (!ex) return res.why = "no export", res;
    I::Program* p = I::create(m);
    if (!p) return res.why = "interp create", res;
    I::Machine mc;
    res.match = true;
    if (e.trace)
        for (uint32_t i = 0; i < cbytes / 4 && i < 64; ++i) std::printf("c%u.%u = %g\n", i / 4, i % 4, GcnEmu::f(e.rd32(0x1000 + i * 4)));
    for (int q = 0; q < 16; ++q) {
        mc.bind(p); // temps start at 0 in every quad
        mc.set_cbuf(0, cb.data(), cb.size());
        for (int c = 0; c < 4; ++c)
            for (int l = 0; l < 4; ++l)
                for (uint32_t i = 0; i < 2u && i < m.inputs.size(); ++i) mc.in(i)->v[c][l] = GcnEmu::u(e.interp[i][c][q * 4 + l]);
        const uint32_t done = mc.run(I::kAllLanes, true);
        if (e.trace && q == e.trace_lane / 4)
            std::printf("interp lane %d in0 %g %g %g %g out %08x %08x %08x %08x\n", e.trace_lane,
                        GcnEmu::f(mc.in(0)->v[0][e.trace_lane % 4]), GcnEmu::f(mc.in(0)->v[1][e.trace_lane % 4]),
                        GcnEmu::f(mc.in(0)->v[2][e.trace_lane % 4]), GcnEmu::f(mc.in(0)->v[3][e.trace_lane % 4]),
                        mc.out(0)->v[0][e.trace_lane % 4], mc.out(0)->v[1][e.trace_lane % 4],
                        mc.out(0)->v[2][e.trace_lane % 4], mc.out(0)->v[3][e.trace_lane % 4]);
        for (int l = 0; l < 4; ++l) {
            const int lane = q * 4 + l;
            const bool emu_on = (ex->exec >> lane) & 1;
            if (((done >> l) & 1) != emu_on) {
                res.match = false;
                char b[96];
                std::snprintf(b, sizeof b, "lane %d completion interp %u emu %d", lane, (done >> l) & 1, emu_on);
                res.why = b;
                continue;
            }
            if (!emu_on) continue;
            ++res.lanes_checked;
            for (int c = 0; c < 4; ++c) {
                const uint32_t a = mc.out(0)->v[c][l], b = ex->val[c][lane];
                if (!close(a, b)) {
                    if (res.match) {
                        char t[128];
                        std::snprintf(t, sizeof t, "lane %d comp %d interp %08x (%g) emu %08x (%g)", lane, c, a,
                                      GcnEmu::f(a), b, GcnEmu::f(b));
                        res.why = t;
                    }
                    res.match = false;
                }
            }
        }
    }
    I::destroy(p);
    return res;
}

} // namespace cgcheck
