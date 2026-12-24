// Apple AGX shader compiler: liveness, register allocation and encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/cg_lir.h"

namespace fb::apple_agx::cg {
namespace {

using gpu::Vec;

// Bit rows of all blocks in one array: row b of a set is words [b * stride, (b + 1) * stride)
struct BitRows {
    Vec<uint64_t> w;
    size_t stride = 0;
    bool init(size_t rows, size_t bits) {
        stride = (bits + 63) / 64;
        return w.resize(rows * stride);
    }
    uint64_t* row(size_t b) { return w.data() + b * stride; }
    const uint64_t* row(size_t b) const { return w.data() + b * stride; }
    void set(size_t b, uint32_t i) { row(b)[i >> 6] |= 1ull << (i & 63); }
    bool get(size_t b, uint32_t i) const { return row(b)[i >> 6] >> (i & 63) & 1; }
    template <class F> void each(size_t b, F f) const {
        const uint64_t* r = row(b);
        for (size_t k = 0; k < stride; ++k)
            for (uint64_t x = r[k]; x; x &= x - 1) f(static_cast<uint32_t>(k * 64 + static_cast<uint32_t>(__builtin_ctzll(x))));
    }
};

bool tuple_def(const LInst& i) {
    return i.op == LOp::kLoad || i.op == LOp::kTex || i.op == LOp::kLdTile || i.op == LOp::kIter || i.op == LOp::kLdcf ||
           i.d64;
}

// Sources read as a whole register group
bool group_src(const LInst& i, uint32_t k) {
    if (i.op == LOp::kTex) return k < 3;
    if (i.op == LOp::kAtomic) return k == 0 || k == 2;
    if (i.op == LOp::kLocalAtomic) return k == 1;
    if (i.op == LOp::kImgStore) return k < 2;
    return k == 0 && (i.op == LOp::kStTile || i.op == LOp::kLoad || i.op == LOp::kStore);
}

template <class F> void members(const Lir& L, uint32_t v, F f) {
    const uint32_t g = L.vregs[v].group;
    if (g == kNoV) return f(v);
    for (uint32_t k = 0; k < L.groups[g].n; ++k) f(L.groups[g].first + k);
}

template <class F> void defs(const Lir& L, const LInst& i, F f) {
    if (i.d == kNoV) return;
    if (tuple_def(i)) members(L, i.d, f);
    else f(i.d);
}

template <class F> void uses(const Lir& L, const LInst& i, F f) {
    for (uint32_t k = 0; k < 4; ++k) {
        const Opd& o = i.s[k];
        if (o.k != Opd::K::kV && o.k != Opd::K::kV16) continue;
        if (group_src(i, k)) members(L, o.v, f);
        else f(o.v);
    }
}

struct Ra {
    Lir& L;
    Program& out;
    const char* why = nullptr;
    uint32_t n = 0, nv = 0;
    Vec<uint32_t> succ_a, succ_b; // per instruction, kNoV when absent
    Vec<uint32_t> block_of, bfirst, blast;
    BitRows use, def, live_in, live_out;
    Vec<uint32_t> start, end, phys;
    uint32_t fail_at = kNoV, fail_n = 0; // allocation ran out of registers at this instruction for fail_n of them

    Ra(Lir& l, Program& o) : L(l), out(o) {}
    bool fail(const char* w) {
        if (!why) why = w;
        return false;
    }

    // Successors in the control flow of one lane
    bool cfg() {
        Vec<uint32_t> stk, match, else_of, loop_of;
        if (!succ_a.resize(n) || !succ_b.resize(n) || !match.resize(n) || !else_of.resize(n) || !loop_of.resize(n))
            return fail("out of memory");
        for (uint32_t i = 0; i < n; ++i) match[i] = else_of[i] = loop_of[i] = succ_b[i] = kNoV;
        for (uint32_t i = 0; i < n; ++i) {
            switch (L.code[i].op) {
            case LOp::kIf: case LOp::kLoop:
                if (!stk.push(i)) return fail("out of memory");
                break;
            case LOp::kElse:
                if (!stk.size()) return fail("unbalanced control flow");
                else_of[stk.back()] = i;
                break;
            case LOp::kEndIf: case LOp::kEndLoop: {
                if (!stk.size()) return fail("unbalanced control flow");
                const uint32_t f = stk.back();
                stk.pop();
                match[f] = i;
                if (L.code[i].op == LOp::kEndLoop) match[i] = f;
                else if (else_of[f] != kNoV) match[else_of[f]] = i;
                break;
            }
            case LOp::kBreak: case LOp::kCont:
                for (size_t k = stk.size(); k-- > 0;)
                    if (L.code[stk[k]].op == LOp::kLoop) {
                        loop_of[i] = stk[k];
                        break;
                    }
                if (loop_of[i] == kNoV) return fail("break outside a loop");
                break;
            default: break;
            }
        }
        if (stk.size()) return fail("unbalanced control flow");
        for (uint32_t i = 0; i < n; ++i) {
            succ_a[i] = i + 1 < n ? i + 1 : kNoV;
            switch (L.code[i].op) {
            case LOp::kIf: succ_b[i] = else_of[i] != kNoV ? else_of[i] : match[i]; break;
            case LOp::kElse: succ_b[i] = match[i]; break;
            case LOp::kEndLoop: succ_b[i] = match[i] + 1; break;
            case LOp::kBreak: succ_b[i] = match[loop_of[i]] + 1; break;
            case LOp::kCont: succ_b[i] = match[loop_of[i]]; break;
            case LOp::kExit: succ_b[i] = L.end_at; break;
            case LOp::kStop: succ_a[i] = kNoV; break;
            default: break;
            }
        }
        return true;
    }

    bool blocks() {
        Vec<uint8_t> leader;
        if (!leader.resize(n + 1) || !block_of.resize(n)) return fail("out of memory");
        leader[0] = 1;
        for (uint32_t i = 0; i < n; ++i)
            if (succ_b[i] != kNoV) {
                leader[succ_b[i]] = 1;
                leader[i + 1] = 1;
            }
        for (uint32_t i = 0; i < n; ++i) {
            if (leader[i]) {
                if (bfirst.size() && !blast.push(i - 1)) return fail("out of memory");
                if (!bfirst.push(i)) return fail("out of memory");
            }
            block_of[i] = static_cast<uint32_t>(bfirst.size() - 1);
        }
        if (!blast.push(n - 1)) return fail("out of memory");
        return true;
    }

    bool liveness() {
        const size_t nb = bfirst.size();
        if (!use.init(nb, nv) || !def.init(nb, nv) || !live_in.init(nb, nv) || !live_out.init(nb, nv)) return fail("out of memory");
        for (size_t b = 0; b < nb; ++b)
            for (uint32_t i = bfirst[b]; i <= blast[b]; ++i) {
                uses(L, L.code[i], [&](uint32_t v) {
                    if (!def.get(b, v)) use.set(b, v);
                });
                defs(L, L.code[i], [&](uint32_t v) { def.set(b, v); });
            }
        const size_t W = use.stride;
        for (bool changed = true; changed;) {
            changed = false;
            for (size_t b = nb; b-- > 0;) {
                uint64_t* lo = live_out.row(b);
                auto join = [&](uint32_t s) {
                    if (s == kNoV) return;
                    const uint64_t* li = live_in.row(block_of[s]);
                    for (size_t k = 0; k < W; ++k) lo[k] |= li[k];
                };
                join(succ_a[blast[b]]);
                join(succ_b[blast[b]]);
                uint64_t* li = live_in.row(b);
                const uint64_t *u = use.row(b), *d = def.row(b);
                for (size_t k = 0; k < W; ++k) {
                    const uint64_t v = u[k] | (lo[k] & ~d[k]);
                    if (v != li[k]) li[k] = v, changed = true;
                }
            }
        }
        return true;
    }

    // Live interval of each register: the instructions where it is live, read or written
    bool intervals() {
        if (!start.resize(nv) || !end.resize(nv)) return fail("out of memory");
        for (uint32_t v = 0; v < nv; ++v) start[v] = kNoV, end[v] = 0;
        auto at = [&](uint32_t v, uint32_t i) {
            if (i < start[v]) start[v] = i;
            if (i > end[v]) end[v] = i;
        };
        for (size_t b = 0; b < bfirst.size(); ++b) {
            live_in.each(b, [&](uint32_t v) { at(v, bfirst[b]); });
            live_out.each(b, [&](uint32_t v) { at(v, blast[b]); });
        }
        for (uint32_t i = 0; i < n; ++i) {
            uses(L, L.code[i], [&](uint32_t v) { at(v, i); });
            defs(L, L.code[i], [&](uint32_t v) { at(v, i); });
        }
        return true;
    }

    // Linear scan over r1-r127 in order of interval start; registers of a group are consecutive
    bool allocate() {
        struct Unit {
            uint32_t first, n, s, e;
        };
        Vec<Unit> units;
        Vec<uint8_t> seen;
        if (!phys.resize(nv) || !seen.resize(L.groups.size())) return fail("out of memory");
        for (uint32_t v = 0; v < nv; ++v) {
            phys[v] = 0;
            const uint32_t g = L.vregs[v].group;
            if (g == kNoV) {
                if (start[v] != kNoV && !units.push({v, 1, start[v], end[v]})) return fail("out of memory");
                continue;
            }
            if (seen[g]) continue;
            seen[g] = 1;
            Unit u{L.groups[g].first, L.groups[g].n, kNoV, 0};
            for (uint32_t k = 0; k < u.n; ++k) {
                const uint32_t m = u.first + k;
                if (start[m] == kNoV) continue;
                if (start[m] < u.s) u.s = start[m];
                if (end[m] > u.e) u.e = end[m];
            }
            if (u.s != kNoV && !units.push(u)) return fail("out of memory");
        }
        // counting sort by start
        Vec<uint32_t> cnt, order;
        if (!cnt.resize(n + 1) || !order.resize(units.size())) return fail("out of memory");
        for (const Unit& u : units) ++cnt[u.s + 1];
        for (uint32_t i = 0; i < n; ++i) cnt[i + 1] += cnt[i];
        for (uint32_t k = 0; k < units.size(); ++k) order[cnt[units[k].s]++] = k;
        int64_t busy[isa::kGprs];
        for (int64_t& b : busy) b = -1;
        uint32_t top = 1;
        for (uint32_t k : order) {
            const Unit& u = units[k];
            const bool fixed = u.s < L.fixed_until;
            uint32_t r = 1;
            for (; r + u.n <= isa::kGprs; ++r) {
                bool ok = true;
                for (uint32_t j = r; j < r + u.n && ok; ++j)
                    ok = busy[j] < static_cast<int64_t>(u.s) && !(fixed && (j == kVsVertexIdReg || j == kVsInstanceIdReg));
                if (ok) break;
            }
            if (r + u.n > isa::kGprs) {
                fail_at = u.s, fail_n = u.n;
                return fail("register pressure beyond 127 registers");
            }
            for (uint32_t j = 0; j < u.n; ++j) {
                busy[r + j] = u.e;
                phys[u.first + j] = r + j;
            }
            if (r + u.n > top) top = r + u.n;
        }
        out.gprs = out.stage == gpu::shader::Stage::kVertex && top < kVsInstanceIdReg + 1 ? kVsInstanceIdReg + 1 : top;
        return true;
    }

    isa::Src src(const Opd& o) const {
        isa::Src s;
        switch (o.k) {
        case Opd::K::kV: s = isa::r32(phys[o.v]); break;
        case Opd::K::kV16: s = isa::r16(phys[o.v] * 2); break;
        case Opd::K::kU: s = isa::u32(o.v); break;
        case Opd::K::kImm: s = isa::imm8(o.v); break;
        case Opd::K::kPhys: s = isa::r32(o.v); break;
        case Opd::K::kNone: s = isa::imm8(0); break;
        }
        s.abs = o.abs, s.neg = o.neg, s.sx = o.sx;
        return s;
    }
    // 64-bit address: a uniform pair or a register pair group
    isa::Src base64(const Opd& o) const { return o.k == Opd::K::kV ? isa::r64(phys[o.v]) : isa::u64(o.v); }
    isa::Src samples(const Opd& o) const { return o.k == Opd::K::kNone ? isa::imm8(0xff) : src(o); }
    isa::Dst dst(const LInst& i) const {
        if (i.d16) return isa::d16(phys[i.d] * 2);
        if (i.d64) return isa::d64(phys[i.d]);
        return isa::d32(phys[i.d]);
    }

    bool encode() {
        isa::Emitter e(out.code);
        // agx_compile.c:3415-3418: 40 bytes more than the spill slots, in dwords aligned to 4
        if (L.spill_bytes) {
            out.scratch_dwords = ((L.spill_bytes + 3) / 4 + 10 + 3) & ~3u;
            e.stack_adjust(static_cast<int32_t>(out.scratch_dwords));
        }
        if (L.any_cf) e.mov_imm(isa::d16(0), 0);
        // registers read before any write on some path start as 0, as the IR's temps
        live_in.each(0, [&](uint32_t v) { e.mov_imm(isa::d32(phys[v]), 0); });
        Vec<size_t> loop_top;
        using isa::ICond;
        for (uint32_t k = 0; k < n; ++k) {
            const LInst& i = L.code[k];
            switch (i.op) {
            case LOp::kMov: e.bitop(0xa, dst(i), src(i.s[0]), isa::imm8(0)); break;
            case LOp::kMovImm: e.mov_imm(dst(i), i.aux); break;
            case LOp::kFAdd: e.fadd(dst(i), src(i.s[0]), src(i.s[1]), i.sat); break;
            case LOp::kFMul: e.fmul(dst(i), src(i.s[0]), src(i.s[1]), i.sat); break;
            case LOp::kFMa: e.fmadd(dst(i), src(i.s[0]), src(i.s[1]), src(i.s[2]), i.sat); break;
            case LOp::kFUn: e.funop(static_cast<isa::FUnop>(i.aux), dst(i), src(i.s[0]), i.sat); break;
            case LOp::kIAdd: e.iadd(dst(i), src(i.s[0]), src(i.s[1]), i.aux, i.aux2); break;
            case LOp::kIMad: e.imadd(dst(i), src(i.s[0]), src(i.s[1]), src(i.s[2])); break;
            case LOp::kBitop: e.bitop(static_cast<uint8_t>(i.aux), dst(i), src(i.s[0]), src(i.s[1])); break;
            case LOp::kBfi: e.bfi(dst(i), src(i.s[0]), src(i.s[1]), src(i.s[2]), i.aux); break;
            case LOp::kBfeil: e.bfeil(dst(i), src(i.s[0]), src(i.s[1]), src(i.s[2]), i.aux); break;
            case LOp::kAsr: e.asr(dst(i), src(i.s[0]), src(i.s[1])); break;
            case LOp::kConv: e.convert(static_cast<isa::Conv>(i.aux), dst(i), src(i.s[0]), static_cast<isa::Round>(i.aux2)); break;
            case LOp::kICmpSel:
                e.icmpsel(static_cast<ICond>(i.aux), dst(i), src(i.s[0]), src(i.s[1]), src(i.s[2]), src(i.s[3]));
                break;
            case LOp::kFCmpSel:
                e.fcmpsel(static_cast<isa::FCond>(i.aux), dst(i), src(i.s[0]), src(i.s[1]), src(i.s[2]), src(i.s[3]));
                break;
            case LOp::kGetSr: e.get_sr(dst(i), static_cast<isa::Sr>(i.aux)); break;
            case LOp::kLoad: {
                const bool reg = i.s[1].k == Opd::K::kV;
                const isa::Src off = reg ? src(i.s[1]) : isa::imm16(static_cast<int32_t>(i.aux3));
                e.device_load(static_cast<isa::MemFmt>(i.aux), i.aux2, isa::r32(phys[i.d]), base64(i.s[0]), off, reg, 0, 0);
                break;
            }
            case LOp::kAtomic: {
                const isa::Src r = i.d != kNoV ? isa::r32(phys[i.d]) : isa::Src{};
                e.atomic(static_cast<isa::AtomicOp>(i.aux), r, base64(i.s[0]), src(i.s[1]), true, isa::r32(phys[i.s[2].v]), 0);
                break;
            }
            case LOp::kLocalLoad: e.local_load(1, isa::r32(phys[i.d]), src(i.s[0]), isa::imm16(0)); break;
            case LOp::kLocalStore: e.local_store(1, isa::r32(phys[i.s[1].v]), src(i.s[0]), isa::imm16(0)); break;
            case LOp::kLocalAtomic: {
                const isa::Src r = i.d != kNoV ? isa::r32(phys[i.d]) : isa::Src{};
                e.local_atomic(static_cast<isa::AtomicOp>(i.aux), r, src(i.s[0]), isa::imm16(0), isa::r32(phys[i.s[1].v]));
                break;
            }
            case LOp::kImgStore:
                e.image_write(isa::r32(phys[i.s[0].v]), isa::r32(phys[i.s[1].v]), 0, out.tex_units + 2 * i.aux2 + 1,
                              static_cast<isa::TexDim>(i.aux));
                break;
            case LOp::kBarrier:
                if (i.aux == 0) e.threadgroup_barrier();
                else e.memory_barrier(i.aux >> 8 & 3, i.aux >> 4 & 3, i.aux & 15);
                break;
            case LOp::kStore:
                e.device_store(static_cast<isa::MemFmt>(i.aux), i.aux2, isa::r32(phys[i.s[2].v]), base64(i.s[0]), src(i.s[1]), true, 0, 0);
                break;
            case LOp::kWait: e.wait(i.aux); break;
            case LOp::kIter: e.iter(isa::d32(phys[i.d]), i.aux2, i.aux, i.aux3, kFsCfW); break;
            case LOp::kLdcf: e.ldcf(isa::d32(phys[i.d]), i.aux2, i.aux); break;
            case LOp::kStVar: e.st_var(phys[i.s[0].v], i.aux, i.aux2); break;
            case LOp::kTex: {
                isa::Emitter::Tex t;
                t.load = i.aux >> 8 & 1;
                t.d = isa::d32(phys[i.d]);
                t.mask = i.aux >> 4 & 0xf;
                t.coords = isa::r32(phys[i.s[0].v]);
                t.dim = static_cast<isa::TexDim>(i.aux & 0xf);
                t.lod = static_cast<isa::LodMode>(i.aux >> 12 & 0xf);
                if (i.s[1].k == Opd::K::kV16) t.lod_reg = src(i.s[1]);
                else if (i.s[1].k == Opd::K::kV) t.lod_reg = isa::r32(phys[i.s[1].v]); // gradient group
                t.texture = i.aux2, t.sampler = i.aux3;
                if (i.aux >> 22 & 1) t.texture = out.tex_units + 2 * i.aux2, t.sampler = 0, t.coherent = i.aux >> 23 & 1;
                t.compare = i.aux >> 16 & 1, t.offset = i.aux >> 17 & 1;
                if (t.compare) t.compare_reg = isa::r32(phys[i.s[2].v]);
                else if (t.offset) t.offset_reg = isa::r32(phys[i.s[2].v]);
                t.gather = i.aux >> 18 & 7, t.query_lod = i.aux >> 21 & 1;
                e.texture(t);
                break;
            }
            case LOp::kStTile:
                e.st_tile(static_cast<isa::MemFmt>(i.aux), i.aux2, isa::r32(phys[i.s[0].v]), i.aux3, samples(i.s[1]));
                break;
            case LOp::kLdTile:
                e.ld_tile(static_cast<isa::MemFmt>(i.aux), i.aux2, isa::d32(phys[i.d]), i.aux3, samples(i.s[1]));
                break;
            case LOp::kSampleMask: e.sample_mask(src(i.s[0]), src(i.s[1])); break;
            case LOp::kSpill: e.stack_store(isa::MemFmt::kI32, 1, isa::r32(phys[i.s[0].v]), i.aux); break;
            case LOp::kFill: e.stack_load(isa::MemFmt::kI32, 1, isa::d32(phys[i.d]), i.aux, 0); break;
            case LOp::kZs: e.zs_emit_depth(phys[i.s[0].v]); break;
            case LOp::kDiscard: e.sample_mask(0xff, 0); break;
            case LOp::kWaitPix: e.wait_pix(i.aux, i.aux2); break;
            case LOp::kR0l: e.mov_imm(isa::d16(0), i.aux); break;
            case LOp::kIf: e.if_icmp(isa::inv(ICond::kUeq), src(i.s[0]), isa::imm8(0), 1); break;
            case LOp::kElse: e.else_icmp(ICond::kUeq, isa::imm8(0), isa::imm8(0), 1); break;
            case LOp::kEndIf: e.pop_exec(1); break;
            case LOp::kLoop:
                e.if_fcmp(isa::FCond::kEq, isa::imm8(0), isa::imm8(0), 2);
                if (!loop_top.push(e.pos())) return fail("out of memory");
                break;
            case LOp::kEndLoop: {
                e.while_icmp(ICond::kUeq, isa::imm8(0), isa::imm8(0), 2);
                const size_t j = e.jmp_exec_any();
                e.patch_branch(j, loop_top.back());
                loop_top.pop();
                e.pop_exec(2);
                break;
            }
            case LOp::kPop: e.pop_exec(i.aux); break;
            case LOp::kBreak: case LOp::kCont: case LOp::kExit: break;
            case LOp::kStop:
                e.stop();
                for (int t = 0; t < 8; ++t) e.trap();
                break;
            }
        }
        return !out.code.failed() || fail("out of memory");
    }

    bool run() {
        n = static_cast<uint32_t>(L.code.size());
        nv = static_cast<uint32_t>(L.vregs.size());
        if (!n) return fail("empty program");
        return cfg() && blocks() && liveness() && intervals() && allocate() && encode();
    }
};

// Spilling: when the scan finds no registers, registers live there with the farthest interval end move to stack
// slots. Each def stores after it (async ones after their wait), each use loads into a new register before it, and
// allocation runs again. Groups read as a whole (texture coordinates, tile stores) stay in registers.
struct Spills {
    Vec<uint32_t> slot; // per register: byte offset + 1 once spilled
    Vec<uint8_t> keep;  // per register: stays in a register (spilled ones, spill temporaries)
    bool grow(uint32_t nv) { return slot.resize(nv) && keep.resize(nv); }
};

bool choose(const Lir& L, const Ra& ra, Spills& sp, Vec<uint32_t>& victims, const char*& why) {
    Vec<uint8_t> whole;
    if (!whole.resize(L.groups.size()) || !sp.grow(static_cast<uint32_t>(L.vregs.size()))) return why = "out of memory", false;
    for (const LInst& i : L.code)
        for (uint32_t k = 0; k < 4; ++k)
            if (group_src(i, k) && i.s[k].k == Opd::K::kV && L.vregs[i.s[k].v].group != kNoV) whole[L.vregs[i.s[k].v].group] = 1;
    const uint32_t s = ra.fail_at;
    Vec<uint32_t> cand;
    for (uint32_t v = 0; v < ra.nv; ++v) {
        if (ra.start[v] == kNoV || ra.start[v] > s || ra.end[v] <= s || ra.end[v] - ra.start[v] < 2 || sp.keep[v]) continue;
        const uint32_t g = L.vregs[v].group;
        if (g != kNoV && whole[g]) continue;
        if (!cand.push(v)) return why = "out of memory", false;
    }
    const uint32_t need = ra.fail_n > 4 ? ra.fail_n : 4;
    for (uint32_t k = 0; k < need && cand.size(); ++k) {
        size_t best = 0;
        for (size_t j = 1; j < cand.size(); ++j)
            if (ra.end[cand[j]] > ra.end[cand[best]]) best = j;
        if (!victims.push(cand[best])) return why = "out of memory", false;
        cand[best] = cand.back();
        cand.pop();
    }
    if (!victims.size()) return why = "register pressure beyond 127 registers with nothing left to spill", false;
    return true;
}

bool rewrite(Lir& L, const Ra& ra, Spills& sp, const Vec<uint32_t>& victims, const char*& why) {
    Vec<uint8_t> now;
    if (!now.resize(L.vregs.size())) return why = "out of memory", false;
    for (uint32_t v : victims) {
        if (L.spill_bytes + 4 > 0x8000) return why = "spill slots beyond the 16-bit stack offset", false;
        sp.slot[v] = L.spill_bytes + 1, sp.keep[v] = 1, now[v] = 1;
        L.spill_bytes += 4;
    }
    Vec<LInst> code;
    Vec<uint32_t> after_wait;
    bool ok = true;
    auto temp = [&]() {
        const uint32_t t = L.new_vreg();
        ok &= sp.grow(static_cast<uint32_t>(L.vregs.size()));
        sp.keep[t] = 1;
        return t;
    };
    auto put = [&](LOp op, uint32_t d, Opd a, uint32_t aux) {
        LInst i;
        i.op = op, i.d = d, i.s[0] = a, i.aux = aux;
        ok &= code.push(i);
    };
    auto store = [&](uint32_t v) { put(LOp::kSpill, kNoV, ov(v), sp.slot[v] - 1); };
    auto flush = [&]() {
        for (uint32_t v : after_wait) store(v);
        after_wait.clear();
    };
    uint32_t fixed = kNoV, end_at = kNoV;
    for (uint32_t k = 0; k < L.code.size() && ok; ++k) {
        if (k == L.fixed_until) {
            fixed = static_cast<uint32_t>(code.size());
            // Read before written on some path: the slot starts as 0, as the register would
            for (uint32_t v : victims)
                if (ra.live_in.get(0, v)) {
                    const uint32_t t = temp();
                    put(LOp::kMovImm, t, {}, 0);
                    put(LOp::kSpill, kNoV, ov(t), sp.slot[v] - 1);
                }
        }
        if (k == L.end_at) end_at = static_cast<uint32_t>(code.size());
        LInst in = L.code[k];
        if (in.op == LOp::kStop && after_wait.size()) put(LOp::kWait, kNoV, {}, 0), flush();
        uint32_t filled_v[4], filled_t[4], nf = 0;
        for (uint32_t j = 0; j < 4; ++j) {
            Opd& o = in.s[j];
            if ((o.k != Opd::K::kV && o.k != Opd::K::kV16) || o.v >= now.size() || !now[o.v]) continue;
            uint32_t t = kNoV;
            for (uint32_t f = 0; f < nf; ++f)
                if (filled_v[f] == o.v) t = filled_t[f];
            if (t == kNoV) {
                t = temp();
                put(LOp::kFill, t, {}, sp.slot[o.v] - 1);
                put(LOp::kWait, kNoV, {}, 0);
                filled_v[nf] = o.v, filled_t[nf++] = t;
            }
            o.v = t;
        }
        ok &= code.push(in);
        const bool async = in.op == LOp::kLoad || in.op == LOp::kTex || in.op == LOp::kAtomic;
        defs(L, in, [&](uint32_t v) {
            if (v >= now.size() || !now[v]) return;
            if (async) ok &= after_wait.push(v);
            else store(v);
        });
        if (in.op == LOp::kWait) flush();
    }
    if (!ok) return why = "out of memory", false;
    L.code.clear();
    for (const LInst& i : code)
        if (!L.code.push(i)) return why = "out of memory", false;
    L.fixed_until = fixed != kNoV ? fixed : static_cast<uint32_t>(code.size());
    L.end_at = end_at != kNoV ? end_at : static_cast<uint32_t>(code.size());
    return true;
}

} // namespace

bool allocate_and_emit(Lir& lir, Program& out) {
    Spills sp;
    for (;;) {
        Ra ra(lir, out);
        if (ra.run()) return true;
        const char* why = ra.why;
        Vec<uint32_t> victims;
        if (ra.fail_at == kNoV || !choose(lir, ra, sp, victims, why) || !rewrite(lir, ra, sp, victims, why)) {
            out.error = why;
            return false;
        }
    }
}

} // namespace fb::apple_agx::cg
