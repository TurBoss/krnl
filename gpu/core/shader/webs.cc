// Value webs and their kinds (float, integer, boolean) for backends whose registers hold floats only
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/webs.h"

namespace gpu::shader::webs {

bool sign_test(const Module& m, const Inst& in) {
    if (in.op != Op::kIShr || in.src[1].file != File::kImm) return false;
    for (uint32_t p = 0; p < 4; ++p)
        if ((in.dst.mask >> p & 1) && (m.imm[in.src[1].index * 4 + swz_comp(in.src[1].swizzle, static_cast<uint8_t>(p))] & 31) != 31)
            return false;
    return true;
}

uint8_t ir_reads(const Inst& in, uint32_t k) {
    if (k >= op_info(in.op).srcs) return 0;
    switch (in.op) {
    case Op::kDp2: return 0x3;
    case Op::kDp3: return 0x7;
    case Op::kDp4: return 0xf;
    case Op::kIf: return 0x1;
    default: return in.dst.mask;
    }
}

void Front::join(uint32_t* a, const uint32_t* b) {
    for (uint32_t c = 0; c < nt * 4; ++c) {
        if (a[c] == b[c] || pinned[c / 4]) continue;
        const uint32_t p = id(true);
        phi_edge(p, a[c]);
        phi_edge(p, b[c]);
        a[c] = p;
    }
}

bool Front::run() {
    if (!number() || !kinds()) return false;
    groups();
    return !why;
}

bool Front::number() {
    nt = m.temps;
    if (!pinned.resize(nt) || !cur.resize(nt * 4)) return fail("out of memory");
    for (const TempArray& a : m.arrays)
        for (uint32_t t = a.first; t < a.first + a.len; ++t) pinned[t] = 1;
    for (uint32_t c = 0; c < nt * 4; ++c) cur[c] = id();
    const uint32_t ninputs = static_cast<uint32_t>(m.inputs.size());
    for (uint32_t c = 0; c < ninputs * 4; ++c) in_var.push(id());
    const uint32_t n = static_cast<uint32_t>(m.code.size());
    if (!def.resize(n) || !use.resize(size_t(n) * kUses)) return fail("out of memory");
    for (uint32_t& x : use) x = kNone;
    Vec<Frame> stack;
    bool dead = false;
    for (uint32_t i = 0; i < n; ++i) {
        const Inst& in = m.code[i];
        def[i] = kNone;
        for (uint32_t k = 0; k < op_info(in.op).srcs; ++k) {
            const Src& s = in.src[k];
            const uint8_t rd = ir_reads(in, k);
            for (uint32_t p = 0; p < 4; ++p) {
                if (!(rd >> p & 1)) continue;
                const uint32_t c = swz_comp(s.swizzle, static_cast<uint8_t>(p));
                if (s.file == File::kTemp) u(i, k, p) = cur[s.index * 4 + c];
                else if (s.file == File::kInput) u(i, k, p) = in_var[s.index * 4 + c];
                else if (s.file == File::kImm || s.file == File::kConst) u(i, k, p) = id();
            }
            if (s.rel != kNoRel) u(i, k, 4) = cur[s.rel * 4 + s.rel_comp];
        }
        if (in.dst.rel != kNoRel) use[i * kUses + 15] = cur[in.dst.rel * 4 + in.dst.rel_comp];
        if (in.dst.file == File::kTemp) {
            if (pinned[in.dst.index]) def[i] = in.dst.index * 4;
            else {
                def[i] = nids;
                for (uint32_t c = 0; c < 4; ++c) id();
                for (uint32_t c = 0; c < 4; ++c)
                    if (in.dst.mask >> c & 1) cur[in.dst.index * 4 + c] = def[i] + c;
            }
        } else if (in.dst.file == File::kOutput) {
            def[i] = nids;
            for (uint32_t c = 0; c < 4; ++c) id();
        }
        switch (in.op) {
        case Op::kIf: {
            Frame f{in.op, state(), dead, false, 0, 0, 0, false, false};
            copy(f.saved, cur.data());
            stack.push(f);
            break;
        }
        case Op::kElse: {
            Frame& f = stack.back();
            const uint32_t then_end = state();
            copy(then_end, cur.data());
            for (uint32_t c = 0; c < nt * 4; ++c) cur[c] = pool[f.saved + c];
            const bool then_dead = dead;
            dead = f.saved_dead;
            copy(f.saved, &pool[then_end]);
            pool.resize(then_end);
            f.saved_dead = then_dead, f.has_else = true;
            break;
        }
        case Op::kEndIf: {
            const Frame f = stack.back();
            stack.pop();
            const uint32_t* other = &pool[f.saved];
            if (dead) {
                for (uint32_t c = 0; c < nt * 4; ++c) cur[c] = other[c];
                dead = f.saved_dead;
            } else if (!f.saved_dead) {
                join(cur.data(), other);
            }
            pool.resize(f.saved);
            break;
        }
        case Op::kLoop: {
            Frame f{in.op, 0, false, false, nids, state(), state(), false, false};
            for (uint32_t c = 0; c < nt * 4; ++c) {
                const uint32_t p = id(true);
                phi_edge(p, cur[c]);
                if (!pinned[c / 4]) cur[c] = p;
            }
            stack.push(f);
            break;
        }
        case Op::kEndLoop: {
            Frame f = stack.back();
            stack.pop();
            if (!dead) accumulate(f.cnt, f.cnt_has, cur.data());
            if (f.cnt_has)
                for (uint32_t c = 0; c < nt * 4; ++c) phi_edge(f.head + c, pool[f.cnt + c]);
            dead = !f.brk_has;
            if (f.brk_has)
                for (uint32_t c = 0; c < nt * 4; ++c) cur[c] = pool[f.brk + c];
            pool.resize(f.brk);
            break;
        }
        case Op::kBreak: case Op::kCont: {
            uint32_t l = static_cast<uint32_t>(stack.size());
            while (l && stack[l - 1].op != Op::kLoop) --l;
            if (!l) return fail("break outside of a loop");
            Frame& f = stack[l - 1];
            if (!dead) {
                if (in.op == Op::kBreak) accumulate(f.brk, f.brk_has, cur.data());
                else accumulate(f.cnt, f.cnt_has, cur.data());
            }
            dead = true;
            break;
        }
        case Op::kRet: dead = true; break;
        default: break;
        }
        if (pool.failed() || is_phi.failed() || edges.failed()) return fail("out of memory");
    }
    // Phis read by a use, directly or through other phis, join their operands
    if (!used.resize(nids)) return fail("out of memory");
    Vec<uint32_t> first, ops, work;
    if (!first.resize(nids + 1)) return fail("out of memory");
    for (size_t e = 0; e < edges.size(); e += 2) ++first[edges[e] + 1];
    for (uint32_t x = 0; x < nids; ++x) first[x + 1] += first[x];
    Vec<uint32_t> fill;
    if (!fill.copy_from(first) || !ops.resize(edges.size() / 2)) return fail("out of memory");
    for (size_t e = 0; e < edges.size(); e += 2) ops[fill[edges[e]]++] = edges[e + 1];
    auto mark = [&](uint32_t x) {
        if (x == kNone || used[x]) return;
        used[x] = 1;
        if (is_phi[x]) work.push(x);
    };
    for (uint32_t x : use) mark(x);
    while (!work.empty()) {
        const uint32_t p = work.back();
        work.pop();
        for (uint32_t e = first[p]; e < first[p + 1]; ++e) mark(ops[e]);
    }
    if (!web.p.resize(nids)) return fail("out of memory");
    for (uint32_t x = 0; x < nids; ++x) web.p[x] = x;
    if (!reads.resize(nids)) return fail("out of memory");
    for (uint32_t x : use)
        if (x != kNone) ++reads[x];
    for (uint32_t p = 0; p < nids; ++p)
        if (is_phi[p] && used[p])
            for (uint32_t e = first[p]; e < first[p + 1]; ++e) web.unite(p, ops[e]), ++reads[ops[e]];
    return !work.failed();
}

bool Front::kinds() {
    if (!kuf.p.copy_from(web.p) || !kind.resize(nids)) return fail("out of memory");
    auto fix = [&](uint32_t x, Kd k) {
        if (x == kNone) return true;
        uint8_t& v = kind[kuf.find(x)];
        if (v == kUnk) v = k;
        return v == k || fail("value used as float, integer and boolean");
    };
    auto unify = [&](uint32_t a, uint32_t b) {
        if (a == kNone || b == kNone) return true;
        a = kuf.find(a), b = kuf.find(b);
        if (a == b) return true;
        const uint8_t ka = kind[a], kb = kind[b];
        if (ka != kUnk && kb != kUnk && ka != kb) return fail("value used as float, integer and boolean");
        kuf.p[b] = a;
        kind[a] = ka != kUnk ? ka : kb;
        return true;
    };
    for (const TempArray& a : m.arrays)
        for (uint32_t t = a.first + 1; t < a.first + a.len; ++t)
            for (uint32_t c = 0; c < 4; ++c) unify(a.first * 4 + c, t * 4 + c);
    for (uint32_t i = 0; i < m.inputs.size(); ++i)
        if (m.inputs[i].sem == Sem::kInstanceId)
            for (uint32_t c = 0; c < 4; ++c) fix(in_var[i * 4 + c], kI);
    const uint32_t n = static_cast<uint32_t>(m.code.size());
    // Pass 1 fixes and joins; logical operations whose operands may be booleans wait for pass 2
    for (uint32_t i = 0; i < n && !why; ++i) {
        const Inst& in = m.code[i];
        const OpInfo& info = op_info(in.op);
        const uint32_t d = def[i];
        auto D = [&](uint32_t c) { return d == kNone ? kNone : d + c; };
        auto srcs = [&](Kd k) {
            for (uint32_t s = 0; s < info.srcs; ++s)
                for (uint32_t p = 0; p < 4; ++p) fix(u(i, s, p), k);
        };
        auto dsts = [&](Kd k) {
            for (uint32_t c = 0; c < 4; ++c)
                if (in.dst.mask >> c & 1) fix(D(c), k);
        };
        for (uint32_t s = 0; s < 3; ++s) fix(u(i, s, 4), kI);
        fix(use[i * kUses + 15], kI);
        if (in.dst.file == File::kOutput) dsts(kF);
        switch (in.op) {
        case Op::kMov: case Op::kSel: {
            const uint32_t a = in.op == Op::kMov ? 0 : 1;
            for (uint32_t c = 0; c < 4; ++c) {
                if (!(in.dst.mask >> c & 1)) continue;
                unify(D(c), u(i, a, c));
                if (in.op == Op::kSel) unify(D(c), u(i, 2, c));
            }
            if (in.dst.sat || (in.op == Op::kMov ? in.src[0].neg || in.src[0].abs : in.src[1].neg || in.src[1].abs ||
                                                                                         in.src[2].neg || in.src[2].abs))
                dsts(kF);
            break;
        }
        case Op::kSlt: case Op::kSle: case Op::kSeq: case Op::kSne: case Op::kSge: case Op::kSgt:
            srcs(kF), dsts(kB);
            break;
        case Op::kIAdd: case Op::kISub: case Op::kIMul: case Op::kINeg: case Op::kIAbs:
        case Op::kIMin: case Op::kIMax: case Op::kUMin: case Op::kUMax: case Op::kShl:
        case Op::kUShr:
            srcs(kI), dsts(kI);
            break;
        case Op::kIShr:
            if (sign_test(m, in)) {
                for (uint32_t p = 0; p < 4; ++p) fix(u(i, 0, p), kI);
                dsts(kB);
                break;
            }
            srcs(kI), dsts(kI);
            break;
        case Op::kILt: case Op::kIGe: case Op::kULt: case Op::kUGe:
            srcs(kI), dsts(kB);
            break;
        case Op::kIEq: case Op::kINe:
            for (uint32_t p = 0; p < 4; ++p) unify(u(i, 0, p), u(i, 1, p));
            dsts(kB);
            break;
        case Op::kNot:
            for (uint32_t c = 0; c < 4; ++c)
                if (in.dst.mask >> c & 1) unify(D(c), u(i, 0, c));
            break;
        case Op::kAnd: case Op::kOr: case Op::kXor: {
            const int imm = in.src[1].file == File::kImm ? 1 : in.src[0].file == File::kImm ? 0 : -1;
            for (uint32_t c = 0; c < 4; ++c) {
                if (!(in.dst.mask >> c & 1)) continue;
                if (imm >= 0) {
                    fix(u(i, 1 - imm, c), kB);
                    unify(D(c), u(i, imm, c));
                } else {
                    unify(D(c), u(i, 0, c)), unify(D(c), u(i, 1, c));
                }
            }
            break;
        }
        case Op::kI2F: case Op::kU2F: srcs(kI), dsts(kF); break;
        case Op::kF2I: case Op::kF2U: srcs(kF), dsts(kI); break;
        case Op::kIf: case Op::kElse: case Op::kEndIf: case Op::kLoop: case Op::kEndLoop:
        case Op::kBreak: case Op::kCont: case Op::kRet: case Op::kNop:
            break;
        default:
            if (info.cls == OpClass::kF) srcs(kF), dsts(kF);
            break;
        }
    }
    // Pass 2: conditions and integer comparisons take booleans or integers, unknown ones are integers
    for (uint32_t i = 0; i < n && !why; ++i) {
        const Inst& in = m.code[i];
        auto intlike = [&](uint32_t x) {
            if (x == kNone) return;
            uint8_t& v = kind[kuf.find(x)];
            if (v == kUnk) v = kI;
            if (v == kF) fail("float used as a condition or bit pattern");
        };
        switch (in.op) {
        case Op::kSel: case Op::kIf:
            for (uint32_t p = 0; p < 4; ++p) intlike(u(i, 0, p));
            break;
        case Op::kIEq: case Op::kINe: case Op::kNot:
            for (uint32_t p = 0; p < 4; ++p) intlike(u(i, 0, p));
            break;
        case Op::kAnd: case Op::kOr: case Op::kXor:
            if (in.src[0].file != File::kImm && in.src[1].file != File::kImm)
                for (uint32_t p = 0; p < 4; ++p) intlike(u(i, 0, p));
            break;
        default: break;
        }
    }
    for (uint8_t& k : kind)
        if (k == kUnk) k = kF;
    return !why;
}

void Front::groups() {
    if (!grp.p.copy_from(web.p) || !vreg_of_root.resize(nids)) {
        fail("out of memory");
        return;
    }
    for (uint32_t t = 0; t < nt; ++t)
        if (pinned[t])
            for (uint32_t c = 1; c < 4; ++c) grp.unite(t * 4, t * 4 + c);
    for (uint32_t i = 0; i < m.code.size(); ++i) {
        const Inst& in = m.code[i];
        if (in.dst.file == File::kTemp && def[i] != kNone)
            for (uint32_t c = 0; c < 4; ++c)
                if (in.dst.mask >> c & 1) grp.unite(def[i], def[i] + c);
        for (uint32_t k = 0; k < 3; ++k) {
            if (in.src[k].file != File::kTemp || in.src[k].rel != kNoRel) continue;
            uint32_t first = kNone;
            for (uint32_t p = 0; p < 4; ++p) {
                const uint32_t x = u(i, k, p);
                if (x == kNone) continue;
                if (first == kNone) first = x;
                else grp.unite(first, x);
            }
        }
    }
    for (uint32_t& v : vreg_of_root) v = kNone;
    for (uint32_t x = 0; x < nt * 4; ++x) {
        const uint32_t r = grp.find(x);
        if (vreg_of_root[r] == kNone) vreg_of_root[r] = vregs++;
    }
    for (uint32_t i = 0; i < m.code.size(); ++i) {
        if (m.code[i].dst.file != File::kTemp || def[i] == kNone) continue;
        const uint32_t r = grp.find(def[i] + static_cast<uint32_t>(__builtin_ctz(m.code[i].dst.mask)));
        if (vreg_of_root[r] == kNone) vreg_of_root[r] = vregs++;
    }
    for (uint32_t x = 0; x < nids; ++x) vreg_of_root[x] = vreg_of_root[grp.find(x)];
}

} // namespace gpu::shader::webs
