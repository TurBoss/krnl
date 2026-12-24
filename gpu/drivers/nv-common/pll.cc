// NVIDIA NV30 to Fermi PLLs: VBIOS limits, NV04 two-stage and GT215 fractional coefficient search, programming
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Follows nouveau nvkm/subdev/bios/pll.c, clk/{pllnv04,pllgt215}.c and devinit/{nv04,nv50,gt215,gf100}.c pll_set.

#include "drivers/nv-common/pll.h"

namespace fb::nv {
namespace {

struct MapEntry {
    uint8_t type;
    uint32_t reg;
};

// nv50_pll_mapping / g84_pll_mapping; the 0x03 and 0x40-0x42 types are unnamed in nouveau.
constexpr MapEntry kMapNv50[] = {{kPllCore, 0x004028},   {kPllShader, 0x004020}, {0x03, 0x004000},
                                 {kPllMemory, 0x004008}, {0x40, 0x00e810},       {0x41, 0x00e818},
                                 {0x42, 0x00e824},       {kPllVpll0, 0x614100},  {kPllVpll1, 0x614900}};
constexpr MapEntry kMapG84[] = {{kPllCore, 0x004028}, {kPllShader, 0x004020}, {kPllMemory, 0x004008},
                                {kPllVdec, 0x004030}, {0x41, 0x00e818},       {kPllVpll0, 0x614100},
                                {kPllVpll1, 0x614900}};
// nv04_pll_mapping (NV04 to NV3x) and nv40_pll_mapping
constexpr MapEntry kMapNv04[] = {{kPllCore, 0x680500}, {kPllMemory, 0x680504}, {kPllVpll0, 0x680508}, {kPllVpll1, 0x680520}};
constexpr MapEntry kMapNv40[] = {{kPllCore, 0x004000}, {kPllMemory, 0x004020}, {kPllVpll0, 0x680508}, {kPllVpll1, 0x680520}};

template <size_t N> constexpr size_t count(const MapEntry (&)[N]) { return N; }

int iabs(int v) { return v < 0 ? -v : v; }

uint32_t limits_table(const Bios& b, uint8_t& ver, uint8_t& hdr, uint8_t& cnt, uint8_t& len) {
    BitEntry c;
    if (!bit_entry(b, 'C', c)) return 0;
    uint32_t t = 0;
    if (c.version == 1 && c.length >= 10) t = b.rd16(c.offset + 8);
    if (c.version == 2 && c.length >= 4) t = b.rd32(c.offset);
    if (!t) return 0;
    ver = b.rd8(t), hdr = b.rd8(t + 1), len = b.rd8(t + 2), cnt = b.rd8(t + 3);
    return t;
}

// pll_map_type() / pll_map_reg(): the limits entry for a PLL type or register.
uint32_t find_entry(const Bios& b, PllMap map, uint32_t id, uint32_t& type, uint32_t& reg, uint8_t& ver,
                    uint8_t& len) {
    uint8_t hdr = 0, cnt = 0;
    const uint32_t t = limits_table(b, ver, hdr, cnt, len);
    if (!t) return 0;
    const bool by_type = id < 0x100;
    if (ver >= 0x30) {
        for (uint32_t i = 0, e = t + hdr; i < cnt; ++i, e += len) {
            if (by_type ? b.rd8(e) != id : b.rd32(e + 3) != id) continue;
            type = b.rd8(e);
            reg = by_type ? (ver < 0x50 ? b.rd32(e + 3) : 0) : id;
            return e;
        }
        return 0;
    }
    const MapEntry* m = nullptr;
    size_t n = 0;
    switch (map) {
    case PllMap::kNv04: m = kMapNv04, n = count(kMapNv04); break;
    case PllMap::kNv40: m = kMapNv40, n = count(kMapNv40); break;
    case PllMap::kNv50: m = kMapNv50, n = count(kMapNv50); break;
    case PllMap::kG84: m = kMapG84, n = count(kMapG84); break;
    case PllMap::kNone: break;
    }
    for (size_t k = 0; k < n; ++k) {
        if (by_type ? m[k].type != id : m[k].reg != id) continue;
        type = m[k].type, reg = m[k].reg;
        if (ver < 0x20) return t + 1; // versions 0x10/0x11: one entry for all PLLs
        for (uint32_t i = 0, e = t + hdr; i < cnt; ++i, e += len)
            if (b.rd32(e) == reg) return e;
        return t + hdr; // nouveau falls back to the first entry
    }
    return 0;
}

// getMNP_single()
uint32_t mnp_single(const PllLimits& l, uint8_t chip, uint8_t major, int clk, PllCoef& c) {
    int minvco = static_cast<int>(l.vco1.min), maxvco = static_cast<int>(l.vco1.max);
    const int minM = l.vco1.min_m, minN = l.vco1.min_n, maxN = l.vco1.max_n;
    int maxM = l.vco1.max_m;
    const int minU = static_cast<int>(l.vco1.in_min), maxU = static_cast<int>(l.vco1.in_max);
    const int minP = l.min_p, maxP = l.max_p_usable, crystal = static_cast<int>(l.refclk);
    int bestdelta = 0x7fffffff, bestclk = 0;
    if (major < 0x60) {
        if (chip < 0x17 || chip == 0x1a || chip == 0x20) {
            if (clk > 250000) maxM = 6;
            if (clk > 340000) maxM = 2;
        } else if (chip < 0x40) {
            if (clk > 150000) maxM = 6;
            if (clk > 200000) maxM = 4;
            if (clk > 340000) maxM = 2;
        }
    }
    if (clk * (1 << maxP) < minvco) {
        minvco = clk * maxP;
        maxvco = minvco * 2;
    }
    if (clk + clk / 200 > maxvco) maxvco = clk + clk / 200;
    for (int thisP = minP; thisP <= maxP; ++thisP) {
        const int P = 1 << thisP, clkP = clk * P;
        if (clkP < minvco) continue;
        if (clkP > maxvco) return static_cast<uint32_t>(bestclk);
        for (int M = minM; M <= maxM; ++M) {
            if (crystal / M < minU) return static_cast<uint32_t>(bestclk);
            if (crystal / M > maxU) continue;
            const int N = (clkP * M + crystal / 2) / crystal;
            if (N < minN) continue;
            if (N > maxN) break;
            const int calc = ((N * crystal + P / 2) / P + M / 2) / M;
            const int delta = iabs(calc - clk);
            if (delta < bestdelta) {
                bestdelta = delta, bestclk = calc;
                c.n = N, c.m = M, c.p = thisP, c.n2 = c.m2 = 1;
                if (!delta) return static_cast<uint32_t>(bestclk);
            }
        }
    }
    return static_cast<uint32_t>(bestclk);
}

// getMNP_double()
uint32_t mnp_double(const PllLimits& l, uint8_t chip, int clk, PllCoef& c) {
    const int minvco1 = static_cast<int>(l.vco1.min), maxvco1 = static_cast<int>(l.vco1.max);
    const int minvco2 = static_cast<int>(l.vco2.min);
    int maxvco2 = static_cast<int>(l.vco2.max);
    const int minU1 = static_cast<int>(l.vco1.in_min), minU2 = static_cast<int>(l.vco2.in_min);
    const int maxU1 = static_cast<int>(l.vco1.in_max), maxU2 = static_cast<int>(l.vco2.in_max);
    const int minM1 = l.vco1.min_m, maxM1 = l.vco1.max_m, minN1 = l.vco1.min_n, maxN1 = l.vco1.max_n;
    const int minM2 = l.vco2.min_m, maxM2 = l.vco2.max_m, minN2 = l.vco2.min_n, maxN2 = l.vco2.max_n;
    const int maxlog2P = l.max_p_usable, crystal = static_cast<int>(l.refclk);
    const bool fixedgain2 = minM2 == maxM2 && minN2 == maxN2;
    int bestdelta = 0x7fffffff, bestclk = 0;

    const int vco2 = (maxvco2 - maxvco2 / 200) / 2;
    int log2P = 0;
    while (clk && log2P < maxlog2P && clk <= (vco2 >> log2P)) ++log2P;
    const int clkP = clk << log2P;
    if (maxvco2 < clk + clk / 200) maxvco2 = clk + clk / 200;

    for (int M1 = minM1; M1 <= maxM1; ++M1) {
        if (crystal / M1 < minU1) return static_cast<uint32_t>(bestclk);
        if (crystal / M1 > maxU1) continue;
        for (int N1 = minN1; N1 <= maxN1; ++N1) {
            const int calc1 = crystal * N1 / M1;
            if (calc1 < minvco1) continue;
            if (calc1 > maxvco1) break;
            for (int M2 = minM2; M2 <= maxM2; ++M2) {
                if (calc1 / M2 < minU2) break;
                if (calc1 / M2 > maxU2) continue;
                const int N2 = (clkP * M2 + calc1 / 2) / calc1;
                if (N2 < minN2) continue;
                if (N2 > maxN2) break;
                int calc2 = calc1;
                if (!fixedgain2) {
                    if (chip < 0x60 && (N2 / M2 < 4 || N2 / M2 > 10)) continue;
                    calc2 = calc1 * N2 / M2;
                    if (calc2 < minvco2) break;
                    if (calc2 > maxvco2) continue;
                }
                const int out = calc2 >> log2P;
                const int delta = iabs(out - clk);
                if (delta < bestdelta) {
                    bestdelta = delta, bestclk = out;
                    c.n = N1, c.m = M1, c.n2 = N2, c.m2 = M2, c.p = log2P;
                    if (!delta) return static_cast<uint32_t>(bestclk);
                }
            }
        }
    }
    return static_cast<uint32_t>(bestclk);
}

// powerctrl_1_shift(): the 0x001584 field gating a PLL while it changes, -4 without one
int powerctrl_shift(uint8_t chip, uint32_t reg) {
    if (chip < 0x17 || chip == 0x1a || chip == 0x20) return -4;
    int shift = reg == 0x680520 ? 12 : reg == 0x680508 ? 8 : reg == 0x680504 ? 4 : reg == 0x680500 ? 0 : -4;
    if (shift > 4 && (chip < 0x32 || chip == 0x35 || chip == 0x36 || chip >= 0x40)) shift = -4; // VPLLs of single stage NV3x only
    return shift;
}

uint32_t power_gate(const Mmio& m, int shift) {
    if (shift < 0) return 0;
    const uint32_t saved = m.rd(0x001584);
    m.wr(0x001584, (saved & ~(0xfu << shift)) | 1u << shift);
    return saved;
}

// setPLL_single()
void set_single(const Mmio& m, uint8_t chip, uint32_t reg, const PllCoef& c) {
    const uint32_t nm1 = static_cast<uint32_t>(c.n) << 8 | static_cast<uint32_t>(c.m);
    const uint32_t old = m.rd(reg), pll = (old & 0xfff80000u) | static_cast<uint32_t>(c.p) << 16 | nm1;
    if (old == pll) return;
    const int shift = powerctrl_shift(chip, reg);
    const uint32_t saved = power_gate(m, shift);
    const uint32_t old_n = old >> 8 & 0xff, old_m = old & 0xff;
    if (old_m && c.m && old_n / old_m < static_cast<uint32_t>(c.n / c.m)) m.wr(reg, static_cast<uint32_t>(c.p) << 16 | (old & 0xffff)); // up: post divider first
    else m.wr(reg, (old & 0xffff0000u) | nm1);
    if ((chip < 0x17 || chip == 0x1a) && chip != 0x11) delay_us(m, 64000);
    (void)m.rd(reg);
    m.wr(reg, pll);
    if (shift >= 0) m.wr(0x001584, saved);
}

// setPLL_double_highregs(): the PRAMDAC PLLs with their second stage at +0x70 (VPLL2 +0x5c)
void set_double_high(const Mmio& m, uint8_t chip, uint32_t reg1, const PllCoef& c) {
    const bool nv3035 = chip == 0x30 || chip == 0x35;
    const uint32_t reg2 = reg1 + (reg1 == 0x680520 ? 0x5c : 0x70);
    const uint32_t n2 = static_cast<uint32_t>(c.n2), m2 = static_cast<uint32_t>(c.m2);
    const uint32_t nm1 = static_cast<uint32_t>(c.n) << 8 | static_cast<uint32_t>(c.m), nm2 = n2 << 8 | m2;
    uint32_t old1 = m.rd(reg1);
    const uint32_t old2 = nv3035 ? 0 : m.rd(reg2);
    uint32_t pll1 = (old1 & 0xfff80000u) | static_cast<uint32_t>(c.p) << 16 | nm1;
    uint32_t pll2 = (old2 & 0x7fff0000u) | 1u << 31 | nm2;
    const bool single = !nm2 || n2 == m2;
    uint32_t old580 = 0, new580 = 0;
    if (nv3035) {
        pll1 = (pll1 & 0xfcc7ffffu) | (n2 & 0x18) << 21 | (n2 & 0x7) << 19 | 8 << 4 | (m2 & 7) << 4;
        pll2 = 0;
    }
    if (chip > 0x40 && reg1 >= 0x680508) {
        old580 = m.rd(0x680580);
        const uint32_t bit = reg1 == 0x680508 ? 0x00000100u : 0x10000000u;
        new580 = single ? old580 | bit : old580 & ~bit;
        if (old580 != new580) old1 = ~0u;
        if (single) pll2 |= 0x011f;
    }
    if (chip > 0x70) pll1 = (pll1 & 0x7fffffffu) | (single ? 0x4u : 0xcu) << 28; // G71 to G73
    if (old1 == pll1 && old2 == pll2) return;
    const int shift = powerctrl_shift(chip, reg1);
    const uint32_t saved = power_gate(m, shift);
    uint32_t saved_c040 = 0;
    if (chip >= 0x40) {
        const int sc = reg1 == 0x680504 ? 22 : reg1 == 0x680500 ? 20 : reg1 == 0x680520 ? 18 : reg1 == 0x680508 ? 16 : 14;
        saved_c040 = m.rd(0xc040);
        if (sc != 14) m.wr(0xc040, saved_c040 & ~(3u << sc));
    }
    if (old580 != new580) m.wr(0x680580, new580);
    if (!nv3035) m.wr(reg2, pll2);
    m.wr(reg1, pll1);
    if (shift >= 0) m.wr(0x001584, saved);
    if (chip >= 0x40) m.wr(0xc040, saved_c040);
}

// setPLL_double_lowregs(): the NV4x core and memory PLLs, P at 0x4000/0x4020 and both stages in the next register
void set_double_low(const Mmio& m, const Bios& b, PllMap map, uint32_t crystal, uint32_t preg, const PllCoef& c) {
    const uint32_t nmreg = preg + 4;
    const bool mpll = preg == 0x4020;
    const uint32_t nm1 = static_cast<uint32_t>(c.n) << 8 | static_cast<uint32_t>(c.m);
    const uint32_t nm2 = static_cast<uint32_t>(c.n2) << 8 | static_cast<uint32_t>(c.m2);
    const uint32_t old_p = m.rd(preg), nmnm = nm2 << 16 | nm1;
    uint32_t pval = (old_p & (mpll ? ~(0x77u << 16) : ~(7u << 16))) | 0xcu << 28 | static_cast<uint32_t>(c.p) << 16;
    const bool single = !nm2 || c.n2 == c.m2;
    if (m.rd(nmreg) == nmnm && (old_p & 0xc0070000u) == pval) return;
    uint32_t mask_c040 = preg == 0x4000 ? ~0x333u : preg == 0x4058 ? ~(0xcu << 24) : ~(3u << 14);
    uint32_t saved4600 = 0;
    if (mpll) {
        PllLimits l;
        if (!pll_limits(b, map, preg, crystal, l)) return;
        uint32_t p2 = static_cast<uint32_t>(c.p) + l.bias_p;
        if (p2 > l.max_p) p2 = l.max_p;
        pval |= 1u << 28 | p2 << 20;
        saved4600 = m.rd(0x4600);
        m.wr(0x4600, saved4600 | 8u << 28);
    }
    if (single) pval |= mpll ? 1u << 12 : 1u << 8;
    m.wr(preg, old_p | 1u << 28);
    m.wr(preg, pval & ~(4u << 28));
    if (mpll) {
        pval |= 8u << 20;
        m.wr(0x4020, pval & ~(0xcu << 28)), m.wr(0x4038, pval & ~(0xcu << 28));
    }
    const uint32_t saved_c040 = m.rd(0xc040);
    m.wr(0xc040, saved_c040 & mask_c040);
    m.wr(nmreg, nmnm);
    if (nmreg == 0x4024) m.wr(0x403c, nmnm);
    m.wr(preg, pval);
    if (mpll) {
        pval &= ~(8u << 20);
        m.wr(0x4020, pval), m.wr(0x4038, pval);
        m.wr(0x4600, saved4600);
    }
    m.wr(0xc040, saved_c040);
    if (mpll) m.wr(0x4020, pval & ~(1u << 28)), m.wr(0x4038, pval & ~(1u << 28));
}

} // namespace

bool pll_limits(const Bios& b, PllMap map, uint32_t id, uint32_t crystal, PllLimits& l) {
    uint32_t type = 0, reg = 0;
    uint8_t ver = 0, len = 0;
    uint32_t data = find_entry(b, map, id, type, reg, ver, len);
    if (!data) return false;
    l = PllLimits{};
    l.type = type;
    l.reg = reg;
    auto k = [&](uint32_t a) { return b.rd16(a) * 1000u; };
    switch (ver) {
    case 0x10:
    case 0x11:
        // limits of NV30/NV31/NV36, the input maxima unbounded (nouveau bios/pll.c)
        l.vco1.min = b.rd32(data + 0), l.vco1.max = b.rd32(data + 4);
        l.vco2.min = b.rd32(data + 8), l.vco2.max = b.rd32(data + 12);
        l.vco1.in_min = b.rd32(data + 16), l.vco2.in_min = b.rd32(data + 20);
        l.vco1.in_max = l.vco2.in_max = 0x7fffffff;
        l.max_p = 7, l.max_p_usable = 6;
        l.vco1.min_n = b.chip == 0x36 ? 5 : 1, l.vco1.max_n = 0xff;
        l.vco1.min_m = 1, l.vco1.max_m = 0xd;
        l.vco2.min_n = 4, l.vco2.max_n = b.chip == 0x30 || b.chip == 0x35 ? 0x1f : 0x28;
        l.vco2.min_m = 1, l.vco2.max_m = 4;
        break;
    case 0x20:
    case 0x21:
        l.vco1.min = k(data + 4), l.vco1.max = k(data + 6);
        l.vco2.min = k(data + 8), l.vco2.max = k(data + 10);
        l.vco1.in_min = k(data + 12), l.vco2.in_min = k(data + 14);
        l.vco1.in_max = k(data + 16), l.vco2.in_max = k(data + 18);
        l.vco1.min_n = b.rd8(data + 20), l.vco1.max_n = b.rd8(data + 21);
        l.vco1.min_m = b.rd8(data + 22), l.vco1.max_m = b.rd8(data + 23);
        l.vco2.min_n = b.rd8(data + 24), l.vco2.max_n = b.rd8(data + 25);
        l.vco2.min_m = b.rd8(data + 26), l.vco2.max_m = b.rd8(data + 27);
        l.max_p = l.max_p_usable = b.rd8(data + 29);
        if (b.chip < 0x60) l.max_p_usable = 6;
        l.bias_p = b.rd8(data + 30);
        if (len > 0x22) l.refclk = b.rd32(data + 31);
        break;
    case 0x30:
        data = b.rd16(data + 1);
        l.vco1.min = k(data + 0), l.vco1.max = k(data + 2);
        l.vco2.min = k(data + 4), l.vco2.max = k(data + 6);
        l.vco1.in_min = k(data + 8), l.vco2.in_min = k(data + 10);
        l.vco1.in_max = k(data + 12), l.vco2.in_max = k(data + 14);
        l.vco1.min_n = b.rd8(data + 16), l.vco1.max_n = b.rd8(data + 17);
        l.vco1.min_m = b.rd8(data + 18), l.vco1.max_m = b.rd8(data + 19);
        l.vco2.min_n = b.rd8(data + 20), l.vco2.max_n = b.rd8(data + 21);
        l.vco2.min_m = b.rd8(data + 22), l.vco2.max_m = b.rd8(data + 23);
        l.max_p = l.max_p_usable = b.rd8(data + 25);
        l.bias_p = b.rd8(data + 27);
        l.refclk = b.rd32(data + 28);
        break;
    case 0x40:
        l.refclk = k(data + 9);
        data = b.rd16(data + 1);
        l.vco1.min = k(data + 0), l.vco1.max = k(data + 2);
        l.vco1.in_min = k(data + 4), l.vco1.in_max = k(data + 6);
        l.vco1.min_m = b.rd8(data + 8), l.vco1.max_m = b.rd8(data + 9);
        l.vco1.min_n = b.rd8(data + 10), l.vco1.max_n = b.rd8(data + 11);
        l.min_p = b.rd8(data + 12), l.max_p = b.rd8(data + 13);
        break;
    case 0x50:
        l.refclk = k(data + 1);
        l.vco1.min = k(data + 5), l.vco1.max = k(data + 7);
        l.vco1.in_min = k(data + 9), l.vco1.in_max = k(data + 11);
        l.vco1.min_m = b.rd8(data + 13), l.vco1.max_m = b.rd8(data + 14);
        l.vco1.min_n = b.rd8(data + 15), l.vco1.max_n = b.rd8(data + 16);
        l.min_p = b.rd8(data + 17), l.max_p = b.rd8(data + 18);
        break;
    default: return false;
    }
    if (!l.refclk) l.refclk = crystal;
    // BMP-era fallbacks for an empty vco1 do not apply to BIT VBIOSes.
    return l.refclk && l.vco1.max && (l.vco1.in_min || ver < 0x20) && l.vco1.in_max;
}

bool pll_calc_gt215(const PllLimits& l, uint32_t khz, PllCoef& c) {
    if (!khz || !l.refclk || !l.vco1.in_min || !l.vco1.in_max) return false;
    int p = static_cast<int>(l.vco1.max / khz);
    if (p > l.max_p) p = l.max_p;
    if (p < l.min_p) p = l.min_p;
    const int ref = static_cast<int>(l.refclk);
    int lm = static_cast<int>((l.refclk + l.vco1.in_max) / l.vco1.in_max);
    if (lm < l.vco1.min_m) lm = l.vco1.min_m;
    int hm = static_cast<int>((l.refclk + l.vco1.in_min) / l.vco1.in_min);
    if (hm > l.vco1.max_m) hm = l.vco1.max_m;
    if (lm > hm) lm = hm;
    // With fractional N the first M with an in-range N is used.
    for (int m = lm; m <= hm; ++m) {
        const uint32_t tmp = khz * static_cast<uint32_t>(p) * static_cast<uint32_t>(m);
        int n = static_cast<int>(tmp / l.refclk);
        int fn = static_cast<int>(tmp % l.refclk);
        if (fn < ref / 2) n--;
        fn = static_cast<int>(tmp) - n * ref;
        if (n < l.vco1.min_n) continue;
        if (n > l.vco1.max_n) break;
        c.n = n, c.m = m, c.p = p, c.n2 = c.m2 = 1;
        c.fn = ((((fn << 13) + ref / 2) / ref) - 4096) & 0xffff;
        return true;
    }
    return false;
}

uint32_t pll_calc_nv04(const PllLimits& l, uint8_t bios_chip, uint8_t bios_major, uint32_t khz, PllCoef& c) {
    if (!khz || !l.refclk || khz > 0x3fffffff) return 0;
    const int clk = static_cast<int>(khz);
    if (!l.vco2.max) return mnp_single(l, bios_chip, bios_major, clk, c);
    return mnp_double(l, bios_chip, clk, c);
}

bool pll_prog_nv50(Gpu& g, const Bios& b, const PllLimits& l, uint32_t khz) {
    PllCoef c;
    if (!pll_calc_nv04(l, b.chip, b.major, khz, c)) return false;
    const Mmio& m = g.mmio;
    const auto u = [](int v) { return static_cast<uint32_t>(v); };
    switch (l.type) {
    case kPllVpll0:
    case kPllVpll1:
        m.wr(l.reg + 0, 0x10000611);
        m.mask(l.reg + 4, 0x00ff00ff, u(c.m) << 16 | u(c.n));
        m.mask(l.reg + 8, 0x7fff00ff, u(c.p) << 28 | u(c.m2) << 16 | u(c.n2));
        break;
    case kPllMemory:
        m.mask(l.reg + 0, 0x01ff0000, u(c.p) << 22 | uint32_t{l.bias_p} << 19 | u(c.p) << 16);
        m.wr(l.reg + 4, u(c.n) << 8 | u(c.m));
        break;
    default:
        m.mask(l.reg + 0, 0x00070000, u(c.p) << 16);
        m.wr(l.reg + 4, u(c.n) << 8 | u(c.m));
        break;
    }
    return true;
}

bool pll_prog_nv04(Gpu& g, const Bios& b, const PllLimits& l, uint32_t khz) {
    PllCoef c;
    if (!pll_calc_nv04(l, b.chip, b.major, khz, c)) return false;
    const uint8_t cv = b.chip;
    if (cv == 0x30 || cv == 0x31 || cv == 0x35 || cv == 0x36 || cv >= 0x40) {
        if (l.reg > 0x405c) set_double_high(g.mmio, cv, l.reg, c);
        else set_double_low(g.mmio, b, g.ops->pll_map, g.crystal, l.reg, c);
    } else {
        set_single(g.mmio, cv, l.reg, c);
    }
    return true;
}

bool pll_prog_gt215(Gpu& g, const Bios&, const PllLimits& l, uint32_t khz) {
    PllCoef c;
    if ((l.type != kPllVpll0 && l.type != kPllVpll1) || !pll_calc_gt215(l, khz, c)) return false;
    g.mmio.wr(l.reg + 0, 0x50000610);
    g.mmio.mask(l.reg + 4, 0x003fffff,
                static_cast<uint32_t>(c.p) << 16 | static_cast<uint32_t>(c.m) << 8 | static_cast<uint32_t>(c.n));
    g.mmio.wr(l.reg + 8, static_cast<uint32_t>(c.fn));
    return true;
}

bool pll_prog_gf100(Gpu& g, const Bios&, const PllLimits& l, uint32_t khz) {
    PllCoef c;
    if (l.type < kPllVpll0 || l.type > kPllVpll0 + 3 || !pll_calc_gt215(l, khz, c)) return false;
    g.mmio.mask(l.reg + 0x0c, 0, 0x100);
    g.mmio.wr(l.reg + 0x04,
              static_cast<uint32_t>(c.p) << 16 | static_cast<uint32_t>(c.n) << 8 | static_cast<uint32_t>(c.m));
    g.mmio.wr(l.reg + 0x10, static_cast<uint32_t>(c.fn) << 16);
    return true;
}

bool pll_set(Gpu& g, const Bios& b, uint32_t id, uint32_t khz) {
    PllLimits l;
    if (g.ops && g.ops->pll_map == PllMap::kNv40 && id >= 0x100 && id <= 0x405c) id -= 4; // scripts name the N/M register
    return g.ops && g.ops->pll_prog && pll_limits(b, g.ops->pll_map, id, g.crystal, l) && l.reg &&
           g.ops->pll_prog(g, b, l, khz);
}

} // namespace fb::nv
