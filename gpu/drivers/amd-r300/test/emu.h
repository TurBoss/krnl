// Model of the R300 to R500 drawing engines for host tests, from the register references (r3xx, r5xx): command
// processor with microcode, 2D fills and blits, vertices around the vertex shader (TCL bypass), rasterizer, fragment
// programs of both encodings, texture units, depth, stencil, blending, tiled memory and host data path surfaces.
// Precision and level of detail are ideal; the order of bytes in tiles is the model's own, which no document has:
// the driver has to agree with itself among colour, depth, texture units and the CPU's surfaces.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/model.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace emu {

struct Vec4 {
    double v[4];
};

// Offset in a tiled surface of linear byte offset o: macro tiles of 2 KiB (128 bytes x 16 rows of micro tiles of 16
// bytes x 2 rows, or 256 bytes x 8 rows without), in rows of pitch bytes. The permutations are the model's own.
inline uint64_t tile_at(uint64_t o, uint32_t pitch, bool macro, bool micro) {
    if (!macro) return o;
    const uint32_t tw = micro ? 128 : 256, th = micro ? 16 : 8, tpr = pitch / tw;
    const uint64_t y = o / pitch, ty = y / th;
    const uint32_t xb = static_cast<uint32_t>(o % pitch), ix = xb % tw, iy = static_cast<uint32_t>(y % th);
    uint32_t tx = xb / tw;
    if (!(tpr & 1)) tx ^= static_cast<uint32_t>(ty & 1);
    uint32_t inner;
    if (micro) {
        const uint32_t mi = iy / 2 * 8 + ix / 16, within = (iy & 1) * 16 + ix % 16;
        inner = ((mi * 37 + 11) & 63) * 32 + (within ^ 0x18);
    } else {
        inner = ((iy * 3 + 1) & 7) * 256 + (ix ^ 0x18);
    }
    return (ty * tpr + tx) * 2048 + inner;
}

// --- fragment programs (US) on the four pixels of a quad ---

constexpr int kLanes = 4;
constexpr double kOmod[8] = {1, 2, 4, 8, 0.5, 0.25, 0.125, 1};

struct UsQuad {
    Vec4 t[kLanes][128] = {};
    Vec4 out[kLanes] = {};
    uint32_t written = 0; // output components, bit k
    // op 1: LD, 3: PROJ
    std::function<void(uint32_t unit, uint32_t op, const Vec4* coord, Vec4* out)> sample;
    std::function<void(const std::string&)> fail;
    void error(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char s[160];
        snprintf(s, sizeof(s), f, a, b);
        fail(s);
    }
};

inline double us_mod(double v, uint32_t m) { return m == 1 ? -v : m == 2 ? std::fabs(v) : m == 3 ? -std::fabs(v) : v; }
inline double us_presub(uint32_t op, double s0, double s1) { return op == 0 ? 1 - 2 * s0 : op == 1 ? s1 - s0 : op == 2 ? s1 + s0 : 1 - s0; }
inline double us_alpha_op(UsQuad& q, uint32_t op, double a, double b, double c, double dot, bool has_dot) {
    switch (op) {
    case 0: return a * b + c;
    case 1: return has_dot ? dot : (q.error("alpha DP without a dot product in the RGB unit"), 0.0);
    case 2: return std::min(a, b);
    case 3: return std::max(a, b);
    case 7: return a - std::floor(a);
    case 8: return std::exp2(a);
    case 9: return std::log2(a);
    case 10: return 1 / a;
    case 11: return 1 / std::sqrt(std::fabs(a));
    default: return q.error("alpha operation %u", op), 0.0;
    }
}

// R300 and R400 (r3xx US_TEX_INST, US_ALU_RGB_ADDR, US_ALU_ALPHA_ADDR, US_ALU_RGB_INST, US_ALU_ALPHA_INST)
struct R300Prog {
    const uint32_t *tex = nullptr, *raddr = nullptr, *aaddr = nullptr, *rinst = nullptr, *ainst = nullptr;
    uint32_t ntex = 0, nalu = 0;
    const uint32_t* consts = nullptr; // four S16E7 words each
    uint32_t nconst = 0;
};
inline double float24(uint32_t w) {
    const uint32_t e = w >> 16 & 127, m = w & 0xffff;
    if (!e) return 0;
    const double v = std::ldexp(1.0 + m / 65536.0, static_cast<int>(e) - 63);
    return w >> 23 & 1 ? -v : v;
}

inline void us_r300(const R300Prog& p, UsQuad& q) {
    for (uint32_t i = 0; i < p.ntex; ++i) {
        const uint32_t w = p.tex[i], src = w & 31, dst = w >> 6 & 31, op = w >> 15 & 7;
        if ((op != 1 && op != 3) || (w & 0xfffc0020u)) return q.error("TEX instruction %x", w);
        Vec4 c[kLanes], r[kLanes];
        for (int l = 0; l < kLanes; ++l) c[l] = q.t[l][src];
        q.sample(w >> 11 & 15, op, c, r);
        for (int l = 0; l < kLanes; ++l) q.t[l][dst] = r[l];
    }
    uint32_t prev_written[2] = {~0u, ~0u}; // temporaries the previous instruction wrote
    bool prev_nop = true;
    for (uint32_t i = 0; i < p.nalu; ++i) {
        const uint32_t ra = p.raddr[i], aa = p.aaddr[i], ri = p.rinst[i], ai = p.ainst[i];
        for (int n = 0; n < 3; ++n)
            for (const uint32_t a : {ra >> (6 * n) & 63, aa >> (6 * n) & 63})
                if ((a & 32) && (a & 31) >= p.nconst) return q.error("constant %u", a & 31);
        if ((ra >> 29) || (aa >> 25 & 3) || (aa & 1u << 27)) return q.error("output target %x %x", ra, aa);
        bool srcp[2] = {}; // the presubtract of the RGB and of the alpha sources is read
        for (int k = 0; k < 3; ++k) {
            const uint32_t rs = ri >> (7 * k) & 31, as = ai >> (7 * k) & 31;
            srcp[0] |= (rs >= 15 && rs <= 18) || (as >= 12 && as <= 14), srcp[1] |= rs == 19 || as == 15;
            if (rs > 22) return q.error("RGB argument %u", rs);
            if (as > 18) return q.error("alpha argument %u", as);
        }
        for (int t = 0; t < 2 && !prev_nop; ++t) {
            const uint32_t ad = t ? aa : ra, op = (t ? ai : ri) >> 21 & 3;
            for (int n = 0; srcp[t] && n < (op == 1 || op == 2 ? 2 : 1); ++n) {
                const uint32_t a = ad >> (6 * n) & 63;
                if (!(a & 32) && (a == prev_written[0] || a == prev_written[1])) return q.error("presubtract of t%u right after it was written, without NOP", a);
            }
        }
        const uint32_t rop = ri >> 23 & 15, aop = ai >> 23 & 15;
        Vec4 rgb[kLanes];
        double alpha[kLanes];
        for (int l = 0; l < kLanes; ++l) {
            auto reg = [&](uint32_t a) -> Vec4 {
                if (!(a & 32)) return q.t[l][a & 31];
                Vec4 v;
                for (int k = 0; k < 4; ++k) v.v[k] = float24(p.consts[(a & 31) * 4 + k]);
                return v;
            };
            Vec4 rs[3], as[3];
            for (int n = 0; n < 3; ++n) rs[n] = reg(ra >> (6 * n) & 63), as[n] = reg(aa >> (6 * n) & 63);
            double rsp[3];
            for (int k = 0; k < 3; ++k) rsp[k] = us_presub(ri >> 21 & 3, rs[0].v[k], rs[1].v[k]);
            const double asp = us_presub(ai >> 21 & 3, as[0].v[3], as[1].v[3]);
            auto rgb_arg = [&](int k, double* o) {
                const uint32_t s = ri >> (7 * k) & 31, m = ri >> (7 * k + 5) & 3;
                for (int c = 0; c < 3; ++c) {
                    double v;
                    if (s < 12) v = s % 4 ? rs[s / 4].v[s % 4 - 1] : rs[s / 4].v[c];
                    else if (s < 15) v = as[s - 12].v[3];
                    else if (s == 15) v = rsp[c];
                    else if (s < 19) v = rsp[s - 16];
                    else v = s == 19 ? asp : s == 20 ? 0 : s == 21 ? 1 : 0.5;
                    o[c] = us_mod(v, m);
                }
            };
            auto alpha_arg = [&](int k) {
                const uint32_t s = ai >> (7 * k) & 31, m = ai >> (7 * k + 5) & 3;
                const double v = s < 9 ? rs[s / 3].v[s % 3] : s < 12 ? as[s - 9].v[3] : s < 15 ? rsp[s - 12] : s == 15 ? asp : s == 16 ? 0 : s == 17 ? 1 : 0.5;
                return us_mod(v, m);
            };
            double A[3], B[3], C[3];
            rgb_arg(0, A), rgb_arg(1, B), rgb_arg(2, C);
            const double a0 = alpha_arg(0), a1 = alpha_arg(1), a2 = alpha_arg(2);
            const double dot3 = A[0] * B[0] + A[1] * B[1] + A[2] * B[2], dot = rop == 2 ? dot3 + a0 * a1 : dot3;
            double a = us_alpha_op(q, aop, a0, a1, a2, dot, rop == 1 || rop == 2) * kOmod[ai >> 27 & 7];
            if (ai >> 30 & 1) a = sat(a);
            alpha[l] = a;
            for (int c = 0; c < 3; ++c) {
                double v;
                switch (rop) {
                case 0: v = A[c] * B[c] + C[c]; break;
                case 1: case 2: v = dot; break;
                case 4: v = std::min(A[c], B[c]); break;
                case 5: v = std::max(A[c], B[c]); break;
                case 9: v = A[c] - std::floor(A[c]); break;
                case 10: v = a; break;
                default: return q.error("RGB operation %u", rop);
                }
                v *= kOmod[ri >> 27 & 7];
                rgb[l].v[c] = ri >> 30 & 1 ? sat(v) : v;
            }
        }
        const uint32_t rd = ra >> 18 & 31, rmask = ra >> 23 & 7, omask = ra >> 26 & 7, ad = aa >> 18 & 31;
        for (int l = 0; l < kLanes; ++l) {
            for (int c = 0; c < 3; ++c) {
                if (rmask >> c & 1) q.t[l][rd].v[c] = rgb[l].v[c];
                if (omask >> c & 1) q.out[l].v[c] = rgb[l].v[c];
            }
            if (aa & 1u << 23) q.t[l][ad].v[3] = alpha[l];
            if (aa & 1u << 24) q.out[l].v[3] = alpha[l];
        }
        q.written |= omask | (aa & 1u << 24 ? 8u : 0u);
        prev_written[0] = rmask ? rd : ~0u, prev_written[1] = aa & 1u << 23 ? ad : ~0u, prev_nop = ri >> 31;
    }
    if (q.written != 15) q.error("the program writes output components %x", q.written);
}

// R500: six words an instruction (r5xx US_CMN_INST, US_ALU_RGB_ADDR, US_ALU_ALPHA_ADDR, US_ALU_RGB_INST,
// US_ALU_ALPHA_INST, US_ALU_RGBA_INST; US_TEX_INST, US_TEX_ADDR)
struct R500Prog {
    const uint32_t* inst = nullptr;
    uint32_t start = 0, end = 0;
    const float* consts = nullptr;
    uint32_t nconst = 0;
};

inline void us_r500(const R500Prog& p, UsQuad& q) {
    bool pending[128] = {}, acquired = false; // texture results behind the semaphore
    uint32_t prev_written[2] = {~0u, ~0u};
    bool prev_nop = true;
    for (uint32_t pc = p.start;; ++pc) {
        if (pc > p.end || pc >= 512) return q.error("the program runs past its end %u", p.end);
        const uint32_t* w = &p.inst[size_t{pc} * 6];
        const uint32_t type = w[0] & 3;
        if ((w[0] & 4) && acquired) std::fill(std::begin(pending), std::end(pending), false), acquired = false;
        if (type == 2) return q.error("flow control at %u", pc);
        if (type == 3) {
            const uint32_t op = w[1] >> 22 & 7, src = w[2] & 127, dst = w[2] >> 16 & 127;
            const uint32_t mask = (w[0] >> 11 & 7) | (w[0] >> 14 & 1) << 3;
            if ((op != 1 && op != 3) || (w[2] & (1u << 7 | 1u << 23))) return q.error("TEX instruction %x %x", w[1], w[2]);
            if (pending[src]) return q.error("TEX reads t%u, a texture result, without waiting for it", src);
            Vec4 c[kLanes], r[kLanes];
            for (int l = 0; l < kLanes; ++l)
                for (int k = 0; k < 4; ++k) c[l].v[k] = q.t[l][src].v[w[2] >> (8 + 2 * k) & 3];
            q.sample(w[1] >> 16 & 15, op, c, r);
            for (int l = 0; l < kLanes; ++l)
                for (int k = 0; k < 4; ++k)
                    if (mask >> k & 1) q.t[l][dst].v[k] = r[l].v[w[2] >> (24 + 2 * k) & 3];
            pending[dst] = true, acquired |= (w[1] >> 25 & 1) != 0, prev_written[0] = prev_written[1] = ~0u, prev_nop = true;
        } else {
            // sources of the two address words: 8 bits, a constant bit, a relative bit
            uint32_t addr[2][3];
            bool cst[2][3];
            for (int t = 0; t < 2; ++t)
                for (int n = 0; n < 3; ++n) {
                    const uint32_t f = w[1 + t] >> (10 * n);
                    addr[t][n] = f & 0xff, cst[t][n] = f >> 8 & 1;
                    if (f >> 9 & 1) return q.error("relative address at %u", pc);
                    if (cst[t][n] && addr[t][n] >= p.nconst) return q.error("constant %u", addr[t][n]);
                    if (!cst[t][n] && addr[t][n] >= 128) return q.error("temporary %u", addr[t][n]);
                }
            const uint32_t sel[2][3] = {{w[3] & 3, w[3] >> 13 & 3, w[5] >> 12 & 3}, {w[4] >> 12 & 3, w[4] >> 19 & 3, w[5] >> 25 & 3}};
            bool reads[2][3] = {};
            for (int t = 0; t < 2; ++t)
                for (int k = 0; k < 3; ++k) {
                    if (sel[t][k] < 3) reads[t][sel[t][k]] = true;
                    else reads[t][0] = reads[t][1] = true;
                }
            for (int t = 0; t < 2; ++t)
                for (int n = 0; n < 3; ++n) {
                    if (!reads[t][n] || cst[t][n]) continue;
                    if (pending[addr[t][n]]) return q.error("t%u, a texture result, read without waiting for it", addr[t][n]);
                    const uint32_t op = w[1 + t] >> 30;
                    const bool pre = (sel[t][0] == 3 || sel[t][1] == 3 || sel[t][2] == 3) && (n == 0 || (n == 1 && (op == 1 || op == 2)));
                    if (pre && !prev_nop && (addr[t][n] == prev_written[0] || addr[t][n] == prev_written[1]))
                        return q.error("presubtract of t%u right after it was written, without NOP", addr[t][n]);
                }
            const uint32_t rop = w[5] & 15, aop = w[4] & 15;
            Vec4 rgb[kLanes];
            double alpha[kLanes];
            for (int l = 0; l < kLanes; ++l) {
                Vec4 s[2][4]; // sources and the presubtract of each table
                for (int t = 0; t < 2; ++t) {
                    for (int n = 0; n < 3; ++n) {
                        if (cst[t][n])
                            for (int k = 0; k < 4; ++k) s[t][n].v[k] = p.consts[addr[t][n] * 4 + k];
                        else
                            s[t][n] = q.t[l][addr[t][n]];
                    }
                    for (int k = 0; k < 4; ++k) s[t][3].v[k] = us_presub(w[1 + t] >> 30, s[t][0].v[k], s[t][1].v[k]);
                }
                auto comp = [&](const Vec4& v, uint32_t z) {
                    if (z == 7) q.error("swizzle 7");
                    return z < 4 ? v.v[z] : z == 4 ? 0.0 : z == 5 ? 0.5 : 1.0;
                };
                auto rgb_arg = [&](uint32_t sl, uint32_t swz, uint32_t m, double* o) {
                    for (int c = 0; c < 3; ++c) o[c] = us_mod(comp(s[0][sl], swz >> (3 * c) & 7), m);
                };
                double A[3], B[3], C[3];
                rgb_arg(sel[0][0], w[3] >> 2 & 0x1ff, w[3] >> 11 & 3, A);
                rgb_arg(sel[0][1], w[3] >> 15 & 0x1ff, w[3] >> 24 & 3, B);
                rgb_arg(sel[0][2], w[5] >> 14 & 0x1ff, w[5] >> 23 & 3, C);
                const double a0 = us_mod(comp(s[1][sel[1][0]], w[4] >> 14 & 7), w[4] >> 17 & 3);
                const double a1 = us_mod(comp(s[1][sel[1][1]], w[4] >> 21 & 7), w[4] >> 24 & 3);
                const double a2 = us_mod(comp(s[1][sel[1][2]], w[5] >> 27 & 7), w[5] >> 30 & 3);
                const double dot3 = A[0] * B[0] + A[1] * B[1] + A[2] * B[2], dot = rop == 2 ? dot3 + a0 * a1 : dot3;
                double a = us_alpha_op(q, aop, a0, a1, a2, dot, rop == 1 || rop == 2) * kOmod[w[4] >> 26 & 7];
                if (w[0] >> 20 & 1) a = sat(a);
                alpha[l] = a;
                for (int c = 0; c < 3; ++c) {
                    double v;
                    switch (rop) {
                    case 0: v = A[c] * B[c] + C[c]; break;
                    case 1: case 2: v = dot; break;
                    case 4: v = std::min(A[c], B[c]); break;
                    case 5: v = std::max(A[c], B[c]); break;
                    case 9: v = A[c] - std::floor(A[c]); break;
                    case 10: v = a; break;
                    default: return q.error("RGB operation %u", rop);
                    }
                    v *= kOmod[w[3] >> 26 & 7];
                    rgb[l].v[c] = w[0] >> 19 & 1 ? sat(v) : v;
                }
            }
            const uint32_t rd = w[5] >> 4 & 127, ad = w[4] >> 4 & 127, rmask = w[0] >> 11 & 7, omask = w[0] >> 15 & 7;
            const bool awrite = w[0] >> 14 & 1, aout = w[0] >> 18 & 1;
            if ((w[5] | w[4]) & 1u << 11) return q.error("relative destination at %u", pc);
            if ((omask || aout) && (type != 1 || (w[3] >> 29 & 3) || (w[4] >> 29 & 3))) return q.error("output of instruction %u of type %u", pc, type);
            for (int l = 0; l < kLanes; ++l) {
                for (int c = 0; c < 3; ++c) {
                    if (rmask >> c & 1) q.t[l][rd].v[c] = rgb[l].v[c];
                    if (omask >> c & 1) q.out[l].v[c] = rgb[l].v[c];
                }
                if (awrite) q.t[l][ad].v[3] = alpha[l];
                if (aout) q.out[l].v[3] = alpha[l];
            }
            if (rmask) pending[rd] = false;
            if (awrite) pending[ad] = false;
            q.written |= omask | (aout ? 8u : 0u);
            prev_written[0] = rmask ? rd : ~0u, prev_written[1] = awrite ? ad : ~0u, prev_nop = w[0] >> 9 & 1;
        }
        if (w[0] & 1u << 8) {
            if (pc != p.end) return q.error("last instruction %u before the end %u", pc, p.end);
            break;
        }
    }
    if (q.written != 15) q.error("the program writes output components %x", q.written);
}

// --- the card ---

struct Card {
    enum Chip { kR300, kRv350, kRs480, kR420, kRv515, kR520 } chip = kRv350;
    bool r500() const { return chip >= kRv515; }
    bool r400_up() const { return chip >= kRs480; }
    std::vector<uint8_t> vram;
    uint32_t base = 0; // address of video memory for the engines
    std::function<void(const std::string&)> error;

    std::vector<uint32_t> reg = std::vector<uint32_t>(0x10000 / 4);
    uint32_t pll[64] = {};
    std::vector<uint64_t> me_ram; // CP microcode
    uint32_t me_addr = 0, me_hi = 0, rptr = 0;
    bool cp_started = false;
    std::vector<uint32_t> us_inst = std::vector<uint32_t>(512 * 6); // R500 fragment program memory
    std::vector<float> us_const = std::vector<float>(256 * 4);
    uint32_t us_index = 0, us_word = 0;
    std::vector<uint32_t> host; // HOST_DATA of a blit that waits for it
    size_t host_need = 0;
    struct Surface {
        bool mapped = false;
        uint32_t lower = 0, upper = 0, pitch = 0;
        bool micro = false;
    } surf[8];
    // what the caches hold and memory has not, what was drawn since the last flush, what the CPU may read old
    bool color_dirty = false, depth_dirty = false, dirty_2d = false, hdp_stale = false;
    uint64_t drawn_lo = ~uint64_t{0}, drawn_hi = 0;
    struct Cached {
        uint64_t at = 0, size = 0, hash = 0;
    } cached[16];
    uint32_t busy = 0;
    uint64_t triangles = 0, pixels = 0, fills = 0, blits = 0, packets = 0, kicks = 0, quads = 0;
    uint64_t zmask_clears = 0, hiz_clears = 0, resolves = 0, pruned = 0;
    // HyperZ. Zmask RAM: a state per tile, 0 cleared, 1 compressed (depth in zside, memory spoilt), 2 in memory, 3 never
    // cleared. Every tile written compressed is compressed when the Z cache is flushed. HiZ RAM: a floor per 4x4 block.
    std::vector<uint8_t> zstate;
    std::vector<std::vector<uint32_t>> zside;
    struct Pending {
        uint32_t slot;
        int x, y;
    };
    std::vector<Pending> zpending;
    uint64_t zowner = ~uint64_t{0}, howner = ~uint64_t{0}; // depth buffers the RAMs were first used with after a clear
    uint32_t zgeom_pitch = 0, zgeom_tile = 0;
    std::vector<int16_t> hram;
    bool hstale = false;           // the HiZ owner's depth changed without HiZ
    std::vector<uint64_t> hwritten; // depth buffers changed without HiZ since its clear, while it has no owner
    UsQuad quad;

    uint32_t R(uint32_t off) const { return reg[off / 4]; }
    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char t[200];
        snprintf(t, sizeof(t), f, a, b);
        error(t);
    }
    bool clean() const {
        bool mapped = false;
        for (const Surface& s : surf) mapped |= s.mapped;
        return !color_dirty && !depth_dirty && !dirty_2d && !hdp_stale && !mapped;
    }

    // --- registers ---
    uint32_t read(uint32_t off) {
        switch (off) {
        case 0x0e40: return busy ? --busy, 64u | 1u << 31 : 64u; // RBBM_STATUS: free FIFO entries, GUI_ACTIVE
        case 0x0710: return rptr;
        case 0x000c: return pll[R(0x0008) & 63];
        case 0x342c: case 0x4e4c: case 0x4f18: return 0; // caches not busy
        case 0x402c: return r400_up() ? 1u << 12 : 0u;   // GB_PIPE_SELECT: two pipes
        default: return R(off & 0xfffc);
        }
    }
    void write(uint32_t off, uint32_t v) {
        if (off >= 0x10000 || (off & 3)) return fail("register %x", off);
        switch (off) {
        case 0x07d4: me_addr = v; return;
        case 0x07dc: me_hi = v; return;
        case 0x07e0:
            if (me_ram.size() <= me_addr) me_ram.resize(me_addr + 1);
            me_ram[me_addr++] = uint64_t{me_hi} << 32 | v;
            return;
        case 0x071c: if (R(0x0704) & 1u << 31) rptr = v; return;
        case 0x0714: reg[off / 4] = v, run(); return;
        case 0x0740: reg[off / 4] = v, cp_started = (v >> 28) == 4; return;
        default: poke(off, v, false);
        }
    }

    // Registers of the 3D engine of each generation the model knows, outside of their units
    bool known_3d(uint32_t off) const {
        auto in = [off](uint32_t a, uint32_t b) { return off >= a && off <= b; };
        static constexpr uint16_t kAll[] = {0x2080, 0x2084, 0x2090, 0x2094, 0x20b0, 0x20b4, 0x2140, 0x2180, 0x2184, 0x21dc, 0x221c, 0x2284, 0x2288,
                                            0x4008, 0x4010, 0x4014, 0x4018, 0x401c, 0x4020, 0x4274, 0x4278, 0x4288, 0x428c, 0x4290, 0x42a0, 0x42b4,
                                            0x42b8, 0x42c0, 0x42c4, 0x43a4, 0x43a8, 0x43d0, 0x43e0, 0x43e4, 0x43e8, 0x4300, 0x4304, 0x4100, 0x4104,
                                            0x4600, 0x4604, 0x46b4, 0x4bc0, 0x4bd4, 0x4bd8, 0x4e00, 0x4e04, 0x4e08, 0x4e0c, 0x4e10, 0x4e18, 0x4e28,
                                            0x4e38, 0x4e4c, 0x4e50, 0x4e88, 0x4f00, 0x4f04, 0x4f08, 0x4f10, 0x4f14, 0x4f18, 0x4f1c, 0x4f20, 0x4f24,
                                            0x4f28, 0x4f30, 0x4f34, 0x4f44, 0x4f54, 0x4028};
        for (const uint16_t a : kAll)
            if (off == a) return true;
        if (in(0x2150, 0x216c) || in(0x21e0, 0x21fc) || in(0x2220, 0x222c) || in(0x4400, 0x45fc) || in(0x46a4, 0x46b0)) return true;
        if (r400_up() && off == 0x42c8) return true;
        if (r500())
            return off == 0x208c || off == 0x2218 || off == 0x4250 || off == 0x4254 || off == 0x4624 || off == 0x4630 || off == 0x4634 || off == 0x4638 ||
                   off == 0x4ef8 || off == 0x4efc || off == 0x4fd4 || in(0x4074, 0x40b0) || in(0x4320, 0x435c) || in(0x4640, 0x467c);
        return off == 0x4608 || in(0x4310, 0x434c) || in(0x4610, 0x469c) || in(0x46c0, 0x4abc) || in(0x4c00, 0x4dfc);
    }
    void poke(uint32_t off, uint32_t v, bool cp) {
        if (off >= 0x10000 || (off & 3)) return fail("register %x", off);
        const bool r3d = (off >= 0x2000 && off < 0x3000) || (off >= 0x4000 && off < 0x5000);
        if (r3d && !known_3d(off)) return fail("3D register %x", off);
        const bool cache = off == 0x4e4c || off == 0x4f18; // flushes the driver may also write after the CP went idle
        if (r3d && !cp && cp_started && !(cache && rptr == R(0x0714))) return fail("3D register %x written without the CP", off);
        const bool target = off == 0x4e28 || off == 0x4e38 || off == 0x4f10 || off == 0x4f20 || off == 0x4f24 || off == 0x4f1c || off == 0x4028 ||
                            off == 0x4f34 || off == 0x4f54;
        if (target && v != R(off) && (color_dirty || depth_dirty)) fail("target register %x changed with dirty caches", off);
        reg[off / 4] = v;
        if (off >= 0x0b04 && off < 0x0b04 + 8 * 16 && (off - 0x0b04) % 16 == 8) return surface_info((off - 0x0b04) / 16, v);
        if (off >= 0x0b04 && off < 0x0b04 + 8 * 16 && surf[(off - 0x0b04) / 16].mapped) return fail("bounds of mapped surface %u changed", (off - 0x0b04) / 16);
        switch (off) {
        case 0x0130: if (v & 1u << 27) hdp_stale = false; break;
        case 0x000c: if (R(0x0008) & 0x80) pll[R(0x0008) & 63] = v; break;
        case 0x143c: blit_2d(); break;
        case 0x17c0: case 0x17e0: host_data(v, off == 0x17e0); break;
        case 0x342c: if ((v & 15) == 15) dirty_2d = false; break;
        case 0x4e4c: if ((v & 0xa) == 0xa) color_dirty = false; break;
        case 0x4f18: if ((v & 3) == 3) zflush(), depth_dirty = false; break;
        case 0x4100: for (Cached& c : cached) c = {}; break;
        case 0x4250: us_index = v & 0x1ff, us_word = 0; break;
        case 0x4254: us_data(v); break;
        default: break;
        }
        if (!color_dirty && !depth_dirty) drawn_lo = ~uint64_t{0}, drawn_hi = 0;
    }
    void us_data(uint32_t v) {
        const bool cst = R(0x4250) & 1u << 16;
        if (us_index >= (cst ? 256u : 512u)) return fail("GA_US_VECTOR_DATA beyond the memory, index %u", us_index);
        if (cst) memcpy(&us_const[us_index * 4 + us_word], &v, 4);
        else us_inst[us_index * 6 + us_word] = v;
        if (++us_word == (cst ? 4u : 6u)) us_word = 0, ++us_index;
    }

    // --- command processor ---
    void run() {
        ++kicks;
        const uint32_t cntl = R(0x0704), bufsz = cntl & 63, dwords = 1u << (std::clamp(bufsz, 2u, 22u) + 1);
        if (R(0x0714) == rptr) return;
        if (me_ram.empty()) return fail("CP without microcode");
        if (!cp_started) return fail("CP without bus master mode, CSQ_CNTL %x", R(0x0740));
        if (!(cntl & 1u << 27)) return fail("CP writes its read pointer to memory, RB_CNTL %x", cntl);
        const int64_t ring = int64_t{R(0x0700)} - base;
        if (ring < 0 || ring + dwords * 4 > static_cast<int64_t>(vram.size())) return fail("ring at %x", R(0x0700));
        auto at = [&](uint32_t i) {
            uint32_t v;
            memcpy(&v, &vram[static_cast<size_t>(ring) + (i & (dwords - 1)) * 4], 4);
            return v;
        };
        while (rptr != R(0x0714)) {
            const uint32_t h = at(rptr), n = (h >> 16 & 0x3fff) + 1, left = (R(0x0714) - rptr) & (dwords - 1);
            ++packets;
            if (h >> 30 == 2) {
                rptr = (rptr + 1) & (dwords - 1);
                continue;
            }
            if (n + 1 > left) return fail("packet %x of %u dwords cut off", h, n + 1);
            std::vector<uint32_t> w(n);
            for (uint32_t i = 0; i < n; ++i) w[i] = at(rptr + 1 + i);
            if (h >> 30 == 0) {
                for (uint32_t i = 0; i < n; ++i) poke((h & 0x1fff) * 4 + (h & 0x8000 ? 0 : i * 4), w[i], true);
            } else if (h >> 30 == 3 && (h >> 8 & 255) == 0x35) {
                draw(w.data(), n);
            } else if (h >> 30 == 3 && ((h >> 8 & 255) == 0x32 || (h >> 8 & 255) == 0x37) && n == 3) {
                (h >> 8 & 255) == 0x32 ? clear_zmask(w[0], w[1], w[2]) : clear_hiz(w[0], w[1], w[2]);
            } else if (!(h >> 30 == 3 && (h >> 8 & 255) == 0x10)) {
                return fail("packet %x", h);
            }
            rptr = (rptr + n + 1) & (dwords - 1);
        }
    }

    // --- memory ---
    size_t place(uint64_t at, uint32_t n) {
        if (at < base || at - base + n > vram.size()) return fail("access outside of the memory, %x", static_cast<uint32_t>(at)), 0;
        return static_cast<size_t>(at - base);
    }
    uint32_t load(uint64_t at, uint32_t n) {
        uint32_t v = 0;
        memcpy(&v, &vram[place(at, n)], n);
        return v;
    }
    void store(uint64_t at, uint32_t v, uint32_t n) {
        memcpy(&vram[place(at, n)], &v, n), hdp_stale = true, ++pixels;
        drawn_lo = std::min(drawn_lo, at), drawn_hi = std::max(drawn_hi, at + n);
    }
    uint64_t hash(uint64_t at, uint64_t n) {
        uint64_t h = 1469598103934665603ull;
        const size_t o = place(at, static_cast<uint32_t>(n));
        for (uint64_t i = 0; i < n; ++i) h = (h ^ vram[o + i]) * 1099511628211ull;
        return h | 1;
    }

    // HDP surface n: memory in tiles in its bounds is a linear picture for the CPU while its INFO has tiles. The model
    // rearranges the bytes in place, which is right while the engines keep off the bounds.
    void surface_info(uint32_t n, uint32_t v) {
        Surface& s = surf[n];
        if (s.mapped) remap(s, false), s.mapped = false;
        if (!(v & 3u << 16)) return;
        s.lower = R(0x0b04 + n * 16), s.upper = R(0x0b08 + n * 16), s.pitch = (v & 0xffff) * 8, s.micro = v & 2u << 16;
        const uint32_t tw = s.micro ? 128 : 256, rows = s.micro ? 16 : 8;
        const uint64_t size = uint64_t{s.upper} + 1 - s.lower;
        if (!(v & 1u << 16)) return fail("surface %u with micro tiles only", n);
        if (s.upper < s.lower || (s.lower & 2047) || !s.pitch || s.pitch % tw || size % (uint64_t{s.pitch} * rows) || s.upper >= vram.size())
            return fail("surface %u from %x", n, s.lower), fail("to %x, pitch %u", s.upper, s.pitch);
        for (uint32_t i = 0; i < 8; ++i)
            if (i != n && surf[i].mapped && surf[i].lower <= s.upper && s.lower <= surf[i].upper) return fail("surfaces %u and %u overlap", n, i);
        remap(s, true), s.mapped = true;
    }
    void remap(const Surface& s, bool to_linear) {
        const uint64_t size = uint64_t{s.upper} + 1 - s.lower;
        std::vector<uint8_t> old(vram.begin() + s.lower, vram.begin() + s.lower + static_cast<ptrdiff_t>(size));
        for (uint64_t o = 0; o < size; ++o) {
            const uint64_t t = tile_at(o, s.pitch, true, s.micro);
            if (to_linear) vram[s.lower + o] = old[t];
            else vram[s.lower + t] = old[o];
        }
    }
    bool mapped(uint64_t lo, uint64_t hi) const { // any surface over these video memory offsets
        for (const Surface& s : surf)
            if (s.mapped && s.lower < hi && lo <= s.upper) return true;
        return false;
    }

    // --- HyperZ ---
    uint32_t pipes() {
        static constexpr uint8_t kPipes[8] = {1, 0, 0, 2, 0, 0, 3, 4}; // GB_TILE_CONFIG.PIPE_COUNT
        const uint32_t n = kPipes[R(0x4018) >> 1 & 7];
        return n ? n : (fail("GB_TILE_CONFIG %x", R(0x4018)), 1u);
    }
    uint32_t zmask_ram() const { return chip == kRv350 || chip == kRs480 ? 5120 : 4096; } // dwords of a pipe (Mesa r300_chipset.c)
    uint32_t hiz_ram() const { return chip == kRv350 || chip == kRs480 ? 0 : 10240; }
    uint64_t zaddr(int x, int y) {
        const uint32_t zp = R(0x4f24), zn = (R(0x4f10) & 15) == 2 ? 4 : 2, pitch = (zp & 0x3ffc) * zn;
        return R(0x4f20) + tile_at(uint64_t(y) * pitch + uint64_t(x) * zn, pitch, zp >> 16 & 1, (zp >> 17 & 3) != 0);
    }
    // The zmask slot of the tile of (x, y): dwords of all pipes cover blocks of 16 tiles a pipe in rows of ZB_ZMASK_PITCH
    // (the order within a block is the model's, Mesa r300_texture_desc.c:329-337 gives the blocks)
    uint32_t zslot(int x, int y, uint32_t pitch, uint32_t tile) {
        static constexpr uint8_t kX[4] = {4, 8, 12, 8}, kY[4] = {4, 4, 4, 8};
        const uint32_t p = pipes(), bw = kX[p - 1] * tile, bh = kY[p - 1] * tile;
        if (!pitch || pitch % bw) return fail("ZB_ZMASK_PITCH %u for blocks of %u", pitch, bw), 0;
        const uint32_t dword = uint32_t(y) / bh * (pitch / bw) + uint32_t(x) / bw;
        if (dword >= zmask_ram()) return fail("zmask dword %u beyond the RAM", dword), 0;
        return dword * 16 * p + (uint32_t(y) % bh / tile) * (bw / tile) + uint32_t(x) % bw / tile;
    }
    void zraw(uint64_t at, uint32_t v) { memcpy(&vram[place(at, 4)], &v, 4), hdp_stale = true; }
    template <typename F> void tile_pixels(int x0, int y0, uint32_t tile, F&& f) {
        for (uint32_t j = 0; j < tile; ++j)
            for (uint32_t i = 0; i < tile; ++i) f(j * tile + i, zaddr(x0 + int(i), y0 + int(j)));
    }
    void clear_zmask(uint32_t start, uint32_t count, uint32_t value) {
        ++zmask_clears;
        const uint32_t p = pipes();
        if (value || !count || start + count > zmask_ram()) return fail("3D_CLEAR_ZMASK %u of %u dwords", start, count);
        if (depth_dirty) return fail("3D_CLEAR_ZMASK with a dirty Z cache");
        zstate.resize(size_t{zmask_ram()} * 16 * 4, 3), zside.resize(zstate.size());
        std::fill(zstate.begin() + start * 16 * p, zstate.begin() + (start + count) * 16 * p, 0);
        zowner = ~uint64_t{0};
    }
    void clear_hiz(uint32_t start, uint32_t count, uint32_t value) {
        ++hiz_clears;
        const uint32_t p = pipes();
        if (!hiz_ram() || !count || count > 0x3fff || start + count > hiz_ram()) return fail("3D_CLEAR_HIZ %u of %u dwords", start, count);
        if ((value & 255) * 0x01010101u != value) return fail("3D_CLEAR_HIZ value %x", value);
        hram.resize(size_t{hiz_ram()} * 4 * 4, -1);
        for (uint32_t u = start * p; u < (start + count) * p; ++u)
            for (uint32_t k = 0; k < 4; ++k) hram[u * 4 + k] = int16_t(value & 255);
        howner = ~uint64_t{0}, hstale = false, hwritten.clear();
    }
    // Before the ZB takes (x, y): with fast fill the tile comes to memory from the clear value or its compressed form
    void ztouch(int x, int y) {
        const uint32_t bw = R(0x4f1c);
        if (!(bw & 4)) {
            if (R(0x4f20) == zowner && zgeom_pitch && zstate[zslot(x, y, zgeom_pitch, zgeom_tile)] < 2) fail("compressed depth read without its zmask");
            return;
        }
        if (zstate.empty()) return fail("fast fill without a zmask clear");
        const uint32_t tile = R(0x4028) & 1 ? 8 : 4;
        if (zowner == ~uint64_t{0}) zowner = R(0x4f20), zgeom_pitch = R(0x4f34), zgeom_tile = tile;
        if (zowner != R(0x4f20) || zgeom_pitch != R(0x4f34) || zgeom_tile != tile) return fail("zmask of another depth buffer at %x", R(0x4f20));
        const uint32_t slot = zslot(x, y, zgeom_pitch, tile);
        const int x0 = x / int(tile) * int(tile), y0 = y / int(tile) * int(tile);
        uint8_t& st = zstate[slot];
        if (st == 3) return fail("depth tile at %u, %u of no zmask clear", uint32_t(x0), uint32_t(y0));
        if (st == 1 && !(bw & 8)) return fail("compressed depth tile read without RD_COMP");
        if (st < 2) tile_pixels(x0, y0, tile, [&](uint32_t i, uint64_t at) { zraw(at, st ? zside[slot][i] : R(0x4f28)); });
        if (st != 4 && (bw & 16)) zpending.push_back({slot, x0, y0}), st = 4, depth_dirty = true;
        else if (st < 2) st = 2;
    }
    // A Z cache flush: tiles written with WR_COMP become compressed, their memory is no longer their depth
    void zflush() {
        for (const Pending& t : zpending) {
            const uint32_t tile = zgeom_tile;
            zside[t.slot].resize(tile * tile);
            tile_pixels(t.x, t.y, tile, [&](uint32_t i, uint64_t at) { memcpy(&zside[t.slot][i], &vram[place(at, 4)], 4), zraw(at, 0x5a5a5a5au ^ i); });
            zstate[t.slot] = 1;
        }
        zpending.clear();
    }
    // The depth of (x, y) as the ZB sees it, without changes
    uint32_t zpeek(int x, int y) {
        if ((R(0x4f1c) & 4) && R(0x4f20) == zowner) {
            const uint32_t slot = zslot(x, y, zgeom_pitch, zgeom_tile);
            if (zstate[slot] == 0) return R(0x4f28) & 0xffffff;
            if (zstate[slot] == 1) return zside[slot][uint32_t(y) % zgeom_tile * zgeom_tile + uint32_t(x) % zgeom_tile] & 0xffffff;
        }
        return load(zaddr(x, y), 4) & 0xffffff;
    }
    int16_t* hblock(int x, int y) {
        const uint32_t hp = R(0x4f54) & 0x3ff0, p = pipes();
        if (!hp || hram.empty()) return fail("HiZ without ZB_HIZ_PITCH or a clear"), nullptr;
        const uint32_t u = uint32_t(y) / 8 * (hp / 8) + uint32_t(x) / 8;
        if (u / p >= hiz_ram()) return fail("HiZ dword %u beyond the RAM", u / p), nullptr;
        return &hram[u * 4 + (x >> 2 & 1) * 2 + (y >> 2 & 1)]; // r3xx ZB_HIZ_DWORD
    }
    // HiZ state of a draw as r5xx 9.3 has it per ZFUNC
    void check_hyperz() {
        const uint32_t bw = R(0x4f1c), sc = R(0x43a4), zc = R(0x4f00), zs = R(0x4f04);
        const bool ff = bw & 4, rd = bw & 8, wr = bw & 16;
        if (bw & ~0x1fu) fail("ZB_BW_CNTL %x", bw);
        if (!((!ff && !rd && !wr) || (ff && (rd || !wr)))) fail("ZB_BW_CNTL %x: no valid fast fill and compression", bw);
        if (ff && ((R(0x4f10) & 15) != 2 || !(R(0x4f24) >> 17 & 3))) fail("fast fill without micro-tiled Z24");
        if ((R(0x4028) & 1) && (chip == kR300 || !rd)) fail("8x8 plane equations, ZB_BW_CNTL %x", bw);
        if ((zc & 7) == 4 && !(ff && rd && !wr)) fail("Z writes without the Z test, ZB_BW_CNTL %x", bw);
        if (!(sc & 1) != !(bw & 1)) return fail("HiZ in only one of SC %x and ZB %x", sc, bw);
        if (!(sc & 1)) return;
        const uint32_t zf = zs & 7, dir = zf == 1 || zf == 2 ? 1 : zf == 4 || zf == 5 ? 2 : 0;
        if (!hiz_ram() || !(zc & 2) || !dir) return fail("HiZ with ZB_CNTL %x, ZFUNC %u", zc, zf);
        if (!(sc & 2) != (dir == 1) || !(bw & 2) != (dir == 1)) fail("HiZ minimum and maximum for ZFUNC %u: SC %x", zf, sc);
        if ((zc & 1) && ((zs >> 6 & 7) || (zs >> 12 & 7))) fail("HiZ prunes fragments that change the stencil, %x", zs);
        if (hstale) fail("HiZ RAM out of date");
        if (howner == ~uint64_t{0} && std::find(hwritten.begin(), hwritten.end(), R(0x4f20)) != hwritten.end()) fail("HiZ RAM out of date");
        if (howner == ~uint64_t{0}) howner = R(0x4f20);
        if (howner != R(0x4f20)) fail("HiZ RAM of another depth buffer at %x", R(0x4f20));
    }
    // The SC drops a quad whose triangle lies behind the block's floor
    bool hiz_prunes(double zmin, double zmax, int qx, int qy) {
        if (!(R(0x43a4) & 1)) return false;
        const int16_t* h = hblock(qx, qy);
        if (!h) return false;
        if (*h < 0) return fail("HiZ block at %u, %u not cleared", uint32_t(qx), uint32_t(qy)), false;
        const bool max = R(0x43a4) & 2;
        const double zt = max ? zmax : zmin;
        const int f = int(static_cast<uint32_t>(std::floor(sat(zt) * 0xffffff + 0.5)) >> 16);
        return max ? f < *h : f > *h;
    }
    // The ZB's update of a block after a depth write: the floor of its maximum or minimum
    void hiz_update(int x, int y) {
        int16_t* h = hblock(x, y);
        if (!h) return;
        uint32_t m = R(0x4f1c) & 2 ? 0xffffff : 0;
        for (int j = 0; j < 4; ++j)
            for (int i = 0; i < 4; ++i) {
                const uint32_t z = zpeek(x / 4 * 4 + i, y / 4 * 4 + j);
                m = R(0x4f1c) & 2 ? std::min(m, z) : std::max(m, z);
            }
        *h = int16_t(m >> 16);
    }

    // --- 2D (the engine of the R100) ---
    struct Rect2d {
        uint64_t at;
        uint32_t pitch;
    };
    Rect2d rect(uint32_t r) const { return {uint64_t{r & 0x3fffff} << 10, (r >> 22) * 64}; }
    void dst_pixel(int x, int y, uint32_t v) {
        const uint32_t m = R(0x16cc);
        const Rect2d d = rect(R(0x142c));
        if (x > 8191 || y > 8191) return fail("2D coordinates %u, %u", static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        const uint64_t at = d.at + uint64_t(y) * d.pitch + uint64_t(x) * 4;
        store(at, (v & m) | (load(at, 4) & ~m), 4);
    }
    void blit_2d() {
        const uint32_t gmc = R(0x146c), rop = gmc >> 16 & 255, src = gmc >> 24 & 7;
        const int w = static_cast<int>(R(0x143c) & 0xffff), h = static_cast<int>(R(0x143c) >> 16);
        const int x = static_cast<int>(R(0x1438) & 0xffff), y = static_cast<int>(R(0x1438) >> 16);
        if (color_dirty || depth_dirty) fail("2D operation while the 3D caches are dirty");
        if (!(gmc & 2) || (gmc >> 8 & 15) != 6) return fail("DP_GUI_MASTER_CNTL %x", gmc);
        if (mapped(rect(R(0x142c)).at - base, rect(R(0x142c)).at - base + uint64_t(y + h) * rect(R(0x142c)).pitch)) fail("2D operation in a mapped surface");
        dirty_2d = true, busy = 20;
        if (rop == 0xf0) {
            if ((gmc >> 4 & 15) != 13) return fail("brush of DP_GUI_MASTER_CNTL %x", gmc);
            ++fills;
            for (int j = 0; j < h; ++j)
                for (int i = 0; i < w; ++i) dst_pixel(x + i, y + j, R(0x147c));
        } else if (rop == 0xcc && src == 2) {
            if (!(gmc & 1) || (gmc >> 12 & 3) != 3) return fail("source of DP_GUI_MASTER_CNTL %x", gmc);
            ++blits;
            const Rect2d s = rect(R(0x1428));
            const int sx = static_cast<int>(R(0x1434) & 0xffff), sy = static_cast<int>(R(0x1434) >> 16), dx = R(0x16c0) & 1 ? 1 : -1, dy = R(0x16c0) & 2 ? 1 : -1;
            for (int j = 0; j < h; ++j)
                for (int i = 0; i < w; ++i) dst_pixel(x + i * dx, y + j * dy, load(s.at + uint64_t(sy + j * dy) * s.pitch + uint64_t(sx + i * dx) * 4, 4));
        } else if (rop == 0xcc && src == 3) {
            host.clear(), host_need = (static_cast<size_t>(w) * static_cast<size_t>(h) + 31) / 32, ++blits;
            if ((w & 7) || (gmc >> 12 & 3) != 0 || !(R(0x16c4) & 1u << 24)) fail("host blit %x", gmc);
        } else {
            fail("DP_GUI_MASTER_CNTL %x", gmc);
        }
    }
    void host_data(uint32_t v, bool last) {
        if (host.size() >= host_need) return fail("host data without a blit");
        host.push_back(v);
        if ((host.size() == host_need) != last) return fail("host data: last word at %u of %u", static_cast<uint32_t>(host.size()), static_cast<uint32_t>(host_need));
        if (!last) return;
        const int w = static_cast<int>(R(0x143c) & 0xffff), h = static_cast<int>(R(0x143c) >> 16);
        for (int i = 0; i < w * h; ++i)
            dst_pixel(static_cast<int>(R(0x1438) & 0xffff) + i % w, static_cast<int>(R(0x1438) >> 16) + i / w,
                      R(host[static_cast<size_t>(i) / 32] >> ((i & 31) ^ 7) & 1 ? 0x15d8 : 0x15dc));
    }

    // --- texture units ---
    struct Unit {
        uint32_t f0, f1, fmt, cpp, block, w, h, levels, faces;
        uint32_t sel[4], border;
        bool dxt_bgra, micro, pitched;
        uint64_t base, size, off[16], face[16];
        uint32_t pitch[16];
        bool macro[16];
    } unit[16];
    static uint32_t pow2_ceil(uint32_t v) {
        uint32_t p = 1;
        while (p < v) p <<= 1;
        return p;
    }
    bool latch(uint32_t u) {
        Unit& t = unit[u];
        const uint32_t f0 = R(0x4400 + 4 * u), f1 = R(0x4440 + 4 * u), fm0 = R(0x4480 + 4 * u), fm1 = R(0x44c0 + 4 * u), fm2 = R(0x4500 + 4 * u), off = R(0x4540 + 4 * u);
        t.f0 = f0, t.f1 = f1, t.fmt = fm1 & 31, t.border = R(0x45c0 + 4 * u);
        static constexpr int8_t kCpp[32] = {1, -1, -1, 2, -1, -1, 2, -1, -1, -1, 2, 2, 4, -1, -1, 8, 16, 16};
        if (t.fmt >= 18 || kCpp[t.fmt] < 0) return fail("unit %u: texture format %u", u, t.fmt), false;
        t.block = t.fmt >= 15 ? 4 : 1, t.cpp = static_cast<uint32_t>(kCpp[t.fmt]);
        for (int k = 0; k < 4; ++k) t.sel[k] = fm1 >> (k == 3 ? 9 : 12 + 3 * k) & 7;
        const uint32_t coord = fm1 >> 25 & 3;
        if (coord == 1 || coord == 3) return fail("unit %u: TX_FORMAT1 %x", u, fm1), false;
        t.faces = coord == 2 ? 6 : 1;
        t.w = (fm0 & 0x7ff) + 1 + ((fm2 >> 15 & 1) << 11), t.h = (fm0 >> 11 & 0x7ff) + 1 + ((fm2 >> 16 & 1) << 11);
        t.levels = (fm0 >> 26 & 15) + 1, t.pitched = fm0 >> 31;
        t.dxt_bgra = r400_up() && (f1 & 1u << 21);
        t.micro = off & 1u << 3;
        const bool macro = off & 1u << 2, r300_rule = chip == kR300 || (r500() && (f1 & 1u << 20));
        if (off & 0x13) return fail("unit %u: TX_OFFSET %x", u, off), false;
        if ((f0 >> 17 & 15) || (f0 >> 15 & 3)) return fail("unit %u: TX_FILTER0 %x", u, f0), false;
        if (t.pitched && (t.levels > 1 || t.block > 1)) return fail("unit %u: a pitch with levels or blocks", u), false;
        if (chip == kR520) {
            const uint32_t us = R(0x4640 + 4 * u);
            if ((us & 0x3fffff) != ((t.w - 1) | (t.h - 1) << 11)) fail("unit %u: US_FORMAT %x", u, us);
        }
        t.base = off & ~31u;
        uint64_t at = 0;
        for (uint32_t l = 0; l < t.levels; ++l) {
            const uint32_t w = std::max(t.w >> l, 1u), h = std::max(t.h >> l, 1u), tw = (t.micro ? 128 : 256) / t.cpp, th = t.micro ? 16 : 8;
            t.macro[l] = macro && t.block == 1 && (r300_rule ? w > tw && h > th : w >= tw && h >= th);
            if (t.micro && !t.macro[l]) return fail("unit %u: micro tiles without macro tiles in level %u", u, l), false;
            const uint32_t bw = (w + t.block - 1) / t.block;
            if (t.pitched) t.pitch[l] = ((fm2 & 0x3fff) + 1) * t.cpp;
            else if (t.macro[l]) t.pitch[l] = (bw * t.cpp + tw * t.cpp - 1) / (tw * t.cpp) * tw * t.cpp;
            else t.pitch[l] = (bw * t.cpp + 31) & ~31u;
            if (t.macro[l] && t.pitch[l] % (tw * t.cpp * (t.pitched ? 2 : 1))) return fail("unit %u: pitch %u of macro tiles", u, t.pitch[l]), false;
            uint32_t rows = t.levels > 1 || t.faces > 1 ? pow2_ceil(h) : h;
            rows = (rows + t.block - 1) / t.block;
            if (t.macro[l]) rows = (rows + th - 1) / th * th;
            t.off[l] = at, t.face[l] = uint64_t{t.pitch[l]} * rows, at += t.face[l] * t.faces;
        }
        t.size = at;
        return true;
    }
    Color decode(const Unit& t, const uint8_t* p, bool border) {
        double c[4] = {0, 0, 0, 0};
        const uint32_t fmt = border && t.block > 1 ? 12 : t.fmt;
        uint32_t v = 0;
        memcpy(&v, p, fmt == 12 || border ? 4 : fmt == 0 ? 1 : 2);
        auto f = [v](int shift, int bits) { return (v >> shift & ((1u << bits) - 1)) / static_cast<double>((1u << bits) - 1); };
        switch (fmt) {
        case 0: c[0] = f(0, 8); break;
        case 3: c[0] = f(0, 8), c[1] = f(8, 8); break;
        case 6: c[0] = f(0, 5), c[1] = f(5, 6), c[2] = f(11, 5); break;
        case 10: c[0] = f(0, 4), c[1] = f(4, 4), c[2] = f(8, 4), c[3] = f(12, 4); break;
        case 11: c[0] = f(0, 5), c[1] = f(5, 5), c[2] = f(10, 5), c[3] = f(15, 1); break;
        default: c[0] = f(0, 8), c[1] = f(8, 8), c[2] = f(16, 8), c[3] = f(24, 8); break;
        }
        return select(t, c);
    }
    static Color select(const Unit& t, const double* c) {
        Color o;
        for (int k = 0; k < 4; ++k) o.c[k] = t.sel[k] < 4 ? c[t.sel[k]] : t.sel[k] == 5 ? 1 : 0;
        return o;
    }
    Color texel(const Unit& t, uint32_t level, uint32_t face, int x, int y) {
        const int w = static_cast<int>(std::max(t.w >> level, 1u)), h = static_cast<int>(std::max(t.h >> level, 1u));
        auto wrap = [](int v, int n, uint32_t mode) {
            const auto m = [n](int i) { return ((i % n) + n) % n; };
            switch (mode) {
            case 0: return m(v);
            case 1: { const int k = ((v % (2 * n)) + 2 * n) % (2 * n); return k < n ? k : 2 * n - 1 - k; }
            case 2: return std::clamp(v, 0, n - 1);
            case 3: return std::min(v < 0 ? -1 - v : v, n - 1);
            default: return v; // the border
            }
        };
        x = wrap(x, w, t.f0 & 7), y = wrap(y, h, t.f0 >> 3 & 7);
        if (x < 0 || y < 0 || x >= w || y >= h) {
            uint8_t b[4];
            memcpy(b, &t.border, 4);
            return decode(t, b, true);
        }
        const uint64_t lin = uint64_t(y / static_cast<int>(t.block)) * t.pitch[level] + uint64_t(x / static_cast<int>(t.block)) * t.cpp;
        const uint64_t at = t.base + t.off[level] + face * t.face[level] + tile_at(lin, t.pitch[level], t.macro[level], t.micro);
        if (t.block == 1) return decode(t, &vram[place(at, t.cpp)], false);
        const Color d = dxt_texel(&vram[place(at, t.cpp)], t.fmt == 15 ? 1 : t.fmt == 16 ? 3 : 5, (y & 3) * 4 + (x & 3));
        const double c[4] = {d.c[t.dxt_bgra ? 2 : 0], d.c[1], d.c[t.dxt_bgra ? 0 : 2], d.c[3]};
        return select(t, c);
    }
    Color plane(const Unit& t, uint32_t level, uint32_t face, double s, double v, bool lin) {
        const int w = static_cast<int>(std::max(t.w >> level, 1u)), h = static_cast<int>(std::max(t.h >> level, 1u));
        const uint32_t ms = t.f0 & 7, mt = t.f0 >> 3 & 7;
        for (const uint32_t m : {ms, mt})
            if (m == 5 || m == 7) fail("wrap mode %u", m);
        if (!lin && (ms == 4 || mt == 4)) fail("GL_CLAMP with a point filter, which the R300 has wrong (Mesa r300_state.c:1758)");
        const double x = (ms == 4 ? sat(s) : s) * w, y = (mt == 4 ? sat(v) : v) * h;
        if (!lin) return texel(t, level, face, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)));
        const int x0 = static_cast<int>(std::floor(x - 0.5)), y0 = static_cast<int>(std::floor(y - 0.5));
        const double fx = x - 0.5 - x0, fy = y - 0.5 - y0;
        Color r{};
        for (int i = 0; i < 4; ++i) {
            const Color c = texel(t, level, face, x0 + (i & 1), y0 + (i >> 1));
            for (int k = 0; k < 4; ++k) r.c[k] += c.c[k] * (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
        }
        return r;
    }
    // The face of direction d (OpenGL table 3.21) and s, t on it
    static int cube_face(const double* d, double& s, double& t, int face = -1) {
        const double a[3] = {std::fabs(d[0]), std::fabs(d[1]), std::fabs(d[2])};
        if (face < 0) {
            const int axis = a[0] >= a[1] && a[0] >= a[2] ? 0 : a[1] >= a[2] ? 1 : 2;
            face = axis * 2 + (d[axis] < 0);
        }
        double sc, tc, ma;
        switch (face) {
        case 0: sc = -d[2], tc = -d[1], ma = d[0]; break;
        case 1: sc = d[2], tc = -d[1], ma = -d[0]; break;
        case 2: sc = d[0], tc = d[2], ma = d[1]; break;
        case 3: sc = d[0], tc = -d[2], ma = -d[1]; break;
        case 4: sc = d[0], tc = -d[1], ma = d[2]; break;
        default: sc = -d[0], tc = -d[1], ma = -d[2]; break;
        }
        ma = std::fabs(ma) > 1e-30 ? std::fabs(ma) : 1e-30;
        s = (sc / ma + 1) / 2, t = (tc / ma + 1) / 2;
        return face;
    }
    void sample(uint32_t u, uint32_t op, const Vec4* c, Vec4* out) {
        if (!(R(0x4104) >> u & 1)) return fail("TEX of disabled unit %u", u);
        const Unit& t = unit[u];
        double s[kLanes], tt[kLanes];
        int face[kLanes] = {};
        for (int l = 0; l < kLanes; ++l) {
            if (t.faces == 6) {
                face[l] = cube_face(c[l].v, s[l], tt[l]);
            } else {
                const double q = op == 3 ? c[l].v[3] : 1;
                s[l] = c[l].v[0] / q, tt[l] = c[l].v[1] / q;
            }
        }
        // one level of detail for the quad from its first row and column; a cube map's on the face of the first pixel
        double ds[3], dt[3];
        for (int l = 0; l < 3; ++l) {
            if (t.faces == 6) cube_face(c[l].v, ds[l], dt[l], face[0]);
            else ds[l] = s[l], dt[l] = tt[l];
        }
        const double rho = std::max(std::hypot((ds[1] - ds[0]) * t.w, (dt[1] - dt[0]) * t.h), std::hypot((ds[2] - ds[0]) * t.w, (dt[2] - dt[0]) * t.h));
        const int32_t raw = static_cast<int32_t>((t.f1 >> 3 & 0x3ff) << 22) >> 22;
        const double lod = std::log2(std::max(rho, 1e-12)) + raw / 32.0, last = t.levels - 1;
        const uint32_t mag = t.f0 >> 9 & 3, min = t.f0 >> 11 & 3, mip = t.f0 >> 13 & 3;
        if (!mag || mag == 3 || !min || min == 3 || mip == 3) return fail("unit %u: filters of TX_FILTER0 %x", u, t.f0);
        for (int l = 0; l < kLanes; ++l) {
            Color r;
            if (lod <= 0 || mip == 0 || t.levels == 1) {
                r = plane(t, 0, face[l], s[l], tt[l], (lod <= 0 ? mag : min) == 2);
            } else {
                const double lv = std::min(lod, last);
                if (mip == 1) {
                    r = plane(t, static_cast<uint32_t>(std::min(std::ceil(lv + 0.5) - 1, last)), face[l], s[l], tt[l], min == 2);
                } else {
                    const auto a = static_cast<uint32_t>(std::floor(lv)), b = std::min(a + 1, static_cast<uint32_t>(last));
                    const Color p = plane(t, a, face[l], s[l], tt[l], min == 2), q = plane(t, b, face[l], s[l], tt[l], min == 2);
                    for (int k = 0; k < 4; ++k) r.c[k] = p.c[k] + (q.c[k] - p.c[k]) * (lv - a);
                }
            }
            for (int k = 0; k < 4; ++k) out[l].v[k] = r.c[k];
        }
    }

    // --- vertices and triangles ---
    struct Vtx {
        double x, y, z, w;
        Vec4 col[4], tex[8];
    };
    uint32_t ncol = 0, ntex = 0, tex_comps[8] = {};
    void draw(const uint32_t* p, uint32_t dwords) {
        const uint32_t vf = p[0], n = vf >> 16;
        if ((vf & 0xffff) != (4 | 3 << 4) || n % 3) return fail("VAP_VF_CNTL %x", vf);
        if (!(R(0x2140) & 1u << 8)) return fail("vertices go through the vertex shader");
        if ((R(0x20b0) & 0x73f) != 0x300) return fail("VAP_VTE_CNTL %x", R(0x20b0));
        if (dirty_2d) fail("3D draw while the 2D cache is dirty");
        for (const Surface& s : surf)
            if (s.mapped) return fail("3D draw with a mapped surface at %x", s.lower);
        // the elements of PROG_STREAM_CNTL to their destinations
        struct Elem {
            uint32_t type, dst, ext;
        };
        std::vector<Elem> el;
        uint32_t size = 0;
        for (uint32_t i = 0; i < 16; ++i) {
            const uint32_t e = R(0x2150 + i / 2 * 4) >> (i & 1 ? 16 : 0) & 0xffff, x = R(0x21e0 + i / 2 * 4) >> (i & 1 ? 16 : 0) & 0xffff;
            const uint32_t type = e & 15;
            if ((type != 3 && type != 5) || (e >> 4 & 15)) return fail("vertex element %x", e);
            el.push_back({type, e >> 8 & 31, x}), size += type == 3 ? 4 : 1;
            if (e & 1u << 13) break;
            if (i == 15) return fail("vertex elements without an end");
        }
        if (size != R(0x20b4) || dwords != 1 + n * size) return fail("vertex size %u, VAP_VTX_SIZE %u", size, R(0x20b4));
        const uint32_t f0 = R(0x2090), f1 = R(0x2094);
        ncol = 0, ntex = 0;
        while (f0 >> (1 + ncol) & 1) ++ncol;
        if (!(f0 & 1) || (f0 & ~0x1fu) || (f0 >> (1 + ncol) & 15)) return fail("VAP_OUT_VTX_FMT_0 %x", f0);
        for (uint32_t k = 0; k < 8; ++k) {
            tex_comps[k] = f1 >> (3 * k) & 7;
            if (tex_comps[k]) ntex = k + 1;
        }
        uint32_t have = 0, want = 1 | ((1u << ncol) - 1) << 2;
        for (uint32_t k = 0; k < ntex; ++k) want |= tex_comps[k] ? 1u << (6 + k) : 0;
        for (const Elem& e : el) have |= 1u << e.dst;
        if (have != want) return fail("vertex elements to %x, the output format wants %x", have, want);
        const uint32_t assm = R(0x2184);
        if (!(assm & 1) || !(assm & 4) != !ncol || (assm >> 10 & 0xff) != (want >> 6 & 0xff)) return fail("VAP_VSM_VTX_ASSM %x", assm);
        std::vector<Vtx> v(n);
        const uint32_t tile = R(0x4018), sub = tile & 1u << 16 ? 16 : 12;
        for (Vtx& o : v) {
            Vec4 slot[16];
            for (Vec4& s : slot) s = {{0, 0, 0, 1}};
            for (const Elem& e : el) {
                Vec4 in;
                if (e.type == 3) {
                    for (double& c : in.v) {
                        float f;
                        memcpy(&f, p + 1, 4), ++p, c = f;
                    }
                } else {
                    const uint32_t d = *++p;
                    in = {{(d >> 16 & 255) / 255.0, (d >> 8 & 255) / 255.0, (d & 255) / 255.0, (d >> 24) / 255.0}};
                }
                for (int k = 0; k < 4; ++k) {
                    if (!(e.ext >> (12 + k) & 1)) continue;
                    const uint32_t s = e.ext >> (3 * k) & 7;
                    slot[e.dst].v[k] = s < 4 ? in.v[s] : s == 4 ? 0 : 1;
                }
            }
            auto snap = [&](double c) { return (R(0x428c) & 3 ? std::floor(c * sub + 0.5) : std::floor(c * sub)) / sub; };
            o.x = snap(slot[0].v[0]), o.y = snap(slot[0].v[1]), o.z = slot[0].v[2], o.w = slot[0].v[3];
            for (uint32_t k = 0; k < 4; ++k) o.col[k] = slot[2 + k];
            for (uint32_t k = 0; k < 8; ++k) o.tex[k] = slot[6 + k];
        }
        check_state();
        check_hyperz();
        if ((R(0x4f00) & 7) == 4) ++resolves;
        for (uint32_t u = 0; u < 16; ++u) {
            if (!(R(0x4104) >> u & 1)) continue;
            if (!latch(u)) return;
            Unit& t = unit[u];
            if (drawn_lo < t.base + t.size && t.base < drawn_hi) fail("unit %u samples memory drawn to while it is in the caches", u);
            const uint64_t h = hash(t.base, t.size);
            Cached& c = cached[u];
            if (c.hash && c.at == t.base && c.size == t.size && c.hash != h) fail("unit %u has old texels in its cache", u);
            c = {t.base, t.size, h};
        }
        busy = 40;
        for (uint32_t i = 0; i < n; i += 3) triangle(&v[i]);
    }
    // State a draw needs as the model has it
    void check_state() {
        auto want = [&](uint32_t off, uint32_t v) {
            if (R(off) != v) fail("register %x is %x", off, R(off));
        };
        want(0x4288, 0), want(0x42b8, 0), want(0x4290, 0), want(0x43d0, 0xffff), want(0x43e8, 0xffffff), want(0x42c0, 0x4b7fffff), want(0x42c4, 0);
        if ((R(0x4278) & 0xffff) != 0xaaaa) fail("GA_COLOR_CONTROL %x", R(0x4278));
        if ((R(0x43a8) & 31) > 15) fail("SC_EDGERULE %x", R(0x43a8));
        if (R(0x4bd8) || R(0x4bc0)) fail("fog or depth source of the FG");
        if (R(0x4e00) || R(0x4e88) || R(0x4020)) fail("multiple targets, resolve or AA");
    }
    void triangle(const Vtx* v) {
        ++triangles;
        for (int i = 0; i < 3; ++i)
            if (v[i].x < -1440 || v[i].x > 6751 || v[i].y < -1440 || v[i].y > 6751) return fail("vertex outside of the range");
        auto edge = [](const Vtx& a, const Vtx& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
        const double area = edge(v[0], v[1], v[2].x, v[2].y);
        if (area == 0) return;
        const uint32_t s0 = R(0x43e0), s1 = R(0x43e4), off = r500() ? 0 : 1440;
        const int sx0 = static_cast<int>(s0 & 0x1fff) - static_cast<int>(off), sy0 = static_cast<int>(s0 >> 13 & 0x1fff) - static_cast<int>(off);
        const int sx1 = static_cast<int>(s1 & 0x1fff) - static_cast<int>(off), sy1 = static_cast<int>(s1 >> 13 & 0x1fff) - static_cast<int>(off);
        if (sx0 < 0 || sy0 < 0 || sx1 > 4095 || sy1 > 4095) return fail("scissor %x %x", s0, s1);
        const double sub = R(0x4018) & 1u << 16 ? 16 : 12, ox = (R(0x4010) & 15) / sub, oy = (R(0x4010) >> 4 & 15) / sub; // the sample of a pixel
        const int x0 = std::max(static_cast<int>(std::floor(std::min({v[0].x, v[1].x, v[2].x}))), sx0) & ~1;
        const int y0 = std::max(static_cast<int>(std::floor(std::min({v[0].y, v[1].y, v[2].y}))), sy0) & ~1;
        const int x1 = std::min(static_cast<int>(std::ceil(std::max({v[0].x, v[1].x, v[2].x}))), sx1);
        const int y1 = std::min(static_cast<int>(std::ceil(std::max({v[0].y, v[1].y, v[2].y}))), sy1);
        const uint32_t er = R(0x43a8) & 15; // a sample on an edge: bit 3 left, 2 right, 1 top, 0 bottom out
        auto weights = [&](double x, double y, double* w) {
            for (int i = 0; i < 3; ++i) w[i] = edge(v[(i + 1) % 3], v[(i + 2) % 3], x, y) / area;
        };
        for (int qy = y0; qy <= y1; qy += 2)
            for (int qx = x0; qx <= x1; qx += 2) {
                bool cover[kLanes];
                double w[kLanes][3];
                bool any = false;
                for (int l = 0; l < kLanes; ++l) {
                    const int x = qx + (l & 1), y = qy + (l >> 1);
                    weights(x + ox, y + oy, w[l]);
                    bool in = x >= sx0 && x <= sx1 && y >= sy0 && y <= sy1;
                    for (int i = 0; i < 3 && in; ++i) {
                        const Vtx &a = v[(i + 1) % 3], &b = v[(i + 2) % 3];
                        const double ex = (b.x - a.x) * (area > 0 ? 1 : -1), ey = (b.y - a.y) * (area > 0 ? 1 : -1);
                        const bool keep = ey < 0 ? !(er & 8) : ey > 0 ? !(er & 4) : ex > 0 ? !(er & 2) : !(er & 1);
                        in = w[l][i] > 0 || (w[l][i] == 0 && keep);
                    }
                    cover[l] = in, any |= in;
                }
                if (!any) continue;
                if (hiz_prunes(std::min({v[0].z, v[1].z, v[2].z}), std::max({v[0].z, v[1].z, v[2].z}), qx, qy)) {
                    ++pruned;
                    continue;
                }
                shade_quad(v, w, cover, qx, qy);
            }
    }
    // The rasterizer's values to the registers of the fragment program, the program, the pixels that are covered
    void shade_quad(const Vtx* v, const double (*w)[3], const bool* cover, int qx, int qy) {
        ++quads;
        UsQuad& q = quad;
        for (int l = 0; l < kLanes; ++l) std::fill(std::begin(q.t[l]), std::end(q.t[l]), Vec4{});
        q.written = 0;
        const uint32_t count = R(0x4300), insts = (R(0x4304) & 15) + 1, it = count & 127, ic = count >> 7 & 15;
        uint32_t comps = 0;
        for (uint32_t k = 0; k < ntex; ++k) comps += tex_comps[k];
        if (it != comps || ic != ncol || !(count & 1u << 18)) return fail("RS_COUNT %x", count);
        for (int l = 0; l < kLanes; ++l) {
            double pw[3], d = 0;
            for (int i = 0; i < 3; ++i) pw[i] = w[l][i] * v[i].w, d += pw[i];
            double tc[32] = {}, col[4][4] = {};
            uint32_t at = 0;
            for (uint32_t k = 0; k < ntex; ++k)
                for (uint32_t c = 0; c < tex_comps[k]; ++c, ++at)
                    for (int i = 0; i < 3; ++i) tc[at] += pw[i] * v[i].tex[k].v[c] / d;
            for (uint32_t k = 0; k < ncol; ++k)
                for (int c = 0; c < 4; ++c)
                    for (int i = 0; i < 3; ++i) col[k][c] += pw[i] * v[i].col[k].v[c] / d;
            for (uint32_t i = 0; i < insts; ++i) {
                const uint32_t ip = r500() ? R(0x4074 + 4 * i) : R(0x4310 + 4 * i), in = r500() ? R(0x4320 + 4 * i) : R(0x4330 + 4 * i);
                const bool tex_cn = r500() ? in >> 4 & 1 : in >> 3 & 1, col_cn = r500() ? (in >> 16 & 3) == 1 : in >> 14 & 1;
                const uint32_t tex_addr = r500() ? in >> 5 & 127 : in >> 6 & 31, col_addr = r500() ? in >> 18 & 127 : in >> 17 & 31;
                const uint32_t col_ptr = r500() ? ip >> 24 & 7 : ip >> 6 & 7, col_fmt = r500() ? ip >> 27 & 15 : ip >> 9 & 15;
                if (tex_cn) {
                    for (int k = 0; k < 4; ++k) {
                        uint32_t sel, ptr;
                        if (r500()) {
                            sel = ip >> (6 * k) & 63, ptr = sel;
                            if (sel >= 62) { q.t[l][tex_addr].v[k] = sel - 62; continue; }
                        } else {
                            sel = ip >> (13 + 3 * k) & 7, ptr = (ip & 63) + sel;
                            if (sel >= 4) { q.t[l][tex_addr].v[k] = sel == 5 ? 1 : 0; continue; }
                        }
                        if (ptr >= comps) return fail("RS reads texture component %u of %u", ptr, comps);
                        q.t[l][tex_addr].v[k] = tc[ptr];
                    }
                }
                if (col_cn) {
                    if (col_ptr >= ncol || col_fmt) return fail("RS colour %u format %u", col_ptr, col_fmt);
                    for (int k = 0; k < 4; ++k) q.t[l][col_addr].v[k] = col[col_ptr][k];
                }
            }
        }
        q.sample = [this](uint32_t u, uint32_t op, const Vec4* c, Vec4* o) { sample(u, op, c, o); };
        q.fail = [this](const std::string& s) { error("fragment program: " + s); };
        if (r500()) {
            const uint32_t a = R(0x4630), range = R(0x4634), offset = R(0x4638) & 0x1ff;
            const uint32_t start = (a & 0x1ff) + offset, end = (a >> 16 & 0x1ff) + offset;
            if (start < (range & 0x1ff) || end > (range & 0x1ff) + (range >> 16 & 0x1ff) || R(0x4624)) return fail("US code %x range %x", a, range);
            us_r500({us_inst.data(), start, end, us_const.data(), 256}, q);
        } else {
            const uint32_t cfg = R(0x4600), co = R(0x4608), a3 = R(0x461c);
            if (cfg & 7) return fail("US_CONFIG %x: nodes", cfg);
            if (!(a3 & 1u << 22)) return fail("US_CODE_ADDR_3 %x writes no output", a3);
            const uint32_t alu = (co & 63) + (a3 & 63), nalu = (a3 >> 6 & 63) + 1, tex = (co >> 13 & 31) + (a3 >> 12 & 31);
            const uint32_t ntex = cfg & 8 ? (a3 >> 17 & 31) + 1 : 0;
            if (alu + nalu > (co & 63) + (co >> 6 & 127) + 1 || alu + nalu > 64 || (ntex && (tex + ntex > (co >> 13 & 31) + (co >> 18 & 63) + 1 || tex + ntex > 32)))
                return fail("US code %x %x", co, a3);
            const uint32_t* r = reg.data();
            us_r300({r + 0x4620 / 4 + tex, r + 0x46c0 / 4 + alu, r + 0x47c0 / 4 + alu, r + 0x48c0 / 4 + alu, r + 0x49c0 / 4 + alu, ntex, nalu, r + 0x4c00 / 4, 32}, q);
        }
        for (int l = 0; l < kLanes; ++l) {
            if (!cover[l]) continue;
            const double z = w[l][0] * v[0].z + w[l][1] * v[1].z + w[l][2] * v[2].z;
            fragment(qx + (l & 1), qy + (l >> 1), z, q.out[l]);
        }
    }

    // --- fragments ---
    static bool compare_gl(uint32_t f, double a, double b) { // never, less, equal, lequal, greater, notequal, gequal, always
        switch (f & 7) {
        case 0: return false;
        case 1: return a < b;
        case 2: return a == b;
        case 3: return a <= b;
        case 4: return a > b;
        case 5: return a != b;
        case 6: return a >= b;
        default: return true;
        }
    }
    static bool compare_zs(uint32_t f, double a, double b) { // never, less, lequal, equal, gequal, greater, notequal, always
        static constexpr uint8_t kGl[8] = {0, 1, 3, 2, 6, 4, 5, 7};
        return compare_gl(kGl[f & 7], a, b);
    }
    static uint32_t stencil_op(uint32_t op, uint32_t s, uint32_t ref) {
        switch (op & 7) {
        case 1: return 0;
        case 2: return ref;
        case 3: return std::min(s + 1, 255u);
        case 4: return s ? s - 1 : 0;
        case 5: return ~s & 255;
        case 6: return (s + 1) & 255;
        case 7: return (s - 1) & 255;
        default: return s;
        }
    }
    void fragment(int x, int y, double z01, const Vec4& c) {
        const uint32_t af = R(0x4bd4);
        if (af & 1u << 11) {
            if (!(af & 1u << 12)) return fail("alpha test without 8 bits");
            if (!compare_gl(af >> 8, std::floor(sat(c.v[3]) * 255 + 0.5), af & 255)) return;
        }
        const uint32_t zc = R(0x4f00), zs = R(0x4f04);
        if ((zc & 7) == 4) return ztouch(x, y); // the zmask's tiles to memory
        if (zc & 3) {
            const uint32_t zf = R(0x4f10) & 15, zp = R(0x4f24);
            const bool z24 = zf == 2, stencil = zc & 1, ztest = zc & 2;
            if (zf != 0 && zf != 2) return fail("depth format %u", zf);
            if (stencil && !z24) return fail("stencil without a stencil buffer");
            if (zc & ~0x7u) return fail("ZB_CNTL %x", zc);
            const uint32_t zn = z24 ? 4 : 2, max = z24 ? 0xffffff : 0xffff, pitch = (zp & 0x3ffc) * zn;
            if (!pitch || (zp & ~0x7fffcu)) return fail("ZB_DEPTHPITCH %x", zp);
            const uint64_t at = R(0x4f20) + tile_at(uint64_t(y) * pitch + uint64_t(x) * zn, pitch, zp >> 16 & 1, (zp >> 17 & 3) != 0);
            ztouch(x, y);
            const uint32_t old = load(at, zn), old_z = old & max, old_s = z24 ? old >> 24 : 0, sr = R(0x4f08);
            const auto nz = static_cast<uint32_t>(std::floor(sat(z01) * max + 0.5));
            const uint32_t ref = sr & 255, mask = sr >> 8 & 255, wm = sr >> 16 & 255;
            const bool sp = !stencil || compare_zs(zs >> 3, ref & mask, old_s & mask);
            const bool zpass = !ztest || compare_zs(zs, nz, old_z);
            uint32_t s = old_s;
            if (stencil) s = stencil_op(!sp ? zs >> 6 : zpass ? zs >> 9 : zs >> 12, old_s, ref), s = (s & wm) | (old_s & ~wm);
            const uint32_t nv = sp && zpass && ztest && (zc & 4) ? nz : old_z;
            if (nv != old_z || s != old_s) store(at, z24 ? nv | s << 24 : nv, zn), depth_dirty = true;
            if (nv != old_z && R(0x4f1c) & 1) hiz_update(x, y);
            else if (nv != old_z && R(0x4f20) == howner) hstale = true;
            else if (nv != old_z && howner == ~uint64_t{0} && std::find(hwritten.begin(), hwritten.end(), R(0x4f20)) == hwritten.end())
                hwritten.push_back(R(0x4f20));
            if (!sp || !zpass) return;
        }
        const uint32_t mask = R(0x4e0c) & 15;
        if (!mask) return; // the CB discards the quads
        const uint32_t cp = R(0x4e38), cf = cp >> 21 & 15, of = R(0x46a4);
        const uint32_t n = cf == 6 ? 4 : cf == 3 || cf == 4 || cf == 15 ? 2 : 0, pitch = (cp & 0x3ffe) * n;
        if (!n || !pitch || (cp & 0xfe1c0001u)) return fail("RB3D_COLORPITCH0 %x", cp);
        if ((of & 31) || (of >> 16)) return fail("US_OUT_FMT_0 %x", of);
        const uint64_t at = R(0x4e28) + tile_at(uint64_t(y) * pitch + uint64_t(x) * n, pitch, cp >> 16 & 1, (cp >> 17 & 3) != 0);
        // C0 to C3 of the output, of the target and of the constant
        double src[4], dst[4], k[4];
        static constexpr int kComp[4] = {3, 0, 1, 2}; // selects A, R, G, B
        for (int i = 0; i < 4; ++i) src[i] = sat(c.v[kComp[of >> (8 + 2 * i) & 3]]);
        const uint32_t dv = load(at, n);
        auto f = [dv](int shift, int bits) { return (dv >> shift & ((1u << bits) - 1)) / static_cast<double>((1u << bits) - 1); };
        static constexpr int kBits[16][4] = {{}, {}, {}, {5, 5, 5, 1}, {5, 6, 5, 0}, {}, {8, 8, 8, 8}, {}, {}, {}, {}, {}, {}, {}, {}, {4, 4, 4, 4}};
        int shift = 0;
        for (int i = 0; i < 4; ++i) dst[i] = kBits[cf][i] ? f(shift, kBits[cf][i]) : 1, shift += kBits[cf][i];
        if (r500()) {
            const uint32_t ar = R(0x4ef8), gb = R(0x4efc);
            k[0] = (gb & 0xffff) / 1023.0, k[1] = (gb >> 16) / 1023.0, k[2] = (ar & 0xffff) / 1023.0, k[3] = (ar >> 16) / 1023.0;
        } else {
            for (int i = 0; i < 4; ++i) k[i] = (R(0x4e10) >> (8 * i) & 255) / 255.0;
        }
        double o[4] = {src[0], src[1], src[2], src[3]};
        const uint32_t bc = R(0x4e04);
        if (bc & 1) {
            if (!(bc & 4)) return fail("blending without reading the target, %x", bc);
            for (int i = 0; i < 4; ++i) {
                const uint32_t b = i == 3 && (bc & 2) ? R(0x4e08) : bc, sf = b >> 16 & 63, df = b >> 24 & 63, fcn = b >> 12 & 7;
                auto fa = [&](uint32_t fi) {
                    if ((fi == 40 || fi == 41 || fi == 42) && !kBits[cf][3]) fail("destination alpha of a target without alpha");
                    if (fi == 42) return i == 3 ? 1.0 : std::min(src[3], 1 - dst[3]);
                    if (fi >= 43 && fi <= 46) return fi == 43 ? k[i] : fi == 44 ? 1 - k[i] : fi == 45 ? k[3] : 1 - k[3];
                    if (fi < 32 || fi > 41) return fail("blend factor %u", fi), 0.0;
                    const double kF[10] = {0, 1, src[i], 1 - src[i], dst[i], 1 - dst[i], src[3], 1 - src[3], dst[3], 1 - dst[3]};
                    return kF[fi - 32];
                };
                const double a = src[i] * fa(sf), d = dst[i] * fa(df);
                switch (fcn) {
                case 0: o[i] = sat(a + d); break;
                case 1: o[i] = a + d; break;
                case 2: o[i] = sat(a - d); break;
                case 3: o[i] = a - d; break;
                case 4: o[i] = std::min(src[i], dst[i]); break;
                case 5: o[i] = std::max(src[i], dst[i]); break;
                case 6: o[i] = sat(d - a); break;
                default: o[i] = d - a; break;
                }
            }
        }
        const uint32_t dither = R(0x4e50);
        uint32_t val = 0, keep = 0;
        shift = 0;
        for (int i = 0; i < 4; ++i) {
            const int bits = kBits[cf][i];
            if (!bits) continue;
            const uint32_t m = (1u << bits) - 1, mode = i == 3 ? dither >> 2 & 3 : dither & 3;
            if (mode > 1) fail("dither mode %x", dither);
            val |= static_cast<uint32_t>(sat(o[i]) * m + (mode ? 0.5 : 0)) << shift;
            if (!(mask >> i & 1)) keep |= m << shift;
            shift += bits;
        }
        const uint32_t rc = R(0x4e18);
        if (rc & 4) {
            const uint32_t rop = rc >> 8 & 15;
            val = (rop & 1 ? ~val & ~dv : 0) | (rop & 2 ? ~val & dv : 0) | (rop & 4 ? val & ~dv : 0) | (rop & 8 ? val & dv : 0);
        }
        if (n == 2) keep &= 0xffff, val &= 0xffff;
        store(at, (val & ~keep) | (dv & keep), n), color_dirty = true;
    }
};

} // namespace emu
