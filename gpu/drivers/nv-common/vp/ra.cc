// NV40-format vertex program compiler: liveness and register allocation into the 32 temps
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-common/vp/lir.h"

// Liveness per register component over the branch graph, an interference graph of registers whose components
// overlap in time, and Chaitin-Briggs colouring with 32 colours biased towards the registers moves connect.
// There is no memory to spill to: a program that needs more temps fails.
namespace fb::nv::vp::lir {
namespace {

using gpu::Vec;

struct Sets {
    uint32_t w = 0;
    Vec<uint64_t> bits;
    uint64_t* at(uint32_t i) { return bits.data() + size_t(i) * w; }
};

void set(uint64_t* s, uint32_t b) { s[b / 64] |= 1ull << (b % 64); }
void clr(uint64_t* s, uint32_t b) { s[b / 64] &= ~(1ull << (b % 64)); }
bool has(const uint64_t* s, uint32_t b) { return s[b / 64] >> (b % 64) & 1; }

// Calls f(register, component mask) for the reads of x, partial writes included
template <class F> void reads(const Inst& x, F f) {
    for (uint32_t k = 0; k < 3; ++k)
        if (x.s[k].file == File::kReg) {
            const uint8_t m = comps(x.s[k], need(x, k));
            if (m) f(x.s[k].index, m);
        }
    if (writes_reg(x) && x.partial) f(x.dst, x.mask);
}

} // namespace

bool allocate(Code& code, uint32_t temps, const char** why) {
    const uint32_t n = code.regs, ni = static_cast<uint32_t>(code.insts.size());
    const uint32_t w = (n * 4 + 63) / 64;
    // Blocks start at labels and after branches
    Vec<uint32_t> start, block_of_label;
    if (!block_of_label.resize(code.labels)) return *why = "out of memory", false;
    for (uint32_t i = 0; i < ni; ++i) {
        const Inst& x = code.insts[i];
        const bool begins = i == 0 || x.kind == Kind::kLabel || code.insts[i - 1].kind == Kind::kBra;
        if (begins && (start.empty() || start.back() != i)) start.push(i);
        if (x.kind == Kind::kLabel) block_of_label[x.label] = static_cast<uint32_t>(start.size() - 1);
    }
    const uint32_t nb = static_cast<uint32_t>(start.size());
    start.push(ni);
    Sets use, def, in, out;
    Sets* all[] = {&use, &def, &in, &out};
    for (Sets* s : all) {
        s->w = w;
        if (!s->bits.resize(size_t(nb) * w)) return *why = "out of memory", false;
    }
    for (uint32_t b = 0; b < nb; ++b)
        for (uint32_t i = start[b]; i < start[b + 1]; ++i) {
            const Inst& x = code.insts[i];
            reads(x, [&](uint32_t r, uint8_t m) {
                for (uint32_t c = 0; c < 4; ++c)
                    if ((m >> c & 1) && !has(def.at(b), r * 4 + c)) set(use.at(b), r * 4 + c);
            });
            if (writes_reg(x) && !x.partial)
                for (uint32_t c = 0; c < 4; ++c)
                    if (x.mask >> c & 1) set(def.at(b), x.dst * 4 + c);
        }
    auto succs = [&](uint32_t b, uint32_t* s) {
        const Inst& last = code.insts[start[b + 1] - 1];
        uint32_t k = 0;
        if (last.kind == Kind::kBra) {
            s[k++] = block_of_label[last.label];
            if (last.cond != isa::kTr && b + 1 < nb) s[k++] = b + 1;
        } else if (b + 1 < nb) {
            s[k++] = b + 1;
        }
        return k;
    };
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = nb; b--;) {
            uint32_t s[2];
            const uint32_t k = succs(b, s);
            uint64_t* o = out.at(b);
            uint64_t* li = in.at(b);
            for (uint32_t j = 0; j < w; ++j) {
                uint64_t v = 0;
                for (uint32_t q = 0; q < k; ++q) v |= in.at(s[q])[j];
                o[j] = v;
                const uint64_t nv = use.at(b)[j] | (v & ~def.at(b)[j]);
                if (nv != li[j]) li[j] = nv, changed = true;
            }
        }
    }
    for (uint32_t j = 0; j < w; ++j)
        if (nb && in.at(0)[j]) return *why = "vertex program reads a value before writing it (compiler error)", false;
    // Interference: a write conflicts with every other register live after it on the same component
    Vec<uint64_t> adj, live;
    const uint32_t aw = (n + 63) / 64;
    if (!adj.resize(size_t(n) * aw) || !live.resize(w)) return *why = "out of memory", false;
    Vec<uint8_t> seen;
    Vec<uint32_t> partner;
    if (!seen.resize(n) || !partner.resize(n)) return *why = "out of memory", false;
    for (uint32_t& p : partner) p = kNone;
    auto edge = [&](uint32_t a, uint32_t b) {
        set(&adj[size_t(a) * aw], b);
        set(&adj[size_t(b) * aw], a);
    };
    for (uint32_t b = 0; b < nb; ++b) {
        for (uint32_t j = 0; j < w; ++j) live[j] = out.at(b)[j];
        for (uint32_t i = start[b + 1]; i-- > start[b];) {
            const Inst& x = code.insts[i];
            if (writes_reg(x)) {
                seen[x.dst] = 1;
                for (uint32_t j = 0; j < w; ++j)
                    for (uint64_t v = live[j]; v; v &= v - 1) {
                        const uint32_t bit = j * 64 + static_cast<uint32_t>(__builtin_ctzll(v));
                        if ((x.mask >> (bit & 3) & 1) && bit / 4 != x.dst) edge(x.dst, bit / 4);
                    }
                if (!x.partial)
                    for (uint32_t c = 0; c < 4; ++c)
                        if (x.mask >> c & 1) clr(live.data(), x.dst * 4 + c);
                if (x.kind == Kind::kVec && x.op == isa::kVMov && x.s[0].file == File::kReg && !x.pred && !x.sat &&
                    !x.s[0].neg && !x.s[0].abs) {
                    if (partner[x.dst] == kNone) partner[x.dst] = x.s[0].index;
                    if (partner[x.s[0].index] == kNone) partner[x.s[0].index] = x.dst;
                }
            }
            reads(x, [&](uint32_t r, uint8_t m) {
                seen[r] = 1;
                for (uint32_t c = 0; c < 4; ++c)
                    if (m >> c & 1) set(live.data(), r * 4 + c);
            });
        }
    }
    // Simplify, then colour in reverse order
    Vec<uint32_t> degree, stack, color;
    Vec<uint8_t> removed;
    if (!degree.resize(n) || !color.resize(n) || !removed.resize(n)) return *why = "out of memory", false;
    uint32_t left = 0;
    for (uint32_t r = 0; r < n; ++r) {
        for (uint32_t j = 0; j < aw; ++j) degree[r] += static_cast<uint32_t>(__builtin_popcountll(adj[size_t(r) * aw + j]));
        if (seen[r]) ++left;
        else removed[r] = 1;
    }
    while (left) {
        uint32_t pick = kNone;
        for (uint32_t r = 0; r < n; ++r)
            if (!removed[r] && (pick == kNone || degree[r] < degree[pick])) pick = r;
        removed[pick] = 1, --left;
        stack.push(pick);
        for (uint32_t j = 0; j < aw; ++j)
            for (uint64_t v = adj[size_t(pick) * aw + j]; v; v &= v - 1) --degree[j * 64 + static_cast<uint32_t>(__builtin_ctzll(v))];
    }
    for (uint32_t& c : color) c = kNone;
    while (!stack.empty()) {
        const uint32_t r = stack.back();
        stack.pop();
        uint32_t busy = temps < 32 ? ~((1u << temps) - 1) : 0;
        for (uint32_t j = 0; j < aw; ++j)
            for (uint64_t v = adj[size_t(r) * aw + j]; v; v &= v - 1) {
                const uint32_t o = j * 64 + static_cast<uint32_t>(__builtin_ctzll(v));
                if (color[o] != kNone) busy |= 1u << color[o];
            }
        if (busy == 0xffffffffu) return *why = "out of vertex shader temporaries", false;
        const uint32_t p = partner[r];
        color[r] = p != kNone && color[p] != kNone && !(busy >> color[p] & 1) ? color[p]
                                                                               : static_cast<uint32_t>(__builtin_ctz(~busy));
    }
    for (Inst& x : code.insts) {
        for (Opnd& o : x.s)
            if (o.file == File::kReg) {
                if (color[o.index] == kNone) o = Opnd{};
                else o.index = color[o.index];
            }
        if (writes_reg(x)) x.dst = color[x.dst];
    }
    code.regs = kTemps;
    return true;
}

} // namespace fb::nv::vp::lir
