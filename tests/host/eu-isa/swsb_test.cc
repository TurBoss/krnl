// Host test: software scoreboard of random EU programs, checked along random paths against a model of the pipes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The model knows nothing of lower_scoreboard(): it keeps every unfinished register access and lets only the
// annotations of the program finish them.

#include "drivers/intel-xe/eu/gen.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <string>
#include <vector>

using namespace fb::xe::eu;

namespace {

std::mt19937 rng;
uint32_t r(uint32_t n) { return rng() % n; }
bool one_in(uint32_t n) { return !r(n); }

struct Program {
    const Gen& g;
    gpu::Vec<Inst> code;
    uint32_t depth = 0;

    Reg reg(Type t) {
        Reg x = grf(uint16_t(10 + r(12)), t);
        if (type_size(t) == 8) x.vstride = 4, x.width = 4;
        return x;
    }
    void mask(Inst& i) {
        i.nomask = one_in(5);
        if (one_in(5)) i.pred = kPredNormal, i.flag = uint8_t(2 * r(2));
    }
    void alu() {
        Inst i;
        i.exec = one_in(5) ? 16 : 8;
        static const Op ops[] = {Op::kMov, Op::kMov, Op::kAdd, Op::kAdd, Op::kMul, Op::kMad, Op::kAnd, Op::kCmp, Op::kSel};
        i.op = ops[r(9)];
        const bool f = i.op != Op::kAnd && one_in(2);
        const Type s = f ? Type::kF : one_in(2) ? Type::kD : Type::kUD;
        i.dst = reg(i.op == Op::kMov && one_in(3) ? (f ? Type::kD : Type::kF) : s);
        // 64-bit sources with narrow results too; the annotations do not depend on the part having the type
        const bool wide = i.op == Op::kMov && g.verx10 != 120 && one_in(3);
        const Type w = g.df_math ? Type::kDF : Type::kQ; // Xe-LPG has doubles, no 64-bit integers
        if (wide) i.exec = 8, i.dst = reg(one_in(2) ? w : Type::kD);
        const uint32_t n = i.op == Op::kMov ? 1 : i.op == Op::kMad ? 3 : 2;
        for (uint32_t k = 0; k < n; ++k) i.src[k] = reg(s);
        if (n == 2 && one_in(4)) i.src[1] = f ? imm_f(1.0f) : imm_ud(3), i.src[1].type = s;
        if (wide && one_in(2)) i.src[0] = reg(w);
        if (i.op == Op::kCmp) i.cmod = kCmNz, i.flag = uint8_t(2 * r(2));
        if (i.op == Op::kSel) i.cmod = kCmGe;
        i.nomask = one_in(5);
        if (i.op != Op::kCmp && i.op != Op::kSel && one_in(5)) i.pred = kPredNormal, i.flag = uint8_t(2 * r(2));
        code.push(i);
    }
    void math() {
        Inst i;
        i.op = Op::kMath, i.cmod = one_in(2) ? kMathInv : kMathPow, i.exec = 8;
        i.dst = reg(Type::kF), i.src[0] = reg(Type::kF), i.src[1] = i.cmod == kMathPow ? reg(Type::kF) : null_reg(Type::kF);
        mask(i);
        code.push(i);
    }
    void send() {
        Inst i;
        i.op = Op::kSend, i.exec = 8, i.sfid = 2;
        const uint32_t ml = 1 + r(3), xl = r(3), rl = r(4);
        i.desc = msg_desc(ml, rl, false), i.ex_desc = msg_ex_desc(xl);
        if (g.swsb == SwsbModel::kXe2) i.src1_len = uint8_t(xl);
        i.dst = rl ? grf(uint16_t(10 + r(12 - rl)), Type::kUD) : null_reg(Type::kUD);
        i.src[0] = grf(uint16_t(10 + r(12 - ml)), Type::kUD);
        i.src[1] = xl ? grf(uint16_t(10 + r(12 - xl)), Type::kUD) : null_reg(Type::kUD);
        mask(i);
        code.push(i);
    }
    void flow(Op op, bool pred) {
        Inst i;
        i.op = op, i.exec = 8;
        if (pred) i.pred = kPredNormal, i.flag = uint8_t(2 * r(2));
        code.push(i);
    }
    void block(uint32_t n) {
        while (n--) {
            const uint32_t k = r(16);
            if (k < 10) alu();
            else if (k < 11) math();
            else if (k < 14) send();
            else if (depth < 3 && k < 15) {
                flow(Op::kIf, true), ++depth, block(1 + r(6));
                if (one_in(2)) flow(Op::kElse, false), block(1 + r(6));
                flow(Op::kEndif, false), --depth;
            } else if (depth < 3) {
                flow(Op::kDo, false), ++depth, block(1 + r(6));
                flow(Op::kBreak, true), block(1 + r(6));
                flow(Op::kWhile, one_in(2)), --depth;
            }
        }
    }
};

enum { PF, PI, PL, PM, kPipes };

struct Access {
    bool write, nomask;
    int pipe;              // -1: out of order
    uint32_t at, sbid, inst;
};

struct Walker {
    const Gen& g;
    const gpu::Vec<Inst>& p;
    int flow_pipe;         // pipe branches count in, -1 for none
    std::map<uint32_t, std::vector<Access>> regs; // GRFs, then 1000 + flag register
    uint32_t count[kPipes] = {};
    std::string error;

    static bool fl(Type t) { return t == Type::kF || t == Type::kHF || t == Type::kDF; }
    bool has_df(const Inst& i) const {
        return i.dst.type == Type::kDF || i.src[0].type == Type::kDF || i.src[1].type == Type::kDF || i.src[2].type == Type::kDF;
    }
    // Xe-LPG: doubles are out of order (Mesa has_64bit_float_via_math_pipe)
    bool async(const Inst& i) const { return is_send(i.op) || (i.op == Op::kMath && g.verx10 < 200) || (g.df_math && has_df(i)); }
    int pipe(const Inst& i) const {
        if (async(i)) return -1;
        if (g.verx10 == 120) return PF;
        if (g.verx10 == 200) return i.op == Op::kMath ? PM : type_size(i.dst.type) == 8 && fl(i.dst.type) ? PL : fl(i.dst.type) ? PF : PI;
        const uint32_t n = i.op == Op::kMov ? 1 : i.op == Op::kMad ? 3 : 2;
        uint32_t big = type_size(i.dst.type);
        for (uint32_t k = 0; k < n; ++k) big = std::max(big, type_size(i.src[k].type));
        const bool mul = !fl(i.src[0].type) && (i.op == Op::kMul || i.op == Op::kMad);
        return big == 8 || mul ? PL : fl(i.dst.type) ? PF : PI;
    }
    int implied(const Inst& i) const {
        if (g.verx10 == 120) return PF;
        const uint32_t n = i.op == Op::kMov ? 1 : i.op == Op::kMad ? 3 : 2;
        bool q = false, d = false;
        for (uint32_t k = 0; k < n; ++k) {
            if (i.src[k].file == File::kArf) continue;
            q |= type_size(i.src[k].type) == 8, d |= !fl(i.src[k].type);
        }
        if (q && g.df_math) return -1; // undefined there
        return q ? PL : d ? PI : PF;
    }
    void annotation(const Inst& i) {
        const Swsb& s = i.swsb;
        const bool weak = !i.nomask && g.verx10 < 200;
        // Wa_1407528679: masked instructions do not reliably wait for NoMask ones before Xe2
        auto finish = [&](auto done) {
            for (auto& [reg, list] : regs) std::erase_if(list, [&](const Access& a) { return done(a) && !(weak && a.nomask); });
        };
        if (s.regdist) {
            uint32_t pipes = 0;
            if (s.pipe == kPipeNone || g.verx10 == 120) {
                if (s.pipe != kPipeNone) error = "pipe on Gfx12.0";
                if (is_send(i.op) && g.verx10 != 120) error = "send without a pipe";
                if (implied(i) < 0) error = "RegDist without a pipe on an instruction with 64-bit sources";
                else pipes = 1u << implied(i);
            } else {
                pipes = s.pipe == kPipeAll ? 15 : 1u << (s.pipe - kPipeFloat);
            }
            finish([&](const Access& a) { return a.pipe >= 0 && (pipes >> a.pipe & 1) && count[a.pipe] - a.at >= s.regdist; });
        }
        if (s.mode) finish([&](const Access& a) { return a.pipe < 0 && a.sbid == s.sbid && (!(s.mode == kSbidSrc) || !a.write); });
    }
    bool pending(const Access& a) const { return a.pipe < 0 || count[a.pipe] - a.at <= (a.pipe == PL ? 14u : 10u); }
    void touch(uint32_t reg, bool write, const Inst& i, uint32_t ip, bool interlocked) {
        const int pi = pipe(i);
        for (const Access& a : regs[reg]) {
            if (!write && !a.write) continue;
            if (a.inst == ip) continue;
            if (a.pipe >= 0 && a.pipe == pi && (interlocked || (write && !a.write))) continue;
            if (pending(a))
                error = std::string(write ? "write" : "read") + " of " + std::to_string(reg) + " passes the " + (a.write ? "write" : "read") +
                        " of instruction " + std::to_string(a.inst);
        }
    }
    void record(uint32_t reg, bool write, const Inst& i, uint32_t ip) {
        const int pi = pipe(i);
        auto& l = regs[reg];
        Access a{write, i.nomask, pi, pi >= 0 ? count[pi] : 0, i.swsb.sbid, ip};
        // every later access of this register has been checked against what a write replaces
        if (write) l.clear();
        else std::erase_if(l, [&](const Access& b) { return !b.write && b.pipe == pi && pi >= 0 && b.nomask == a.nomask; });
        l.push_back(a);
    }
    void step(uint32_t ip) {
        const Inst& i = p[ip];
        annotation(i);
        if (i.op == Op::kSync || i.op == Op::kDo || !error.empty()) return;
        std::vector<uint32_t> rd, wr;
        uint32_t first, n;
        for (uint32_t s = 0; s < 3; ++s)
            if (src_grfs(i, s, first, n, g))
                for (uint32_t k = 0; k < n; ++k) rd.push_back(first + k);
        if (dst_grfs(i, first, n, g))
            for (uint32_t k = 0; k < n; ++k) wr.push_back(first + k);
        if (async(i) && !(i.swsb.mode & kSbidSet)) error = "no SBID";
        for (const uint32_t x : rd) touch(x, false, i, ip, false);
        for (const uint32_t x : wr) touch(x, true, i, ip, false);
        const bool flags = g.verx10 != 120, branch = is_flow(i.op);
        if (flags && i.pred) touch(1000 + i.flag / 2, false, i, ip, true);
        if (flags && i.op == Op::kCmp) touch(1000 + i.flag / 2, true, i, ip, true);
        if (branch) {
            if (flow_pipe >= 0) ++count[flow_pipe];
            return;
        }
        for (const uint32_t x : rd) record(x, false, i, ip);
        for (const uint32_t x : wr) record(x, true, i, ip);
        if (flags && i.pred && !async(i)) record(1000 + i.flag / 2, false, i, ip);
        if (flags && i.op == Op::kCmp) record(1000 + i.flag / 2, true, i, ip);
        if (pipe(i) >= 0) ++count[pipe(i)];
    }
    // Follows one random path
    void run() {
        std::vector<int> other(p.size(), -1);
        std::vector<uint32_t> st;
        std::vector<uint32_t> loop(p.size(), 0);
        for (uint32_t k = 0; k < p.size(); ++k) {
            const Op op = p[k].op;
            if (op == Op::kIf || op == Op::kDo) st.push_back(k);
            else if (op == Op::kElse) other[st.back()] = int(k), st.back() = k;
            else if (op == Op::kEndif) other[st.back()] = int(k), st.pop_back();
            else if (op == Op::kWhile) loop[k] = st.back(), other[st.back()] = int(k), st.pop_back();
            else if (op == Op::kBreak) {
                size_t j = st.size();
                while (p[st[--j]].op != Op::kDo) {}
                loop[k] = st[j];
            }
        }
        uint32_t budget = 400;
        for (uint32_t pc = 0; pc < p.size() && budget-- && error.empty();) {
            step(pc);
            if (!error.empty()) {
                error += " at " + std::to_string(pc);
                return;
            }
            const Op op = p[pc].op;
            const bool take = budget > 60 ? r(2) : true;
            if (op == Op::kIf) pc = take ? pc + 1 : uint32_t(other[pc]) + (p[other[pc]].op == Op::kElse);
            else if (op == Op::kElse) pc = one_in(2) ? pc + 1 : uint32_t(other[pc]); // other channels may follow
            else if (op == Op::kBreak) pc = take && budget < 300 ? uint32_t(other[loop[pc]]) + 1 : pc + 1;
            else if (op == Op::kWhile) pc = !p[pc].pred || (budget > 60 && r(3)) ? loop[pc] + 1 : pc + 1;
            else ++pc;
        }
    }
};

} // namespace

int main(int argc, char** argv) {
    const uint32_t programs = argc > 1 ? uint32_t(atoi(argv[1])) : 4000;
    uint32_t checks = 0, bad = 0;
    for (const uint32_t ip : {1210u, 1255u, 1270u, 1274u, 2000u}) {
        const Gen& g = *gen_for_ip(ip);
        const uint32_t ver = g.verx10;
        uint32_t in = 0, out = 0;
        for (uint32_t s = 1; s <= programs; ++s) {
            rng.seed(s);
            Program p{g, {}, 0};
            p.block(2 + s % 30);
            const uint32_t n = uint32_t(p.code.size());
            Inst last;
            last.op = Op::kMov, last.dst = grf(30, Type::kF), last.src[0] = grf(31, Type::kF);
            p.code.push(last);
            in += n + 1;
            const char* e = lower_scoreboard(p.code, g);
            out += uint32_t(p.code.size());
            ++checks;
            std::string why = e ? e : "";
            for (uint32_t k = 0; k < p.code.size() && why.empty(); ++k) { // every annotation has an encoding
                const Inst& i = p.code[k];
                const Swsb d = swsb_decode(swsb_encode(i.swsb, i.op, g), i.op, g, is_unordered(i, g));
                Swsb want = i.swsb; // waiting for the result includes the sources, allocating a token everything on it
                want.mode = want.mode & kSbidSet ? kSbidSet : want.mode & kSbidDst ? kSbidDst : want.mode;
                if (!(d == want)) why = "annotation of " + std::to_string(k) + " is not encodable";
            }
            for (uint32_t path = 0; path < 12 && why.empty(); ++path) {
                Walker w{g, p.code, ver == 120 ? int(PF) : int(path % 3) - 1, {}, {}, {}};
                ++checks;
                w.run();
                why = w.error;
            }
            if (why.empty()) continue;
            if (++bad > 5) continue;
            std::printf("FAIL %s program %u: %s\n", g.name, s, why.c_str());
            if (!std::getenv("SWSB_DUMP") || p.code.size() > 9999) continue;
            for (uint32_t k = 0; k < p.code.size(); ++k) {
                const Inst& i = p.code[k];
                std::printf("%3u %s%s(%u)%s d g%u:%u s g%u:%u g%u:%u g%u f%u | dist %u pipe %u sbid %u mode %u\n", k, i.pred ? "(f) " : "",
                            op_name(i.op), i.exec, i.nomask ? "!" : "", i.dst.nr, unsigned(i.dst.type), i.src[0].nr, unsigned(i.src[0].type),
                            i.src[1].nr, unsigned(i.src[1].type), i.src[2].nr, i.flag, i.swsb.regdist, i.swsb.pipe, i.swsb.sbid, i.swsb.mode);
            }
        }
        std::printf("%s: %u instructions, %u with SYNC\n", g.name, in, out);
    }
    std::printf("scoreboard test: %u checks, %u failures\n", checks, bad);
    return bad != 0;
}
