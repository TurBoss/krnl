// Intel Haswell mode setting: the power well, DDI ports on LCPLL, WRPLL and SPLL, CPU transcoders, the Lynx Point
// analog port behind FDI
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Enable and disable orders of HSW PRM vol. 11a "Display Mode Set Sequence" (CRT port, DisplayPort, HDMI and DVI),
// registers of vol. 2c; DDI registers, PLL dividers and buffer translations from intel-common/ddi.h.

#include "drivers/intel-common/ddi.h"
#include "gen6.h"
#include "regs.h"

namespace fb::gen6 {

namespace {

namespace ddi = intel::ddi;

constexpr uint32_t kBpp = 24, kFdiLinkKhz = 270000, kFrameUs = 100000, kWellUs = 20, kIdlesUs = 800, kBufIdleUs = 100;
constexpr uint32_t kDdiE = 4, kNoDdi = 7; // DDI E is the FDI to the PCH
constexpr uint32_t kFdiTries = 18;        // each of the 9 buffer translations twice
constexpr uint32_t kBmuCr4Mask = 0x1fffu << 12, kBmuCr4Fdi = 0x1a28u << 12;

uint32_t at(uint32_t pipe) { return pipe * reg::kPipeStride; }

struct Plan {
    Port port = Port::kCount;
    Sink sink = Sink::kNone;
    modes::ModeTiming t;
    uint32_t pipe = 0, trans = 0, ddi = 0;
    intel::DpLink dp;
    intel::DpMn mn;          // DP or FDI
    uint32_t lanes = 0;      // DP or FDI
    intel::Wrpll w;          // HDMI and DVI
    VgaDivs vga{};
};

// What a pipe drives: the EDP transcoder when its input selects the pipe, else the pipe's own; kNoDdi: no DDI
struct Feed {
    uint32_t trans, ddi;
};

uint32_t edp_pipe(uint32_t func) {
    const uint32_t in = func >> 12 & 7;
    return in == 5 ? 1 : in == 6 ? 2 : 0;
}

bool feed(const Device& d, uint32_t pipe, Feed& f) {
    const uint32_t e = d.rd(ddi::kFuncCtlEdp);
    if ((e >> 31 || d.rd(reg::kPipeConf + reg::kTransEdp) >> 31) && edp_pipe(e) == pipe) return f = {reg::kTransEdp, 0}, true;
    const uint32_t fc = d.rd(ddi::kFuncCtl + at(pipe));
    if (!(fc >> 31) && !(d.rd(reg::kPipeConf + at(pipe)) >> 31)) return false;
    f = {at(pipe), fc >> 31 && (fc >> 28 & 7) ? fc >> 28 & 7 : kNoDdi};
    return true;
}

bool running(const Device& d, uint32_t pipe) {
    Feed f;
    return feed(d, pipe, f) && d.rd(reg::kPipeConf + f.trans) & reg::kPipeState;
}

bool clk_used(const Device& d, uint32_t sel) {
    for (uint32_t i = 0; i <= kDdiE; ++i)
        if ((d.rd(ddi::port_clk_sel(i)) & 7u << 29) == sel) return true;
    return false;
}

// FDI needs the SPLL and changes the PCH SSC reference (CLKOUT_DP): a DDI other than E on either
bool fdi_clock_busy(const Device& d) {
    for (uint32_t i = 0; i < kDdiE; ++i) {
        const uint32_t sel = d.rd(ddi::port_clk_sel(i)) & 7u << 29;
        const uint32_t pll = sel == ddi::kClkWrpll1 ? ddi::kWrpllCtl[0] : sel == ddi::kClkWrpll2 ? ddi::kWrpllCtl[1] : 0;
        if (sel == ddi::kClkSpll || (pll && d.rd(pll) >> 31 && (d.rd(pll) >> 28 & 3) == 1)) return true;
    }
    return false;
}

// SPLL and WRPLLs no port clock selects any more
void plls_release(Device& d) {
    if (d.rd(ddi::kSpllCtl) >> 31 && !clk_used(d, ddi::kClkSpll)) d.rmw(ddi::kSpllCtl, ddi::kSpllEnable, 0);
    for (uint32_t n = 0; n < 2; ++n)
        if (d.rd(ddi::kWrpllCtl[n]) >> 31 && !clk_used(d, n ? ddi::kClkWrpll2 : ddi::kClkWrpll1)) d.rmw(ddi::kWrpllCtl[n], 1u << 31, 0);
}

void backlight(Device& d, bool on) {
    const uint32_t ctl = d.rd(reg::kPpControl) & 0xffff;
    d.wr(reg::kPpControl, (on ? ctl | reg::kPpBacklight : ctl & ~reg::kPpBacklight) | reg::kPpUnlock);
}

// PRM disable sequences of the three port types, for whatever of it is on
void feed_off(Device& d, uint32_t pipe, const Feed& f) {
    const bool edp = f.trans == reg::kTransEdp, crt = f.ddi == kDdiE;
    const uint32_t func = d.rd(ddi::kFuncCtl + f.trans), mode = func >> ddi::kFuncModeShift & 7;
    const bool panel = edp && d.disp.pps_port == Port::kA && d.rd(reg::kPpControl) & reg::kPpPowerOn;
    if (panel) backlight(d, false);
    planes_off(d, pipe);
    if (d.rd(reg::kPipeConf + f.trans) & reg::kPipeEnable) {
        d.rmw(reg::kPipeConf + f.trans, reg::kPipeEnable, 0);
        if (!d.wait(reg::kPipeConf + f.trans, reg::kPipeState, 0, 2 * kFrameUs)) d.log("display: pipe did not stop ", pipe);
    }
    if (func >> 31) d.wr(ddi::kFuncCtl + f.trans, func & ~(ddi::kFuncEnable | 7u << ddi::kFuncPortShift));
    fitter_off(d, pipe);
    if (!edp) d.wr(ddi::trans_clk_sel(pipe), ddi::kTransClkNone);
    if (crt) {
        d.rmw(reg::kPchDac, reg::kPortEnable, 0);
        if (d.rd(reg::kTransConf) & reg::kPipeEnable) {
            d.rmw(reg::kTransConf, reg::kPipeEnable, 0);
            if (!d.wait(reg::kTransConf, reg::kPipeState, 0, 2 * kFrameUs)) d.log("display: PCH transcoder did not stop");
        }
        d.rmw(reg::kTransChicken2, reg::kTimingOverride, 0);
        (void)vga_clock(d, 0);
        d.rmw(reg::kFdiRxCtl, reg::kFdiEnable | reg::kFdiAutoTrain, 0); // before the DDI buffer (PRM workaround)
    }
    if (f.ddi != kNoDdi) {
        const uint32_t ddi = f.ddi;
        d.rmw(ddi::buf_ctl(ddi), ddi::kBufEnable, 0);
        if (edp || crt || mode == ddi::kModeDpSst) d.rmw(ddi::dp_tp_ctl(ddi), ddi::kTpEnable, 0);
        if (!d.wait(ddi::buf_ctl(ddi), ddi::kBufIdle, ddi::kBufIdle, kBufIdleUs)) d.log("display: DDI buffer not idle ", ddi);
        if (panel) (void)panel_power(d, false);
        d.wr(ddi::port_clk_sel(ddi), ddi::kClkNone);
    }
    if (crt) {
        d.rmw(reg::kFdiRxMisc, reg::kFdiRxPwrdnMask, reg::kFdiRxPwrdn);
        d.rmw(reg::kFdiRxCtl, reg::kFdiPcdclk, 0);
        d.rmw(reg::kFdiRxCtl, reg::kFdiRxPll, 0);
    }
    plls_release(d);
    if (crt && !pch_ssc_used(d)) (void)clkout_dp_fdi(d, false);
}

void pipe_off(Device& d, uint32_t pipe) {
    Feed f;
    if (feed(d, pipe, f)) return feed_off(d, pipe, f);
    planes_off(d, pipe);
    fitter_off(d, pipe);
}

// The power well holds everything but pipe A on its always-on path to EDP (PWR_WELL_CTL2, request ORed with the BIOS's)
bool power_well(Device& d) {
    if (!(d.rd(reg::kPowerWellDriver) & reg::kPowerWellReq)) d.wr(reg::kPowerWellDriver, reg::kPowerWellReq);
    return d.wait(reg::kPowerWellDriver, reg::kPowerWellOn, reg::kPowerWellOn, kWellUs) || d.fail("display: power well did not come up");
}

bool make_plan(Device& d, Port port, const modes::ModeTiming& t, Plan& pl) {
    const Output& o = d.disp.outputs[static_cast<uint32_t>(port)];
    const uint32_t lcpll = d.rd(ddi::kLcpllCtl);
    if (o.sink == Sink::kNone || port == Port::kE || port == Port::kLvds) return d.fail("display: no sink on that port");
    if (t.flags & modes::kModeInterlace) return d.fail("display: interlaced modes are not set");
    if ((o.max_clock && t.clock > o.max_clock) || t.clock > d.disp.dot_max) return d.fail("display: pixel clock above what the sink or pipe takes");
    if (is_panel(o.sink) && d.disp.pps_port != port) return d.fail("display: the power sequencer serves another panel");
    if (!(lcpll & reg::kLcpllLock)) return d.fail("display: LCPLL is off");
    pl.port = port, pl.sink = o.sink, pl.t = t, pl.pipe = d.disp.pipe / reg::kPipeStride;
    pl.ddi = port == Port::kCrt ? kDdiE : static_cast<uint32_t>(port);
    pl.trans = port == Port::kA ? reg::kTransEdp : at(pl.pipe);
    if (is_dp(o.sink)) {
        if (!dp_config(o, t, pl.dp) || ddi::dp_port_clk(pl.dp.rate) == ddi::kClkNone) return d.fail("display: mode exceeds the DP link");
        pl.lanes = pl.dp.lanes;
        intel::dp_m_n(t.clock, kBpp, pl.lanes, pl.dp.rate, pl.mn);
        return true;
    }
    if (o.sink == Sink::kVga) {
        // FDI on DDI E, which has lanes only while DDI A has two (DDI_BUF_CTL_A lane capability)
        if (d.disp.pch != Pch::kLpt || d.rd(ddi::buf_ctl(0)) & ddi::kBufLaneCapA) return d.fail("display: no FDI lanes for the analog port");
        if (fdi_clock_busy(d)) return d.fail("display: SPLL or the PCH SSC reference in use by another port");
        pl.lanes = static_cast<uint32_t>((uint64_t{t.clock} * kBpp * 21 / 20 + kFdiLinkKhz * 8 - 1) / (kFdiLinkKhz * 8));
        if (pl.lanes > 2) return d.fail("display: mode needs more than 2 FDI lanes");
        intel::dp_m_n(t.clock, kBpp, pl.lanes, kFdiLinkKhz, pl.mn);
        return vga_divs(t.clock, pl.vga) || d.fail("display: no VGA pixel clock for the mode");
    }
    return intel::wrpll(t.clock * 1000, pl.w) || d.fail("display: no WRPLL dividers for the clock");
}

// DP_TP_CTL goes to idle after training (PRM DisplayPort enable step 10), normal follows apart
struct HswDpPort : ddi::DpPort<Device> {
    uint8_t max_preemph(uint8_t vs) const { return port == 2 ? 0 : DpPort::max_preemph(vs); } // DDI C: 0 dB only (vol. 2c p.614)
    void pattern(uint32_t n) const {
        if (n) return ddi::DpPort<Device>::pattern(n);
        d.rmw(ddi::dp_tp_ctl(port), ddi::kTpPatMask, ddi::kTpIdle);
    }
};

// CRT enable steps 2 to 16: PCH SSC reference (not in use elsewhere, make_plan), SPLL, FDI receiver clocks, DDI E with auto training at each level
bool fdi_on(Device& d, const Plan& pl) {
    if (d.rd(ddi::kSpllCtl) >> 31) d.rmw(ddi::kSpllCtl, ddi::kSpllEnable, 0); // left on with no port on it
    if (!clkout_dp_fdi(d, true)) return false;
    d.delay_us(20); // DMI latency
    d.wr(ddi::kSpllCtl, ddi::kSpllEnable | ddi::kSpllRefMuxed | ddi::kSpll1350);
    (void)d.rd(ddi::kSpllCtl);
    d.delay_us(20);
    d.wr(reg::kFdiRxMisc, reg::kFdiRxPwrdn | reg::kFdiTp1Tp2 | reg::kFdiDelay90);
    const uint32_t rx = (pl.lanes - 1) << 19 | reg::kFdiRxEnhanced | reg::kFdiRxPll | reg::kFdiPcdclk;
    d.wr(reg::kFdiRxCtl, rx & ~reg::kFdiPcdclk);
    d.delay_us(220);
    d.wr(reg::kFdiRxCtl, rx);
    d.wr(ddi::port_clk_sel(kDdiE), ddi::kClkSpll);
    ddi::load_buf_trans(d, kDdiE, ddi::kHswFdi, ddi::kHswHdmi[ddi::kHswHdmiDefault]);
    d.rmw(reg::kDispioBmuCr4, kBmuCr4Mask, kBmuCr4Fdi);
    for (uint32_t i = 0; i < kFdiTries; ++i) {
        d.wr(ddi::dp_tp_ctl(kDdiE), ddi::kTpEnable | ddi::kTpFdiAutoTrain | ddi::kTpEnhanced | ddi::kTpPat1);
        d.wr(ddi::buf_ctl(kDdiE), ddi::kBufEnable | i / 2 << ddi::kBufTransShift | ddi::port_width(pl.lanes));
        (void)d.rd(ddi::buf_ctl(kDdiE));
        d.delay_us(600); // > 518 us for the buffers
        d.wr(reg::kFdiRxTusize1, (pl.mn.tu - 1) << reg::kTuShift);
        d.wr(reg::kFdiRxCtl, rx | reg::kFdiEnable | reg::kFdiAutoTrain);
        d.delay_us(30);
        d.rmw(reg::kFdiRxMisc, reg::kFdiRxPwrdnMask, 0);
        d.delay_us(5);
        if (d.rd(ddi::dp_tp_status(kDdiE)) & ddi::kTpStatusFdiDone) {
            // normal pixels after auto training: not in the PRM, as i915 does it (intel_fdi.c:965-970)
            d.wr(ddi::dp_tp_ctl(kDdiE), ddi::kTpEnable | ddi::kTpFdiAutoTrain | ddi::kTpEnhanced | ddi::kTpNormal);
            return true;
        }
        d.wr(reg::kFdiRxCtl, rx);
        d.rmw(ddi::buf_ctl(kDdiE), ddi::kBufEnable, 0);
        d.rmw(ddi::dp_tp_ctl(kDdiE), ddi::kTpEnable, 0);
        (void)d.wait(ddi::buf_ctl(kDdiE), ddi::kBufIdle, ddi::kBufIdle, kBufIdleUs);
        d.rmw(reg::kFdiRxMisc, reg::kFdiRxPwrdnMask, reg::kFdiRxPwrdn);
    }
    return d.fail("display: FDI training failed");
}

uint32_t pick_wrpll(const Device& d) {
    for (uint32_t n = 0; n < 2; ++n)
        if (!(d.rd(ddi::kWrpllCtl[n]) >> 31) && !clk_used(d, n ? ddi::kClkWrpll2 : ddi::kClkWrpll1)) return n;
    return 2;
}

// Vertical blanks of the only other running pipe: from one pipe to two the planes of the second wait for two after it
// is enabled, the CRT sequence for one after PIPE_CONF (PRM enable sequence notes and CRT step 24)
void other_pipe_wait(Device& d, uint32_t pipe, uint32_t blanks) {
    uint32_t other = 3, n = 0;
    for (uint32_t p = 0; p < 3; ++p)
        if (p != pipe && running(d, p)) other = p, ++n;
    if (n != 1) return;
    const uint32_t frame = d.rd(at(other) + reg::kFrameCount);
    (void)d.wait_for([&] { return d.rd(at(other) + reg::kFrameCount) - frame >= blanks; }, (blanks + 1) * kFrameUs);
}

bool pipe_on(Device& d, const Plan& pl) {
    const uint32_t a = at(pl.pipe), tr = pl.trans, ddi = pl.ddi;
    const modes::ModeTiming& m = pl.t;
    const bool edp = tr == reg::kTransEdp, dp = is_dp(pl.sink), crt = ddi == kDdiE;
    if (pl.sink == Sink::kEdp && !panel_power(d, true)) return false;
    if (dp) {
        d.wr(ddi::port_clk_sel(ddi), ddi::dp_port_clk(pl.dp.rate));
        ddi::load_buf_trans(d, ddi, ddi::kHswDp, ddi::kHswHdmi[ddi::kHswHdmiDefault]);
        intel::DpLink l = pl.dp;
        HswDpPort p{{d, ddi, edp ? d.rd(ddi::buf_ctl(0)) & ddi::kBufLaneCapA : 0}};
        if (!intel::dp_link_train(d, d.disp.outputs[static_cast<uint32_t>(pl.port)].aux, l, p)) return false;
        if (!ddi) d.delay_us(kIdlesUs); // DDI A has no status register: the timeout of the idle pattern wait
        else {
            if (!d.wait(ddi::dp_tp_status(ddi), ddi::kTpStatusMinIdles, ddi::kTpStatusMinIdles, kIdlesUs)) d.log("display: DP idle patterns not sent");
            d.rmw(ddi::dp_tp_ctl(ddi), ddi::kTpPatMask, ddi::kTpNormal);
        }
    } else if (crt) {
        if (!fdi_on(d, pl)) return false;
    } else {
        const uint32_t n = pick_wrpll(d);
        if (n > 1) return d.fail("display: both WRPLLs are in use");
        ddi::wrpll_enable(d, n, pl.w);
        d.wr(ddi::port_clk_sel(ddi), n ? ddi::kClkWrpll2 : ddi::kClkWrpll1);
        ddi::load_buf_trans(d, ddi, ddi::kHswDp, ddi::kHswHdmi[ddi::kHswHdmiDefault]);
    }
    if (!edp) d.wr(ddi::trans_clk_sel(pl.pipe), ddi::trans_clk(ddi));
    fitter_off(d, pl.pipe);
    pipe_timing(d, tr, m);
    if (edp && pl.pipe) d.wr(a + reg::kVtotal, d.rd(tr + reg::kVtotal)); // PIPE_VTOTAL note of the EDP input
    d.wr(a + reg::kPipeSrc, (m.hdisplay - 1u) << 16 | (m.vdisplay - 1u));
    if (dp || crt) link_mn(d, tr, pl.mn);
    if (dp) d.wr(ddi::kMsaMisc + tr, ddi::kMsaSync8Bpc);
    wm0_set(d, pl.pipe, m);
    const uint32_t mode = dp ? ddi::kModeDpSst : crt ? ddi::kModeFdi : pl.sink == Sink::kHdmi ? ddi::kModeHdmi : ddi::kModeDvi;
    uint32_t func = ddi::kFuncEnable | mode << ddi::kFuncModeShift | ddi::kFuncBpc8 |
                    (m.flags & modes::kModePVSync ? ddi::kFuncVsyncHigh : 0u) | (m.flags & modes::kModePHSync ? ddi::kFuncHsyncHigh : 0u);
    func |= edp ? (pl.pipe ? ddi::kFuncEdpPipe[pl.pipe] : ddi::kFuncEdpAOnOff) : ddi << ddi::kFuncPortShift;
    if (dp || crt) func |= ddi::port_width(pl.lanes);
    d.wr(ddi::kFuncCtl + tr, func);
    d.wr(reg::kPipeConf + tr, reg::kPipeEnable); // progressive
    if (!d.wait(reg::kPipeConf + tr, reg::kPipeState, reg::kPipeState, kFrameUs)) return d.fail("display: pipe did not start");
    if (edp) d.rmw(ddi::dp_tp_ctl(0), ddi::kTpPatMask, ddi::kTpNormal);
    if (crt) {
        other_pipe_wait(d, pl.pipe, 1);
        if (!vga_clock(d, m.clock)) return false;
        pipe_timing(d, reg::kTransBase, m); // PCH transcoder A
        d.rmw(reg::kTransChicken2, 0, reg::kTimingOverride);
        d.wr(reg::kTransConf, reg::kPipeEnable);
        if (!d.wait(reg::kTransConf, reg::kPipeState, reg::kPipeState, kFrameUs)) return d.fail("display: PCH transcoder did not start");
        d.rmw(reg::kPchDac, reg::kPortEnable | reg::kPortVsHigh | reg::kPortHsHigh,
              reg::kPortEnable | (m.flags & modes::kModePVSync ? reg::kPortVsHigh : 0u) | (m.flags & modes::kModePHSync ? reg::kPortHsHigh : 0u));
    } else if (!dp) d.wr(ddi::buf_ctl(ddi), ddi::kBufEnable);
    other_pipe_wait(d, pl.pipe, 2); // the pipe counts as enabled from here on for all port types
    plane_on(d, pl.pipe, m);
    if (pl.sink == Sink::kEdp) backlight(d, true);
    return true;
}

} // namespace

uint32_t hsw_cdclk(const Device& d) { return ddi::hsw_cdclk_khz(d.rd(ddi::kLcpllCtl), d.rd(ddi::kFuseStrap), d.ulx()); }

// All off on the pipe and on any other pipe that drives the DDI, then on; what a failed enable left on goes off again
bool hsw_modeset(Device& d, Port port, const modes::ModeTiming& t) {
    Plan pl;
    if (!make_plan(d, port, t, pl)) return false;
    for (uint32_t i = 3; i--;) d.rmw(reg::kWmLp1 + 4 * i, reg::kWmLpEnable, 0);
    if (!power_well(d)) return false;
    pipe_off(d, pl.pipe);
    for (uint32_t p = 0; p < 3; ++p) {
        Feed f;
        if (p != pl.pipe && feed(d, p, f) && f.ddi == pl.ddi) feed_off(d, p, f);
    }
    if ((d.rd(ddi::buf_ctl(pl.ddi)) & ddi::kBufEnable) || (d.rd(ddi::dp_tp_ctl(pl.ddi)) & ddi::kTpEnable))
        feed_off(d, pl.pipe, {pl.trans, pl.ddi}); // left on with no transcoder on it
    if (!pipe_on(d, pl)) {
        feed_off(d, pl.pipe, {pl.trans, pl.ddi});
        return false;
    }
    d.disp.trans = pl.trans;
    return true;
}

} // namespace fb::gen6
