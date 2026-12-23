// Adreno ir3 code generator: liveness and register allocation
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Each virtual register gets the hull of the positions where it is live, then a linear scan places it at
// the lowest free scalars. There is no spilling: a shader that does not fit fails.

#include "drivers/qcom-adreno/ir3_cg_int.h"

namespace fb::adreno::ir3::cg {

namespace {

bool alu_op(Op op) {
    const uint32_t c = category(op);
    return c >= 1 && c <= 3;
}

// Defs of wide IR arrays are partial and keep the rest of the array alive
bool kills(const Prog& p, const Opnd& d) { return d.k == K::kV && !(p.vregs[d.n].width > 1 && p.vregs[d.n].var); }

template <typename F> void each_use(const VInst& v, F f) {
    for (const Opnd& s : v.s)
        if (s.k == K::kV || s.k == K::kRelV) f(s.n);
    if (v.d.k == K::kRelV) f(v.d.n);
}

struct Live {
    uint32_t words = 0, blocks = 0;
    gpu::Vec<uint32_t> first;         // first instruction of each block
    gpu::Vec<uint32_t> block_of_label;
    gpu::Vec<uint64_t> in, out, gen, kill;
    uint64_t* row(gpu::Vec<uint64_t>& v, uint32_t b) { return v.data() + size_t{b} * words; }
};

bool liveness(const Prog& p, Live& l) {
    const uint32_t n = static_cast<uint32_t>(p.code.size());
    l.words = static_cast<uint32_t>((p.vregs.size() + 63) / 64);
    l.first.clear();
    if (!l.block_of_label.resize(p.labels)) return false;
    for (uint32_t i = 0; i < n; ++i) {
        const VInst& v = p.code[i];
        const bool starts = i == 0 || v.kind == VInst::kLabel || p.code[i - 1].kind == VInst::kBr ||
                            p.code[i - 1].kind == VInst::kJump || p.code[i - 1].kind == VInst::kEnd;
        if (starts && !l.first.push(i)) return false;
        if (v.kind == VInst::kLabel) l.block_of_label[v.label] = static_cast<uint32_t>(l.first.size() - 1);
    }
    l.blocks = static_cast<uint32_t>(l.first.size());
    const size_t total = size_t{l.blocks} * l.words;
    if (!l.in.resize(total) || !l.out.resize(total) || !l.gen.resize(total) || !l.kill.resize(total)) return false;
    for (size_t i = 0; i < total; ++i) l.in[i] = l.out[i] = l.gen[i] = l.kill[i] = 0;
    for (uint32_t b = 0; b < l.blocks; ++b) {
        const uint32_t e = b + 1 < l.blocks ? l.first[b + 1] : n;
        uint64_t* g = l.row(l.gen, b);
        uint64_t* k = l.row(l.kill, b);
        for (uint32_t i = l.first[b]; i < e; ++i) {
            const VInst& v = p.code[i];
            each_use(v, [&](uint32_t r) {
                if (!(k[r / 64] >> (r % 64) & 1)) g[r / 64] |= uint64_t{1} << (r % 64);
            });
            if (kills(p, v.d)) k[v.d.n / 64] |= uint64_t{1} << (v.d.n % 64);
        }
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = l.blocks; b-- > 0;) {
            const uint32_t e = b + 1 < l.blocks ? l.first[b + 1] : n;
            const VInst& last = p.code[e - 1];
            uint32_t succ[2], ns = 0;
            if (last.kind == VInst::kBr || last.kind == VInst::kJump) succ[ns++] = l.block_of_label[last.label];
            if (last.kind != VInst::kJump && last.kind != VInst::kEnd && b + 1 < l.blocks) succ[ns++] = b + 1;
            uint64_t* o = l.row(l.out, b);
            uint64_t* in = l.row(l.in, b);
            const uint64_t* g = l.row(l.gen, b);
            const uint64_t* k = l.row(l.kill, b);
            for (uint32_t w = 0; w < l.words; ++w) {
                uint64_t x = 0;
                for (uint32_t s = 0; s < ns; ++s) x |= l.in[size_t{succ[s]} * l.words + w];
                const uint64_t y = g[w] | (x & ~k[w]);
                if (x != o[w] || y != in[w]) changed = true;
                o[w] = x, in[w] = y;
            }
        }
    }
    return true;
}

} // namespace

bool allocate(Prog& p, uint32_t max_scalars, uint32_t& scalars, const char** err) {
    auto fail = [&](const char* e) {
        *err = e;
        return false;
    };
    Live l;
    if (!liveness(p, l)) return fail("ir3: out of memory");
    // Variables read before any write start as 0, as in the reference interpreter
    {
        gpu::Vec<VInst> init;
        const uint64_t* in0 = l.row(l.in, 0);
        for (uint32_t r = 0; r < p.vregs.size(); ++r) {
            if (!(in0[r / 64] >> (r % 64) & 1)) continue;
            if (!p.vregs[r].var) {
                if (p.vregs[r].fixed == kNoV) return fail("ir3: internal error: value read before it is set");
                continue;
            }
            for (uint32_t e = 0; e < p.vregs[r].width; ++e) {
                VInst v;
                v.in.op = Op::kMov;
                v.d = V(r, e), v.s[0] = I(0);
                if (!init.push(v)) return fail("ir3: out of memory");
            }
        }
        if (!init.empty()) {
            gpu::Vec<VInst> code;
            if (!code.reserve(init.size() + p.code.size()) || !code.append(init.data(), init.size()) ||
                !code.append(p.code.data(), p.code.size()))
                return fail("ir3: out of memory");
            p.code.swap(code);
            if (!liveness(p, l)) return fail("ir3: out of memory");
        }
    }
    const uint32_t nv = static_cast<uint32_t>(p.vregs.size());
    const int32_t kEmpty = 0x7fffffff;
    gpu::Vec<int32_t> start, end;
    if (!start.resize(nv) || !end.resize(nv)) return fail("ir3: out of memory");
    for (uint32_t r = 0; r < nv; ++r) start[r] = kEmpty, end[r] = -1;
    auto touch = [&](uint32_t r, int32_t pos) {
        if (pos < start[r]) start[r] = pos;
        if (pos > end[r]) end[r] = pos;
    };
    const uint32_t n = static_cast<uint32_t>(p.code.size());
    for (uint32_t b = 0; b < l.blocks; ++b) {
        const uint32_t f = l.first[b], e = b + 1 < l.blocks ? l.first[b + 1] : n;
        const uint64_t* in = l.row(l.in, b);
        const uint64_t* out = l.row(l.out, b);
        for (uint32_t r = 0; r < nv; ++r) {
            if (in[r / 64] >> (r % 64) & 1) touch(r, static_cast<int32_t>(2 * f));
            if (out[r / 64] >> (r % 64) & 1) touch(r, static_cast<int32_t>(2 * e - 1));
        }
    }
    for (uint32_t i = 0; i < n; ++i) {
        const VInst& v = p.code[i];
        // ALU sources are read before the result is written and may share its register
        const int32_t use = static_cast<int32_t>(2 * i + (alu_op(v.in.op) && v.kind == VInst::kOp ? 0 : 1));
        each_use(v, [&](uint32_t r) { touch(r, use); });
        if (v.d.k == K::kV || v.d.k == K::kRelV) touch(v.d.n, static_cast<int32_t>(2 * i + 1));
    }
    // Precoloured registers are live from the start
    for (uint32_t r = 0; r < nv; ++r)
        if (p.vregs[r].fixed != kNoV && end[r] >= 0) start[r] = -1;
    // Counting sort by start
    const uint32_t npos = 2 * n + 2;
    gpu::Vec<uint32_t> bucket, order;
    if (!bucket.resize(npos + 1) || !order.resize(nv)) return fail("ir3: out of memory");
    for (uint32_t& x : bucket) x = 0;
    uint32_t live = 0;
    for (uint32_t r = 0; r < nv; ++r)
        if (end[r] >= 0) ++bucket[static_cast<uint32_t>(start[r] + 1)], ++live;
    for (uint32_t i = 0, sum = 0; i <= npos; ++i) {
        const uint32_t c = bucket[i];
        bucket[i] = sum, sum += c;
    }
    for (uint32_t pass = 0; pass < 2; ++pass)
        for (uint32_t r = 0; r < nv; ++r)
            if (end[r] >= 0 && (p.vregs[r].fixed != kNoV) == (pass == 0)) order[bucket[static_cast<uint32_t>(start[r] + 1)]++] = r;
    // Fixed registers first within equal starts: the first pass filled them in before the others
    gpu::Vec<int32_t> busy;
    if (!busy.resize(kFullScalars)) return fail("ir3: out of memory");
    for (int32_t& x : busy) x = -2;
    uint32_t top = 0;
    for (uint32_t k = 0; k < live; ++k) {
        const uint32_t r = order[k];
        VReg& vr = p.vregs[r];
        const uint32_t limit = vr.limit < max_scalars ? vr.limit : max_scalars;
        uint32_t base = kNoV;
        if (vr.fixed != kNoV) {
            if (vr.fixed >= max_scalars) return fail("ir3: out of registers");
            if (busy[vr.fixed] >= start[r]) return fail("ir3: internal error: precoloured register taken");
            base = vr.fixed;
        } else {
            for (uint32_t s = 0; s + vr.width <= limit; s += vr.align) {
                bool ok = true;
                for (uint32_t e = 0; e < vr.width && ok; ++e) ok = busy[s + e] < start[r];
                if (ok) {
                    base = s;
                    break;
                }
            }
        }
        if (base == kNoV) return fail("ir3: out of registers");
        vr.phys = base;
        for (uint32_t e = 0; e < vr.width; ++e) busy[base + e] = end[r];
        if (base + vr.width > top) top = base + vr.width;
    }
    scalars = top;
    return true;
}

} // namespace fb::adreno::ir3::cg
