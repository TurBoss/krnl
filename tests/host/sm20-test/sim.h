// Host SM20 simulator for compiler tests: one quad (4 lanes) with a SIMT reconvergence stack
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/util/sw_fmt.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace sim {

inline float F(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
inline uint32_t U(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

// Texture sampling request decoded from TEX / TLD / TXD / TXQ
struct TexOp {
    unsigned op, tic, mask, dim;
    bool shadow, deriv_all, ms;   // ms: TLD of a multisampled TIC, sample index last in s1 (taken out)
    uint32_t sample[4];
    unsigned lod_mode;            // TEX: 0 auto, 1 zero, 2 bias, 3 lod; TLD: 1 lod given
    int8_t off[3];                // texel offsets (removed from s0 / s1)
    uint32_t s0[4][4], s1[4][4];  // [component][lane]
    uint32_t lanes;               // lanes that execute
};
using TexFn = void (*)(void* user, const TexOp& t, uint32_t out[4][4]);

struct Machine {
    static constexpr unsigned kLanes = 4;
    uint32_t r[kLanes][64] = {};
    bool p[kLanes][8] = {};
    uint32_t carry[kLanes] = {}; // condition code carry of IADD.CC / IADD.X
    uint32_t attr_in[kLanes][256] = {};  // a[] read by ALD / IPA (FP: pre-divided for perspective)
    uint32_t attr_out[kLanes][256] = {}; // a[] written by AST
    // geometry: a[] of the input vertices (PFETCH gives kVtxBase + vertex), outputs of the handle OUT returns,
    // emitted vertices (word 0..255) and strip ends, both in order, SR_INVOCATION_ID per lane
    static constexpr uint32_t kVtxBase = 0x5a00, kHandleStep = 0x40;
    bool geometry = false;
    unsigned gs_verts = 0;
    std::vector<uint32_t> vtx_attr[kLanes]; // [vertex * 256 + word]
    uint32_t gs_handle[kLanes] = {}, gs_cur[kLanes][256] = {}, invocation[kLanes] = {};
    struct GsEvent {
        bool emit;
        unsigned stream;
        std::vector<uint32_t> attr;
    };
    std::vector<GsEvent> gs_events[kLanes];
    std::vector<uint8_t> local[kLanes];
    std::vector<uint8_t> cbuf[16];
    // compute: system registers per lane, s[] of the block, g[] at global_base, LDSLK locks (word -> lane + 1)
    uint32_t tid[kLanes][3] = {}, ctaid[3] = {}, ntid[3] = {1, 1, 1}, nctaid[3] = {1, 1, 1};
    std::vector<uint8_t> shared;
    std::vector<uint8_t> global;
    uint64_t global_base = 0;
    std::vector<uint8_t> lock_owner;
    unsigned barriers = 0;
    // image slots (IMAGE methods): address, width in texels, height, FORMAT word, tile mode; rt_bytes / rt_pack
    // give the texel size and the formatted store of an rt format (SUST.P)
    struct Surf {
        uint64_t addr = 0;
        uint32_t w = 0, h = 0, fmt = 0, tile = 0;
    };
    Surf surf[8];
    unsigned (*rt_bytes)(uint32_t rt) = nullptr;
    void (*rt_pack)(uint32_t rt, const uint32_t v[4], uint8_t* texel) = nullptr;
    unsigned su_ops = 0;
    bool compute = false;        // the program has no SPH (compute), local_bytes gives its l[] size
    uint32_t local_bytes = 0;
    TexFn tex = nullptr;
    void* tex_user = nullptr;
    bool fragment = false;
    bool fallthrough_first = false; // divergent BRA: which side runs first (both must give the same result)
    uint32_t dead = 0, killed = 0;
    const char* error = nullptr;
    uint64_t last = 0; // instruction being executed and its byte offset
    uint32_t last_pc = 0;
    unsigned steps = 0;
    std::vector<unsigned> tex_dims; // TEX/TLD/TXD hw dims seen

    struct Entry {
        int kind; // 0 DIV, 1 SSY, 2 PBK, 3 PCNT
        uint32_t mask, pc, saved;
    };

    bool fail(const char* e) {
        if (!error) error = e;
        return false;
    }

    uint32_t rd(unsigned l, unsigned n) const { return n == 63 ? 0 : r[l][n]; }
    void wr(unsigned l, unsigned n, uint32_t v) { if (n != 63) r[l][n] = v; }
    bool pr(unsigned l, unsigned n, bool neg) const { return (n == 7 ? true : p[l][n]) != neg; }

    uint32_t cb(unsigned bank, uint32_t off) const {
        if (bank >= 16 || off + 4 > cbuf[bank].size()) return 0;
        uint32_t v;
        std::memcpy(&v, &cbuf[bank][off], 4);
        return v;
    }

    // Runs the program (code after the 20 word SPH) on lanes in `lanes`
    bool run(const uint32_t* words, size_t nwords, uint32_t lanes, unsigned max_steps = 1u << 20) {
        const size_t hdr = compute ? 0 : 20;
        if (nwords < hdr) return fail("short program");
        const uint32_t* code = words + hdr;
        const size_t ninst = (nwords - hdr) / 2;
        const uint32_t lbytes = compute ? local_bytes : words[1];
        for (unsigned l = 0; l < kLanes; ++l) local[l].assign(lbytes + 16, 0xcd);
        lock_owner.assign(shared.size() / 4, 0);
        std::vector<Entry> st;
        std::vector<uint32_t> quad_saved;
        uint32_t active = lanes, brk = 0, cont = 0;
        uint32_t pc = 0;
        dead = ~lanes & 0xf, killed = 0;
        auto pop = [&]() -> bool { // after active became empty: resume the next pending path
            while (!active) {
                if (st.empty()) return false;
                Entry e = st.back();
                st.pop_back();
                switch (e.kind) {
                case 0: active = e.mask & ~dead & ~brk & ~cont, pc = e.pc; break;
                case 1: active = e.mask & ~dead & ~brk & ~cont, pc = e.pc; break;
                case 2: active = e.mask & ~dead, brk = e.saved, pc = e.pc; break;
                case 3: active = e.mask & ~dead & ~brk, cont = e.saved, pc = e.pc; break;
                }
            }
            return true;
        };
        while (true) {
            if (++steps > max_steps) return fail("step limit");
            if (pc / 8 >= ninst) return fail("pc out of range");
            const uint64_t i = uint64_t(code[pc / 4]) | uint64_t(code[pc / 4 + 1]) << 32;
            last = i, last_pc = pc;
            const unsigned unit = i & 7, opc = unsigned(i >> 58);
            const unsigned gp = (i >> 10) & 7;
            const bool gneg = (i >> 13) & 1;
            uint32_t ex = 0;
            for (unsigned l = 0; l < kLanes; ++l)
                if (((active >> l) & 1) && pr(l, gp, gneg)) ex |= 1u << l;
            const uint32_t next = pc + 8;
            if (unit == 7) {
                const int32_t rel = int32_t(uint32_t(i >> 26) << 8) >> 8;
                const uint32_t target = next + rel;
                switch (opc) {
                case 0x10: // BRA
                    if (ex == active) pc = target;
                    else if (!ex) pc = next;
                    else if (fallthrough_first) {
                        st.push_back({0, ex, target, 0});
                        active &= ~ex, pc = next;
                    } else {
                        st.push_back({0, active & ~ex, next, 0});
                        active = ex, pc = target;
                    }
                    continue;
                case 0x18: st.push_back({1, active, target, 0}), pc = next; continue;
                case 0x1a: st.push_back({2, active, target, brk}), brk = 0, pc = next; continue;
                case 0x1c: st.push_back({3, active, target, cont}), cont = 0, pc = next; continue;
                case 0x20: // EXIT
                case 0x26: // KIL
                    dead |= ex;
                    if (opc == 0x26) killed |= ex;
                    active &= ~ex;
                    pc = next;
                    if (!active && !pop()) return true;
                    continue;
                case 0x2a: // BRK
                case 0x2c: // CONT
                    if (opc == 0x2a) brk |= ex;
                    else cont |= ex;
                    active &= ~ex;
                    pc = next;
                    if (!active && !pop()) return fail("break/cont without target");
                    continue;
                case 0x30: quad_saved.push_back(active), active = 0xf & ~dead, pc = next; continue;
                case 0x32:
                    if (quad_saved.empty()) return fail("quadpop underflow");
                    active = quad_saved.back(), quad_saved.pop_back(), pc = next;
                    continue;
                default: return fail("unknown flow op");
                }
            }
            if (unit == 4 && opc == 0x10) { // NOP / NOP.S
                pc = next;
                if ((i >> 4) & 1) {
                    if (st.empty() || (st.back().kind != 0 && st.back().kind != 1)) return fail("sync without ssy");
                    active = 0;
                    if (!pop()) return fail("sync stack");
                }
                continue;
            }
            if (!exec(i, ex)) return false;
            pc = next;
        }
    }

    // B operand (kind 46..47) for lane l; flt selects float immediate expansion
    uint32_t opB(uint64_t i, unsigned l, bool flt) const {
        switch ((i >> 46) & 3) {
        case 0: return rd(l, (i >> 26) & 63);
        case 1: return cb((i >> 42) & 15, (i >> 26) & 0xffff);
        case 2: return rd(l, (i >> 49) & 63);
        default: {
            const uint32_t v = (i >> 26) & 0xfffff;
            return flt ? v << 12 : uint32_t(int32_t(v << 12) >> 12);
        }
        }
    }
    uint32_t opC(uint64_t i, unsigned l) const {
        return ((i >> 46) & 3) == 2 ? cb((i >> 42) & 15, (i >> 26) & 0xffff) : rd(l, (i >> 49) & 63);
    }
    static float mods(float x, bool abs, bool neg) {
        if (abs) x = std::fabs(x);
        return neg ? -x : x;
    }
    static bool fcmp(unsigned cc, float a, float b) {
        const bool un = std::isnan(a) || std::isnan(b);
        bool r = false;
        switch (cc & 7) {
        case 0: r = false; break;
        case 1: r = a < b; break;
        case 2: r = a == b; break;
        case 3: r = a <= b; break;
        case 4: r = a > b; break;
        case 5: r = a != b && !un; break;
        case 6: r = a >= b; break;
        case 7: r = !un; break;
        }
        return cc >= 8 ? (r || un) : r;
    }
    static bool icmp(unsigned cc, uint32_t a, uint32_t b, bool sgn) {
        const int64_t x = sgn ? int64_t(int32_t(a)) : int64_t(a), y = sgn ? int64_t(int32_t(b)) : int64_t(b);
        switch (cc) {
        case 1: return x < y;
        case 2: return x == y;
        case 3: return x <= y;
        case 4: return x > y;
        case 5: return x != y;
        case 6: return x >= y;
        case 7: return true;
        default: return false;
        }
    }
    static float round_mode(float x, unsigned m) {
        switch (m) {
        case 0: return std::nearbyint(x);
        case 1: return std::floor(x);
        case 2: return std::ceil(x);
        default: return std::trunc(x);
        }
    }
    static float half_to_float(uint16_t h) {
        const uint32_t e = (h >> 10) & 31, m = h & 1023, sg = uint32_t(h >> 15) << 31;
        if (e == 31) return F(sg | 0x7f800000u | m << 13);
        if (e) return F(sg | (e + 112) << 23 | m << 13);
        return F(sg | U(float(m) * (1.0f / 16777216.0f)));
    }
    static float sat(float x) { return x > 0.0f ? (x < 1.0f ? x : 1.0f) : 0.0f; } // NaN -> 0

    bool exec(uint64_t i, uint32_t ex) {
        const unsigned unit = i & 7, opc = unsigned(i >> 58);
        const unsigned d = (i >> 14) & 63, a = (i >> 20) & 63;
        auto bit = [&](unsigned b) { return bool((i >> b) & 1); };
        uint32_t res[kLanes] = {};
        bool write = true;
        uint32_t lanes_mask = 0xf;

        auto each = [&](auto f) {
            for (unsigned l = 0; l < kLanes; ++l)
                if ((ex >> l) & 1) res[l] = f(l);
        };
        switch (unit) {
        case 0: // float; FSETP: opcode in 60..63, ftz bit 59, condition 55..58
            switch ((i >> 60) == 2 ? 0x08u : opc) {
            case 0x14:
                each([&](unsigned l) {
                    float x = mods(F(rd(l, a)), bit(7), bit(9)) + mods(F(opB(i, l, true)), bit(6), bit(8));
                    return U(bit(49) ? sat(x) : x);
                });
                break;
            case 0x16:
                each([&](unsigned l) {
                    const float x = F(rd(l, a)), y = F(opB(i, l, true));
                    float v = (bit(7) && (x == 0.0f || y == 0.0f)) ? 0.0f : x * y;
                    if (bit(57)) v = -v;
                    return U(bit(5) ? sat(v) : v);
                });
                break;
            case 0x0c:
                each([&](unsigned l) {
                    float v = std::fma(F(rd(l, a)) * (bit(9) ? -1.0f : 1.0f), F(opB(i, l, true)),
                                       F(opC(i, l)) * (bit(8) ? -1.0f : 1.0f));
                    return U(bit(5) ? sat(v) : v);
                });
                break;
            case 0x02: {
                const unsigned pp = (i >> 49) & 7;
                each([&](unsigned l) {
                    const float x = mods(F(rd(l, a)), bit(7), bit(9)), y = mods(F(opB(i, l, true)), bit(6), bit(8));
                    return U(pr(l, pp, bit(52)) ? std::fmin(x, y) : std::fmax(x, y));
                });
                break;
            }
            case 0x08: { // FSETP
                write = false;
                const unsigned pd = (i >> 17) & 7, cc = (i >> 55) & 15, pp = (i >> 49) & 7;
                for (unsigned l = 0; l < kLanes; ++l)
                    if ((ex >> l) & 1) {
                        const float x = mods(F(rd(l, a)), bit(7), bit(9)), y = mods(F(opB(i, l, true)), bit(6), bit(8));
                        if (pd != 7) p[l][pd] = fcmp(cc, x, y) && pr(l, pp, bit(52));
                    }
                break;
            }
            case 0x18: each([&](unsigned l) { return U(mods(F(opB(i, l, true)), bit(6), bit(8))); }); break;
            case 0x32: {
                const unsigned f = (i >> 26) & 15;
                each([&](unsigned l) {
                    const float x = F(rd(l, a));
                    switch (f) {
                    case 0: return U(std::cos(x));
                    case 1: return U(std::sin(x));
                    case 2: return U(std::exp2(x));
                    case 3: return U(std::log2(x));
                    case 4: return U(1.0f / x);
                    case 5: return U(1.0f / std::sqrt(x));
                    default: return 0u;
                    }
                });
                if (f > 5) return fail("bad mufu");
                break;
            }
            case 0x30: { // IPA
                const unsigned mode = (i >> 6) & 3, at = (i >> 32) & 0x3ff, wr_ = (i >> 26) & 63;
                if (((i >> 20) & 63) != 63 || ((i >> 49) & 63) != 63) return fail("ipa index/offset");
                each([&](unsigned l) {
                    float v = F(attr_in[l][at / 4]);
                    if (mode == 1) v *= F(rd(l, wr_));
                    return U(bit(5) ? sat(v) : v);
                });
                break;
            }
            case 0x12: { // QUADOP
                const unsigned sh = (i >> 6) & 7, qop = (i >> 32) & 0xff, b = (i >> 26) & 63;
                uint32_t snap_a[kLanes], snap_b[kLanes];
                for (unsigned l = 0; l < kLanes; ++l) snap_a[l] = rd(l, a), snap_b[l] = rd(l, b);
                each([&](unsigned l) {
                    const unsigned src = sh < 4 ? sh : sh == 4 ? (l ^ 1) : (l ^ 2);
                    const float x = F(snap_a[src]), y = F(snap_b[l]);
                    switch ((qop >> (6 - 2 * l)) & 3) { // Mesa QUADOP(UL, UR, LL, LR)
                    case 0: return U(x + y);
                    case 1: return U(y - x);
                    case 2: return U(x - y);
                    default: return U(y);
                    }
                });
                break;
            }
            default: return fail("unknown float op");
            }
            break;
        case 2: { // 32-bit immediate forms
            const uint32_t imm = uint32_t(i >> 26);
            switch (opc) {
            case 0x0a: each([&](unsigned l) { return U(mods(F(rd(l, a)), bit(7), bit(9)) + F(imm)); }); break;
            case 0x0c:
                each([&](unsigned l) {
                    const float x = F(rd(l, a)), y = F(imm);
                    float v = (bit(7) && (x == 0.0f || y == 0.0f)) ? 0.0f : x * y;
                    return U(bit(5) ? sat(v) : v);
                });
                break;
            case 0x02: each([&](unsigned l) { return (bit(9) ? 0u - rd(l, a) : rd(l, a)) + imm; }); break;
            case 0x04:
                each([&](unsigned l) {
                    const bool hi = bit(6), s = bit(5);
                    const int64_t x = s ? int64_t(int32_t(rd(l, a))) : int64_t(rd(l, a));
                    const int64_t y = s ? int64_t(int32_t(imm)) : int64_t(imm);
                    const uint64_t pr_ = uint64_t(x) * uint64_t(y); // low 64 bits for any signedness
                    return uint32_t(hi ? pr_ >> 32 : pr_);
                });
                break;
            case 0x0e:
                each([&](unsigned l) {
                    const uint32_t x = bit(9) ? ~rd(l, a) : rd(l, a);
                    switch ((i >> 6) & 3) {
                    case 0: return x & imm;
                    case 1: return x | imm;
                    case 2: return x ^ imm;
                    default: return imm;
                    }
                });
                break;
            case 0x06:
                lanes_mask = (i >> 5) & 15;
                each([&](unsigned) { return imm; });
                break;
            default: return fail("unknown imm32 op");
            }
            break;
        }
        case 3: // integer
            switch (opc) {
            case 0x12:
                if (bit(5)) return fail("iadd sat");
                each([&](unsigned l) {
                    const uint64_t x = bit(9) ? 0u - rd(l, a) : rd(l, a), y = bit(8) ? 0u - opB(i, l, false) : opB(i, l, false);
                    const uint64_t r_ = x + y + (bit(6) ? carry[l] : 0u);
                    if (bit(48)) carry[l] = (r_ >> 32) & 1;
                    return uint32_t(r_);
                });
                break;
            case 0x14:
                each([&](unsigned l) {
                    const bool sa = bit(5), sb = bit(7);
                    const int64_t x = sa ? int64_t(int32_t(rd(l, a))) : int64_t(rd(l, a));
                    const int64_t y = sb ? int64_t(int32_t(opB(i, l, false))) : int64_t(opB(i, l, false));
                    const uint64_t pr_ = uint64_t(x) * uint64_t(y); // low 64 bits for any signedness
                    return uint32_t(bit(6) ? pr_ >> 32 : pr_);
                });
                break;
            case 0x18:
                each([&](unsigned l) {
                    uint32_t s = opB(i, l, false);
                    if (bit(9)) s &= 31;
                    return s >= 32 ? 0u : rd(l, a) << s;
                });
                break;
            case 0x16:
                each([&](unsigned l) {
                    uint32_t s = opB(i, l, false);
                    if (bit(9)) s &= 31;
                    if (bit(5)) return uint32_t(int32_t(rd(l, a)) >> (s >= 32 ? 31 : s));
                    return s >= 32 ? 0u : rd(l, a) >> s;
                });
                break;
            case 0x1a:
                each([&](unsigned l) {
                    const uint32_t x = bit(9) ? ~rd(l, a) : rd(l, a), y = bit(8) ? ~opB(i, l, false) : opB(i, l, false);
                    switch ((i >> 6) & 3) {
                    case 0: return x & y;
                    case 1: return x | y;
                    case 2: return x ^ y;
                    default: return y;
                    }
                });
                break;
            case 0x02: {
                const unsigned pp = (i >> 49) & 7;
                each([&](unsigned l) {
                    const uint32_t x = rd(l, a), y = opB(i, l, false);
                    const bool lt = bit(5) ? int32_t(x) < int32_t(y) : x < y;
                    return pr(l, pp, bit(52)) ? (lt ? x : y) : (lt ? y : x);
                });
                break;
            }
            case 0x06: {
                write = false;
                const unsigned pd = (i >> 17) & 7, cc = (i >> 55) & 7, pp = (i >> 49) & 7;
                for (unsigned l = 0; l < kLanes; ++l)
                    if (((ex >> l) & 1) && pd != 7) p[l][pd] = icmp(cc, rd(l, a), opB(i, l, false), bit(5)) && pr(l, pp, bit(52));
                break;
            }
            default: return fail("unknown int op");
            }
            break;
        case 4: // move / convert
            switch (opc) {
            case 0x0b: { // S2R
                const unsigned sr = (i >> 26) & 0xff;
                each([&](unsigned l) -> uint32_t {
                    if (sr >= 0x21 && sr <= 0x23) return tid[l][sr - 0x21];
                    if (sr >= 0x25 && sr <= 0x27) return ctaid[sr - 0x25];
                    if (sr >= 0x29 && sr <= 0x2b) return ntid[sr - 0x29];
                    if (sr >= 0x2d && sr <= 0x2f) return nctaid[sr - 0x2d];
                    if (sr == 0x11) return invocation[l];
                    return sr == 0 ? l : 0u;
                });
                if (sr == 0x11 && !geometry) return fail("s2r invocation id outside a geometry program");
                if (!(sr == 0 || sr == 0x11 || (sr >= 0x21 && sr <= 0x2f && sr != 0x24 && sr != 0x28 && sr != 0x2c))) return fail("s2r sreg");
                break;
            }
            case 0x14: // BAR.SYNC 0, all threads: the whole quad has to arrive together
                if (bar_check(i, ex)) return true;
                return false;
            case 0x0a:
                lanes_mask = (i >> 5) & 15;
                each([&](unsigned l) { return opB(i, l, false); });
                break;
            case 0x08: {
                const unsigned pp = (i >> 49) & 7;
                each([&](unsigned l) { return pr(l, pp, bit(52)) ? rd(l, a) : opB(i, l, false); });
                break;
            }
            case 0x04: // F2F
                if (((i >> 20) & 3) == 2 && ((i >> 23) & 3) == 1) { // F32 from the low half as F16
                    if ((i >> 5) & 0x1f) return fail("f2f.f32.f16 modifiers");
                    each([&](unsigned l) { return U(half_to_float(uint16_t(opB(i, l, false)))); });
                    break;
                }
                if (((i >> 20) & 3) == 1 && ((i >> 23) & 3) == 2) { // F16 into the low half, IEEE nearest even
                    if (((i >> 5) & 0x1f) || ((i >> 49) & 3)) return fail("f2f.f16.f32 modifiers");
                    each([&](unsigned l) { return uint32_t(gpu::sw::f2h(F(opB(i, l, true)))); });
                    break;
                }
                if (((i >> 20) & 3) != 2 || ((i >> 23) & 3) != 2) return fail("f2f size");
                each([&](unsigned l) {
                    float x = mods(F(opB(i, l, true)), bit(6), bit(8));
                    if (bit(7)) x = round_mode(x, (i >> 49) & 3);
                    return U(bit(5) ? sat(x) : x);
                });
                break;
            case 0x05: { // F2I
                const unsigned ds = (i >> 20) & 3;
                if ((ds != 1 && ds != 2) || ((i >> 23) & 3) != 2) return fail("f2i size");
                each([&](unsigned l) {
                    const float x = round_mode(mods(F(opB(i, l, true)), bit(6), bit(8)), (i >> 49) & 3);
                    const bool s = bit(7);
                    const double lo = s ? (ds == 1 ? -32768.0 : -2147483648.0) : 0.0;
                    const double hi = s ? (ds == 1 ? 32767.0 : 2147483647.0) : (ds == 1 ? 65535.0 : 4294967295.0);
                    if (std::isnan(x)) return 0u;
                    const double v = x < lo ? lo : x > hi ? hi : double(x);
                    return s ? uint32_t(int32_t(int64_t(v))) : uint32_t(int64_t(v));
                });
                break;
            }
            case 0x06: // I2F
                if (((i >> 20) & 3) != 2 || ((i >> 23) & 3) != 2) return fail("i2f size");
                each([&](unsigned l) {
                    const uint32_t x = opB(i, l, false);
                    return U(bit(9) ? float(int32_t(x)) : float(x));
                });
                break;
            case 0x07: // I2I
                each([&](unsigned l) {
                    uint32_t x = opB(i, l, false);
                    if (bit(6) && int32_t(x) < 0) x = 0u - x;
                    if (bit(8)) x = 0u - x;
                    return x;
                });
                break;
            default: return fail("unknown move op");
            }
            break;
        case 5: { // local, shared and global memory, atomics
            if (opc >= 0x14 && opc <= 0x17) return atom(i, ex);
            if (opc == 0x35 || opc == 0x37 || opc == 0x3c) return surface(i, ex);
            if (opc == 0x38) return ((i >> 5) & 3) < 3 ? true : fail("membar scope");
            if (opc == 0x20 || opc == 0x21 || opc == 0x24 || opc == 0x25) return gmem(i, ex);
            if (((i >> 5) & 7) != 4) return fail("ld/st type");
            if ((opc == 0x30 || opc == 0x32) && bit(56)) return smem(i, ex, opc == 0x32 ? 2 : 0);
            if (opc == 0x31 || opc == 0x33) return smem(i, ex, opc == 0x33 ? 3 : 1);
            const uint32_t off = (i >> 26) & 0xffffff;
            if (opc == 0x30) {
                for (unsigned l = 0; l < kLanes; ++l)
                    if ((ex >> l) & 1) {
                        const uint32_t ad = rd(l, a) + off;
                        if (ad + 4 > local[l].size()) return fail("ldl out of range");
                        std::memcpy(&res[l], &local[l][ad], 4);
                    }
            } else if (opc == 0x32) {
                write = false;
                for (unsigned l = 0; l < kLanes; ++l)
                    if ((ex >> l) & 1) {
                        const uint32_t ad = rd(l, a) + off, v = rd(l, d);
                        if (ad + 4 > local[l].size()) return fail("stl out of range");
                        std::memcpy(&local[l][ad], &v, 4);
                    }
            } else {
                return fail("unknown mem op");
            }
            break;
        }
        case 6: // attributes, constants, textures
            switch (opc) {
            case 0x00: { // PFETCH: ld p[a + imm16]
                if (!geometry) return fail("pfetch outside a geometry program");
                const uint32_t imm = (i >> 26) & 0xffff;
                for (unsigned l = 0; l < kLanes; ++l)
                    if ((ex >> l) & 1) {
                        const uint32_t v = rd(l, a) + imm;
                        if (v >= gs_verts) return fail("pfetch vertex outside the primitive");
                        wr(l, d, kVtxBase + v);
                    }
                return true;
            }
            case 0x01: { // ALD; vertex address in bits 26..31 (geometry inputs)
                const unsigned at = (i >> 32) & 0x3ff, n = ((i >> 5) & 3) + 1, vr = (i >> 26) & 63;
                if (a != 63 || ((i >> 8) & 3)) return fail("ald indirect / patch / output form");
                for (unsigned l = 0; l < kLanes; ++l)
                    if ((ex >> l) & 1) {
                        if (vr == 63) {
                            for (unsigned k = 0; k < n; ++k) wr(l, d + k, attr_in[l][at / 4 + k]);
                            continue;
                        }
                        const uint32_t v = rd(l, vr) - kVtxBase;
                        if (!geometry || v >= gs_verts) return fail("ald vertex address");
                        for (unsigned k = 0; k < n; ++k) wr(l, d + k, vtx_attr[l][v * 256 + at / 4 + k]);
                    }
                return true;
            }
            case 0x02: { // AST; output handle in bits 49..54 (geometry)
                const unsigned at = (i >> 32) & 0x3ff, n = ((i >> 5) & 3) + 1, s = (i >> 26) & 63, h = (i >> 49) & 63;
                for (unsigned l = 0; l < kLanes; ++l)
                    if ((ex >> l) & 1) {
                        if (geometry != (h != 63)) return fail("ast handle");
                        if (geometry && rd(l, h) != gs_handle[l]) return fail("ast to a stale output handle");
                        for (unsigned k = 0; k < n; ++k) (geometry ? gs_cur[l] : attr_out[l])[at / 4 + k] = rd(l, s + k);
                    }
                return true;
            }
            case 0x07: { // OUT: emit bit 5, restart bit 6, stream in bits 26.. (immediate with 46..47 = 3)
                if (!geometry) return fail("out outside a geometry program");
                const bool em = (i >> 5) & 1, rs = (i >> 6) & 1;
                const unsigned form = (i >> 46) & 3, sreg = (i >> 26) & 63;
                if ((form != 0 && form != 3) || (form == 0 && sreg != 63) || (!em && !rs)) return fail("out form");
                const unsigned stream = form == 3 ? unsigned((i >> 26) & 0xfffff) : 0u;
                if (stream > 3) return fail("out stream");
                for (unsigned l = 0; l < kLanes; ++l)
                    if ((ex >> l) & 1) {
                        if (rd(l, a) != gs_handle[l]) return fail("out of a stale output handle");
                        if (em) gs_events[l].push_back({true, stream, std::vector<uint32_t>(gs_cur[l], gs_cur[l] + 256)});
                        if (rs) gs_events[l].push_back({false, stream, {}});
                        gs_handle[l] += kHandleStep;
                        // the outputs are undefined after an emit
                        if (em) std::memset(gs_cur[l], 0xcd, sizeof(gs_cur[l]));
                        wr(l, d, gs_handle[l]);
                    }
                return true;
            }
            case 0x05: // LDC
                if (((i >> 5) & 7) != 4) return fail("ldc type");
                each([&](unsigned l) { return cb((i >> 42) & 15, rd(l, a) + ((i >> 26) & 0xffff)); });
                break;
            default: { // TEX 0x10, TLD 0x12, TXQ 0x18, TXD 0x1c in bits 59..63; 57..58 select the lod mode
                const unsigned t5 = unsigned(i >> 59);
                if (t5 == 0x10 || t5 == 0x12 || t5 == 0x18 || t5 == 0x1c) return texture(i, ex, t5 << 1);
                return fail("unknown tex-unit op");
            }
            }
            break;
        default: return fail("unknown unit");
        }
        if (write)
            for (unsigned l = 0; l < kLanes; ++l)
                if (((ex >> l) & 1) && ((lanes_mask >> l) & 1)) wr(l, d, res[l]);
        return true;
    }

    static unsigned popc(unsigned m) { return __builtin_popcount(m); }

    bool bar_check(uint64_t i, uint32_t ex) {
        if (((i >> 46) & 3) != 3 || ((i >> 20) & 63) || ((i >> 26) & 0xfff) || ((i >> 49) & 7) != 7) return fail("bar form");
        if (ex != (0xfu & ~dead)) return fail("barrier not reached by all threads");
        ++barriers;
        return true;
    }

    uint8_t* gaddr(uint64_t i, unsigned l, uint32_t off, bool& ok, unsigned bytes = 4) {
        const unsigned a = (i >> 20) & 63;
        const bool wide = (i >> 58) & 1;
        uint64_t ad = rd(l, a);
        if (wide && a != 63) ad |= uint64_t(rd(l, a + 1)) << 32;
        ad = wide ? ad + int64_t(int32_t(off)) : uint32_t(ad + off);
        ok = (ad & (bytes - 1)) == 0 && ad >= global_base && ad - global_base + bytes <= global.size();
        return ok ? &global[ad - global_base] : nullptr;
    }

    bool gmem(uint64_t i, uint32_t ex) {
        const unsigned d = (i >> 14) & 63, opc = unsigned(i >> 58);
        if (((i >> 58) & 1) && ((i >> 20) & 63) != 63 && ((i >> 20) & 1)) return fail("unaligned address pair");
        // types U8, S8, U16, S16, B32, B64, B128: naturally aligned addresses, aligned register tuples
        const unsigned t = (i >> 5) & 7, bytes = t < 2 ? 1 : t < 4 ? 2 : t == 4 ? 4 : t == 5 ? 8 : 16;
        if (t > 6) return fail("ld/st type");
        if (bytes > 4 && d != 63 && (d & (bytes / 4 - 1))) return fail("unaligned register tuple");
        for (unsigned l = 0; l < kLanes; ++l) {
            if (!((ex >> l) & 1)) continue;
            bool ok;
            uint8_t* p_ = gaddr(i, l, uint32_t(i >> 26), ok, bytes);
            if (!ok) return fail("g[] access out of range or misaligned");
            if (opc >= 0x24) {
                for (unsigned w = 0; w < (bytes + 3) / 4; ++w) {
                    const uint32_t v = rd(l, d == 63 ? 63 : d + w);
                    std::memcpy(p_ + 4 * w, &v, bytes < 4 ? bytes : 4);
                }
            } else if (bytes < 4) {
                uint32_t v = 0;
                std::memcpy(&v, p_, bytes);
                if (t == 1) v = uint32_t(int32_t(int8_t(v)));
                if (t == 3) v = uint32_t(int32_t(int16_t(v)));
                wr(l, d, v);
            } else {
                for (unsigned w = 0; w < bytes / 4; ++w) {
                    uint32_t v;
                    std::memcpy(&v, p_ + 4 * w, 4);
                    if (d != 63) wr(l, d + w, v);
                }
            }
        }
        return true;
    }

    // kind 0 LDS, 1 LDSLK, 2 STS, 3 STSUL
    bool smem(uint64_t i, uint32_t ex, int kind) {
        const unsigned d = (i >> 14) & 63, a = (i >> 20) & 63, pd = (i >> 50) & 7;
        const uint32_t off = (i >> 26) & 0xffffff;
        if (lock_owner.size() != shared.size() / 4) lock_owner.assign(shared.size() / 4, 0);
        uint32_t vals[kLanes] = {};
        for (unsigned l = 0; l < kLanes; ++l)
            if ((ex >> l) & 1) vals[l] = rd(l, d);
        for (unsigned l = 0; l < kLanes; ++l) {
            if (!((ex >> l) & 1)) continue;
            const uint32_t ad = rd(l, a) + off;
            if ((ad & 3) || ad + 4 > shared.size()) return fail("s[] access out of range");
            uint8_t& own = lock_owner[ad / 4];
            if (kind >= 2) {
                if (kind == 3 && own != l + 1) return fail("stsul without the lock");
                std::memcpy(&shared[ad], &vals[l], 4);
                if (kind == 3) own = 0;
                continue;
            }
            uint32_t v;
            std::memcpy(&v, &shared[ad], 4);
            wr(l, d, v);
            if (kind == 1) {
                const bool got = !own;
                if (got) own = uint8_t(l + 1);
                if (pd != 7) p[l][pd] = got;
            }
        }
        return true;
    }

    // Block-linear address of byte column xb, row y of slot k (envytools g80-surface, GF100 GOB 64 x 8, one GOB
    // wide blocks, Z tiling masked); e2d adds zoff 256-byte units. Out of range accesses are compiler bugs here.
    bool su_addr(unsigned k, uint32_t xb, uint32_t y, uint32_t zoff, unsigned size, uint64_t& a) {
        const Surf& s = surf[k];
        const unsigned rt = (s.fmt >> 4) & 0xff, bytes = rt_bytes ? rt_bytes(rt) : 0;
        if (!bytes || (s.h & 0x100000) || (s.tile & 0xf) || (s.tile >> 8)) return fail("su slot");
        const uint64_t wb = uint64_t(s.w) * bytes;
        if (xb % size || xb + size > wb || y >= (s.h & 0xffff)) return fail("su access out of the slot");
        const unsigned ty = (s.tile >> 4) & 0xf, bh = 8u << ty;
        const uint64_t bx = (wb + 63) / 64;
        a = s.addr + uint64_t(zoff) * 256 + (xb / 64 + uint64_t(y / bh) * bx) * (512ull << ty) + (y % bh) / 8 * 512 +
            xb % 64 + (y % 8) * 64;
        if (a < global_base || a - global_base + size > global.size()) return fail("su address outside g[]");
        return true;
    }

    // SULD.B (0x35), SUST.P (0x37), SULEA (0x3c) with an immediate slot
    bool surface(uint64_t i, uint32_t ex) {
        const unsigned opc = unsigned(i >> 58), k = (i >> 26) & 7, dim = (i >> 44) & 3, c = (i >> 20) & 63, d = (i >> 14) & 63;
        if (!((i >> 46) & 1) || ((i >> 47) & 3) || ((i >> 29) & 7) || dim == 2) return fail("su form");
        const unsigned nc = dim == 0 ? 1 : dim == 1 ? 2 : 3;
        if (c % (nc > 2 ? 4 : nc)) return fail("su unaligned coordinates");
        static const unsigned kSize[8] = {1, 1, 2, 2, 4, 8, 16, 0};
        const unsigned t = (i >> 5) & 7;
        ++su_ops;
        for (unsigned l = 0; l < kLanes; ++l) {
            if (!((ex >> l) & 1)) continue;
            const uint32_t x = rd(l, c), y = nc > 1 ? rd(l, c + 1) : 0, z = nc > 2 ? rd(l, c + 2) : 0;
            const unsigned bytes = rt_bytes ? rt_bytes((surf[k].fmt >> 4) & 0xff) : 0;
            uint64_t a;
            if (opc == 0x35) { // raw bytes, zero extended
                const unsigned n = kSize[t], w = n < 4 ? 1 : n / 4;
                if (t == 1 || t == 3 || t == 7 || n != bytes || d % w) return fail("suld.b type");
                if (!su_addr(k, x, y, z, n, a)) return false;
                for (unsigned q = 0; q < w; ++q) {
                    uint32_t v = 0;
                    std::memcpy(&v, &global[a - global_base + 4 * q], n < 4 ? n : 4);
                    wr(l, d + q, v);
                }
            } else if (opc == 0x37) { // formatted: all four components
                if (t || ((i >> 49) & 15) != 15 || d % 4 || !rt_pack) return fail("sust.p form");
                if (!su_addr(k, x * bytes, y, z, bytes, a)) return false;
                const uint32_t v[4] = {rd(l, d), rd(l, d + 1), rd(l, d + 2), rd(l, d + 3)};
                rt_pack((surf[k].fmt >> 4) & 0xff, v, &global[a - global_base]);
            } else {
                if (t != 4 || d % 2 || ((i >> 54) & 7) != 7) return fail("sulea form");
                if (!su_addr(k, x, y, z, 4, a)) return false;
                wr(l, d, uint32_t(a)), wr(l, d + 1, uint32_t(a >> 32));
            }
        }
        return true;
    }

    bool atom(uint64_t i, uint32_t ex) {
        const unsigned op = (i >> 5) & 15, d = (i >> 43) & 63, s = (i >> 14) & 63, n = (i >> 49) & 63;
        const bool sgn = (i >> 59) & 1;
        if (sgn != bool((i >> 9) & 1) || (sgn && op != 0 && op != 1 && op != 2) || op > 9) return fail("atom form");
        if (op != 9 && n != 63) return fail("atom operand slot");
        const uint32_t o = uint32_t((i >> 26) & 0x3f) | uint32_t((i >> 32) & 0x7ff) << 6 | uint32_t((i >> 55) & 7) << 17;
        const uint32_t off = uint32_t(int32_t(o << 12) >> 12);
        for (unsigned l = 0; l < kLanes; ++l) { // lanes in order: each one sees the previous lanes' results
            if (!((ex >> l) & 1)) continue;
            bool ok;
            uint8_t* p_ = gaddr(i, l, off, ok);
            if (!ok) return fail("atom out of range");
            uint32_t old, v = rd(l, s), r;
            std::memcpy(&old, p_, 4);
            switch (op) {
            case 0: r = old + v; break;
            case 1: r = sgn ? (int32_t(v) < int32_t(old) ? v : old) : (v < old ? v : old); break;
            case 2: r = sgn ? (int32_t(v) > int32_t(old) ? v : old) : (v > old ? v : old); break;
            case 5: r = old & v; break;
            case 6: r = old | v; break;
            case 7: r = old ^ v; break;
            case 8: r = v; break;
            case 9: r = old == v ? rd(l, n) : old; break;
            default: return fail("atom op not used by the compiler");
            }
            std::memcpy(p_, &r, 4);
            wr(l, d, old);
        }
        return true;
    }

    bool texture(uint64_t i, uint32_t ex, unsigned opc) {
        TexOp t{};
        t.op = opc, t.tic = (i >> 32) & 0xff, t.mask = (i >> 46) & 15, t.dim = (i >> 51) & 7;
        t.shadow = (i >> 56) & 1, t.deriv_all = (i >> 45) & 1, t.lanes = ex;
        t.lod_mode = opc == 0x24 ? unsigned((i >> 57) & 1) : unsigned((i >> 57) & 3);
        const unsigned d = (i >> 14) & 63, s0 = (i >> 20) & 63, s1 = (i >> 26) & 63;
        unsigned n0 = 1, n1 = 0;
        const bool offs = opc != 0x30 && ((i >> 54) & 1);
        t.ms = opc == 0x24 && ((i >> 55) & 1);
        if (opc != 0x24 && opc != 0x30 && ((i >> 55) & 1)) return fail("ms bit outside TLD");
        if (opc == 0x30) {
            if (((i >> 54) & 7) != 0 || s1 != 63 || ((i >> 7) & 3) != 1) return fail("txq form");
        } else {
            static const unsigned nc[8] = {1, 2, 2, 3, 3, 0, 3, 4};
            n0 = nc[t.dim];
            if (!n0) return fail("bad tex dim");
            tex_dims.push_back(t.dim);
            if (((i >> 7) & 3) != 2) return fail("tex not p-mode");
            const unsigned crd = t.dim == 4 || t.dim == 6 || t.dim == 7 ? 3 : t.dim >= 2 ? 2 : 1;
            if (opc == 0x38) n1 = 2 * crd;
            else if (opc == 0x24) n1 = t.lod_mode;
            else n1 = (t.lod_mode >= 2 ? 1 : 0) + (t.shadow ? 1 : 0);
            if (offs && (t.dim == 6 || t.dim == 7)) return fail("tex offsets on a cube map");
            if (offs && opc == 0x38) ++n0; // after the coordinates
            else if (offs) ++n1;           // after lod / bias, before the reference
            if (t.ms) {
                if (t.dim != 2 && t.dim != 3) return fail("multisampled TLD not 2D");
                ++n1;
            }
            if (n0 > 4 || n1 > 4) return fail("texture tuple longer than four registers");
        }
        auto align_ok = [](unsigned reg, unsigned n) { return n <= 1 || reg % (n > 2 ? 4 : n) == 0; };
        const unsigned nd = popc(t.mask);
        if (!align_ok(d, nd) || !align_ok(s0, n0) || !align_ok(s1, n1)) return fail("unaligned texture tuple");
        if ((n1 == 0) != (s1 == 63)) return fail("texture s1 presence mismatch");
        for (unsigned l = 0; l < kLanes; ++l)
            for (unsigned k = 0; k < 4; ++k) {
                t.s0[k][l] = k < n0 ? rd(l, s0 + k) : 0;
                t.s1[k][l] = k < n1 ? rd(l, s1 + k) : 0;
            }
        if (offs) { // one offset word for the quad, taken out of its tuple
            uint32_t (*v)[4] = opc == 0x38 ? t.s0 : t.s1;
            const unsigned at = opc == 0x38 ? n0 - 1 : opc == 0x24 ? t.lod_mode : (t.lod_mode >= 2 ? 1 : 0);
            unsigned l0 = 0;
            while (l0 + 1 < kLanes && !((ex >> l0) & 1)) ++l0;
            const uint32_t w = v[at][l0];
            for (unsigned l = 0; l < kLanes; ++l)
                if (((ex >> l) & 1) && v[at][l] != w) return fail("texel offsets differ between lanes");
            if (w >> 12) return fail("texel offset word with high bits");
            for (unsigned k = 0; k < 3; ++k) t.off[k] = int8_t(int8_t((w >> (4 * k)) << 4) >> 4);
            for (unsigned k = at; k + 1 < 4; ++k)
                for (unsigned l = 0; l < kLanes; ++l) v[k][l] = v[k + 1][l];
        }
        if (t.ms) // the sample index follows lod and offset, which are taken out above
            for (unsigned l = 0; l < kLanes; ++l) t.sample[l] = t.s1[n1 - 1 - offs][l];
        uint32_t out[4][4] = {};
        if (tex) tex(tex_user, t, out);
        for (unsigned l = 0; l < kLanes; ++l) {
            if (!((ex >> l) & 1)) continue;
            unsigned k = 0;
            for (unsigned c = 0; c < 4; ++c)
                if ((t.mask >> c) & 1) wr(l, d + k++, out[c][l]);
        }
        return true;
    }
};

} // namespace sim
