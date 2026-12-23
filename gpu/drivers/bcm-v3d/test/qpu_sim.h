// Host QPU simulator for compiler tests: 16 lanes, decoded words, hazard checks after Mesa's rules
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/bcm-v3d/qpu.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

// Independent of the compiler: runs QPU words and checks what Mesa's qpu_validate.c and qpu_schedule.c
// demand, with conservative latencies (SFU 2, ldvary destination and C 2). Semantics no source documents
// (flags beyond those Mesa's comparisons use, TMU, TLB, VPM data paths) are modelled as the tests need.
namespace v3dsim {

using namespace fb::v3d::qpu;
constexpr int kLanes = 16;
using L16 = std::array<uint32_t, kLanes>;

inline float f(uint32_t x) {
    float r;
    std::memcpy(&r, &x, 4);
    return r;
}
inline uint32_t u(float x) {
    uint32_t r;
    std::memcpy(&r, &x, 4);
    return r;
}

inline uint16_t to_half(float x) {
    const uint32_t b = u(x), s = (b >> 16) & 0x8000;
    const int e = int((b >> 23) & 0xff) - 127 + 15;
    uint32_t m = b & 0x7fffff;
    if (((b >> 23) & 0xff) == 0xff) return uint16_t(s | 0x7c00 | (m ? 0x200 : 0));
    if (e >= 31) return uint16_t(s | 0x7c00);
    if (e <= 0) {
        if (e < -10) return uint16_t(s);
        m |= 0x800000;
        const int sh = 14 - e;
        uint32_t h = m >> sh;
        const uint32_t rem = m & ((1u << sh) - 1), half = 1u << (sh - 1);
        if (rem > half || (rem == half && (h & 1))) ++h;
        return uint16_t(s | h);
    }
    uint32_t h = uint32_t(e) << 10 | m >> 13;
    const uint32_t rem = m & 0x1fff;
    if (rem > 0x1000 || (rem == 0x1000 && (h & 1))) ++h;
    return uint16_t(s | h);
}
inline float from_half(uint16_t h) {
    const uint32_t s = uint32_t(h & 0x8000) << 16, e = (h >> 10) & 0x1f, m = h & 0x3ff;
    if (e == 0) return (s ? -1.0f : 1.0f) * std::ldexp(float(m), -24);
    if (e == 31) return f(s | 0x7f800000 | m << 13);
    return f(s | (e + 112) << 23 | m << 13);
}

// Coverage from alpha: test model only, the hardware's mapping is not documented
inline uint32_t ftoc(float x) { return !(x > 0.0f) ? 0 : x >= 1.0f ? 0xf : (1u << uint32_t(x * 4.0f)) - 1; }

// A TMU lookup as the shader wrote it
struct TmuReq {
    uint8_t retire = 0;        // waddr of the retiring write: tmus, tmuscm, tmusf, tmuslod or tmuau
    std::vector<uint32_t> cfg; // wrtmuc parameters in order, or the tmuau config
    uint32_t mask = 0;         // written registers, bit waddr - kTmuc
    L16 reg[16] = {};          // values by waddr - kTmuc; the tmuau address in 0
};

struct TlbWrite {
    uint32_t config; // the last tlbu uniform
    bool u;          // written through tlbu
    L16 value;
    L16 msf;         // MSF of the lanes at the write
};

struct Sim {
    uint32_t ver = kVer42;
    std::vector<uint64_t> code;
    std::vector<uint32_t> unif;
    bool single_seg = false; // starts in the last segment
    bool fs = false;
    uint32_t threads = 4;
    uint64_t budget = 1u << 20;

    L16 payload_w{}, payload_wc{}, payload_z{}, msf{}, revf{}, fxcd{}, fycd{};
    std::vector<std::pair<L16, L16>> varyings; // per ldvary: value and C coefficient
    std::vector<uint32_t> vpm_in, vpm_out;     // rows of 16 lanes
    std::function<void(const TmuReq&, uint32_t (*)[kLanes])> tmu;
    std::vector<TlbWrite> tlb;

    std::string error;
    uint64_t executed = 0;

    uint32_t rf[64][kLanes] = {}, acc[6][kLanes] = {};
    bool acc_ok[6] = {true, true, true, true, true, true};
    bool fa[kLanes] = {}, fb[kLanes] = {}, flags_ok = true;
    uint32_t rtop[kLanes] = {};
    bool rtop_ok = false;
    struct Pend {
        bool is_acc;
        uint8_t n;
        uint64_t issue, land; // land: first instruction that reads the value
        L16 v;
        uint32_t mask;
    };
    std::vector<Pend> pend;
    std::vector<L16> fifo;
    TmuReq cur;
    uint32_t tmu_writes = 0, tlb_config = ~0u;
    uint64_t cur_t = 0;
    size_t ui = 0, vi = 0;
    int64_t last_thrsw = -16, last_branch = -16, thrend_at = -1, last_switch = 0, switch_at = -1;
    int64_t branch_at = -1;
    uint64_t branch_pc = 0;
    bool last_found = false, taken = false;
    uint32_t thrsw_count = 0;

    bool fail(const std::string& e) {
        if (error.empty()) error = e;
        return false;
    }
    bool pending(bool is_acc, uint8_t n, uint64_t t) const {
        for (const Pend& p : pend)
            if (p.is_acc == is_acc && p.n == n && p.issue < t && p.land > t) return true;
        return false;
    }
    bool read(const Instr& in, Operand o, uint64_t t, L16& v) {
        const Input& x = o == Operand::kAddA ? in.add.a : o == Operand::kAddB ? in.add.b : o == Operand::kMulA ? in.mul.a : in.mul.b;
        if (ver == kVer71) {
            const uint32_t flag = o == Operand::kAddA ? sig::kSmimmA : o == Operand::kAddB ? sig::kSmimmB
                                  : o == Operand::kMulA ? sig::kSmimmC : sig::kSmimmD;
            if (in.sig & flag) {
                v.fill(small_imm_value(x.raddr));
                return true;
            }
            if (pending(false, x.raddr, t)) return fail("rf" + std::to_string(x.raddr) + " read before its write landed");
            std::memcpy(v.data(), rf[x.raddr], sizeof(v));
            return true;
        }
        if (x.mux == Mux::kB && (in.sig & sig::kSmimmB)) {
            v.fill(small_imm_value(in.raddr_b));
            return true;
        }
        if (x.mux == Mux::kA || x.mux == Mux::kB) {
            const uint8_t r = x.mux == Mux::kA ? in.raddr_a : in.raddr_b;
            if (pending(false, r, t)) return fail("rf" + std::to_string(r) + " read before its write landed");
            std::memcpy(v.data(), rf[r], sizeof(v));
            return true;
        }
        const uint8_t a = uint8_t(x.mux);
        if (pending(true, a, t)) return fail("r" + std::to_string(a) + " read before its write landed");
        if (!acc_ok[a]) return fail("accumulator read after a thread switch");
        std::memcpy(v.data(), acc[a], sizeof(v));
        return true;
    }
    static uint32_t unpack(uint32_t v, Unpack up) {
        switch (up) {
        case Unpack::kAbs: return v & 0x7fffffff;
        case Unpack::kL: return u(from_half(uint16_t(v)));
        case Unpack::kH: return u(from_half(uint16_t(v >> 16)));
        default: return v;
        }
    }
    bool cond(Cond c, int l) const {
        switch (c) {
        case Cond::kIfA: return fa[l];
        case Cond::kIfNA: return !fa[l];
        case Cond::kIfB: return fb[l];
        case Cond::kIfNB: return !fb[l];
        default: return true;
        }
    }
    uint32_t lanes(Cond c) const {
        uint32_t m = 0;
        for (int l = 0; l < kLanes; ++l) m |= uint32_t(cond(c, l)) << l;
        return m;
    }
    bool write_reg(bool is_acc, uint8_t n, uint64_t land, const L16& v, uint32_t mask) {
        for (const Pend& p : pend)
            if (p.is_acc == is_acc && p.n == n && p.land == land) return fail("two writes of a register land together");
        pend.push_back({is_acc, n, cur_t, land, v, mask});
        return true;
    }

    // Z, N and C of one ALU result; C only where Mesa's comparisons rely on it
    struct Fl {
        bool z[kLanes] = {}, n[kLanes] = {}, c[kLanes] = {};
        bool c_ok = false;
    };
    struct Pf {
        bool on = false;
        PushFlag pf = PushFlag::kNone;
        UpdateFlag uf = UpdateFlag::kNone;
        Cond cond = Cond::kNone;
        Fl fl;
    };
    bool apply_flags(const Pf& p, bool* na, bool* nb, bool& changed) {
        if (p.pf == PushFlag::kNone && p.uf == UpdateFlag::kNone) return true;
        if (changed) return fail("two flag writes in one instruction");
        changed = true;
        if (p.pf == PushFlag::kPushC || (p.uf >= UpdateFlag::kAndC))
            if (!p.fl.c_ok) return fail("carry flag of this op not modelled");
        if (p.uf != UpdateFlag::kNone && !flags_ok) return fail("flag update after a thread switch");
        for (int l = 0; l < kLanes; ++l) {
            const bool* src = p.pf == PushFlag::kPushZ ? p.fl.z : p.pf == PushFlag::kPushN ? p.fl.n : p.fl.c;
            if (p.pf != PushFlag::kNone) {
                nb[l] = fa[l], na[l] = src[l];
                continue;
            }
            const int code = int(p.uf), k = (code - 4) / 4, sub = (code - 4) % 4;
            const bool x = k == 0 ? p.fl.z[l] : k == 1 ? p.fl.n[l] : p.fl.c[l];
            // and-z, and-nz, nor-nz, nor-z (Mesa qpu_instr.h order)
            const bool a = fa[l];
            na[l] = sub == 0 ? (a && x) : sub == 1 ? (a && !x) : sub == 2 ? (!a && x) : (!a && !x);
            nb[l] = fb[l];
        }
        return true;
    }

    bool dest(uint8_t waddr, bool magic, uint64_t t, const L16& v, uint32_t mask, uint64_t lat, int& periph, int& unifs);
    bool add_op(const Instr& in, uint64_t t, int& periph, int& unifs, bool& sfu, Pf& pf);
    bool mul_op(const Instr& in, uint64_t t, int& periph, int& unifs, Pf& pf);
    bool step(uint64_t t, uint64_t& pc, bool& done);
    bool run();
};

inline bool Sim::dest(uint8_t wa, bool magic, uint64_t t, const L16& v, uint32_t mask, uint64_t lat, int& periph,
                      int& unifs) {
    if (!magic) return write_reg(false, wa, t + lat, v, mask);
    if (wa <= waddr::kR5) {
        if (ver == kVer71) return fail("accumulator write on 7.1");
        return write_reg(true, wa, t + lat, v, mask);
    }
    if (wa == waddr::kNop) return true;
    if (wa == waddr::kTlb || wa == waddr::kTlbu) {
        ++periph;
        if (!fs) return fail("TLB access outside a fragment shader");
        if (!last_found || int64_t(t) < last_switch) return fail("TLB access before the last thread switch");
        TlbWrite w;
        if (wa == waddr::kTlbu) {
            ++unifs;
            if (ui >= unif.size()) return fail("uniform stream overrun");
            tlb_config = unif[ui++];
        }
        w.config = tlb_config, w.u = wa == waddr::kTlbu;
        for (int l = 0; l < kLanes; ++l) w.value[l] = v[l], w.msf[l] = (mask >> l & 1) ? msf[l] : 0;
        tlb.push_back(w);
        return true;
    }
    if (wa == waddr::kTmuau || (wa >= waddr::kTmuc && wa <= waddr::kTmuslod)) {
        ++periph;
        ++tmu_writes;
        if (wa == waddr::kTmuau) {
            ++unifs;
            if (ui >= unif.size()) return fail("uniform stream overrun");
            cur.cfg.push_back(unif[ui++]);
            for (int l = 0; l < kLanes; ++l) cur.reg[0][l] = v[l];
        } else {
            const uint32_t r = wa - waddr::kTmuc;
            cur.mask |= 1u << r;
            for (int l = 0; l < kLanes; ++l) cur.reg[r][l] = v[l];
            if (wa != waddr::kTmus && wa != waddr::kTmuscm && wa != waddr::kTmusf && wa != waddr::kTmuslod) return true;
        }
        cur.retire = wa;
        // the retiring write runs the lookup, its words queue in the output FIFO (Mesa v3d_tex.c limits)
        if (tmu_writes > 16 / threads) return fail("TMU input FIFO overflow for the thread count");
        uint32_t res[4][kLanes] = {};
        if (!tmu) return fail("no TMU model");
        tmu(cur, res);
        const uint32_t words = wa == waddr::kTmuau ? 0xf : (cur.cfg.empty() ? 0xf : cur.cfg[0] & 0xf);
        uint32_t nw = 0;
        for (int c = 0; c < 4; ++c)
            if (words >> c & 1) {
                L16 w;
                for (int l = 0; l < kLanes; ++l) w[l] = res[c][l];
                fifo.push_back(w);
                ++nw;
            }
        if (nw > 16 / threads) return fail("TMU output FIFO overflow for the thread count");
        cur = TmuReq{};
        tmu_writes = 0;
        return true;
    }
    return fail("magic write not modelled: " + std::to_string(wa));
}

inline bool Sim::add_op(const Instr& in, uint64_t t, int& periph, int& unifs, bool& sfu, Pf& pf) {
    const AddOp op = in.add.op;
    if (op == AddOp::kNop) return true;
    const int n = num_src(op);
    L16 a{}, b{};
    if (n >= 1 && !read(in, Operand::kAddA, t, a)) return false;
    if (n >= 2 && !read(in, Operand::kAddB, t, b)) return false;
    L16 r{};
    Fl& fl = pf.fl;
    uint64_t lat = 1;
    bool has = true;
    for (int l = 0; l < kLanes; ++l) {
        const uint32_t x = a[l], y = b[l];
        const float fx = f(unpack(x, in.add.a.unpack)), fy = f(unpack(y, in.add.b.unpack));
        const int32_t sx = int32_t(x), sy = int32_t(y);
        uint32_t v = 0;
        switch (op) {
        case AddOp::kFadd: case AddOp::kFaddnf: v = u(fx + fy); break;
        case AddOp::kFsub: v = u(fx - fy); break;
        case AddOp::kFmin: v = u(std::fmin(fx, fy)); break;
        case AddOp::kFmax: v = u(std::fmax(fx, fy)); break;
        case AddOp::kFcmp:
            v = u(fx - fy);
            fl.z[l] = fx == fy, fl.n[l] = fx < fy, fl.c[l] = fx <= fy, fl.c_ok = true;
            break;
        case AddOp::kVfpack: v = uint32_t(to_half(fx)) | uint32_t(to_half(fy)) << 16; break;
        case AddOp::kAdd: v = x + y; break;
        case AddOp::kSub: v = x - y, fl.c[l] = x < y, fl.c_ok = true; break;
        case AddOp::kMin: v = uint32_t(sx < sy ? sx : sy), fl.c[l] = sy < sx, fl.c_ok = true; break;
        case AddOp::kMax: v = uint32_t(sx > sy ? sx : sy); break;
        case AddOp::kUmin: v = x < y ? x : y; break;
        case AddOp::kUmax: v = x > y ? x : y; break;
        case AddOp::kShl: v = x << (y & 31); break;
        case AddOp::kShr: v = x >> (y & 31); break;
        case AddOp::kAsr: v = uint32_t(sx >> (y & 31)); break;
        case AddOp::kRor: v = (x >> (y & 31)) | (x << ((32 - (y & 31)) & 31)); break;
        case AddOp::kAnd: v = x & y; break;
        case AddOp::kOr: v = x | y; break;
        case AddOp::kXor: v = x ^ y; break;
        case AddOp::kNot: v = ~x; break;
        case AddOp::kNeg: v = 0u - x; break;
        case AddOp::kClz: v = x ? uint32_t(__builtin_clz(x)) : 32; break;
        case AddOp::kMov: v = x; break;
        case AddOp::kFmov: v = u(fx); break;
        case AddOp::kRecip: v = u(1.0f / fx), lat = 2; break;
        case AddOp::kRsqrt: case AddOp::kRsqrt2: v = u(1.0f / std::sqrt(fx)), lat = 2; break;
        case AddOp::kExp: v = u(std::exp2(fx)), lat = 2; break;
        case AddOp::kLog: v = u(std::log2(fx)), lat = 2; break;
        case AddOp::kSin: v = u(float(std::sin(double(fx) * 3.14159265358979323846))), lat = 2; break;
        case AddOp::kFround: v = u(std::nearbyint(fx)); break;
        case AddOp::kFtrunc: v = u(std::trunc(fx)); break;
        case AddOp::kFfloor: v = u(std::floor(fx)); break;
        case AddOp::kFceil: v = u(std::ceil(fx)); break;
        case AddOp::kFtoin: {
            const float rr = std::nearbyint(fx);
            v = std::isnan(rr) ? 0 : rr >= 2147483648.0f ? 0x7fffffffu : rr < -2147483648.0f ? 0x80000000u : uint32_t(int32_t(rr));
            break;
        }
        case AddOp::kFtoiz: {
            const float rr = std::trunc(fx);
            v = std::isnan(rr) ? 0 : rr >= 2147483648.0f ? 0x7fffffffu : rr < -2147483648.0f ? 0x80000000u : uint32_t(int32_t(rr));
            break;
        }
        case AddOp::kFtouz: {
            const float rr = std::trunc(fx);
            v = std::isnan(rr) || rr <= 0 ? 0 : rr >= 4294967296.0f ? 0xffffffffu : uint32_t(rr);
            break;
        }
        case AddOp::kFtoc: v = ftoc(fx); break;
        case AddOp::kItof: v = u(float(sx)); break;
        case AddOp::kUtof: v = u(float(x)); break;
        case AddOp::kFdx: case AddOp::kFdy: {
            // quad of four lanes, lane x + 2 y (as the IR interpreter); not documented for the hardware
            const int q = l & ~3, j = l & 3;
            const int lo = op == AddOp::kFdx ? q + (j & 2) : q + (j & 1), hi = op == AddOp::kFdx ? lo + 1 : lo + 2;
            v = u(f(unpack(a[hi], in.add.a.unpack)) - f(unpack(a[lo], in.add.a.unpack)));
            break;
        }
        case AddOp::kFxcd: v = fxcd[l]; break;
        case AddOp::kFycd: v = fycd[l]; break;
        case AddOp::kXcd: v = uint32_t(f(fxcd[l])); break;
        case AddOp::kYcd: v = uint32_t(f(fycd[l])); break;
        case AddOp::kMsf: v = msf[l]; break;
        case AddOp::kRevf: v = revf[l]; break;
        case AddOp::kEidx: v = uint32_t(l); break;
        case AddOp::kTidx: case AddOp::kSampid: v = 0; break;
        case AddOp::kSetmsf: v = x; break;
        case AddOp::kLdvpmvIn: {
            if (x != a[0]) return fail("ldvpmv address differs between lanes");
            const size_t i = size_t(x) * kLanes + size_t(l);
            if (i >= vpm_in.size()) return fail("VPM read outside the input");
            v = vpm_in[i];
            break;
        }
        case AddOp::kStvpmv: {
            if (x != a[0]) return fail("stvpmv address differs between lanes");
            const size_t i = size_t(x) * kLanes + size_t(l);
            if (vpm_out.size() <= i) vpm_out.resize((size_t(x) + 1) * kLanes, 0xdeadbeef);
            if (cond(in.add.cond, l)) vpm_out[i] = y;
            has = false;
            break;
        }
        case AddOp::kVpmwt: case AddOp::kTmuwt: has = false; break;
        default: return fail(std::string("add op not modelled: ") + name(op));
        }
        r[l] = v;
        fl.z[l] = op == AddOp::kFcmp ? fl.z[l] : v == 0;
        if (op != AddOp::kFcmp) fl.n[l] = v >> 31;
    }
    const bool is_sfu = op == AddOp::kRecip || op == AddOp::kRsqrt || op == AddOp::kRsqrt2 || op == AddOp::kExp ||
                        op == AddOp::kLog || op == AddOp::kSin;
    if (is_sfu) {
        ++periph, sfu = true;
        if (ver == kVer42 && in.add.magic && in.add.waddr <= waddr::kR5) return fail("SFU result to an accumulator");
    }
    if (op == AddOp::kLdvpmvIn || op == AddOp::kStvpmv || op == AddOp::kVpmwt) ++periph;
    if (op == AddOp::kSetmsf) {
        for (int l = 0; l < kLanes; ++l)
            if (cond(in.add.cond, l)) msf[l] = r[l];
    }
    pf.pf = in.add.pf, pf.uf = in.add.uf, pf.cond = in.add.cond;
    if (!has || !has_dst(op)) return true;
    return dest(in.add.waddr, in.add.magic, t, r, lanes(in.add.cond), lat, periph, unifs);
}

inline bool Sim::mul_op(const Instr& in, uint64_t t, int& periph, int& unifs, Pf& pf) {
    const MulOp op = in.mul.op;
    if (op == MulOp::kNop) return true;
    const int n = num_src(op);
    L16 a{}, b{};
    if (n >= 1 && !read(in, Operand::kMulA, t, a)) return false;
    if (n >= 2 && !read(in, Operand::kMulB, t, b)) return false;
    if (in.mul.pack != Pack::kNone) return fail("mul pack not modelled");
    L16 r{};
    Fl& fl = pf.fl;
    bool set_rtop = false;
    for (int l = 0; l < kLanes; ++l) {
        const uint32_t x = a[l], y = b[l];
        const float fx = f(unpack(x, in.mul.a.unpack)), fy = f(unpack(y, in.mul.b.unpack));
        uint32_t v = 0;
        switch (op) {
        case MulOp::kAdd: v = x + y; break;
        case MulOp::kSub: v = x - y; break;
        case MulOp::kFmul: v = u(fx * fy); break;
        case MulOp::kFmov: v = u(fx); break;
        case MulOp::kMov: v = x; break;
        case MulOp::kSmul24:
            v = uint32_t((int32_t(x << 8) >> 8) * (int32_t(y << 8) >> 8));
            break;
        case MulOp::kMultop:
            // multop leaves the partial products above 24 bits for umul24 (Mesa vir_UMUL)
            rtop[l] = x * y - (x & 0xffffff) * (y & 0xffffff);
            set_rtop = true;
            break;
        case MulOp::kUmul24:
            v = (x & 0xffffff) * (y & 0xffffff) + (rtop_ok ? rtop[l] : 0);
            break;
        default: return fail(std::string("mul op not modelled: ") + name(op));
        }
        r[l] = v;
        fl.z[l] = v == 0, fl.n[l] = v >> 31;
    }
    if (op == MulOp::kUmul24) rtop_ok = false;
    if (set_rtop) rtop_ok = true;
    pf.pf = in.mul.pf, pf.uf = in.mul.uf, pf.cond = in.mul.cond;
    if (op == MulOp::kMultop) return true;
    return dest(in.mul.waddr, in.mul.magic, t, r, lanes(in.mul.cond), 1, periph, unifs);
}

inline bool Sim::step(uint64_t t, uint64_t& pc, bool& done) {
    // values land, the thread switch happens
    for (size_t i = 0; i < pend.size();) {
        Pend& p = pend[i];
        if (p.land > t) {
            ++i;
            continue;
        }
        for (int l = 0; l < kLanes; ++l)
            if (p.mask >> l & 1) (p.is_acc ? acc[p.n] : rf[p.n])[l] = p.v[l];
        if (p.is_acc) acc_ok[p.n] = true;
        pend.erase(pend.begin() + long(i));
    }
    if (int64_t(t) == switch_at && thrend_at < 0) {
        if (!pend.empty()) return fail("a write lands after the thread switch");
        for (bool& a : acc_ok) a = false;
        flags_ok = false, rtop_ok = false;
    }
    cur_t = t;
    if (pc >= code.size()) return fail("program counter outside the code");
    Instr in;
    if (!decode(ver, code[pc], in)) return fail("word does not decode");
    uint64_t back;
    if (!encode(ver, in, back) || back != code[pc]) return fail("word does not round-trip encode/decode");
    const int64_t ts = int64_t(t);
    const bool in_branch_slots = ts > last_branch && ts <= last_branch + 3;
    const bool in_thrsw_slots = ts > last_thrsw && ts <= last_thrsw + 2;
    if (in.is_branch) {
        if (in_branch_slots) return fail("branch in branch delay slots");
        if (ts - last_thrsw < 3) return fail("branch in thrsw delay slots");
        if (thrend_at >= 0) return fail("branch after the program end");
        uint32_t m = 0;
        for (int l = 0; l < kLanes; ++l) {
            const bool use = in.br.msfign == Msfign::kNone ? true : in.br.msfign == Msfign::kP ? msf[l] != 0 : msf[l] == 0;
            m |= uint32_t(use) << l;
        }
        bool tk = false, all = true, any = false;
        if (in.br.cond != BranchCond::kAlways && !flags_ok) return fail("branch on flags after a thread switch");
        for (int l = 0; l < kLanes; ++l)
            if (m >> l & 1) all &= fa[l], any |= fa[l];
        bool alln = true, anyn = false;
        for (int l = 0; l < kLanes; ++l)
            if (m >> l & 1) alln &= !fa[l], anyn |= !fa[l];
        switch (in.br.cond) {
        case BranchCond::kAlways: tk = true; break;
        case BranchCond::kA0: tk = fa[0]; break;
        case BranchCond::kNa0: tk = !fa[0]; break;
        case BranchCond::kAllA: tk = all; break;
        case BranchCond::kAnyA: tk = any; break;
        case BranchCond::kAllNa: tk = alln; break;
        case BranchCond::kAnyNa: tk = anyn; break;
        }
        if (in.br.bdi != BranchDest::kRel || (in.br.ub && in.br.bdu != BranchDest::kRel)) return fail("branch mode not modelled");
        int32_t uoff = 0;
        if (in.br.ub) {
            if (ui >= unif.size()) return fail("uniform stream overrun");
            uoff = int32_t(unif[ui++]);
        }
        if (tk) {
            const int64_t target = int64_t(pc) + 4 + in.br.offset / 8;
            if (target < 0 || uint64_t(target) >= code.size()) return fail("branch target outside the code");
            branch_pc = uint64_t(target);
            branch_at = ts + 3;
            if (in.br.ub) {
                if (uoff % 4 || int64_t(ui) + uoff / 4 < 0 || size_t(int64_t(ui) + uoff / 4) > unif.size())
                    return fail("branch uniform offset outside the stream");
                ui = size_t(int64_t(ui) + uoff / 4);
            }
        }
        last_branch = ts;
        ++pc;
        return true;
    }
    int periph = 0, unifs = 0;
    bool sfu = false;
    Pf pa, pm;
    // signals
    const uint32_t s = in.sig;
    if (s & (sig::kLdunif | sig::kLdunifa | sig::kLdunifarf | sig::kLdtlb | sig::kLdtlbu | sig::kUcb | sig::kRotate))
        return fail("signal not modelled");
    // operands are read before any write of this instruction
    Instr cur_in = in;
    std::vector<Pend> before = pend;
    if (!add_op(cur_in, t, periph, unifs, sfu, pa) || !mul_op(cur_in, t, periph, unifs, pm)) return false;
    if (s & sig::kLdunifrf) {
        ++unifs;
        if (ui >= unif.size()) return fail("uniform stream overrun");
        L16 v;
        v.fill(unif[ui++]);
        if (!dest(in.sig_addr, in.sig_magic, t, v, 0xffff, 1, periph, unifs)) return false;
    }
    if (s & sig::kWrtmuc) {
        ++unifs;
        if (ui >= unif.size()) return fail("uniform stream overrun");
        cur.cfg.push_back(unif[ui++]);
    }
    if (s & sig::kLdtmu) {
        if (ver == kVer42) ++periph;
        if (fifo.empty()) return fail("ldtmu without TMU data");
        const L16 v = fifo.front();
        fifo.erase(fifo.begin());
        if (!dest(in.sig_addr, in.sig_magic, t, v, 0xffff, 1, periph, unifs)) return false;
    }
    if (s & sig::kLdvary) {
        if (!fs) return fail("ldvary outside a fragment shader");
        const int64_t slot = ts - last_thrsw;
        if (slot >= 1 && slot <= 2 && (ver == kVer42 || slot == 2)) return fail("ldvary in thrsw delay slot");
        if (vi >= varyings.size()) return fail("more ldvary than varyings");
        const auto& vv = varyings[vi++];
        if (!dest(in.sig_addr, in.sig_magic, t, vv.first, 0xffff, 2, periph, unifs)) return false;
        if (!write_reg(ver == kVer42, ver == kVer42 ? 5 : 0, t + 2, vv.second, 0xffff)) return false;
    }
    if (periph > 1) return fail("more than one of TMU, SFU, VPM, TLB in an instruction");
    if (unifs > 1) return fail("more than one uniform in an instruction");
    if (unifs && in_branch_slots) return fail("uniform in a branch delay slot");
    if (in_thrsw_slots && sfu) return fail("SFU in a thrsw delay slot");
    // two writes of one register in the instruction
    for (size_t i = before.size(); i < pend.size(); ++i)
        for (size_t j = i + 1; j < pend.size(); ++j)
            if (pend[i].is_acc == pend[j].is_acc && pend[i].n == pend[j].n) return fail("register written twice in an instruction");
    // flags of this instruction are readable from the next one
    bool na[kLanes], nb[kLanes], changed = false;
    if (pa.cond != Cond::kNone || pm.cond != Cond::kNone)
        if (!flags_ok) return fail("condition on flags after a thread switch");
    if (!apply_flags(pa, na, nb, changed) || !apply_flags(pm, na, nb, changed)) return false;
    if (changed) {
        if (pa.cond != Cond::kNone || pm.cond != Cond::kNone) return fail("flags read and written in one instruction");
        std::memcpy(fa, na, sizeof(fa)), std::memcpy(fb, nb, sizeof(fb));
        flags_ok = true;
    }
    if (s & sig::kThrsw) {
        if (in_branch_slots) return fail("thrsw in a branch delay slot");
        if (ts == last_thrsw + 1) {
            if (last_found) return fail("two last-thrsw signals");
            last_found = true;
            last_switch = last_thrsw + 3;
        } else {
            if (ts - last_thrsw < 3) return fail("thrsw too close to another thrsw");
            if (last_found) thrend_at = ts;
            ++thrsw_count;
            last_thrsw = ts;
            switch_at = ts + 3;
        }
    }
    if (thrend_at >= 0 && ts <= thrend_at + 2) {
        const int64_t slot = ts - thrend_at;
        const bool add_rf = in.add.op != AddOp::kNop && has_dst(in.add.op) && !in.add.magic;
        const bool mul_rf = in.mul.op != MulOp::kNop && in.mul.op != MulOp::kMultop && !in.mul.magic;
        const bool sig_rf = (s & sig::kWritesAddr) && !in.sig_magic;
        if (ver == kVer42 && (add_rf || mul_rf || sig_rf)) return fail("register file write at the program end");
        if (ver == kVer71) {
            if (slot == 0 && (add_rf || mul_rf)) return fail("ALU register write in the thrend instruction");
            auto r23 = [](uint8_t w) { return w == 2 || w == 3; };
            if ((add_rf && r23(in.add.waddr)) || (mul_rf && r23(in.mul.waddr)) || (sig_rf && r23(in.sig_addr)))
                return fail("rf2-3 write at the program end");
        }
        if (slot > 0 && unifs) return fail("uniform in the thrend delay slots");
        if (s & sig::kLdvary) return fail("ldvary at the program end");
        if (ver == kVer42 && slot > 0 && in.add.op == AddOp::kVpmwt) return fail("vpmwt in the thrend delay slots");
        if (slot == 2) done = true;
    }
    // branch delay slots done: jump
    if (branch_at == ts) {
        pc = branch_pc;
        branch_at = -1;
    } else {
        ++pc;
    }
    return true;
}

inline bool Sim::run() {
    last_found = single_seg;
    uint64_t pc = 0;
    bool done = false;
    for (uint64_t t = 0; !done; ++t) {
        if (t >= budget) return fail("instruction budget exceeded");
        if (!step(t, pc, done)) return false;
        ++executed;
    }
    if (thrsw_count > 1 && !last_found) return fail("several thrsw without a last-thrsw");
    if (vi != varyings.size() && fs) return fail("not all varyings read");
    if (!fifo.empty()) return fail("TMU data left in the FIFO");
    return true;
}

} // namespace v3dsim
