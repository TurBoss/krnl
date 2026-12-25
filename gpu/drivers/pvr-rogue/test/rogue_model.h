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

// IEEE half: float to half rounded to nearest even (overflow to infinity), half to float exactly
inline uint16_t half_of(float f) {
    const double a = std::fabs(static_cast<double>(f));
    const uint16_t sgn = std::signbit(f) ? 0x8000u : 0u;
    if (f != f) return 0x7e00u;
    if (a >= 65520.0) return sgn | 0x7c00u;
    int e;
    std::frexp(a, &e); // a = m 2^e, m in [0.5, 1)
    const int ex = e - 1 < -14 ? -14 : e - 1;
    const double q = std::nearbyint(std::ldexp(a, 10 - ex)); // mantissa with the implicit bit, ties to even
    if (q == 0.0) return sgn;
    const uint32_t qi = static_cast<uint32_t>(q);
    if (qi >= 2048u) return static_cast<uint16_t>(sgn | ((ex + 16) << 10)); // rounded up into the next binade
    return static_cast<uint16_t>(sgn | (qi >= 1024u ? ((ex + 15) << 10) | (qi - 1024u) : qi));
}
inline float half_value(uint32_t h) {
    const uint32_t e = (h >> 10) & 31u, m = h & 1023u;
    const double v = e == 31u ? (m ? NAN : INFINITY) : e ? std::ldexp(1024.0 + m, int(e) - 25) : std::ldexp(double(m), -24);
    return static_cast<float>(h & 0x8000u ? -v : v);
}

// IEC 61966-2-1 transfer functions (GL 4.6 equations 8.17 and 17.1) in long double: decode to the nearest float, encode
// of a linear value to 8 bits rounded to nearest
inline float srgb_to_linear(uint32_t v8) {
    const long double c = v8 / 255.0L;
    return static_cast<float>(c <= 0.04045L ? c / 12.92L : std::pow((c + 0.055L) / 1.055L, 2.4L));
}
inline uint32_t linear_to_srgb8(float l) {
    const long double c = l > 0.0f ? (l < 1.0f ? l : 1.0f) : 0.0f;
    const long double s = c < 0.0031308L ? c * 12.92L : 1.055L * std::pow(c, 1.0L / 2.4L) - 0.055L;
    return static_cast<uint32_t>(std::floor(s * 255.0L + 0.5L));
}

// GPU memory: one host range at a GPU address; rw, when set, is the writable view for stores and atomics
struct Memory {
    uint64_t gva = 0;
    const uint8_t* host = nullptr;
    uint64_t size = 0;
    uint8_t* rw = nullptr;
    bool read(uint64_t a, void* out, uint32_t n) const {
        if (a < gva || a + n > gva + size) return false;
        std::memcpy(out, host + (a - gva), n);
        return true;
    }
    bool write(uint64_t a, const void* in, uint32_t n) const {
        if (!rw || a < gva || a + n > gva + size) return false;
        std::memcpy(rw + (a - gva), in, n);
        return true;
    }
};

// A 2x2 quad, lane = x + 2 y, with the instance execution flags and predicate
struct Quad {
    static constexpr uint32_t kLanes = 4;
    uint32_t temp[256][kLanes]{};
    uint32_t vtxin[2048][kLanes]{}; // operand indices are 11 bits
    uint32_t shared[2048]{};
    uint32_t coeff[256]{};    // iterator coefficients A, B, C per component, 4 apart
    uint32_t pixout[4][kLanes]{};
    float x[kLanes]{}, y[kLanes]{}; // sample positions the iterators evaluate at
    float wrcp[kLanes]{};           // 1 / W stored by a perspective iteration
    bool wstored = false;
    bool pe[kLanes] = {true, true, true, true};
    bool p0[kLanes]{};
    bool fed[kLanes]{}; // executed a visibility test: with feedback set the others are discarded
    bool feedback = false;
    uint32_t smp_count = 0, groups = 0;
    std::vector<std::string> trace;
};

class Usc {
public:
    Usc(Quad& q, const Memory& m) : q_(q), m_(m) {}
    std::string error;

    bool run(const uint8_t* code, uint32_t bytes) {
        uint32_t at = 0;
        for (uint32_t n = 0; n < (1u << 20); ++n) {
            if (at >= bytes) return fail("ran past the end of the program");
            uint32_t len = 0;
            int64_t jump = 0;
            bool end = false;
            if (!group(code + at, bytes - at, len, end, jump)) {
                char b[48];
                std::snprintf(b, sizeof b, " (group at byte %u)", at);
                error += b;
                return false;
            }
            ++q_.groups;
            if (end) return true;
            if (jump) {
                if (jump + at < 0 || jump + at >= bytes) return fail("branch out of the program");
                at = static_cast<uint32_t>(at + jump);
            } else {
                at += len;
            }
        }
        return fail("no end");
    }

    // Background load-op: the texel at x, y of the target image (STRIDE image words), as the TPU decodes it
    bool load_texel(const uint32_t (&iw)[4], int32_t x, int32_t y, float out[4]) {
        const uint32_t sw[4]{};
        Image im;
        Sampler sp;
        if (!decode(iw, sw, im, sp)) return false;
        if (im.type != 4u || !bpp_of(im.fmt) || !alpha_layout_ok(im)) return fail("load-op image");
        if (x < 0 || y < 0 || uint32_t(x) >= im.w || uint32_t(y) >= im.h) return fail("load-op texel outside the image");
        return texel(im, im.addr, 0u, x, y, out);
    }

private:
    struct Op {
        uint32_t bank = 0, num = 0;
        bool set = false;
    };
    Quad& q_;
    const Memory& m_;
    bool run_[Quad::kLanes] = {true, true, true, true}; // instances the current group executes for
    bool olchk_ = false;                                // header olchk of the current group

    bool fail(const std::string& why) {
        error = why;
        return false;
    }

    // Execution condition (pco_isa.py F_CC): pe, pe and p0, always, pe and not p0
    void exec(uint32_t cc) {
        for (uint32_t l = 0; l < Quad::kLanes; ++l)
            run_[l] = cc == 2u || (q_.pe[l] && (cc == 0u || (cc == 1u) == q_.p0[l]));
    }

    // Constant registers 0..31 integers, 64 1.0, 141 -0.0, 143 all ones (Mesa pco_const_imms.c)
    static bool konst(uint32_t n, uint32_t& v) {
        if (n < 32u) return v = n, true;
        if (n == 64u) return v = 0x3f800000u, true;
        if (n == 141u) return v = 0x80000000u, true;
        if (n == 143u) return v = 0xffffffffu, true;
        return false;
    }

    // Register read / write: banks special (constants, pixel output), temp, vertex input, coefficient, shared
    bool rd(const Op& r, uint32_t lane, uint32_t& v) {
        switch (r.bank) {
        case 0:
            if (konst(r.num, v)) return true;
            if (r.num >= 32u && r.num < 36u) return olchk_ ? (v = q_.pixout[r.num - 32u][lane], true) : fail("output register read without olchk");
            // x_p, y_p (Mesa pco_isa.py:68-71): FragCoord.xy of single sampled draws (pco_trans_nir.c:538), the pixel centre
            if (r.num == 97u || r.num == 100u) return v = u32((r.num == 97u ? q_.x[lane] : q_.y[lane]) + 0.5f), true;
            return fail("read of special register " + std::to_string(r.num));
        case 1:
            if (r.num >= 256u) return fail("temp out of range");
            return v = q_.temp[r.num][lane], true;
        case 2:
            if (r.num >= 2048u) return fail("vertex input out of range");
            return v = q_.vtxin[r.num][lane], true;
        case 3:
            if (r.num >= 256u) return fail("coefficient out of range");
            return v = q_.coeff[r.num], true;
        case 4:
            if (r.num >= 2048u) return fail("shared out of range");
            return v = q_.shared[r.num], true;
        default: return fail("read of bank " + std::to_string(r.bank));
        }
    }
    bool wr(const Op& r, uint32_t lane, uint32_t v) {
        if (!run_[lane]) return true;
        if (r.bank == 1u && r.num < 256u) return q_.temp[r.num][lane] = v, true;
        // every access of an output register carries olchk (Mesa pco_legalize.c ref_needs_olchk)
        if (r.bank == 0u && r.num >= 32u && r.num < 36u)
            return olchk_ ? (q_.pixout[r.num - 32u][lane] = v, true) : fail("output register write without olchk");
        return fail("write to bank " + std::to_string(r.bank) + " register " + std::to_string(r.num));
    }

    static uint32_t bits(const uint8_t* b, uint32_t byte, uint32_t hi, uint32_t lo) {
        return (b[byte] >> lo) & ((1u << (hi - lo + 1u)) - 1u);
    }

    // Lower or upper sources (I_SRC); returns the byte count, 0 if malformed
    uint32_t srcs(const uint8_t* b, Op (&s)[3], int& mux, bool upper) {
        const uint32_t n = srcs_(b, s, mux, upper);
        // s1 / s4 reach neither coefficients, shared registers nor pixel outputs (Mesa pco_internal.h ref_src_map_valid)
        if (n && s[1].set && (s[1].bank >= 3u || (s[1].bank == 0u && s[1].num >= 32u && s[1].num < 36u))) {
            fail("bank of s1 / s4");
            return 0u;
        }
        return n;
    }
    uint32_t srcs_(const uint8_t* b, Op (&s)[3], int& mux, bool upper) {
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
        if (!upper) {
            s[2].bank |= bits(b, 4, 7, 7) << 2;
            mux = mux2 | static_cast<int>(bits(b, 4, 4, 4)) << 2;
        }
        s[2].num |= bits(b, 4, 6, 5) << 6;
        if (!bits(b, 4, 2, 2)) return 5u;
        s[0].num |= bits(b, 5, 2, 0) << 8;
        if (!upper) s[2].num |= bits(b, 5, 5, 3) << 8;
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
        w0.bank |= bits(b, 2, 2, 1) << 1;
        w0.num = (w0.num & 0x7fu) | bits(b, 2, 0, 0) << 7;
        w1.bank |= bits(b, 2, 6, 5) << 1;
        w1.num |= bits(b, 2, 4, 3) << 6;
        if (!bits(b, 2, 7, 7)) return 3u;
        w0.num |= bits(b, 3, 2, 0) << 8;
        w1.num |= bits(b, 3, 5, 3) << 8;
        return 4u;
    }

    bool group(const uint8_t* g, uint32_t avail, uint32_t& len, bool& end, int64_t& jump) {
        if (avail < 2u) return fail("truncated header");
        const uint32_t da = g[0] >> 4, words = g[0] & 15u;
        len = (words ? words : 16u) * 2u;
        if (len > avail) return fail("group past the end");
        const bool ext = g[1] & 0x80u;
        const uint32_t oporg = (g[1] >> 4) & 7u;
        const bool olchk = g[1] & 8u, w1p = g[1] & 4u, w0p = g[1] & 2u;
        uint32_t alutype = 0u, rpt = 1u, hdr = 2u, cc = g[1] & 1u;
        end = false;
        olchk_ = olchk;
        if (ext) {
            hdr = 3u;
            alutype = (g[2] >> 5) & 3u;
            cc |= (g[2] & 1u) << 1;
            exec(cc);
            if (alutype == 3u) return control(g, da, len, w0p, w1p, oporg, end, jump);
            end = g[2] & 0x80u;
            rpt = ((g[2] >> 1) & 3u) + 1u;
            if (g[2] & 8u) return fail("atomic group");
        }
        exec(cc);
        if (alutype == 2u) return bitwise(g, hdr, da, len, oporg, w0p, w1p);
        if (alutype != 0u) return fail("ALU type");
        return main(g, hdr, da, len, oporg, rpt, w0p, w1p);
    }

    // Lower and upper sources, destinations of a control group with decode assist (Mesa groups set both halves)
    bool ctrl_operands(const uint8_t* g, uint32_t at, uint32_t da, uint32_t len, bool w0p, bool w1p, Op (&lo)[3],
                       Op (&up)[3], Op& w0, Op& w1) {
        lo[0] = lo[1] = lo[2] = up[0] = up[1] = up[2] = Op{};
        if (!da) return !w0p && !w1p ? true : fail("control destination without decode assist");
        if (at != da) return fail("control decode assist");
        int mux;
        uint32_t n = srcs(g + at, lo, mux, false);
        if (!n || mux > 0) return fail("control sources");
        at += n;
        if (!(n = srcs(g + at, up, mux, true))) return false;
        at += n;
        at += dsts(g + at, w0p, w1p, w0, w1);
        return at <= len ? true : fail("control group length");
    }

    bool control(const uint8_t* g, uint32_t da, uint32_t len, bool w0p, bool w1p, uint32_t opcnt, bool& end,
                 int64_t& jump) {
        const uint32_t ctrlop = (g[2] >> 1) & 15u;
        const bool misc = g[2] & 0x80u;
        const uint8_t* b = g + 3;
        Op lo[3], up[3], w0, w1;
        if (opcnt) return fail("control op count");
        switch (ctrlop) {
        case 0: { // branch: link b4, bpred b3:2, abs b1; offset bits 31:1 in bytes 1..4
            if (b[0] & 0xe3u || b[1] & 1u || misc || da || w0p || w1p) return fail("branch form");
            const uint32_t bp = (b[0] >> 2) & 3u;
            const int32_t off = static_cast<int32_t>(uint32_t{b[1]} | uint32_t{b[2]} << 8 | uint32_t{b[3]} << 16 |
                                                     uint32_t{b[4]} << 24);
            bool any = false;
            for (uint32_t l = 0; l < Quad::kLanes; ++l) any |= run_[l];
            // exec_cond: an instance passes its condition; allinst: none does (Mesa pco_cf.c usage)
            if (bp > 1u) return fail("branch predicate");
            if (!off) return fail("branch to itself");
            if (bp == 0u ? any : !any) jump = off;
            if (len < 8u) return fail("short branch");
            q_.trace.push_back(jump ? "br taken" : "br");
            return true;
        }
        case 3: return cnd(g, b[0], da, len, w0p, w1p);
        case 5: // wdf: memory results are written at once here
            if (da || w0p || w1p) return fail("wdf form");
            q_.trace.push_back("wdf");
            return true;
        case 7: // nop, end with miscctl
            if (da || w0p || w1p || b[0]) return fail("nop form");
            end = misc;
            q_.trace.push_back(misc ? "end" : "nop");
            return true;
        case 12:
            if (da || w0p || w1p) return fail("ditr form");
            return ditr(b, len);
        default: return fail("control op " + std::to_string(ctrlop));
        }
        (void)lo, (void)up, (void)w0, (void)w1;
    }

    // Conditional mask update (docs.imgtec.com PowerVR ISR CNDST, CNDEF, CNDSM, CNDLT, CNDEND)
    bool cnd(const uint8_t* g, uint8_t ins, uint32_t da, uint32_t len, bool w0p, bool w1p) {
        Op lo[3], up[3], w0, w1;
        if ((g[2] & 0x80u) || !w0p || w1p || !ctrl_operands(g, 4u, da, len, w0p, w1p, lo, up, w0, w1)) return fail("cnd form");
        const uint32_t adjust = (ins >> 5) & 3u, pcnd = (ins >> 3) & 3u, op = ins & 7u;
        // An s1 slot the source format carries along holds 0
        if ((ins & 0x80u) || op > 4u || (op == 2u) != lo[2].set || (lo[1].set && (lo[1].bank || lo[1].num)))
            return fail("cnd operands: op " + std::to_string(op) + " s1 " + std::to_string(lo[1].set) + " s2 " + std::to_string(lo[2].set));
        bool any = false;
        auto cond = [&](uint32_t l) { return pcnd == 0u || (pcnd == 1u && q_.p0[l]) || (pcnd == 3u && !q_.p0[l]); };
        for (uint32_t l = 0; l < Quad::kLanes; ++l) any |= cond(l) && q_.pe[l];
        for (uint32_t l = 0; l < Quad::kLanes; ++l) {
            if (!run_[l]) continue;
            uint32_t s0, s2 = 0, w;
            bool pe;
            if (!rd(lo[0], l, s0) || (lo[2].set && !rd(lo[2], l, s2))) return false;
            auto end_ = [&]() {
                if (s0 > adjust) w = s0 - adjust, pe = false;
                else w = 0u, pe = true;
            };
            switch (op) {
            case 0: // st
                if (cond(l) && s0 == 0u) w = 0u, pe = true;
                else w = s0 + adjust, pe = false;
                break;
            case 1: // ef
                if (s0 == 0u) w = adjust, pe = adjust == 0u;
                else if (cond(l) && s0 == 1u) w = 0u, pe = true;
                else w = s0, pe = false;
                break;
            case 2: // sm
                if (cond(l) && s0 == 0u) w = s2, pe = s2 == 0u;
                else w = s0, pe = s0 == 0u;
                break;
            case 3: // lt: the test fails for an instance that runs when the condition does not hold
                if (!any) {
                    q_.p0[l] = false;
                    end_();
                } else if (!cond(l) && s0 == 0u) {
                    q_.p0[l] = true, w = adjust, pe = false;
                } else {
                    q_.p0[l] = true, w = s0, pe = s0 == 0u;
                }
                break;
            default: end_(); break;
            }
            if (!wr(w0, l, w)) return false;
            q_.pe[l] = pe;
        }
        static const char* const kName[] = {"cndst", "cndef", "cndsm", "cndlt", "cndend"};
        std::string t = kName[op];
        t += '.';
        for (uint32_t l = 0; l < Quad::kLanes; ++l) t += q_.pe[l] ? '1' : '0';
        q_.trace.push_back(t);
        return true;
    }

    // Iterate count components at coefficient offset coff: A x + B y + C. Perspective control (pco_isa.py persp_ctl):
    // iter_mul divides by the W coefficients at woff iterated alike, iter_mul_store also keeps 1 / W, mul_stored uses
    // the kept value (the model's reading: the test gives planes of value / w and 1 / w)
    bool ditr(const uint8_t* b, uint32_t len) {
        if (len < 8u) return fail("short ditr");
        const uint32_t dest = b[0], coff = b[1] & 0xfcu, p = b[1] & 3u, woff = b[2] & 0xfcu, mode = b[2] & 3u;
        uint32_t count = b[3] >> 4;
        if (!count) count = 16u;
        if (mode != 0u || (b[4] & 0x41u)) return fail("ditr mode");
        if (p == 3u && !q_.wstored) return fail("ditr mul_stored without a stored W");
        auto iter = [&](uint32_t k, uint32_t l) {
            return f32(u32(f32(q_.coeff[k]) * q_.x[l] + f32(q_.coeff[k + 1u]) * q_.y[l] + f32(q_.coeff[k + 2u])));
        };
        float rcp[Quad::kLanes];
        for (uint32_t l = 0; l < Quad::kLanes; ++l) rcp[l] = q_.wrcp[l];
        if (p == 1u || p == 2u) {
            if (woff + 2u >= 256u) return fail("ditr range");
            for (uint32_t l = 0; l < Quad::kLanes; ++l) rcp[l] = 1.0f / iter(woff, l);
            if (p == 2u) q_.wstored = true, std::memcpy(q_.wrcp, rcp, sizeof rcp);
        }
        for (uint32_t c = 0; c < count; ++c)
            for (uint32_t l = 0; l < Quad::kLanes; ++l) {
                const uint32_t k = coff + 4u * c;
                if (k + 2u >= 256u || dest + c >= 256u) return fail("ditr range");
                const float v = iter(k, l);
                if (!wr(Op{1u, dest + c, true}, l, u32(p ? v * rcp[l] : v))) return false;
            }
        q_.trace.push_back("ditr");
        return true;
    }

    // Bitwise group (pco_isa.py:2655-2858): phase 0 bitmask / shift 1 / count, phase 1 logical, phase 2 shift 2 and
    // test; phases not present pass ft1 to ft4 and ft4 to ft5. w0 is ft5, w1 ft3.
    bool bitwise(const uint8_t* g, uint32_t hdr, uint32_t da, uint32_t len, uint32_t opcnt, bool w0p, bool w1p) {
        if (!(opcnt & 1u)) return fail("bitwise group without phase 0");
        uint32_t at = hdr;
        int p2 = -1, p1 = -1;
        if (opcnt & 4u) p2 = static_cast<int>(at++);
        if (opcnt & 2u) p1 = static_cast<int>(at++);
        const uint8_t* b0 = g + at;
        const bool imm = b0[0] & 0x10u;
        const uint32_t p0len = !imm ? 1u : (b0[0] & 1u) ? 5u : 3u;
        at += p0len;
        if (at != da) return fail("bitwise decode assist");
        Op lo[3], up[3], w0, w1;
        int mux, umux;
        uint32_t n = srcs(g + at, lo, mux, false);
        if (!n) return false;
        at += n;
        if (!(n = srcs(g + at, up, umux, true))) return false;
        at += n;
        at += dsts(g + at, w0p, w1p, w0, w1);
        if (at > len) return fail("bitwise group length");
        if (mux > 0) return fail("bitwise source mux");
        const uint32_t count_op = ((b0[0] >> 1) & 1u) << 1 | ((b0[0] >> 5) & 1u), shift1 = (b0[0] >> 2) & 3u;
        const bool csrc = b0[0] & 0x40u;
        if (count_op > 2u || shift1 == 1u || shift1 == 2u || (!imm && (b0[0] & 1u))) return fail("bitwise phase 0 op");
        if (p1 >= 0 && ((g[p1] & 0xc0u) != 0x40u || (g[p1] & 0x10u) || (g[p1] & 7u) == 3u)) return fail("bitwise phase 1 op");
        if (p2 >= 0 && ((g[p2] & 0xc0u) || (g[p2] & 7u) == 3u || (g[p2] & 7u) > 4u)) return fail("bitwise phase 2 op");
        const uint32_t immv = !imm ? 0u : p0len == 5u ? b0[1] | b0[2] << 8 | b0[3] << 16 | uint32_t{b0[4]} << 24
                                                      : b0[1] | b0[2] << 8;
        for (uint32_t l = 0; l < Quad::kLanes; ++l) {
            uint32_t s[6]{};
            for (uint32_t k = 0; k < 3; ++k) {
                if (lo[k].set && !rd(lo[k], l, s[k])) return false;
                if (up[k].set && !rd(up[k], l, s[3u + k])) return false;
            }
            const uint32_t ft0 = s[0], ft1 = imm ? immv : s[1];
            const uint32_t ft2 = shift1 == 3u ? s[2] << (s[1] & 31u) : s[2];
            const uint32_t cs = csrc ? ft2 : s[2];
            const uint32_t ft3 = count_op == 2u ? cs : count_op == 0u ? static_cast<uint32_t>(__builtin_popcount(cs))
                                                                      : (cs ? 31u - static_cast<uint32_t>(__builtin_clz(cs)) : ~0u);
            uint32_t ft4 = ft1;
            if (p1 >= 0) {
                const uint8_t o = g[p1];
                const uint32_t a = (o & 8u) ? ft1 & ft2 : ft2, c = (o & 0x20u) ? ~ft1 & s[3] : s[3];
                switch (o & 7u) {
                case 0: ft4 = a | c; break;
                case 1: ft4 = a & c; break;
                case 2: ft4 = a ^ c; break;
                case 4: ft4 = ~(a | c); break;
                case 5: ft4 = ~(a & c); break;
                case 6: ft4 = ~(a ^ c); break;
                default: ft4 = ft1; break;
                }
            }
            uint32_t ft5 = ft4;
            if (p2 >= 0) {
                const uint8_t o = g[p2];
                const uint32_t sh = s[4] & 31u; // counts of 32 and more wrap (ISR LSL, SHR)
                switch (o & 7u) {
                case 0: ft5 = ft4 << sh; break;
                case 1: ft5 = ft4 >> sh; break;
                case 2: ft5 = sh ? ft4 << sh | ft4 >> (32u - sh) : ft4; break;
                default: ft5 = static_cast<uint32_t>(static_cast<int32_t>(ft4) >> sh); break;
                }
                if ((o & 0x20u) && run_[l]) q_.p0[l] = ((o & 0x10u) ? ft3 : ft5) == 0u ? !(o & 8u) : (o & 8u) != 0;
            }
            (void)ft0;
            if (w0.set && !wr(w0, l, ft5)) return false;
            if (w1.set && !wr(w1, l, ft3)) return false;
        }
        q_.trace.push_back("bitwise");
        return true;
    }

    struct Phases {
        int p0 = -1, p1 = -1, pck = -1, tst = -1, mov = -1, be = -1; // byte offsets in the group
        uint32_t p0len = 0, srcs = 0;
    };

    // Backend instruction length (pco_isa.py:1854-2088), 0 if not modelled
    static uint32_t be_len(const uint8_t* b) {
        const uint32_t op = b[0] >> 5;
        if (op == 4u) return 1u;                                      // vistest
        if (op == 0u) return (b[0] & 0x1fu) == 4u || (b[0] & 0x1fu) == 5u ? 1u : 0u; // uvsw (emit) endtask
        if (op != 7u) return 0u;
        switch (b[0] & 7u) {
        case 1: case 2: return (b[0] & 0x10u) ? 3u : 0u; // ld / st with immediate burst length
        case 5: return 3u;                                // atomic
        case 4: {                                         // smp
            uint32_t n = 2u;
            if (b[1] & 0x10u) ++n;
            if (b[1] & 0x80u) n += (b[3] & 0x80u) ? 2u : 1u;
            return n;
        }
        default: return 0u;
        }
    }

    bool main(const uint8_t* g, uint32_t hdr, uint32_t da, uint32_t len, uint32_t oporg, uint32_t rpt, bool w0p,
              bool w1p) {
        static constexpr uint8_t kHas[8] = {1, 4, 8, 3, 5, 7, 13, 15}; // p0 1, p1 2, p2 4, backend 8
        const uint32_t has = kHas[oporg];
        Phases ph;
        uint32_t at = hdr;
        if (has & 8u) {
            ph.be = static_cast<int>(at);
            const uint32_t n = be_len(g + at);
            if (!n) return fail("backend op");
            at += n;
        }
        if (has & 4u) {
            while (at < da) {
                const uint32_t op = g[at] >> 5;
                const bool ext0 = g[at] & 0x10u;
                if (op == 6u && ph.mov < 0 && ph.tst < 0 && ph.pck < 0) ph.mov = static_cast<int>(at), at += ext0 ? 2u : 1u;
                else if (op == 7u && ph.tst < 0 && ph.pck < 0) ph.tst = static_cast<int>(at), at += ext0 ? 2u : 1u;
                else if (op == 4u && ext0 && (g[at] & 15u) == 12u && ph.pck < 0) ph.pck = static_cast<int>(at), at += 2u;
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
        if (!n) return false;
        at += n;
        if (!(n = srcs(g + at, up, umux, true))) return false;
        at += n;
        const uint8_t iss = g[at++];
        at += dsts(g + at, w0p, w1p, w0, w1);
        if (at > len) return fail("group longer than its header");
        if (ph.mov >= 0 && ph.tst < 0) {
            const uint8_t* b = g + ph.mov;
            if (!(b[0] & 0x10u) || !(b[1] & 2u)) return fail("conditional move without a test");
        }
        // pck / unpck of four channels: one repeat each; f16f16 two
        if (rpt != 1u) {
            const bool u8888_pck = ph.pck >= 0 && ph.p0 < 0 && (g[ph.pck + 1] & 31u) == 0u;
            const bool u8888_upck = ph.p0 >= 0 && ph.pck < 0 && (g[ph.p0] & 0xffu) == 0x9cu && (g[ph.p0 + 1] & 31u) == 0u;
            const bool f16_pck = ph.pck >= 0 && ph.p0 < 0 && (g[ph.pck + 1] & 31u) == 14u;
            const bool f16_upck = ph.p0 >= 0 && ph.pck < 0 && (g[ph.p0] & 0xffu) == 0x9cu && (g[ph.p0 + 1] & 31u) == 14u;
            if (rpt == 2u && (f16_pck || f16_upck)) return f16_pck ? pack_f16(g, ph, lo, w0, mux, iss, 2u) : unpack_f16(g, ph, lo, w0, 2u);
            if (rpt != 4u || !(u8888_pck || u8888_upck)) return fail("repeat");
            return u8888_pck ? pack8888(g, ph, lo, w0, mux, iss) : unpack8888(g, ph, lo, w0);
        }
        if (ph.pck >= 0 && ph.p0 < 0 && (g[ph.pck + 1] & 31u) == 14u) return pack_f16(g, ph, lo, w0, mux, iss, 1u);
        if (ph.p0 >= 0 && ph.pck < 0 && (g[ph.p0] & 0xffu) == 0x9cu && (g[ph.p0 + 1] & 31u) == 14u) return unpack_f16(g, ph, lo, w0, 1u);
        uint32_t s[Quad::kLanes][6]{};
        for (uint32_t l = 0; l < Quad::kLanes; ++l)
            for (uint32_t k = 0; k < 3; ++k) {
                if (lo[k].set && !rd(lo[k], l, s[l][k])) return false;
                if (up[k].set && !rd(up[k], l, s[l][3u + k])) return false;
            }
        for (uint32_t l = 0; l < Quad::kLanes; ++l)
            if (!lane(g, ph, s, mux, iss, w0, w1, l)) return false;
        if (ph.be >= 0) return backend(g + ph.be, lo, up);
        return true;
    }

    static float fmod_src(float v, bool neg, bool abs_, bool flr) {
        if (abs_) v = std::fabs(v);
        if (neg) v = -v;
        if (flr) v = std::floor(v);
        return v;
    }
    static uint32_t imod(uint32_t v, bool neg, bool abs_) {
        if (abs_ && static_cast<int32_t>(v) < 0) v = 0u - v;
        return neg ? 0u - v : v;
    }

    bool lane(const uint8_t* g, const Phases& ph, const uint32_t (&sl)[Quad::kLanes][6], int mux, uint8_t iss,
              const Op& w0, const Op& w1, uint32_t l) {
        const uint32_t* s = sl[l];
        static constexpr int kMux[6] = {0, 3, 4, 5, 1, 2}; // is0: s0, s3, s4, s5, s1, s2
        if (mux >= 6) return fail("source mux");
        uint32_t ft0 = 0, ft1 = 0, ft2 = 0, fte = mux >= 0 ? s[kMux[mux]] : 0u;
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
                    const bool neg = e && (b[1] & 2u), ab = e && (b[1] & 1u);
                    const float a = fmod_src(f32(s[0]), neg, ab, false);
                    // Fine derivatives: along the row (dsxf) or column (dsyf) of the quad
                    auto other = [&](uint32_t o) { return fmod_src(f32(sl[o][0]), neg, ab, false); };
                    switch (sop) {
                    case 0: ft0 = u32(1.0f / a); break;
                    case 1: ft0 = u32(1.0f / std::sqrt(a)); break;
                    case 2: ft0 = u32(std::log2(a)); break;
                    case 3: ft0 = u32(std::exp2(a)); break;
                    case 7: ft0 = e ? u32(a) : s[0]; break;
                    case 10: ft0 = u32(other(l | 1u) - other(l & ~1u)); break;
                    case 11: ft0 = u32(other(l | 2u) - other(l & ~2u)); break;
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
            } else if (op == 7u) { // int32_64: s b3, s2neg b2, op b1:0; ext: cin b6, s1neg b5, s0neg b4, abs b2..0
                const bool e = b[0] & 0x10u, sg = b[0] & 8u;
                const uint32_t iop = b[0] & 3u;
                if (e && (b[1] & 0x88u)) return fail("integer op reserved bits");
                const bool cin = e && (b[1] & 0x40u);
                const uint32_t a = imod(s[0], e && (b[1] & 0x10u), e && (b[1] & 4u));
                const uint32_t c = imod(s[1], e && (b[1] & 0x20u), e && (b[1] & 2u));
                const uint32_t d = imod(s[2], b[0] & 4u, e && (b[1] & 1u));
                const uint64_t carry = cin && q_.p0[l] ? 1u : 0u;
                auto wide = [&](uint32_t v) { return sg ? static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))) : uint64_t{v}; };
                uint64_t r;
                switch (iop) {
                case 0: r = (uint64_t{c} << 32 | a) + wide(d) + carry; break;           // add6432
                case 2: r = uint64_t{a} * c + d + carry; break;                          // madd32
                case 3: r = wide(a) * wide(c) + (uint64_t{fte} << 32 | d) + carry; break; // madd64
                default: return fail("integer op add64");
                }
                ft0 = static_cast<uint32_t>(r), fte = static_cast<uint32_t>(r >> 32);
            } else {
                return fail("phase 0 op");
            }
        }
        if (ph.p1 >= 0) {
            const uint8_t* b = g + ph.p1;
            const uint32_t op = b[0] >> 5;
            if (op == 4u && (b[0] & 15u) == 7u && !(b[0] & 0x10u)) ft1 = s[3];
            else if (op == 0u || op == 2u) {
                const float a = fmod_src(f32(s[3]), b[0] & 8u, b[0] & 4u, b[0] & 1u), c = fmod_src(f32(s[4]), false, b[0] & 2u, false);
                ft1 = u32(op == 0u ? a + c : a * c);
            } else {
                return fail("phase 1 op");
            }
        }
        const uint32_t is1 = iss & 1u, is2 = (iss >> 1) & 1u, is3 = (iss >> 2) & 3u, is4 = (iss >> 4) & 3u,
                       is5 = (iss >> 6) & 3u;
        if (is3 == 2u) return fail("is3 selection");
        auto ft = [&](uint32_t sel) { return sel == 0u ? ft0 : sel == 1u ? ft1 : sel == 2u ? ft2 : fte; };
        if (ph.tst >= 0) {
            const uint8_t* b = g + ph.tst;
            const bool e = b[0] & 0x10u;
            if (e && (b[1] & 0x0eu)) return fail("test element or reserved bits");
            const uint32_t top = ((b[0] >> 1) & 7u) | (e ? (b[1] & 1u) << 3 : 0u);
            const uint32_t type = e ? b[1] >> 5 : 0u;
            const uint32_t x = is1 ? fte : ft0, y = is2 ? fte : ft1;
            int cmp = 0; // sign of x - y, or of x for the tests against zero
            const bool zero_test = top <= 2u;
            if (type == 0u) {
                const float a = f32(x), c = zero_test ? 0.0f : f32(y);
                if (a != a || c != c) cmp = 2; // unordered
                else cmp = a < c ? -1 : a > c ? 1 : 0;
            } else if (type == 5u) {
                const uint32_t c = zero_test ? 0u : y;
                cmp = x < c ? -1 : x > c ? 1 : 0;
            } else if (type == 6u) {
                const int32_t a = static_cast<int32_t>(x), c = zero_test ? 0 : static_cast<int32_t>(y);
                cmp = a < c ? -1 : a > c ? 1 : 0;
            } else {
                return fail("test type");
            }
            switch (top) {
            case 0: ftt = cmp == 0; break;
            case 1: ftt = cmp == 1; break;
            case 2: ftt = cmp == 1 || cmp == 0; break;
            case 4: ftt = cmp == 0; break;
            case 5: ftt = cmp == 1; break;
            case 6: ftt = cmp == 1 || cmp == 0; break;
            case 7: ftt = cmp != 0; break;
            case 8: ftt = cmp == -1; break;
            case 9: ftt = cmp == -1 || cmp == 0; break;
            default: return fail("test op");
            }
            if ((b[0] & 1u) && run_[l]) q_.p0[l] = ftt;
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
            else if (fmt == 30u) ft2 = 0u;
            else return fail("pck format");
        }
        uint32_t v0 = ft(is4), v1 = ft(is5);
        if (ph.mov >= 0) {
            const uint8_t* b = g + ph.mov;
            const bool e = b[0] & 0x10u;
            const uint32_t movw0 = b[0] & 3u, movw1 = (b[0] >> 2) & 3u;
            const bool aw = e && (b[1] & 2u);
            if (e && (((b[1] >> 2) & 15u) != 15u || (b[1] & 0xc0u))) return fail("masked move");
            if (aw || ftt) v0 = ft(movw0);
            if (!aw && ftt) v1 = ft(movw1);
        }
        if (w0.set && !wr(w0, l, v0)) return false;
        if (w1.set && !wr(w1, l, v1)) return false;
        return true;
    }

    bool backend(const uint8_t* b, const Op (&lo)[3], const Op (&up)[3]) {
        const Op* sel[6] = {&lo[0], &lo[1], &lo[2], &up[0], &up[1], &up[2]};
        const uint32_t op = b[0] >> 5;
        auto reg = [&](uint32_t k, uint32_t i, Op& r) {
            if (k > 5u || !sel[k]->set) return fail("backend source select");
            r = *sel[k];
            r.num += i;
            return true;
        };
        auto addr = [&](uint32_t k, uint32_t l, uint64_t& a) {
            Op r0, r1;
            uint32_t v0, v1;
            if (!reg(k, 0u, r0) || !reg(k, 1u, r1) || !rd(r0, l, v0) || !rd(r1, l, v1)) return false;
            a = v0 | uint64_t{v1} << 32;
            return true;
        };
        if (op == 4u) { // vistest: alpha test feedback with Mesa's always passing operands
            if ((b[0] & 0x1fu) != 2u) return fail("visibility test mode");
            uint32_t v[3];
            for (uint32_t k = 0; k < 3u; ++k)
                if (!lo[k].set || !rd(lo[k], 0, v[k])) return fail("visibility test operands");
            if (v[0] || v[1] || v[2] != 7u) return fail("visibility test operands");
            q_.feedback = true;
            for (uint32_t l = 0; l < Quad::kLanes; ++l)
                if (run_[l]) q_.fed[l] = true;
            q_.trace.push_back("alphaf");
            return true;
        }
        if (op == 0u) {
            q_.trace.push_back("uvsw endtask");
            return true;
        }
        const uint32_t dma = b[0] & 7u;
        if (dma == 4u) return smp(b, lo, up);
        if (dma == 1u || dma == 2u) {
            const uint32_t burst = ((b[1] >> 2) & 7u) | (b[2] & 1u) << 3, n = burst ? burst : 16u;
            const uint32_t add = b[1] >> 5;
            if (dma == 1u && (b[2] & 0xfeu)) return fail("ld reserved bits");
            if (dma == 2u && ((b[2] & 0x82u) || ((b[2] >> 2) & 3u) != 2u)) return fail("st form");
            for (uint32_t l = 0; l < Quad::kLanes; ++l) {
                if (!run_[l]) continue;
                uint64_t a;
                if (!addr(add, l, a)) return false;
                for (uint32_t i = 0; i < n; ++i) {
                    Op r;
                    uint32_t v;
                    if (dma == 1u) {
                        if (!m_.read(a + 4u * i, &v, 4u)) return fail("load outside memory");
                        if (!reg(3u, i, r) || !wr(r, l, v)) return false;
                    } else {
                        if (!reg((b[2] >> 4) & 7u, i, r) || !rd(r, l, v)) return false;
                        if (!m_.write(a + 4u * i, &v, 4u)) return fail("store outside memory");
                    }
                }
            }
            q_.trace.push_back(dma == 1u ? "ld" : "st");
            return true;
        }
        if (dma == 5u) { // atomic: {address low, high, operand} at srcsel, old value to dstsel; instances in order
            if ((b[0] & 0x10u) || (b[1] & 8u) || (b[2] & 0xf8u)) return fail("atomic reserved bits");
            const uint32_t aop = b[1] >> 4, ss = b[1] & 7u, ds = b[2] & 7u;
            for (uint32_t l = 0; l < Quad::kLanes; ++l) {
                if (!run_[l]) continue;
                uint64_t a;
                Op rv, rd_;
                uint32_t v, old, r;
                if (!addr(ss, l, a) || !reg(ss, 2u, rv) || !rd(rv, l, v) || !reg(ds, 0u, rd_)) return false;
                if (!m_.read(a, &old, 4u)) return fail("atomic outside memory");
                const int32_t so = static_cast<int32_t>(old), sv = static_cast<int32_t>(v);
                switch (aop) {
                case 0: r = old + v; break;
                case 1: r = old - v; break;
                case 2: r = v; break;
                case 4: r = old < v ? old : v; break;
                case 5: r = static_cast<uint32_t>(so < sv ? so : sv); break;
                case 6: r = old > v ? old : v; break;
                case 7: r = static_cast<uint32_t>(so > sv ? so : sv); break;
                case 8: r = old & v; break;
                case 9: r = old | v; break;
                case 10: r = old ^ v; break;
                default: return fail("atomic op");
                }
                if (!m_.write(a, &r, 4u) || !wr(rd_, l, old)) return fail("atomic write");
            }
            q_.trace.push_back("atomic");
            return true;
        }
        return fail("backend op");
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

    // pck.f16f16: rpt sources from s0 or s2 (is0) rounded to nearest even into the halves of one register, element 0
    // low; the source through is3 = fte like pck.u8888 (pco_map.py O_PCK)
    bool pack_f16(const uint8_t* g, const Phases& ph, const Op (&lo)[3], const Op& w0, int mux, uint8_t iss, uint32_t rpt) {
        if ((mux != 0 && mux != 5) || ((iss >> 2) & 3u) != 3u || ((iss >> 4) & 3u) != 2u) return fail("pck.f16f16 routing");
        if (g[ph.pck + 1] & 0xe0u) return fail("pck.f16f16 mode");
        for (uint32_t l = 0; l < Quad::kLanes; ++l) {
            uint32_t r = 0;
            for (uint32_t c = 0; c < rpt; ++c) {
                uint32_t v;
                Op s = lo[mux == 5 ? 2 : 0];
                s.num += c;
                if (!rd(s, l, v)) return false;
                r |= uint32_t{half_of(f32(v))} << (16u * c);
            }
            if (!wr(w0, l, r)) return false;
        }
        return true;
    }
    // unpck.f16f16: rpt elements of one register from element 0 into consecutive destinations
    bool unpack_f16(const uint8_t* g, const Phases& ph, const Op (&lo)[3], const Op& w0, uint32_t rpt) {
        if (g[ph.p0 + 1] & 0xe0u) return fail("upck.f16f16 element or mode");
        for (uint32_t l = 0; l < Quad::kLanes; ++l) {
            uint32_t v;
            if (!rd(lo[0], l, v)) return false;
            for (uint32_t c = 0; c < rpt; ++c) {
                Op d = w0;
                d.num += c;
                if (!wr(d, l, u32(half_value(v >> (16u * c) & 0xffffu)))) return false;
            }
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
        uint32_t type, fmt, w, h, depth, levels, base, swz[4], gamma;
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
        im.gamma = (w0 >> 3) & 3u;
        if ((w0 >> 62) || im.gamma > 1u || (im.gamma && im.fmt != 12u) || ((w0 >> 17) & 0x3ffu)) return fail("image samples, gamma or minlod");
        im.addr = ((w1 >> 16) & ((uint64_t{1} << 38) - 1u)) << 2;
        im.mips = (w1 >> 15) & 1u;
        im.alpha_msb = (w1 >> 59) & 1u;
        if (im.type == 4u) {
            im.stride = static_cast<uint32_t>(w1 & 0x7fffu) + 1u, im.levels = static_cast<uint32_t>(w1 >> 60), im.base = 0u;
            if (!im.levels) return fail("STRIDE image without levels");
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
        // no border colour table: clamp to border and GL clamp (4, 5) would read it
        if (sp.wrap[0] > 3u || sp.wrap[1] > 3u) return fail("wrap mode with the border colour");
        if ((s0 >> 33) & 7u) return fail("anisotropic filtering");
        if ((s0 >> 59) & 7u) return fail("compare");
        if (sw[2] || sw[3]) return fail("sampler word 1");
        return true;
    }

    // U8 0, A4R4G4B4 2, A1R5G5B5 4, R5G6B5 5, U8U8 7, F16 11, U8U8U8U8 12, A2R10B10G10 14, F16F16 17, F32 18,
    // F16F16F16F16 28, F32F32F32F32 61; integer lookups also S8 1, S8S8 8, U16 9, S16 10, S8S8S8S8 13, U16U16 15,
    // S16S16 16, U32 24, S32 25, U16U16U16U16 29, S16S16S16S16 30, U32U32 35, S32S32 36, U32x4 62, S32x4 63
    // (Mesa csbgen/rogue/texstate.xml:155-204)
    static uint32_t bpp_of(uint32_t fmt) {
        switch (fmt) {
        case 0u: case 1u: return 1u;
        case 2u: case 4u: case 5u: case 7u: case 8u: case 9u: case 10u: case 11u: return 2u;
        case 12u: case 13u: case 14u: case 15u: case 16u: case 17u: case 18u: case 24u: case 25u: return 4u;
        case 28u: case 29u: case 30u: case 35u: case 36u: return 8u;
        case 61u: case 62u: case 63u: return 16u;
        default: return 0u;
        }
    }

    // Channels and their bits of the integer lookup formats (fcnorm clear), signed ones sign extended; 0 for others
    static uint32_t int_layout(uint32_t fmt, uint32_t& bits, bool& sgn) {
        sgn = false;
        switch (fmt) {
        case 0u: case 1u: bits = 8u, sgn = fmt == 1u; return 1u;
        case 7u: case 8u: bits = 8u, sgn = fmt == 8u; return 2u;
        case 12u: case 13u: bits = 8u, sgn = fmt == 13u; return 4u;
        case 9u: case 10u: bits = 16u, sgn = fmt == 10u; return 1u;
        case 15u: case 16u: bits = 16u, sgn = fmt == 16u; return 2u;
        case 29u: case 30u: bits = 16u, sgn = fmt == 30u; return 4u;
        case 24u: case 25u: bits = 32u, sgn = fmt == 25u; return 1u;
        case 35u: case 36u: bits = 32u, sgn = fmt == 36u; return 2u;
        case 62u: case 63u: bits = 32u, sgn = fmt == 63u; return 4u;
        case 14u: bits = 10u; return 4u; // 10, 10, 10, 2
        default: return 0u;
        }
    }

    // Four channel formats with alpha in channel 3 set alpha MSB (texstate.xml:385, Mesa pvr_arch_tex_state.c:254);
    // other layouts are not modelled
    // four channel formats with alpha last (vk_format_is_alpha_on_msb): A4R4G4B4, A1R5G5B5, U8U8U8U8, A2R10B10G10,
    // F16F16F16F16, U16U16U16U16, F32F32F32F32
    static bool alpha_layout_ok(const Image& im) {
        static constexpr uint32_t kMsb[] = {2u, 4u, 12u, 13u, 14u, 28u, 29u, 30u, 61u, 62u, 63u};
        for (const uint32_t f : kMsb)
            if (im.fmt == f) return im.alpha_msb;
        return true;
    }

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

    // Raw channels of an integer lookup: absent ones 0, the constant one an integer 1 (Mesa SRC_ONE, UNVERIFIED)
    bool texel_raw(const Image& im, uint64_t base, uint32_t level, int32_t x, int32_t y, uint32_t out[4]) {
        uint32_t bits = 0;
        bool sgn = false;
        const uint32_t n = int_layout(im.fmt, bits, sgn);
        if (!n || im.gamma) return fail("integer lookup format");
        uint8_t px[16];
        if (!texel_bytes(im, base, level, x, y, px)) return false;
        uint32_t ch[6] = {0, 0, 0, 0, 1u, 0u};
        if (im.fmt == 14u) {
            uint32_t v;
            std::memcpy(&v, px, 4);
            ch[0] = v & 1023u, ch[1] = (v >> 10) & 1023u, ch[2] = (v >> 20) & 1023u, ch[3] = v >> 30;
        } else {
            for (uint32_t c = 0; c < n; ++c) {
                uint32_t v = 0;
                std::memcpy(&v, px + c * (bits / 8u), bits / 8u);
                if (sgn && bits < 32u && (v >> (bits - 1u) & 1u)) v |= ~0u << bits;
                ch[c] = v;
            }
        }
        for (uint32_t c = 0; c < 4u; ++c) out[c] = im.swz[c] <= 5u ? ch[im.swz[c]] : 0u;
        return true;
    }

    // The bytes of texel x, y of a level: levels follow each other, twiddled at power of two extents, STRIDE as a
    // tight chain behind level 0
    bool texel_bytes(const Image& im, uint64_t base, uint32_t level, int32_t x, int32_t y, uint8_t px[16]) {
        const bool tw = im.type != 4u;
        const uint32_t bpp = bpp_of(im.fmt);
        uint64_t off = 0;
        for (uint32_t l = 0; l < level; ++l)
            off += uint64_t{l ? ext(im.w, l, tw) : tw ? ext(im.w, 0, tw) : im.stride} * (im.type == 0u ? 1u : ext(im.h, l, tw)) * bpp;
        const uint32_t lw = ext(im.w, level, tw), lh = im.type == 0u ? 1u : ext(im.h, level, tw);
        if (tw) off += uint64_t{morton2(static_cast<uint32_t>(x), static_cast<uint32_t>(y), lw, lh)} * bpp;
        else off += (uint64_t{static_cast<uint32_t>(y)} * (level ? lw : im.stride) + static_cast<uint32_t>(x)) * bpp;
        return m_.read(base + off, px, bpp) || fail("texel outside memory");
    }

    bool texel(const Image& im, uint64_t base, uint32_t level, int32_t x, int32_t y, float out[4]) {
        uint8_t px[16];
        if (!texel_bytes(im, base, level, x, y, px)) return false;
        const uint32_t bpp = bpp_of(im.fmt);
        float ch[6] = {0, 0, 0, 0, 1.0f, 0.0f};
        // packed formats: channel 0 in the low bits, the util_format order Mesa's swizzles use
        const uint32_t v16 = px[0] | uint32_t{px[1]} << 8;
        auto field = [&](uint32_t c, uint32_t off, uint32_t bits) { ch[c] = float((v16 >> off) & ((1u << bits) - 1u)) / float((1u << bits) - 1u); };
        if (im.fmt == 0u) {
            ch[0] = px[0] / 255.0f;
        } else if (im.fmt == 2u) {
            field(0, 0, 4), field(1, 4, 4), field(2, 8, 4), field(3, 12, 4);
        } else if (im.fmt == 4u) {
            field(0, 0, 5), field(1, 5, 5), field(2, 10, 5), field(3, 15, 1);
        } else if (im.fmt == 5u) {
            field(0, 0, 5), field(1, 5, 6), field(2, 11, 5);
        } else if (im.fmt == 7u) {
            ch[0] = px[0] / 255.0f, ch[1] = px[1] / 255.0f;
        } else if (im.fmt == 12u) {
            // sRGB gamma on the colour channels (texstate.xml gamma), alpha linear
            for (uint32_t c = 0; c < 4u; ++c) ch[c] = im.gamma && c < 3u ? srgb_to_linear(px[c]) : px[c] / 255.0f;
        } else if (im.fmt == 11u || im.fmt == 17u || im.fmt == 28u) {
            for (uint32_t c = 0; c < bpp / 2u; ++c) ch[c] = half_value(px[2 * c] | uint32_t{px[2 * c + 1]} << 8);
        } else if (im.fmt == 14u) {
            uint32_t v;
            std::memcpy(&v, px, 4);
            for (uint32_t c = 0; c < 3u; ++c) ch[c] = float((v >> (10u * c)) & 1023u) / 1023.0f;
            ch[3] = float(v >> 30) / 3.0f;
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

    int32_t tex_off_[2]{};
    bool filter_raw(const Image& im, const Sampler& sp, uint64_t base, uint32_t level, const float c[2], bool nn, uint32_t out[4]) {
        const int32_t lw = static_cast<int32_t>(ext(im.w, level, false)), lh = im.type == 0u ? 1 : static_cast<int32_t>(ext(im.h, level, false));
        const float u = nn ? c[0] : c[0] * static_cast<float>(lw), v = im.type == 0u ? 0.5f : nn ? c[1] : c[1] * static_cast<float>(lh);
        const int32_t x = wrap(static_cast<int32_t>(std::floor(u)) + tex_off_[0], lw, sp.wrap[0]);
        const int32_t y = im.type == 0u ? 0 : wrap(static_cast<int32_t>(std::floor(v)) + tex_off_[1], lh, sp.wrap[1]);
        return texel_raw(im, base, level, x, y, out);
    }

    bool filter(const Image& im, const Sampler& sp, uint64_t base, uint32_t level, const float c[2], bool linear,
                bool nn, float out[4]) {
        const bool tw = im.type != 4u;
        const int32_t lw = static_cast<int32_t>(ext(im.w, level, false)), lh = im.type == 0u ? 1 : static_cast<int32_t>(ext(im.h, level, false));
        (void)tw;
        const float u = nn ? c[0] : c[0] * static_cast<float>(lw), v = im.type == 0u ? 0.5f : nn ? c[1] : c[1] * static_cast<float>(lh);
        // texel offsets in texels of the level (GL 4.6 section 8.14.2)
        if (!linear) {
            const int32_t x = wrap(static_cast<int32_t>(std::floor(u)) + tex_off_[0], lw, sp.wrap[0]);
            const int32_t y = im.type == 0u ? 0 : wrap(static_cast<int32_t>(std::floor(v)) + tex_off_[1], lh, sp.wrap[1]);
            return texel(im, base, level, x, y, out);
        }
        const float uu = u - 0.5f, vv = v - 0.5f;
        const int32_t fx = static_cast<int32_t>(std::floor(uu)), fy = static_cast<int32_t>(std::floor(vv));
        const float a = uu - static_cast<float>(fx), b = vv - static_cast<float>(fy);
        const int32_t x0 = fx + tex_off_[0], y0 = fy + tex_off_[1];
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
        if (proj || sno || integer || array || (exta && (b[2] & 0x30u)) || (extb && (b[3] & 0x1fu)))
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
        if (!alpha_layout_ok(im)) return fail("alpha MSB flag of a four channel format");
        // integer lookups: what filtering would make of raw values is not modelled
        if (!fcnorm && (sp.mag || sp.min || sp.mip_linear)) return fail("filtering of an integer lookup");
        // Data words per lane
        float coord[Quad::kLanes][2]{}, lodw[Quad::kLanes]{}, grad[Quad::kLanes][4]{};
        int32_t off[Quad::kLanes][2]{};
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
            // lookup word: signed u, v offsets in bits 0..5, 6..11 (rogue_hw_defs.h:198-205)
            off[l][0] = off[l][1] = 0;
            if (soo) {
                uint32_t w;
                if (!next(w)) return false;
                off[l][0] = static_cast<int32_t>(w << 26) >> 26, off[l][1] = static_cast<int32_t>(w << 20) >> 26;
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
            tex_off_[0] = off[l][0], tex_off_[1] = dmn > 1u ? off[l][1] : 0;
            const bool mag = lambda <= 0.0f;
            const bool linear = (mag ? sp.mag : sp.min) == 1u;
            float res[4];
            const float top = static_cast<float>(nlev - 1u);
            if (!fcnorm) {
                const uint32_t lv = nlev == 1u || mag ? 0u : static_cast<uint32_t>(std::fmin(std::floor(lambda + 0.5f), top));
                uint32_t raw[4];
                if (!filter_raw(im, sp, addr[l], im.base + lv, coord[l], unnorm, raw)) return false;
                for (uint32_t c = 0; c < chans; ++c) {
                    Op d = up[1];
                    d.num += c;
                    if (!wr(d, l, raw[c])) return false;
                }
                continue;
            }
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

// PBE store of one pixel from the output registers src (source position of STATE_WORD1 first): PBE_WORD0 swizzle per
// memory channel (bits 20 + 3 k) and gamma (bit 4), STATE_WORD1 packmode (bits 7..12), source format (bit 19: 8 bits per
// channel, else F16 per channel, two per register, channel 0 low) and norm (bit 13) (Mesa csbgen/rogue/pbestate.xml);
// memory channel 0 in the low bits. Returns the bytes per pixel, 0 for an unknown packmode or a gamma input outside
// [0, 1]. UNVERIFIED: the rounding of the fixed point packs (to nearest here), the gamma encode (correctly rounded from the
// F16 value here)
inline uint32_t pbe_store(uint64_t word0, uint32_t state_word1, const uint32_t* src, uint8_t* px) {
    enum Kind { kUnorm, kHalf, kF32 };
    static constexpr struct { uint32_t mode, bytes; uint8_t bits[4]; Kind kind; } kModes[] = {
        {0x00u, 4u, {8, 8, 8, 8}, kUnorm}, {0x04u, 2u, {5, 5, 5, 1}, kUnorm}, {0x06u, 2u, {4, 4, 4, 4}, kUnorm},
        {0x14u, 2u, {5, 6, 5, 0}, kUnorm}, {0x23u, 2u, {8, 8, 0, 0}, kUnorm}, {0x2fu, 1u, {8, 0, 0, 0}, kUnorm},
        {0x0eu, 4u, {10, 10, 10, 2}, kUnorm}, {0x33u, 2u, {16, 0, 0, 0}, kHalf}, {0x27u, 4u, {16, 16, 0, 0}, kHalf},
        {0x0au, 8u, {16, 16, 16, 16}, kHalf}, {0x36u, 4u, {32, 0, 0, 0}, kF32},
    };
    const bool src8 = state_word1 & (1u << 19), norm = state_word1 & (1u << 13), gamma = word0 & (1u << 4);
    const uint32_t mode = (state_word1 >> 7) & 0x3fu;
    // integer packs (8 bits per channel source, norm clear): fields of the packed output registers in memory order,
    // source channel k at the offset of field k, one is the integer 1. UNVERIFIED: the raw store
    static constexpr struct { uint32_t mode, bytes; uint8_t bits[4]; } kInts[] = {
        {0x2fu, 1u, {8}}, {0x30u, 1u, {8}}, {0x23u, 2u, {8, 8}}, {0x24u, 2u, {8, 8}}, {0x00u, 4u, {8, 8, 8, 8}},
        {0x01u, 4u, {8, 8, 8, 8}}, {0x31u, 2u, {16}}, {0x32u, 2u, {16}}, {0x25u, 4u, {16, 16}}, {0x26u, 4u, {16, 16}},
        {0x08u, 8u, {16, 16, 16, 16}}, {0x09u, 8u, {16, 16, 16, 16}}, {0x34u, 4u, {32}}, {0x35u, 4u, {32}},
        {0x28u, 8u, {32, 32}}, {0x29u, 8u, {32, 32}}, {0x0bu, 16u, {32, 32, 32, 32}}, {0x0cu, 16u, {32, 32, 32, 32}},
        {0x0eu, 4u, {10, 10, 10, 2}},
    };
    for (const auto& m : kInts) {
        if (m.mode != mode || norm || !src8) continue;
        if (gamma) return 0u;
        uint32_t at[5] = {};
        for (uint32_t k = 0; k < 4u; ++k) at[k + 1] = at[k] + m.bits[k];
        std::memset(px, 0, m.bytes);
        for (uint32_t k = 0; k < 4u && m.bits[k]; ++k) {
            const uint32_t sel = static_cast<uint32_t>(word0 >> (20u + 3u * k)) & 7u;
            for (uint32_t i = 0; i < m.bits[k]; ++i) {
                uint32_t bit = sel == 4u && i == 0u;
                if (sel <= 3u && i < m.bits[sel]) bit = src[(at[sel] + i) / 32u] >> ((at[sel] + i) % 32u) & 1u;
                px[(at[k] + i) / 8u] |= static_cast<uint8_t>(bit << ((at[k] + i) % 8u));
            }
        }
        return m.bytes;
    }
    for (const auto& m : kModes) {
        if (m.mode != mode) continue;
        // fixed point packs normalised, half floats from an F16 source, F32 raw; gamma only into 8 bits from F16
        if ((m.kind == kUnorm) != norm || (m.kind == kHalf && src8) || (m.kind == kF32 && !src8)) return 0u;
        if ((src8 && m.kind == kUnorm && m.bits[0] != 8u && m.bits[0] != 4u && m.bits[0] != 5u) || (gamma && (src8 || m.bits[0] != 8u)))
            return 0u;
        uint64_t v = 0;
        uint32_t off = 0;
        for (uint32_t k = 0; k < 4u && m.bits[k]; ++k) {
            const uint32_t sel = static_cast<uint32_t>(word0 >> (20u + 3u * k)) & 7u;
            const uint32_t bits = m.bits[k];
            uint64_t f = 0;
            if (m.kind == kF32) {
                f = sel == 0u ? src[0] : sel == 4u ? 0x3f800000u : 0u;
            } else if (src8) {
                const uint32_t s8 = sel <= 3u ? (src[0] >> (8u * sel)) & 0xffu : sel == 4u ? 0xffu : 0u;
                const uint32_t max = (1u << bits) - 1u;
                f = (s8 * max + 127u) / 255u;
            } else {
                const uint32_t h = sel <= 3u ? (src[sel / 2u] >> (16u * (sel & 1u))) & 0xffffu : sel == 4u ? 0x3c00u : 0u;
                if (m.kind == kHalf) {
                    f = h;
                } else {
                    const float c = half_value(h);
                    const double max = double((1u << bits) - 1u);
                    // the gamma encode takes [0, 1] only (Mesa clamps before, pco_nir_pvfio.c to_pbe_format)
                    if (gamma && sel <= 2u && !(c >= 0.0f && c <= 1.0f)) return 0u;
                    f = gamma && sel <= 2u ? linear_to_srgb8(c)
                                           : static_cast<uint64_t>(std::nearbyint(std::fmin(std::fmax(double(c), 0.0), 1.0) * max));
                }
            }
            v |= f << off;
            off += bits;
        }
        for (uint32_t b = 0; b < m.bytes; ++b) px[b] = static_cast<uint8_t>(v >> (8u * b));
        return m.bytes;
    }
    return 0u;
}

// PBE store at pixel x, y inside the clip rectangle: address from STATE_WORD0/1 (bits 2..33 and 34..39), line stride from PBE_WORD0 bits 34..49
// in pairs of pixels; src the output registers from the source position on
inline bool pbe_write(const Memory& m, uint64_t word0, uint64_t word1, uint32_t state_word0, uint32_t state_word1, uint32_t x,
                      uint32_t y, const uint32_t* src) {
    // clip: min x PBE_WORD0 bits 6..19, max y and min y PBE_WORD1 bits 0..13 and 14..27, max x bits 32..45
    const uint32_t minx = static_cast<uint32_t>(word0 >> 6) & 0x3fffu, maxy = static_cast<uint32_t>(word1) & 0x3fffu;
    const uint32_t miny = static_cast<uint32_t>(word1 >> 14) & 0x3fffu, maxx = static_cast<uint32_t>(word1 >> 32) & 0x3fffu;
    if (x < minx || x > maxx || y < miny || y > maxy) return true;
    uint8_t px[16];
    const uint32_t n = pbe_store(word0, state_word1, src, px);
    const uint64_t va = uint64_t{state_word0} << 2 | uint64_t{state_word1 & 0x3fu} << 34;
    const uint64_t stride = ((word0 >> 34) & 0xffffu) * 2u + 2u;
    return n && m.write(va + (uint64_t{y} * stride + x) * n, px, n);
}

} // namespace rogue_model
