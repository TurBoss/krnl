// Host G80 (Tesla) simulator for compiler tests: one quad (4 lanes) with a reconvergence stack, decoding
// long instructions from their bits (field layout from envytools envydis/g80.c and docs/hw/graph/tesla/cuda)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace sim {

inline float F(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
inline uint32_t U(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
// IEEE half conversions: exact to float, round to nearest even from float (overflow to infinity, NaN kept)
inline float half_f(uint32_t h) {
    const uint32_t e = h >> 10 & 31, m = h & 0x3ff;
    const float v = e == 31 ? (m ? NAN : INFINITY) : e ? std::ldexp(float(m | 0x400), int(e) - 25) : std::ldexp(float(m), -24);
    return h & 0x8000 ? -v : v;
}
inline uint32_t f_half(float f) {
    const uint32_t s = std::signbit(f) ? 0x8000u : 0;
    if (std::isnan(f)) return s | 0x7e00;
    const double a = std::fabs(double(f));
    if (a >= 65520.0) return s | 0x7c00;
    if (a < std::ldexp(1.0, -14)) return s | uint32_t(std::nearbyint(a * std::ldexp(1.0, 24))); // denormal (or 0x400)
    int e;
    const double fr = std::frexp(a, &e); // a = fr * 2^e, fr in [0.5, 1)
    uint32_t m = uint32_t(std::nearbyint(fr * 2048.0)); // 11 significant bits
    if (m == 2048) m = 1024, ++e;
    return s | uint32_t(e + 14) << 10 | (m & 0x3ff);
}

// Texture request decoded from texauto / texbias / texlod / texfetch / texsize
struct TexOp {
    unsigned kind; // 0 auto, 1 bias, 2 lod, 3 fetch, 4 size
    unsigned unit, argc, mask;
    bool cube, deriv, quad;
    int8_t off[3];      // texel offsets
    uint32_t arg[6][4]; // [argument][lane]
    uint32_t lanes;     // lanes that execute
};
using TexFn = void (*)(void* user, const TexOp& t, uint32_t out[4][4]); // out[component][lane]
using EmitFn = void (*)(void* user, uint32_t lanes, bool restart);     // GP emit / restart, o[] in Machine::out

struct Machine {
    static constexpr unsigned kLanes = 4;
    uint32_t r[kLanes][128];
    uint8_t cflags[kLanes][4] = {};      // $c0..$c3: bit 0 Z, 1 S, 2 C, 3 O
    uint32_t areg[kLanes][8] = {};
    uint32_t attr_in[kLanes][128] = {};  // VP a[] words
    uint32_t out[kLanes][128] = {};      // VP o[] words
    uint32_t vin[kLanes][256] = {};      // FP interpolant values by slot (0xff: front face)
    std::vector<uint8_t> local[kLanes];
    std::vector<uint8_t> cbuf[16];
    std::vector<uint8_t>* shared = nullptr;  // compute s[], shared by the quads of a block
    std::vector<uint8_t>* gmem[16] = {};     // compute g[] spaces
    bool at_bar = false;                     // run() stopped at bar sync; resume with run(..., true)
    uint32_t entry = 0;                      // first instruction index (START_ID / 8 in a code window)
    uint32_t alloc_temp = 64, local_bytes = 0;
    TexFn tex = nullptr;
    void* tex_user = nullptr;
    bool fragment = false;
    // GP: attr_in[l][v] is the address of vertex v, a[$a + slot] reads gp_mem[l] at $a + slot * gp_vstride
    // (Mesa NV50LoweringPreSSA::handleLOAD: the slot offset scales by the vertex stride)
    bool geometry = false;
    uint32_t gp_vstride = 0;
    std::vector<uint32_t> gp_mem[kLanes];
    EmitFn emit = nullptr;
    void* emit_user = nullptr;
    bool fallthrough_first = false; // divergent bra: which side runs first (both must give the same result)
    uint32_t dead = 0, killed = 0;
    const char* error = nullptr;
    uint64_t last = 0;
    uint32_t last_pc = 0;
    unsigned steps = 0;

    enum Kind { kDiv, kJoin, kBrk, kQuad };
    struct Entry {
        Kind kind;
        uint32_t mask, pc, saved; // pc: instruction index
    };

    Machine() {
        for (auto& l : r)
            for (unsigned k = 0; k < 128; ++k) l[k] = 0x7fc0de00u + k; // undefined register contents
    }

    bool fail(const char* e) {
        if (!error) error = e;
        return false;
    }
    // Registers at or above REG_ALLOC_TEMP read 0, writes to them are dropped (isa.rst "registers")
    uint32_t rd(unsigned l, unsigned n) const { return n >= alloc_temp ? 0 : r[l][n]; }
    // Store data at or above REG_ALLOC_TEMP: a G86 compute store of $r63 wrote 54, not 0 (cs-nvt 4afa6fe1)
    uint32_t rd_store(unsigned l, unsigned n) const { return n >= alloc_temp ? 54u : r[l][n]; }
    void wr(unsigned l, unsigned n, uint32_t v) {
        if (n < alloc_temp) r[l][n] = v;
    }
    uint32_t cb(unsigned bank, uint32_t off) const {
        if (bank >= 16 || off + 4 > cbuf[bank].size()) return 0;
        uint32_t v;
        std::memcpy(&v, &cbuf[bank][off], 4);
        return v;
    }
    static bool cond(uint8_t f, unsigned cc) {
        const bool z = f & 1, s = f & 2, c = f & 4, o = f & 8;
        switch (cc) { // isa.rst "Predicates"
        case 0x00: return false;
        case 0x01: return (s && !z) != o;
        case 0x02: return z && !s;
        case 0x03: return s != (z || o);
        case 0x04: return !z && s == o;
        case 0x05: return !z;
        case 0x06: return s == o;
        case 0x07: return !z || !s;
        case 0x08: return z && s;
        case 0x09: return s != o;
        case 0x0a: return z;
        case 0x0b: return z || s != o;
        case 0x0c: return !s != (z || o);
        case 0x0d: return !z || s;
        case 0x0e: return (!s || z) != o;
        case 0x0f: return true;
        case 0x10: return o;
        case 0x11: return c;
        case 0x12: return !z && c;
        case 0x13: return s;
        case 0x1c: return !s;
        case 0x1d: return z || !c;
        case 0x1e: return !c;
        case 0x1f: return !o;
        }
        return false;
    }
    static uint8_t iflags(uint32_t v) { return uint8_t((v == 0) | (v >> 31) << 1); }
    static uint8_t fflags(uint32_t v) {
        const float f = F(v);
        return uint8_t((f == 0.0f || std::isnan(f)) | (std::signbit(f) || std::isnan(f)) << 1);
    }
    static bool cmp(unsigned cc, int order, bool unord) { // order: -1 lt, 0 eq, 1 gt
        if (unord) return cc & 8;
        return (order < 0 && (cc & 1)) || (order == 0 && (cc & 2)) || (order > 0 && (cc & 4));
    }
    // preex2 / presin: 7.23 fixed point, 0x40000000 NaN, 0x40800000 infinity, bit 31 sign (envydis g80.c)
    static uint32_t pre_fixed(float x) {
        const uint32_t s = std::signbit(x) ? 0x80000000u : 0;
        const float a = std::fabs(x);
        if (std::isnan(x)) return 0x40000000u;
        if (a >= 128.0f) return 0x40800000u | s; // UNVERIFIED: saturation of large magnitudes
        return uint32_t(a * 8388608.0f) | s;
    }
    static bool from_fixed(uint32_t p, float& v) {
        const uint32_t m = p & 0x7fffffffu;
        if (m == 0x40000000u) return v = NAN, true;
        if (m == 0x40800000u) return v = (p >> 31) ? -INFINITY : INFINITY, true;
        if (m > 0x3fffffffu) return false;
        v = float(m) / 8388608.0f;
        if (p >> 31) v = -v;
        return true;
    }

    // Runs code (instruction words) on the lanes in `lanes`
    std::vector<Entry> st_;
    uint32_t active_ = 0, broken_ = 0, pc_ = 0;
    bool run(const uint32_t* code, size_t nwords, uint32_t lanes, unsigned max_steps = 1u << 20, bool resume = false) {
        const size_t ninst = nwords / 2;
        std::vector<Entry>& st = st_;
        uint32_t &active = active_, &broken = broken_, &pc = pc_;
        if (!resume) {
            for (unsigned l = 0; l < kLanes; ++l) local[l].assign(local_bytes, 0xcd);
            st.clear(), active = lanes, broken = 0, pc = entry;
            dead = ~lanes & 0xf, killed = 0;
        }
        at_bar = false;
        auto unwind = [&]() -> bool { // active became empty: resume the next pending path
            while (!active) {
                if (st.empty()) return false;
                const Entry e = st.back();
                st.pop_back();
                switch (e.kind) {
                case kDiv: active = e.mask & ~dead & ~broken, pc = e.pc; break;
                case kJoin: active = e.mask & ~dead & ~broken, pc = e.pc + 1; break; // UNVERIFIED: resumes after the join
                case kBrk: active = e.mask & ~dead, broken = e.saved, pc = e.pc; break;
                case kQuad: active = e.mask & ~dead; break;
                }
            }
            return true;
        };
        auto target = [&](uint32_t w0, uint32_t w1, uint32_t& t) {
            const uint32_t b = ((w0 >> 11) & 0xffff) << 2 | ((w1 >> 14) & 0x3f) << 18;
            t = b / 8;
            return (b & 7) == 0 && t < ninst;
        };
        while (true) {
            if (!active && !unwind()) return true;
            if (++steps > max_steps) return fail("step limit");
            if (pc >= ninst) return fail("pc out of range");
            const uint32_t w0 = code[2 * pc], w1 = code[2 * pc + 1];
            last = uint64_t(w0) | uint64_t(w1) << 32, last_pc = pc * 8;
            if (!(w0 & 1)) return fail("short instruction");
            const unsigned op = w0 >> 28;
            if ((w0 & 3) == 3) { // long control
                const unsigned cc = (w1 >> 7) & 0x1f, creg = (w1 >> 12) & 3;
                uint32_t ex = 0, t = 0;
                for (unsigned l = 0; l < kLanes; ++l)
                    if (((active >> l) & 1) && cond(cflags[l][creg], cc)) ex |= 1u << l;
                const uint32_t next = pc + 1;
                switch (op) {
                case 0x0: // discard
                    dead |= ex, killed |= ex, active &= ~ex, pc = next;
                    continue;
                case 0x1: // bra
                    if (!target(w0, w1, t)) return fail("bad branch target");
                    if (ex == active) pc = t;
                    else if (!ex) pc = next;
                    else if (fallthrough_first) {
                        st.push_back({kDiv, ex, t, 0});
                        active &= ~ex, pc = next;
                    } else {
                        st.push_back({kDiv, active & ~ex, next, 0});
                        active = ex, pc = t;
                    }
                    continue;
                case 0x4: // breakaddr (prebreak)
                    if (w1 & 0xf80) return fail("predicated prebreak");
                    if (!target(w0, w1, t)) return fail("bad prebreak target");
                    st.push_back({kBrk, active, t, broken}), broken = 0, pc = next;
                    continue;
                case 0x5: // break
                    broken |= ex, active &= ~ex, pc = next;
                    if (!active && st.empty()) return fail("break without prebreak");
                    continue;
                case 0x6: st.push_back({kQuad, active, 0, 0}), active = 0xf, pc = next; continue; // every quad lane (control.rst quadon)
                case 0x7:
                    if (st.empty() || st.back().kind != kQuad) return fail("quadpop without quadon");
                    active = st.back().mask & ~dead, st.pop_back(), pc = next;
                    continue;
                case 0x8: // bar: every live thread of the quad arrives
                    if ((w0 & 0x06000000) != 0x06000000 || !(w1 & 0x4000) || (w0 >> 21 & 0xf)) return fail("unsupported bar form");
                    if (active != (~dead & 0xf)) return fail("bar with diverged lanes");
                    pc = next, at_bar = true;
                    return true;
                case 0xa: // joinat
                    if (w1 & 0xf80) return fail("predicated joinat");
                    if (!target(w0, w1, t)) return fail("bad joinat target");
                    st.push_back({kJoin, active, t, 0}), pc = next;
                    continue;
                default: return fail("unsupported control instruction");
                }
            }
            const bool limm = (w1 & 3) == 3;
            uint32_t ex = active;
            if (!limm) {
                const unsigned cc = (w1 >> 7) & 0x1f, creg = (w1 >> 12) & 3;
                ex = 0;
                for (unsigned l = 0; l < kLanes; ++l)
                    if (((active >> l) & 1) && cond(cflags[l][creg], cc)) ex |= 1u << l;
            }
            if (!(limm ? exec_imm(w0, w1, ex) : exec_long(w0, w1, ex))) return false;
            uint32_t next = pc + 1;
            if (!limm && (w1 & 3) == 1) { // exit: every active lane, whatever the predicate
                dead |= active, active = 0;
            } else if (!limm && (w1 & 3) == 2) { // join
                if (st.empty()) return fail("join with an empty stack");
                const Entry e = st.back();
                if (e.kind == kDiv) {
                    st.pop_back();
                    active = e.mask & ~dead & ~broken, next = e.pc;
                } else if (e.kind == kJoin) {
                    if (e.pc != pc) return fail("join at a different address than its joinat");
                    st.pop_back();
                    active = e.mask & ~dead & ~broken;
                } else {
                    return fail("join with a break / quad entry on top");
                }
            }
            pc = next;
        }
    }

    // Operands of long normal instructions
    unsigned dreg(uint32_t w0) const { return (w0 >> 2) & 0x7f; }
    bool srca(uint32_t w0, uint32_t w1, unsigned l, uint32_t& v) { // A field, a[] when w1 bit 21 (tablsw)
        if (w1 & 0x00200000) {
            if (fragment) return fail("a[] source in a fragment program");
            if ((w0 & 0x01800000) == 0x01800000) { // GP: input of the vertex at $a
                if (!geometry) return fail("vertex a[] form outside a geometry program");
                const uint32_t addr = aoff(w0, w1, l) + ((w0 >> 9) & 0x7f) * gp_vstride;
                if ((addr & 3) || addr / 4 >= gp_mem[l].size()) return fail("GP vertex address out of range");
                v = gp_mem[l][addr / 4];
                return true;
            }
            v = attr_in[l][(w0 >> 9) & 0x7f];
            return true;
        }
        v = rd(l, (w0 >> 9) & 0x7f);
        return true;
    }
    uint32_t aoff(uint32_t w0, uint32_t w1, unsigned l) const { // $a selected by w0 26..27 and w1 bit 2
        const unsigned a = ((w0 >> 26) & 3) | (w1 & 4);
        return a ? areg[l][a] : 0;
    }
    bool srcb(uint32_t w0, uint32_t w1, unsigned l, uint32_t& v) { // B field or c[] (w0 bit 23)
        if (w0 & 0x02000000) return fail("B operand post increment");
        if (w0 & 0x00800000) {
            v = cb((w1 >> 22) & 0xf, ((w0 >> 16) & 0x7f) * 4 + aoff(w0, w1, l));
            return true;
        }
        v = rd(l, (w0 >> 16) & 0x7f);
        return true;
    }
    bool srcc(uint32_t w0, uint32_t w1, unsigned l, uint32_t& v) { // C field or c[] (w0 bit 24 without bit 23)
        if ((w0 & 0x01800000) == 0x01000000) {
            if (w0 & 0x02000000) return fail("C operand post increment");
            v = cb((w1 >> 22) & 0xf, ((w1 >> 14) & 0x7f) * 4 + aoff(w0, w1, l));
            return true;
        }
        if ((w0 & 0x01800000) == 0x01800000) return fail("B and C both from c[]");
        v = rd(l, (w1 >> 14) & 0x7f);
        return true;
    }
    bool store(uint32_t w0, uint32_t w1, uint32_t ex, const uint32_t* res, bool flt) {
        const unsigned d = dreg(w0);
        if (w1 & 8) { // o[0x7f] discards (Mesa nv50 writes VP / GP results as ALU destinations)
            if (d != 0x7f && fragment) return fail("o[] destination in a fragment program");
            if (d != 0x7f)
                for (unsigned l = 0; l < kLanes; ++l)
                    if ((ex >> l) & 1) out[l][d] = res[l];
        } else {
            for (unsigned l = 0; l < kLanes; ++l)
                if ((ex >> l) & 1) wr(l, d, res[l]);
        }
        if (w1 & 0x40)
            for (unsigned l = 0; l < kLanes; ++l)
                if ((ex >> l) & 1) cflags[l][(w1 >> 4) & 3] = flt ? fflags(res[l]) : iflags(res[l]);
        return true;
    }

    static float fmod_(float x, bool neg, bool abs) {
        if (abs) x = std::fabs(x);
        return neg ? -x : x;
    }
    static float fminmax(float a, float b, bool max) {
        if (std::isnan(a)) return b; // UNVERIFIED: NaN operand handling of min / max
        if (std::isnan(b)) return a;
        return max ? (a > b ? a : b) : (a < b ? a : b);
    }

    bool exec_long(uint32_t w0, uint32_t w1, uint32_t ex) {
        const unsigned op = w0 >> 28, sub = w1 >> 29;
        uint32_t res[kLanes] = {};
        uint32_t a = 0, b = 0, c = 0;
        auto each = [&](auto fn) -> bool {
            for (unsigned l = 0; l < kLanes; ++l)
                if ((ex >> l) & 1)
                    if (!fn(l)) return false;
            return true;
        };
        switch (op) {
        case 0x0:
            if ((w1 & 0xe4200000) == 0x04200000) { // ld b32 a[]
                if (fragment) return fail("a[] load in a fragment program");
                if (!each([&](unsigned l) { return res[l] = attr_in[l][((w0 >> 9) & 0x7f) + aoff(w0, w1, l) / 4], true; })) return false;
                return store(w0, w1, ex, res, false);
            }
            if ((w1 & 0xe0c00000) == 0x80c00000) { // st b32 o[]
                if (fragment) return fail("o[] store in a fragment program");
                if (w0 & 0x0c000000) return fail("indexed o[] store");
                const unsigned word = (w0 >> 9) & 0x3fff;
                if (word >= 128) return fail("o[] word out of range");
                const bool reg = !(w0 & 0x01000000);
                return each([&](unsigned l) {
                    if (!srcc(w0, w1 & ~0x03c00000u, l, c)) return false;
                    return out[l][word] = reg ? rd_store(l, (w1 >> 14) & 0x7f) : c, true;
                });
            }
            if (sub == 7 && (w1 & 0x04200000) == 0x04200000) { // st b32 s[$a + off]
                if (!shared) return fail("s[] store outside compute");
                return each([&](unsigned l) {
                    const uint32_t off = ((w0 >> 9) & 0x3fff) * 4 + aoff(w0, w1, l);
                    if (off + 4 > shared->size()) return fail("s[] store out of range");
                    c = rd_store(l, (w1 >> 14) & 0x7f);
                    std::memcpy(&(*shared)[off], &c, 4);
                    return true;
                });
            }
            if (sub == 6) { // shl $a
                const unsigned ad = (w0 >> 2) & 7;
                if (!ad || ad > 4) return fail("bad $a destination");
                return each([&](unsigned l) { return srca(w0, w1, l, a) && (areg[l][ad] = (a << ((w0 >> 16) & 0xf)) & 0xffff, true); });
            }
            return fail("unsupported op 0");
        case 0x1:
            if (sub == 0) { // mov b32 with lane mask
                if (!(w1 & 0x04000000) || (w1 & 0x02000000)) return fail("mov b16 / sfu");
                const unsigned lm = (w1 >> 14) & 0xf;
                for (unsigned l = 0; l < kLanes; ++l)
                    if (((ex >> l) & 1) && !srca(w0, w1, l, res[l])) return false;
                return store(w0, w1, ex & lm, res, false);
            }
            if (sub == 1) { // ld c[] b32
                if ((w1 & 0xc000) != 0xc000 || !(w1 & 0x04000000) || (w0 & 0x02000000)) return fail("ld c[] form");
                if (!each([&](unsigned l) {
                        return res[l] = cb((w1 >> 22) & 0xf, ((w0 >> 9) & 0x3fff) * 4 + aoff(w0, w1, l)), true;
                    }))
                    return false;
                return store(w0, w1, ex, res, false);
            }
            if (sub == 2) { // ld s[$a + off]: b32 or u16
                if (!shared) return fail("s[] load outside compute");
                const unsigned sz = (w1 & 0xc000) == 0xc000 ? 4 : (w1 & 0xc000) == 0x4000 ? 2 : 0;
                if (!sz || !(w1 & 0x04000000) || (w1 & 0x00800000)) return fail("ld s[] form");
                if (!each([&](unsigned l) {
                        const uint32_t off = ((w0 >> 9) & 0x3fff) * sz + aoff(w0, w1, l);
                        if (off + sz > shared->size()) return fail("s[] load out of range");
                        res[l] = 0;
                        std::memcpy(&res[l], &(*shared)[off], sz);
                        return true;
                    }))
                    return false;
                return store(w0, w1, ex, res, false);
            }
            return fail("unsupported op 1");
        case 0x2:
        case 0x3:
            if ((op == 2 || op == 3) && sub == 0 && !(op == 3 && !(w0 & 0x10000000))) {
                if (!(w1 & 0x04000000) || (w1 & 0x08000000)) return fail("add b16 / sat");
                const bool s = w0 & 0x00400000, rv = w0 & 0x10000000;
                if (s && rv) return fail("addc");
                if (!each([&](unsigned l) {
                        if (!srca(w0, w1, l, a) || !srcc(w0, w1, l, c)) return false;
                        return res[l] = s ? a - c : rv ? c - a : a + c, true;
                    }))
                    return false;
                return store(w0, w1, ex, res, false);
            }
            if (op != 3 || !(w1 & 0x04000000)) return fail("unsupported op 2/3");
            {
                const bool sgn = w1 & 0x08000000;
                if (!each([&](unsigned l) {
                        if (!srca(w0, w1, l, a)) return false;
                        if (sub == 6 || sub == 7) {
                            if (w1 & 0x00100000) b = (w0 >> 16) & 0x7f;
                            else if (!srcb(w0, w1, l, b)) return false;
                        } else if (!srcb(w0, w1, l, b)) {
                            return false;
                        }
                        const int32_t ia = int32_t(a), ib = int32_t(b);
                        switch (sub) {
                        case 3: {
                            const unsigned cc = (w1 >> 14) & 7;
                            const int ord = sgn ? (ia < ib ? -1 : ia > ib) : (a < b ? -1 : a > b);
                            res[l] = cmp(cc, ord, false) ? ~0u : 0;
                            return true;
                        }
                        case 4: res[l] = sgn ? uint32_t(ia > ib ? ia : ib) : (a > b ? a : b); return true;
                        case 5: res[l] = sgn ? uint32_t(ia < ib ? ia : ib) : (a < b ? a : b); return true;
                        case 6: res[l] = b >= 32 ? 0 : a << b; return true;
                        case 7: res[l] = b >= 32 ? (sgn ? uint32_t(ia >> 31) : 0) : sgn ? uint32_t(ia >> b) : a >> b; return true;
                        }
                        return fail("unsupported op 3 subop");
                    }))
                    return false;
                return store(w0, w1, ex, res, false);
            }
        case 0x6: // add / mul u24
            if (sub != 3 || (w1 & 0x0c000000)) return fail("unsupported multiply-add form");
            if (!each([&](unsigned l) {
                    if (!srca(w0, w1, l, a) || !srcb(w0, w1, l, b) || !srcc(w0, w1, l, c)) return false;
                    return res[l] = (a & 0xffffff) * (b & 0xffffff) + c, true;
                }))
                return false;
            return store(w0, w1, ex, res, false);
        case 0x8: { // interp
            if (!fragment) return fail("interp outside a fragment program");
            const unsigned mode = (w1 >> 16) & 7, slot = (w0 >> 16) & 0xff;
            if (mode > 4 || (w1 & 0x04000000)) return fail("interp mode");
            if (!each([&](unsigned l) {
                    uint32_t v = vin[l][slot];
                    if (mode == 2 || mode == 3) {
                        if (!srca(w0, w1, l, a)) return false;
                        v = U(F(v) * F(a));
                    }
                    return res[l] = v, true;
                }))
                return false;
            return store(w0, w1, ex, res, true);
        }
        case 0x9: { // sfu
            const bool n = w1 & 0x04000000, ab = w1 & 0x00100000;
            if (!each([&](unsigned l) {
                    if (!srca(w0, w1, l, a)) return false;
                    float x = F(a), y = 0;
                    if (sub <= 3) x = fmod_(x, n, ab);
                    else if (n || ab) return fail("modifiers on sin / cos / ex2");
                    switch (sub) {
                    case 0: y = 1.0f / x; break;
                    case 2: y = 1.0f / std::sqrt(x); break;
                    case 3: y = std::log2(x); break;
                    case 4:
                    case 5:
                        if (!from_fixed(a, x)) return fail("sin / cos input not from presin");
                        y = sub == 4 ? std::sin(x * float(M_PI_2)) : std::cos(x * float(M_PI_2));
                        break;
                    case 6:
                        if (!from_fixed(a, x)) return fail("ex2 input not from preex2");
                        y = std::exp2(x);
                        break;
                    default: return fail("unsupported sfu op");
                    }
                    return res[l] = U(y), true;
                }))
                return false;
            return store(w0, w1, ex, res, true);
        }
        case 0xa: { // cvt
            const bool neg = w1 & 0x20000000, ab = w1 & 0x00100000, sat = w1 & 0x00080000;
            const unsigned rnd = (w1 >> 17) & 3;
            const uint32_t ty = w1 & 0xcc404000;
            if (!each([&](unsigned l) {
                    if (!srca(w0, w1, l, a)) return false;
                    auto fin = [&](float x) { // abs, neg, convert (g80.c cvt notes)
                        if (ab) x = std::fabs(x);
                        return neg ? -x : x;
                    };
                    auto rint = [&](float x) -> float {
                        switch (rnd) {
                        case 0: return std::nearbyint(x);
                        case 1: return std::floor(x);
                        case 2: return std::ceil(x);
                        default: return std::trunc(x);
                        }
                    };
                    if (ty == 0xc4004000 || ty == 0xcc004000) { // f32 <- f32, optionally rounded to an integer
                        float x = fin(F(a));
                        if (ty == 0xcc004000) x = rint(x);
                        if (sat && !std::isnan(x)) x = x < 0 ? 0.0f : x > 1 ? 1.0f : x; // NaN kept (g80.c)
                        return res[l] = U(x), true;
                    }
                    if (ty == 0x84004000 || ty == 0x8c004000) { // u32 / s32 <- f32, saturating
                        const float x = rint(fin(F(a)));
                        if (ty == 0x84004000) res[l] = std::isnan(x) || x <= 0 ? 0 : x >= 4294967296.0f ? ~0u : uint32_t(x);
                        else res[l] = std::isnan(x) ? 0x80000000u : x <= -2147483648.0f ? 0x80000000u : x >= 2147483648.0f ? 0x7fffffffu : uint32_t(int32_t(x));
                        return true;
                    }
                    if ((w1 & 0xc4400000) == 0x44000000) { // f32 <- u32 / s32
                        const unsigned st = (w1 >> 14) & 7;
                        if (st != 1 && st != 5) return fail("cvt integer source type");
                        if (rnd != 0 && rnd != 3) return fail("cvt to float rounding");
                        double v = st == 5 ? double(int32_t(a)) : double(a);
                        float x;
                        if (rnd == 0) x = float(v);
                        else {
                            x = float(v);
                            if (std::fabs(double(x)) > std::fabs(v)) x = std::nextafter(x, 0.0f);
                        }
                        x = fin(x);
                        if (sat && !std::isnan(x)) x = x < 0 ? 0.0f : x > 1 ? 1.0f : x;
                        return res[l] = U(x), true;
                    }
                    if (ty == 0xc4000000) { // f32 <- f16 of the half register in A
                        const unsigned n = (w0 >> 9) & 0x7f;
                        float x = fin(half_f(rd(l, n >> 1) >> (n & 1) * 16 & 0xffff));
                        if (sat && !std::isnan(x)) x = x < 0 ? 0.0f : x > 1 ? 1.0f : x;
                        return res[l] = U(x), true;
                    }
                    if (ty == 0xc0004000) { // f16 <- f32 into the half register in D
                        if (rnd != 0 || sat) return fail("cvt to f16 form");
                        const unsigned n = dreg(w0), sh = (n & 1) * 16;
                        if ((n >> 1) < alloc_temp) r[l][n >> 1] = (r[l][n >> 1] & ~(0xffffu << sh)) | f_half(fin(F(a))) << sh;
                        return true;
                    }
                    return fail("unsupported cvt form");
                }))
                return false;
            if (ty == 0xc0004000) return (w1 & 0x40) ? fail("cvt f16 flags write") : true;
            return store(w0, w1, ex, res, true);
        }
        case 0xb: {
            if (sub <= 1) { // add f32 (ADD form: second source in C)
                if (w1 & 0x20000000) return fail("fadd sat");
                if (!each([&](unsigned l) {
                        if (!srca(w0, w1, l, a) || !srcc(w0, w1, l, c)) return false;
                        return res[l] = U(fmod_(F(a), w1 & 0x04000000, false) + fmod_(F(c), w1 & 0x08000000, false)), true;
                    }))
                    return false;
                return store(w0, w1, ex, res, true);
            }
            const bool na = w1 & 0x04000000, aa = w1 & 0x00100000, nb = w1 & 0x08000000, abb = w1 & 0x00080000;
            if (!each([&](unsigned l) {
                    if (!srca(w0, w1, l, a)) return false;
                    const float x = fmod_(F(a), na, aa);
                    if (sub == 6) {
                        res[l] = (w1 & 0x4000) ? pre_fixed(x) : pre_fixed(std::fmod(x / float(M_PI_2), 4.0f));
                        if ((w1 & 0x4000) == 0 && std::isinf(x)) res[l] = 0x40000000u;
                        return true;
                    }
                    if (!srcb(w0, w1, l, b)) return false;
                    const float y = fmod_(F(b), nb, abb);
                    switch (sub) {
                    case 3: {
                        const unsigned cc = (w1 >> 14) & 0xf;
                        const bool un = std::isnan(x) || std::isnan(y);
                        res[l] = cmp(cc, x < y ? -1 : x > y, un) ? ~0u : 0;
                        return true;
                    }
                    case 4: res[l] = U(fminmax(x, y, true)); return true;
                    case 5: res[l] = U(fminmax(x, y, false)); return true;
                    }
                    return fail("unsupported op b subop");
                }))
                return false;
            return store(w0, w1, ex, res, sub != 3 && sub != 6);
        }
        case 0xc:
            if (sub == 0) { // mul f32
                const bool rz = (w1 & 0xc000) == 0xc000;
                if ((w1 & 0xc000) && !rz) return fail("fmul rounding");
                if (!each([&](unsigned l) {
                        if (!srca(w0, w1, l, a) || !srcb(w0, w1, l, b)) return false;
                        float x = fmod_(F(a), w1 & 0x04000000, false), y = fmod_(F(b), w1 & 0x08000000, false);
                        const double p = double(x) * double(y);
                        float f = float(p);
                        if (rz && std::isfinite(f) && std::fabs(double(f)) > std::fabs(p)) f = std::nextafter(f, 0.0f);
                        return res[l] = U(f), true;
                    }))
                    return false;
                return store(w0, w1, ex, res, true);
            }
            if (sub == 4) { // quadop: A from lane sel (l0..l3, dx: lane ^ 1, dy: lane ^ 2), C own
                const unsigned sel = (w0 >> 16) & 7;
                uint32_t va[kLanes], vc[kLanes];
                for (unsigned l = 0; l < kLanes; ++l)
                    if (!srca(w0, w1, l, va[l]) || !srcc(w0, w1, l, vc[l])) return false;
                const unsigned qop[4] = {(w1 >> 26) & 3, (w1 >> 24) & 3, (w1 >> 22) & 3, (w0 >> 20) & 3};
                for (unsigned l = 0; l < kLanes; ++l) {
                    const unsigned src = sel < 4 ? sel : (sel & 5) == 4 ? l ^ 1 : (sel & 5) == 5 ? l ^ 2 : l;
                    const float x = F(va[src]), y = F(vc[l]);
                    switch (qop[l]) {
                    case 0: res[l] = U(x + y); break;
                    case 1: res[l] = U(y - x); break;
                    case 2: res[l] = U(x - y); break;
                    default: res[l] = vc[l]; break;
                    }
                }
                return store(w0, w1, ex, res, true);
            }
            return fail("unsupported op c");
        case 0xd:
            if (sub == 0) { // logic b32
                if (!(w1 & 0x04000000)) return fail("logic b16");
                const unsigned lop = (w1 >> 14) & 3;
                if (!each([&](unsigned l) {
                        if (!srca(w0, w1, l, a) || !srcb(w0, w1, l, b)) return false;
                        if (w1 & 0x00010000) a = ~a;
                        if (w1 & 0x00020000) b = ~b;
                        return res[l] = lop == 0 ? a & b : lop == 1 ? a | b : lop == 2 ? a ^ b : b, true;
                    }))
                    return false;
                return store(w0, w1, ex, res, false);
            }
            if (sub == 2 || sub == 3) { // ld / st b32 / b64 / b128 l[$a + offset bytes]
                const unsigned szf = (w1 >> 21) & 7, nw = szf == 6 ? 1 : szf == 4 ? 2 : szf == 5 ? 4 : 0, d = dreg(w0);
                if (!nw || (w0 & 0x02000000)) return fail("l[] form");
                if (nw > 1 && (d % nw || (w1 & 0x48))) return fail("l[] vector register alignment or destination");
                for (unsigned l = 0; l < kLanes; ++l) {
                    if (!((ex >> l) & 1)) continue;
                    const uint32_t off = ((w0 >> 9) & 0xffff) + aoff(w0, w1, l);
                    if (off % (4 * nw) || off + 4 * nw > local[l].size()) return fail("l[] access out of range or misaligned");
                    for (unsigned k = 0; k < nw; ++k) {
                        uint32_t v;
                        if (sub == 3) v = rd_store(l, d + k), std::memcpy(&local[l][off + 4 * k], &v, 4);
                        else if (nw == 1) std::memcpy(&res[l], &local[l][off], 4);
                        else std::memcpy(&v, &local[l][off + 4 * k], 4), wr(l, d + k, v);
                    }
                }
                return sub == 2 && nw == 1 ? store(w0, w1 & ~0x40u, ex, res, false) : true;
            }
            if (sub >= 4) { // ld / st / atom g[]: address in the A register
                const bool ret_atom = sub == 7, st_g = sub == 5;
                const unsigned szf = (w1 >> 21) & 7, nb = szf == 6 ? 4 : szf >= 2 ? 2 : 1;
                if (sub == 6 || (!ret_atom && ((w1 & 0x01000000) || (szf > 3 && szf != 6)))) return fail("g[] form");
                if (st_g && (szf & 1)) return fail("signed g[] store size");
                const unsigned slot = ret_atom ? (w0 >> 23) & 0xf : (w0 >> 16) & 0xf, aop = (w1 >> 2) & 0xf;
                std::vector<uint8_t>* g = gmem[slot];
                if (!g) return fail("unbound g[] space");
                if (ret_atom && (w1 & 0x01c00000) != 0x00c00000) return fail("atom form");
                for (unsigned l = 0; l < kLanes; ++l) {
                    if (!((ex >> l) & 1)) continue;
                    const uint32_t addr = rd(l, (w0 >> 9) & 0x7f);
                    if (ret_atom ? addr % 4 || uint64_t{addr} + 4 > g->size() : addr % nb || uint64_t{addr} + nb > g->size())
                        return fail("g[] access out of range");
                    if (!ret_atom && nb < 4) { // u8 / s8 / u16 / s16: zero or sign extended loads, truncating stores
                        if (st_g) {
                            const uint32_t v = rd_store(l, dreg(w0));
                            std::memcpy(&(*g)[addr], &v, nb);
                            continue;
                        }
                        uint32_t v = 0;
                        std::memcpy(&v, &(*g)[addr], nb);
                        if (szf & 1) v = nb == 1 ? uint32_t(int32_t(int8_t(v))) : uint32_t(int32_t(int16_t(v)));
                        res[l] = v;
                        continue;
                    }
                    uint32_t old;
                    std::memcpy(&old, &(*g)[addr], 4);
                    uint32_t v = old;
                    if (st_g) {
                        v = rd_store(l, dreg(w0));
                    } else if (ret_atom) {
                        const uint32_t x = rd_store(l, (w0 >> 16) & 0x7f), y = rd_store(l, (w1 >> 14) & 0x7f);
                        const bool sg = w1 & 0x00200000;
                        switch (aop) {
                        case 0x0: v = old + x; break;
                        case 0x1: v = x; break;
                        case 0x2: v = old == x ? y : old; break;
                        case 0x6: v = sg ? (int32_t(x) > int32_t(old) ? x : old) : (x > old ? x : old); break;
                        case 0x7: v = sg ? (int32_t(x) < int32_t(old) ? x : old) : (x < old ? x : old); break;
                        case 0xa: v = old & x; break;
                        case 0xb: v = old | x; break;
                        case 0xc: v = old ^ x; break;
                        default: return fail("unsupported atom op");
                        }
                    }
                    std::memcpy(&(*g)[addr], &v, 4);
                    res[l] = old;
                }
                if (st_g) return true;
                return store(w0, w1 & ~0x4cu, ex, res, false);
            }
            return fail("unsupported op d");
        case 0xe: { // mad f32: multiply, round, add, round
            if (sub > 1 || (w1 & 0x20000000)) return fail("unsupported op e");
            if (!each([&](unsigned l) {
                    if (!srca(w0, w1, l, a) || !srcb(w0, w1, l, b) || !srcc(w0, w1, l, c)) return false;
                    volatile float p = F(a) * F(b);
                    const float pm = (w1 & 0x04000000) ? -p : p;
                    return res[l] = U(pm + fmod_(F(c), w1 & 0x08000000, false)), true;
                }))
                return false;
            return store(w0, w1, ex, res, true);
        }
        case 0xf:
            if ((w1 & 0xe0000004) == 0xe0000000) return true; // nop
            if ((w1 & 0xe0000000) == 0xc0000000 && (w0 & 0x600) && !(w0 & 0x0ffff800)) { // emit / restart
                if (!geometry) return fail("emit / restart outside a geometry program");
                if ((w0 & 0x600) == 0x600) return fail("emit and restart together");
                if ((w1 & 0xf80) != 0x780) return fail("predicated emit / restart");
                if (emit) emit(emit_user, ex, w0 & 0x400);
                return true;
            }
            return exec_tex(w0, w1, ex);
        }
        return fail("unsupported opcode");
    }

    bool exec_tex(uint32_t w0, uint32_t w1, uint32_t ex) {
        TexOp t{};
        const unsigned sub = w1 >> 29;
        t.kind = sub == 3 ? 4 : sub == 1 ? 1 : sub == 2 ? 2 : (w0 & 0x01000000) ? 3 : 0;
        if (sub > 3 || (sub == 3 && (w1 & 0x000f0000))) return fail("unsupported tex form");
        if (t.kind != 3 && (w0 & 0x01000000)) return fail("texfetch with bias / lod / size");
        if ((w1 & 0x0fff0000) && ((w0 & 0x08000000) || t.kind == 4)) return fail("tex offsets on cube or size");
        for (unsigned k = 0; k < 3; ++k) t.off[k] = int8_t(int8_t((w1 >> (24 - 4 * k)) << 4) >> 4);
        t.unit = (w0 >> 9) & 0x7f;
        if (t.unit < 16 && ((w0 >> 17) & 0xf) != t.unit) return fail("tex sampler differs from texture");
        if (t.unit >= 16 && (((w0 >> 17) & 0xf) || (!(w0 & 0x01000000) && sub != 3) || (t.unit < 32 && sub == 3)))
            return fail("TIC above 15 used other than by a fetch (size query from 32 up) with TSC 0");
        t.argc = t.kind == 4 ? 1 : ((w0 >> 22) & 3) + 1;
        t.mask = ((w0 >> 25) & 3) | ((w1 >> 12) & 0xc);
        t.cube = w0 & 0x08000000, t.deriv = w1 & 8, t.quad = fragment, t.lanes = ex;
        const unsigned base = dreg(w0);
        for (unsigned k = 0; k < t.argc; ++k)
            for (unsigned l = 0; l < kLanes; ++l) t.arg[k][l] = rd(l, base + k);
        if (!tex) return fail("no texture callback");
        uint32_t o[4][4] = {};
        tex(tex_user, t, o);
        unsigned k = 0;
        for (unsigned c = 0; c < 4; ++c) {
            if (!((t.mask >> c) & 1)) continue;
            for (unsigned l = 0; l < kLanes; ++l)
                if ((ex >> l) & 1) wr(l, base + k, o[c][l]);
            ++k;
        }
        return true;
    }

    bool exec_imm(uint32_t w0, uint32_t w1, uint32_t ex) {
        const unsigned op = w0 >> 28, d = (w0 >> 2) & 0x3f, sa = (w0 >> 9) & 0x3f;
        const uint32_t imm = ((w0 >> 16) & 0x3f) | (w1 >> 2) << 6;
        for (unsigned l = 0; l < kLanes; ++l) {
            if (!((ex >> l) & 1)) continue;
            const uint32_t a = rd(l, sa);
            uint32_t v;
            switch (op) {
            case 0x1:
                if (!(w0 & 0x8000)) return fail("mov b16 immediate");
                v = imm;
                break;
            case 0x2:
            case 0x3: {
                if (!(w0 & 0x8000) || (w0 & 0x100)) return fail("add b16 / sat immediate");
                const bool s = w0 & 0x00400000, rv = w0 & 0x10000000;
                if (s && rv) return fail("addc immediate");
                v = s ? a - imm : rv ? imm - a : a + imm;
                break;
            }
            case 0xb:
                if (w0 & 0x100) return fail("fadd sat immediate");
                v = U(fmod_(F(a), w0 & 0x8000, false) + fmod_(F(imm), w0 & 0x00400000, false));
                break;
            case 0xc:
                if (w0 & 0x100) return fail("fmul sat immediate (G200+)");
                v = U(fmod_(F(a), w0 & 0x8000, false) * fmod_(F(imm), w0 & 0x00400000, false));
                break;
            case 0xd: {
                const uint32_t b = (w0 & 0x00400000) ? ~imm : imm;
                switch (w0 & 0x8100) {
                case 0x0000: v = a & b; break;
                case 0x0100: v = a | b; break;
                case 0x8000: v = a ^ b; break;
                default: v = b; break;
                }
                break;
            }
            default: return fail("unsupported immediate op");
            }
            wr(l, d, v);
        }
        return true;
    }
};

} // namespace sim
