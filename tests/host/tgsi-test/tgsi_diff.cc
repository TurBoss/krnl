// Host test: random IR modules, IR interpreter vs. Mesa tgsi_exec running the emitted TGSI
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/shader/interp.h"
#include "core/shader/tgsi.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace gpu::shader;

extern "C" {
void* tr_create(const char* text, int fs);
void tr_set_input(void* p, unsigned idx, unsigned lane, const uint32_t v[4]);
void tr_set_const(void* p, unsigned buf, const void* data, unsigned size);
unsigned tr_run(void* p);
void tr_get_output(void* p, unsigned idx, unsigned lane, uint32_t v[4]);
void tr_destroy(void* p);
int tr_check(const char* text);
}

namespace {

struct Rng {
    uint64_t s;
    uint32_t next() {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        return static_cast<uint32_t>(s >> 11);
    }
    uint32_t below(uint32_t n) { return next() % n; }
};

uint32_t fb(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
float bf(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

// Register plan: temps 0-3 float, 4-7 int, 8-15 float array (relative access), 16-19 loop counters / flags.
constexpr uint32_t kF0 = 0, kI0 = 4, kArr = 8, kCtl = 16, kTemps = 20;
constexpr uint32_t kInF = 2, kInI = 2; // inputs 0-1 float, 2-3 int

struct Gen {
    Rng r;
    Module m;
    bool approx[kTemps] = {}; // register may hold a value with backend-dependent rounding
    uint32_t imm_f, imm_i, imm_pos, imm_sh;
    int depth = 0, loops = 0;

    uint8_t rnd_swz() { return swz(r.below(4), r.below(4), r.below(4), r.below(4)); }
    uint8_t rnd_mask() { return static_cast<uint8_t>(1 + r.below(15)); }

    Src fsrc(bool exact_only, bool& apx) {
        Src s;
        const uint32_t k = r.below(10);
        if (k < 5) {
            uint32_t t = kF0 + r.below(4);
            if (r.below(4) == 0) t = kArr + r.below(8);
            if (exact_only && approx[t]) return msrc(imm_f, rnd_swz());
            s = rsrc(t, rnd_swz());
            apx |= approx[t];
        } else if (k < 7) {
            s = isrc(r.below(kInF), rnd_swz());
        } else if (k < 8) {
            s = csrc(1, r.below(8), rnd_swz());
            if (r.below(3) == 0) s.index = 0, s.rel = kI0 + 3, s.rel_comp = static_cast<uint8_t>(r.below(4)); // TGSI clamps out of range
        } else {
            s = msrc(imm_f, rnd_swz());
        }
        if (r.below(4) == 0) s.neg = true;
        if (r.below(6) == 0) s.abs = true;
        return s;
    }
    Src isrc_(bool) {
        Src s;
        const uint32_t k = r.below(8);
        if (k < 5) s = rsrc(kI0 + r.below(4), rnd_swz());
        else if (k < 7) s = isrc(kInF + r.below(kInI), rnd_swz());
        else s = msrc(imm_i, rnd_swz());
        if (r.below(8) == 0) s.neg = true; // ignored by integer ops
        return s;
    }
    Dst fdst(bool full_apx, bool sat) {
        uint32_t t = kF0 + r.below(4);
        Dst d = rdst(t, rnd_mask());
        if (r.below(5) == 0) {
            t = kArr;
            d = rdst(kArr, rnd_mask());
            d.rel = kI0 + 3, d.rel_comp = static_cast<uint8_t>(r.below(4));
            for (uint32_t k = kArr; k < kArr + 8; ++k) approx[k] |= full_apx;
        } else {
            approx[t] = d.mask == kMaskAll && depth == 0 ? full_apx : approx[t] || full_apx;
        }
        d.sat = sat;
        return d;
    }
    Dst idst() { return rdst(kI0 + r.below(3), rnd_mask()); } // kI0 + 3 holds the array index

    void keep_index() { m.emit(Op::kAnd, rdst(kI0 + 3), rsrc(kI0 + 3), msrc(imm_sh, swz_rep(3))); }

    void arith() {
        static constexpr Op kF1[] = {Op::kMov, Op::kRcp, Op::kRsq, Op::kSqrt, Op::kExp2, Op::kLog2, Op::kSin, Op::kCos,
                                     Op::kFloor, Op::kCeil, Op::kFract, Op::kTrunc, Op::kSign};
        static constexpr Op kF2[] = {Op::kAdd, Op::kMul, Op::kMin, Op::kMax, Op::kDp2, Op::kDp3, Op::kDp4, Op::kPow, Op::kDiv,
                                     Op::kSlt, Op::kSle, Op::kSeq, Op::kSne, Op::kSge, Op::kSgt};
        static constexpr Op kI2[] = {Op::kIAdd, Op::kISub, Op::kIMul, Op::kIMin, Op::kIMax, Op::kUMin, Op::kUMax, Op::kUDiv, Op::kUMod,
                                     Op::kShl, Op::kIShr, Op::kUShr, Op::kAnd, Op::kOr, Op::kXor, Op::kILt, Op::kIGe, Op::kIEq,
                                     Op::kINe, Op::kULt, Op::kUGe};
        static constexpr Op kI1[] = {Op::kINeg, Op::kIAbs, Op::kNot, Op::kMov};
        const uint32_t cls = r.below(10);
        bool apx = false;
        if (cls < 3) {
            const Op o = kF1[r.below(sizeof kF1 / sizeof kF1[0])];
            const bool disc = o == Op::kFloor || o == Op::kCeil || o == Op::kFract || o == Op::kTrunc || o == Op::kSign;
            const bool inexact = o != Op::kMov && !disc;
            Src a = fsrc(disc, apx);
            if (o == Op::kRsq || o == Op::kSqrt || o == Op::kLog2) a.abs = true, a.neg = false; // defined domain only
            if (o == Op::kSin || o == Op::kCos) a = isrc(r.below(kInF), rnd_swz());          // bounded arguments
            m.emit(o, fdst(apx || inexact, r.below(6) == 0), a);
        } else if (cls < 5) {
            const Op o = kF2[r.below(sizeof kF2 / sizeof kF2[0])];
            const bool cmp = o >= Op::kSlt && o <= Op::kSgt;
            const bool inexact = o == Op::kDp2 || o == Op::kDp3 || o == Op::kDp4 || o == Op::kPow || o == Op::kDiv;
            Src a = fsrc(cmp, apx), b = fsrc(cmp, apx);
            if (o == Op::kPow) a.abs = true, a.neg = false;
            if (cmp) m.emit(o, idst(), a, b);
            else m.emit(o, fdst(apx || inexact, r.below(6) == 0), a, b);
        } else if (cls < 6) {
            const Src a = fsrc(false, apx), b = fsrc(false, apx), c = fsrc(false, apx);
            m.emit(r.below(2) ? Op::kMad : Op::kSel, fdst(true, false), r.below(2) ? a : isrc_(false), b, c);
        } else if (cls < 9) {
            const Op o = kI2[r.below(sizeof kI2 / sizeof kI2[0])];
            Src b = isrc_(false);
            if (o == Op::kUDiv || o == Op::kUMod) b = r.below(2) ? b : msrc(imm_pos, rnd_swz());
            m.emit(o, idst(), isrc_(false), b);
        } else {
            const uint32_t k = r.below(5);
            if (k < 3) {
                m.emit(kI1[r.below(4)], idst(), isrc_(false));
            } else if (k == 3) {
                m.emit(r.below(2) ? Op::kI2F : Op::kU2F, fdst(false, false), isrc_(false));
            } else {
                // signed division only by positive immediates (INT_MIN / -1 traps in tgsi_exec)
                m.emit(r.below(2) ? Op::kIDiv : Op::kIMod, idst(), isrc_(false), msrc(imm_pos, rnd_swz()));
            }
        }
        if (r.below(4) == 0) keep_index();
    }

    void block(int n) {
        for (int i = 0; i < n; ++i) {
            const uint32_t k = r.below(20);
            if (k < 2 && depth < 3) {
                ++depth;
                m.emit(Op::kIf, {}, isrc_(false));
                block(1 + r.below(4));
                if (r.below(2)) m.emit(Op::kElse), block(1 + r.below(4));
                m.emit(Op::kEndIf);
                --depth;
            } else if (k == 2 && loops < 2 && depth < 3) {
                const uint32_t ctr = kCtl + 2 * loops, flag = ctr + 1;
                ++loops, ++depth;
                m.emit(Op::kMov, rdst(ctr, 1), msrc(imm_i, swz_rep(0)));
                m.emit(Op::kMov, rdst(ctr, 1), msrc(imm_sh, swz_rep(0))); // 0
                // Values made inexact in the body reach its start again: regenerate with them approximate until stable
                const Rng r0 = r;
                const uint32_t pc = m.code.size();
                const int loops0 = loops;
                for (bool again = true; again;) {
                    bool entry[kTemps];
                    for (uint32_t t = 0; t < kTemps; ++t) entry[t] = approx[t];
                    r = r0, loops = loops0;
                    if (!m.code.resize(pc)) return;
                    m.emit(Op::kLoop);
                    m.emit(Op::kIAdd, rdst(ctr, 1), rsrc(ctr, swz_rep(0)), msrc(imm_sh, swz_rep(1))); // +1
                    m.emit(Op::kIGe, rdst(flag, 1), rsrc(ctr, swz_rep(0)), msrc(imm_sh, swz_rep(2)));  // >= 5
                    m.emit(Op::kIf, {}, rsrc(flag, swz_rep(0)));
                    m.emit(Op::kBreak);
                    m.emit(Op::kEndIf);
                    block(1 + r.below(5));
                    if (r.below(2)) {
                        m.emit(Op::kIf, {}, isrc_(false));
                        m.emit(r.below(2) ? Op::kBreak : Op::kCont);
                        m.emit(Op::kEndIf);
                    }
                    block(r.below(3));
                    again = false;
                    for (uint32_t t = 0; t < kTemps; ++t) again |= approx[t] && !entry[t];
                }
                m.emit(Op::kEndLoop);
                --loops, --depth;
            } else if (k == 3 && depth > 0) {
                m.emit(r.below(3) ? Op::kKill : Op::kRet, {}, Src{});
                if (m.code.back().op == Op::kKill && r.below(2)) m.code.back().src[0] = isrc_(false);
            } else if (k == 4) {
                // output read-back (outputs are shadowed in TGSI)
                bool apx = false;
                m.emit(Op::kAdd, fdst(true, false), Src{File::kOutput, rnd_swz(), false, false, 0, 0, r.below(4), kNoRel},
                       fsrc(false, apx));
            } else {
                arith();
            }
        }
    }

    void build(Stage st) {
        m.stage = st;
        for (uint32_t i = 0; i < kInF + kInI; ++i) m.input(Sem::kGeneric, static_cast<uint8_t>(i));
        for (uint32_t i = 0; i < 16; ++i) m.output(st == Stage::kFragment ? Sem::kColor : Sem::kGeneric, static_cast<uint8_t>(i));
        m.temps = kTemps;
        m.array(kArr, 8);
        m.cbuf(1, 8);
        float f[4];
        uint32_t u[4];
        for (int c = 0; c < 4; ++c) f[c] = (static_cast<int>(r.below(161)) - 80) / 8.0f, u[c] = r.below(201) - 100;
        imm_f = m.imm_f(f[0], f[1], f[2], f[3]);
        imm_i = m.imm_u(u[0], u[1], u[2], u[3]);
        imm_pos = m.imm_u(1 + r.below(9), 1 + r.below(30), 3, 7);
        imm_sh = m.imm_u(0, 1, 5, 7);
        for (uint32_t t = 0; t < kTemps; ++t) m.emit(Op::kMov, rdst(t), t >= kI0 && t < kArr ? msrc(imm_i) : msrc(imm_f));
        m.emit(Op::kMov, rdst(kI0 + 3), msrc(imm_sh, swz(0, 1, 2, 3)));
        block(10 + r.below(30));
        for (uint32_t i = 0; i < 16; ++i) m.emit(Op::kMov, odst(i), rsrc(i < 8 ? i : kArr + (i - 8)));
        // Shift counts: the IR masks them with 31; make sure large counts occur.
        if (st == Stage::kVertex)
            for (Inst& in : m.code)
                if (in.op == Op::kKill) in.op = Op::kNop, in.src[0] = Src{};
    }
};

bool close(uint32_t a, uint32_t b, bool flt, bool apx) {
    if (a == b) return true;
    if (!flt) return false;
    const float x = bf(a), y = bf(b);
    if (std::isnan(x) && std::isnan(y)) return true;
    if (!apx) return x == y; // -0 / +0
    if (std::isinf(x) || std::isinf(y)) return false;
    return fabs(x - y) <= 1e-3 * (1.0 + fabs(x) + fabs(y));
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t iters = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 2000;
    const int only = argc > 2 ? atoi(argv[2]) : -1; // dump one iteration
    uint32_t fails = 0, runs = 0, cmp = 0, skipped = 0;
    for (uint32_t it = 0; it < iters; ++it) {
        if (only >= 0 && it != static_cast<uint32_t>(only)) continue;
        Gen g{{0x1234567ull + it * 0x9e3779b97f4a7c15ull}};
        const Stage st = it & 1 ? Stage::kVertex : Stage::kFragment;
        g.build(st);
        if (only >= 0) {
            static char d[1 << 20];
            dump(g.m, d, sizeof d);
            printf("%s\n", d);
        }
        const char* err = nullptr;
        if (!validate(g.m, &err)) {
            printf("generator produced invalid IR (%s) at iteration %u\n", err, it);
            ++fails;
            continue;
        }
        gpu::Vec<char> t;
        TgsiOptions o;
        o.indirect_temp_writes = it & 2; // both paths: native (syntax only) and lowered (executed)
        if (!emit_tgsi(g.m, o, t, &err) || !tr_check(t.data())) {
            printf("FAIL iteration %u: TGSI %s\n%s\n", it, err ? err : "rejected by Mesa", t.data());
            ++fails;
            continue;
        }
        if (o.indirect_temp_writes) {
            o.indirect_temp_writes = false;
            if (!emit_tgsi(g.m, o, t, &err)) continue;
        }
        interp::Program* p = interp::create(g.m);
        interp::Machine mc;
        void* tr = tr_create(t.data(), st == Stage::kFragment);
        if (only >= 0) printf("%s\n", t.data());
        if (!p || !mc.bind(p) || !tr) {
            printf("FAIL iteration %u: setup\n", it);
            ++fails;
            continue;
        }
        float cb[32];
        for (int i = 0; i < 32; ++i) cb[i] = (static_cast<int>(g.r.below(161)) - 80) / 4.0f;
        mc.set_cbuf(1, reinterpret_cast<const uint8_t*>(cb), sizeof cb);
        tr_set_const(tr, 1, cb, sizeof cb);
        for (uint32_t l = 0; l < 4; ++l)
            for (uint32_t i = 0; i < kInF + kInI; ++i) {
                uint32_t v[4];
                for (int c = 0; c < 4; ++c)
                    v[c] = i < kInF ? fb((static_cast<int>(g.r.below(161)) - 80) / 8.0f) : g.r.below(2) ? g.r.below(64) : g.r.next();
                for (int c = 0; c < 4; ++c) mc.in(i)->v[c][l] = v[c];
                tr_set_input(tr, i, l, v);
            }
        const uint32_t done = mc.run(interp::kAllLanes, st == Stage::kFragment);
        const uint32_t tdone = tr_run(tr);
        ++runs;
        bool bad = false;
        if (st == Stage::kFragment && done != tdone) {
            printf("FAIL iteration %u: kill mask ir %x tgsi %x\n", it, done, tdone);
            bad = true;
        }
        for (uint32_t i = 0; i < 16 && !bad; ++i) {
            const uint32_t reg = i < 8 ? i : kArr + (i - 8);
            const bool flt = reg < kI0 || reg >= kArr;
            for (uint32_t l = 0; l < 4; ++l) {
                if (!(done & tdone & (1u << l))) continue;
                uint32_t v[4];
                tr_get_output(tr, i, l, v);
                for (int c = 0; c < 4; ++c) {
                    ++cmp;
                    if (!close(mc.out(i)->v[c][l], v[c], flt, g.approx[reg])) {
                        printf("FAIL iteration %u: out %u.%c lane %u ir 0x%08x (%g) tgsi 0x%08x (%g)\n", it, i, "xyzw"[c], l,
                               mc.out(i)->v[c][l], bf(mc.out(i)->v[c][l]), v[c], bf(v[c]));
                        bad = true;
                        break;
                    }
                }
                if (bad) break;
            }
        }
        if (bad) {
            ++fails;
            if (fails <= 3) printf("%s\n", t.data());
        }
        if (!done) ++skipped;
        interp::destroy(p);
        tr_destroy(tr);
    }
    printf("%u modules, %u executed, %u values compared, %u all-lanes-terminated, %u failures\n", iters, runs, cmp, skipped, fails);
    return fails != 0;
}
