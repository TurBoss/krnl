// Host model of the PowerVR Rogue USC and TPU for fragment code tests: decodes instruction groups after the Rogue
// ISA (Mesa src/imagination/pco/pco_isa.py, operand routing pco_map.py) and samples textures after the TEXSTATE words
// (Mesa csbgen/rogue/texstate.xml) and the twiddled layout (Mesa pvr_image.c, pco/usclib/tex.cl)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace rogue_model {

inline float f32(uint32_t v) {
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}
inline uint32_t u32(float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    return v;
}
inline uint32_t pow2_ceil(uint32_t v) {
    uint32_t p = 1u;
    while (p < v) p <<= 1u;
    return p;
}

// GPU memory: one host range at a GPU address
struct Memory {
    uint64_t gva = 0;
    const uint8_t* host = nullptr;
    uint64_t size = 0;
    bool read(uint64_t a, void* out, uint32_t n) const {
        if (a < gva || a + n > gva + size) return false;
        std::memcpy(out, host + (a - gva), n);
        return true;
    }
};

// A 2x2 quad, lane = x + 2 y
struct Quad {
    static constexpr uint32_t kLanes = 4;
    uint32_t temp[256][kLanes]{};
    uint32_t shared[512]{};
    uint32_t coeff[256]{};    // iterator coefficients A, B, C per component, 4 apart
    uint32_t pixout[4][kLanes]{};
    float x[kLanes]{}, y[kLanes]{}; // sample positions the iterators evaluate at
    uint32_t smp_count = 0;
    std::vector<std::string> trace;
};

class Usc {
public:
    Usc(Quad& q, const Memory& m) : q_(q), m_(m) {}
    std::string error;

    bool run(const uint8_t* code, uint32_t bytes) {
        uint32_t at = 0;
        for (uint32_t n = 0; n < 4096u; ++n) {
            if (at >= bytes) return fail("ran past the end of the program");
            uint32_t len = 0;
            bool end = false;
            if (!group(code + at, bytes - at, len, end)) {
                char b[48];
                std::snprintf(b, sizeof b, " (group at byte %u)", at);
                error += b;
                return false;
            }
            at += len;
            if (end) return true;
        }
        return fail("no end");
    }

private:
    struct Op {
        uint32_t bank = 0, num = 0;
        bool set = false;
    };
    Quad& q_;
    const Memory& m_;

    bool fail(const std::string& why) {
        error = why;
        return false;
    }

    // Register read / write: banks special (constants, pixel output), temp, vertex input, coefficient, shared
    bool rd(const Op& r, uint32_t lane, uint32_t& v) {
        switch (r.bank) {
        case 0:
            if (r.num == 0u) return v = 0u, true;
            if (r.num == 64u) return v = 0x3f800000u, true;
            if (r.num >= 32u && r.num < 36u) return v = q_.pixout[r.num - 32u][lane], true;
            return fail("read of special register " + std::to_string(r.num));
        case 1:
            if (r.num >= 256u) return fail("temp out of range");
            return v = q_.temp[r.num][lane], true;
        case 3:
            if (r.num >= 256u) return fail("coefficient out of range");
            return v = q_.coeff[r.num], true;
        case 4:
            if (r.num >= 512u) return fail("shared out of range");
            return v = q_.shared[r.num], true;
        default: return fail("read of bank " + std::to_string(r.bank));
        }
    }
    bool wr(const Op& r, uint32_t lane, uint32_t v) {
        if (r.bank == 1u && r.num < 256u) return q_.temp[r.num][lane] = v, true;
        if (r.bank == 0u && r.num >= 32u && r.num < 36u) return q_.pixout[r.num - 32u][lane] = v, true;
        return fail("write to bank " + std::to_string(r.bank) + " register " + std::to_string(r.num));
    }

    static uint32_t bits(const uint8_t* b, uint32_t byte, uint32_t hi, uint32_t lo) {
        return (b[byte] >> lo) & ((1u << (hi - lo + 1u)) - 1u);
    }

    // Lower or upper sources (I_SRC); returns the byte count, 0 if malformed
    uint32_t srcs(const uint8_t* b, Op (&s)[3], int& mux, bool upper) {
        s[0] = s[1] = s[2] = Op{};
        mux = -1;
        s[0].set = true;
        if (!bits(b, 0, 7, 7)) {
            s[0].bank = bits(b, 0, 6, 6), s[0].num = bits(b, 0, 5, 0);
            return 1u;
        }
        const bool sel = bits(b, 1, 7, 7), ext1 = bits(b, 1, 6, 6);
        if (!sel && !ext1) {
            s[0].bank = bits(b, 0, 6, 6) | bits(b, 1, 3, 2) << 1;
            s[0].num = bits(b, 0, 5, 0) | bits(b, 1, 1, 0) << 6 | bits(b, 2, 2, 0) << 8;
            if (!upper) mux = static_cast<int>(bits(b, 1, 5, 4));
            return 3u;
        }
        s[1].set = true;
        if (sel && !ext1) {
            s[0].bank = bits(b, 0, 6, 6), s[0].num = bits(b, 0, 5, 0);
            s[1].bank = bits(b, 1, 5, 5), s[1].num = bits(b, 1, 4, 0);
            return 2u;
        }
        const bool ext2 = bits(b, 2, 7, 7);
        s[0].bank = bits(b, 0, 6, 6) | bits(b, 2, 4, 4) << 1;
        s[0].num = bits(b, 0, 5, 0) | bits(b, 2, 2, 2) << 6;
        s[1].bank = bits(b, 1, 5, 5) | bits(b, 2, 3, 3) << 1;
        s[1].num = bits(b, 1, 4, 0) | bits(b, 2, 1, 0) << 5;
        const int mux2 = upper ? -1 : static_cast<int>(bits(b, 2, 6, 5));
        if (sel) {
            if (!ext2) return mux = mux2, 3u;
            s[0].bank |= bits(b, 3, 3, 3) << 2;
            s[0].num |= bits(b, 3, 1, 1) << 7 | bits(b, 3, 7, 5) << 8;
            s[1].num |= bits(b, 3, 0, 0) << 7;
            if (!upper) mux = mux2 | static_cast<int>(bits(b, 3, 4, 4)) << 2;
            return 4u;
        }
        s[2].set = true;
        s[2].bank = bits(b, 3, 7, 6), s[2].num = bits(b, 3, 5, 0);
        if (!ext2) return mux = mux2, 4u;
        s[0].bank |= bits(b, 4, 3, 3) << 2;
        s[0].num |= bits(b, 4, 1, 1) << 7;
        s[1].num |= bits(b, 4, 0, 0) << 7;
        s[2].bank |= bits(b, 4, 7, 7) << 2;
        s[2].num |= bits(b, 4, 6, 5) << 6;
        if (!upper) mux = mux2 | static_cast<int>(bits(b, 4, 4, 4)) << 2;
        if (!bits(b, 4, 2, 2)) return 5u;
        s[0].num |= bits(b, 5, 2, 0) << 8;
        s[2].num |= bits(b, 5, 5, 3) << 8;
        return 6u;
    }

    // Destinations (I_DST)
    uint32_t dsts(const uint8_t* b, bool w0p, bool w1p, Op& w0, Op& w1) {
        w0 = w1 = Op{};
        if (!w0p && !w1p) return 0u;
        if (w0p != w1p) {
            Op& w = w0p ? w0 : w1;
            w.set = true;
            w.bank = bits(b, 0, 6, 6), w.num = bits(b, 0, 5, 0);
            if (!bits(b, 0, 7, 7)) return 1u;
            w.bank |= bits(b, 1, 3, 2) << 1;
            w.num |= bits(b, 1, 1, 0) << 6 | bits(b, 1, 6, 4) << 8;
            return 2u;
        }
        w0.set = w1.set = true;
        w0.bank = bits(b, 0, 7, 7), w0.num = bits(b, 0, 6, 0);
        w1.bank = bits(b, 1, 6, 6), w1.num = bits(b, 1, 5, 0);
        if (!bits(b, 1, 7, 7)) return 2u;
        w0.num &= 0x7fu;
        w0.bank |= bits(b, 2, 2, 1) << 1;
        w0.num = (w0.num & 0x7fu) | bits(b, 2, 0, 0) << 7;
        w1.bank |= bits(b, 2, 6, 5) << 1;
        w1.num |= bits(b, 2, 4, 3) << 6;
        if (!bits(b, 2, 7, 7)) return 3u;
        w0.num |= bits(b, 3, 2, 0) << 8;
        w1.num |= bits(b, 3, 5, 3) << 8;
        return 4u;
    }

    bool group(const uint8_t* g, uint32_t avail, uint32_t& len, bool& end) {
        if (avail < 2u) return fail("truncated header");
        const uint32_t da = g[0] >> 4, words = g[0] & 15u;
        len = (words ? words : 16u) * 2u;
        if (len > avail) return fail("group past the end");
        const bool ext = g[1] & 0x80u;
        const uint32_t oporg = (g[1] >> 4) & 7u;
        const bool w1p = g[1] & 4u, w0p = g[1] & 2u;
        if (g[1] & 1u) return fail("conditional execution");
        uint32_t alutype = 0u, rpt = 1u, hdr = 2u;
        end = false;
        if (ext) {
            hdr = 3u;
            alutype = (g[2] >> 5) & 3u;
            if (alutype == 3u) return control(g, len, end);
            end = g[2] & 0x80u;
            rpt = ((g[2] >> 1) & 3u) + 1u;
            if (g[2] & 1u) return fail("conditional execution");
        }
        if (alutype == 2u) return bitwise(g, hdr, len, w0p, w1p);
        if (alutype != 0u) return fail("ALU type");
        return main(g, hdr, da, len, oporg, rpt, w0p, w1p);
    }

    bool control(const uint8_t* g, uint32_t len, bool& end) {
        const uint32_t ctrlop = (g[2] >> 1) & 15u;
        const bool misc = g[2] & 0x80u;
        if (ctrlop == 7u) { // nop, end with miscctl
            end = misc;
            q_.trace.push_back(misc ? "end" : "nop");
            return true;
        }
        if (ctrlop == 5u) { // wdf: sampling results are written at once here
            q_.trace.push_back("wdf");
            return true;
        }
        if (ctrlop == 12u) return ditr(g + 3, len);
        return fail("control op " + std::to_string(ctrlop));
    }

    // Iterate count components at coefficient offset coff: A x + B y + C
    bool ditr(const uint8_t* b, uint32_t len) {
        if (len < 8u) return fail("short ditr");
        const uint32_t dest = b[0], coff = b[1] & 0xfcu, p = b[1] & 3u, mode = b[2] & 3u;
        uint32_t count = b[3] >> 4;
        if (!count) count = 16u;
        if (p != 0u || mode != 0u || (b[4] & 0x41u)) return fail("ditr mode");
        for (uint32_t c = 0; c < count; ++c)
            for (uint32_t l = 0; l < Quad::kLanes; ++l) {
                const uint32_t k = coff + 4u * c;
                if (k + 2u >= 256u || dest + c >= 256u) return fail("ditr range");
                q_.temp[dest + c][l] = u32(f32(q_.coeff[k]) * q_.x[l] + f32(q_.coeff[k + 1u]) * q_.y[l] + f32(q_.coeff[k + 2u]));
            }
        q_.trace.push_back("ditr");
        return true;
    }

    bool bitwise(const uint8_t* g, uint32_t hdr, uint32_t len, bool w0p, bool w1p) {
        // Only the 32-bit immediate move: phase 0, bitmask immediate, result to w0 (O_MOVI32)
        const uint8_t* b = g + hdr;
        if (((g[1] >> 4) & 7u) != 1u || !(b[0] & 0x10u) || !w0p || w1p) return fail("bitwise group");
        const uint32_t imm = b[1] | b[2] << 8 | b[3] << 16 | static_cast<uint32_t>(b[4]) << 24;
        uint32_t at = hdr + 5u;
        Op lo[3], up[3], w0, w1;
        int mux;
        uint32_t n = srcs(g + at, lo, mux, false);
        at += n;
        at += srcs(g + at, up, mux, true);
        if (!dsts(g + at, w0p, w1p, w0, w1)) return fail("bitwise destination");
        if (at > len) return fail("bitwise group length");
        for (uint32_t l = 0; l < Quad::kLanes; ++l)
            if (!wr(w0, l, imm)) return false;
        q_.trace.push_back("movi32");
        return true;
    }

    struct Phases {
        int p0 = -1, p1 = -1, pck = -1, tst = -1, mov = -1, be = -1; // byte offsets in the group
        uint32_t p0len = 0, srcs = 0;
    };

    bool main(const uint8_t* g, uint32_t hdr, uint32_t da, uint32_t len, uint32_t oporg, uint32_t rpt, bool w0p,
              bool w1p) {
        static constexpr uint8_t kHas[8] = {1, 4, 8, 3, 5, 7, 13, 15}; // p0 1, p1 2, p2 4, backend 8
        const uint32_t has = kHas[oporg];
        Phases ph;
        uint32_t at = hdr;
        if (has & 8u) {
            ph.be = static_cast<int>(at);
            const uint8_t* b = g + at;
            if ((b[0] >> 5) != 7u || (b[0] & 7u) != 4u) return fail("backend op");
            uint32_t n = 2u;
            if (b[1] & 0x10u) ++n;
            if (b[1] & 0x80u) n += (b[3] & 0x80u) ? 2u : 1u;
            at += n;
        }
        if (has & 4u) {
            while (at < da) {
                const uint32_t op = g[at] >> 5;
                const bool ext0 = g[at] & 0x10u;
                if (op == 6u) ph.mov = static_cast<int>(at), at += ext0 ? 2u : 1u;
                else if (op == 7u) ph.tst = static_cast<int>(at), at += ext0 ? 2u : 1u;
                else if (op == 4u && ext0 && (g[at] & 15u) == 12u) ph.pck = static_cast<int>(at), at += 2u;
                else return fail("phase 2 op");
            }
        }
        if (at != da) return fail("decode address mismatch");
        auto oplen = [&](uint32_t o, bool p0) -> uint32_t {
            const uint32_t op = g[o] >> 5;
            const bool ext0 = g[o] & 0x10u;
            if (op <= 3u) return 1u;
            if (op == 4u) return ext0 || (p0 && (g[o] & 15u) == 12u) ? 2u : 1u;
            if (p0 && (op == 6u || op == 7u)) return ext0 ? 2u : 1u;
            return 0u;
        };
        if (has & 2u) {
            ph.p1 = static_cast<int>(at);
            const uint32_t n = oplen(at, false);
            if (!n) return fail("phase 1 op");
            at += n;
        }
        if (has & 1u) {
            ph.p0 = static_cast<int>(at);
            ph.p0len = oplen(at, true);
            if (!ph.p0len) return fail("phase 0 op");
            at += ph.p0len;
        }
        Op lo[3], up[3], w0, w1;
        int mux = -1, umux;
        uint32_t n = srcs(g + at, lo, mux, false);
        at += n;
        n = srcs(g + at, up, umux, true);
        at += n;
        const uint8_t iss = g[at++];
        at += dsts(g + at, w0p, w1p, w0, w1);
        if (at > len) return fail("group longer than its header");
        // pck / unpck of four channels: one repeat each
        if (rpt != 1u) {
            const bool u8888_pck = ph.pck >= 0 && ph.p0 < 0 && (g[ph.pck + 1] & 31u) == 0u;
            const bool u8888_upck = ph.p0 >= 0 && ph.pck < 0 && (g[ph.p0] & 0xffu) == 0x9cu && (g[ph.p0 + 1] & 31u) == 0u;
            if (rpt != 4u || !(u8888_pck || u8888_upck)) return fail("repeat");
            return u8888_pck ? pack8888(g, ph, lo, w0, mux, iss) : unpack8888(g, ph, lo, w0);
        }
        for (uint32_t l = 0; l < Quad::kLanes; ++l)
            if (!lane(g, ph, lo, up, mux, iss, w0, w1, l)) return false;
        if (ph.be >= 0) return smp(g + ph.be, lo, up);
        return true;
    }

    float fmod_src(float v, bool neg, bool abs_, bool flr) {
        if (abs_) v = std::fabs(v);
        if (neg) v = -v;
        if (flr) v = std::floor(v);
        return v;
    }

    bool lane(const uint8_t* g, const Phases& ph, const Op (&lo)[3], const Op (&up)[3], int mux, uint8_t iss,
              const Op& w0, const Op& w1, uint32_t l) {
        uint32_t s[6]{};
        for (uint32_t k = 0; k < 3; ++k) {
            if (lo[k].set && !rd(lo[k], l, s[k])) return false;
            if (up[k].set && !rd(up[k], l, s[3u + k])) return false;
        }
        static constexpr int kMux[6] = {0, 3, 4, 5, 1, 2}; // is0: s0, s3, s4, s5, s1, s2
        uint32_t ft0 = 0, ft1 = 0, ft2 = 0, fte = mux >= 0 && mux < 6 ? s[kMux[mux]] : 0u;
        bool ftt = false;
        if (ph.p0 >= 0) {
            const uint8_t* b = g + ph.p0;
            const uint32_t op = b[0] >> 5;
            if (op == 0u || op == 2u) { // fadd / fmul: sat b4, s0neg b3, s0abs b2, s1abs b1, s0flr b0
                const float a = fmod_src(f32(s[0]), b[0] & 8u, b[0] & 4u, b[0] & 1u);
                const float c = fmod_src(f32(s[1]), false, b[0] & 2u, false);
                float r = op == 0u ? a + c : a * c;
                if (b[0] & 0x10u) r = std::fmin(std::fmax(r, 0.0f), 1.0f);
                ft0 = u32(r);
            } else if (op == 4u) {
                const uint32_t sop = b[0] & 15u;
                if (sop == 12u) { // unpck
                    const uint32_t fmt = b[1] & 31u;
                    if (fmt == 6u) ft0 = u32(static_cast<float>(s[0]));
                    else if (fmt == 7u) ft0 = u32(static_cast<float>(static_cast<int32_t>(s[0])));
                    else return fail("unpck format");
                } else {
                    const bool e = b[0] & 0x10u;
                    const float a = fmod_src(f32(s[0]), e && (b[1] & 2u), e && (b[1] & 1u), false);
                    switch (sop) {
                    case 0: ft0 = u32(1.0f / a); break;
                    case 1: ft0 = u32(1.0f / std::sqrt(a)); break;
                    case 2: ft0 = u32(std::log2(a)); break;
                    case 3: ft0 = u32(std::exp2(a)); break;
                    case 7: ft0 = e ? u32(a) : s[0]; break;
                    default: return fail("single op " + std::to_string(sop));
                    }
                }
            } else if (op == 6u) { // fmad: s0neg b3, s0abs b2, s2neg b1, sat b0; ext: s1abs, s1neg, s2flr, s2abs
                const bool e = b[0] & 0x10u;
                const float a = fmod_src(f32(s[0]), b[0] & 8u, b[0] & 4u, false);
                const float c = fmod_src(f32(s[1]), e && (b[1] & 4u), e && (b[1] & 8u), false);
                const float d = fmod_src(f32(s[2]), b[0] & 2u, e && (b[1] & 1u), e && (b[1] & 2u));
                float r = std::fma(a, c, d);
                if (b[0] & 1u) r = std::fmin(std::fmax(r, 0.0f), 1.0f);
                ft0 = u32(r);
            } else if (op == 7u) { // int32_64: s b3, s2neg b2, op b1:0
                if ((b[0] & 0x1fu) != 0x03u) return fail("integer op");
                const uint64_t r = uint64_t{s[0]} * s[1] + (uint64_t{fte} << 32 | s[2]);
                ft0 = static_cast<uint32_t>(r), fte = static_cast<uint32_t>(r >> 32);
            } else {
                return fail("phase 0 op");
            }
        }
        if (ph.p1 >= 0) {
            const uint8_t* b = g + ph.p1;
            const uint32_t op = b[0] >> 5;
            if (op == 4u && (b[0] & 15u) == 7u) ft1 = s[3];
            else if (op == 0u || op == 2u) {
                const float a = fmod_src(f32(s[3]), b[0] & 8u, b[0] & 4u, b[0] & 1u), c = fmod_src(f32(s[4]), false, b[0] & 2u, false);
                ft1 = u32(op == 0u ? a + c : a * c);
            } else {
                return fail("phase 1 op");
            }
        }
        const uint32_t is1 = iss & 1u, is2 = (iss >> 1) & 1u, is3 = (iss >> 2) & 3u, is4 = (iss >> 4) & 3u,
                       is5 = (iss >> 6) & 3u;
        auto ft = [&](uint32_t sel) { return sel == 0u ? ft0 : sel == 1u ? ft1 : sel == 2u ? ft2 : fte; };
        if (ph.tst >= 0) {
            const uint8_t* b = g + ph.tst;
            const uint32_t top = ((b[0] >> 1) & 7u) | ((b[0] & 0x10u) ? (b[1] & 1u) << 3 : 0u);
            const uint32_t type = (b[0] & 0x10u) ? b[1] >> 5 : 0u;
            if (type != 0u) return fail("test type");
            const float a = f32(is1 ? fte : ft0), c = f32(is2 ? fte : ft1);
            switch (top) {
            case 4: ftt = a == c; break;
            case 5: ftt = a > c; break;
            case 6: ftt = a >= c; break;
            case 7: ftt = a != c; break;
            case 8: ftt = a < c; break;
            case 9: ftt = a <= c; break;
            default: return fail("test op");
            }
        }
        if (ph.pck >= 0) {
            const uint8_t* b = g + ph.pck;
            const uint32_t fmt = b[1] & 31u;
            const bool rtz = b[1] & 0x40u, scale = b[1] & 0x20u;
            const float v = f32(ft(is3));
            if (scale || (b[1] & 0x80u)) return fail("pck mode");
            const double r = rtz ? std::trunc(static_cast<double>(v)) : std::nearbyint(static_cast<double>(v));
            if (fmt == 6u) ft2 = v != v ? 0u : r <= 0.0 ? 0u : r >= 4294967295.0 ? 0xffffffffu : static_cast<uint32_t>(r);
            else if (fmt == 7u)
                ft2 = v != v ? 0u : static_cast<uint32_t>(r <= -2147483648.0 ? INT32_MIN : r >= 2147483647.0 ? INT32_MAX : static_cast<int32_t>(r));
            else if (fmt == 15u) ft2 = u32(v);
            else return fail("pck format");
        }
        uint32_t v0 = ft(is4), v1 = ft(is5);
        if (ph.mov >= 0) {
            const uint8_t* b = g + ph.mov;
            const bool e = b[0] & 0x10u;
            const uint32_t movw0 = b[0] & 3u, movw1 = (b[0] >> 2) & 3u;
            const bool aw = e && (b[1] & 2u);
            if (e && ((b[1] >> 2) & 15u) != 15u) return fail("masked move");
            if (aw || ftt) v0 = ft(movw0);
            if (!aw && ftt) v1 = ft(movw1);
        }
        if (w0.set && !wr(w0, l, v0)) return false;
        if (w1.set && !wr(w1, l, v1)) return false;
        return true;
    }

    bool pack8888(const uint8_t* g, const Phases& ph, const Op (&lo)[3], const Op& w0, int mux, uint8_t iss) {
        if (mux != 0 || ((iss >> 2) & 3u) != 3u || ((iss >> 4) & 3u) != 2u || !(g[ph.pck + 1] & 0x20u))
            return fail("pck.u8888 routing");
        for (uint32_t l = 0; l < Quad::kLanes; ++l) {
            uint32_t r = 0;
            for (uint32_t c = 0; c < 4u; ++c) {
                uint32_t v;
                Op s = lo[0];
                s.num += c;
                if (!rd(s, l, v)) return false;
                const float f = std::fmin(std::fmax(f32(v), 0.0f), 1.0f);
                r |= static_cast<uint32_t>(std::nearbyint(f * 255.0f)) << (8u * c);
            }
            if (!wr(w0, l, r)) return false;
        }
        return true;
    }

    bool unpack8888(const uint8_t* g, const Phases& ph, const Op (&lo)[3], const Op& w0) {
        if (!(g[ph.p0 + 1] & 0x20u)) return fail("upck.u8888 mode");
        for (uint32_t l = 0; l < Quad::kLanes; ++l) {
            uint32_t v;
            if (!rd(lo[0], l, v)) return false;
            for (uint32_t c = 0; c < 4u; ++c) {
                Op d = w0;
                d.num += c;
                if (!wr(d, l, u32(static_cast<float>((v >> (8u * c)) & 255u) / 255.0f))) return false;
            }
        }
        return true;
    }

    // ---- TPU ----
    struct Image {
        uint32_t type, fmt, w, h, depth, levels, base, swz[4];
        bool mips, alpha_msb;
        uint64_t addr;
        uint32_t stride; // STRIDE: texels per row
    };
    struct Sampler {
        float bias, minlod, maxlod;
        uint32_t mag, min, wrap[3];
        bool mip_linear, unnorm;
    };

    bool decode(const uint32_t (&iw)[4], const uint32_t (&sw)[4], Image& im, Sampler& sp) {
        const uint64_t w0 = iw[0] | uint64_t{iw[1]} << 32, w1 = iw[2] | uint64_t{iw[3]} << 32;
        im.type = w0 & 7u, im.fmt = (w0 >> 27) & 0x7fu;
        im.w = ((w0 >> 34) & 0x3fffu) + 1u, im.h = ((w0 >> 48) & 0x3fffu) + 1u;
        im.swz[3] = (w0 >> 5) & 7u, im.swz[2] = (w0 >> 8) & 7u, im.swz[1] = (w0 >> 11) & 7u, im.swz[0] = (w0 >> 14) & 7u;
        if ((w0 >> 62) || ((w0 >> 3) & 3u) || ((w0 >> 17) & 0x3ffu)) return fail("image samples, gamma or minlod");
        im.addr = ((w1 >> 16) & ((uint64_t{1} << 38) - 1u)) << 2;
        im.mips = (w1 >> 15) & 1u;
        im.alpha_msb = (w1 >> 59) & 1u;
        if (im.type == 4u) {
            im.stride = static_cast<uint32_t>(w1 & 0x7fffu) + 1u, im.levels = static_cast<uint32_t>(w1 >> 60), im.base = 0u;
            im.depth = 1u;
        } else {
            im.levels = w1 & 15u, im.depth = ((w1 >> 4) & 0x7ffu) + 1u, im.base = static_cast<uint32_t>(w1 >> 60);
            im.stride = 0u;
        }
        const uint64_t s0 = sw[0] | uint64_t{sw[1]} << 32;
        sp.bias = (static_cast<float>(s0 & 0x1fffu) - 4095.0f) / 256.0f;
        sp.minlod = static_cast<float>((s0 >> 13) & 0x3ffu) / 64.0f;
        sp.maxlod = static_cast<float>((s0 >> 23) & 0x3ffu) / 64.0f;
        sp.mag = (s0 >> 36) & 3u, sp.min = (s0 >> 38) & 3u, sp.mip_linear = (s0 >> 40) & 1u;
        sp.wrap[0] = (s0 >> 41) & 7u, sp.wrap[1] = (s0 >> 44) & 7u, sp.wrap[2] = (s0 >> 56) & 7u;
        sp.unnorm = (s0 >> 49) & 1u;
        if ((s0 >> 33) & 7u) return fail("anisotropic filtering");
        if ((s0 >> 59) & 7u) return fail("compare");
        if (sw[2] || sw[3]) return fail("sampler word 1");
        return true;
    }

    static uint32_t bpp_of(uint32_t fmt) { return fmt == 12u ? 4u : fmt == 18u ? 4u : fmt == 61u ? 16u : 0u; }

    // Level extents of the layout the TPU walks: power of two level 0, minified
    static uint32_t ext(uint32_t v, uint32_t l, bool twiddled) {
        const uint32_t e = (twiddled ? pow2_ceil(v) : v) >> l;
        return e ? e : 1u;
    }

    static uint32_t morton2(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
        uint32_t r = 0, sh = 0;
        for (uint32_t b = 0; (w >> b) > 1u || (h >> b) > 1u; ++b) {
            if ((h >> b) > 1u) r |= ((y >> b) & 1u) << sh++;
            if ((w >> b) > 1u) r |= ((x >> b) & 1u) << sh++;
        }
        return r;
    }

    bool texel(const Image& im, uint64_t base, uint32_t level, int32_t x, int32_t y, float out[4]) {
        const bool tw = im.type != 4u;
        const uint32_t bpp = bpp_of(im.fmt);
        // Levels follow each other: twiddled at power of two extents, STRIDE as a tight chain behind level 0
        uint64_t off = 0;
        for (uint32_t l = 0; l < level; ++l)
            off += uint64_t{l ? ext(im.w, l, tw) : tw ? ext(im.w, 0, tw) : im.stride} * (im.type == 0u ? 1u : ext(im.h, l, tw)) * bpp;
        const uint32_t lw = ext(im.w, level, tw), lh = im.type == 0u ? 1u : ext(im.h, level, tw);
        if (tw) off += uint64_t{morton2(static_cast<uint32_t>(x), static_cast<uint32_t>(y), lw, lh)} * bpp;
        else off += (uint64_t{static_cast<uint32_t>(y)} * (level ? lw : im.stride) + static_cast<uint32_t>(x)) * bpp;
        uint8_t px[16];
        if (!m_.read(base + off, px, bpp)) return fail("texel outside memory");
        float ch[6] = {0, 0, 0, 0, 1.0f, 0.0f};
        if (im.fmt == 12u) {
            for (uint32_t c = 0; c < 4u; ++c) ch[c] = px[c] / 255.0f;
        } else if (im.fmt == 18u) {
            float v;
            std::memcpy(&v, px, 4);
            ch[0] = v;
        } else if (im.fmt == 61u) {
            std::memcpy(ch, px, 16);
        } else {
            return fail("texture format");
        }
        for (uint32_t c = 0; c < 4u; ++c) out[c] = im.swz[c] <= 5u ? ch[im.swz[c]] : 0.0f;
        return true;
    }

    static int32_t wrap(int32_t i, int32_t n, uint32_t mode) {
        switch (mode) {
        case 0: return ((i % n) + n) % n; // repeat
        case 1: {                         // flip
            const int32_t p = ((i % (2 * n)) + 2 * n) % (2 * n);
            return p < n ? p : 2 * n - 1 - p;
        }
        default: return i < 0 ? 0 : i >= n ? n - 1 : i; // clamp to edge
        }
    }

    bool filter(const Image& im, const Sampler& sp, uint64_t base, uint32_t level, const float c[2], bool linear,
                bool nn, float out[4]) {
        const bool tw = im.type != 4u;
        const int32_t lw = static_cast<int32_t>(ext(im.w, level, false)), lh = im.type == 0u ? 1 : static_cast<int32_t>(ext(im.h, level, false));
        (void)tw;
        const float u = nn ? c[0] : c[0] * static_cast<float>(lw), v = im.type == 0u ? 0.5f : nn ? c[1] : c[1] * static_cast<float>(lh);
        if (!linear) {
            const int32_t x = wrap(static_cast<int32_t>(std::floor(u)), lw, sp.wrap[0]);
            const int32_t y = im.type == 0u ? 0 : wrap(static_cast<int32_t>(std::floor(v)), lh, sp.wrap[1]);
            return texel(im, base, level, x, y, out);
        }
        const float uu = u - 0.5f, vv = v - 0.5f;
        const int32_t x0 = static_cast<int32_t>(std::floor(uu)), y0 = static_cast<int32_t>(std::floor(vv));
        const float a = uu - static_cast<float>(x0), b = vv - static_cast<float>(y0);
        float t[4][4];
        const int32_t xs[2] = {wrap(x0, lw, sp.wrap[0]), wrap(x0 + 1, lw, sp.wrap[0])};
        const int32_t ys[2] = {im.type == 0u ? 0 : wrap(y0, lh, sp.wrap[1]), im.type == 0u ? 0 : wrap(y0 + 1, lh, sp.wrap[1])};
        for (uint32_t k = 0; k < 4u; ++k)
            if (!texel(im, base, level, xs[k & 1u], ys[k >> 1], t[k])) return false;
        const float wb = im.type == 0u ? 0.0f : b;
        for (uint32_t c2 = 0; c2 < 4u; ++c2)
            out[c2] = (t[0][c2] * (1 - a) + t[1][c2] * a) * (1 - wb) + (t[2][c2] * (1 - a) + t[3][c2] * a) * wb;
        return true;
    }

    // smp: s0 image state, s1 data words, s2 sampler state, s4 destination (Mesa pco_nir_tex.c:230-350)
    bool smp(const uint8_t* b, const Op (&lo)[3], const Op (&up)[3]) {
        const bool fcnorm = b[0] & 0x10u;
        const uint32_t dmn = (b[1] >> 5) & 3u, chans = ((b[1] >> 2) & 3u) + 1u, lodm = b[1] & 3u;
        const bool exta = b[1] & 0x10u, extb = b[1] & 0x80u;
        const bool pplod = exta && (b[2] & 0x80u), proj = exta && (b[2] & 0x40u), nn = exta && (b[2] & 8u);
        const bool sno = exta && (b[2] & 4u), soo = exta && (b[2] & 2u), tao = exta && (b[2] & 1u);
        const bool extc = extb && (b[3] & 0x80u);
        const bool integer = extc && (b[4] & 2u), array = extc && (b[4] & 1u);
        if (b[0] & 8u) return fail("smp DRC 1");
        if (!fcnorm || proj || sno || soo || integer || array || (exta && (b[2] & 0x30u)) || (extb && (b[3] & 0x1fu)))
            return fail("smp mode");
        if (dmn < 1u || dmn > 2u) return fail("smp dimension");
        if (!lo[0].set || !lo[1].set || !lo[2].set || !up[1].set) return fail("smp operands");
        ++q_.smp_count;
        uint32_t iw[4], sw[4];
        for (uint32_t k = 0; k < 4u; ++k) {
            Op a = lo[0], s = lo[2];
            a.num += k, s.num += k;
            if (!rd(a, 0, iw[k]) || !rd(s, 0, sw[k])) return false;
        }
        Image im;
        Sampler sp;
        if (!decode(iw, sw, im, sp)) return false;
        if ((im.type == 0u) != (dmn == 1u) || (im.type > 1u && im.type != 4u)) return fail("image type for the dimension");
        if (!bpp_of(im.fmt)) return fail("texture format");
        // Data words per lane
        float coord[Quad::kLanes][2]{}, lodw[Quad::kLanes]{}, grad[Quad::kLanes][4]{};
        uint64_t addr[Quad::kLanes];
        for (uint32_t l = 0; l < Quad::kLanes; ++l) {
            uint32_t k = 0, v;
            auto next = [&](uint32_t& out) {
                Op d = lo[1];
                d.num += k++;
                return rd(d, l, out);
            };
            for (uint32_t c = 0; c < dmn; ++c) {
                if (!next(v)) return false;
                coord[l][c] = f32(v);
            }
            if (lodm == 3u) {
                for (uint32_t c = 0; c < 2u * dmn; ++c) {
                    if (!next(v)) return false;
                    grad[l][c] = f32(v);
                }
            } else if (pplod) {
                if (!next(v)) return false;
                lodw[l] = f32(v);
            }
            if (lodm != 3u && (lodm == 1u || lodm == 2u) != pplod) return fail("LOD mode without its word");
            addr[l] = im.addr;
            if (tao) {
                uint32_t a0, a1;
                if (!next(a0) || !next(a1)) return false;
                addr[l] = a0 | uint64_t{a1} << 32;
                if (!pplod && lodm != 3u) return fail("address override needs a LOD word");
            }
        }
        const bool unnorm = nn || sp.unnorm;
        // LOD in texels of the base level (Vulkan image views with a base level)
        const float sw_ = unnorm ? 1.0f : static_cast<float>(ext(im.w, im.base, false));
        const float sh_ = unnorm ? 1.0f : static_cast<float>(ext(im.h, im.base, false));
        // Implicit LOD from the quad (coarse: lanes 1 - 0 and 2 - 0)
        auto rho = [&](const float dx[2], const float dy[2]) {
            const float px = dx[0] * dx[0] + (dmn > 1u ? dx[1] * dx[1] : 0.0f), py = dy[0] * dy[0] + (dmn > 1u ? dy[1] * dy[1] : 0.0f);
            const float r2 = std::fmax(px, py);
            return r2 > 0.0f ? 0.5f * std::log2(r2) : -128.0f;
        };
        float dqx[2] = {(coord[1][0] - coord[0][0]) * sw_, (coord[1][1] - coord[0][1]) * sh_};
        float dqy[2] = {(coord[2][0] - coord[0][0]) * sw_, (coord[2][1] - coord[0][1]) * sh_};
        const float implicit = rho(dqx, dqy);
        const uint32_t nlev = im.mips ? (im.levels ? im.levels : 1u) : 1u;
        for (uint32_t l = 0; l < Quad::kLanes; ++l) {
            float lambda = implicit;
            if (lodm == 2u) lambda = lodw[l];
            else if (lodm == 3u) {
                const float dx[2] = {grad[l][0] * sw_, dmn > 1u ? grad[l][2] * sh_ : 0.0f};
                const float dy[2] = {grad[l][1] * sw_, dmn > 1u ? grad[l][3] * sh_ : 0.0f};
                lambda = rho(dx, dy);
            } else if (lodm == 1u) {
                lambda += lodw[l];
            }
            lambda += sp.bias;
            lambda = std::fmin(std::fmax(lambda, sp.minlod), sp.maxlod);
            const bool mag = lambda <= 0.0f;
            const bool linear = (mag ? sp.mag : sp.min) == 1u;
            float res[4];
            const float top = static_cast<float>(nlev - 1u);
            if (nlev == 1u || mag) {
                if (!filter(im, sp, addr[l], im.base, coord[l], linear, unnorm, res)) return false;
            } else if (!sp.mip_linear) {
                const uint32_t lv = static_cast<uint32_t>(std::fmin(std::floor(lambda + 0.5f), top));
                if (!filter(im, sp, addr[l], im.base + lv, coord[l], linear, unnorm, res)) return false;
            } else {
                const float fl = std::fmin(lambda, top);
                const uint32_t d0 = static_cast<uint32_t>(std::floor(fl)), d1 = d0 + 1u <= nlev - 1u ? d0 + 1u : d0;
                const float fr = fl - static_cast<float>(d0);
                float r1[4];
                if (!filter(im, sp, addr[l], im.base + d0, coord[l], linear, unnorm, res) ||
                    !filter(im, sp, addr[l], im.base + d1, coord[l], linear, unnorm, r1))
                    return false;
                for (uint32_t c = 0; c < 4u; ++c) res[c] = res[c] * (1.0f - fr) + r1[c] * fr;
            }
            for (uint32_t c = 0; c < chans; ++c) {
                Op d = up[1];
                d.num += c;
                if (!wr(d, l, u32(res[c]))) return false;
            }
        }
        q_.trace.push_back("smp");
        return true;
    }
};

} // namespace rogue_model
