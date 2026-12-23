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
    // Copy hints: a register whose elements are each set once, by a plain mov from a scalar that dies there, may take
    // the scalars of those sources, so the copies become moves to themselves
    struct Hint {
        uint32_t src, dst, elem;
        int32_t pos; // the use of src by the mov
    };
    gpu::Vec<uint32_t> hfirst, defs; // defs: two bits per element, 1 = set once by a copy
    gpu::Vec<Hint> hints;
    gpu::Vec<uint32_t> as_src; // the hint whose source a scalar is
    if (!hfirst.resize(nv + 1) || !defs.resize(nv) || !as_src.resize(nv)) return fail("ir3: out of memory");
    for (uint32_t& x : as_src) x = kNoV;
    for (uint32_t r = 0; r <= nv; ++r) hfirst[r] = 0;
    for (uint32_t r = 0; r < nv; ++r) defs[r] = 0;
    // Wide IR variables have partial defs that keep the rest
    auto hintable = [&](uint32_t r) { return p.vregs[r].fixed == kNoV && (p.vregs[r].width == 1 || !p.vregs[r].var); };
    auto copy = [&](const VInst& v) {
        const Opnd& d = v.d;
        const Opnd& a = v.s[0];
        return v.kind == VInst::kOp && v.in.op == Op::kMov && d.k == K::kV && a.k == K::kV && !d.half && !a.half &&
               !a.neg && !a.abs && v.in.src_type == v.in.type && !v.in.round && !v.in.sat && !v.in.repeat &&
               p.vregs[a.n].width == 1 && d.off < 16;
    };
    for (uint32_t i = 0; i < n; ++i) {
        const VInst& v = p.code[i];
        if (v.d.k != K::kV) continue;
        if (!hintable(v.d.n)) continue;
        // every element written once, by a copy
        for (uint32_t e = 0; e < 8 && v.d.off + e < 16; ++e)
            if (v.dmask >> e & 1) {
                const uint32_t sh = 2 * (v.d.off + e), now = (defs[v.d.n] >> sh & 3) == 0 && copy(v) ? 1 : 3;
                defs[v.d.n] = (defs[v.d.n] & ~(3u << sh)) | now << sh;
            }
        if (copy(v)) ++hfirst[v.d.n + 1];
    }
    for (uint32_t r = 0; r < nv; ++r) hfirst[r + 1] += hfirst[r];
    if (!hints.resize(hfirst[nv])) return fail("ir3: out of memory");
    {
        gpu::Vec<uint32_t> fill;
        if (!fill.resize(nv)) return fail("ir3: out of memory");
        for (uint32_t r = 0; r < nv; ++r) fill[r] = hfirst[r];
        for (uint32_t i = 0; i < n; ++i) {
            const VInst& v = p.code[i];
            if (v.d.k != K::kV || !hintable(v.d.n) || !copy(v)) continue;
            if (as_src[v.s[0].n] == kNoV) as_src[v.s[0].n] = fill[v.d.n];
            hints[fill[v.d.n]++] = {v.s[0].n, v.d.n, v.d.off, static_cast<int32_t>(2 * i)};
        }
    }
    // Fixed registers first within equal starts: the first pass filled them in before the others
    gpu::Vec<int32_t> busy;
    gpu::Vec<uint32_t> owner;
    if (!busy.resize(kFullScalars) || !owner.resize(kFullScalars)) return fail("ir3: out of memory");
    for (int32_t& x : busy) x = -2;
    for (uint32_t& x : owner) x = kNoV;
    // Element e of r may share scalar s with the hinted source that dies at its copy
    auto shared = [&](uint32_t r, uint32_t e, uint32_t s) {
        if ((defs[r] >> (2 * e) & 3) != 1) return false;
        for (uint32_t h = hfirst[r]; h < hfirst[r + 1]; ++h)
            if (hints[h].elem == e && hints[h].src == owner[s] && end[owner[s]] == hints[h].pos) return true;
        return false;
    };
    uint32_t top = 0;
    for (uint32_t k = 0; k < live; ++k) {
        const uint32_t r = order[k];
        VReg& vr = p.vregs[r];
        const uint32_t limit = vr.limit < max_scalars ? vr.limit : max_scalars;
        uint32_t base = kNoV;
        if (vr.fixed != kNoV) {
            if (vr.fixed + vr.width > max_scalars) return fail("ir3: out of registers");
            for (uint32_t e = 0; e < vr.width; ++e)
                if (busy[vr.fixed + e] >= start[r]) return fail("ir3: internal error: precoloured register taken");
            base = vr.fixed;
        } else {
            uint32_t best = 0;
            for (uint32_t h = hfirst[r]; h < hfirst[r + 1] && vr.width <= 16; ++h) {
                const uint32_t e = hints[h].elem, ps = p.vregs[hints[h].src].phys;
                if (ps == kNoV || ps < e || (ps - e) % vr.align || ps - e + vr.width > limit) continue;
                const uint32_t b = ps - e;
                uint32_t got = 0;
                bool ok = true;
                for (uint32_t k = 0; k < vr.width && ok; ++k) {
                    if (shared(r, k, b + k)) ++got;
                    else ok = busy[b + k] < start[r];
                }
                if (ok && got > best) best = got, base = b;
            }
            // A copy source goes next to the sources of the other elements placed before it
            const uint32_t hs = as_src[r];
            for (uint32_t h = hs == kNoV ? 0 : hfirst[hints[hs].dst]; hs != kNoV && base == kNoV && h < hfirst[hints[hs].dst + 1]; ++h) {
                const uint32_t ps = p.vregs[hints[h].src].phys, e = hints[hs].elem, f = hints[h].elem;
                if (ps == kNoV || hints[h].src == r || ps + e < f) continue;
                const uint32_t want = ps + e - f;
                if (want < limit && want % vr.align == 0 && busy[want] < start[r]) base = want;
            }
            for (uint32_t s = 0; base == kNoV && s + vr.width <= limit; s += vr.align) {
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
        for (uint32_t e = 0; e < vr.width; ++e) busy[base + e] = end[r], owner[base + e] = r;
        if (base + vr.width > top) top = base + vr.width;
    }
    scalars = top;
    return true;
}

} // namespace fb::adreno::ir3::cg
