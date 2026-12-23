// Host test: random EU programs on virtual registers, plain against optimized, scheduled and spilled versions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-xe/eu/cg_int.h"
#include "drivers/intel-xe/eu/msg.h"
#include "eusim.h"

#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

using namespace fb::xe::eu;
using namespace fb::xe::eu::cg;

namespace {

struct Gen1 {
    std::mt19937 rng;
    uint32_t simd, wr;
    Vec<VInst> code;
    Vec<VReg> regs;
    std::vector<uint32_t> ints, floats; // initialized up front, written anywhere
    std::vector<uint32_t> tn;           // integers written once by NoMask instructions
    std::vector<uint32_t> ti, tf;       // written once, visible to the end of their block
    uint32_t depth = 0, loops = 0;
    static constexpr uint32_t kPay = 14; // thread payload ends here: g2..7 integers, g8..13 floats

    uint32_t r(uint32_t n) { return rng() % n; }
    bool one_in(uint32_t n) { return !r(n); }
    uint32_t reg(uint32_t grfs, RegKind k) {
        regs.push(VReg{uint8_t(grfs), k});
        return uint32_t(regs.size() - 1);
    }
    Reg whole(Type t, uint32_t nr = 0) { return grf(nr, t); }
    VInst& emit(Op op, uint32_t vd, Type t) {
        VInst v;
        v.i.op = op, v.i.exec = uint8_t(simd), v.i.dst = whole(t), v.vd = vd;
        code.push(v);
        return code.back();
    }
    uint32_t int_value() {
        switch (r(8)) {
        case 0: return 0;
        case 1: return 1u << r(32);
        case 2: return (2u << r(31)) - 1;
        case 3: return ~0u;
        case 4: return r(32);
        default: return rng();
        }
    }
    uint32_t pick(bool f) {
        const auto &a = f ? floats : ints, &t = f ? tf : ti;
        if (!t.empty() && !one_in(3)) return t[t.size() - 1 - r(uint32_t(t.size() < 4 ? t.size() : 4))];
        return a[r(uint32_t(a.size()))];
    }
    // src s of the last instruction
    void src(uint32_t s, bool f, bool imm_ok, bool mods) {
        VInst& v = code.back();
        const Type t = f ? Type::kF : one_in(2) ? Type::kD : Type::kUD;
        Reg& x = v.i.src[s];
        if (imm_ok && one_in(3)) {
            if (f) x = imm_f(float(int(r(64)) - 32) / 8.0f);
            else x = imm_ud(int_value()), x.type = t;
            return;
        }
        if (one_in(6)) { // thread payload, whole or one component
            const uint32_t nr = (f ? 8 : 2) + r(3) * wr;
            x = one_in(2) ? whole(t, nr) : scalar(grf(nr, t, r(8) * 4));
        } else {
            v.vs[s] = pick(f), x = whole(t);
        }
        if (mods && f && one_in(4)) x.neg = true;
        if (mods && f && one_in(5)) x.abs = true;
    }
    uint32_t dest(bool f, bool& fresh) {
        fresh = one_in(2);
        if (fresh) return reg(wr, RegKind::kValue);
        auto& a = f ? floats : ints;
        return a[r(uint32_t(a.size()))];
    }
    void done(uint32_t x, bool f, bool fresh) {
        if (fresh) (f ? tf : ti).push_back(x);
    }
    void cmp(uint8_t flag = 0) {
        const bool f = one_in(3), again = !f && one_in(2);
        const uint32_t d = one_in(2) ? kNoV : one_in(2) ? ints[r(uint32_t(ints.size()))] : reg(wr, RegKind::kValue);
        VInst& v = emit(Op::kCmp, d, f ? Type::kF : Type::kD);
        if (d == kNoV) v.i.dst = null_reg(Type::kD);
        v.i.flag = flag;
        static const uint8_t cm[] = {kCmZ, kCmNz, kCmG, kCmGe, kCmL, kCmLe};
        v.i.cmod = cm[r(again ? 2 : 6)];
        src(0, f, false, true), src(1, f, true, true);
        VInst& w = code.back();
        if (again) w.vs[0] = pick(false), w.i.src[0] = whole(Type::kD), w.vs[1] = kNoV, w.i.src[1] = imm_d(0);
        w.i.src[1].type = w.i.src[0].type;
        if (d != kNoV && regs.size() && d == regs.size() - 1) ti.push_back(d);
    }
    void alu(bool pred) {
        const bool f = one_in(2);
        bool fresh;
        const uint32_t d = dest(f, fresh);
        if (pred && one_in(2)) {
            VInst& v = emit(Op::kSel, d, f ? Type::kF : Type::kUD);
            v.i.pred = kPredNormal, v.i.pred_inv = one_in(2);
            src(0, f, false, f && one_in(3)), src(1, f, true, false);
        } else if (f) {
            static const Op ops[] = {Op::kMov, Op::kMov, Op::kMov, Op::kAdd, Op::kMul, Op::kMad, Op::kSel, Op::kFrc, Op::kRndd, Op::kMov};
            const Op op = ops[r(10)];
            VInst& v = emit(op, d, Type::kF);
            if (op == Op::kSel) v.i.cmod = one_in(2) ? kCmGe : kCmL;
            if (op != Op::kSel) v.i.sat = one_in(8);
            const bool two = op == Op::kAdd || op == Op::kMul || op == Op::kSel;
            src(0, true, op == Op::kMov || op == Op::kMad, true);
            if (two || op == Op::kMad) src(1, true, true, true);
            if (op == Op::kMad) src(2, true, true, true);
        } else if (one_in(8)) { // conversion or raw copy of a float
            emit(Op::kMov, d, Type::kD);
            src(0, true, false, true);
        } else {
            static const Op ops[] = {Op::kMov, Op::kMov, Op::kMov, Op::kAdd, Op::kAnd, Op::kAnd, Op::kOr, Op::kXor, Op::kNot,
                                     Op::kShl, Op::kShr, Op::kAsr, Op::kAdd, Op::kMov};
            const Op op = ops[r(14)];
            emit(op, d, one_in(2) ? Type::kD : Type::kUD);
            const bool two = op != Op::kMov && op != Op::kNot;
            src(0, false, op == Op::kMov, false);
            if (two) src(1, false, true, false);
            if (op == Op::kShl || op == Op::kShr || op == Op::kAsr) code.back().i.src[1].imm &= 31;
            if (op == Op::kAsr) code.back().i.src[0].type = code.back().i.dst.type = Type::kD;
            if (op == Op::kShr) code.back().i.src[0].type = code.back().i.dst.type = Type::kUD;
        }
        VInst& v = code.back();
        if (pred && !v.i.pred && !fresh) v.i.pred = kPredNormal, v.i.pred_inv = one_in(2);
        if (!fresh && simd == 16 && v.i.op != Op::kSel && !v.i.pred && !v.i.nomask && one_in(6)) { // one half
            const uint32_t h = r(2);
            v.i.exec = 8, v.i.group = uint8_t(8 * h), v.partial = true, v.i.dst.nr = uint8_t(h);
            for (Reg& s : v.i.src)
                if (s.is_grf() && s.hstride) s.nr = uint8_t(s.nr + h);
        }
        done(d, f, fresh);
    }
    // Sequences the combining rules look for, with other instructions between
    void pattern() {
        const uint32_t a = pick(false), b = pick(false), t = reg(wr, RegKind::kValue), u = reg(wr, RegKind::kValue);
        const uint32_t d = reg(wr, RegKind::kValue);
        auto bin = [&](Op op, uint32_t to, uint32_t x, uint32_t k, Type ty) {
            VInst& v = emit(op, to, ty);
            v.vs[0] = x, v.i.src[0] = whole(ty), v.i.src[1] = imm_ud(k);
        };
        auto noise = [&] {
            for (uint32_t n = r(3); n--;) {
                if (one_in(2)) alu(false);
                else { // write a register the pair may read
                    VInst& v = emit(Op::kMov, ints[r(uint32_t(ints.size()))], Type::kUD);
                    v.i.src[0] = imm_ud(int_value());
                }
            }
        };
        const uint32_t k = int_value(), s = 1 + r(31);
        if (one_in(4)) { // selections on one register, which may change between its tests
            const uint32_t x = ints[r(uint32_t(ints.size()))];
            for (uint32_t n = 0; n < 2 + r(2); ++n) {
                VInst& c = emit(Op::kCmp, kNoV, Type::kD);
                c.i.dst = null_reg(Type::kD), c.vs[0] = x, c.i.src[0] = whole(Type::kD), c.i.src[1] = imm_d(0);
                c.i.cmod = one_in(2) ? kCmZ : kCmNz;
                for (uint32_t u = 1 + r(2); u--;) {
                    VInst& v = emit(Op::kSel, reg(wr, RegKind::kValue), Type::kUD);
                    v.i.pred = kPredNormal, v.i.pred_inv = one_in(2), v.vs[0] = a, v.vs[1] = one_in(3) ? x : b;
                    v.i.src[0] = v.i.src[1] = whole(Type::kUD);
                    ti.push_back(v.vd);
                }
                if (one_in(2)) emit(Op::kMov, x, Type::kUD).i.src[0] = imm_ud(r(2));
            }
            return;
        }
        switch (r(3)) {
        case 0:
            bin(Op::kShr, t, a, s, Type::kUD), noise();
            bin(Op::kAnd, d, t, (2u << r(31)) - 1, Type::kUD);
            break;
        case 1:
            bin(Op::kShl, t, a, s, Type::kUD), noise();
            bin(Op::kAsr, d, t, r(32), Type::kD);
            break;
        default:
            bin(Op::kAnd, t, a, k, Type::kUD), noise();
            bin(Op::kAnd, u, b, one_in(4) ? k : ~k, Type::kUD), noise();
            VInst& v = emit(Op::kOr, d, Type::kUD);
            v.vs[0] = t, v.vs[1] = u, v.i.src[0] = v.i.src[1] = whole(Type::kUD);
            if (one_in(2)) ti.push_back(t);
        }
        ti.push_back(d);
    }
    void nomask() {
        const uint32_t d = reg(wr, RegKind::kValue);
        VInst& v = emit(one_in(2) ? Op::kMov : Op::kAdd, d, Type::kUD);
        v.i.nomask = true;
        if (!tn.empty() && !one_in(3)) v.vs[0] = tn[r(uint32_t(tn.size()))], v.i.src[0] = whole(Type::kUD);
        else if (v.i.op == Op::kMov && one_in(2)) v.i.src[0] = imm_ud(int_value());
        else v.i.src[0] = one_in(2) ? whole(Type::kUD, 2 + r(3) * wr) : scalar(grf(2 + r(6), Type::kUD, r(8) * 4));
        if (v.i.op == Op::kAdd) v.i.src[1] = imm_ud(int_value());
        tn.push_back(d), ti.push_back(d);
    }
    // A 16 channel value through two 8 channel messages
    void split_sample() {
        const uint32_t n = 1 + r(4);
        uint32_t d[4];
        bool fresh[4];
        for (uint32_t k = 0; k < n; ++k) {
            d[k] = dest(true, fresh[k]);
            for (uint32_t j = 0; j < k; ++j)
                if (d[j] == d[k]) d[k] = reg(wr, RegKind::kValue), fresh[k] = true;
        }
        const uint32_t x = pick(true), y = pick(true);
        for (uint32_t h = 0; h < 2; ++h) {
            const uint32_t p = reg(2, RegKind::kPayload), q = reg(n, RegKind::kResponse);
            auto half = [&](VInst& v) { v.i.exec = 8, v.i.group = uint8_t(8 * h); };
            for (uint32_t k = 0; k < 2; ++k) {
                VInst& v = emit(Op::kMov, p, Type::kF);
                half(v), v.i.dst.nr = uint8_t(k), v.vs[0] = k ? y : x, v.i.src[0] = whole(Type::kF, h);
            }
            VInst& v = emit(Op::kSend, q, Type::kUD);
            half(v), v.vs[0] = p, v.i.src[0] = whole(Type::kUD), v.i.src[1] = null_reg(Type::kUD);
            SamplerMsg s;
            s.bti = 11, s.sampler = 1, s.simd = 8;
            if (!set_msg(v.i, sampler(s), 2, 0, n, false)) std::abort();
            for (uint32_t k = 0; k < n; ++k) {
                VInst& m = emit(Op::kMov, d[k], Type::kF);
                half(m), m.partial = true, m.i.dst.nr = uint8_t(h), m.vs[0] = q, m.i.src[0] = whole(Type::kF, k);
            }
        }
        for (uint32_t k = 0; k < n; ++k) done(d[k], true, fresh[k]);
    }
    // One of eight scratch dwords per channel group, so that accesses often meet
    void memory() {
        const bool write = one_in(2);
        const uint32_t p = reg(1 + (write ? 2 : 1) * wr, RegKind::kPayload), a = reg(wr, RegKind::kValue);
        VInst& m = emit(Op::kAnd, a, Type::kUD);
        m.vs[0] = pick(false), m.i.src[0] = whole(Type::kUD), m.i.src[1] = imm_ud(7 * 4);
        VInst& h = emit(Op::kMov, p, Type::kUD);
        h.i.exec = 8, h.i.nomask = true, h.i.src[0] = whole(Type::kUD);
        VInst& o = emit(Op::kMov, p, Type::kUD);
        o.i.dst.nr = 1, o.vs[0] = a, o.i.src[0] = whole(Type::kUD);
        if (write) emit(Op::kMov, p, Type::kUD), code.back().i.dst.nr = uint8_t(1 + wr), src(0, false, true, false);
        const uint32_t q = write ? kNoV : reg(wr, RegKind::kResponse);
        VInst& v = emit(Op::kSend, q, Type::kUD);
        if (write) v.i.dst = null_reg(Type::kUD);
        v.vs[0] = p, v.i.src[0] = whole(Type::kUD), v.i.src[1] = null_reg(Type::kUD);
        if (!set_msg(v.i, hdc_byte_scattered(write, kBtiStateless, 32, simd), 1 + (write ? 2 : 1) * wr, 0, write ? 0 : wr, true)) std::abort();
        if (write) return;
        bool fresh;
        const uint32_t d = dest(false, fresh);
        VInst& r = emit(Op::kMov, d, Type::kUD);
        r.vs[0] = q, r.i.src[0] = whole(Type::kUD);
        done(d, false, fresh);
    }
    void sample() {
        if (simd == 16 && one_in(3)) return split_sample();
        const uint32_t p = reg(2 * wr, RegKind::kPayload), n = 1 + r(4);
        for (uint32_t k = 0; k < 2; ++k) {
            emit(Op::kMov, p, Type::kF);
            code.back().i.dst.nr = uint8_t(k * wr);
            src(0, true, true, one_in(3));
        }
        const uint32_t q = reg(n * wr, RegKind::kResponse);
        VInst& v = emit(Op::kSend, q, Type::kUD);
        v.vs[0] = p, v.i.src[0] = whole(Type::kUD), v.i.src[1] = null_reg(Type::kUD);
        SamplerMsg s;
        s.bti = 11, s.sampler = 1, s.simd = uint8_t(simd);
        if (!set_msg(v.i, sampler(s), 2 * wr, 0, n * wr, false)) std::abort();
        for (uint32_t k = 0; k < n; ++k) {
            bool fresh;
            const uint32_t d = dest(true, fresh);
            VInst& m = emit(Op::kMov, d, Type::kF);
            m.vs[0] = q, m.i.src[0] = whole(Type::kF, k * wr);
            if (one_in(5)) m.i.src[0].neg = true;
            done(d, true, fresh);
        }
    }
    void block(uint32_t n) {
        const size_t ki = ti.size(), kf = tf.size(), kn = tn.size();
        while (n--) {
            const uint32_t k = r(21);
            if (k < 8) alu(false);
            else if (k < 9) nomask();
            else if (k < 11) pattern();
            else if (k < 15) {
                cmp();
                for (uint32_t u = 1 + r(3); u--;) {
                    if (one_in(3)) alu(false);
                    alu(true);
                }
            } else if (k < 16) sample();
            else if (k < 17) memory(), memory();
            else if (depth < 3 && k < 19) {
                cmp();
                if (one_in(3)) alu(one_in(2));
                VInst v;
                v.i.op = Op::kIf, v.i.exec = uint8_t(simd), v.i.pred = kPredNormal, v.i.pred_inv = one_in(2);
                code.push(v);
                ++depth, block(1 + r(5));
                v.i.pred = kPredNone, v.i.pred_inv = false;
                if (one_in(2)) v.i.op = Op::kElse, code.push(v), block(1 + r(5));
                v.i.op = Op::kEndif, code.push(v), --depth;
            } else if (depth < 3 && loops < 3) {
                const uint32_t c = reg(wr, RegKind::kValue);
                ++loops;
                VInst& z = emit(Op::kMov, c, Type::kD);
                z.i.src[0] = imm_d(0);
                VInst v;
                v.i.op = Op::kDo, v.i.exec = uint8_t(simd);
                code.push(v);
                ++depth, block(1 + r(4));
                VInst& a = emit(Op::kAdd, c, Type::kD);
                a.vs[0] = c, a.i.src[0] = whole(Type::kD), a.i.src[1] = imm_d(1);
                VInst& t = emit(Op::kCmp, kNoV, Type::kD);
                t.i.dst = null_reg(Type::kD), t.vs[0] = c, t.i.src[0] = whole(Type::kD), t.i.cmod = kCmGe;
                if (one_in(2)) t.i.src[1] = imm_d(int(1 + r(3)));
                else t.i.src[1] = scalar(grf(2 + r(6), Type::kD, r(8) * 4)), t.i.cmod = kCmNz, t.i.src[1] = imm_d(int(0)); // first pass ends it
                v.i.op = Op::kBreak, v.i.pred = kPredNormal;
                code.push(v);
                block(r(3));
                v.i.op = Op::kWhile, v.i.pred = kPredNone;
                code.push(v), --depth;
            }
        }
        ti.resize(ki), tf.resize(kf), tn.resize(kn);
    }
    Gen1 copy() const {
        Gen1 n;
        n.simd = simd, n.wr = wr;
        n.code.append(code.data(), code.size()), n.regs.append(regs.data(), regs.size());
        return n;
    }
    void run(uint32_t n) {
        regs.clear(), code.clear();
        for (uint32_t k = 0; k < 8; ++k) {
            const bool f = k >= 4;
            const uint32_t x = reg(wr, RegKind::kValue);
            (f ? floats : ints).push_back(x);
            VInst& v = emit(Op::kMov, x, f ? Type::kF : Type::kUD);
            if (one_in(2)) v.i.src[0] = f ? imm_f(1.5f) : imm_ud(int_value());
            else v.i.src[0] = whole(v.i.dst.type, (f ? 8 : 2) + r(3) * wr);
        }
        block(n);
        for (uint32_t t = 0; t < 2; ++t) {
            const uint32_t p = reg(4 * wr, t ? RegKind::kLastPayload : RegKind::kPayload);
            for (uint32_t k = 0; k < 4; ++k) {
                VInst& v = emit(Op::kMov, p, t ? Type::kF : Type::kUD);
                v.vs[0] = (t ? floats : ints)[k], v.i.src[0] = whole(v.i.dst.type), v.i.dst.nr = uint8_t(k * wr);
            }
            RtMsg m;
            m.bti = m.index = uint8_t(t), m.simd = uint8_t(simd), m.last = t;
            VInst& v = emit(Op::kSendc, kNoV, Type::kUD);
            v.i.dst = null_reg(Type::kUD), v.vs[0] = p, v.i.src[0] = whole(Type::kUD), v.i.src[1] = null_reg(Type::kUD);
            if (!set_msg(v.i, rt_write(m), 4 * wr, 0, 0, false)) std::abort();
            v.i.eot = t;
        }
    }
};

constexpr uint32_t kMemory = 64; // scratch bytes the programs use

struct Result {
    uint32_t rt[2][16][4] = {};
    std::string error;
    uint32_t insts = 0;
    bool scheduled = false;
};

// effort as in compile_width(): -1 leaves the program alone
bool build(const Gen1& g, int effort, uint32_t grfs, std::vector<Inst>& out, std::string& err, uint32_t& scratch) {
    Vec<VInst> code;
    Vec<VReg> regs;
    code.append(g.code.data(), g.code.size()), regs.append(g.regs.data(), g.regs.size());
    const uint32_t hi = Gen1::kPay + grfs < kGrfs ? Gen1::kPay + grfs : kGrfs;
    uint32_t spilled = 0;
    const char* e = nullptr;
    if (effort >= 0) e = optimize(code, regs, Gen1::kPay, g.simd, effort > 0, gfx12());
    if (!e) e = lower_constants(code, regs);
    if (!e && effort == 2) e = schedule(code, regs, Gen1::kPay, hi * 3 / 4, gfx12());
    if (!e) e = allocate(code, regs, Gen1::kPay, hi, effort <= 0, scratch, spilled, gfx12());
    if (e) {
        err = e;
        return false;
    }
    for (const VInst& v : code) out.push_back(v.i);
    return true;
}

Result simulate(const Gen1& g, const std::vector<Inst>& p, uint32_t seed, uint32_t mask, uint32_t scratch) {
    eusim::Machine m;
    std::mt19937 rng(seed);
    m.simd = g.simd, m.dispatch = mask;
    for (uint32_t w = 2 * 8; w < 128 * 8; ++w) { // registers beyond the payload start undefined
        uint32_t v = rng();
        if (w >= 8 * 8 && w < Gen1::kPay * 8) v = eusim::U(float(int(v % 4096) - 2048) / 16.0f);
        if (w < 8 * 8 && rng() % 3 == 0) v = rng() % 5 - 2;
        m.set(w / 8, w % 8, v);
    }
    eusim::Scratch mem;
    m.scratch_space(mem, scratch + 64, 1, 0);
    m.set(0, 3, m.reg(0, 3) & 15);
    for (uint32_t k = 0; k < kMemory; k += 4) m.scratch_wr(0, k, rng());
    m.tex = [](const eusim::TexMsg& t, uint32_t o[4][16]) {
        for (uint32_t c = 0; c < 4; ++c)
            for (uint32_t l = 0; l < t.simd; ++l) {
                const float x = eusim::F(t.param[0][l]), y = eusim::F(t.param[1][l]), v = x * float(c + 1) + y;
                o[c][l] = eusim::U(std::isnan(v) ? 0.0f : v);
            }
    };
    m.run(p);
    if (std::getenv("OPT_FLAG")) std::printf("flag %04x steps %u\n", m.flag[0], m.steps);
    Result r;
    r.error = m.error;
    for (uint32_t t = 0; t < 2; ++t)
        for (uint32_t l = 0; l < g.simd; ++l)
            for (uint32_t c = 0; c < 4; ++c) r.rt[t][l][c] = m.rt[t][l][c];
    return r;
}

void show(const char* n, const std::vector<Inst>& q) {
    std::printf("--- %s\n", n);
    auto pr = [](const Reg& r) {
        static const char* const ty[] = {"ub", "b", "uw", "w", "ud", "d", "hf", "f"};
        const char* t = unsigned(r.type) < 8 ? ty[unsigned(r.type)] : "?";
        if (r.is_imm()) std::printf(" #%llx:%s", (unsigned long long)r.imm, t);
        else if (r.is_grf()) std::printf(" %s%sg%u.%u<%u>:%s", r.neg ? "-" : "", r.abs ? "|" : "", r.nr, r.subnr, r.vstride, t);
        else std::printf(" -");
    };
    for (const Inst& i : q) {
        std::printf("%s%s(%u+%u)%s cm%u%s%s", i.pred ? i.pred_inv ? "(-f) " : "(+f) " : "", op_name(i.op), i.exec, i.group,
                    i.nomask ? "!" : "", i.cmod, i.sat ? ".sat" : "", i.flag ? " f1" : "");
        if (is_send(i.op)) std::printf(" mlen %u rlen %u", i.mlen(), i.rlen());
        pr(i.dst);
        for (const Reg& r : i.src) pr(r);
        std::printf("\n");
    }
}

// Why a version of the program gives other results than the program itself; empty when it does not
std::string differs(const Gen1& g, int effort, uint32_t grfs, uint32_t s, bool& skipped, bool dump = false) {
    std::vector<Inst> ref, p;
    std::string err;
    uint32_t sc = kMemory, sc2 = kMemory;
    skipped = false;
    if (!build(g, -1, 200, ref, err, sc)) return "reference does not build: " + err;
    if (!build(g, effort, grfs, p, err, sc2)) {
        if ((skipped = err == kPressure && effort)) return "";
        return "does not build: " + err;
    }
    if (dump) show("reference", ref), show("result", p);
    for (uint32_t run = 0; run < 3; ++run) {
        const uint32_t full = (1u << g.simd) - 1, mask = run ? (s * 2654435761u >> (run * 5)) & full : full;
        const Result a = simulate(g, ref, s + run, mask ? mask : 1, sc), b = simulate(g, p, s + run, mask ? mask : 1, sc2);
        if (!a.error.empty()) return "reference: " + a.error;
        if (!b.error.empty()) return b.error;
        for (uint32_t t = 0; t < 2; ++t)
            for (uint32_t l = 0; l < g.simd; ++l)
                for (uint32_t c = 0; c < 4; ++c) {
                    const uint32_t x = a.rt[t][l][c], y = b.rt[t][l][c];
                    if (x != y && !(t && std::isnan(eusim::F(x)) && std::isnan(eusim::F(y))))
                        return "run " + std::to_string(run) + " rt" + std::to_string(t) + " lane " + std::to_string(l) + " c" + std::to_string(c) + ": " + std::to_string(x) + " / " + std::to_string(y) +
                               " lanes " + std::to_string(mask);
                }
    }
    return "";
}

// Deletes instructions while the result still differs
void shrink(Gen1& g, int effort, uint32_t grfs, uint32_t s) {
    bool skipped;
    auto without = [](const Gen1& a, size_t k, size_t k2, size_t k3) {
        Gen1 n = a.copy();
        n.code.clear();
        for (size_t j = 0; j < a.code.size(); ++j)
            if (j != k && j != k2 && j != k3) n.code.push(a.code[j]);
        return n;
    };
    for (bool more = true; more;) {
        more = false;
        for (size_t k = 8; k < g.code.size(); ++k) { // the first eight initialize
            const Op op = g.code[k].i.op;
            size_t k2 = k, k3 = k;
            if (g.code[k].i.eot || op == Op::kEndif || op == Op::kWhile || op == Op::kElse) continue;
            if (op == Op::kIf || op == Op::kDo) {
                int d = 0;
                for (size_t j = k; j < g.code.size(); ++j) {
                    const Op q = g.code[j].i.op;
                    if (q == Op::kElse && d == 1 && op == Op::kIf) k3 = j;
                    if (q == Op::kBreak && d == 1) k3 = j;
                    if (q == Op::kIf || q == Op::kDo) ++d;
                    if ((q == Op::kEndif || q == Op::kWhile) && !--d) {
                        k2 = j;
                        break;
                    }
                }
            } else if (op == Op::kBreak) continue;
            Gen1 n = without(g, k, k2, k3);
            const std::string w = differs(n, effort, grfs, s, skipped);
            if (w.empty() || w.find("budget") != std::string::npos || w.find("build") != std::string::npos) continue;
            g.code = static_cast<Vec<VInst>&&>(n.code), more = true, --k;
        }
    }
}

// The second half of 16 channels reads the registers of the first again: the result must not take their place
bool repeated_rows() {
    Vec<VInst> code;
    Vec<VReg> regs;
    regs.push(VReg{2, RegKind::kValue}), regs.push(VReg{2, RegKind::kValue});
    for (uint32_t k = 0; k < 3; ++k) {
        VInst v;
        v.i.op = k == 1 ? Op::kAdd : Op::kMov, v.i.exec = 16, v.i.dst = grf(0, Type::kUD), v.vd = k < 2 ? k : kNoV;
        if (k == 2) v.i.dst = grf(2, Type::kUD);
        v.i.src[0] = k == 1 ? region(grf(0, Type::kUD), 0, 8, 1) : grf(k ? 0 : 4, Type::kUD), v.vs[0] = k ? k - 1 : kNoV;
        if (k == 1) v.i.src[1] = imm_ud(1);
        code.push(v);
    }
    uint32_t scratch = 0, spilled = 0;
    if (allocate(code, regs, Gen1::kPay, Gen1::kPay + 4, false, scratch, spilled, gfx12())) return false;
    const uint32_t to = code[1].i.dst.nr, from = code[1].i.src[0].nr;
    return from >= to + 2 || to >= from + 2;
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t programs = argc > 1 ? uint32_t(atoi(argv[1])) : 6000, from = argc > 2 ? uint32_t(atoi(argv[2])) : 1;
    uint32_t checks = 0, bad = 0, tight = 0;
    size_t before = 0, after = 0;
    ++checks;
    if (!repeated_rows()) ++bad, std::printf("FAIL the result over a source that both halves read\n");
    for (uint32_t s = from; s < from + programs; ++s) {
        Gen1 g;
        g.rng.seed(s), g.simd = s & 1 ? 8 : 16, g.wr = g.simd / 8;
        g.run(2 + s % 24);
        {
            std::vector<Inst> p;
            std::string err;
            uint32_t sc = kMemory;
            if (build(g, -1, 200, p, err, sc)) before += p.size();
            p.clear(), sc = kMemory;
            if (build(g, 2, 200, p, err, sc)) after += p.size();
        }
        struct { int effort; uint32_t grfs; const char* name; } const how[] = {
            {1, 200, "optimized"}, {2, 200, "scheduled"}, {2, 24, "scheduled tight"}, {0, 200, "in order"}, {0, 14, "spilled"}};
        for (const auto& h : how) {
            bool skipped;
            const std::string why = differs(g, h.effort, h.grfs, s, skipped);
            tight += skipped, checks += !skipped;
            if (why.empty()) continue;
            if (++bad < 10) std::printf("FAIL %u %s simd%u: %s\n", s, h.name, g.simd, why.c_str());
            if (std::getenv("OPT_DUMP")) {
                shrink(g, h.effort, h.grfs, s);
                differs(g, h.effort, h.grfs, s, skipped, true);
                return 1;
            }
        }
    }
    std::printf("optimizer test: %u checks, %u failures, %u programs (%zu -> %zu instructions, %u too tight)\n", checks, bad, programs,
                before, after, tight);
    return bad != 0;
}
