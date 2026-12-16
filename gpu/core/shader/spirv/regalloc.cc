// SPIR-V frontend: dead code removal and temp register compaction on structured IR
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/spirv/front.h"

namespace gpu::shader::spv {
namespace {

struct Loop {
    uint32_t start, end, parent;
};

template <class F> void for_temp_reads(const Inst& in, F f) {
    const uint8_t n = op_info(in.op).srcs;
    for (uint8_t i = 0; i < 3 && i < n + (in.op == Op::kKill ? 1 : 0); ++i) {
        const Src& s = in.src[i];
        if (s.rel != kNoRel) f(s.rel, false);
        if (s.file == File::kTemp) f(s.index, s.rel != kNoRel);
    }
    if (in.dst.rel != kNoRel) f(in.dst.rel, false);
}

} // namespace

bool compact_temps(Module& m, const Vec<uint8_t>& var_class, const char** err) {
    auto fail = [&](const char* e) {
        if (err) *err = e;
        return false;
    };
    const uint32_t nt = m.temps;
    if (!nt) return true;
    Vec<uint32_t> arr_of;
    if (!arr_of.resize(nt)) return fail("out of memory");
    for (uint32_t& a : arr_of) a = kNo;
    for (uint32_t i = 0; i < m.arrays.size(); ++i) {
        const TempArray& a = m.arrays[i];
        if (a.first >= nt || a.len > nt - a.first) return fail("bad temp array");
        for (uint32_t k = 0; k < a.len; ++k) arr_of[a.first + k] = i;
    }

    // Dead code: drop writes to plain temps nobody reads (iterate for chains).
    Vec<uint8_t> read;
    if (!read.resize(nt)) return fail("out of memory");
    for (int pass = 0; pass < 16; ++pass) {
        for (uint8_t& r : read) r = 0;
        for (const Inst& in : m.code)
            for_temp_reads(in, [&](uint32_t t, bool rel) {
                if (t >= nt) return;
                if (rel && arr_of[t] != kNo) {
                    const TempArray& a = m.arrays[arr_of[t]];
                    for (uint32_t k = 0; k < a.len; ++k) read[a.first + k] = 1;
                } else {
                    read[t] = 1;
                }
            });
        size_t o = 0;
        for (size_t i = 0; i < m.code.size(); ++i) {
            const Inst& in = m.code[i];
            const bool atom = in.op == Op::kAtomG || in.op == Op::kAtomS || in.op == Op::kAtomImg;
            const bool dead = op_info(in.op).cls != OpClass::kCtl && !atom && in.dst.file == File::kTemp && in.dst.rel == kNoRel &&
                              in.dst.index < nt && arr_of[in.dst.index] == kNo && !read[in.dst.index];
            if (!dead) m.code[o++] = in;
        }
        const bool changed = o != m.code.size();
        m.code.resize(o);
        if (!changed) break;
    }

    // Loop nesting over code positions.
    const uint32_t n = static_cast<uint32_t>(m.code.size());
    Vec<Loop> loops;
    Vec<uint32_t> lp, stack;
    if (!lp.resize(n + 1)) return fail("out of memory");
    for (uint32_t i = 0; i < n; ++i) {
        const Op op = m.code[i].op;
        if (op == Op::kLoop) {
            loops.push({i, kNo, stack.empty() ? kNo : stack.back()});
            stack.push(static_cast<uint32_t>(loops.size() - 1));
        }
        lp[i] = stack.empty() ? kNo : stack.back();
        if (op == Op::kEndLoop) {
            if (stack.empty()) return fail("unbalanced loop");
            loops[stack.back()].end = i;
            stack.pop();
        }
    }
    if (!stack.empty() || loops.failed() || stack.failed()) return fail("unbalanced loop");

    // Live intervals in instruction order; reads of an instruction precede its write.
    Vec<uint32_t> first, last;
    Vec<uint8_t> first_read;
    if (!first.resize(nt) || !last.resize(nt) || !first_read.resize(nt)) return fail("out of memory");
    for (uint32_t t = 0; t < nt; ++t) first[t] = kNo, last[t] = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const Inst& in = m.code[i];
        for_temp_reads(in, [&](uint32_t t, bool) {
            if (t >= nt || arr_of[t] != kNo) return;
            if (first[t] == kNo) first[t] = i, first_read[t] = 1;
            last[t] = i;
        });
        if (in.dst.file == File::kTemp && in.dst.index < nt && arr_of[in.dst.index] == kNo) {
            const uint32_t t = in.dst.index;
            if (first[t] == kNo) first[t] = i;
            last[t] = i;
        }
    }
    for (uint32_t t = 0; t < nt; ++t) {
        if (first[t] == kNo) continue;
        uint32_t s = first[t], e = last[t];
        if ((t < var_class.size() && var_class[t]) || first_read[t]) {
            // Possibly live around a back edge: cover every enclosing loop.
            const uint32_t ends[2] = {first[t], last[t]};
            for (uint32_t p : ends)
                for (uint32_t l = lp[p]; l != kNo; l = loops[l].parent) {
                    if (loops[l].start < s) s = loops[l].start;
                    if (loops[l].end > e) e = loops[l].end;
                }
        } else {
            for (uint32_t l = lp[last[t]]; l != kNo && loops[l].start > s; l = loops[l].parent)
                if (loops[l].end > e) e = loops[l].end;
        }
        first[t] = s, last[t] = e;
    }

    // Arrays first (overlapping ones merged), then linear scan over the plain temps.
    Vec<uint32_t> amap;
    if (!amap.resize(m.arrays.size())) return fail("out of memory");
    Vec<TempArray> narr;
    uint32_t next = 0;
    for (uint32_t i = 0; i < m.arrays.size(); ++i) {
        const TempArray a = m.arrays[i];
        bool merged = false;
        for (uint32_t k = 0; k < i && !merged; ++k) {
            const TempArray b = m.arrays[k];
            if (a.first >= b.first && a.first + a.len <= b.first + b.len) {
                amap[i] = amap[k] + (a.first - b.first);
                merged = true;
            }
        }
        if (merged) continue;
        amap[i] = next;
        narr.push({next, a.len});
        next += a.len;
    }
    Vec<uint32_t> map, shead, ehead, snext, enext, freel;
    if (!map.resize(nt) || !shead.resize(n + 1) || !ehead.resize(n + 1) || !snext.resize(nt) || !enext.resize(nt))
        return fail("out of memory");
    for (uint32_t& h : shead) h = kNo;
    for (uint32_t& h : ehead) h = kNo;
    for (uint32_t t = nt; t-- > 0;) {
        map[t] = kNo;
        if (first[t] == kNo) continue;
        snext[t] = shead[first[t]], shead[first[t]] = t;
        enext[t] = ehead[last[t]], ehead[last[t]] = t;
    }
    const uint32_t abase = next;
    uint32_t regs = 0;
    for (uint32_t i = 0; i < n; ++i) {
        for (uint32_t t = shead[i]; t != kNo; t = snext[t]) {
            if (!freel.empty()) map[t] = freel.back(), freel.pop();
            else map[t] = regs++;
        }
        for (uint32_t t = ehead[i]; t != kNo; t = enext[t]) freel.push(map[t]);
    }
    if (freel.failed() || narr.failed()) return fail("out of memory");
    auto remap = [&](uint32_t t) -> uint32_t {
        if (t >= nt) return t;
        if (arr_of[t] != kNo) {
            const uint32_t a = arr_of[t];
            return amap[a] + (t - m.arrays[a].first);
        }
        return map[t] == kNo ? abase : abase + map[t];
    };
    for (Inst& in : m.code) {
        const uint8_t ns = op_info(in.op).srcs;
        for (uint8_t i = 0; i < 3; ++i) {
            Src& s = in.src[i];
            if (i >= ns && !(in.op == Op::kKill && i == 0)) continue;
            if (s.rel != kNoRel) s.rel = remap(s.rel);
            if (s.file == File::kTemp) s.index = remap(s.index);
        }
        if (in.dst.rel != kNoRel) in.dst.rel = remap(in.dst.rel);
        if (in.dst.file == File::kTemp) in.dst.index = remap(in.dst.index);
    }
    m.arrays = static_cast<Vec<TempArray>&&>(narr);
    m.temps = abase + regs;
    if (!m.temps && !m.code.empty()) m.temps = 0;
    return true;
}

} // namespace gpu::shader::spv
