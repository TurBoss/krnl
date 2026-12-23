// Intel HSW/BDW/SKL DDI ports: port and transcoder clocks, WRPLL/SPLL/LCPLL and the SKL DPLLs, buffer translations
// and I_boost, DDI_BUF_CTL, DP_TP_CTL, TRANS_DDI_FUNC_CTL and the DDI port of dp_link_train()
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "dp_link.h"
#include "wrpll.h"

namespace fb::intel::ddi {

// Sources: BDW PRM vol 2c (05.15) and vol 11, HSW PRM vol 2c and vol 11a (12/2013), SKL PRM vol 2c and vol 12
// (05.16), KBL PRM vol 12 (1.17); i915 only where marked.

// DDI A-E (BDW vol 2c p.280 DDI_BUF_CTL, p.319 DP_TP_CTL, p.284 DDI_BUF_TRANS: ten entries of two dwords,
// p.1135 PORT_CLK_SEL; HSW vol 2c p.621, p.640, p.521)
constexpr uint32_t buf_ctl(uint32_t port) { return 0x64000 + port * 0x100; }
constexpr uint32_t dp_tp_ctl(uint32_t port) { return 0x64040 + port * 0x100; }
constexpr uint32_t buf_trans(uint32_t port, uint32_t entry) { return 0x64e00 + port * 0x60 + entry * 8; }
constexpr uint32_t port_clk_sel(uint32_t port) { return 0x46100 + port * 4; }
// TRANS_CLK_SEL of transcoders A-C (BDW p.1452); TRANS_DDI_FUNC_CTL (p.1459) at kFuncCtl + transcoder offset
// (0x1000 apart), EDP 0x6f400; SPLL_CTL p.1353 (HSW p.516), WRPLL_CTL p.1798 (HSW p.518), LCPLL_CTL p.861 (HSW p.863)
constexpr uint32_t trans_clk_sel(uint32_t trans) { return 0x46140 + trans * 4; }
inline constexpr uint32_t kFuncCtl = 0x60400, kFuncCtlEdp = 0x6f400;
inline constexpr uint32_t kSpllCtl = 0x46020, kWrpllCtl[2] = {0x46040, 0x46060}, kLcpllCtl = 0x130040;

// DDI_BUF_CTL: DP Vswing Emp Sel 27:24 picks the DDI_BUF_TRANS entry (ignored for HDMI/DVI, which use entry 9)
inline constexpr uint32_t kBufEnable = 1u << 31, kBufTransShift = 24, kBufIdle = 1u << 7, kBufLaneCapA = 1u << 4;
constexpr uint32_t port_width(uint32_t lanes) { return (lanes - 1) << 1; } // x1 000b, x2 001b, x4 011b at 3:1

// DP_TP_CTL: link training 10:8
inline constexpr uint32_t kTpEnable = 1u << 31, kTpMst = 1u << 27, kTpEnhanced = 1u << 18, kTpPatMask = 7u << 8;
inline constexpr uint32_t kTpPat1 = 0u << 8, kTpPat2 = 1u << 8, kTpIdle = 2u << 8, kTpNormal = 3u << 8, kTpPat3 = 4u << 8;
// DP_TP_CTL FDI Auto Train Enable 15, only with the DDI function in FDI mode (HSW vol 2c p.623)
inline constexpr uint32_t kTpFdiAutoTrain = 1u << 15;
// DP_TP_STATUS of DDI B-E, none for DDI A: Min Idles Sent 25, FDI Auto Train Done 12 (HSW vol 2c p.625-627)
constexpr uint32_t dp_tp_status(uint32_t port) { return 0x64044 + port * 0x100; }
inline constexpr uint32_t kTpStatusMinIdles = 1u << 25, kTpStatusFdiDone = 1u << 12;

// PORT_CLK_SEL 31:29
inline constexpr uint32_t kClkLcpll2700 = 0u << 29, kClkLcpll1350 = 1u << 29, kClkLcpll810 = 2u << 29;
inline constexpr uint32_t kClkSpll = 3u << 29, kClkWrpll1 = 4u << 29, kClkWrpll2 = 5u << 29, kClkNone = 7u << 29;
// TRANS_CLK_SEL 31:29: 000b none, DDI B-E 010b-101b
constexpr uint32_t trans_clk(uint32_t port) { return (port + 1) << 29; }
inline constexpr uint32_t kTransClkNone = 0;

// SPLL_CTL: enable, muxed SSC reference 29:28, 810 or 1350 MHz 27:26
inline constexpr uint32_t kSpllEnable = 1u << 31, kSpllRefMuxed = 1u << 28, kSpll810 = 0u << 26, kSpll1350 = 1u << 26;

// TRANS_DDI_FUNC_CTL: DDI Select 30:28 (DDI B = 1), mode 26:24, 8 bpc 22:20, sync polarity 17:16, EDP input 14:12
inline constexpr uint32_t kFuncEnable = 1u << 31, kFuncPortShift = 28, kFuncModeShift = 24;
inline constexpr uint32_t kModeHdmi = 0, kModeDvi = 1, kModeDpSst = 2, kModeDpMst = 3, kModeFdi = 4;
inline constexpr uint32_t kFuncBpc8 = 0u << 20, kFuncVsyncHigh = 1u << 17, kFuncHsyncHigh = 1u << 16;
inline constexpr uint32_t kFuncEdpPipe[3] = {0u << 12, 5u << 12, 6u << 12};
// EDP input A On/Off: planes A through the power well, with the panel fitter (HSW vol 2c p.607)
inline constexpr uint32_t kFuncEdpAOnOff = 4u << 12;
// PIPE_MSA_MISC at kMsaMisc + transcoder offset (HSW vol 2c p.690-691): MISC0 bit 0 synchronous clock (required before
// enabling DP), 7:5 = 001b 8 bpc, 2:1 = 00b RGB (DisplayPort MSA MISC0)
inline constexpr uint32_t kMsaMisc = 0x60410, kMsaSync8Bpc = 1u << 5 | 1u;

// The LCPLL output that clocks a DP link, kClkNone for rates it has no output for
constexpr uint32_t dp_port_clk(uint32_t rate_khz) {
    return rate_khz == 540000 ? kClkLcpll2700 : rate_khz == 270000 ? kClkLcpll1350 : rate_khz == 162000 ? kClkLcpll810 : kClkNone;
}

// LCPLL_CTL CD Frequency Select 27:26 (BDW vol 2c p.861)
inline uint32_t bdw_cdclk_khz(uint32_t lcpll_ctl) {
    static constexpr uint32_t kKhz[4] = {450000, 540000, 337500, 675000};
    return kKhz[lcpll_ctl >> 26 & 3];
}

// HSW: 450 MHz, or the alternate 540 MHz (337.5 MHz on ULX; ULT has none); the fuse FUSE_STRAP Display CDCLK
// Limit forces 450 MHz (HSW vol 2c p.863 LCPLL_CTL, FUSE_STRAP 0x42014 bit 24)
inline constexpr uint32_t kFuseStrap = 0x42014, kFuseCdclkLimit = 1u << 24;
inline uint32_t hsw_cdclk_khz(uint32_t lcpll_ctl, uint32_t fuse_strap, bool ulx) {
    if ((fuse_strap & kFuseCdclkLimit) || (lcpll_ctl >> 26 & 3) != 1) return 450000;
    return ulx ? 337500 : 540000;
}

// AUX channel control: DDI A in the CPU (DDI_AUX_CTL 0x64010, input clock cdclk), DDI B-D in the PCH (DP_AUX_CTL
// 0xe4110 + 0x100 per port, input clock the raw clock: 125 MHz on LPT-H, 24 MHz on LPT-LP); BDW vol 2c p.276-278
// and p.313-314, HSW vol 2c p.617-619 and p.822
constexpr uint32_t aux_ctl(uint32_t port) { return port ? 0xe4010 + port * 0x100 : 0x64010; }
inline constexpr uint32_t kRawLptHKhz = 125000, kRawLptLpKhz = 24000;
// LPT-H: retry with divider 72 after failures at 63 (BDW vol 2c p.314)
inline constexpr uint32_t kAuxDivLptHRetry = 72;

// Send bits: 1600 us timeout, 6 us precharge (the default), 2X bit clock divider nearest to 2 MHz from the input clock
constexpr uint32_t aux_send(uint32_t input_khz) { return 3u << 26 | 3u << 16 | (input_khz + 1000) / 2000; }
constexpr uint32_t aux_send_div(uint32_t div) { return 3u << 26 | 3u << 16 | div; }

struct BufTrans {
    uint32_t dw0, dw1;
};

// BDW vol 11 p.151-152 DDI_BUF_TRANS (PRM): entries 0-8 for DP and eDP 1.4 (DP swing level 0-2 with pre-emphasis
// 3-0 remaining), entry 9 one of the HDMI/DVI values
inline constexpr BufTrans kBdwDp[9] = {
    {0x00ffffff, 0x0007000e}, {0x00d75fff, 0x000e000a}, {0x00beffff, 0x00140006}, {0x80b2cfff, 0x001b0002},
    {0x00ffffff, 0x000e000a}, {0x00db6fff, 0x00160005}, {0x80c71fff, 0x001a0002},
    {0x00f7dfff, 0x00180004}, {0x80d75fff, 0x001b0002},
};
inline constexpr BufTrans kBdwEdp[9] = {
    {0x00ffffff, 0x00000012}, {0x00ebafff, 0x00020011}, {0x00c71fff, 0x0006000f}, {0x00aaafff, 0x000e000a},
    {0x00ffffff, 0x00020011}, {0x00db6fff, 0x0005000f}, {0x00beefff, 0x000a000c},
    {0x00ffffff, 0x0005000f}, {0x00db6fff, 0x000a000c},
};
// BDW vol 11 p.153 (PRM), mV non-transition/transition: 400/400, 400/600, 400/800, 450/450 (recommended for an HDMI
// active level shifter), 600/600, 600/800, 600/1000, 800/800, 800/1000 (recommended for an HDMI cost reduced level
// shifter and DP dual mode), 1000/1000.
inline constexpr BufTrans kBdwHdmi[10] = {
    {0x00ffffff, 0x0007000e}, {0x00d75fff, 0x000e000a}, {0x00beffff, 0x00140006}, {0x00ffffff, 0x0009000d},
    {0x00ffffff, 0x000e000a}, {0x00d7ffff, 0x00140006}, {0x80cb2fff, 0x001b0002}, {0x00ffffff, 0x00140006},
    {0x80e79fff, 0x001b0002}, {0x80ffffff, 0x001b0002},
};
inline constexpr uint32_t kBdwHdmiActiveShifter = 3, kBdwHdmiDualMode = 8;
// Default without VBT: the PRM names none; i915's (intel_ddi_buf_trans.c:143), 800/800 mV, until VBT is parsed
inline constexpr uint32_t kBdwHdmiDefault = 7;

// HSW vol 11a p.222 DDI_BUF_TRANS for DP (PRM); HSW has no separate eDP table
inline constexpr BufTrans kHswDp[9] = {
    {0x00ffffff, 0x0006000e}, {0x00d75fff, 0x0005000a}, {0x00c30fff, 0x00040006}, {0x80aaafff, 0x000b0000},
    {0x00ffffff, 0x0005000a}, {0x00d75fff, 0x000c0004}, {0x80c30fff, 0x000b0000},
    {0x00ffffff, 0x00040006}, {0x80d75fff, 0x000b0000},
};
// HSW vol 11a p.223-224 HDMI/DVI entry 9 (PRM, equal to i915 intel_ddi_buf_trans.c:53-67), mV non-transition/
// transition: 400/400, 400/500, 400/600, 600/600, 600/750, 600/900, 800/800, 800/1000, 850/850, 900/900, 950/950,
// 1000/1000. The PRM's recommended value is 6, also i915's default without VBT (:72).
inline constexpr BufTrans kHswHdmi[12] = {
    {0x00ffffff, 0x0006000e}, {0x00e79fff, 0x000e000c}, {0x00d75fff, 0x0005000a}, {0x00ffffff, 0x0005000a},
    {0x00e79fff, 0x001d0007}, {0x00d75fff, 0x000c0004}, {0x00ffffff, 0x00040006}, {0x80e79fff, 0x00030002},
    {0x00ffffff, 0x00140005}, {0x00ffffff, 0x000c0004}, {0x00ffffff, 0x001c0003}, {0x80ffffff, 0x00030002},
};
inline constexpr uint32_t kHswHdmiDefault = 6;
// HSW vol 11a p.223 DDI_BUF_TRANS for FDI (PRM, equal to i915 intel_ddi_buf_trans.c:36-46), entries 0-8 of DDI E
inline constexpr BufTrans kHswFdi[9] = {
    {0x00ffffff, 0x0007000e}, {0x00d75fff, 0x000f000a}, {0x00c30fff, 0x00060006}, {0x00aaafff, 0x001e0000},
    {0x00ffffff, 0x000f000a}, {0x00d75fff, 0x00160004}, {0x00c30fff, 0x001e0000},
    {0x00ffffff, 0x00060006}, {0x00d75fff, 0x001e0000},
};

// Highest pre-emphasis level per swing level that the entries 0-8 have, and the first entry of each swing level
inline constexpr uint8_t kMaxPreemph[3] = {3, 2, 1};
inline constexpr uint8_t kEntryOfSwing[3] = {0, 4, 7};

// DP swing and pre-emphasis levels, lowered to what entries 0-8 have
inline void clamp_levels(uint8_t& vs, uint8_t& pe) {
    if (vs > 2) vs = 2;
    if (pe > kMaxPreemph[vs]) pe = kMaxPreemph[vs];
}
constexpr uint32_t dp_entry(uint8_t vs, uint8_t pe) { return kEntryOfSwing[vs] + pe; }

// Entries 0-8 from `dp` (kBdwDp, kBdwEdp or kHswDp), entry 9 the HDMI/DVI value
template <class D> void load_buf_trans(D& d, uint32_t port, const BufTrans (&dp)[9], const BufTrans& hdmi) {
    for (uint32_t i = 0; i < 9; ++i) d.wr(buf_trans(port, i), dp[i].dw0), d.wr(buf_trans(port, i) + 4, dp[i].dw1);
    d.wr(buf_trans(port, 9), hdmi.dw0), d.wr(buf_trans(port, 9) + 4, hdmi.dw1);
}

// WRPLL n enabled with its dividers, then the warmup (BDW vol 11 p.102 DisplayPort enable step 3b: 20 us; the PLL has
// no lock bit)
template <class D> void wrpll_enable(D& d, uint32_t n, const Wrpll& w) {
    d.wr(kWrpllCtl[n], w.ctl);
    (void)d.rd(kWrpllCtl[n]);
    d.delay_us(20);
}

// SKL DPLL0-3 (SKL vol 12 p.130-131, vol 2c p.526 DPLL_CTRL1, p.530 DPLL_CTRL2, p.533 DPLL_STATUS, p.523-524
// DPLL_CFGCR1/2 of DPLL1-3): enabled through LCPLL1_CTL, LCPLL2_CTL, WRPLL_CTL1 and WRPLL_CTL2 bit 31 (p.1110-1111,
// part 2 p.1321). DPLL0 also clocks cdclk; DP takes DPLL1, 3 and 2 in this order, DPLL2 last (vol 12 p.127).
inline constexpr uint32_t kDpllCtrl1 = 0x6c058, kDpllCtrl2 = 0x6c05c, kDpllStatus = 0x6c060;
inline constexpr uint32_t kSklPllCtl[4] = {0x46010, 0x46014, 0x46040, 0x46060}, kSklPllEnable = 1u << 31;
constexpr uint32_t dpll_cfgcr1(uint32_t n) { return 0x6c040 + (n - 1) * 8; }
constexpr uint32_t dpll_cfgcr2(uint32_t n) { return 0x6c044 + (n - 1) * 8; }
inline constexpr uint8_t kSklDpOrder[3] = {1, 3, 2};

// DPLL_CTRL1, six bits per DPLL: override 0, link rate 3:1, SSC 4, HDMI mode 5
inline constexpr uint32_t kCtrl1Override = 1, kCtrl1Ssc = 1u << 4, kCtrl1Hdmi = 1u << 5;
constexpr uint32_t ctrl1_shift(uint32_t n) { return n * 6; }
// The link rate code of a DP rate: 2700 MHz (5.4 GHz), 1350, 810, 1620, 1080, 2160 MHz; ~0u for others
constexpr uint32_t skl_rate_code(uint32_t rate_khz) {
    switch (rate_khz) {
    case 540000: return 0; case 270000: return 1; case 162000: return 2;
    case 324000: return 3; case 216000: return 4; case 432000: return 5;
    default: return ~0u;
    }
}
// DPLL_CTRL2 per DDI: select override 3p, clock select 3p+2:3p+1, clock off 15+p
constexpr uint32_t ctrl2_map(uint32_t port, uint32_t n) { return (1u | n << 1) << port * 3; }
constexpr uint32_t ctrl2_mask(uint32_t port) { return 7u << port * 3; }
constexpr uint32_t ctrl2_off(uint32_t port) { return 1u << (15 + port); }
constexpr uint32_t dpll_lock(uint32_t n) { return 1u << n * 8; }

// CDCLK_CTL CD Frequency Decimal 10:0, U10.1 of the frequency in MHz less one (SKL vol 2c p.325)
constexpr uint32_t skl_cdclk_khz(uint32_t cdclk_ctl) { return ((cdclk_ctl & 0x7ff) + 2) * 500; }

// SKL I_boost: DISPIO_CR_TX_BMU_CR0 balance leg disable 27:23 must be 0, select 3 bits per DDI from bit 8; it applies
// to DDI_BUF_TRANS entries with Balance Leg Enable, dword 0 bit 31 (vol 2c p.498, vol 12 p.181)
inline constexpr uint32_t kDispioCrTxBmuCr0 = 0x6c00c, kBalanceLegDisable = 0x1fu << 23, kBalanceLeg = 1u << 31;
constexpr uint32_t balance_leg_shift(uint32_t port) { return 8 + port * 3; }

// SKL/KBL DP entries 0-8 and the I_boost of their balance leg entries (1 or 3)
struct SklDpTrans {
    BufTrans e[9];
    uint32_t iboost;
};

// SKL vol 12 p.181-182 (PRM), DP: H and S, U, Y
inline constexpr SklDpTrans kSklDpHs = {{{0x00002016, 0xa0}, {0x00005012, 0x9b}, {0x00007011, 0x88}, {0x80009010, 0xc0},
                                         {0x00002016, 0x9b}, {0x00005012, 0x88}, {0x80007011, 0xc0},
                                         {0x00002016, 0xdf}, {0x80005012, 0xc0}}, 1};
inline constexpr SklDpTrans kSklDpU = {{{0x0000201b, 0xa2}, {0x00005012, 0x88}, {0x80007011, 0xcd}, {0x80009010, 0xc0},
                                        {0x0000201b, 0x9d}, {0x80005012, 0xc0}, {0x80007011, 0xc0},
                                        {0x00002016, 0x88}, {0x80005012, 0xc0}}, 1};
inline constexpr SklDpTrans kSklDpY = {{{0x00000018, 0xa2}, {0x00005012, 0x88}, {0x80007011, 0xcd}, {0x80009010, 0xc0},
                                        {0x00000018, 0x9d}, {0x80005012, 0xc0}, {0x80007011, 0xc0},
                                        {0x00000018, 0x88}, {0x80005012, 0xc0}}, 3};
// KBL vol 12 p.187-188 (PRM), DP: H and S, U, Y; eDP and HDMI reuse the SKL values
inline constexpr SklDpTrans kKblDpHs = {{{0x00002016, 0xa0}, {0x00005012, 0x9b}, {0x00007011, 0x88}, {0x80009010, 0xc0},
                                         {0x00002016, 0x9b}, {0x00005012, 0x88}, {0x80007011, 0xc0},
                                         {0x00002016, 0x97}, {0x80005012, 0xc0}}, 1};
inline constexpr SklDpTrans kKblDpU = {{{0x0000201b, 0xa1}, {0x00005012, 0x88}, {0x80007011, 0xcd}, {0x80009010, 0xc0},
                                        {0x0000201b, 0x9d}, {0x80005012, 0xc0}, {0x80007011, 0xc0},
                                        {0x00002016, 0x4f}, {0x80005012, 0xc0}}, 3};
inline constexpr SklDpTrans kKblDpY = {{{0x00001017, 0xa1}, {0x00005012, 0x88}, {0x80007011, 0xcd}, {0x8000800f, 0xc0},
                                        {0x00001017, 0x9d}, {0x80005012, 0xc0}, {0x80007011, 0xc0},
                                        {0x00001017, 0x4c}, {0x80005012, 0xc0}}, 3};
// SKL vol 12 p.182-183 (PRM), eDP with low voltage swings: H and S, U, Y; entry 9 the fail safe level
inline constexpr BufTrans kSklEdpHs[10] = {{0x18, 0xa8}, {0x4013, 0xa9}, {0x7011, 0xa2}, {0x9010, 0x9c}, {0x18, 0xa9},
                                           {0x6013, 0xa2}, {0x7011, 0xa6}, {0x18, 0xab}, {0x7013, 0x9f}, {0x18, 0xdf}};
inline constexpr BufTrans kSklEdpU[10] = {{0x18, 0xa8}, {0x4013, 0xa9}, {0x7011, 0xa2}, {0x9010, 0x9c}, {0x18, 0xa9},
                                          {0x6013, 0xa2}, {0x7011, 0xa6}, {0x2016, 0xab}, {0x5013, 0x9f}, {0x18, 0xdf}};
inline constexpr BufTrans kSklEdpY[10] = {{0x18, 0xa8}, {0x4013, 0xab}, {0x7011, 0xa4}, {0x9010, 0xdf}, {0x18, 0xaa},
                                          {0x6013, 0xa4}, {0x7011, 0x9d}, {0x18, 0xa0}, {0x6012, 0xdf}, {0x18, 0x8a}};
// SKL vol 12 p.183 (PRM), HDMI/DVI entry 9, mV non-transition/transition: 400/400, 400/600, 400/800, 450/450,
// 600/600, 600/800, 600/1000, 800/800, 800/1000 (the recommended default), 1000/1250, 1200/1200. Balance leg
// entries take I_boost 1 on U, H and S, 3 on Y.
inline constexpr BufTrans kSklHdmi[11] = {{0x18, 0xac}, {0x5012, 0x9d}, {0x7011, 0x88}, {0x18, 0xa1},
                                          {0x18, 0x98}, {0x4013, 0x88}, {0x80006012, 0xcd}, {0x18, 0xdf},
                                          {0x80003015, 0xcd}, {0x80003015, 0xc0}, {0x80000018, 0xc0}};
inline constexpr BufTrans kSklHdmiY[11] = {{0x18, 0xa1}, {0x5012, 0xdf}, {0x80007011, 0xcb}, {0x18, 0xa4},
                                           {0x18, 0x9d}, {0x4013, 0x80}, {0x80006013, 0xc0}, {0x18, 0x8a},
                                           {0x80003015, 0xc0}, {0x80003015, 0xc0}, {0x80000018, 0xc0}};
inline constexpr uint32_t kSklHdmiDefault = 8, kSklHdmiIboost = 1, kSklHdmiYIboost = 3;

// I_boost of `port`, also on the DDI E lanes when DDI A runs x4 (vol 12 p.181)
template <class D> void skl_iboost(D& d, uint32_t port, uint32_t iboost, bool a_x4) {
    uint32_t clr = kBalanceLegDisable | 7u << balance_leg_shift(port), set = iboost << balance_leg_shift(port);
    if (a_x4) clr |= 7u << balance_leg_shift(4), set |= iboost << balance_leg_shift(4);
    d.rmw(kDispioCrTxBmuCr0, clr, set);
}

// The port of dp_link_train(): levels through the DDI_BUF_CTL entry select (BDW vol 11 p.102 DisplayPort enable
// sequence step 4). BDW DDI A (eDP) stays in pattern 1 until the driver sets normal after TRANS_CONF (step 5k); SKL
// sets normal before the transcoder on all ports (SKL vol 12 p.112 step 5g).
template <class D> struct DpPort {
    D& d;
    uint32_t port;
    uint32_t buf_extra = 0; // DDI A lane capability
    uint32_t entry = 0;
    bool edp_late_normal = true; // BDW, HSW

    void levels(DpLink& l) {
        for (uint32_t ln = 0; ln < 4; ++ln) clamp_levels(l.vswing[ln], l.preemph[ln]);
        entry = dp_entry(l.vswing[0], l.preemph[0]); // dp_link_train() drives all lanes alike
        const uint32_t ctl = d.rd(buf_ctl(port));
        if (ctl & kBufEnable) d.wr(buf_ctl(port), (ctl & ~(0xfu << kBufTransShift)) | entry << kBufTransShift);
    }
    uint8_t max_swing() const { return 2; }
    uint8_t max_preemph(uint8_t vs) const { return kMaxPreemph[vs > 2 ? 2 : vs]; }
    void lanes_up(const DpLink&) const {}
    void enable(const DpLink& l) const {
        d.wr(dp_tp_ctl(port), kTpEnable | kTpPat1 | (l.enhanced ? kTpEnhanced : 0));
        (void)d.rd(dp_tp_ctl(port));
        d.wr(buf_ctl(port), kBufEnable | entry << kBufTransShift | port_width(l.lanes) | buf_extra);
        (void)d.rd(buf_ctl(port));
        d.delay_us(600); // > 518 us for the buffers (step 4e)
    }
    // Source pattern 1-3, 0 normal; no TPS4 (dp_link_train() asks for it only above HBR2)
    void pattern(uint32_t n) const {
        static constexpr uint32_t kPat[5] = {kTpNormal, kTpPat1, kTpPat2, kTpPat3, kTpPat3};
        if (n == 0 && port == 0 && edp_late_normal) return;
        d.rmw(dp_tp_ctl(port), kTpPatMask, kPat[n]);
    }
};

} // namespace fb::intel::ddi
