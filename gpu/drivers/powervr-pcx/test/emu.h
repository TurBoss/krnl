// Model of the PowerVR PCX2 for the host tests: register file, TLB bus mastering, the region walk and cell datapath of the
// ISP and the TSP as the vendor behavioural simulator computes them (Source/simulat3), plus the board findings of mesa-remeber
// docs/pcx (tile buffer, point sampled MIP blend, no end of span flush) and the rules whose violation hangs or misrenders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/powervr-pcx/pcx_regs.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace emu {

namespace P = fb::pcx;

struct Pcx {
    const P::ChipInfo* chip = &P::kChips[1];
    uint32_t reg[P::kRegsBytes / 4]{};
    std::vector<uint8_t> lmem = std::vector<uint8_t>(P::kLmemBytes);
    std::function<uint8_t*(uint64_t bus, uint32_t n)> host;
    std::function<void(const std::string&)> error;
    bool stuck = false;
    uint64_t renders = 0, tiles = 0, objects = 0, planes = 0, pixels = 0;

    // Test knobs: the simulator's extra flush plane at the end of every span (silicon has none, cross-check only),
    // register reads required between the SOFTRESET pulse and STARTRENDER (>= 64 bus clocks, a read takes >= 4)
    bool sim_flush = false;
    uint32_t reset_reads = 16;
    bool deferred = false; // STARTRENDER leaves the render running until complete()
    std::function<void(int x, int y, uint32_t tag)> trace; // every TSP shading call

    // Chip state
    uint32_t intstatus = 0, reads_after_pulse = 0;
    bool reset_high = false, pulsed = false, busy = false, tmem = false;
    int isp_prev = 0;           // ExpandInstruction()'s previous instruction class, kept across spans and renders
    uint8_t tile[32][32][3]{}; // on-chip tile buffer, what pixels without a write show

    // --- helpers ---
    void fail(const char* f, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0) {
        char s[256];
        snprintf(s, sizeof(s), f, static_cast<unsigned long long>(a), static_cast<unsigned long long>(b), static_cast<unsigned long long>(c));
        if (error) error(s);
    }
    static uint32_t le32(const uint8_t* p) { return p[0] | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }
    static float as_float(uint32_t w) {
        float f;
        memcpy(&f, &w, 4);
        return f;
    }
    static uint32_t as_u32(float f) {
        uint32_t w;
        memcpy(&w, &f, 4);
        return w;
    }

    // BAR 1 accesses of the CPU through the model: local memory only works once TMEM_SETUP is programmed
    void lmem_write(uint32_t off, const void* src, size_t n) {
        if (!tmem) fail("local memory write at %llx before TMEM_SETUP", off);
        if (uint64_t{off} + n > lmem.size()) return fail("local memory write at %llx beyond BAR 1", off);
        memcpy(&lmem[off], src, n);
    }
    uint32_t lmem_read32(uint32_t off) {
        if (!tmem) fail("local memory read at %llx before TMEM_SETUP", off);
        if (uint64_t{off} + 4 > lmem.size()) return fail("local memory read at %llx beyond BAR 1", off), 0;
        return le32(&lmem[off]);
    }

    // --- registers ---
    uint32_t read(uint32_t idx) {
        if (idx >= P::kRegsBytes / 4) return fail("register read %llx", idx), 0;
        ++reads_after_pulse;
        switch (idx) {
        case P::kId: return uint32_t{P::kPciVendor} << 16 | chip->pci_id;
        case P::kRevision: return chip->chip == P::Chip::kPcx2_003 ? 3u : 1u; // 002 board: 1, 003 inferred
        case P::kIntStatus: {
            const uint32_t v = intstatus;
            intstatus = 0;
            return v;
        }
        default: return reg[idx];
        }
    }
    bool known(uint32_t idx) const {
        if (idx <= P::kXClip) return idx != 0x009;
        if (idx >= P::kIeeeFp && idx <= P::kPowerDown) return idx != 0x01a;
        return (idx >= P::kFogTable && idx < P::kTlb + P::kTlbSlots) || (idx >= P::kDividerTable && idx < P::kDividerTable + P::kReciprocalEntries);
    }
    void write(uint32_t idx, uint32_t v) {
        if (idx >= P::kRegsBytes / 4 || !known(idx)) return fail("write %llx to unknown register %llx", v, idx);
        if (idx >= P::kIeeeFp && idx <= P::kPowerDown && !chip->pcx2_regs) return fail("PCX2 register %llx written on PCX1", idx);
        switch (idx) {
        case P::kId:
        case P::kRevision:
        case P::kIntStatus: return; // read only, INTSTATUS acknowledges by the read
        case P::kSoftReset:
            if (v & 1) reset_high = true;
            else if (reset_high) reset_high = false, pulsed = true, busy = false, reads_after_pulse = 0, intstatus |= 1;
            reg[idx] = v;
            return;
        case P::kStartRender: return start();
        case P::kTmemSetup:
            if (v != P::kTmem4M) fail("TMEM_SETUP %llx is not the 4 MiB SDRAM setup", v);
            tmem = true;
            reg[idx] = v;
            return;
        default: reg[idx] = v;
        }
    }
    bool irq() const { return (intstatus & reg[P::kIntMask]) != 0; }

    void start() {
        if (!chip->pcx2_regs) return fail("PCX1 not modelled");
        if (busy) return fail("STARTRENDER while a render runs");
        if (!tmem) fail("render before TMEM_SETUP");
        if (!pulsed) fail("STARTRENDER without the SOFTRESET pulse");
        else if (reads_after_pulse < reset_reads) fail("STARTRENDER %llu reads after the SOFTRESET pulse, %llu needed", reads_after_pulse, reset_reads);
        pulsed = false;
        if (stuck || deferred) return void(busy = true);
        render();
        ++renders;
        intstatus |= P::kIntEor;
    }
    void complete() { // the deferred render ends
        if (!busy || stuck) return;
        busy = false;
        render();
        ++renders;
        intstatus |= P::kIntEor;
    }

    // --- ISP: planes and the cell datapath (hwsabsim.c) ---
    struct Plane {
        int64_t a30, b30;
        int32_t c;
        uint8_t instr;
        uint32_t index;
        uint32_t raw[4];
    };
    struct Cell {
        int32_t I_depth, U_depth;
        uint32_t I_id, U_id;
        bool I_visib, I_forward, shad_temp, U_visib, U_shadow;
    };
    enum : uint8_t { kINop = 0, kILoad = 8, kIFurther = 4, kICloser = 2, kIInvisForw = 1 };
    enum : uint8_t { kUNop = 0, kULoad = 2, kUCloser = 3 };
    enum : uint8_t { kSNop = 0, kSCloser = 2, kSShadowFurther = 1, kSLightFurther = 3 };
    enum : int { kPrevNone = 0, kPrevShadForw = 1, kPrevLight = 2, kPrevShadow = 3, kPrevTrans = 6, kPrevDefRep = 7 };
    struct Wide {
        uint8_t i_load, u_load, test_shad;
        bool pvis, clear_uid, perp, mux;
    };

    static int32_t conv20_30(int32_t n) {
        int32_t m = n & 0x7fff;
        if (n & 0x8000) m = -m;
        return static_cast<int32_t>(static_cast<uint32_t>(m) << (n >> 16 & 0xf));
    }
    // Float to the sign magnitude 20 bit sabre float (Source/pto20b.h, no rounding)
    static int32_t pack20(float f) {
        const uint32_t w = as_u32(f);
        const int exp = int(w >> 23 & 0xff) - 102;
        int32_t m = int32_t((w & 0x7fffff) | 0x800000);
        if (exp >= 0) return (exp << 16) | (m >> 9) | int32_t(w >> 16 & 0x8000);
        if (exp < -15) return 0;
        m >>= -exp;
        m = (m + 0x100) >> 9;
        return m | int32_t(w >> 16 & 0x8000);
    }
    // ApproxRecip() of SLOW_FDIV (Source/sgl_mat2.h)
    static float approx_recip(float v) {
        uint32_t l = as_u32(v);
        const uint32_t e = ((253u << 23) - (l & (0xffu << 23))) & (0xffu << 23);
        l &= 0x807fffffu;
        l ^= 0x007fffffu;
        return as_float(l | e);
    }
    // x87 fisttp: out of range and NaN give the integer indefinite
    static int32_t trunc32(long double v) {
        if (!(v > -2147483649.0L && v < 2147483648.0L)) return INT32_MIN;
        return static_cast<int32_t>(v);
    }
    static int32_t trunc32(int64_t v) { return v < INT32_MIN || v > INT32_MAX ? INT32_MIN : static_cast<int32_t>(v); }

    Plane decode(const uint32_t* w, bool ieee, bool perp_scale) {
        Plane p{};
        memcpy(p.raw, w, sizeof(p.raw));
        int32_t A, B;
        if (ieee) {
            const float fa = as_float(w[0]), fb = as_float(w[1]), fc = as_float(w[2]);
            p.instr = w[3] & 0xf;
            p.index = w[3] >> P::kTagShift;
            if (chip->c_erratum && (w[2] & 0x7fffffffu) && std::fabs(fc) <= P::kCErratum)
                fail("plane C %llx in the PCX2_002 erratum range", w[2]);
            float m = 1.0f;
            const bool perp = p.instr == P::kForwPerp || p.instr == P::kTestShadPerp || p.instr == 0xa || p.instr == 0xc;
            // |C| + 2 * 1024 * (|A| + |B|) in x87 precision, rounded once to float as the simulator's call does
            if (perp && perp_scale)
                m = approx_recip(static_cast<float>(std::fabs(static_cast<long double>(fc)) +
                                                    (std::fabs(static_cast<long double>(fa)) + std::fabs(static_cast<long double>(fb))) * 2048.0L));
            A = pack20(fa * m);
            B = pack20(fb * m);
            p.c = trunc32(static_cast<long double>(fc) * 2147483648.0L * static_cast<long double>(m));
        } else {
            A = int32_t(w[0] & 0xfffff), B = int32_t(w[1] & 0xfffff);
            p.instr = w[0] >> 26 & 0xf;
            p.index = (w[0] >> 8 & 0x3f000) | w[1] >> 20;
            p.c = int32_t(w[2]);
        }
        p.a30 = conv20_30(A);
        p.b30 = conv20_30(B);
        return p;
    }

    static constexpr Wide wide(uint8_t i, uint8_t u, uint8_t s, bool pvis, bool clr, bool perp, bool mux) { return {i, u, s, pvis, clr, perp, mux}; }
    Wide expand(int instr, bool sec, bool flush) {
        if (flush) return wide(kINop, kUCloser, kSNop, true, false, false, true);
        int prev = kPrevNone;
        Wide w{};
        const uint8_t ufp = sec ? kULoad : kUCloser;
        switch (instr) {
        case 0x0: w = wide(kIFurther, kUNop, kSNop, true, false, false, false); break;
        case 0x8: w = wide(kILoad, ufp, kSNop, true, false, false, true); break;
        case 0x1: w = wide(kIFurther, kUNop, kSNop, false, false, false, false); break;
        case 0x9: w = wide(kILoad, ufp, kSNop, false, false, false, true); break;
        case 0x2: w = wide(kIFurther, kUNop, kSNop, false, false, true, false); break;
        case 0xa: w = wide(kILoad, ufp, kSNop, true, false, true, true); break;
        case 0x5: w = wide(kICloser, kUNop, kSNop, true, false, false, false); break;
        case 0x6: w = wide(kICloser, kUNop, kSNop, false, false, false, false); break;
        case 0x7: w = wide(kICloser, kUNop, kSNop, false, false, false, false), prev = kPrevDefRep; break;
        case 0x3: w = wide(kIFurther, kUNop, kSNop, true, false, false, false), prev = kPrevShadForw; break;
        case 0xb: w = wide(kILoad, ufp, kSNop, true, false, false, true), prev = kPrevShadForw; break;
        case 0x4: w = wide(kIFurther, kUNop, kSNop, false, false, true, false), prev = kPrevShadForw; break;
        case 0xc: w = wide(kILoad, ufp, kSNop, false, false, true, true), prev = kPrevShadForw; break;
        case 0xd: w = wide(kICloser, kUNop, kSNop, false, false, false, false), prev = kPrevShadow; break;
        case 0xe: w = wide(kICloser, kUNop, kSNop, false, false, false, false), prev = kPrevLight; break;
        default: w = wide(kINop, kUCloser, kSNop, true, false, false, true), prev = kPrevTrans; break; // begin_trans
        }
        switch (isp_prev) {
        case kPrevShadForw: w.test_shad = kSCloser, w.i_load = kILoad, w.mux = true; break;
        case kPrevShadow: w.test_shad = kSShadowFurther, w.u_load = kUNop; break;
        case kPrevLight: w.test_shad = kSLightFurther, w.u_load = kUNop; break;
        case kPrevTrans: w.clear_uid = true, w.u_load = kUNop; break;
        case kPrevDefRep: w.i_load = kIInvisForw; break;
        default: break;
        }
        isp_prev = prev;
        return w;
    }

    // SurfProcess(): U is loaded from the old I before I takes the plane
    static uint32_t surf(Cell& c, const Wide& w, int32_t C, uint32_t index, bool& shadow, int32_t& udepth) {
        if (w.clear_uid) c.U_id = 0;
        const int32_t mux = w.mux ? c.U_depth : C;
        const bool gte = c.I_depth >= mux, lte = c.I_depth <= mux;
        bool i_re = false, i_vis = c.I_visib, i_fwd = c.I_forward;
        switch (w.i_load) {
        case kILoad: i_re = true, i_fwd = true, i_vis = w.pvis; break;
        case kIFurther:
            if ((!w.perp && gte) || (w.perp && C < 0)) i_re = true, i_fwd = true, i_vis = w.pvis;
            break;
        case kICloser:
            if (!gte) i_re = true, i_fwd = false, i_vis = w.pvis;
            break;
        case kIInvisForw:
            if (!c.I_visib && c.I_forward) i_re = true, i_fwd = false, i_vis = w.pvis;
            break;
        default: break;
        }
        bool u_re = false, u_vis = c.U_visib;
        if (w.u_load == kULoad || (w.u_load == kUCloser && ((gte && c.I_visib) || !c.U_visib))) u_re = true, u_vis = c.I_visib;
        bool u_shad = false, shad_tmp = false;
        if (!u_re) switch (w.test_shad) {
            case kSNop: u_shad = c.U_shadow, shad_tmp = c.shad_temp; break;
            case kSCloser: u_shad = c.U_shadow, shad_tmp = !lte; break;
            case kSShadowFurther: u_shad = c.U_shadow || (lte && c.shad_temp), shad_tmp = c.shad_temp; break;
            default: u_shad = !((lte && c.shad_temp) || !c.U_shadow), shad_tmp = c.shad_temp; break;
            }
        c.U_visib = u_vis;
        c.U_shadow = u_shad;
        if (u_re) c.U_depth = c.I_depth, c.U_id = c.I_id;
        c.I_visib = i_vis;
        c.I_forward = i_fwd;
        c.shad_temp = shad_tmp;
        if (i_re) c.I_depth = C, c.I_id = index;
        shadow = c.U_shadow;
        udepth = c.U_depth;
        return c.U_id;
    }

    // --- TSP (texas.c) ---
    struct Rgba {
        uint8_t r, g, b, a;
    };
    struct Pf {
        int32_t m;
        int e;
    };
    uint32_t fog_table[P::kFogEntries]{};
    uint32_t camera = 0, fog_rgb = 0;
    bool tsp_bad = false;

    uint32_t param(uint32_t a) {
        if (a >= lmem.size() / 4) {
            if (!tsp_bad) fail("TSP read at dword %llx beyond local memory", a);
            tsp_bad = true;
            return 0;
        }
        return le32(&lmem[a * 4]);
    }
    uint16_t texel(uint32_t a) {
        if (a >= lmem.size() / 2) {
            if (!tsp_bad) fail("texture read at word %llx beyond local memory", a);
            tsp_bad = true;
            return 0;
        }
        const uint32_t w = le32(&lmem[(a >> 1) * 4]);
        return static_cast<uint16_t>(a & 1 ? w : w >> 16);
    }
    static int to_int(uint32_t x) { return static_cast<int16_t>(x & 0xffff); }
    static Pf to_pfloat(int32_t x) {
        Pf t{0, 0};
        const uint32_t mag = x < 0 ? 0u - static_cast<uint32_t>(x) : static_cast<uint32_t>(x);
        if (x) while ((uint64_t{1} << t.e) <= mag) ++t.e;
        t.m = static_cast<int32_t>(static_cast<uint32_t>(x) << (31 - std::min(t.e, 31))) >> 16; // the simulator loops forever from 2^30
        return t;
    }
    static int32_t ashift(int32_t x, int s) {
        if (s < 0) return s < -31 ? (x < 0 ? -1 : 0) : x >> -s;
        return s > 31 ? 0 : static_cast<int32_t>(static_cast<uint32_t>(x) << s);
    }
    static uint32_t twid(uint32_t x, uint32_t y) {
        uint32_t r = 0;
        for (int i = 0; i < 8; ++i) r |= (x >> i & 1) << (2 * i + 1) | (y >> i & 1) << (2 * i);
        return r;
    }
    // mapSize 0 = 256 x 256; MIP level whichMap below the top, the odd levels in the other bank
    static uint32_t address(int32_t u, int32_t v, uint32_t base, int map, int which, bool depth16, bool mip, int flip) {
        static constexpr uint32_t mask[4] = {0xff, 0x7f, 0x3f, 0x1f};
        if (map && flip) {
            if (((mask[map] + 1) & uint32_t(u)) && (flip & 2)) u = ~u;
            if (((mask[map] + 1) & uint32_t(v)) && (flip & 1)) v = ~v;
        }
        if (map == 0 && flip) {
            if ((128 & u) && (flip & 2)) u = ~u;
            if ((128 & v) && (flip & 1)) v = ~v;
        }
        const uint32_t uu = uint32_t(u) & mask[map], vv = uint32_t(v) & mask[map];
        if (!mip) return base + (depth16 ? twid(uu, vv) : twid(uu >> 1, vv));
        if ((map + which) & 1) base ^= P::kBigBankWords;
        return base + P::kMapOffset[8 - map - which] + twid(uu >> which, vv >> which);
    }
    Rgba colour(uint16_t raw, bool depth16, int which, bool c4444, bool a1555) const {
        Rgba p{};
        if (c4444) {
            p.b = raw & 0xf, p.g = raw >> 4 & 0xf, p.r = raw >> 8 & 0xf, p.a = uint8_t(raw >> 12);
            p.r = uint8_t(p.r << 1), p.g = uint8_t(p.g << 1), p.b = uint8_t(p.b << 1);
            p.r |= p.r >> 4, p.g |= p.g >> 4, p.b |= p.b >> 4;
        } else if (depth16) {
            p.r = raw >> 10 & 0x1f, p.g = raw >> 5 & 0x1f, p.b = raw & 0x1f;
            p.a = a1555 && (raw & 0x8000) ? 15 : 0; // PCX2_003 1555: bit 15 set is transparent (polarity inferred)
        } else {
            if (which == 0) raw >>= 8;
            p.r = uint8_t(raw & 0xe0), p.g = uint8_t((raw << 3) & 0xe0), p.b = uint8_t((raw << 6) & 0xc0);
            if (p.b & 0x80) p.b |= 0x3f;
            if (p.g & 0x80) p.g |= 0x1f;
            if (p.r & 0x80) p.r |= 0x1f;
            p.r >>= 3, p.g >>= 3, p.b >>= 3;
        }
        return p;
    }
    static uint8_t lerp5(uint8_t a, uint8_t b, int f) { return uint8_t((a << 3) + 4 + ((b - a) * f >> 2)); }
    static uint8_t lerpa(uint8_t a, uint8_t b, int f) { return uint8_t(a + ((b - a) * f >> 5)); }
    Rgba bilerp(const Rgba& t, const Rgba& u1, const Rgba& v1, const Rgba& uv, int uf, int vf) {
        const Rgba ab{lerp5(t.r, u1.r, uf), lerp5(t.g, u1.g, uf), lerp5(t.b, u1.b, uf), lerpa(t.a, u1.a, uf)};
        const Rgba cd{lerp5(v1.r, uv.r, uf), lerp5(v1.g, uv.g, uf), lerp5(v1.b, uv.b, uf), lerpa(v1.a, uv.a, uf)};
        return {uint8_t(((cd.r - ab.r) * vf >> 5) + ab.r), uint8_t(((cd.g - ab.g) * vf >> 5) + ab.g), uint8_t(((cd.b - ab.b) * vf >> 5) + ab.b),
                uint8_t(((cd.a - ab.a) * vf >> 5) + ab.a)};
    }

    // TexturePixel(): perspective divide, MIP level, bilinear in one level or (board, BILINEAR 3) point samples of two levels
    Rgba texture(int x, int y, const uint32_t* w, uint32_t ctrl, bool bilinear) {
        const int a = to_int(w[5]), b = to_int(w[5] >> 16), c = to_int(w[4]), d = to_int(w[7]), e = to_int(w[7] >> 16), f = to_int(w[6]);
        const int p = to_int(w[3]), q = to_int(w[3] >> 16), r = to_int(w[2]);
        const int exp = int(ctrl >> 18 & 0xf), gtrans = int(ctrl >> 13 & 0xf), flip = int(ctrl >> 11 & 3);
        const uint32_t base = (w[4] >> 16) | (w[6] & 0xff0000);
        int map = int(w[6] >> P::kTexSizeShift & 3);
        const bool depth16 = w[6] & P::kTex16Bit, mip = w[6] & P::kTexMipmapped, c4444 = w[6] & P::kTex4444;
        const bool a1555 = chip->tex_1555_444 && (ctrl & P::kTspTrans);
        const int pm = int(w[2] >> 24), pe = int(w[2] >> 18 & 0x3f);
        const int32_t abc = a * x + b * y + c * int(camera), def = d * x + e * y + f * int(camera), pqr = p * x + q * y + r * int(camera);

        Pf bot = to_pfloat(pqr);
        bot.m >>= 1;
        bot.m = bot.m > 0 ? 0x8000000 / bot.m : 0x4000;
        const bool p2 = bot.m == 0x4000;
        if (p2) bot.m = 0x2000;
        const int sub = p2 ? 13 : 14;
        Pf top = to_pfloat(abc);
        top.e += exp;
        int32_t u = (top.m * bot.m) >> 14;
        int shift = top.e - (bot.e + sub);
        int uf = ashift(u, shift + 5) & 8191;
        u = ashift(u, shift) & 255;
        top = to_pfloat(def);
        top.e += exp;
        int32_t v = (top.m * bot.m) >> 14;
        shift = top.e - (bot.e + sub);
        int vf = ashift(v, shift + 5) & 8191;
        v = ashift(v, shift) & 255;

        bot.m >>= 6;
        bot.m = bot.m * bot.m;
        if (p2) bot.e--;
        if (bot.m & 0x8000) bot.e = bot.e * 2, bot.m >>= 8;
        else bot.e = bot.e * 2 + 1, bot.m >>= 7;
        bot.m = bot.m * pm;
        if (bot.m & 0x8000) bot.e = pe - (bot.e - 2), bot.m >>= 8;
        else bot.e = pe - (bot.e - 1), bot.m >>= 7;
        bot.e = bot.e < 0 ? 0 : bot.e > 15 ? 15 : bot.e;

        map = 3 - map;
        auto at = [&](int32_t uu, int32_t vv, int m, int which, int pix) { return colour(texel(address(uu, vv, base, m, which, depth16, mip, flip)), depth16, pix, c4444, a1555); };
        auto up = [](Rgba t) { return Rgba{uint8_t((t.r << 3) + 4), uint8_t((t.g << 3) + 4), uint8_t((t.b << 3) + 4), t.a}; };
        Rgba t;
        if (bot.e < 1 || !mip || !depth16) {
            t = at(u, v, map, 0, u & 1);
            if (bilinear)
                t = bilerp(t, at((u + 1) & 255, v, map, 0, (u + 1) & 1), at(u, (v + 1) & 255, map, 0, u & 1), at((u + 1) & 255, (v + 1) & 255, map, 0, (u + 1) & 1),
                           uf & 31, vf & 31);
            else
                t = up(t);
        } else if (map + bot.e > 8) {
            t = up(at(u, v, 0, 8, 0));
        } else if (bilinear) {
            const int k = bot.e - 1, inc = 1 << k;
            uf = (uf >> k) & 31, vf = (vf >> k) & 31;
            t = bilerp(at(u, v, map, k, u & 1), at((u + inc) & 255, v, map, k, u & 1), at(u, (v + inc) & 255, map, k, u & 1),
                       at((u + inc) & 255, (v + inc) & 255, map, k, u & 1), uf, vf);
        } else {
            // the simulator's disabled PCX1 style path: nearest texel of the two levels around the LOD, blended by its mantissa
            const Rgba hi = at(u, v, map, bot.e - 1, 0), lo = at(u, v, map, bot.e, 0);
            const int fm = (bot.m & 0x7f) >> 2;
            t = Rgba{uint8_t((hi.r << 3) + ((fm * (lo.r - hi.r)) >> 2) + 4), uint8_t((hi.g << 3) + ((fm * (lo.g - hi.g)) >> 2) + 4),
                     uint8_t((hi.b << 3) + ((fm * (lo.b - hi.b)) >> 2) + 4), lo.a};
        }
        t.a = uint8_t(t.a + gtrans > 15 ? 15 : t.a + gtrans);
        return t;
    }

    static Rgba rgb555(uint32_t v) { return {uint8_t(((v >> 10 & 0x1f) << 3) + 4), uint8_t(((v >> 5 & 0x1f) << 3) + 4), uint8_t(((v & 0x1f) << 3) + 4), 0}; }
    static uint8_t sat(int v, int m) { return uint8_t(v > m ? m : v); }

    // Texas(): one pixel, px is the tile buffer RGB
    void shade(int x, int y, uint32_t a, bool shadow, int fog, uint8_t* px) {
        if (trace) trace(x, y, a >> 1);
        const uint32_t ctrl = param(a);
        const bool smooth = ctrl & P::kTspSmooth, lit = (ctrl & P::kTspShadow) && !shadow;
        if ((ctrl & (P::kTspBlendOneSrc | P::kTspBlendOneDst)) && !chip->blend_factors) fail("TSP blend factor bits %llx on PCX2_002", ctrl);
        if ((ctrl & P::kTspBilinear) && !chip->surface_bilinear) fail("TSP per surface bilinear bit on a chip without it");
        Rgba base{}, col{};
        int xo = 0, yo = 0;
        uint32_t inc = a;
        if (smooth) {
            xo = to_int(param(a + 1) >> 16), yo = to_int(param(a + 1));
        } else {
            base = {uint8_t(ctrl), uint8_t(param(a + 1) >> 24), uint8_t(param(a + 1) >> 16), 0};
            if (lit) {
                const Rgba s = rgb555(param(a + 1) & 0xffff);
                base = {sat(base.r + s.r, 255), sat(base.g + s.g, 255), sat(base.b + s.b, 255), 0};
            }
        }
        if (ctrl & P::kTspTexture) {
            uint32_t w[8];
            for (uint32_t i = 0; i < 8; ++i) w[i] = param(a + i);
            const bool bilinear = (reg[P::kBilinear] & 3) != P::kFilterPoint || (chip->surface_bilinear && (ctrl & P::kTspBilinear));
            col = texture(x, y, w, ctrl, bilinear);
            if (!smooth) col.r = uint8_t(col.r * base.r >> 8), col.g = uint8_t(col.g * base.g >> 8), col.b = uint8_t(col.b * base.b >> 8);
            inc += 8;
        } else {
            col = base;
            inc += 2;
        }
        if (smooth) {
            auto ramp = [&](uint32_t at) {
                const int t0 = to_int(param(at)), t1 = to_int(param(at + 1) >> 16), t2 = to_int(param(at + 1));
                int32_t fr = (t0 << 2) + t1 * (y - yo) + t2 * (x - xo);
                fr = fr < 0 ? 0 : fr > 0x10000 ? 0x10000 : fr;
                fr >>= 8;
                const uint32_t c = param(at) >> 16;
                const int k = fr == 0x100 ? 4 : 0;
                return Rgba{uint8_t(((c >> 10 & 0x1f) * fr >> 5) + k), uint8_t(((c >> 5 & 0x1f) * fr >> 5) + k), uint8_t(((c & 0x1f) * fr >> 5) + k), 0};
            };
            Rgba h = ramp(inc);
            inc += 2;
            if (lit) {
                const Rgba s = ramp(inc);
                h = {sat(s.r + h.r, 255), sat(s.g + h.g, 255), sat(s.b + h.b, 255), 0};
                inc += 2;
            }
            if (!(ctrl & P::kTspTexture)) col = {h.r, h.g, h.b, 0};
            else col.r = uint8_t(col.r * h.r >> 8), col.g = uint8_t(col.g * h.g >> 8), col.b = uint8_t(col.b * h.b >> 8);
        }
        if (ctrl & P::kTspFlatHighlight) {
            const uint32_t hw = param(inc);
            Rgba h{uint8_t(hw >> 26 & 0x1f), uint8_t(hw >> 21 & 0x1f), uint8_t(hw >> 16 & 0x1f), 0};
            if (lit) h = {sat(h.r + (hw >> 10 & 0x1f), 31), sat(h.g + (hw >> 5 & 0x1f), 31), sat(h.b + (hw & 0x1f), 31), 0};
            col.r = sat(col.r + (h.r << 3), 255), col.g = sat(col.g + (h.g << 3), 255), col.b = sat(col.b + (h.b << 3), 255);
        }
        if (!(ctrl & P::kTspDisableFog)) {
            col.r = uint8_t(((int(fog_rgb >> 16 & 0xff) - col.r) * fog >> 8) + col.r);
            col.g = uint8_t(((int(fog_rgb >> 8 & 0xff) - col.g) * fog >> 8) + col.g);
            col.b = uint8_t(((int(fog_rgb & 0xff) - col.b) * fog >> 8) + col.b);
        }
        if (ctrl & P::kTspTrans) {
            const int A = col.a == 15 ? 16 : col.a;
            // PCX2_003: bit 25 source factor 1, bit 27 destination factor 1 (vendor dtri.c, untested), saturating
            const bool f = chip->blend_factors;
            const int sf = f && (ctrl & P::kTspBlendOneSrc) ? 16 : 16 - A, df = f && (ctrl & P::kTspBlendOneDst) ? 16 : A;
            for (int i = 0; i < 3; ++i) px[i] = sat((px[i] * df >> 4) + ((sf * (&col.r)[i]) >> 4), 255);
            return;
        }
        px[0] = col.r, px[1] = col.g, px[2] = col.b;
    }

    int fog_factor(int32_t depth, uint32_t amount) const {
        const int32_t i = depth >> amount, oct = i >> 7;
        return int(fog_table[i & 0x7f] & 0xff) >> ((oct > 8 ? 9 : oct) & 31);
    }

    // --- bus mastering through the TLB ---
    std::vector<uint8_t*> page;
    std::vector<bool> page_tried;
    uint32_t page_shift = P::kTlbPageShift;
    bool tlb_word(uint32_t off, uint32_t& w) {
        const uint32_t slot = off >> page_shift;
        if (slot >= P::kTlbSlots) return fail("ISP read at TLB space offset %llx beyond the TLB", off), false;
        if (!page_tried[slot]) {
            page_tried[slot] = true;
            const uint64_t bus = uint64_t{reg[P::kTlb + slot]} << 12;
            if ((bus >> 24) != (reg[P::kPageCtrl] & 0xff)) fail("TLB slot %llu at %llx outside the 16 MiB window of PAGE_CTRL %llx", slot, bus, reg[P::kPageCtrl]);
            if (bus & ((1u << page_shift) - 1)) fail("TLB slot %llu at %llx not page aligned", slot, bus);
            page[slot] = host ? host(bus, 1u << page_shift) : nullptr;
            if (!page[slot]) fail("master abort reading TLB slot %llu at %llx", slot, bus);
        }
        if (!page[slot]) return false;
        w = le32(page[slot] + (off & ((1u << page_shift) - 1)));
        return true;
    }

    // --- the render ---
    struct Obj {
        uint32_t word, n, first; // first: index into the region's planes
    };
    struct Region {
        uint32_t hdr, at;
        std::vector<uint32_t> obj;
    };

    void render() {
        tsp_bad = false;
        const uint32_t pm = reg[P::kPackMode];
        if (pm & ~(P::kFmtMask | P::kPackDither)) fail("PACKMODE %llx: swap bits not modelled", pm);
        const uint32_t fmt = pm & P::kFmtMask, bpp = fmt == P::kFmt8888 ? 4 : fmt == P::kFmt888 ? 3 : 2;
        const uint32_t sof = reg[P::kSofAddr], stride = reg[P::kLStride], xc = reg[P::kXClip];
        if (sof & 3) fail("SOFADDR %llx not 32 bit aligned", sof);
        if (stride & 3) fail("LSTRIDE %llx not a multiple of 4", stride);
        if (xc & ~(0x3ffu | P::kXClipLeftEn | 0x3ffu << 16 | P::kXClipRightEn)) fail("XCLIP %llx: unknown bits", xc);
        if ((xc & P::kXClipLeftEn) && (xc & P::kXClipRightEn) && (xc >> 16 & 0x3ff) < (xc & 0x3ff)) fail("XCLIP %llx: right edge left of the left edge", xc);
        const uint32_t clip0 = xc & P::kXClipLeftEn ? xc & 0x3ff : 0, clip1 = xc & P::kXClipRightEn ? xc >> 16 & 0x3ff : P::kMaxDim;
        const uint32_t ieee = reg[P::kIeeeFp], wpp = ieee & 1 ? 4 : 3;
        if ((reg[P::kBilinear] & 3) == 2) fail("BILINEAR filter mode 2 is reserved");
        if (reg[P::kFastFog] & 0x100) fail("FASTFOG %llx not modelled", reg[P::kFastFog]);
        if (reg[P::kPrecBase]) fail("PREC_BASE %llx not modelled (TSP tags absolute)", reg[P::kPrecBase]);
        if (reg[P::kFogAmount] > P::kFogAmountMax) fail("FOGAMOUNT %llx", reg[P::kFogAmount]);
        if (reg[P::kFogCol] & ~P::kFogColMask) fail("FOGCOL %llx", reg[P::kFogCol]);
        if (reg[P::kCamera] > P::kCameraMax) fail("CAMERA %llx", reg[P::kCamera]);
        if (reg[P::kDividerTable] != 0x7fffffffu || reg[P::kDividerTable + 3] != 0xfe0) fail("reciprocal table not uploaded");
        const uint32_t amount = reg[P::kFogAmount] & 31;
        camera = reg[P::kCamera] & 0x3ff;
        fog_rgb = reg[P::kFogCol] & 0xffffff;
        for (uint32_t i = 0; i < P::kFogEntries; ++i) fog_table[i] = reg[P::kFogTable + i];
        const uint32_t pmask = reg[P::kPageCtrl] >> 8 & 3;
        if (pmask == 2) fail("PAGE_CTRL %llx: page size mask", reg[P::kPageCtrl]);
        page_shift = 12 + (pmask == 3 ? 2 : pmask);
        page.assign(P::kTlbSlots, nullptr);
        page_tried.assign(P::kTlbSlots, false);
        const uint32_t oo = reg[P::kObjectOffset];
        if (!(oo & P::kObjectTlb)) return fail("OBJECT_OFFSET %llx without the TLB bit", oo);
        if (oo & 2) fail("OBJECT_OFFSET %llx not dword aligned", oo);
        const uint32_t ooff = oo & ~3u, isp_base = reg[P::kIspBase] * 4;

        // Region stream: header, objects, ..., an object with bit 31 last
        std::vector<Region> regs;
        uint32_t w = 0, at = 0;
        if (!tlb_word(ooff, w)) return;
        if (!(w & P::kRegHeader)) return fail("region stream at %llx does not start with a tile header (%llx)", ooff, w);
        for (bool done = false; !done;) {
            Region r{w, at, {}};
            if (w & P::kRegLast) fail("tile header %llx with bit 31", w);
            if (P::hdr_xpos(w) + P::hdr_xsize(w) >= P::kCells || P::hdr_ypos(w) + P::hdr_ysize(w) >= P::kMaxDim)
                fail("tile header %llx outside the 1024 x 1024 window", w);
            for (;;) {
                if (ooff + 4ull * ++at >= P::kTlbSpace || !tlb_word(ooff + 4 * at, w))
                    return fail("region stream without a last object pointer (bit 31)");
                if (w & P::kRegHeader) break;
                if (w & P::kRegLink) return fail("object pointer %llx with the link bit 29", w);
                r.obj.push_back(w);
                if (w & P::kRegLast) {
                    done = true;
                    break;
                }
            }
            if (r.obj.empty()) fail("tile header %llx without objects", r.hdr);
            regs.push_back(std::move(r));
        }

        sec_obj = first_obj = false;
        memset(uid, 0, sizeof(uid)), memset(shad, 0, sizeof(shad)), memset(ud, 0, sizeof(ud));
        std::vector<Plane> pl;
        std::vector<Obj> objs;
        for (const Region& r : regs) {
            pl.clear(), objs.clear();
            if (!load_region(r, wpp, ieee, ooff, isp_base, pl, objs)) continue;
            render_region(r, pl, objs, fmt, bpp, sof, stride, clip0, clip1, amount);
        }
    }

    bool sec_obj = false, first_obj = false;
    uint32_t uid[32]{}; // the ISP's per cell output: U id, shadow, U depth
    bool shad[32]{};
    int32_t ud[32]{};
    static bool fp(uint8_t i) { return i >= P::kForwVisibFp && i <= 0xc; }

    // Planes of all objects of a tile, and the per tile rules of the vendor's region generator
    bool load_region(const Region& r, uint32_t wpp, uint32_t ieee, uint32_t ooff, uint32_t isp_base, std::vector<Plane>& pl, std::vector<Obj>& objs) {
        ++tiles;
        for (uint32_t ow : r.obj) {
            const uint32_t n = ow >> P::kObjPlanesShift & P::kObjPlanesMask, adr = ow & P::kObjAddrMask;
            ++objects;
            planes += n;
            if (!n) fail("object pointer %llx without planes", ow);
            if ((uint64_t{adr} + uint64_t{n} * wpp) * 4 > ooff) fail("object pointer %llx past the plane area (OBJECT_OFFSET %llx)", ow, ooff);
            objs.push_back({ow, n, uint32_t(pl.size())});
            for (uint32_t k = 0; k < n; ++k) {
                uint32_t pw[4]{};
                for (uint32_t i = 0; i < wpp; ++i)
                    if (!tlb_word((adr + k * wpp + i) * 4, pw[i])) return false;
                pl.push_back(decode(pw, ieee & 1, ieee & 2));
            }
        }
        const uint32_t total = uint32_t(pl.size());
        if (total < chip->min_planes || total > chip->max_planes) fail("tile %llx: %llu planes outside the chip's per tile range", r.hdr, total);
        auto flat1 = [&](const Obj& o) { return o.n == 1 && pl[o.first].instr == P::kForwVisibFp; };
        if (!objs.empty() && !flat1(objs[0])) fail("tile %llx does not start with a background object", r.hdr);
        uint32_t count = 0, opaque = 0;
        bool trans = false, any_trans = false;
        for (size_t i = 0; i < objs.size(); ++i) {
            const Obj& o = objs[i];
            count += o.n;
            if (o.n && !fp(pl[o.first].instr) && pl[o.first].instr != P::kBeginTrans)
                fail("object %llx does not start with a first plane (instruction %llx)", o.word, pl[o.first].instr);
            const bool end = i + 1 == objs.size() || (objs[i + 1].n && pl[objs[i + 1].first].instr == P::kBeginTrans);
            if (!end) continue;
            if (!flat1(o)) fail("tile %llx: pass ends without a flush object (%llx)", r.hdr, o.word);
            if (count == 0x200 || count == 0x201) fail("tile %llx: flush plane at plane %llu is lost (512 / 513 erratum)", r.hdr, count);
            if (!trans) opaque = count;
            trans = i + 1 < objs.size();
            any_trans |= trans;
        }
        if (any_trans && opaque < 1024 && total > 1024) fail("tile %llx: translucent passes cross the 1024 plane cache boundary (vignetting)", r.hdr);
        // Planes beyond the on-chip cache spill to local memory at ISP_BASE
        if (total > 1024) {
            if (uint64_t{isp_base} + chip->ooc_bytes > lmem.size()) fail("ISP_BASE %llx: out of cache area beyond local memory", isp_base);
            else
                for (uint32_t j = 1024; j < total; ++j) memcpy(&lmem[isp_base + (j - 1024) * 16], pl[j].raw, 16);
        }
        return true;
    }

    void render_region(const Region& r, const std::vector<Plane>& pl, const std::vector<Obj>& objs, uint32_t fmt, uint32_t bpp, uint32_t sof, uint32_t stride,
                       uint32_t clip0, uint32_t clip1, uint32_t amount) {
        const int x0 = int(P::hdr_xpos(r.hdr)) * 32, y0 = int(P::hdr_ypos(r.hdr)), w = (int(P::hdr_xsize(r.hdr)) + 1) * 32, h = int(P::hdr_ysize(r.hdr)) + 1;
        std::vector<uint8_t> buf(size_t(w) * h * 3);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) memcpy(&buf[(size_t(y) * w + x) * 3], tile[y & 31][x & 31], 3);
        Cell cell[32];
        auto shade_span = [&](int xs, int y) {
            for (int cl = 0; cl < 32; ++cl) {
                uint32_t id = uid[cl];
                if (!id) continue;
                if (id > P::kTagMask) fail("pixel %llu,%llu shaded with TSP tag %llx beyond 2 MiB", uint64_t(xs + cl), uint64_t(y), id), id &= P::kTagMask;
                shade(xs + cl, y, id << 1, shad[cl], fog_factor(ud[cl], amount) & 0xff, &buf[(size_t(y - y0) * w + xs - x0 + cl) * 3]);
            }
        };
        for (int y = y0; y < y0 + h; ++y)
            for (int xs = x0; xs < x0 + w; xs += 32) {
                memset(cell, 0, sizeof(cell));
                bool none_yet = true;
                for (size_t oi = 0; oi < objs.size(); ++oi) {
                    const Obj& o = objs[oi];
                    bool trans = false;
                    int instr = 0;
                    for (uint32_t k = 0; k < o.n; ++k) {
                        const Plane& p = pl[o.first + k];
                        instr = p.instr;
                        if (instr == P::kForwVisibFp || instr == P::kForwInvisFp || instr == P::kTestShadForwFp) {
                            if (none_yet) sec_obj = false, first_obj = true, none_yet = false;
                            else if (first_obj && !sec_obj) first_obj = false, sec_obj = true;
                            else sec_obj = false;
                        }
                        if (!trans) {
                            const Wide wi = expand(instr, sec_obj, false);
                            int64_t c40 = p.a30 * xs + p.b30 * y + int64_t{p.c} * 256;
                            for (int cl = 0; cl < 32; ++cl, c40 += p.a30) uid[cl] = surf(cell[cl], wi, trunc32(c40 / 256), p.index, shad[cl], ud[cl]);
                        }
                        if (instr == P::kBeginTrans) trans = true;
                    }
                    if (trans) shade_span(xs, y);
                    if (oi + 1 == objs.size()) {
                        if (sim_flush) {
                            const Wide wi = expand(instr, false, true);
                            for (int cl = 0; cl < 32; ++cl) uid[cl] = surf(cell[cl], wi, 0, 0, shad[cl], ud[cl]);
                        }
                        shade_span(xs, y);
                    }
                }
            }
        // Tile out: the XCLIP columns pixel exact, also inside a 32 bit word (board: 151 wide 565 window, nothing outside)
        const uint32_t b0 = std::max<uint32_t>(clip0, uint32_t(x0)) * bpp, b1 = std::min<uint32_t>(clip1, uint32_t(x0 + w)) * bpp;
        std::vector<uint8_t> row(size_t(w) * bpp);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const uint8_t* c = &buf[(size_t(y) * w + x) * 3];
                uint8_t* o = &row[size_t(x) * bpp];
                if (bpp >= 3) {
                    o[0] = c[2], o[1] = c[1], o[2] = c[0];
                    if (bpp == 4) o[3] = 0;
                } else {
                    const uint32_t v = fmt == P::kFmt565 ? uint32_t(c[0] >> 3) << 11 | uint32_t(c[1] >> 2) << 5 | c[2] >> 3
                                                         : uint32_t(c[0] >> 3) << 10 | uint32_t(c[1] >> 3) << 5 | c[2] >> 3;
                    o[0] = uint8_t(v), o[1] = uint8_t(v >> 8);
                }
                memcpy(tile[y & 31][x & 31], c, 3);
            }
            if (b1 <= b0) continue;
            const uint64_t bus = uint64_t{sof} + uint64_t(y0 + y) * stride + b0;
            uint8_t* dst = host ? host(bus, b1 - b0) : nullptr;
            if (!dst) {
                fail("master abort writing the target at %llx", bus);
                continue;
            }
            memcpy(dst, &row[b0 - uint32_t(x0) * bpp], b1 - b0);
            pixels += (b1 - b0) / bpp;
        }
    }
};

} // namespace emu
