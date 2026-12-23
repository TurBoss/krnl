// Intel Gen11+ combo PHY: registers, initialization, voltage swing, lane power and the DPLL dividers of its ports
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::intel::combo {

// Sources: ICL PRM vol 2c part 1/2 and vol 12 (1.20); i915 only where marked. Display 12 (DG1) has the same PHY.

// PHY A and B (ICL vol 2c part 2 p.553-626); C (EHL) and D (RKL, DG1) from i915 intel_combo_phy_regs.h:11-14
constexpr uint32_t base(uint32_t phy) { return phy == 0 ? 0x162000 : phy == 1 ? 0x6c000 : phy == 2 ? 0x160000 : 0x161000; }
// PORT_CL_DW5 p.553, DW10 p.555, DW12 p.557; PORT_COMP_DW0 p.564, DW1 p.565, DW3 p.567, DW8 p.569, DW9 p.571,
// DW10 p.572; PORT_PCS_DW1 p.573; PORT_TX_DWn: group 0x680 + 4n (write only), lane n at 0x880 + 0x100 n
inline constexpr uint32_t kClDw5 = 0x14, kClDw10 = 0x28, kClDw12 = 0x30, kCompDw0 = 0x100, kCompDw1 = 0x104;
inline constexpr uint32_t kCompDw3 = 0x10c, kCompDw8 = 0x120, kCompDw9 = 0x124, kCompDw10 = 0x128;
inline constexpr uint32_t kPcsDw1Grp = 0x604, kPcsDw1Ln0 = 0x804, kTxGrp = 0x680;
constexpr uint32_t tx_ln(uint32_t ln) { return 0x880 + ln * 0x100; }
inline constexpr uint32_t kClPowerDownEnable = 1u << 4, kSusClockConfig = 3, kClAuxLaneEnable = 1;
inline constexpr uint32_t kCompInit = 1u << 31, kIrefgen = 1u << 24, kProcessVoltageMask = 0x1fu << 24;
inline constexpr uint32_t kCommonKeeperEn = 1u << 26;
// PHY_MISC of PHY A/B (p.361)
constexpr uint32_t phy_misc(uint32_t phy) { return 0x64c00 + phy * 4; }
inline constexpr uint32_t kDeIoCompPwrDown = 1u << 23;
// PORT_TX_DW2 p.615, DW4 p.618, DW5 p.621, DW7 p.626
inline constexpr uint32_t kTxSwingUpper = 1u << 15, kTxSwingLowerShift = 11, kTxRcompScalarMask = 0xff;
inline constexpr uint32_t kTxLoadgenSelect = 1u << 31, kTxPostCursor1Shift = 12, kTxPostCursor2Shift = 6;
inline constexpr uint32_t kTxTrainingEn = 1u << 31, kTxTap2Dis = 1u << 30, kTxTap3Dis = 1u << 29, kTxCursorProgram = 1u << 26;
inline constexpr uint32_t kTxCoeffPolarity = 1u << 25, kTxScalingModeShift = 18, kTxRtermShift = 3;
inline constexpr uint32_t kTxNScalarShift = 24, kTxNScalarMask = 0x7fu << 24;
// Display 12: TX_DW8 ODCC clock and PCS_DW1 DCC mode (i915 intel_combo_phy_regs.h:89-90, 156-161)
inline constexpr uint32_t kDccModeSelectMask = 3u << 20;
inline constexpr uint32_t kOdccClkSel = 1u << 31, kOdccDivSelMask = 3u << 29, kOdccDivSel2 = 1u << 29;

// DPLL_ENABLE p.493, DPLL_CFGCR0 p.489, DPLL_CFGCR1 p.491 (vol 2c part 1); the central frequency 8400 MHz is the
// default, which the driver leaves in place on ICL
inline constexpr uint32_t kPllEnable = 1u << 31, kPllLock = 1u << 30, kPllPowerEnable = 1u << 27, kPllPowerState = 1u << 26;
inline constexpr uint32_t kCfgcr0Ssc = 1u << 25, kCfgcr0DcoFracShift = 10, kCfgcr0DcoFracMask = 0x7fffu << 10;
inline constexpr uint32_t kCfgcr0DcoIntMask = 0x3ff, kCfgcr1QdivRatioShift = 10, kCfgcr1QdivRatioMask = 0xffu << 10;
inline constexpr uint32_t kCfgcr1QdivMode = 1u << 9, kCfgcr1KdivShift = 6, kCfgcr1KdivMask = 7u << 6;
inline constexpr uint32_t kCfgcr1PdivShift = 2, kCfgcr1PdivMask = 0xfu << 2, kCfgcr1Central8400 = 3;

// One voltage swing table row (vol 12 p.337-339): DW2 swing select, DW7 N scalar, DW4 cursor and post cursors
struct BufTrans { uint8_t dw2_swing_sel, dw7_n_scalar, dw4_cursor_coeff, dw4_post_cursor_2, dw4_post_cursor_1; };

// DP up to HBR2 and eDP HBR3 (p.337), in DP swing/pre-emphasis order: 0/0-3, 1/0-2, 2/0-1, 3/0
inline constexpr BufTrans kIclDp[] = {
    {0x0a, 0x35, 0x3f, 0x00, 0x00}, {0x0a, 0x4f, 0x37, 0x00, 0x08}, {0x0c, 0x71, 0x2f, 0x00, 0x10},
    {0x06, 0x7f, 0x2b, 0x00, 0x14}, {0x0a, 0x4c, 0x3f, 0x00, 0x00}, {0x0c, 0x73, 0x34, 0x00, 0x0b},
    {0x06, 0x7f, 0x2f, 0x00, 0x10}, {0x0c, 0x6c, 0x3c, 0x00, 0x03}, {0x06, 0x7f, 0x35, 0x00, 0x0a},
    {0x06, 0x7f, 0x3f, 0x00, 0x00},
};
// eDP up to HBR2 with low swing (p.337-338), chosen per panel by the VBT
inline constexpr BufTrans kIclEdpLow[] = {
    {0x00, 0x7f, 0x3f, 0x00, 0x00}, {0x08, 0x7f, 0x38, 0x00, 0x07}, {0x01, 0x7f, 0x33, 0x00, 0x0c},
    {0x09, 0x7f, 0x31, 0x00, 0x0e}, {0x08, 0x7f, 0x3f, 0x00, 0x00}, {0x01, 0x7f, 0x38, 0x00, 0x07},
    {0x09, 0x7f, 0x35, 0x00, 0x0a}, {0x01, 0x7f, 0x3f, 0x00, 0x00}, {0x09, 0x7f, 0x38, 0x00, 0x07},
    {0x09, 0x7f, 0x3f, 0x00, 0x00},
};
// HDMI (p.338-339); 600/850 mV last
inline constexpr BufTrans kHdmi[] = {
    {0x0a, 0x60, 0x3f, 0x00, 0x00}, {0x0b, 0x73, 0x36, 0x00, 0x09}, {0x06, 0x7f, 0x31, 0x00, 0x0e},
    {0x0b, 0x73, 0x3f, 0x00, 0x00}, {0x06, 0x7f, 0x37, 0x00, 0x08}, {0x06, 0x7f, 0x3f, 0x00, 0x00},
    {0x06, 0x7f, 0x35, 0x00, 0x0a},
};
inline constexpr uint32_t kHdmiDefault = 6; // without a VBT level

// Procmon reference values {COMP_DW1, DW9, DW10} by PORT_COMP_DW3 voltage and process (p.335)
struct Procmon { uint32_t dw1, dw9, dw10; };
inline constexpr Procmon kProcmon[] = {
    {0x00000000, 0x62ab67bb, 0x51914f96}, // 0.85 V dot-0
    {0x00000000, 0x86e172c7, 0x77ca5eab}, // 0.95 V dot-0
    {0x00000000, 0x93f87fe1, 0x8ae871c5}, // 0.95 V dot-1
    {0x00000000, 0x98fa82dd, 0x89e46dc1}, // 1.05 V dot-0
    {0x00440000, 0x9a00ab25, 0x8ae38ff1}, // 1.05 V dot-1
};

// DP link rates in kHz with CFGCR field values (p.174-175); the 19.2 MHz values also serve 38.4 MHz
struct DpPll { uint32_t clock, dco_integer, dco_fraction, pdiv, kdiv, qdiv_mode, qdiv_ratio; };
inline constexpr DpPll kDpPll24[] = {
    {540000, 0x151, 0x4000, 2, 1, 0, 0}, {270000, 0x151, 0x4000, 2, 2, 0, 0}, {162000, 0x151, 0x4000, 4, 2, 0, 0},
    {324000, 0x151, 0x4000, 4, 1, 0, 0}, {216000, 0x168, 0x0, 1, 2, 1, 2},    {432000, 0x168, 0x0, 1, 2, 0, 0},
    {648000, 0x195, 0x0, 2, 1, 0, 0},    {810000, 0x151, 0x4000, 1, 1, 0, 0},
};
inline constexpr DpPll kDpPll192[] = {
    {540000, 0x1a5, 0x7000, 2, 1, 0, 0}, {270000, 0x1a5, 0x7000, 2, 2, 0, 0}, {162000, 0x1a5, 0x7000, 4, 2, 0, 0},
    {324000, 0x1a5, 0x7000, 4, 1, 0, 0}, {216000, 0x1c2, 0x0, 1, 2, 1, 2},    {432000, 0x1c2, 0x0, 1, 2, 0, 0},
    {648000, 0x1fa, 0x2000, 2, 1, 0, 0}, {810000, 0x1a5, 0x7000, 1, 1, 0, 0},
};

struct PllState {
    uint32_t cfgcr0 = 0, cfgcr1 = 0;
};

// The DPLL halves a 38.4 MHz reference itself (p.176)
constexpr uint32_t pll_ref(uint32_t ref_khz) { return ref_khz == 38400 ? 19200 : ref_khz; }
// The highest reference after that, 24 MHz: wrpll()'s (dco % ref) << 15 stays below 2^32 in kHz units
inline constexpr uint32_t kDcoRefMaxKhz = 24000;
static_assert(uint64_t{kDcoRefMaxKhz - 1} << 15 <= 0xffffffffu);

// CFGCR0/1 of the fields; half_frac: display 12 halves the fraction at 38.4 MHz (i915 intel_dpll_mgr.c:2625-2636,
// Display WA #22010492432)
constexpr PllState pll_encode(const DpPll& p, bool half_frac) {
    const uint32_t frac = half_frac ? (p.dco_fraction + 1) / 2 : p.dco_fraction;
    PllState s;
    s.cfgcr0 = frac << kCfgcr0DcoFracShift | p.dco_integer;
    s.cfgcr1 = p.qdiv_ratio << kCfgcr1QdivRatioShift | (p.qdiv_mode ? kCfgcr1QdivMode : 0) | p.kdiv << kCfgcr1KdivShift |
               p.pdiv << kCfgcr1PdivShift;
    return s;
}

// HDMI mode dividers: the DCO nearest the middle of 7998-10000 MHz (p.176-178), port_clock in kHz
inline bool wrpll(uint32_t port_clock, uint32_t ref_khz, bool half_frac, PllState& out) {
    static constexpr uint8_t kDividers[] = {2,  4,  6,  8,  10, 12, 14, 16, 18, 20, 24, 28, 30, 32, 36, 40,
                                            42, 44, 48, 50, 52, 54, 56, 60, 64, 66, 68, 70, 72, 76, 78, 80,
                                            84, 88, 90, 92, 96, 98, 100, 102, 3, 5, 7, 9, 15, 21};
    constexpr uint32_t kDcoMin = 7998000, kDcoMax = 10000000, kDcoMid = (kDcoMin + kDcoMax) / 2;
    if (!port_clock || port_clock > kDcoMax / 10) return false;
    const uint32_t afe = port_clock * 5;
    uint32_t best_div = 0, best_dco = 0, best_c = ~0u;
    for (uint8_t div : kDividers) {
        const uint32_t dco = afe * div;
        if (dco > kDcoMax || dco < kDcoMin) continue;
        const uint32_t c = dco > kDcoMid ? dco - kDcoMid : kDcoMid - dco;
        if (c < best_c) best_c = c, best_div = div, best_dco = dco;
    }
    if (!best_div) return false;
    uint32_t p = 0, q = 1, k = 1;
    if (best_div % 2 == 0) {
        if (best_div == 2) p = 2, q = 1, k = 1;
        else if (best_div % 4 == 0) p = 2, q = best_div / 4, k = 2;
        else if (best_div % 6 == 0) p = 3, q = best_div / 6, k = 2;
        else if (best_div % 5 == 0) p = 5, q = best_div / 10, k = 2;
        else if (best_div % 14 == 0) p = 7, q = best_div / 14, k = 2;
    } else if (best_div == 3 || best_div == 5 || best_div == 7) {
        p = best_div, q = 1, k = 1;
    } else {
        p = best_div / 3, q = 1, k = 3;
    }
    DpPll r{};
    r.kdiv = k == 3 ? 4 : k;
    r.pdiv = p == 2 ? 1 : p == 3 ? 2 : p == 5 ? 4 : p == 7 ? 8 : 0;
    if (!r.pdiv) return false;
    r.qdiv_ratio = q;
    r.qdiv_mode = q != 1;
    // DCO / reference in 1/2^15 units, integer and fraction apart so 32 bits hold them
    const uint32_t ref = pll_ref(ref_khz);
    if (!ref || ref > kDcoRefMaxKhz) return false;
    r.dco_integer = best_dco / ref;
    r.dco_fraction = (best_dco % ref << 15) / ref;
    out = pll_encode(r, half_frac);
    return true;
}

// DP mode dividers of an exact link rate in kHz
inline bool dp_pll(uint32_t link_rate, uint32_t ref_khz, bool half_frac, PllState& out) {
    const DpPll* t = ref_khz == 24000 ? kDpPll24 : kDpPll192;
    constexpr uint32_t n = sizeof(kDpPll24) / sizeof(kDpPll24[0]);
    static_assert(n == sizeof(kDpPll192) / sizeof(kDpPll192[0]));
    for (uint32_t i = 0; i < n; ++i)
        if (t[i].clock == link_rate) return out = pll_encode(t[i], half_frac), true;
    return false;
}

// Symbol clock in kHz from CFGCR0/1 (p.179), 0 for reserved dividers
inline uint32_t pll_freq(const PllState& s, uint32_t ref_khz, bool half_frac) {
    const uint32_t ref = pll_ref(ref_khz);
    const uint32_t pd = (s.cfgcr1 & kCfgcr1PdivMask) >> kCfgcr1PdivShift;
    const uint32_t kd = (s.cfgcr1 & kCfgcr1KdivMask) >> kCfgcr1KdivShift;
    const uint32_t p0 = pd == 1 ? 2 : pd == 2 ? 3 : pd == 4 ? 5 : pd == 8 ? 7 : 0;
    const uint32_t p2 = kd == 1 ? 1 : kd == 2 ? 2 : kd == 4 ? 3 : 0;
    const uint32_t p1 = s.cfgcr1 & kCfgcr1QdivMode ? (s.cfgcr1 & kCfgcr1QdivRatioMask) >> kCfgcr1QdivRatioShift : 1;
    uint32_t frac = (s.cfgcr0 & kCfgcr0DcoFracMask) >> kCfgcr0DcoFracShift;
    if (half_frac) frac *= 2;
    const uint32_t dco = (s.cfgcr0 & kCfgcr0DcoIntMask) * ref + frac * ref / 0x8000;
    if (!p0 || !p1 || !p2) return 0;
    return dco / (p0 * p1 * p2 * 5);
}

// Table row of a DP swing and pre-emphasis level (p.337 order)
constexpr uint32_t dp_level(uint8_t vs, uint8_t pe) {
    constexpr uint8_t kBase[] = {0, 4, 7, 9};
    return kBase[vs & 3] + pe;
}

template <class D> const Procmon& procmon(const D& d, uint32_t phy) {
    switch (d.rd(base(phy) + kCompDw3) & kProcessVoltageMask) {
    case 0x01000000: return kProcmon[1];
    case 0x05000000: return kProcmon[2];
    case 0x02000000: return kProcmon[3];
    case 0x06000000: return kProcmon[4];
    default: return kProcmon[0];
    }
}

// The PHY's comp init state (p.335 step 1); display 12 also checks its ODCC, DCC, procmon, irefgen and CL power
// down setup (i915 intel_combo_phy.c:151-258)
template <class D> bool initialized(const D& d, uint32_t phy, bool misc, bool master, bool gen12) {
    const uint32_t b = base(phy);
    if (!gen12) return d.rd(b + kCompDw0) & kCompInit;
    if (misc && (d.rd(phy_misc(phy)) & kDeIoCompPwrDown)) return false;
    if (!(d.rd(b + kCompDw0) & kCompInit)) return false;
    const uint32_t tx8 = d.rd(b + tx_ln(0) + 8 * 4);
    if (!(tx8 & kOdccClkSel) || (tx8 & kOdccDivSelMask) != kOdccDivSel2) return false;
    if (d.rd(b + kPcsDw1Ln0) & kDccModeSelectMask) return false;
    const Procmon& pm = procmon(d, phy);
    if ((d.rd(b + kCompDw1) & 0x00ff00ff) != pm.dw1 || d.rd(b + kCompDw9) != pm.dw9 || d.rd(b + kCompDw10) != pm.dw10)
        return false;
    if (master && !(d.rd(b + kCompDw8) & kIrefgen)) return false;
    return (d.rd(b + kClDw5) & kClPowerDownEnable) != 0;
}

// Combo PHY initialization sequence (p.335): misc only where PHY_MISC exists, master for the comp master (PHY A;
// on DG1 also PHY C); display 12 adds ODCC and DCC (i915 intel_combo_phy.c:309-373)
template <class D> void init(D& d, uint32_t phy, bool misc, bool master, bool gen12) {
    if (initialized(d, phy, misc, master, gen12)) return;
    const uint32_t b = base(phy);
    if (misc) d.rmw(phy_misc(phy), kDeIoCompPwrDown, 0);
    if (gen12) {
        const uint32_t v = d.rd(b + tx_ln(0) + 8 * 4);
        d.wr(b + kTxGrp + 8 * 4, (v & ~kOdccDivSelMask) | kOdccClkSel | kOdccDivSel2);
        d.wr(b + kPcsDw1Grp, d.rd(b + kPcsDw1Ln0) & ~kDccModeSelectMask);
    }
    const Procmon& pm = procmon(d, phy);
    d.rmw(b + kCompDw1, 0xffu << 16 | 0xff, pm.dw1);
    d.wr(b + kCompDw9, pm.dw9);
    d.wr(b + kCompDw10, pm.dw10);
    if (master) d.rmw(b + kCompDw8, 0, kIrefgen);
    d.rmw(b + kCompDw0, 0, kCompInit);
    d.rmw(b + kClDw5, 0, kClPowerDownEnable);
}

// Load generator of a lane by bit rate and lane count (p.336), port_clock in kHz (half the bit rate)
constexpr uint32_t loadgen(uint32_t port_clock, uint32_t lanes, uint32_t ln) {
    if (port_clock > 600000) return 0;
    if (lanes == 4) return ln >= 1 ? kTxLoadgenSelect : 0;
    return ln == 1 || ln == 2 ? kTxLoadgenSelect : 0;
}

// Voltage swing programming sequence (p.335-336) with each lane's table row; tap3_dis sets 3 Tap Disable, which the
// ICL tables leave clear for DP, eDP and HDMI
template <class D>
void set_levels(D& d, uint32_t phy, const BufTrans* tr, uint32_t n, bool dp, uint32_t port_clock, uint32_t lanes,
                const uint32_t* levels, bool tap3_dis) {
    const uint32_t b = base(phy);
    uint32_t v = d.rd(b + kPcsDw1Ln0);
    v = dp ? v | kCommonKeeperEn : v & ~kCommonKeeperEn;
    d.wr(b + kPcsDw1Grp, v);
    for (uint32_t ln = 0; ln < 4; ++ln) d.rmw(b + tx_ln(ln) + 4 * 4, kTxLoadgenSelect, loadgen(port_clock, lanes, ln));
    d.rmw(b + kClDw5, 0, kSusClockConfig);
    d.wr(b + kTxGrp + 5 * 4, d.rd(b + tx_ln(0) + 5 * 4) & ~kTxTrainingEn);

    v = d.rd(b + tx_ln(0) + 5 * 4);
    v &= ~(7u << kTxScalingModeShift | 7u << kTxRtermShift | kTxCoeffPolarity | kTxCursorProgram | kTxTap2Dis | kTxTap3Dis);
    v |= 2u << kTxScalingModeShift | 6u << kTxRtermShift | (tap3_dis ? kTxTap3Dis : 0);
    d.wr(b + kTxGrp + 5 * 4, v);
    for (uint32_t ln = 0; ln < 4; ++ln) {
        const BufTrans& e = tr[levels[ln] < n ? levels[ln] : n - 1];
        d.rmw(b + tx_ln(ln) + 2 * 4, kTxSwingUpper | 7u << kTxSwingLowerShift | kTxRcompScalarMask,
              (e.dw2_swing_sel >> 3 ? kTxSwingUpper : 0) | (e.dw2_swing_sel & 7u) << kTxSwingLowerShift | 0x98);
    }
    for (uint32_t ln = 0; ln < 4; ++ln) { // per lane: a group write would overwrite the loadgen selection
        const BufTrans& e = tr[levels[ln] < n ? levels[ln] : n - 1];
        d.rmw(b + tx_ln(ln) + 4 * 4, 0x3fu << kTxPostCursor1Shift | 0x3fu << kTxPostCursor2Shift | 0x3f,
              uint32_t{e.dw4_post_cursor_1} << kTxPostCursor1Shift | uint32_t{e.dw4_post_cursor_2} << kTxPostCursor2Shift |
                  e.dw4_cursor_coeff);
    }
    for (uint32_t ln = 0; ln < 4; ++ln) {
        const BufTrans& e = tr[levels[ln] < n ? levels[ln] : n - 1];
        d.rmw(b + tx_ln(ln) + 7 * 4, kTxNScalarMask, uint32_t{e.dw7_n_scalar} << kTxNScalarShift);
    }
    d.wr(b + kTxGrp + 5 * 4, d.rd(b + tx_ln(0) + 5 * 4) | kTxTrainingEn);
}

// PORT_CL_DW10 Static Power Down of the unused lanes, without lane reversal
template <class D> void power_up_lanes(D& d, uint32_t phy, uint32_t lanes) {
    const uint32_t mask = lanes == 1 ? 0xeu : lanes == 2 ? 0xcu : 0;
    d.rmw(base(phy) + kClDw10, 0xfu << 4, mask << 4);
}

} // namespace fb::intel::combo
