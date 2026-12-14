// NVIDIA Fermi display: VBIOS PLL limits, GT215-style coefficient search and VPLL programming
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Follows nouveau nvkm/subdev/bios/pll.c, clk/pllgt215.c and devinit/gf100.c gf100_devinit_pll_set().

#include "disp.h"

namespace fb::nvf {

uint32_t crystal_khz(const Mmio& m) {
    switch (m.rd(0x101000) & 0x00400040) {
    case 0x00000040: return 14318;
    case 0x00400000: return 27000;
    case 0x00400040: return 25000;
    default: return 13500;
    }
}

bool pll_limits(const Bios& b, uint32_t id, uint32_t crystal, PllLimits& l) {
    BitEntry c;
    if (!bit_entry(b, 'C', c)) return false;
    uint32_t t = 0;
    if (c.version == 1 && c.length >= 10) t = b.rd16(c.offset + 8);
    if (c.version == 2 && c.length >= 4) t = b.rd32(c.offset);
    if (!t) return false;
    const uint8_t ver = b.rd8(t), hdr = b.rd8(t + 1), len = b.rd8(t + 2), cnt = b.rd8(t + 3);
    if (ver != 0x40 && ver != 0x50) return false; // GF100 VBIOSes use the 0x40/0x50 layouts

    uint32_t data = 0;
    l = PllLimits{};
    for (uint32_t i = 0, e = t + hdr; i < cnt; ++i, e += len) {
        const bool hit = id < 0x100 ? b.rd8(e) == id : b.rd32(e + 3) == id;
        if (!hit) continue;
        data = e;
        l.type = b.rd8(e);
        l.reg = ver < 0x50 ? b.rd32(e + 3) : 0;
        break;
    }
    if (!data) return false;

    if (ver == 0x40) {
        l.refclk = b.rd16(data + 9) * 1000u;
        data = b.rd16(data + 1);
        l.vco_min = b.rd16(data + 0) * 1000u;
        l.vco_max = b.rd16(data + 2) * 1000u;
        l.in_min = b.rd16(data + 4) * 1000u;
        l.in_max = b.rd16(data + 6) * 1000u;
        l.min_m = b.rd8(data + 8), l.max_m = b.rd8(data + 9);
        l.min_n = b.rd8(data + 10), l.max_n = b.rd8(data + 11);
        l.min_p = b.rd8(data + 12), l.max_p = b.rd8(data + 13);
    } else {
        l.refclk = b.rd16(data + 1) * 1000u;
        l.vco_min = b.rd16(data + 5) * 1000u;
        l.vco_max = b.rd16(data + 7) * 1000u;
        l.in_min = b.rd16(data + 9) * 1000u;
        l.in_max = b.rd16(data + 11) * 1000u;
        l.min_m = b.rd8(data + 13), l.max_m = b.rd8(data + 14);
        l.min_n = b.rd8(data + 15), l.max_n = b.rd8(data + 16);
        l.min_p = b.rd8(data + 17), l.max_p = b.rd8(data + 18);
    }
    if (!l.refclk) l.refclk = crystal;
    return l.refclk && l.in_min && l.in_max;
}

// gt215_pll_calc() with fractional N: the first M with an in-range N is used.
bool pll_calc(const PllLimits& l, uint32_t khz, PllCoef& c) {
    if (!khz || !l.refclk || !l.in_min || !l.in_max) return false;
    int p = static_cast<int>(l.vco_max / khz);
    if (p > l.max_p) p = l.max_p;
    if (p < l.min_p) p = l.min_p;
    const int ref = static_cast<int>(l.refclk);
    int lm = static_cast<int>((l.refclk + l.in_max) / l.in_max);
    if (lm < l.min_m) lm = l.min_m;
    int hm = static_cast<int>((l.refclk + l.in_min) / l.in_min);
    if (hm > l.max_m) hm = l.max_m;
    if (lm > hm) lm = hm;
    for (int m = lm; m <= hm; ++m) {
        const uint32_t tmp = khz * static_cast<uint32_t>(p) * static_cast<uint32_t>(m);
        int n = static_cast<int>(tmp / l.refclk);
        int fn = static_cast<int>(tmp % l.refclk);
        if (fn < ref / 2) n--;
        fn = static_cast<int>(tmp) - n * ref;
        if (n < l.min_n) continue;
        if (n > l.max_n) break;
        c.n = n, c.m = m, c.p = p;
        c.fn = ((((fn << 13) + ref / 2) / ref) - 4096) & 0xffff;
        return true;
    }
    return false;
}

bool pll_set(Device& d, const Bios& b, uint32_t crystal, uint32_t id, uint32_t khz) {
    PllLimits l;
    PllCoef c;
    if (!pll_limits(b, id, crystal, l) || !pll_calc(l, khz, c)) return false;
    if (l.type < kPllVpll0 || l.type > kPllVpll0 + 3 || !l.reg) return false; // gf100 sets VPLLs only
    d.mmio.mask(l.reg + 0x0c, 0, 0x100);
    d.mmio.wr(l.reg + 0x04, static_cast<uint32_t>(c.p) << 16 | static_cast<uint32_t>(c.n) << 8 | static_cast<uint32_t>(c.m));
    d.mmio.wr(l.reg + 0x10, static_cast<uint32_t>(c.fn) << 16);
    return true;
}

} // namespace fb::nvf
