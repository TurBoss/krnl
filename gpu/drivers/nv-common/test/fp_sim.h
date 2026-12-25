// Executing model of the NV30 / NV40 fragment processor for the host test of the fragment program compiler
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "drivers/nv-common/fp/fp.h"
#include "drivers/nv-common/fp/isa.h"

// Runs a 2x2 quad (lane = x + 2 y) from the memory image of a program, decoded as the hardware reads it (halfword
// swapped words on big-endian hosts). Execution masks follow IFE / REP / BRK and KIL. Besides what it computes, it
// refuses what the compiler must not emit: opcodes the target lacks or that are unverified (NV3x RSQ/LIT/LRP/POW on
// NV4x, LOOP, CAL, RET), abs on sources 1 and 2, the second condition register, index and precision fields, source
// type 3, registers beyond FP_CONTROL's count, an R register also written as H, DDX/DDY writing .zw, flow offsets
// out of order, BRK outside of a loop, END inside flow control, running past the last slot, TXB/TXL whose bias in
// source 1 .x (RSX) and coordinate .w (nouveau) differ. Temps start as NaN, the results as 0 (RPCS3 hardware tests).
namespace fpsim {

namespace isa = fb::nv::fp::isa;

struct Config {
    bool nv40 = true;
    bool big_endian = false; // a big-endian GPU: the 32-bit words of the image hold halfword swapped program words
    bool round_down = false; // FP16 results rounded toward zero, else to nearest
    bool ddy_inverted = false; // DDY against the inverted window y: COORD_CONVENTIONS ORIGIN_INVERTED on NV4x
};

using Vec4 = float[4];

// Texture request: op is the opcode, coordinates per lane after the swizzle, a1 / a2 sources 1 and 2
using TexFn = std::function<void(uint32_t unit, uint8_t op, const float (*c)[4], const float (*a1)[4], const float (*a2)[4],
                                 float (*res)[4])>;

inline float half_round(float f) {
    if (std::isnan(f)) return f;
    const float a = std::fabs(f);
    if (a >= 65520.0f) return std::copysign(INFINITY, f);
    if (a < 6.103515625e-05f) { // subnormal halves: multiples of 2^-24
        const float q = std::nearbyint(a * 16777216.0f) / 16777216.0f;
        return std::copysign(q, f);
    }
    int e;
    const float m = std::frexp(a, &e); // a = m 2^e, m in [0.5, 1)
    const float q = std::nearbyint(m * 2048.0f) / 2048.0f;
    return std::copysign(std::ldexp(q, e), f);
}
// FP16 toward zero: the largest finite half at most
inline float half_trunc(float f) {
    if (std::isnan(f) || std::isinf(f)) return f;
    const float a = std::fabs(f);
    if (a >= 65504.0f) return std::copysign(65504.0f, f);
    if (a < 6.103515625e-05f) return std::copysign(std::trunc(a * 16777216.0f) / 16777216.0f, f);
    int e;
    const float m = std::frexp(a, &e);
    return std::copysign(std::ldexp(std::trunc(m * 2048.0f) / 2048.0f, e), f);
}
inline float half_conv(float f, bool down) { return down ? half_trunc(f) : half_round(f); }

struct Quad {
    float in[15][4][4]; // input register, lane, component
    bool alive[4] = {true, true, true, true};
    Quad() {
        for (auto& r : in)
            for (auto& l : r)
                for (float& c : l) c = NAN;
    }
};

class Machine {
public:
    Config cfg;
    std::string err;
    bool killed[4] = {};
    float color[4][4][4] = {}; // target, lane, component (H0, H4, H6, H8)
    float depth[4] = {};
    uint32_t executed = 0;

    bool run(const std::vector<uint32_t>& mem, uint32_t control, const Quad& q, const TexFn& tex) {
        err.clear();
        mem_ = &mem, q_ = &q;
        nslots_ = static_cast<uint32_t>(mem.size() / 4);
        temps_ = cfg.nv40 ? control >> 24 : ((control & 15) + 1) * 2;
        const bool fp32_out = cfg.nv40 && (control & 0x40); // colours from R0, R2-R4 (libgcm 32-bit exports)
        if (temps_ > 64) return fail("FP_CONTROL temp count beyond 64");
        for (auto& r : r_)
            for (auto& l : r)
                for (float& c : l) c = NAN;
        for (auto& h : h_)
            for (auto& l : h)
                for (float& c : l) c = 0;
        std::memset(wrote_r_, 0, sizeof(wrote_r_));
        std::memset(wrote_h_, 0, sizeof(wrote_h_));
        for (auto& l : r_[1])
            for (float& c : l) c = 0; // depth result register
        for (auto& l : cc_)
            for (float& c : l) c = 0;
        for (int l = 0; l < 4; ++l) killed[l] = !q.alive[l];
        uint8_t active = live();
        struct Frame {
            bool loop;
            uint32_t start, else_slot, end;
            uint8_t outer, cond, broken;
            uint32_t count;
            bool in_else;
        };
        std::vector<Frame> st;
        auto broken_outside = [&](size_t below) {
            uint8_t b = 0;
            for (size_t k = 0; k < below; ++k)
                if (st[k].loop) b |= st[k].broken;
            return b;
        };
        uint32_t pc = 0;
        for (uint32_t steps = 0;; ++steps) {
            if (steps > (1u << 22)) return fail("runaway program");
            // frame boundaries at pc
            for (bool again = true; again && !st.empty();) {
                again = false;
                Frame& f = st.back();
                if (!f.loop) {
                    if (pc == f.else_slot && pc != f.end && !f.in_else) {
                        f.in_else = true;
                        active = static_cast<uint8_t>(f.outer & ~f.cond & live() & ~broken_outside(st.size() - 1));
                        again = true;
                    } else if (pc == f.end) {
                        active = static_cast<uint8_t>(f.outer & live() & ~broken_outside(st.size() - 1));
                        st.pop_back();
                        again = true;
                    }
                } else if (pc == f.end) {
                    --f.count;
                    const uint8_t cont = static_cast<uint8_t>(f.outer & ~f.broken & live() & ~broken_outside(st.size() - 1));
                    if (f.count && cont) {
                        active = cont;
                        pc = f.start;
                    } else {
                        const uint8_t outer = f.outer;
                        st.pop_back();
                        active = static_cast<uint8_t>(outer & live() & ~broken_outside(st.size()));
                        again = true;
                    }
                }
            }
            if (pc >= nslots_) return fail("ran past the last slot");
            uint32_t w[4];
            for (int k = 0; k < 4; ++k) w[k] = fb::nv::fp::gpu_word(mem[pc * 4 + k], cfg.big_endian);
            const uint8_t op = static_cast<uint8_t>((w[0] >> 24 & 63) | (w[2] >> 31) << 6);
            const bool end = w[0] & 1;
            ++executed;
            if (op & 0x40) {
                if (!cfg.nv40) return fail("flow control on NV3x");
                const uint8_t cond = cond_lanes(w[1], active);
                if (op == isa::kIfe) {
                    Frame f{false, 0, (w[2] & 0x7fffffffu) >> 2, w[3] >> 2, active, cond, 0, 0, false};
                    if ((w[2] & 3) || (w[3] & 3)) return fail("IFE offset not at a slot");
                    if (f.else_slot <= pc || f.end < f.else_slot || f.end > nslots_) return fail("IFE offsets out of order");
                    st.push_back(f);
                    active = static_cast<uint8_t>(active & cond);
                } else if (op == isa::kRep) {
                    const uint32_t n = w[2] >> 2 & 255;
                    if ((w[2] >> 10 & 255) != n || (w[2] >> 19 & 255) != n) return fail("REP counts differ");
                    Frame f{true, pc + 1, 0, w[3] >> 2, active, 0, 0, n, false};
                    if ((w[3] & 3) || f.end <= pc + 1 || f.end > nslots_ || !n) return fail("REP offset or count");
                    st.push_back(f);
                } else if (op == isa::kBrk) {
                    size_t l = st.size();
                    while (l && !st[l - 1].loop) --l;
                    if (!l) return fail("BRK outside of a loop");
                    st[l - 1].broken |= cond;
                    active = static_cast<uint8_t>(active & ~cond);
                } else {
                    return fail("flow control opcode the model does not run (LOOP, CAL, RET)");
                }
                if (end) return fail("END on flow control");
                ++pc;
                continue;
            }
            if (!exec(w, op, pc, active, tex)) return false;
            if (op == isa::kKil) active = static_cast<uint8_t>(active & live());
            pc += has_const(w, op) ? 2 : 1;
            if (end) {
                if (!st.empty()) return fail("END inside flow control");
                break;
            }
        }
        for (int t = 0; t < 4; ++t)
            for (int l = 0; l < 4; ++l)
                for (int c = 0; c < 4; ++c) color[t][l][c] = fp32_out ? r_[t ? t + 1 : 0][l][c] : h_[fb_color_half(t)][l][c];
        for (int l = 0; l < 4; ++l) depth[l] = r_[1][l][2];
        return true;
    }

private:
    uint32_t nslots_ = 0, temps_ = 0;
    float r_[64][4][4];  // R registers
    float h_[128][4][4]; // H registers, apart from R: the model refuses using one register both ways
    bool wrote_r_[64], wrote_h_[64];
    float cc_[4][4];
    const std::vector<uint32_t>* mem_ = nullptr;

    static int fb_color_half(int t) { return t == 0 ? 0 : 2 + 2 * t; }
    bool fail(const std::string& e) {
        if (err.empty()) err = e;
        return false;
    }
    uint8_t live() const {
        uint8_t m = 0;
        for (int l = 0; l < 4; ++l)
            if (!killed[l]) m |= static_cast<uint8_t>(1u << l);
        return m;
    }
    static bool test(uint8_t cond, float v) {
        if (std::isnan(v)) return cond == isa::kTr || cond == isa::kNe; // unordered
        return ((cond & 1) && v < 0) || ((cond & 2) && v == 0) || ((cond & 4) && v > 0);
    }
    // Lanes of `active` where the test of word 1 holds for any component
    uint8_t cond_lanes(uint32_t w1, uint8_t active) const {
        const uint8_t cond = w1 >> 18 & 7, swz = static_cast<uint8_t>(w1 >> 21);
        uint8_t m = 0;
        for (int l = 0; l < 4; ++l) {
            if (!(active >> l & 1)) continue;
            bool any = false;
            for (int c = 0; c < 4; ++c) any = any || test(cond, cc_[l][swz >> (2 * c) & 3]);
            if (any) m |= static_cast<uint8_t>(1u << l);
        }
        return m;
    }
    bool has_const(const uint32_t* w, uint8_t op) const {
        if (op & 0x40) return false;
        for (int k = 1; k < 4; ++k)
            if ((w[k] & 3) == isa::kConst) return true;
        return false;
    }
    bool read(uint32_t f, bool abs, uint32_t input, const uint32_t* cst, const Quad* q, float (*v)[4]) {
        const uint32_t type = f & 3, reg = f >> 2 & (cfg.nv40 ? 63 : 31);
        const bool half = f >> 8 & 1;
        if (!cfg.nv40 && (f >> 7 & 1)) return fail("NV3x register field beyond 5 bits");
        float raw[4][4];
        for (int l = 0; l < 4; ++l)
            for (int c = 0; c < 4; ++c) {
                float x = 0;
                switch (type) {
                case isa::kTemp:
                    if (half ? reg / 2 >= temps_ : reg >= temps_) return fail("register beyond FP_CONTROL's count");
                    x = half ? h_[reg][l][c] : r_[reg][l][c];
                    break;
                case isa::kInput:
                    x = q->in[input][l][c];
                    if (input == isa::kCol0 || input == isa::kCol1) x = std::fmin(std::fmax(x, 0.0f), 1.0f); // RPCS3
                    break;
                case isa::kConst: std::memcpy(&x, &cst[c], 4); break;
                default: return fail("source type 3");
                }
                raw[l][c] = x;
            }
        for (int l = 0; l < 4; ++l)
            for (int c = 0; c < 4; ++c) {
                float x = raw[l][f >> (9 + 2 * c) & 3];
                if (abs) x = std::fabs(x);
                if (f >> 17 & 1) x = -x;
                v[l][c] = x;
            }
        return true;
    }
    bool exec(const uint32_t* w, uint8_t op, uint32_t pc, uint8_t active, const TexFn& tex) {
        const bool nv40 = cfg.nv40;
        switch (op) {
        case isa::kNop: case isa::kMov: case isa::kMul: case isa::kAdd: case isa::kMad: case isa::kDp3: case isa::kDp4:
        case isa::kMin: case isa::kMax: case isa::kSlt: case isa::kSge: case isa::kSle: case isa::kSgt: case isa::kSne:
        case isa::kSeq: case isa::kFrc: case isa::kFlr: case isa::kKil: case isa::kDdx: case isa::kDdy: case isa::kTex:
        case isa::kTxp: case isa::kTxd: case isa::kRcp: case isa::kEx2: case isa::kLg2: case isa::kStr: case isa::kSfl:
        case isa::kCos: case isa::kSin: case isa::kTxb: break;
        case isa::kRsqNv30: if (!nv40) break; return fail("RSQ on NV4x (nouveau lowers it)");
        case isa::kTxlNv40: if (nv40) break; return fail("TXL on NV3x");
        default: return fail("opcode " + std::to_string(op));
        }
        if (w[1] >> 30) return fail("second condition register");
        if (w[2] >> 18 & 0x3ff) return fail("abs or precision modifiers in word 2");
        if (w[3] >> 18) return fail("abs, index or perspective fields in word 3");
        if (!nv40 && (w[2] >> 31)) return fail("opcode bit 6 on NV3x");
        const uint32_t* cst = nullptr;
        if (has_const(w, op)) {
            if (pc + 1 >= nslots_) return fail("constant past the last slot");
            static thread_local uint32_t c4[4];
            for (int k = 0; k < 4; ++k) c4[k] = fb::nv::fp::gpu_word((*mem_)[(pc + 1) * 4 + k], cfg.big_endian);
            cst = c4;
        }
        const uint32_t input = w[0] >> 13 & 15;
        if (input > 14 || (input == isa::kFacing && !nv40)) return fail("input register the target lacks");
        float a[4][4], b[4][4], c[4][4], res[4][4] = {};
        if (!read(w[1], w[1] >> 29 & 1, input, cst, q_, a) || !read(w[2], false, input, cst, q_, b) ||
            !read(w[3], false, input, cst, q_, c))
            return false;
        const uint8_t mask = w[0] >> 9 & 15;
        for (int l = 0; l < 4; ++l)
            for (int k = 0; k < 4; ++k) {
                float r = 0;
                switch (op) {
                case isa::kMov: r = a[l][k]; break;
                case isa::kMul: r = a[l][k] * b[l][k]; break;
                case isa::kAdd: r = a[l][k] + b[l][k]; break;
                case isa::kMad: r = a[l][k] * b[l][k] + c[l][k]; break;
                case isa::kDp3: r = a[l][0] * b[l][0] + a[l][1] * b[l][1] + a[l][2] * b[l][2]; break;
                case isa::kDp4: r = a[l][0] * b[l][0] + a[l][1] * b[l][1] + a[l][2] * b[l][2] + a[l][3] * b[l][3]; break;
                case isa::kMin: r = std::fmin(a[l][k], b[l][k]); break;
                case isa::kMax: r = std::fmax(a[l][k], b[l][k]); break;
                case isa::kSlt: r = a[l][k] < b[l][k]; break;
                case isa::kSge: r = a[l][k] >= b[l][k]; break;
                case isa::kSle: r = a[l][k] <= b[l][k]; break;
                case isa::kSgt: r = a[l][k] > b[l][k]; break;
                case isa::kSne: r = a[l][k] != b[l][k]; break;
                case isa::kSeq: r = a[l][k] == b[l][k]; break;
                case isa::kFrc: r = a[l][k] - std::floor(a[l][k]); break;
                case isa::kFlr: r = std::floor(a[l][k]); break;
                case isa::kRcp: r = 1.0f / a[l][0]; break;
                case isa::kRsqNv30: r = 1.0f / std::sqrt(a[l][0]); break;
                case isa::kEx2: r = std::exp2(a[l][0]); break;
                case isa::kLg2: r = std::log2(a[l][0]); break;
                case isa::kCos: r = std::cos(a[l][0]); break;
                case isa::kSin: r = std::sin(a[l][0]); break;
                case isa::kStr: r = 1.0f; break;
                case isa::kSfl: r = 0.0f; break;
                case isa::kDdx: r = a[l | 1][k] - a[l & 2][k]; break;
                case isa::kDdy: r = (a[(l & 1) | 2][k] - a[l & 1][k]) * (cfg.ddy_inverted ? -1.0f : 1.0f); break;
                default: break;
                }
                res[l][k] = r;
            }
        if ((op == isa::kDdx || op == isa::kDdy) && (mask & 0xc)) return fail("DDX / DDY writing .zw");
        if (op == isa::kTex || op == isa::kTxp || op == isa::kTxb || op == isa::kTxlNv40 || op == isa::kTxd) {
            if ((op == isa::kTxb || op == isa::kTxlNv40))
                for (int l = 0; l < 4; ++l)
                    if ((active >> l & 1) && !(a[l][3] == b[l][0] || (std::isnan(a[l][3]) && std::isnan(b[l][0]))))
                        return fail("TXB / TXL bias in .w and source 1 .x differ");
            tex(w[0] >> 17 & 15, op, a, b, c, res);
        }
        // result scale and saturation
        const uint32_t scale = w[2] >> 28 & 7;
        if (scale == 4) return fail("result scale 4");
        const float sm = scale == 0 ? 1.0f : scale < 4 ? static_cast<float>(1u << scale) : 1.0f / static_cast<float>(1u << (scale - 4));
        const bool sat = w[0] >> 31 & 1;
        for (auto& l : res)
            for (float& x : l) {
                x *= sm;
                if (sat) x = std::fmin(std::fmax(x, 0.0f), 1.0f); // fmin / fmax: NaN to 0
            }
        const uint8_t cond = w[1] >> 18 & 7, swz = static_cast<uint8_t>(w[1] >> 21);
        if (op == isa::kKil) {
            for (int l = 0; l < 4; ++l) {
                if (!(active >> l & 1)) continue;
                bool any = false;
                for (int k = 0; k < 4; ++k) any = any || test(cond, cc_[l][swz >> (2 * k) & 3]);
                if (any) killed[l] = true;
            }
            return true;
        }
        if (op == isa::kNop) return true;
        const bool no_dest = w[0] >> 30 & 1, half = w[0] >> 7 & 1, cc_set = w[0] >> 8 & 1;
        const uint32_t dst = w[0] >> 1 & (nv40 ? 63 : 31);
        if (!nv40 && (w[0] >> 6 & 1)) return fail("NV3x destination field beyond 5 bits");
        if (!no_dest) {
            if (half ? dst / 2 >= temps_ : dst >= temps_) return fail("destination beyond FP_CONTROL's count");
            if (half) wrote_h_[dst / 2] = true;
            else wrote_r_[dst] = true;
            if (wrote_h_[half ? dst / 2 : dst] && wrote_r_[half ? dst / 2 : dst]) return fail("register written as R and H");
        }
        for (int l = 0; l < 4; ++l) {
            if (!(active >> l & 1)) continue;
            for (int k = 0; k < 4; ++k) {
                if (!(mask >> k & 1) || !test(cond, cc_[l][swz >> (2 * k) & 3])) continue;
                const float v = half ? half_conv(res[l][k], cfg.round_down) : res[l][k];
                if (!no_dest) (half ? h_[dst][l][k] : r_[dst][l][k]) = v;
                if (cc_set) cc_[l][k] = v;
            }
        }
        return true;
    }

    const Quad* q_ = nullptr;
};

} // namespace fpsim
