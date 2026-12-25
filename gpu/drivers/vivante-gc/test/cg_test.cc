// Host test of the Vivante GC shader compiler: random IR modules compiled for several core generations, run on the
// instruction simulator and compared with the IR interpreter, then a mutation check of the comparison
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/interp.h"
#include "drivers/vivante-gc/cg.h"
#include "drivers/vivante-gc/isa.h"
#include "drivers/vivante-gc/test/gc_sim.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace sh = gpu::shader;
namespace ip = gpu::shader::interp;
using fb::viv::Shader;
using fb::viv::ShaderLimits;

namespace {

std::vector<uint32_t> live_bits(const uint32_t w[4], uint32_t live_lanes);

uint32_t g_checks = 0, g_fails = 0;
bool g_verbose = false;

bool check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok && ++g_fails < 30) std::printf("FAIL %s\n", what.c_str());
    return ok;
}

uint32_t f2u(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
float u2f(uint32_t u) {
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

// What a component holds, for choosing operands and comparing results
enum class Ty : uint8_t { kNone, kExact, kApprox, kInt, kBool, kAddr };

struct Core {
    const char* name;
    ShaderLimits lim;
};

std::vector<Core> cores() {
    std::vector<Core> v;
    ShaderLimits l;
    l.halti = -1, l.temps = 64, l.uniforms = 168, l.instructions = 4096, l.varyings = 8;
    v.push_back({"pre-HALTI without sign/floor/ceil and sqrt/trig", l});
    l.halti = 0, l.sign_floor_ceil = l.sqrt_trig = true, l.rts = 4;
    v.push_back({"HALTI0 (GC2000)", l});
    l.halti = 2, l.uniforms = 256, l.rts = 8;
    v.push_back({"HALTI2", l});
    l.halti = 5, l.fast_transcendentals = true, l.one_const_limit = false, l.uniforms = 320, l.varyings = 16, l.movai = true;
    v.push_back({"HALTI5 (GC7000)", l});
    return v;
}

// Random module with the types of all values tracked, so that results compare exactly where both sides compute
// the same IEEE operations and within a tolerance after transcendental ones
struct Gen {
    std::mt19937& rng;
    const ShaderLimits& lim;
    sh::Module m;
    bool fs;
    uint32_t temps = 0, cbuf_vec4s = 0;
    uint32_t idx = 0, arr = 0, arr_len = 0; // relative index temp (components of Ty::kAddr), the temp array
    std::vector<uint32_t> in_idx, out_idx;
    std::vector<Ty> ty;      // 4 per temp
    std::vector<Ty> out_ty;  // 4 per output
    std::vector<bool> reserved; // loop counters and flags of the enclosing loops
    uint32_t depth = 0, loops = 0;
    bool killed = false, rel = false;
    uint32_t budget = 0;

    Gen(std::mt19937& r, const ShaderLimits& l, bool frag) : rng(r), lim(l), fs(frag) {}

    // only the sources the op takes
    sh::Inst& emit(sh::Op op, const sh::Dst& d = {}, const sh::Src& x = {}, const sh::Src& y = {}, const sh::Src& z = {}) {
        sh::Inst& in = m.emit(op, d, x, y, z);
        for (uint32_t i = sh::op_info(op).srcs; i < 3; ++i) in.src[i] = {};
        return in;
    }
    uint32_t rnd(uint32_t n) { return static_cast<uint32_t>(rng() % n); }
    bool chance(uint32_t pct) { return rnd(100) < pct; }

    Ty& t(uint32_t r, uint32_t c) { return ty[r * 4 + c]; }

    // A source whose swizzled components all have type `want` (kExact also takes immediates and constants)
    bool pick(Ty want, sh::Src& s, bool allow_approx = false) {
        auto ok = [&](Ty have) { return have == want || (allow_approx && want == Ty::kExact && have == Ty::kApprox); };
        for (int tries = 0; tries < 40; ++tries) {
            const uint32_t kind = rnd(10);
            if (want == Ty::kExact && kind < 2) {
                s = sh::isrc(in_idx[rnd(static_cast<uint32_t>(in_idx.size()))], static_cast<uint8_t>(rng()));
                return true;
            }
            if (want == Ty::kExact && kind == 2) {
                s = sh::csrc(0, rnd(cbuf_vec4s), static_cast<uint8_t>(rng()));
                return true;
            }
            if ((want == Ty::kExact || want == Ty::kInt) && kind == 3) {
                const uint32_t k = static_cast<uint32_t>(rng());
                const uint32_t i = want == Ty::kInt && chance(30) ? m.imm_u(k, k, k, k)
                                   : want == Ty::kInt ? m.imm_u(rng() % 64, rng() % 9, 0xfffffffdu, rng() % 1000)
                                   : chance(50)      ? m.imm_f(0.5f, -2.0f, 3.0f, 0.25f)
                                                     : m.imm_f(1.5f, 1.5f, 1.5f, 1.5f);
                s = sh::msrc(i, static_cast<uint8_t>(rng()));
                return true;
            }
            const uint32_t r = rnd(temps);
            uint8_t comps[4];
            uint32_t n = 0;
            for (uint32_t c = 0; c < 4; ++c)
                if (ok(t(r, c))) comps[n++] = static_cast<uint8_t>(c);
            if (!n) continue;
            s = sh::rsrc(r, sh::swz(comps[rnd(n)], comps[rnd(n)], comps[rnd(n)], comps[rnd(n)]));
            return true;
        }
        return false;
    }
    void mods(sh::Src& s) {
        if (s.file == sh::File::kImm && chance(50)) return;
        s.neg = chance(25), s.abs = chance(15);
        if (s.abs) s.neg = chance(30);
    }
    uint8_t mask() {
        const uint8_t mk = static_cast<uint8_t>(1 + rnd(15));
        return mk;
    }
    uint32_t dst_temp() {
        uint32_t r = rnd(temps);
        while (reserved[r]) r = (r + 1) % temps;
        return r;
    }
    void set(uint32_t r, uint8_t mk, Ty v) {
        for (uint32_t c = 0; c < 4; ++c)
            if (mk >> c & 1) t(r, c) = v;
    }

    void float_op() {
        // exact-preserving ones
        static constexpr sh::Op kExactOps[] = {sh::Op::kMov, sh::Op::kAdd, sh::Op::kMul, sh::Op::kMin, sh::Op::kMax,
                                               sh::Op::kFloor, sh::Op::kCeil, sh::Op::kFract, sh::Op::kTrunc,
                                               sh::Op::kRound, sh::Op::kSign};
        const sh::Op op = kExactOps[rnd(sizeof kExactOps / sizeof kExactOps[0])];
        const uint32_t n = sh::op_info(op).srcs;
        sh::Src a, b;
        if (!pick(Ty::kExact, a) || (n > 1 && !pick(Ty::kExact, b))) return;
        mods(a), mods(b);
        const uint32_t r = dst_temp();
        const uint8_t mk = mask();
        sh::Inst& in = emit(op, sh::rdst(r, mk), a, n > 1 ? b : sh::Src{});
        in.dst.sat = chance(15);
        set(r, mk, Ty::kExact);
    }
    // Results that both sides round differently go to outputs only
    void approx_op() {
        static constexpr sh::Op kOps[] = {sh::Op::kRcp, sh::Op::kRsq, sh::Op::kSqrt, sh::Op::kExp2, sh::Op::kLog2,
                                          sh::Op::kSin, sh::Op::kCos, sh::Op::kPow, sh::Op::kDiv, sh::Op::kMad,
                                          sh::Op::kDp2, sh::Op::kDp3, sh::Op::kDp4};
        const sh::Op op = kOps[rnd(sizeof kOps / sizeof kOps[0])];
        if ((op == sh::Op::kSin || op == sh::Op::kCos) && !lim.sqrt_trig) return;
        sh::Src a, b, c;
        if (!pick(Ty::kExact, a) || !pick(Ty::kExact, b) || !pick(Ty::kExact, c)) return;
        mods(a), mods(b), mods(c);
        if (op == sh::Op::kRsq || op == sh::Op::kSqrt || op == sh::Op::kLog2 || op == sh::Op::kPow) a.abs = true, a.neg = false;
        if (op == sh::Op::kPow) {
            // the IR leaves pow(0, y <= 0) undefined: bases from 0.25 on
            const uint32_t r = dst_temp();
            emit(sh::Op::kMax, sh::rdst(r), a, sh::msrc(m.imm_f(0.25f, 0.25f, 0.25f, 0.25f)));
            set(r, 0xf, Ty::kExact);
            a = sh::rsrc(r, static_cast<uint8_t>(rng()));
        }
        if (op == sh::Op::kSin || op == sh::Op::kCos) {
            // keep the argument small: the cores scale it before the unit
            const uint32_t r = dst_temp();
            emit(sh::Op::kFract, sh::rdst(r), a);
            set(r, 0xf, Ty::kExact);
            a = sh::rsrc(r, static_cast<uint8_t>(rng()));
            a.neg = chance(50);
        }
        const uint32_t o = out_idx[rnd(static_cast<uint32_t>(out_idx.size()))];
        const uint8_t mk = static_cast<uint8_t>(m.outputs[o].sem == sh::Sem::kDepth ? 1 : mask());
        sh::Inst& in = emit(op, sh::odst(o, mk), a, b, c);
        in.dst.sat = chance(15);
        for (uint32_t k = 0; k < 4; ++k)
            if (mk >> k & 1) out_ty[o * 4 + k] = depth ? Ty::kNone : Ty::kApprox;
    }
    void compare_op() {
        static constexpr sh::Op kOps[] = {sh::Op::kSlt, sh::Op::kSle, sh::Op::kSeq, sh::Op::kSne, sh::Op::kSge, sh::Op::kSgt};
        sh::Src a, b;
        if (!pick(Ty::kExact, a) || !pick(Ty::kExact, b)) return;
        mods(a), mods(b);
        const uint32_t r = dst_temp();
        const uint8_t mk = mask();
        emit(kOps[rnd(6)], sh::rdst(r, mk), a, b);
        set(r, mk, Ty::kBool);
    }
    void select_op() {
        sh::Src s, a, b;
        const Ty kind = lim.ints() && chance(40) ? Ty::kInt : Ty::kExact;
        if (!pick(Ty::kBool, s) || !pick(kind, a) || !pick(kind, b)) return;
        if (kind == Ty::kExact) mods(a), mods(b);
        const uint32_t r = dst_temp();
        const uint8_t mk = mask();
        emit(sh::Op::kSel, sh::rdst(r, mk), s, a, b).dst.sat = kind == Ty::kExact && chance(20);
        set(r, mk, kind);
    }
    void int_op() {
        static constexpr sh::Op kOps[] = {sh::Op::kIAdd, sh::Op::kISub, sh::Op::kINeg, sh::Op::kIAbs, sh::Op::kIMul,
                                          sh::Op::kIMin, sh::Op::kIMax, sh::Op::kUMin, sh::Op::kUMax, sh::Op::kShl,
                                          sh::Op::kIShr, sh::Op::kUShr, sh::Op::kAnd, sh::Op::kOr, sh::Op::kXor,
                                          sh::Op::kNot, sh::Op::kILt, sh::Op::kIGe, sh::Op::kIEq, sh::Op::kINe,
                                          sh::Op::kULt, sh::Op::kUGe, sh::Op::kI2F, sh::Op::kU2F, sh::Op::kF2I,
                                          sh::Op::kF2U, sh::Op::kIDiv, sh::Op::kUDiv, sh::Op::kIMod, sh::Op::kUMod};
        const sh::Op op = kOps[rnd(sizeof kOps / sizeof kOps[0])];
        const bool from_float = op == sh::Op::kF2I || op == sh::Op::kF2U;
        sh::Src a, b;
        if (!pick(from_float ? Ty::kExact : Ty::kInt, a) || !pick(Ty::kInt, b)) return;
        if (from_float) mods(a);
        const uint32_t r = dst_temp();
        const uint8_t mk = mask();
        emit(op, sh::rdst(r, mk), a, b);
        const bool cmp = op >= sh::Op::kILt && op <= sh::Op::kUGe;
        set(r, mk, cmp ? Ty::kBool : op == sh::Op::kI2F || op == sh::Op::kU2F ? Ty::kExact : Ty::kInt);
    }
    void bool_logic() {
        static constexpr sh::Op kOps[] = {sh::Op::kAnd, sh::Op::kOr, sh::Op::kXor, sh::Op::kNot};
        const sh::Op op = kOps[rnd(4)];
        sh::Src a, b;
        if (!pick(Ty::kBool, a) || !pick(Ty::kBool, b)) return;
        const uint32_t r = dst_temp();
        const uint8_t mk = mask();
        emit(op, sh::rdst(r, mk), a, b);
        set(r, mk, Ty::kBool);
    }
    void to_output() {
        const uint32_t o = out_idx[rnd(static_cast<uint32_t>(out_idx.size()))];
        const bool depth_out = m.outputs[o].sem == sh::Sem::kDepth;
        const Ty kind = lim.ints() && !depth_out && chance(30) ? (chance(50) ? Ty::kInt : Ty::kBool) : Ty::kExact;
        sh::Src a;
        if (!pick(kind, a)) return;
        if (kind == Ty::kExact) mods(a);
        const uint8_t mk = static_cast<uint8_t>(depth_out ? 1 : mask());
        sh::Inst& in = emit(sh::Op::kMov, sh::odst(o, mk), a);
        in.dst.sat = kind == Ty::kExact && chance(20);
        for (uint32_t k = 0; k < 4; ++k)
            if (mk >> k & 1) out_ty[o * 4 + k] = depth ? Ty::kNone : kind;
    }
    // Relative indices: F2I of an exact value (-1 to 3), before HALTI2 also of its floor (ARB's ARL), some moved by
    // an immediate to reach outside of the array and the constant buffer
    void make_index() {
        sh::Src a;
        if (!pick(Ty::kExact, a)) return;
        mods(a);
        const uint8_t mk = mask();
        if (chance(30)) {
            const uint32_t r = dst_temp();
            emit(sh::Op::kFloor, sh::rdst(r, mk), a);
            set(r, mk, Ty::kExact);
            a = sh::rsrc(r);
        }
        emit(sh::Op::kF2I, sh::rdst(idx, mk), a);
        set(idx, mk, Ty::kAddr);
        if (chance(50)) {
            const auto k = [&] { return static_cast<uint32_t>(static_cast<int32_t>(rnd(12)) - 4); };
            const uint32_t im = m.imm_u(k(), k(), k(), k());
            if (chance(50)) emit(sh::Op::kIAdd, sh::rdst(idx, mk), sh::rsrc(idx), sh::msrc(im));
            else if (chance(50)) emit(sh::Op::kISub, sh::rdst(idx, mk), sh::rsrc(idx), sh::msrc(im));
            else emit(sh::Op::kISub, sh::rdst(idx, mk), sh::msrc(im), sh::rsrc(idx));
        }
    }
    bool index_comp(uint8_t& c) {
        uint8_t cs[4];
        uint32_t n = 0;
        for (uint8_t k = 0; k < 4; ++k)
            if (t(idx, k) == Ty::kAddr) cs[n++] = k;
        if (!n) return false;
        c = cs[rnd(n)];
        return true;
    }
    // element k + r[idx].c of the array or the constant buffer; outside of them it reads 0
    sh::Src rel_src() {
        uint8_t c = 0;
        if (!index_comp(c)) return {};
        sh::Src s = arr_len && chance(50) ? sh::rsrc(arr + rnd(arr_len), static_cast<uint8_t>(rng())) : sh::csrc(0, rnd(cbuf_vec4s), static_cast<uint8_t>(rng()));
        s.rel = idx, s.rel_comp = c;
        return s;
    }
    void rel_read() {
        sh::Src a = rel_src(), b;
        if (a.file == sh::File::kNone) return;
        mods(a);
        const uint32_t r = dst_temp();
        const uint8_t mk = mask();
        const uint32_t k = rnd(4);
        if (k == 0) emit(sh::Op::kMov, sh::rdst(r, mk), a);
        else if (k == 1 && pick(Ty::kExact, b)) emit(sh::Op::kAdd, sh::rdst(r, mk), a, b);
        else if (k == 2) emit(sh::Op::kMul, sh::rdst(r, mk), a, rel_src().file != sh::File::kNone ? rel_src() : a);
        else emit(sh::Op::kMax, sh::rdst(r, mk), a, a);
        set(r, mk, Ty::kExact);
    }
    // array writes: relative ones (dropped outside), direct ones from a relative source
    void rel_write() {
        uint8_t c = 0;
        sh::Src a;
        if (!arr_len || !index_comp(c) || !pick(Ty::kExact, a)) return;
        mods(a);
        sh::Dst d = sh::rdst(arr + rnd(arr_len), mask());
        if (chance(30)) {
            sh::Src b = rel_src();
            if (b.file == sh::File::kNone) return;
            emit(sh::Op::kAdd, d, a, b);
            return;
        }
        d.rel = idx, d.rel_comp = c;
        emit(chance(70) ? sh::Op::kMov : sh::Op::kFloor, d, a).dst.sat = chance(15);
    }
    void derivative() {
        if (!fs || depth || killed) return;
        sh::Src a;
        if (!pick(Ty::kExact, a)) return;
        const uint32_t r = dst_temp();
        const uint8_t mk = mask();
        emit(chance(50) ? sh::Op::kDdx : sh::Op::kDdy, sh::rdst(r, mk), a);
        set(r, mk, Ty::kExact);
    }

    // Types of a block's writes merge with those before it
    void merge(const std::vector<Ty>& before, const std::vector<Ty>& out_before) {
        for (size_t i = 0; i < ty.size(); ++i)
            if (ty[i] != before[i]) ty[i] = Ty::kNone;
        for (size_t i = 0; i < out_ty.size(); ++i)
            if (out_ty[i] != out_before[i]) out_ty[i] = Ty::kNone;
    }

    void block(uint32_t n) {
        for (uint32_t i = 0; i < n && budget; ++i, --budget) {
            const uint32_t k = rnd(100);
            if (k < 30) float_op();
            else if (k < 42) approx_op();
            else if (k < 52) compare_op();
            else if (k < 60) select_op();
            else if (k < 70 && lim.ints()) int_op();
            else if (k < 73 && lim.ints()) bool_logic();
            else if (k < 80) to_output();
            else if (k < 83) derivative();
            else if (k < 88 && depth < 3) if_block();
            else if (k < 91 && depth < 2 && loops < 3) loop_block();
            else if (k < 93 && fs) kill();
            else if (k < 95 && rel) make_index();
            else if (k < 98 && rel) rel_read();
            else if (k < 100 && rel) rel_write();
            else float_op();
        }
    }
    void if_block() {
        sh::Src c;
        if (!pick(Ty::kBool, c)) return;
        const std::vector<Ty> before = ty, out_before = out_ty;
        emit(sh::Op::kIf, {}, c);
        ++depth;
        block(1 + rnd(5));
        if (chance(50)) {
            // the else block starts from the types before the if
            const std::vector<Ty> then_ty = ty, then_out = out_ty;
            ty = before, out_ty = out_before;
            emit(sh::Op::kElse);
            block(1 + rnd(5));
            merge(then_ty, then_out);
        }
        --depth;
        emit(sh::Op::kEndIf);
        merge(before, out_before);
    }
    // counter c from 0 to n with the exit test on top: at least one round
    void loop_block() {
        const uint32_t c = dst_temp(), flag = dst_temp();
        if (c == flag) return;
        uint32_t free_temps = 0;
        for (uint32_t r = 0; r < temps; ++r) free_temps += !reserved[r];
        if (free_temps < 4) return;
        const std::vector<Ty> before = ty, out_before = out_ty;
        const uint32_t zero = m.imm_f(0, 0, 0, 0), one = m.imm_f(1, 1, 1, 1);
        const uint32_t limit = m.imm_f(static_cast<float>(1 + rnd(4)), 0, 0, 0);
        emit(sh::Op::kMov, sh::rdst(c, 1), sh::msrc(zero));
        t(c, 0) = Ty::kNone;
        emit(sh::Op::kLoop);
        ++depth, ++loops;
        emit(sh::Op::kAdd, sh::rdst(c, 1), sh::rsrc(c, sh::swz_rep(0)), sh::msrc(one));
        emit(sh::Op::kSge, sh::rdst(flag, 1), sh::rsrc(c, sh::swz_rep(0)), sh::msrc(limit, sh::swz_rep(0)));
        t(flag, 0) = Ty::kNone;
        emit(sh::Op::kIf, {}, sh::rsrc(flag, sh::swz_rep(0)));
        emit(sh::Op::kBreak);
        emit(sh::Op::kEndIf);
        reserved[c] = reserved[flag] = true;
        block(1 + rnd(4));
        reserved[c] = reserved[flag] = false;
        emit(sh::Op::kEndLoop);
        --depth, --loops;
        merge(before, out_before);
    }
    void kill() {
        sh::Src c;
        if (!pick(Ty::kBool, c)) return;
        emit(sh::Op::kKill, {}, c);
        killed = true;
    }

    bool build(uint32_t len) {
        m.stage = fs ? sh::Stage::kFragment : sh::Stage::kVertex;
        const uint32_t ins = 1 + rnd(4);
        if (fs && chance(50)) in_idx.push_back(m.input(sh::Sem::kFragCoord));
        for (uint32_t i = 0; i < ins; ++i)
            in_idx.push_back(m.input(fs ? sh::Sem::kTexCoord : sh::Sem::kGeneric, static_cast<uint8_t>(i)));
        if (fs) {
            for (uint32_t i = 0, n = 1 + rnd(lim.rts); i < n; ++i) out_idx.push_back(m.output(sh::Sem::kColor, static_cast<uint8_t>(i)));
            if (chance(20)) out_idx.push_back(m.output(sh::Sem::kDepth, 0, 1));
        } else {
            out_idx.push_back(m.output(sh::Sem::kPosition));
            for (uint32_t i = 0, n = 1 + rnd(3); i < n; ++i) out_idx.push_back(m.output(sh::Sem::kGeneric, static_cast<uint8_t>(i)));
        }
        out_ty.assign(m.outputs.size() * 4, Ty::kNone);
        cbuf_vec4s = 2 + rnd(6);
        m.cbuf(0, cbuf_vec4s);
        temps = 4 + rnd(8);
        m.temp(temps);
        // the index temp follows the others, so that only index operations pick it; then the array
        rel = chance(40);
        idx = m.temp(1);
        ty.assign(size_t{temps + 1} * 4, Ty::kNone);
        reserved.assign(temps, false);
        if (rel && chance(70)) {
            arr_len = 1 + rnd(6), arr = m.temp(arr_len);
            m.array(arr, arr_len);
            for (uint32_t k = 0; k < arr_len; ++k) {
                sh::Src a;
                pick(Ty::kExact, a);
                emit(sh::Op::kMov, sh::rdst(arr + k), a);
            }
        }
        // every temp starts with a value
        for (uint32_t r = 0; r < temps; ++r) {
            sh::Src a;
            pick(Ty::kExact, a);
            emit(sh::Op::kMov, sh::rdst(r), a);
            set(r, 0xf, Ty::kExact);
        }
        if (lim.ints())
            for (uint32_t r = 0; r < 2; ++r) {
                emit(sh::Op::kMov, sh::rdst(r), sh::msrc(m.imm_u(rng() % 100, 7, 0xffffff00u, rng())));
                set(r, 0xf, Ty::kInt);
            }
        budget = len;
        block(len);
        for (uint32_t o : out_idx) // outputs get something exact at the end too
            for (uint32_t k = 0; k < 4; ++k)
                if (out_ty[o * 4 + k] == Ty::kNone && chance(50)) {
                    sh::Src a;
                    if (!pick(Ty::kExact, a)) continue;
                    emit(sh::Op::kMov, sh::odst(o, static_cast<uint8_t>(1u << k)), a);
                    out_ty[o * 4 + k] = Ty::kExact;
                }
        const char* err = nullptr;
        if (!sh::validate(m, &err)) {
            check(false, std::string("generated module invalid: ") + (err ? err : "?"));
            return false;
        }
        return true;
    }
};

// Lane values: four lanes of a 2x2 quad
const float* g_in0x = nullptr; // overrides input 0 .x per lane

float lane_val(uint32_t lane, uint32_t i, uint32_t c) {
    if (g_in0x && i == 0 && c == 0) return g_in0x[lane];
    return 0.25f * static_cast<float>(lane) - 1.25f + 0.375f * static_cast<float>(c) + 0.5f * static_cast<float>(i % 3) -
           0.0625f * static_cast<float>((lane * 7 + c * 3 + i) % 5);
}

bool close(uint32_t got, uint32_t want, Ty kind) {
    if (got == want || kind == Ty::kNone) return true;
    if (kind == Ty::kInt || kind == Ty::kBool) return false;
    const float g = u2f(got), w = u2f(want);
    if (std::isnan(g) && std::isnan(w)) return true;
    if (kind == Ty::kExact) return g == w; // +0 and -0
    // floor, ceil, trunc and round built from frc keep no sign of zero: its reciprocal may be either infinity
    if (std::isinf(g) || std::isinf(w)) return std::fabs(g) > 1e30f && std::fabs(w) > 1e30f;
    return std::fabs(g - w) <= 2e-3f * std::fmax(std::fabs(g), std::fabs(w)) + 2e-3f;
}

struct Result {
    uint32_t done = 0;
    std::vector<uint32_t> out; // (o * 4 + c) * 4 + lane
};

void interp_run(const sh::Module& m, const std::vector<uint32_t>& cbuf, Result& r) {
    ip::Program* p = ip::create(m);
    ip::Machine mach;
    mach.bind(p);
    mach.set_cbuf(0, reinterpret_cast<const uint8_t*>(cbuf.data()), cbuf.size() * 4);
    for (uint32_t i = 0; i < m.inputs.size(); ++i)
        for (uint32_t c = 0; c < 4; ++c)
            for (uint32_t l = 0; l < 4; ++l) mach.in(i)->v[c][l] = f2u(lane_val(l, i, c));
    r.done = mach.run(0xf, m.stage == sh::Stage::kFragment);
    r.out.assign(m.outputs.size() * 16, 0);
    for (uint32_t o = 0; o < m.outputs.size(); ++o)
        for (uint32_t c = 0; c < 4; ++c)
            for (uint32_t l = 0; l < 4; ++l) r.out[(o * 4 + c) * 4 + l] = mach.out(o)->v[c][l];
    ip::destroy(p);
}

gcsim::Config sim_config(const ShaderLimits& l) {
    gcsim::Config c;
    c.halti = l.halti, c.fast_transcendentals = l.fast_transcendentals, c.sign_floor_ceil = l.sign_floor_ceil;
    c.sqrt_trig = l.sqrt_trig, c.one_const_limit = l.one_const_limit, c.temps = l.temps, c.uniforms = l.uniforms;
    return c;
}

bool sim_run(const ShaderLimits& l, const sh::Module& m, const Shader& s, const uint32_t* code,
             const std::vector<uint32_t>& cbuf, Result& r, std::string* err) {
    gcsim::Machine sim;
    sim.cfg = sim_config(l);
    sim.uniforms.assign(size_t{s.uniforms} * 4, 0);
    for (uint32_t i = 0; i < cbuf.size(); ++i) sim.uniforms[s.cbuf_base[0] * 4 + i] = cbuf[i];
    for (uint32_t i = 0; i < s.imm.size(); ++i) sim.uniforms[s.imm_base * 4 + i] = s.imm[i];
    sim.reset();
    for (uint32_t i = 0; i < m.inputs.size(); ++i)
        for (uint32_t c = 0; c < 4; ++c)
            for (uint32_t ln = 0; ln < 4; ++ln) sim.reg(s.in_reg[i], c, ln) = f2u(lane_val(ln, i, c));
    const bool ok = sim.run(code, s.instructions(), 0xf);
    if (!ok && err) *err = sim.errors.empty() ? "budget" : sim.errors[0];
    r.done = 0xf & ~sim.killed;
    r.out.assign(m.outputs.size() * 16, 0);
    for (uint32_t o = 0; o < m.outputs.size(); ++o)
        for (uint32_t c = 0; c < 4; ++c)
            for (uint32_t ln = 0; ln < 4; ++ln) r.out[(o * 4 + c) * 4 + ln] = sim.reg(s.out_reg[o], c, ln);
    return ok;
}

// Lanes and components where the two runs differ
uint32_t differences(const Gen& g, const Result& a, const Result& b, std::string* first) {
    uint32_t n = 0;
    if (a.done != b.done) {
        if (first && first->empty()) *first = "killed lanes " + std::to_string(a.done) + " vs " + std::to_string(b.done);
        ++n;
    }
    for (uint32_t o = 0; o < g.m.outputs.size(); ++o)
        for (uint32_t c = 0; c < 4; ++c)
            for (uint32_t l = 0; l < 4; ++l) {
                if (!(a.done & b.done & 1u << l)) continue;
                const uint32_t i = (o * 4 + c) * 4 + l;
                if (close(a.out[i], b.out[i], g.out_ty[o * 4 + c])) continue;
                if (first && first->empty()) {
                    char buf[160];
                    std::snprintf(buf, sizeof buf, "output %u.%c lane %u: 0x%08x (%g) vs 0x%08x (%g)", o, "xyzw"[c], l,
                                  a.out[i], u2f(a.out[i]), b.out[i], u2f(b.out[i]));
                    *first = buf;
                }
                ++n;
            }
    return n;
}

void dump(const sh::Module& m, const Shader& s) {
    std::vector<char> buf(1 << 16);
    sh::dump(m, buf.data(), buf.size());
    std::printf("%s", buf.data());
    for (uint32_t i = 0; i < s.instructions(); ++i) std::printf("  %3u: %s\n", i, gcsim::disasm(s.code.data() + i * 4).c_str());
}

struct Stats {
    uint32_t modules = 0, compiled = 0, declined = 0, instructions = 0, mutants = 0, caught = 0;
};

void random_modules(const Core& core, uint32_t count, uint32_t seed, Stats& st) {
    std::mt19937 rng(seed);
    for (uint32_t n = 0; n < count; ++n) {
        Gen g(rng, core.lim, n & 1);
        if (!g.build(8 + g.rnd(40))) continue;
        ++st.modules;
        // Colour outputs of R/B ordered targets come out .zyxw
        fb::viv::CgOptions opt;
        if (g.fs) opt.swap_rb = static_cast<uint8_t>(g.rnd(256));
        Shader s;
        const char* why = fb::viv::cg_compile(core.lim, g.m, s, opt);
        if (why) {
            ++st.declined;
            if (g_verbose) {
                std::printf("  declined: %s\n", why);
                dump(g.m, s);
            }
            // only declines the generator cannot avoid
            check(!core.lim.ints() || std::string(why) == "too many temps", std::string(core.name) + " declined: " + why);
            continue;
        }
        ++st.compiled, st.instructions += s.instructions();
        std::vector<uint32_t> cbuf(g.cbuf_vec4s * 4);
        for (uint32_t i = 0; i < cbuf.size(); ++i) cbuf[i] = f2u(static_cast<float>(static_cast<int>(rng() % 33) - 16) * 0.125f);
        Result want, got;
        interp_run(g.m, cbuf, want);
        for (uint32_t o = 0; o < g.m.outputs.size(); ++o)
            if (g.m.outputs[o].sem == sh::Sem::kColor && (opt.swap_rb >> g.m.outputs[o].index & 1u)) {
                for (uint32_t l = 0; l < 4; ++l) std::swap(want.out[(o * 4) * 4 + l], want.out[(o * 4 + 2) * 4 + l]);
                std::swap(g.out_ty[o * 4], g.out_ty[o * 4 + 2]);
            }
        std::string err, first;
        // CG_TRACE=module CG_CORE=name-prefix: the simulator prints the writes of that module
        gcsim::g_trace = std::getenv("CG_TRACE") && std::getenv("CG_CORE") && std::atoi(std::getenv("CG_TRACE")) == int(n) &&
                         std::string(core.name).rfind(std::getenv("CG_CORE"), 0) == 0;
        const bool ran = sim_run(core.lim, g.m, s, s.code.data(), cbuf, got, &err);
        gcsim::g_trace = false;
        const uint32_t diff = ran ? differences(g, want, got, &first) : 1;
        if (!check(ran && !diff, std::string(core.name) + " module " + std::to_string(n) + ": " + (ran ? first : err))) {
            if (g_fails < 4 || g_verbose) dump(g.m, s);
            continue;
        }
        // Mutation check: one flipped bit of the code has to show in the results or the simulator's checks. Bits that
        // only touch dead instructions or dead lanes make equivalent mutants: a probe finds the live ones first.
        auto alters = [&](const std::vector<uint32_t>& code) {
            Result r;
            std::string e;
            return !sim_run(core.lim, g.m, s, code.data(), cbuf, r, &e) || differences(g, got, r, nullptr) != 0;
        };
        for (uint32_t k = 0, tries = 0; k < 3 && tries < 24; ++tries) {
            std::vector<uint32_t> bad(s.code.begin(), s.code.end());
            const uint32_t at = g.rnd(s.instructions());
            std::memset(bad.data() + 4 * at, 0, 16);
            if (!alters(bad)) continue;
            uint32_t lanes = 0;
            for (uint32_t c = 0; c < 4; ++c) {
                std::copy(s.code.begin() + 4 * at, s.code.begin() + 4 * at + 4, bad.begin() + 4 * at);
                bad[4 * at] &= ~(1u << (23 + c));
                if (s.code[4 * at] >> (23 + c) & 1 ? alters(bad) : true) lanes |= 1u << c;
            }
            std::copy(s.code.begin() + 4 * at, s.code.begin() + 4 * at + 4, bad.begin() + 4 * at);
            const std::vector<uint32_t> live = live_bits(s.code.data() + 4 * at, lanes);
            const uint32_t bit = at * 128 + live[g.rnd(static_cast<uint32_t>(live.size()))];
            bad[bit / 32] ^= 1u << (bit % 32);
            ++k;
            Result mut;
            std::string e2;
            const bool ok2 = sim_run(core.lim, g.m, s, bad.data(), cbuf, mut, &e2);
            ++st.mutants;
            if (!ok2 || differences(g, got, mut, nullptr)) ++st.caught;
            else if (std::getenv("CG_SURVIVORS"))
                std::printf("survivor bit %u of %u/%u: %s\n", bit % 128, at, s.instructions(),
                            gcsim::disasm(s.code.data() + 4 * at).c_str());
        }
    }
}

// Bits of one instruction the hardware reads: the mutation check flips only these
std::vector<uint32_t> live_bits(const uint32_t w[4], uint32_t live_lanes) {
    namespace D = gcsim::detail;
    const D::u128 v = D::pack(w);
    const uint32_t op = D::field(v, 0, 5) | D::field(v, 80, 80) << 6;
    const D::OpInfo& oi = D::op_table()[op];
    std::vector<uint32_t> b;
    auto range = [&](unsigned lo, unsigned hi) {
        for (unsigned i = lo; i <= hi; ++i) b.push_back(i);
    };
    // RMODE counts where the compiler sets it (rtz factors); PMODE is outside the model (UNVERIFIED)
    range(0, 10), b.push_back(80), b.push_back(53), range(94, 95);
    if (oi.flags & D::F_DST) b.push_back(11);
    const bool cf = oi.form == D::Form::Branch || oi.form == D::Form::Call;
    const uint32_t mask = D::field(v, 12, 12) ? D::field(v, 23, 26) & live_lanes : 0;
    if (mask) {
        range(12, 12), range(16, 22);
        for (unsigned c = 0; c < 4; ++c)
            if (live_lanes >> c & 1) b.push_back(23 + c);
    }
    if (oi.form >= D::Form::TexSrc0MaybeSrc2) range(27, 42);
    else if (!cf && D::field(v, 32, 33)) range(32, 33);
    if (cf) range(103, 117);
    const bool all = oi.cls == D::DP2 || oi.cls == D::DP3 || oi.cls == D::DP4 || cf || oi.form == D::Form::Kill;
    for (unsigned k = 0; k < 3; ++k) {
        const D::SrcPos& p = D::kSrcPos[k];
        b.push_back(p.use);
        if (!D::field(v, p.use, p.use) || (cf && k == 2)) continue;
        // swizzle lanes the op reads; inline immediates keep their whole payload there. Address modes only add a0,
        // which no generated module sets.
        const bool imm = D::field(v, p.rgroup, p.rgroup + 2) == 7;
        range(p.reg, p.reg + 8), b.push_back(p.neg), b.push_back(p.abs), range(p.rgroup, p.rgroup + 2);
        if (imm) b.push_back(p.amode), b.push_back(p.amode + 1), b.push_back(p.amode + 2);
        const uint32_t lanes = imm || all ? 0xf : (oi.flags & D::F_SCALAR) ? 1 : mask;
        for (unsigned c = 0; c < 4; ++c)
            if (lanes >> c & 1) range(p.swiz + 2 * c, p.swiz + 2 * c + 1);
    }
    return b;
}

// Encodings against instructions of the blob as Mesa's disassembler test lists them (src/etnaviv/isa/tests/disasm.cpp)
void encodings() {
    namespace I = fb::viv::isa;
    struct Case {
        I::Inst in;
        uint32_t want[4];
        const char* what;
    };
    auto mk = [](I::Opc op, I::Dst d, I::Src s0, I::Src s1, I::Src s2) {
        I::Inst in;
        in.op = op, in.dst = d, in.src[0] = s0, in.src[1] = s1, in.src[2] = s2;
        return in;
    };
    const uint8_t xxxx = I::swiz_rep(0), yyyy = I::swiz_rep(1);
    std::vector<Case> cs = {
        {mk(I::Opc::kAdd, I::temp_dst(0, 1), I::temp(1, xxxx), {}, I::temp(0, xxxx)), {0x00801001, 0x00001804, 0, 8},
         "disasm.cpp:125 add"},
        {mk(I::Opc::kMul, I::temp_dst(0, 1), I::temp(1, xxxx), I::temp(0, xxxx), {}), {0x00801003, 0x00001804, 0x40, 0},
         "disasm.cpp:127 mul"},
        {mk(I::Opc::kFrc, I::temp_dst(1), {}, {}, I::temp(1, I::swiz(1, 2, 3, 0))), {0x07811013, 0x00000004, 0, 0x000e4018},
         "disasm.cpp:140 frc"},
        {mk(I::Opc::kTexld, I::temp_dst(1), I::temp(1, I::swiz(0, 1, 1, 1)), {}, {}), {0x07811018, 0x15001f20, 0, 0},
         "disasm.cpp:96 texld"},
        {mk(I::Opc::kLshift, I::temp_dst(0, 1), I::temp(0, yyyy), {}, I::immediate(I::ImmKind::kS20, 2)),
         {0x00801019, 0x15400804, 0x40010000, 0x74000028}, "disasm.cpp:184 lshift.s32"},
    };
    cs[4].in.type = I::Type::kS32;
    I::Inst mova = mk(I::Opc::kMovai, {}, {}, {}, I::temp(1, I::swiz_rep(3)));
    mova.type = I::Type::kU32, mova.dst.mask = 0x4;
    cs.push_back({mova, {0x02000016, 0x00200000, 0x80010000, 0x003fc018}, "disasm.cpp:181 movai.u32.pack"});
    I::Inst br;
    br.op = I::Opc::kBranch, br.target = 33;
    cs.push_back({br, {0x00000016, 0, 0, 0x00001080}, "disasm.cpp:143 branch"});
    br.cond = I::Cond::kGt, br.target = 5, br.src[0] = I::uniform(0, xxxx), br.src[1] = I::temp(1, xxxx);
    cs.push_back({br, {0x00000056, 0x00000800, 0x000000d0, 0x00000280}, "disasm.cpp:220 branch.gt"});
    // the blob's STORE (type f32; Mesa's xfb stores and the compiler's take u32) and atomics
    const uint8_t zzzz = I::swiz_rep(2);
    I::Inst st = mk(I::Opc::kStore, {}, I::uniform(0, xxxx), I::immediate(I::ImmKind::kS20, 0), I::temp(0, xxxx));
    st.dst.mask = 0x1, st.skphp = st.denorm = true;
    cs.push_back({st, {0x00800033, 0x00000c84, 0x10000050, 0x0000000f}, "disasm.cpp store.skpHp.denorm"});
    I::Inst at = mk(I::Opc::kAtomicAdd, I::temp_dst(0, 1), I::uniform(0, zzzz), I::immediate(I::ImmKind::kS20, 0), I::temp(0, xxxx));
    at.type = I::Type::kS32, at.skphp = true;
    cs.push_back({at, {0x00801025, 0x2a800884, 0x50010050, 0x0000000f}, "disasm.cpp atomic_add.skpHp.s32"});
    at = mk(I::Opc::kAtomicAdd, I::temp_dst(6, 2), I::uniform(0, zzzz), I::immediate(I::ImmKind::kU20, 0), I::immediate(I::ImmKind::kU20, 1));
    at.type = I::Type::kU32;
    cs.push_back({at, {0x01061025, 0x2aa00804, 0xa0010050, 0x7800001f}, "disasm.cpp atomic_add.u32"});
    at = mk(I::Opc::kAtomicCmpXchg, I::temp_dst(0, 1), I::uniform(0, zzzz), I::immediate(I::ImmKind::kS20, 0), I::temp(0, I::swiz(0, 1, 1, 1)));
    at.type = I::Type::kS32, at.skphp = true;
    cs.push_back({at, {0x00801027, 0x2a800884, 0x50010050, 0x0015000f}, "disasm.cpp atomic_cmp_xchg.skpHp.s32"});
    for (const Case& c : cs) {
        uint32_t got[4];
        I::encode(c.in, got);
        char buf[160];
        std::snprintf(buf, sizeof buf, "%s: %08x %08x %08x %08x", c.what, got[0], got[1], got[2], got[3]);
        check(!std::memcmp(got, c.want, sizeof got), buf);
    }
}

// Fixed cases: the code the compiler picks for the generations
void fixed_cases() {
    const std::vector<Core> cs = cores();
    for (const Core& core : cs) {
        sh::Module m;
        m.stage = sh::Stage::kFragment;
        const uint32_t in = m.input(sh::Sem::kTexCoord, 0), out = m.output(sh::Sem::kColor, 0);
        m.cbuf(0, 2);
        m.temp(2);
        // two different uniforms in one instruction
        m.emit(sh::Op::kMad, sh::rdst(0), sh::csrc(0, 0), sh::csrc(0, 1), sh::isrc(in));
        m.emit(sh::Op::kMov, sh::odst(out), sh::rsrc(0));
        Shader s;
        const char* why = fb::viv::cg_compile(core.lim, m, s);
        check(!why, std::string(core.name) + ": two uniforms compile");
        if (!why) check(s.instructions() == (core.lim.one_const_limit ? 3u : 2u),
                        std::string(core.name) + ": a MOV for the second uniform where the cores need it");
    }
    // integer operations below HALTI2 are declined with a reason
    sh::Module m;
    m.stage = sh::Stage::kVertex;
    const uint32_t out = m.output(sh::Sem::kPosition);
    m.temp(1);
    m.emit(sh::Op::kIAdd, sh::rdst(0), sh::msrc(m.imm_u(1, 2, 3, 4)), sh::msrc(m.imm_u(1, 2, 3, 4)));
    m.emit(sh::Op::kMov, sh::odst(out), sh::rsrc(0));
    Shader s;
    const char* why = fb::viv::cg_compile(cs[1].lim, m, s);
    check(why && std::string(why).find("HALTI2") != std::string::npos, "integers below HALTI2 declined");
}

// Relative addressing: element 1 + idx of a constant buffer, of a temp array before and after a relative write
// to element idx and 2 + idx, with idx = int(in.x) from inside, the edges and far outside of both; outside reads
// give 0 and writes are dropped
void rel_cases() {
    std::vector<Core> cs = cores();
    Core nomovai = cs[3];
    nomovai.name = "HALTI5 without MOVAI", nomovai.lim.movai = false;
    cs.push_back(nomovai);
    const float sets[][4] = {{-3.5f, -2, -1, -0.5f}, {0, 0.9f, 1, 1.5f},   {2, 2.99f, 3, 4},
                             {5, 100, -100, 3e9f},    {-3e9f, 1e20f, -1e20f, 7}};
    constexpr uint32_t kCb = 4, kArr = 3;
    for (const Core& core : cs) {
        for (bool fs : {false, true}) {
            sh::Module m;
            m.stage = fs ? sh::Stage::kFragment : sh::Stage::kVertex;
            const uint32_t in = m.input(fs ? sh::Sem::kTexCoord : sh::Sem::kGeneric, 0);
            uint32_t o[6];
            if (!fs) m.output(sh::Sem::kPosition);
            for (uint32_t k = 0; k < 6; ++k) o[k] = fs ? m.output(sh::Sem::kColor, k) : m.output(sh::Sem::kGeneric, k);
            if (fs && core.lim.rts < 6) continue;
            m.cbuf(0, kCb);
            const uint32_t idx = m.temp(1), idx2 = m.temp(1), arr = m.temp(kArr);
            m.array(arr, kArr);
            // the register ahead of the temps (the last output) holds values: reads outside the array give 0 still
            m.emit(sh::Op::kMov, sh::odst(o[5]), sh::msrc(m.imm_f(5, 5, 5, 5)));
            for (uint32_t k = 0; k < kArr; ++k) {
                const float b = 100.0f + 10.0f * static_cast<float>(k);
                m.emit(sh::Op::kMov, sh::rdst(arr + k), sh::msrc(m.imm_f(b, b + 1, b + 2, b + 3)));
            }
            // neg and abs do not apply to integer operations
            sh::Src x = sh::isrc(in, sh::swz_rep(0));
            x.neg = true;
            m.emit(sh::Op::kF2I, sh::rdst(idx, 0x1), x);
            // the same index through ISub: idx2 = idx - (-1), so idx2.y + 0 is element 1 + idx
            m.emit(sh::Op::kISub, sh::rdst(idx2, 0x2), sh::rsrc(idx, sh::swz_rep(0)), sh::msrc(m.imm_u(~0u, ~0u, ~0u, ~0u)));
            auto rel = [](sh::Src s, uint32_t r, uint8_t c) { return s.rel = r, s.rel_comp = c, s; };
            m.emit(sh::Op::kMov, sh::odst(o[0]), rel(sh::csrc(0, 0), idx2, 1));
            m.emit(sh::Op::kMov, sh::odst(o[1]), rel(sh::rsrc(arr + 1), idx, 0));
            sh::Dst w = sh::rdst(arr);
            w.rel = idx, w.rel_comp = 0;
            m.emit(sh::Op::kMov, w, sh::msrc(m.imm_f(7, 8, 9, 6)));
            m.emit(sh::Op::kAdd, sh::odst(o[2]), sh::rsrc(arr), rel(sh::rsrc(arr + 2), idx, 0));
            m.emit(sh::Op::kMov, sh::odst(o[3]), sh::rsrc(arr + 1));
            m.emit(sh::Op::kMov, sh::odst(o[4]), sh::rsrc(arr + 2));
            // two relative uniforms: the one-const limit moves one to scratch, without its addressing mode
            const uint32_t acc = m.temp(1);
            m.emit(sh::Op::kMad, sh::rdst(acc), rel(sh::csrc(0, 3), idx, 0), rel(sh::csrc(0, 0), idx2, 1), rel(sh::rsrc(arr), idx2, 1));
            // the index changes (idx2.y = idx + 1 - 2): the address register has to follow
            m.emit(sh::Op::kIAdd, sh::rdst(idx2, 0x2), sh::rsrc(idx2), sh::msrc(m.imm_u(~1u, ~1u, ~1u, ~1u)));
            m.emit(sh::Op::kAdd, sh::odst(o[5]), sh::rsrc(acc), rel(sh::csrc(0, 0), idx2, 1));
            Shader s;
            const std::string name = std::string(core.name) + (fs ? " fragment" : " vertex") + ": relative addressing";
            const char* why = fb::viv::cg_compile(core.lim, m, s);
            if (!check(!why, name + " compiles" + (why ? std::string(": ") + why : ""))) continue;
            uint32_t movai = 0, movar = 0;
            for (uint32_t i = 0; i < s.instructions(); ++i) {
                const uint32_t op = (s.code[4 * i] & 0x3f) | (s.code[4 * i + 2] >> 16 & 1) << 6;
                movai += op == 0x56, movar += op == 0x0a;
            }
            check(core.lim.ints() && core.lim.movai ? movai && !movar : movar && !movai, name + ": MOVAI only with the feature");
            std::vector<uint32_t> cbuf(kCb * 4);
            for (uint32_t i = 0; i < cbuf.size(); ++i) cbuf[i] = f2u(1.0f + static_cast<float>(i / 4 * 10 + i % 4));
            for (const auto& set : sets) {
                g_in0x = set;
                Result want, got;
                interp_run(m, cbuf, want);
                std::string err;
                const bool ran = sim_run(core.lim, m, s, s.code.data(), cbuf, got, &err);
                g_in0x = nullptr;
                if (!check(ran, name + " runs: " + err)) break;
                const uint32_t fails0 = g_fails;
                for (uint32_t l = 0; l < 4; ++l) {
                    const double x = std::trunc(static_cast<double>(set[l]));
                    const int64_t i = x > 2147483647.0 ? 2147483647 : x < -2147483648.0 ? -2147483648LL : static_cast<int64_t>(x);
                    float a[kArr][4], e[6][4];
                    for (uint32_t k = 0; k < kArr; ++k)
                        for (uint32_t c = 0; c < 4; ++c) a[k][c] = 100.0f + 10.0f * static_cast<float>(k) + static_cast<float>(c);
                    auto cb = [&](int64_t k, uint32_t c) { return k >= 0 && k < kCb ? u2f(cbuf[k * 4 + c]) : 0.0f; };
                    auto ar = [&](int64_t k, uint32_t c) { return k >= 0 && k < kArr ? a[k][c] : 0.0f; };
                    const float wv[4] = {7, 8, 9, 6};
                    for (uint32_t c = 0; c < 4; ++c) e[0][c] = cb(1 + i, c), e[1][c] = ar(1 + i, c);
                    if (i >= 0 && i < kArr) std::copy(wv, wv + 4, a[i]);
                    for (uint32_t c = 0; c < 4; ++c) {
                        e[2][c] = a[0][c] + ar(2 + i, c), e[3][c] = a[1][c], e[4][c] = a[2][c];
                        e[5][c] = cb(3 + i, c) * cb(1 + i, c) + ar(1 + i, c) + cb(i - 1, c);
                    }
                    const uint32_t first = fs ? 0 : 1;
                    for (uint32_t k = 0; k < 6; ++k)
                        for (uint32_t c = 0; c < 4; ++c) {
                            const size_t at = ((first + k) * 4 + c) * 4 + l;
                            const std::string what = name + ": output " + std::to_string(k) + "." + "xyzw"[c] + " at in.x = " + std::to_string(set[l]);
                            check(want.out[at] == f2u(e[k][c]), what + " (reference): " + std::to_string(u2f(want.out[at])));
                            check(got.out[at] == f2u(e[k][c]), what + ": " + std::to_string(u2f(got.out[at])));
                        }
                }
                if (g_fails != fails0 && g_verbose) dump(m, s);
            }
        }
    }
    // relative operands need their array to fill its group of overlapping arrays
    sh::Module m;
    m.stage = sh::Stage::kVertex;
    const uint32_t out = m.output(sh::Sem::kPosition);
    const uint32_t idx = m.temp(1), arr = m.temp(3);
    m.array(arr, 2), m.array(arr + 1, 2);
    m.emit(sh::Op::kMov, sh::rdst(idx), sh::msrc(m.imm_u(0, 0, 0, 0)));
    for (uint32_t k = 0; k < 3; ++k) m.emit(sh::Op::kMov, sh::rdst(arr + k), sh::msrc(m.imm_f(1, 2, 3, 4)));
    sh::Src r = sh::rsrc(arr);
    r.rel = idx, r.rel_comp = 0;
    m.emit(sh::Op::kMov, sh::odst(out), r);
    Shader s;
    const char* why = fb::viv::cg_compile(cs[2].lim, m, s);
    check(why && std::string(why).find("overlapping") != std::string::npos, "relative operand of overlapping arrays declined");
    // before HALTI2 an index has to come from F2I
    sh::Module p;
    p.stage = sh::Stage::kVertex;
    const uint32_t pout = p.output(sh::Sem::kPosition);
    p.cbuf(0, 2);
    const uint32_t pidx = p.temp(1);
    p.emit(sh::Op::kMov, sh::rdst(pidx), sh::msrc(p.imm_u(1, 0, 0, 0)));
    sh::Src c = sh::csrc(0, 0);
    c.rel = pidx, c.rel_comp = 0;
    p.emit(sh::Op::kMov, sh::odst(pout), c);
    for (uint32_t k = 0; k < 2; ++k) {
        why = fb::viv::cg_compile(cs[k].lim, p, s);
        check(why && std::string(why).find("HALTI2") != std::string::npos, std::string(cs[k].name) + ": integer index from an immediate declined");
    }
    why = fb::viv::cg_compile(cs[2].lim, p, s);
    check(!why, "HALTI2: integer index from an immediate compiles");
}

// Exact results the emulations have to get right on every core: zeros keep the sign of round, ceil and trunc
// (IEEE), and an RCP per component whose relative source reads the array element it writes
void exact_cases() {
    for (const Core& core : cores()) {
        sh::Module m;
        m.stage = sh::Stage::kVertex;
        const uint32_t in = m.input(sh::Sem::kGeneric, 0), pos = m.output(sh::Sem::kPosition);
        const uint32_t o0 = m.output(sh::Sem::kGeneric, 0), o1 = m.output(sh::Sem::kGeneric, 1), o2 = m.output(sh::Sem::kGeneric, 2);
        m.emit(sh::Op::kMov, sh::odst(pos), sh::isrc(in));
        m.emit(sh::Op::kRound, sh::odst(o0), sh::isrc(in));
        m.emit(sh::Op::kCeil, sh::odst(o1, 0x3), sh::isrc(in));
        m.emit(sh::Op::kTrunc, sh::odst(o1, 0xc), sh::isrc(in));
        const uint32_t idx = m.temp(1), arr = m.temp(2);
        m.array(arr, 2);
        m.emit(sh::Op::kMov, sh::rdst(arr), sh::msrc(m.imm_f(2, 4, 0.5f, 8)));
        m.emit(sh::Op::kMov, sh::rdst(arr + 1), sh::msrc(m.imm_f(16, 32, 64, 128)));
        m.emit(sh::Op::kF2I, sh::rdst(idx, 0x1), sh::msrc(m.imm_f(0, 0, 0, 0)));
        sh::Src r = sh::rsrc(arr, sh::swz(1, 0, 3, 2));
        r.rel = idx, r.rel_comp = 0;
        m.emit(sh::Op::kRcp, sh::rdst(arr, 0x3), r);
        m.emit(sh::Op::kMov, sh::odst(o2), sh::rsrc(arr));
        Shader s;
        const std::string name = std::string(core.name) + ": exact emulations";
        const char* why = fb::viv::cg_compile(core.lim, m, s);
        if (!check(!why, name + " compile")) continue;
        const float lanes[4][4] = {{-0.25f, -0.5f, -0.75f, -0.0f}, {0.25f, 0.5f, -1.5f, 2.5f}, {-2.5f, -0.4f, 0.0f, -0.9f}, {1.5f, -3.5f, 0.6f, -0.1f}};
        gcsim::Machine sim;
        sim.cfg = sim_config(core.lim);
        sim.uniforms.assign(size_t{s.uniforms} * 4, 0);
        for (uint32_t i = 0; i < s.imm.size(); ++i) sim.uniforms[s.imm_base * 4 + i] = s.imm[i];
        sim.reset();
        for (uint32_t l = 0; l < 4; ++l)
            for (uint32_t c = 0; c < 4; ++c) sim.reg(s.in_reg[0], c, l) = f2u(lanes[l][c]);
        if (!check(sim.run(s.code.data(), s.instructions(), 0xf), name + " runs")) continue;
        const float rcps[4] = {0.25f, 0.5f, 0.5f, 8};
        for (uint32_t l = 0; l < 4; ++l)
            for (uint32_t c = 0; c < 4; ++c) {
                const double x = lanes[l][c];
                const float want[3] = {static_cast<float>(std::nearbyint(x)), static_cast<float>(c < 2 ? std::ceil(x) : std::trunc(x)), rcps[c]};
                for (uint32_t k = 0; k < 3; ++k) {
                    const uint32_t got = sim.reg(s.out_reg[1 + k], c, l);
                    check(got == f2u(want[k]), name + ": output " + std::to_string(k) + " of " + std::to_string(x) + ": " + std::to_string(u2f(got)));
                }
            }
    }
}

// The IR's integer division: by 0 gives 0, idiv by -1 the wrapped negation, imod by -1 0, the C sign otherwise
uint32_t div_ref(sh::Op op, uint32_t x, uint32_t y) {
    const int32_t a = static_cast<int32_t>(x), b = static_cast<int32_t>(y);
    switch (op) {
    case sh::Op::kIDiv: return !b ? 0 : b == -1 ? 0u - x : static_cast<uint32_t>(a / b);
    case sh::Op::kIMod: return !b || b == -1 ? 0 : static_cast<uint32_t>(a % b);
    case sh::Op::kUDiv: return y ? x / y : 0;
    default: return y ? x % y : 0;
    }
}

// Integer division and modulo (HALTI2): every pair of edge values and random 32-bit pairs against C and the
// interpreter, also with RCP results up to 2^-12 too large or 2^-9 too small (the estimates may not overshoot)
void div_cases() {
    std::vector<uint32_t> edge = {0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 15, 16, 17, 31, 32, 33, 100, 255, 256, 1000, 0xffff, 0x10000,
                                  0x10001, 0x7fffff, 0x800000, 0x800001, 0xffffff, 0x1000000, 0x1000001, 0x55555555,
                                  0xaaaaaaaa, 0x12345678, 0x9abcdef0, 0xb2d05e00, 0x7ffffffe, 0x7fffffff, 0x80000000,
                                  0x80000001, 0xc0000000, 0xfffffff0, 0xfffffffe, 0xffffffff};
    for (uint32_t k : {2u, 3u, 7u, 10u, 1000u, 0x10000u}) edge.push_back(0u - k);
    std::mt19937 rng(77);
    std::vector<std::pair<uint32_t, uint32_t>> pairs;
    for (uint32_t x : edge)
        for (uint32_t y : edge) pairs.push_back({x, y});
    for (uint32_t i = 0; i < 6000; ++i) {
        const uint32_t x = static_cast<uint32_t>(rng()), y = static_cast<uint32_t>(rng());
        const uint32_t kind = i % 4;
        // full width, small divisors, both of random lengths, quotients near a power of two
        if (kind == 0) pairs.push_back({x, y});
        else if (kind == 1) pairs.push_back({x, (y % 2000) - 1000});
        else if (kind == 2) pairs.push_back({x >> (rng() % 32), y >> (rng() % 32)});
        else pairs.push_back({(y >> (rng() % 24)) << (rng() % 8) | (x & 1), y >> (rng() % 24)});
    }
    const std::vector<Core> cs = cores();
    for (const Core& core : cs) {
        if (!core.lim.ints()) continue;
        for (const sh::Op op : {sh::Op::kIDiv, sh::Op::kUDiv, sh::Op::kIMod, sh::Op::kUMod}) {
            sh::Module m;
            m.stage = sh::Stage::kVertex;
            const uint32_t i0 = m.input(sh::Sem::kGeneric, 0), i1 = m.input(sh::Sem::kGeneric, 1);
            const uint32_t pos = m.output(sh::Sem::kPosition), out = m.output(sh::Sem::kGeneric, 0);
            m.emit(sh::Op::kMov, sh::odst(pos), sh::isrc(i0));
            m.emit(op, sh::odst(out), sh::isrc(i0), sh::isrc(i1));
            Shader s;
            const std::string name = std::string(core.name) + ": integer division op " + std::to_string(static_cast<uint32_t>(op));
            const char* why = fb::viv::cg_compile(core.lim, m, s);
            if (!check(!why, name + " compiles" + (why ? std::string(": ") + why : ""))) continue;
            ip::Program* prog = ip::create(m);
            ip::Machine mach;
            mach.bind(prog);
            uint32_t bad = 0, bad_ref = 0;
            for (const double err : {0.0, 1.0 / 8192, -1.0 / 8192, 0.98 / 4096, -1.0 / 512}) {
                gcsim::Machine sim;
                sim.cfg = sim_config(core.lim);
                sim.cfg.rcp_error = err;
                for (size_t at = 0; at < pairs.size(); at += 16) {
                    sim.uniforms.assign(size_t{s.uniforms} * 4, 0);
                    for (uint32_t i = 0; i < s.imm.size(); ++i) sim.uniforms[s.imm_base * 4 + i] = s.imm[i];
                    sim.reset();
                    for (uint32_t j = 0; j < 16; ++j) {
                        const auto& pr = pairs[(at + j) % pairs.size()];
                        sim.reg(s.in_reg[i0], j % 4, j / 4) = pr.first, sim.reg(s.in_reg[i1], j % 4, j / 4) = pr.second;
                        mach.in(i0)->v[j % 4][j / 4] = pr.first, mach.in(i1)->v[j % 4][j / 4] = pr.second;
                    }
                    if (!check(sim.run(s.code.data(), s.instructions(), 0xf), name + " runs")) break;
                    if (err == 0.0) mach.run(0xf, false);
                    for (uint32_t j = 0; j < 16; ++j) {
                        const auto& pr = pairs[(at + j) % pairs.size()];
                        const uint32_t want = div_ref(op, pr.first, pr.second), got = sim.reg(s.out_reg[out], j % 4, j / 4);
                        if (got != want && !bad++)
                            check(false, name + " of " + std::to_string(pr.first) + ", " + std::to_string(pr.second) + " (RCP error " +
                                             std::to_string(err) + "): " + std::to_string(got) + " want " + std::to_string(want));
                        if (err == 0.0 && mach.out(out)->v[j % 4][j / 4] != want && !bad_ref++)
                            check(false, name + ": the interpreter differs from C at " + std::to_string(pr.first) + ", " + std::to_string(pr.second));
                    }
                }
            }
            check(!bad, name + ": " + std::to_string(pairs.size() * 5) + " pairs, " + std::to_string(bad) + " wrong");
            ip::destroy(prog);
            if (op == sh::Op::kIDiv && &core == &cs[2]) std::printf("integer division: %zu pairs per op and RCP error, %u instructions for a vec4 idiv\n", pairs.size(), s.instructions());
        }
    }
}

// IMul whose destination is a swizzled source: the scalar unit's per-component products go through scratch
void imul_alias_case() {
    for (const Core& core : cores()) {
        if (!core.lim.ints()) continue;
        sh::Module m;
        m.stage = sh::Stage::kVertex;
        const uint32_t i0 = m.input(sh::Sem::kGeneric, 0), i1 = m.input(sh::Sem::kGeneric, 1);
        const uint32_t pos = m.output(sh::Sem::kPosition), out = m.output(sh::Sem::kGeneric, 0), t = m.temp(1);
        m.emit(sh::Op::kMov, sh::odst(pos), sh::isrc(i0));
        m.emit(sh::Op::kMov, sh::rdst(t), sh::isrc(i0));
        m.emit(sh::Op::kIMul, sh::rdst(t, 0x3), sh::rsrc(t, sh::swz(1, 0, 2, 3)), sh::isrc(i1));
        m.emit(sh::Op::kMov, sh::odst(out), sh::rsrc(t));
        Shader s;
        const std::string name = std::string(core.name) + ": imul into its swizzled source";
        if (!check(!fb::viv::cg_compile(core.lim, m, s), name + " compiles")) continue;
        gcsim::Machine sim;
        sim.cfg = sim_config(core.lim);
        sim.uniforms.assign(size_t{s.uniforms} * 4, 0);
        for (uint32_t i = 0; i < s.imm.size(); ++i) sim.uniforms[s.imm_base * 4 + i] = s.imm[i];
        sim.reset();
        for (uint32_t c = 0; c < 4; ++c)
            for (uint32_t l = 0; l < 4; ++l) sim.reg(s.in_reg[i0], c, l) = 3 + c + 10 * l, sim.reg(s.in_reg[i1], c, l) = 100 + c;
        if (!check(sim.run(s.code.data(), s.instructions(), 0xf), name + " runs")) continue;
        for (uint32_t l = 0; l < 4; ++l) {
            const uint32_t x = 3 + 10 * l, y = 4 + 10 * l;
            check(sim.reg(s.out_reg[out], 0, l) == y * 100 && sim.reg(s.out_reg[out], 1, l) == x * 101 &&
                      sim.reg(s.out_reg[out], 2, l) == 5 + 10 * l, name);
        }
    }
}

// Clip distances (CgOptions::clip): lanes where an enabled distance is below 0 are killed, distances the FS reads
// itself take no varying of their own
void clip_cases() {
    for (const Core& core : cores()) {
        for (bool reads : {false, true}) {
            sh::Module m;
            m.stage = sh::Stage::kFragment;
            const uint32_t in = m.input(sh::Sem::kTexCoord, 0), out = m.output(sh::Sem::kColor, 0);
            if (reads) m.emit(sh::Op::kAdd, sh::odst(out), sh::isrc(in), sh::isrc(m.input(sh::Sem::kClipDist, 1)));
            else m.emit(sh::Op::kMov, sh::odst(out), sh::isrc(in));
            fb::viv::CgOptions opt;
            opt.clip = 0x25; // distances 0, 2 and 5
            Shader s;
            const std::string name = std::string(core.name) + (reads ? ": clip distances read by the FS" : ": clip distances");
            const char* why = fb::viv::cg_compile(core.lim, m, s, opt);
            if (!check(!why, name + " compile")) continue;
            check(s.clip_extra == (reads ? 1u : 3u) && s.clip_reg[0] != Shader::kNoReg && s.clip_reg[1] != Shader::kNoReg && s.kills,
                  name + ": varyings and kills");
            if (reads) check(s.clip_reg[1] == s.in_reg[1], name + ": the FS input serves");
            gcsim::Machine sim;
            sim.cfg = sim_config(core.lim);
            sim.uniforms.assign(size_t{s.uniforms} * 4, 0);
            for (uint32_t i = 0; i < s.imm.size(); ++i) sim.uniforms[s.imm_base * 4 + i] = s.imm[i];
            sim.reset();
            // lane 0 inside, lane 1 out by distance 0, lane 2 by 5, lane 3 only by disabled ones (inside)
            const float d0[4] = {0.5f, -0.25f, 1, 2}, d2[4] = {0, 3, 4, 1}, d5[4] = {1, 1, -0.5f, 1};
            for (uint32_t l = 0; l < 4; ++l)
                for (uint32_t c = 0; c < 4; ++c) {
                    sim.reg(s.clip_reg[0], c, l) = f2u(c == 0 ? d0[l] : c == 2 ? d2[l] : -2.0f);
                    sim.reg(s.clip_reg[1], c, l) = f2u(c == 1 ? d5[l] : -3.0f);
                }
            const bool ran = sim.run(s.code.data(), s.instructions(), 0xf);
            check(ran && sim.killed == 0x6, name + ": killed lanes " + std::to_string(sim.killed));
        }
    }
}

// Texture instructions: the simulator's TexFn returns what reached the TE (coordinate, LOD in .w, opcode and unit),
// which must be what the IR asked for: TEXLD, TEXLDB / TEXLDL with bias or LOD in .w, TXP divided, 1D at t = 0.5,
// vertex shaders TEXLDL with LOD 0 from the vertex units
void texture_cases() {
    struct Case {
        sh::Op op;
        bool fs, one_d, sat;
        uint8_t mask;
    };
    const Case cs[] = {{sh::Op::kTex, true, false, false, 0xf}, {sh::Op::kTxb, true, false, false, 0xf},
                       {sh::Op::kTxl, true, false, false, 0x5}, {sh::Op::kTxp, true, false, false, 0xf},
                       {sh::Op::kTex, true, true, true, 0xf},   {sh::Op::kTxp, true, true, false, 0xb},
                       {sh::Op::kTex, false, false, false, 0xf}, {sh::Op::kTxl, false, true, false, 0xf}};
    for (const Core& core : cores()) {
        for (const Case& c : cs) {
            const uint8_t unit = static_cast<uint8_t>(c.fs ? 5 : 3);
            const sh::TexTarget tt = c.one_d ? sh::TexTarget::k1D : sh::TexTarget::k2D;
            sh::Module m;
            m.stage = c.fs ? sh::Stage::kFragment : sh::Stage::kVertex;
            const uint32_t in = m.input(c.fs ? sh::Sem::kTexCoord : sh::Sem::kGeneric, 0);
            const uint32_t in2 = m.input(c.fs ? sh::Sem::kTexCoord : sh::Sem::kGeneric, 1);
            const uint32_t out = m.output(c.fs ? sh::Sem::kColor : sh::Sem::kPosition, 0);
            m.temp(1);
            m.sampler(unit, tt);
            m.emit(sh::Op::kMov, sh::rdst(0), sh::msrc(m.imm_f(0.0f, 0.0f, 0.0f, 0.0f)));
            sh::Dst d = sh::rdst(0, c.mask);
            d.sat = c.sat;
            sh::Inst& t = m.emit(c.op, d, sh::isrc(in), sh::isrc(in2, sh::swz(2, 1, 0, 3)));
            t.unit = unit, t.target = tt;
            m.emit(sh::Op::kMov, sh::odst(out), sh::rsrc(0));
            Shader s;
            const std::string name = std::string(core.name) + ": texture op " + std::to_string(static_cast<uint32_t>(c.op)) +
                                     (c.fs ? " fs" : " vs") + (c.one_d ? " 1d" : "");
            const char* why = fb::viv::cg_compile(core.lim, m, s);
            if (!check(!why, name + " compiles" + (why ? std::string(": ") + why : std::string()))) continue;
            gcsim::Machine sim;
            sim.cfg = sim_config(core.lim);
            sim.uniforms.assign(size_t{s.uniforms} * 4, 0);
            for (uint32_t i = 0; i < s.imm.size(); ++i) sim.uniforms[s.imm_base * 4 + i] = s.imm[i];
            uint32_t seen_op = 0, seen_unit = ~0u;
            sim.tex = [&](const gcsim::TexReq& q, uint32_t o[4][gcsim::kLanes]) {
                seen_op = q.opcode, seen_unit = q.sampler;
                for (uint32_t c2 = 0; c2 < 4; ++c2)
                    for (uint32_t l = 0; l < gcsim::kLanes; ++l) o[c2][l] = q.src[0][c2][l];
            };
            sim.reset();
            for (uint32_t i = 0; i < 2; ++i)
                for (uint32_t k = 0; k < 4; ++k)
                    for (uint32_t ln = 0; ln < 4; ++ln) sim.reg(s.in_reg[i], k, ln) = f2u(lane_val(ln, i, k) + (k == 3 ? 3.0f : 0.0f));
            if (!check(sim.run(s.code.data(), s.instructions(), 0xf), name + " runs")) continue;
            const uint32_t want_op = !c.fs || c.op == sh::Op::kTxl ? 0x1b : c.op == sh::Op::kTxb ? 0x19 : 0x18;
            check(seen_op == want_op, name + ": opcode");
            check(seen_unit == unit + (c.fs ? 0u : core.lim.vs_sampler_base), name + ": TEX_ID");
            for (uint32_t ln = 0; ln < 4; ++ln) {
                float want[4];
                const float qw = c.op == sh::Op::kTxp ? lane_val(ln, 0, 3) + 3.0f : 1.0f;
                want[0] = lane_val(ln, 0, 0) / qw;
                want[1] = c.one_d ? 0.5f : lane_val(ln, 0, 1) / qw;
                want[2] = 0.0f;
                want[3] = c.op == sh::Op::kTxb || c.op == sh::Op::kTxl ? lane_val(ln, 1, 2) : 0.0f;
                for (uint32_t k = 0; k < 4; ++k) {
                    if (k == 2 || (want_op == 0x18 && k == 3)) continue; // not read by the TE
                    float w = c.mask >> k & 1 ? want[k] : 0.0f;
                    if (c.sat && (c.mask >> k & 1)) w = std::fmin(std::fmax(w, 0.0f), 1.0f);
                    const float got = u2f(sim.reg(s.out_reg[0], k, ln));
                    check(std::fabs(got - w) <= 1e-6f * std::fabs(w), name + ": lane " + std::to_string(ln) + " ." + "xyzw"[k]);
                }
            }
        }
    }
    // What the state TE cannot do is declined: cube map arrays, 3D and array textures before HALTI0
    for (const sh::TexTarget tt : {sh::TexTarget::kCubeArray, sh::TexTarget::k2DArray, sh::TexTarget::k3D}) {
        sh::Module a;
        a.stage = sh::Stage::kFragment;
        const uint32_t ai = a.input(sh::Sem::kTexCoord, 0), ao = a.output(sh::Sem::kColor, 0);
        a.sampler(0, tt);
        sh::Inst& at = a.emit(sh::Op::kTex, sh::odst(ao), sh::isrc(ai));
        at.unit = 0, at.target = tt;
        Shader as;
        const bool arr = tt == sh::TexTarget::kCubeArray;
        check(fb::viv::cg_compile(cores()[0].lim, a, as) != nullptr, "cube map arrays, 3D and arrays declined before HALTI0");
        check((fb::viv::cg_compile(cores()[1].lim, a, as) != nullptr) == arr, "3D and arrays from HALTI0, no cube map arrays");
    }
    // TXS: the driver uniform's base level size shifted by the LOD, at least 1, layers and the level count unshifted
    for (const Core& core : cores()) {
        if (!core.lim.ints()) continue;
        using TT = sh::TexTarget;
        for (const TT tt : {TT::k1D, TT::k2D, TT::k3D, TT::kCube, TT::k1DArray, TT::k2DArray, TT::kRect})
            for (int32_t lod = 0; lod < 7; ++lod) {
                sh::Module f;
                f.stage = sh::Stage::kFragment;
                const uint32_t o = f.output(sh::Sem::kColor, 0), t = f.temp(1);
                f.sampler(3, tt);
                sh::Inst& q = f.emit(sh::Op::kTxs, sh::rdst(t), sh::msrc(f.imm_u(static_cast<uint32_t>(lod), 0, 0, 0)));
                q.unit = 3, q.target = tt;
                f.emit(sh::Op::kMov, sh::odst(o), sh::rsrc(t));
                Shader fs;
                if (!check(!fb::viv::cg_compile(core.lim, f, fs), std::string(core.name) + ": TXS compiles")) continue;
                check(fs.drv.size() == 1 && fs.drv[0].kind == Shader::kDrvTexSize && fs.drv[0].unit == 3, "TXS driver uniform");
                gcsim::Machine sim;
                sim.cfg = sim_config(core.lim);
                sim.uniforms.assign(size_t{fs.uniforms} * 4, 0);
                const uint32_t size[4] = {37, 21, 9, 5};
                for (uint32_t c = 0; c < 4; ++c) sim.uniforms[size_t{fs.drv_base} * 4 + c] = size[c];
                for (uint32_t i = 0; i < fs.imm.size(); ++i) sim.uniforms[size_t{fs.imm_base} * 4 + i] = fs.imm[i];
                sim.reset();
                check(sim.run(fs.code.data(), fs.instructions(), 0xf), std::string(core.name) + ": TXS runs");
                const uint32_t mm = tt == TT::k1D || tt == TT::k1DArray ? 0x1 : tt == TT::k3D ? 0x7 : 0x3;
                for (uint32_t c = 0; c < 4; ++c) {
                    const uint32_t want = mm >> c & 1 ? std::max(size[c] >> lod, 1u) : size[c];
                    check(sim.reg(fs.out_reg[0], c, 0) == want, std::string(core.name) + ": TXS value " + std::to_string(c) + " lod " + std::to_string(lod));
                }
            }
    }
    // Vertex and instance id: F2I of the floats the FE fetched, from HALTI2 where the cores have integers
    for (const Core& core : cores()) {
        sh::Module v;
        v.stage = sh::Stage::kVertex;
        const uint32_t vid = v.input(sh::Sem::kVertexId), iid = v.input(sh::Sem::kInstanceId), pos = v.output(sh::Sem::kPosition);
        v.emit(sh::Op::kI2F, sh::odst(pos, 0x3), sh::isrc(vid, sh::swz(0, 0, 0, 0)));
        v.emit(sh::Op::kI2F, sh::odst(pos, 0xc), sh::isrc(iid, sh::swz(0, 0, 0, 0)));
        Shader vs;
        const char* why = fb::viv::cg_compile(core.lim, v, vs);
        if (!check(!why == core.lim.ints(), std::string(core.name) + ": vertex and instance id compile from HALTI2") || why) continue;
        check(vs.in_reg[0] != vs.in_reg[1] && vs.in_reg[1] != Shader::kNoReg, std::string(core.name) + ": instance id fetched");
        gcsim::Machine sim;
        sim.cfg = sim_config(core.lim);
        sim.uniforms.assign(size_t{vs.uniforms} * 4, 0);
        sim.reset();
        for (uint32_t ln = 0; ln < 4; ++ln) {
            sim.reg(vs.in_reg[0], 0, ln) = f2u(static_cast<float>(ln * 1000 + 7));
            sim.reg(vs.in_reg[1], 0, ln) = f2u(static_cast<float>(ln * 3 + 70000));
        }
        check(sim.run(vs.code.data(), vs.instructions(), 0xf), std::string(core.name) + ": vertex id runs");
        for (uint32_t ln = 0; ln < 4; ++ln) {
            check(u2f(sim.reg(vs.out_reg[0], 1, ln)) == static_cast<float>(ln * 1000 + 7), std::string(core.name) + ": vertex id value");
            check(u2f(sim.reg(vs.out_reg[0], 3, ln)) == static_cast<float>(ln * 3 + 70000), std::string(core.name) + ": instance id value");
        }
    }
    // The front face as a boolean: ~0 with integers, else 1.0; internal register 0 is 1.0 on clockwise faces
    for (const Core& core : cores())
        for (uint32_t ccw = 0; ccw < 2; ++ccw) {
            sh::Module f;
            f.stage = sh::Stage::kFragment;
            const uint32_t ff = f.input(sh::Sem::kFrontFace), o = f.output(sh::Sem::kColor, 0);
            f.emit(sh::Op::kMov, sh::odst(o), sh::isrc(ff, sh::swz(0, 0, 0, 0)));
            Shader fs;
            fb::viv::CgOptions opt;
            opt.front_ccw = ccw;
            if (!check(!fb::viv::cg_compile(core.lim, f, fs, opt), std::string(core.name) + ": front face compiles")) continue;
            gcsim::Machine sim;
            sim.cfg = sim_config(core.lim);
            sim.uniforms.assign(size_t{fs.uniforms} * 4, 0);
            sim.reset();
            for (uint32_t ln = 0; ln < 4; ++ln) sim.internal[0][ln] = f2u(ln & 1 ? 1.0f : 0.0f);
            check(sim.run(fs.code.data(), fs.instructions(), 0xf), std::string(core.name) + ": front face runs");
            const uint32_t yes = core.lim.ints() ? 0xffffffffu : f2u(1.0f);
            for (uint32_t ln = 0; ln < 4; ++ln)
                check(sim.reg(fs.out_reg[0], 0, ln) == (((ln & 1) != ccw) ? yes : 0u), std::string(core.name) + ": front face value");
        }
    // Mirror-clamp folds the coordinate: implicit LODs become TEXLDD from the unfolded derivatives, a bias is declined
    for (const Core& core : cores())
        for (const sh::Op op : {sh::Op::kTex, sh::Op::kTxb}) {
            sh::Module f;
            f.stage = sh::Stage::kFragment;
            const uint32_t c = f.input(sh::Sem::kGeneric, 0), o = f.output(sh::Sem::kColor, 0);
            f.sampler(0, sh::TexTarget::k2D);
            sh::Inst& in = f.emit(op, sh::odst(o), sh::isrc(c), sh::isrc(c, sh::swz(3, 3, 3, 3)));
            in.unit = 0, in.target = sh::TexTarget::k2D;
            Shader fs;
            fb::viv::CgOptions opt;
            opt.tex[0] = fb::viv::kTexMirror << 1;
            const char* why = fb::viv::cg_compile(core.lim, f, fs, opt);
            if (!check(!why == (op == sh::Op::kTex), std::string(core.name) + ": mirror-clamp with a bias declined") || why) continue;
            bool grad = false;
            for (uint32_t i = 0; i < fs.instructions(); ++i) grad |= (fs.code[4 * i] & 0x3fu) == 0x1au;
            check(grad, std::string(core.name) + ": mirror-clamp samples with TEXLDD");
        }
}

} // namespace

// LdG: LOAD from the storage buffer's address uniform plus the byte offset, the dwords the mask takes at +4 per
// component, masks with holes through a scratch register; declined before HALTI2 and for stores
void load_cases() {
    constexpr uint32_t kBase = 0x10000;
    std::vector<uint32_t> buf(64);
    for (uint32_t i = 0; i < buf.size(); ++i) buf[i] = 0x01000000u * (i + 1) + i * 0x1357u;
    const uint8_t masks[] = {0x1, 0x3, 0x7, 0xf, 0x4, 0xa, 0xc};
    for (const Core& core : cores()) {
        for (const bool fs : {false, true}) {
            sh::Module m;
            m.stage = fs ? sh::Stage::kFragment : sh::Stage::kVertex;
            m.sbuf(2, false);
            const uint32_t t = m.temp(1);
            for (uint32_t k = 0; k < sizeof(masks); ++k) {
                const uint32_t o = m.output(fs ? sh::Sem::kColor : sh::Sem::kGeneric, static_cast<uint8_t>(fs ? 0 : k));
                if (fs && k) break;
                // the byte offset in a temp, or an immediate
                const uint32_t off = 4 * (3 * k + 1);
                sh::Src a = sh::msrc(m.imm_u(off, 0, 0, 0));
                if (k & 1) m.emit(sh::Op::kMov, sh::rdst(t, 0x2), sh::msrc(m.imm_u(0, off, 0, 0))), a = sh::rsrc(t, sh::swz_rep(1));
                m.emit(sh::Op::kMov, sh::odst(o), sh::msrc(m.imm_u(7, 7, 7, 7)));
                sh::Inst& ld = m.emit(sh::Op::kLdG, sh::odst(o, masks[k]), a);
                ld.unit = 2;
            }
            if (!fs) m.emit(sh::Op::kMov, sh::odst(m.output(sh::Sem::kPosition)), sh::msrc(m.imm_f(0.0f, 0.0f, 0.0f, 1.0f)));
            const std::string name = std::string(core.name) + (fs ? ": fs" : ": vs") + " storage buffer loads";
            Shader s;
            const char* why = fb::viv::cg_compile(core.lim, m, s);
            if (!core.lim.ints()) {
                check(why != nullptr, name + " declined before HALTI2");
                continue;
            }
            if (!check(!why, name + " compile" + (why ? std::string(": ") + why : std::string()))) continue;
            check(s.drv.size() == 1 && s.drv[0].kind == Shader::kDrvSbufAddr && s.drv[0].unit == 2, name + ": address uniform");
            gcsim::Machine sim;
            sim.cfg = sim_config(core.lim);
            sim.uniforms.assign(size_t{s.uniforms} * 4, 0);
            sim.uniforms[size_t{s.drv_base} * 4] = kBase;
            for (uint32_t i = 0; i < s.imm.size(); ++i) sim.uniforms[size_t{s.imm_base} * 4 + i] = s.imm[i];
            sim.mem = [&](uint32_t addr, uint32_t& v) {
                if (addr < kBase || addr - kBase >= buf.size() * 4) return false;
                v = buf[(addr - kBase) / 4];
                return true;
            };
            sim.reset();
            if (!check(sim.run(s.code.data(), s.instructions(), 0xf), name + " runs" + (sim.errors.empty() ? "" : ": " + sim.errors[0])))
                continue;
            for (uint32_t k = 0; k < (fs ? 1u : sizeof(masks)); ++k)
                for (uint32_t c = 0; c < 4; ++c)
                    for (uint32_t ln = 0; ln < 4; ++ln) {
                        const uint32_t want = masks[k] >> c & 1 ? buf[3 * k + 1 + c] : 7;
                        check(sim.reg(s.out_reg[k], c, ln) == want, name + ": output " + std::to_string(k) + " ." + "xyzw"[c]);
                    }
        }
    }
}

// StG and AtomG (HALTI2): STORE of the mask's dwords at the address uniform plus the offset, holes included; atomics
// on one dword from all lanes in lane order, their old values to any one component; SKPHP in fragment shaders
void store_cases() {
    constexpr uint32_t kBase = 0x20000;
    static constexpr sh::AtomOp kAtoms[] = {sh::AtomOp::kAdd, sh::AtomOp::kIMin, sh::AtomOp::kIMax, sh::AtomOp::kUMin,
                                            sh::AtomOp::kUMax, sh::AtomOp::kAnd, sh::AtomOp::kOr, sh::AtomOp::kXor,
                                            sh::AtomOp::kXchg, sh::AtomOp::kCmpXchg};
    constexpr uint32_t kAtomAt = 64, kNa = sizeof kAtoms / sizeof kAtoms[0];
    const uint32_t start[kNa] = {5, 0xfffffff0u, 0xfffffff0u, 0x80000000u, 7, 0xff0fu, 0x10u, 0x3cu, 9, 201};
    for (const Core& core : cores()) {
        for (const bool fs : {false, true}) {
            sh::Module m;
            m.stage = fs ? sh::Stage::kFragment : sh::Stage::kVertex;
            m.sbuf(1, true);
            const uint32_t i0 = m.input(fs ? sh::Sem::kTexCoord : sh::Sem::kGeneric, 0), t = m.temp(1);
            uint32_t o[3];
            for (uint32_t k = 0; k < 3; ++k) o[k] = m.output(fs ? sh::Sem::kColor : sh::Sem::kGeneric, static_cast<uint8_t>(k));
            if (fs && core.lim.rts < 3) continue;
            if (!fs) m.emit(sh::Op::kMov, sh::odst(m.output(sh::Sem::kPosition)), sh::msrc(m.imm_f(0.0f, 0.0f, 0.0f, 1.0f)));
            // i0 = (16 l, 100 + l, 200 + l, 300 + l): dwords 4l.. get yzwx, 16 + 4l.. y and w of the mask .y_w
            sh::Dst sd;
            m.emit(sh::Op::kStG, sd, sh::isrc(i0), sh::isrc(i0, sh::swz(1, 2, 3, 0))).unit = 1;
            m.emit(sh::Op::kIAdd, sh::rdst(t, 0x1), sh::isrc(i0), sh::msrc(m.imm_u(64, 0, 0, 0)));
            sd.mask = 0xa;
            m.emit(sh::Op::kStG, sd, sh::rsrc(t), sh::isrc(i0)).unit = 1;
            for (uint32_t k = 0; k < 3; ++k) m.emit(sh::Op::kMov, sh::odst(o[k]), sh::msrc(m.imm_u(7, 7, 7, 7)));
            for (uint32_t k = 0; k < kNa; ++k) {
                // xor's old value unused: no destination
                sh::Inst& a = m.emit(sh::Op::kAtomG, k == 7 ? sh::Dst{} : sh::odst(o[k / 4], static_cast<uint8_t>(1u << k % 4)),
                                     sh::msrc(m.imm_u(4 * (kAtomAt + k), 0, 0, 0)), sh::isrc(i0, sh::swz(1, 2, 3, 0)), sh::isrc(i0, sh::swz(2, 3, 0, 1)));
                a.unit = 1, a.atom = kAtoms[k];
            }
            const std::string name = std::string(core.name) + (fs ? ": fs" : ": vs") + " storage buffer stores and atomics";
            Shader s;
            const char* why = fb::viv::cg_compile(core.lim, m, s);
            if (!core.lim.ints()) {
                check(why != nullptr, name + " declined before HALTI2");
                continue;
            }
            if (!check(!why, name + " compile" + (why ? std::string(": ") + why : std::string()))) continue;
            uint32_t skphp = 0, mem_ops = 0;
            for (uint32_t i = 0; i < s.instructions(); ++i) {
                const uint32_t* w = &s.code[4 * i];
                const uint32_t op = (w[0] & 63) | (w[2] >> 16 & 1) << 6;
                if (op != 0x33 && (op < 0x65 || op > 0x6c)) continue;
                ++mem_ops, skphp += w[1] >> 7 & 1;
            }
            check(mem_ops == 2 + kNa && skphp == (fs ? mem_ops : 0), name + ": SKPHP only in fragment shaders");
            std::vector<uint32_t> buf(kAtomAt + kNa), want(buf.size());
            for (uint32_t i = 0; i < buf.size(); ++i) buf[i] = want[i] = 0xdead0000u + i;
            for (uint32_t k = 0; k < kNa; ++k) buf[kAtomAt + k] = want[kAtomAt + k] = start[k];
            gcsim::Machine sim;
            sim.cfg = sim_config(core.lim);
            sim.uniforms.assign(size_t{s.uniforms} * 4, 0);
            sim.uniforms[size_t{s.drv_base} * 4] = kBase;
            for (uint32_t i = 0; i < s.imm.size(); ++i) sim.uniforms[size_t{s.imm_base} * 4 + i] = s.imm[i];
            sim.mem = [&](uint32_t addr, uint32_t& v) {
                if (addr < kBase || addr - kBase >= buf.size() * 4) return false;
                v = buf[(addr - kBase) / 4];
                return true;
            };
            sim.store = [&](uint32_t addr, uint32_t v) {
                if (addr < kBase || addr - kBase >= buf.size() * 4) return false;
                buf[(addr - kBase) / 4] = v;
                return true;
            };
            sim.reset();
            for (uint32_t l = 0; l < 4; ++l)
                for (uint32_t c = 0; c < 4; ++c) sim.reg(s.in_reg[i0], c, l) = c ? 100 * c + l : 16 * l;
            const bool ran = sim.run(s.code.data(), s.instructions(), 0xf);
            if (!check(ran, name + " runs" + (sim.errors.empty() ? "" : ": " + sim.errors[0])))
                continue;
            uint32_t old[kNa][4];
            for (uint32_t l = 0; l < 4; ++l) {
                want[4 * l] = 100 + l, want[4 * l + 1] = 200 + l, want[4 * l + 2] = 300 + l, want[4 * l + 3] = 16 * l;
                want[16 + 4 * l + 1] = 100 + l, want[16 + 4 * l + 3] = 300 + l;
            }
            // the atomics run after both stores, lane by lane
            for (uint32_t l = 0; l < 4; ++l)
                for (uint32_t k = 0; k < kNa; ++k) {
                    uint32_t& w = want[kAtomAt + k];
                    const uint32_t v = 100 + l, c = 200 + l;
                    old[k][l] = w;
                    switch (kAtoms[k]) {
                    case sh::AtomOp::kAdd: w += v; break;
                    case sh::AtomOp::kIMin: w = static_cast<int32_t>(v) < static_cast<int32_t>(w) ? v : w; break;
                    case sh::AtomOp::kIMax: w = static_cast<int32_t>(v) > static_cast<int32_t>(w) ? v : w; break;
                    case sh::AtomOp::kUMin: w = v < w ? v : w; break;
                    case sh::AtomOp::kUMax: w = v > w ? v : w; break;
                    case sh::AtomOp::kAnd: w &= v; break;
                    case sh::AtomOp::kOr: w |= v; break;
                    case sh::AtomOp::kXor: w ^= v; break;
                    case sh::AtomOp::kXchg: w = v; break;
                    default: w = w == c ? v : w; break;
                    }
                }
            for (uint32_t i = 0; i < buf.size(); ++i)
                check(buf[i] == want[i], name + ": dword " + std::to_string(i) + " " + std::to_string(buf[i]) + " want " + std::to_string(want[i]));
            for (uint32_t k = 0; k < 12; ++k)
                for (uint32_t l = 0; l < 4; ++l)
                    check(sim.reg(s.out_reg[o[k / 4]], k % 4, l) == (k < kNa && k != 7 ? old[k][l] : 7u),
                          name + ": old value of atomic " + std::to_string(k) + " lane " + std::to_string(l));
        }
    }
}

int main(int argc, char** argv) {
    uint32_t count = 400;
    for (int i = 1; i < argc; ++i) {
        if (argv[i][0] == '-' && argv[i][1] == 'v') g_verbose = true;
        else count = static_cast<uint32_t>(std::atoi(argv[i]));
    }
    encodings();
    fixed_cases();
    rel_cases();
    clip_cases();
    exact_cases();
    div_cases();
    imul_alias_case();
    texture_cases();
    load_cases();
    store_cases();
    uint32_t seed = 1;
    Stats total;
    for (const Core& core : cores()) {
        Stats st;
        random_modules(core, count, seed++, st);
        std::printf("%-48s %u modules, %u compiled, %u declined, %u instructions, mutants caught %u/%u\n", core.name,
                    st.modules, st.compiled, st.declined, st.instructions, st.caught, st.mutants);
        total.mutants += st.mutants, total.caught += st.caught;
    }
    // A mutant that changes nothing (a dead bit, an unread lane) slips through; most must not
    check(total.caught * 10 >= total.mutants * 8, "mutation check: at least 80% of the flipped bits caught");
    std::printf("vivante-gc cg: %u checks, %u failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
