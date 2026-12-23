// Intel Sandy and Ivy Bridge mode setting: PCH PLLs, FDI, PCH transcoders, the CPU eDP port and the PCH ports
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Enable and disable orders of the PRM "Display Mode Set Sequence" (SNB vol. 3 part 2 section 1.1.2, IVB vol. 3
// part 3 section 2.1); register bits of the same volumes, PCH parts SNB vol. 3 part 3 and IVB vol. 3 part 4.

#include "drivers/intel-common/dp_link.h"
#include "gen6.h"
#include "regs.h"

namespace fb::gen6 {

namespace {

constexpr uint32_t kRefKhz = 120000, kFdiLinkKhz = 270000, kBpp = 24, kFrameUs = 100000, kPanelUs = 5000000;

uint32_t at(uint32_t pipe) { return pipe * reg::kPipeStride; }

// N, M1 and M2 as programmed (actual - 2): intel_dpll.c:201 ilk_limits_dac, :214 ilk_limits_single_lvds,
// :227 ilk_limits_dual_lvds; within the PRM DPLL table (N 3-8, M 79-127, P1 1-8, VCO 1760-3510 MHz)
struct Limit {
    uint32_t n[2], m[2], m1[2], m2[2], p[2], p1[2], p2_slow, p2_fast;
};
constexpr Limit kLimDac{{1, 5}, {79, 127}, {12, 22}, {5, 9}, {5, 80}, {1, 8}, 10, 5};
constexpr Limit kLimLvds1{{1, 3}, {79, 118}, {12, 22}, {5, 9}, {28, 112}, {2, 8}, 14, 14};
constexpr Limit kLimLvds2{{1, 3}, {79, 127}, {12, 22}, {5, 9}, {14, 56}, {2, 8}, 7, 7};
constexpr uint32_t kVcoMin = 1760000, kVcoMax = 3510000, kP2Limit = 225000, kDotMin = 25000, kDotMax = 350000;

struct Divs {
    uint32_t n = 0, m1 = 0, m2 = 0, p1 = 0, p2 = 0;
};
// g4x_dp.c:39 pch_dpll[]: the link clocks of PCH DP
constexpr Divs kDp162{1, 12, 9, 2, 10}, kDp270{2, 14, 8, 1, 10};

uint32_t divs_m(const Divs& v) { return 5 * (v.m1 + 2) + v.m2 + 2; }
uint64_t divs_vco(const Divs& v) { return uint64_t{kRefKhz} * divs_m(v) / (v.n + 2); }

// The dividers closest to the clock within 0.5 %, the smallest N first
bool dpll_find(uint32_t khz, const Limit& l, Divs& best) {
    if (khz < kDotMin || khz > kDotMax) return false;
    uint32_t err = khz / 200 + 1;
    bool found = false;
    Divs v;
    v.p2 = khz > kP2Limit ? l.p2_fast : l.p2_slow;
    for (v.n = l.n[0]; v.n <= l.n[1]; ++v.n)
        for (v.m1 = l.m1[1]; v.m1 >= l.m1[0]; --v.m1)
            for (v.m2 = l.m2[1]; v.m2 >= l.m2[0] && v.m2 < v.m1; --v.m2) {
                const uint32_t m = divs_m(v);
                const uint64_t vco = divs_vco(v);
                if (m < l.m[0] || m > l.m[1] || vco < kVcoMin || vco > kVcoMax) continue;
                for (v.p1 = l.p1[1]; v.p1 >= l.p1[0]; --v.p1) {
                    const uint32_t p = v.p1 * v.p2;
                    if (p < l.p[0] || p > l.p[1]) continue;
                    const auto dot = static_cast<uint32_t>(vco / p);
                    const uint32_t diff = dot > khz ? dot - khz : khz - dot;
                    if (diff < err) err = diff, best = v, found = true;
                }
            }
    return found;
}

// PRM DPLL_FP: CB tune below an M/N ratio of 21 with the actual N divider
uint32_t fp_value(const Divs& v) {
    return v.n << 16 | v.m1 << 8 | v.m2 | (divs_m(v) < 21 * (v.n + 2) ? reg::kFpCbTune : 0u);
}

struct Plan {
    Port port = Port::kCount;
    Sink sink = Sink::kNone;
    modes::ModeTiming t;
    uint32_t pipe = 0;
    bool pch = true;          // through FDI and a PCH transcoder, else the CPU eDP port
    uint32_t fdi_lanes = 0;
    intel::DpMn pipe_mn;      // FDI or the CPU eDP link
    intel::DpMn dp_mn;        // the PCH DP link, in the transcoder
    intel::DpLink dp;
    uint32_t dpll = 0, fp = 0;
    bool lvds_dual = false, ssc = false;
    bool fdi_share = false;   // Ivy Bridge: FDI B and C share the lanes
};

uint32_t port_sel(Port p) { return static_cast<uint32_t>(p) - 1; } // B, C, D in TRANS_DP_CTL

uint32_t port_reg(Port p, Sink s) {
    switch (p) {
    case Port::kA: return reg::kDpA;
    case Port::kCrt: return reg::kPchDac;
    case Port::kLvds: return reg::kPchLvds;
    default: return is_dp(s) ? pch_dp(p) : reg::kPchHdmiB + port_sel(p) * 0x10;
    }
}

uint32_t sync_bits(const modes::ModeTiming& t) {
    return (t.flags & modes::kModePVSync ? reg::kPortVsHigh : 0u) | (t.flags & modes::kModePHSync ? reg::kPortHsHigh : 0u);
}

// FDI B and C share lanes on Ivy Bridge (PRM FDI_RX_CTL, SOUTH_CHICKEN1 bit 12): B takes 4 lanes only with C off and
// shares them else, as the PRM recommends for 1 or 2 lanes; the share changes only with B and C off.
bool fdi_lanes(Device& d, uint32_t pipe, uint32_t lanes, bool& share) {
    share = !d.snb() && d.rd(reg::kSouthChicken1) & reg::kFdiBcBifurcation;
    if (d.snb() || pipe == 0) return lanes <= 4 || d.fail("display: mode needs more than 4 FDI lanes");
    const uint32_t rx = d.rd(reg::kFdiRxCtl + at(pipe == 1 ? 2 : 1));
    const bool other = rx & reg::kFdiEnable, want = pipe == 2 || lanes <= 2;
    if (lanes > 2 && (pipe == 2 || other)) return d.fail("display: FDI B and C have 2 lanes each");
    if (pipe == 2 && other && (rx >> 19 & 7) + 1 > 2) return d.fail("display: FDI B takes all 4 lanes");
    if (want != share && other) return d.fail("display: FDI lane sharing cannot change while FDI B or C is on");
    share = want;
    return true;
}

bool make_plan(Device& d, Port port, const modes::ModeTiming& t, Plan& pl) {
    const Output& o = d.disp.outputs[static_cast<uint32_t>(port)];
    if (o.sink == Sink::kNone) return d.fail("display: no sink on that port");
    if (t.flags & modes::kModeInterlace) return d.fail("display: interlaced modes are not set");
    if (o.max_clock && t.clock > o.max_clock) return d.fail("display: pixel clock above what the sink takes");
    if (is_panel(o.sink) && d.disp.pps_port != port) return d.fail("display: the power sequencer serves another panel");
    pl.port = port, pl.sink = o.sink, pl.t = t, pl.pipe = d.disp.pipe / reg::kPipeStride;
    pl.pch = port != Port::kA;
    if (is_dp(o.sink) && !dp_config(o, t, pl.dp)) return d.fail("display: mode exceeds the DP link");
    if (!pl.pch) {
        intel::dp_m_n(t.clock, kBpp, pl.dp.lanes, pl.dp.rate, pl.pipe_mn);
        return true;
    }
    // ilk_fdi_compute_config(): 5 % spread headroom over 8 data bits per lane and link clock
    pl.fdi_lanes = static_cast<uint32_t>((uint64_t{t.clock} * kBpp * 21 / 20 + kFdiLinkKhz * 8 - 1) / (kFdiLinkKhz * 8));
    if (!fdi_lanes(d, pl.pipe, pl.fdi_lanes, pl.fdi_share)) return false;
    intel::dp_m_n(t.clock, kBpp, pl.fdi_lanes, kFdiLinkKhz, pl.pipe_mn);
    Divs v;
    uint32_t mode = reg::kDpllModeDac | reg::kDpllHighSpeed;
    if (is_dp(o.sink)) {
        v = pl.dp.rate == 162000 ? kDp162 : kDp270;
        intel::dp_m_n(t.clock, kBpp, pl.dp.lanes, pl.dp.rate, pl.dp_mn);
    } else if (o.sink == Sink::kLvds) {
        // dual channel as the firmware set the port, else above the single channel clock range of the PRM
        const uint32_t lvds = d.rd(reg::kPchLvds);
        pl.lvds_dual = lvds & reg::kPortEnable ? (lvds & reg::kLvdsPowerB) == reg::kLvdsPowerB : t.clock > 112000;
        const uint32_t pll = d.rd(reg::kDpllSel) >> (4 * pl.pipe) & 1;
        pl.ssc = lvds & reg::kPortEnable && (d.rd(reg::kPchDpll + 4 * pll) & 7u << 13) == reg::kDpllRefSsc;
        if (!dpll_find(t.clock, pl.lvds_dual ? kLimLvds2 : kLimLvds1, v)) return d.fail("display: no PLL dividers for the panel");
        mode = reg::kDpllModeLvds;
    } else if (!dpll_find(t.clock, kLimDac, v)) return d.fail("display: no PLL dividers for the clock");
    else if (o.sink == Sink::kVga) mode = reg::kDpllModeDac;
    const bool fast = v.p2 == kLimDac.p2_fast || v.p2 == kLimLvds2.p2_slow;
    const uint32_t p1 = 1u << (v.p1 - 1);
    pl.fp = fp_value(v);
    pl.dpll = reg::kDpllVco | mode | (fast ? reg::kDpllP2Fast : 0u) | p1 << 16 | p1 | (pl.ssc ? reg::kDpllRefSsc : 0u);
    return true;
}

// The PCH PLL that is free or already belongs to this transcoder
uint32_t pick_pll(const Device& d, uint32_t t) {
    const uint32_t sel = d.rd(reg::kDpllSel);
    uint32_t used = 0;
    for (uint32_t i = 0; i < (d.snb() ? 2u : 3u); ++i)
        if (i != t && sel >> (4 * i + 3) & 1) used |= 1u << (sel >> (4 * i) & 1);
    const uint32_t want = t < 2 ? t : 0;
    return used >> want & 1 ? 1 - want : want;
}

// PRM disable sequence for whatever the pipe drives
void pipe_off(Device& d, uint32_t pipe) {
    const uint32_t a = at(pipe), t = pipe;
    Port port = Port::kCount;
    const bool lit = pipe_port(d, pipe, port);
    const bool pch_dp_port = lit && port >= Port::kB && port <= Port::kD && d.rd(reg::kTransDpCtl + at(t)) & reg::kTransDpOn;
    if (lit && port == d.disp.pps_port && d.rd(reg::kPpStatus) & reg::kPpOn) {
        d.wr(reg::kPpControl, ((d.rd(reg::kPpControl) & 0xffff) & ~reg::kPpBacklight) | reg::kPpUnlock);
        (void)panel_power(d, false);
    }
    planes_off(d, pipe);
    if (d.rd(a + reg::kPipeConf) & reg::kPipeEnable) {
        d.wr(a + reg::kPipeConf, d.rd(a + reg::kPipeConf) & ~reg::kPipeEnable);
        if (!d.wait(a + reg::kPipeConf, reg::kPipeState, 0, kFrameUs)) d.log("display: pipe did not stop ", pipe);
    }
    if (pch_dp_port) d.rmw(pch_dp(port), reg::kPortEnable, 0);
    fitter_off(d, pipe);
    if (lit && port == Port::kA) {
        d.rmw(reg::kDpA, reg::kPortEnable, 0);
        d.rmw(reg::kDpA, reg::kDpPllEnable, 0);
        d.delay_us(200);
        d.rmw(reg::kDrefCtl, reg::kDrefCpuMask, 0);
        d.delay_us(200);
        return;
    }
    const uint32_t tx = reg::kFdiTxCtl + a, rx = reg::kFdiRxCtl + at(t);
    const uint32_t tx_pat = d.snb() ? 3u << 28 : 3u << 8;
    if (d.rd(tx) & reg::kFdiEnable || d.rd(rx) & reg::kFdiEnable) {
        d.wr(tx, d.rd(tx) & ~(reg::kFdiEnable | reg::kFdiAutoTrain | tx_pat));
        d.wr(rx, d.rd(rx) & ~(reg::kFdiEnable | reg::kFdiAutoTrain | 3u << 8));
        d.delay_us(100);
    }
    if (lit && !pch_dp_port) d.rmw(port_reg(port, Sink::kHdmi), reg::kPortEnable, 0); // HDMI, DAC or LVDS
    const uint32_t tc = reg::kTransConf + at(t);
    if (d.rd(tc) & reg::kPipeEnable) {
        d.wr(tc, d.rd(tc) & ~reg::kPipeEnable);
        if (!d.wait(tc, reg::kPipeState, 0, kFrameUs)) d.log("display: transcoder did not stop ", t);
    }
    if (!d.snb()) d.rmw(reg::kTransChicken2 + at(t), reg::kTimingOverride, 0);
    d.wr(reg::kTransDpCtl + at(t), reg::kTransDpNone);
    const uint32_t sel = d.rd(reg::kDpllSel);
    if (sel >> (4 * t + 3) & 1) {
        const uint32_t pll = sel >> (4 * t) & 1;
        d.wr(reg::kDpllSel, sel & ~(1u << (4 * t + 3)));
        bool shared = false;
        for (uint32_t i = 0; i < (d.snb() ? 2u : 3u); ++i)
            shared |= i != t && sel >> (4 * i + 3) & 1 && (sel >> (4 * i) & 1) == pll;
        if (!shared) d.rmw(reg::kPchDpll + 4 * pll, reg::kDpllVco, 0);
    }
    if (d.rd(rx) & (reg::kFdiPcdclk | reg::kFdiRxPll) || d.rd(tx) & reg::kFdiTxPll) {
        d.rmw(rx, reg::kFdiPcdclk, 0);
        d.delay_us(100);
        d.rmw(tx, reg::kFdiTxPll, 0);
        d.rmw(rx, reg::kFdiRxPll, 0);
        d.delay_us(100);
    }
}

// The reference of the PCH PLLs and FDI, SSC for a panel that had it, the 120 MHz output to the CPU for eDP A
void refclk(Device& d, const Plan& pl) {
    const uint32_t old = d.rd(reg::kDrefCtl);
    uint32_t v = (old & ~reg::kDrefNonspreadMask) | reg::kDrefNonspreadOn;
    if (pl.ssc) v = (v & ~reg::kDrefSscMask) | reg::kDrefSscOn | reg::kDrefSsc1;
    if (v != old) d.wr(reg::kDrefCtl, v), d.delay_us(200);
    if (!pl.pch && !(v & reg::kDrefCpuMask)) {
        d.wr(reg::kDrefCtl, v | reg::kDrefCpuNonspread);
        d.delay_us(200); // also the DMI latency
    }
}

// FDI vswing and pre-emphasis entries of SNB stepping B, also those of the IVB PRM FDI_TX_CTL (intel_fdi_regs.h:56-59)
constexpr uint32_t kFdiLevels[] = {0x00u << 22, 0x3au << 22, 0x39u << 22, 0x38u << 22};
constexpr uint32_t kFdiLevelMask = 0x3fu << 22;

bool fdi_lock(Device& d, uint32_t rx, uint32_t bit) {
    for (uint32_t i = 0; i < 5; ++i) {
        if (d.rd(rx + (reg::kFdiRxIir - reg::kFdiRxCtl)) & bit) {
            d.wr(rx + (reg::kFdiRxIir - reg::kFdiRxCtl), bit);
            return true;
        }
        d.delay_us(1);
    }
    return false;
}

// Sandy Bridge: pattern 1 until bit lock, pattern 2 until symbol lock, each through the vswing entries
bool fdi_train_snb(Device& d, uint32_t tx, uint32_t rx, uint32_t lanes) {
    constexpr uint32_t kTxPat = 3u << 28, kRxPat = 3u << 8;
    d.wr(tx, (d.rd(tx) & ~(kTxPat | kFdiLevelMask | 7u << 19)) | (lanes - 1) << 19 | kFdiLevels[0] | reg::kFdiEnable);
    d.wr(rx, (d.rd(rx) & ~kRxPat) | reg::kFdiEnable);
    d.delay_us(150);
    uint32_t level = 0; // pattern 2 goes on from the entry that gave bit lock
    for (uint32_t step = 0; step < 2; ++step) {
        bool ok = false;
        if (step) d.rmw(tx, kTxPat, 1u << 28), d.rmw(rx, kRxPat, 1u << 8), d.delay_us(150);
        for (; level < 4; ++level) {
            d.rmw(tx, kFdiLevelMask, kFdiLevels[level]);
            d.delay_us(500);
            if ((ok = fdi_lock(d, rx, step ? reg::kFdiSymbolLock : reg::kFdiBitLock))) break;
        }
        if (!ok) return d.fail(step ? "display: FDI symbol lock failed" : "display: FDI bit lock failed");
    }
    d.rmw(tx, kTxPat, kTxPat | reg::kFdiTxEnhanced);
    d.rmw(rx, kRxPat, kRxPat | reg::kFdiRxEnhanced);
    d.delay_us(1000);
    return true;
}

// Ivy Bridge, manual: each entry twice, links off between the attempts (PRM training failure handling)
bool fdi_train_ivb(Device& d, uint32_t tx, uint32_t rx, uint32_t lanes) {
    constexpr uint32_t kPat = 3u << 8;
    d.wr(rx + (reg::kFdiRxMisc - reg::kFdiRxCtl), 2u << 20 | 0x90); // TP1 to TP2 after 48 clocks, FDI delay 0x90
    for (uint32_t j = 0; j < 8; ++j) {
        d.wr(tx, d.rd(tx) & ~(reg::kFdiEnable | reg::kFdiAutoTrain));
        d.wr(rx, d.rd(rx) & ~(reg::kFdiEnable | reg::kFdiAutoTrain));
        d.delay_us(1);
        d.wr(rx + (reg::kFdiRxIir - reg::kFdiRxCtl), reg::kFdiBitLock | reg::kFdiSymbolLock);
        d.wr(tx, (d.rd(tx) & ~(kPat | kFdiLevelMask | 7u << 19)) | (lanes - 1) << 19 | kFdiLevels[j / 2] |
                     reg::kFdiCompositeSync | reg::kFdiEnable);
        d.wr(rx, (d.rd(rx) & ~kPat) | reg::kFdiCompositeSync | reg::kFdiEnable);
        d.delay_us(2);
        if (!fdi_lock(d, rx, reg::kFdiBitLock)) continue;
        d.rmw(tx, kPat, 1u << 8);
        d.rmw(rx, kPat, 1u << 8);
        d.delay_us(2);
        if (!fdi_lock(d, rx, reg::kFdiSymbolLock)) continue;
        d.rmw(tx, kPat, kPat | reg::kFdiTxEnhanced);
        d.rmw(rx, kPat, kPat | reg::kFdiRxEnhanced);
        d.delay_us(1000);
        d.rmw(rx, 0, reg::kFdiRxFsErrc | reg::kFdiRxFeErrc);
        return true;
    }
    return d.fail("display: FDI training failed");
}

// dp_link_train() port of the PCH DP ports: levels in 27:22, patterns in 10:8 (PRM DP_CTL)
struct PchDpPort {
    Device& d;
    uint32_t reg;
    void levels(intel::DpLink& l) { d.rmw(reg, reg::kDpLevelsMask, uint32_t{l.vswing[0]} << 25 | uint32_t{l.preemph[0]} << 22); }
    void lanes_up(intel::DpLink&) {}
    void enable(intel::DpLink&) { d.rmw(reg, 7u << 8, reg::kPortEnable); }
    void pattern(uint32_t n) { d.rmw(reg, 7u << 8, (n == 1 ? 0u : n == 2 ? 1u : 3u) << 8); }
};

// The CPU eDP port: Sandy Bridge patterns in 29:28, Ivy Bridge in 9:8; the level codes of the PRM DP_A tables, at
// most swing 2 and pre-emphasis 2 as i915 has it (g4x_dp.c:1374-1380), Ivy Bridge has no 0.6 V + 6 dB code
struct CpuEdpPort {
    Device& d;
    static constexpr uint8_t kSnb[3][3] = {{0x00, 0x01, 0x3a}, {0x00, 0x39, 0x3a}, {0x38, 0x39, 0x39}};
    static constexpr uint8_t kIvb[3][3] = {{0x24, 0x2a, 0x2f}, {0x30, 0x36, 0x36}, {0x38, 0x3e, 0x3e}};
    void levels(intel::DpLink& l) {
        uint8_t vs = l.vswing[0] < 2 ? l.vswing[0] : 2, pe = l.preemph[0] < 2 ? l.preemph[0] : 2;
        if (vs + pe > 3 || (!d.snb() && vs && pe > 1)) pe = 1;
        for (uint32_t i = 0; i < 4; ++i) l.vswing[i] = vs, l.preemph[i] = pe;
        d.rmw(reg::kDpA, reg::kDpLevelsMask, uint32_t{d.snb() ? kSnb[vs][pe] : kIvb[vs][pe]} << 22);
    }
    void lanes_up(intel::DpLink&) {}
    uint8_t max_swing() const { return 2; }
    uint8_t max_preemph(uint8_t vs) const { return d.snb() ? (vs < 2 ? 2 : 1) : (vs ? 1 : 2); }
    uint32_t shift() const { return d.snb() ? 28 : 8; }
    void enable(intel::DpLink&) { d.rmw(reg::kDpA, 3u << shift(), reg::kPortEnable); }
    void pattern(uint32_t n) { d.rmw(reg::kDpA, 3u << shift(), (n == 1 ? 0u : n == 2 ? 1u : 3u) << shift()); }
};

// PRM enable sequence
bool pipe_on(Device& d, const Plan& pl) {
    const uint32_t a = at(pl.pipe), t = pl.pipe, tx = reg::kFdiTxCtl + a, rx = reg::kFdiRxCtl + at(t);
    const modes::ModeTiming& m = pl.t;
    refclk(d, pl);
    uint32_t dpa = 0;
    if (!pl.pch) {
        dpa = (d.snb() ? pl.pipe << 30 : pl.pipe << 29) | (pl.dp.lanes - 1) << reg::kDpWidthShift | sync_bits(m) |
              (pl.dp.enhanced ? reg::kDpEnhanced : 0u) | (pl.dp.rate == 162000 ? reg::kDpPll162 : 0u);
        d.wr(reg::kDpA, dpa);
        d.wr(reg::kDpA, dpa | reg::kDpPllEnable);
        d.delay_us(200);
    } else {
        if (!d.snb() && pl.pipe && (d.rd(reg::kSouthChicken1) & reg::kFdiBcBifurcation) != (pl.fdi_share ? reg::kFdiBcBifurcation : 0u))
            d.rmw(reg::kSouthChicken1, reg::kFdiBcBifurcation, pl.fdi_share ? reg::kFdiBcBifurcation : 0u);
        const uint32_t width = (pl.fdi_lanes - 1) << 19;
        d.wr(rx, (d.rd(rx) & ~(7u << 19 | 7u << 16)) | width | reg::kFdiRxPll); // 8 bpc
        d.delay_us(200);
        d.rmw(rx, 0, reg::kFdiPcdclk);
        d.delay_us(200);
        d.wr(tx, (d.rd(tx) & ~(7u << 19)) | width | reg::kFdiTxPll);
        d.delay_us(100);
    }
    fitter_off(d, pl.pipe);
    pipe_timing(d, a, m);
    d.wr(a + reg::kPipeSrc, (m.hdisplay - 1u) << 16 | (m.vdisplay - 1u));
    link_mn(d, a, pl.pipe_mn);
    wm0_set(d, pl.pipe, m);
    d.wr(a + reg::kPipeConf, reg::kPipeEnable); // progressive, 8 bpc
    if (!d.wait(a + reg::kPipeConf, reg::kPipeState, reg::kPipeState, kFrameUs)) return d.fail("display: pipe did not start");
    plane_on(d, pl.pipe, m);
    const uint32_t preg = port_reg(pl.port, pl.sink);
    if (pl.pch) {
        d.wr(reg::kFdiRxTusize1 + at(t), (pl.pipe_mn.tu - 1) << reg::kTuShift);
        d.wr(rx + (reg::kFdiRxImr - reg::kFdiRxCtl), d.rd(rx + (reg::kFdiRxImr - reg::kFdiRxCtl)) & ~(reg::kFdiBitLock | reg::kFdiSymbolLock));
        if (!(d.snb() ? fdi_train_snb(d, tx, rx, pl.fdi_lanes) : fdi_train_ivb(d, tx, rx, pl.fdi_lanes))) return false;
        if (pl.sink == Sink::kLvds) { // before the PLL (PRM LVDS port enable)
            uint32_t v = (d.rd(reg::kPchLvds) & ~(3u << 29 | reg::kLvdsPowerB | reg::kLvdsPowerClkB | reg::kLvdsVsLow | reg::kLvdsHsLow)) |
                         reg::kPortEnable | t << 29 | reg::kLvdsPowerA;
            if (pl.lvds_dual) v |= reg::kLvdsPowerB | reg::kLvdsPowerClkB, d.rmw(reg::kSouthClockGate, 0, 1u << 30 | 1u << 14);
            if (m.flags & modes::kModeNVSync) v |= reg::kLvdsVsLow;
            if (m.flags & modes::kModeNHSync) v |= reg::kLvdsHsLow;
            d.wr(reg::kPchLvds, v);
        }
        const uint32_t pll = pick_pll(d, t);
        d.wr(reg::kPchFp0 + 8 * pll, pl.fp);
        d.wr(reg::kPchFp0 + 8 * pll + 4, pl.fp);
        d.wr(reg::kPchDpll + 4 * pll, pl.dpll);
        d.delay_us(200);
        d.wr(reg::kDpllSel, (d.rd(reg::kDpllSel) & ~(0xfu << (4 * t))) | (8u | pll) << (4 * t));
        const uint32_t tb = a + reg::kTransBase;
        pipe_timing(d, tb, m);
        if (is_dp(pl.sink)) link_mn(d, tb, pl.dp_mn);
        d.wr(reg::kTransDpCtl + at(t), is_dp(pl.sink) ? reg::kTransDpOn | port_sel(pl.port) << 29 | sync_bits(m) |
                                                            (pl.dp.enhanced ? reg::kTransDpEnhanced : 0u)
                                                      : reg::kTransDpNone);
        if (!d.snb()) d.rmw(reg::kTransChicken2 + at(t), 0, reg::kTimingOverride);
        d.wr(reg::kTransConf + at(t), reg::kPipeEnable);
        if (!d.wait(reg::kTransConf + at(t), reg::kPipeState, reg::kPipeState, kFrameUs)) return d.fail("display: transcoder did not start");
        if (pl.sink == Sink::kHdmi || pl.sink == Sink::kDvi)
            d.wr(preg, reg::kPortEnable | t << 29 | reg::kHdmiTmds | (pl.sink == Sink::kHdmi ? reg::kHdmiMode : 0u) | sync_bits(m));
        else if (pl.sink == Sink::kVga) d.wr(preg, reg::kPortEnable | t << 29 | sync_bits(m));
        else if (is_dp(pl.sink)) d.wr(preg, (d.rd(preg) & (reg::kPortDetected)) | reg::kPortEnable | (pl.dp.lanes - 1) << reg::kDpWidthShift);
    } else d.wr(reg::kDpA, dpa | reg::kDpPllEnable | reg::kPortEnable | (d.snb() ? 0x00u : 0x24u) << 22); // TP1
    if (is_panel(pl.sink) && !panel_power(d, true)) return false;
    if (is_dp(pl.sink)) {
        intel::DpLink l = pl.dp;
        if (pl.pch) {
            PchDpPort p{d, preg};
            if (!intel::dp_link_train(d, d.disp.outputs[static_cast<uint32_t>(pl.port)].aux, l, p)) return false;
        } else {
            CpuEdpPort p{d};
            if (!intel::dp_link_train(d, d.disp.outputs[static_cast<uint32_t>(pl.port)].aux, l, p)) return false;
        }
    }
    if (pl.sink == Sink::kEdp) d.wr(reg::kPpControl, (d.rd(reg::kPpControl) & 0xffff) | reg::kPpUnlock | reg::kPpBacklight);
    return true;
}

bool snb_modeset(Device& d, Port port, const modes::ModeTiming& t) {
    Plan pl;
    if (!make_plan(d, port, t, pl)) return false;
    for (uint32_t i = 3; i--;) d.rmw(reg::kWmLp1 + 4 * i, reg::kWmLpEnable, 0);
    pipe_off(d, pl.pipe);
    // another pipe may drive the port
    for (uint32_t p = 0; p < (d.snb() ? 2u : 3u); ++p) {
        Port q = Port::kCount;
        if (p != pl.pipe && pipe_port(d, p, q) && q == port) pipe_off(d, p);
    }
    return pipe_on(d, pl);
}

} // namespace

void planes_off(Device& d, uint32_t pipe) {
    const uint32_t a = at(pipe), cur = reg::kCurCntr + (d.snb() ? pipe * reg::kSnbCurStride : a);
    const uint32_t sprite = a + (d.snb() ? reg::kDvsCntr : reg::kSprCntr);
    if (d.rd(sprite) & reg::kDspEnable) d.wr(sprite, d.rd(sprite) & ~reg::kDspEnable), d.wr(sprite + reg::kPlaneSurf, 0);
    if (d.rd(cur)) d.wr(cur, 0), d.wr(cur + (reg::kCurBase - reg::kCurCntr), 0);
    if (d.rd(a + reg::kDspCntr) & reg::kDspEnable) {
        d.wr(a + reg::kDspCntr, d.rd(a + reg::kDspCntr) & ~reg::kDspEnable);
        d.wr(a + reg::kDspSurf, d.rd(a + reg::kDspSurf));
    }
}

void fitter_off(Device& d, uint32_t pipe) {
    for (uint32_t f = 0; f < (d.snb() ? 2u : 3u); ++f) {
        const uint32_t ctl = d.rd(reg::kPfCtl + f * reg::kPfStride);
        if (!(ctl & reg::kPfEnable) || (d.snb() ? f : ctl >> 29 & 3) != pipe) continue;
        d.wr(reg::kPfCtl + f * reg::kPfStride, 0);
        d.wr(reg::kPfWinPos + f * reg::kPfStride, 0);
        d.wr(reg::kPfWinSize + f * reg::kPfStride, 0); // arms both
    }
}

bool panel_power(Device& d, bool on) {
    const uint32_t ctl = d.rd(reg::kPpControl) & 0xffff;
    if (on) {
        const uint32_t cyc = d.rd(reg::kPpDivisor) & 0x1f;
        (void)d.wait(reg::kPpStatus, reg::kPpCycleDelay, 0, (cyc ? cyc : 1) * 100000 + 1000); // T4 after the last power off
        d.wr(reg::kPpControl, ctl | reg::kPpUnlock | reg::kPpPowerOn);
        return d.wait(reg::kPpStatus, reg::kPpOn | 3u << 28, reg::kPpOn, kPanelUs) || d.fail("display: panel power on timed out");
    }
    d.wr(reg::kPpControl, (ctl & ~(reg::kPpBacklight | reg::kPpPowerOn | reg::kPpVdd)) | reg::kPpUnlock);
    d.disp.vdd = false;
    if (!d.wait(reg::kPpStatus, reg::kPpOn | 3u << 28, 0, kPanelUs)) return d.fail("display: panel power off timed out");
    d.disp.vdd_off_us = d.sys.now_us();
    return true;
}

void pipe_timing(Device& d, uint32_t base, const modes::ModeTiming& t) {
    d.wr(base + reg::kHtotal, (t.htotal - 1u) << 16 | (t.hdisplay - 1u));
    d.wr(base + reg::kHblank, (t.htotal - 1u) << 16 | (t.hdisplay - 1u));
    d.wr(base + reg::kHsync, (t.hsync_end - 1u) << 16 | (t.hsync_start - 1u));
    d.wr(base + reg::kVtotal, (t.vtotal - 1u) << 16 | (t.vdisplay - 1u));
    d.wr(base + reg::kVblank, (t.vtotal - 1u) << 16 | (t.vdisplay - 1u));
    d.wr(base + reg::kVsync, (t.vsync_end - 1u) << 16 | (t.vsync_start - 1u));
    d.wr(base + reg::kVsyncShift, 0);
}

void link_mn(Device& d, uint32_t base, const intel::DpMn& mn) {
    d.wr(base + reg::kDataM1, (mn.tu - 1) << reg::kTuShift | mn.data_m);
    d.wr(base + reg::kDataN1, mn.data_n);
    d.wr(base + reg::kLinkM1, mn.link_m);
    d.wr(base + reg::kLinkN1, mn.link_n); // arms them
}

// The primary plane shows the start of the pool in XRGB8888 rows
void plane_on(Device& d, uint32_t pipe, const modes::ModeTiming& t) {
    const uint32_t a = at(pipe);
    d.wr(a + reg::kDspStride, (t.hdisplay * 4u + 63) & ~63u);
    if (d.snb()) d.wr(a + reg::kDspLinOff, 0);
    d.wr(a + reg::kDspOffset, 0);
    d.wr(a + reg::kDspCntr, reg::kDspEnable | 6u << 26 | (d.snb() ? reg::kNoTrickle : 0u));
    d.wr(a + reg::kDspSurf, d.pool);
}

// DP lane count and rate: eDP panels get the most the sink takes, external sinks the least that carries the mode
bool dp_config(const Output& o, const modes::ModeTiming& t, intel::DpLink& l) {
    static constexpr uint32_t kRates[] = {162000, 270000, 540000}, kLanes[] = {1, 2, 4};
    const auto fits = [&](uint32_t rate, uint32_t lanes) {
        if (intel::dp_required_rate(t.clock, t.hdisplay, lanes, kBpp) > rate * lanes) return false;
        return l = o.dp, l.rate = rate, l.lanes = lanes, true;
    };
    if (o.sink == Sink::kEdp) return fits(o.dp.rate, o.dp.lanes);
    for (uint32_t rate : kRates)
        for (uint32_t lanes : kLanes)
            if (rate <= o.dp.rate && lanes <= o.dp.lanes && fits(rate, lanes)) return true;
    return false;
}

bool modeset(Device& d, Port port, const modes::ModeTiming& t) {
    const uint32_t pitch = (t.hdisplay * 4u + 63) & ~63u;
    if (uint64_t{pitch} * t.vdisplay > d.vram_bytes) return d.fail("display: mode exceeds the pool");
    if (pitch > 32768) return d.fail("display: stride above 32 KiB"); // DSPSTRIDE limit of SNB, IVB and HSW (HSW vol. 2c p.725)
    if (!(d.hsw() ? hsw_modeset(d, port, t) : snb_modeset(d, port, t))) return false;
    Display& s = d.disp;
    s.out = port, s.width = t.hdisplay, s.height = t.vdisplay, s.refresh = modes::mode_refresh(t), s.can_scale = true;
    s.stride = pitch, s.tiled = false, s.cursor_on = false;
    d.log("display: mode set ", t.hdisplay, " x ", t.vdisplay);
    return true;
}

// Panels keep their timing and the fitter scales; other sinks get a timing of their own (w 0: whether they can).
bool modeset_wanted(const Device& d, uint32_t w, uint32_t h) {
    const Output* o = active_output(d);
    return o && !is_panel(o->sink) && (!w || w != d.disp.width || h != d.disp.height);
}

} // namespace fb::gen6
