// Intel Broadwell, Skylake, Kaby Lake, Coffee Lake and Ice Lake DDI mode set: HDMI/DVI and DP with link training,
// PRM watermarks; BDW references are to the BDW PRM, SKL ones to the SKL PRM, ICL ones to the ICL PRM
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gen8.h"
#include "pll.h"
#include "regs.h"
#include "drivers/intel-common/combo_phy.h"
#include "drivers/intel-common/ddi.h"
#include "drivers/intel-common/wrpll.h"

namespace fb::gen8 {

namespace ddi = intel::ddi;

namespace {

constexpr uint32_t kHdmiMaxKhz = 300000, kDviMaxKhz = 165000; // BDW vol 11 p.111, SKL vol 12 p.122
constexpr uint32_t kIclHdmiMaxKhz = 340000; // HDMI 1.4 without scrambling; ICL vol 12 p.160 allows 594 MHz
constexpr uint32_t kTwoFramesUs = 100000;
constexpr uint32_t kWmPipeMax = 255;                           // vol 11 p.185, primary plane
constexpr uint32_t kWmLpMaxOne = 2047, kWmLpMaxMany = 1024;    // vol 11 p.186, primary plane without sprite

// Watermark methods 1 and 2 in 64 byte cache lines, latency in 0.1 us (vol 11 p.184)
uint32_t wm_method1(uint32_t pixel_khz, uint32_t lat10) {
    const uint64_t bytes_e4 = uint64_t{pixel_khz} * 4 * lat10;
    return static_cast<uint32_t>((bytes_e4 + 640000 - 1) / 640000) + 2;
}
uint32_t wm_method2(const modes::ModeTiming& m, uint32_t lat10) {
    const uint64_t lines = uint64_t{lat10} * m.clock / (uint64_t{m.htotal} * 10000) + 1;
    return static_cast<uint32_t>((lines * m.hdisplay * 4 + 63) / 64) + 2;
}

bool is_dp(const Display& s) { return s.mode == reg::kDdiModeDpSst; }
bool is_edp(const Display& s) { return s.trans == reg::kTransEdp; }

// DDI A runs x4 only with DDI_BUF_CTL DDIA Lane Capability Control set, else x2 beside DDI E (BDW vol 11 p.97);
// ICL has no DDI E and always x4 (vol 2c part 1 p.356: bit 4 reserved)
uint32_t max_lanes(const Device& d) {
    const uint32_t sink = d.disp.dpcd[2] & 0x1f;
    const uint32_t port = d.icl() || d.disp.port || (d.rd(ddi::buf_ctl(0)) & ddi::kBufLaneCapA) ? 4 : 2;
    return sink < port ? sink : port;
}

// Watermarks of either generation, and the SKL display buffer of the plane
struct ModeWm {
    BdwWm bdw;
    SklWm skl;
    uint32_t buf_cfg = 0, cur_cfg = 0;
    bool one_pipe = true;
};

uint32_t cdclk_khz(const Device& d) {
    return d.gen9() ? ddi::skl_cdclk_khz(d.rd(reg::kCdclkCtl)) : ddi::bdw_cdclk_khz(d.rd(ddi::kLcpllCtl));
}

uint32_t port_limit(const Device& d) {
    const Display& s = d.disp;
    if (is_dp(s)) return (s.dpcd[1] * 27000u < 540000 ? s.dpcd[1] * 27000u : 540000) * max_lanes(d) / 3; // 24 bpp
    return s.info.hdmi ? (d.icl() ? kIclHdmiMaxKhz : kHdmiMaxKhz) : kDviMaxKhz;
}

// Another pipe running: the low power watermarks would need its values too, so they stay off
bool other_pipes(const Device& d) {
    for (uint32_t t = 0; t < 3; ++t)
        if (t * reg::kPipeStride != d.disp.trans && (d.rd(reg::kPipeConf + t * reg::kPipeStride) & reg::kTransEnable)) return true;
    return d.disp.trans != reg::kTransEdp && (d.rd(reg::kPipeConf + reg::kTransEdp) & reg::kTransEnable);
}

void lp_off(const Device& d) {
    for (uint32_t i = 3; i-- > 0;) d.wr(reg::kWmLp1 + i * 4, 0);
}

// The lowest DP link rate and lane count with the bandwidth, from start_rate up (DPCD max rate and lanes)
bool dp_pick(Display& s, const modes::ModeTiming& m, uint32_t start_rate, uint32_t sink_lanes) {
    static constexpr uint32_t kRates[] = {162000, 270000, 540000};
    const uint32_t sink_max = s.dpcd[1] * 27000u;
    for (uint32_t rate : kRates) {
        if (rate < start_rate || rate > sink_max) continue;
        for (uint32_t lanes = 1; lanes <= sink_lanes && lanes <= 4; lanes <<= 1)
            if (intel::dp_required_rate(m.clock, m.hdisplay, lanes, 24) <= rate * lanes) {
                s.link = {};
                for (uint32_t i = 0; i < 16; ++i) s.link.dpcd[i] = s.dpcd[i];
                s.link.rate = rate, s.link.lanes = lanes, s.link.enhanced = s.dpcd[2] & 0x80;
                return true;
            }
    }
    return false;
}

// The driver's request of the display power well, left on (enable sequence step 1, vol 11 p.102: 20 us)
bool power_well_on(const Device& d) {
    if ((d.rd(reg::kPwrWellCtl2) & (reg::kPwrWellReq | reg::kPwrWellState)) == (reg::kPwrWellReq | reg::kPwrWellState)) return true;
    d.rmw(reg::kPwrWellCtl2, 0, reg::kPwrWellReq);
    return d.wait(reg::kPwrWellCtl2, reg::kPwrWellState, reg::kPwrWellState, 20);
}

// eDP panel power (BDW vol 11 p.102 step 2, SKL vol 12 p.111 step 2) by the PCH sequencer with the firmware's delays;
// the wait allows the power cycle delay T12 and T3 plus 100 ms
bool panel_on(const Device& d) {
    if ((d.rd(reg::kPpControl) & reg::kPpOn) && (d.rd(reg::kPpStatus) & (reg::kPpStatusOn | reg::kPpSeqMask)) == reg::kPpStatusOn)
        return true;
    const bool cnp = d.chip.platform == Platform::kCfl || d.chip.platform == Platform::kIcl;
    const uint32_t t12 = (cnp ? d.rd(reg::kPpControl) >> reg::kPpCycleShift : d.rd(reg::kPpDivisor)) & 0x1f;
    const uint32_t us = t12 * 100000 + (d.rd(reg::kPpOnDelays) >> 16 & 0x1fff) * 100 + 100000;
    d.rmw(reg::kPpControl, 0, reg::kPpOn);
    return d.wait(reg::kPpStatus, reg::kPpStatusOn | reg::kPpSeqMask, reg::kPpStatusOn, us);
}

// Backlight off, T9, then panel power off; the sequencer holds the next power up for T12
void panel_off(const Device& d) {
    if (d.rd(reg::kPpControl) & reg::kPpBacklight) {
        d.rmw(reg::kPpControl, reg::kPpBacklight, 0);
        d.delay_us((d.rd(reg::kPpOffDelays) & 0x1fff) * 100);
    }
    const uint32_t us = (d.rd(reg::kPpOffDelays) >> 16 & 0x1fff) * 100 + 100000;
    d.rmw(reg::kPpControl, reg::kPpOn, 0);
    if (!d.wait_for([&] { const uint32_t st = d.rd(reg::kPpStatus); return !(st & reg::kPpStatusOn) && (st & reg::kPpSeqMask) != reg::kPpSeqDown; }, us))
        d.log("modeset: panel power did not go off");
}

// Backlight after T8 of valid video (BDW step 5l, SKL step 6k), if the firmware had it on
void backlight_on(const Device& d) {
    if (!d.disp.backlight) return;
    d.delay_us((d.rd(reg::kPpOnDelays) & 0x1fff) * 100);
    d.rmw(reg::kPpControl, 0, reg::kPpBacklight);
}

bool clock_used(const Device& d, uint32_t clk) {
    for (uint32_t p = 0; p < 5; ++p)
        if (p != d.disp.port && (d.rd(ddi::port_clk_sel(p)) & ddi::kClkNone) == clk) return true;
    return false;
}

// Disable sequence (BDW vol 11 p.105, p.107; SKL vol 12 p.113, p.115) for the transcoder and its port; the PLL goes
// off unless another port uses it. The power wells stay on.
void disable(Device& d) {
    const Display& s = d.disp;
    if (is_edp(s) && (d.rd(reg::kPpControl) & reg::kPpBacklight)) d.rmw(reg::kPpControl, reg::kPpBacklight, 0);
    d.wr(reg::kPlaneCtl + s.pipe, 0);
    d.wr(reg::kPlaneSurf + s.pipe, d.rd(reg::kPlaneSurf + s.pipe));
    d.rmw(reg::kPipeConf + s.trans, reg::kTransEnable, 0);
    if (!d.wait(reg::kPipeConf + s.trans, reg::kTransState, 0, kTwoFramesUs)) d.log("modeset: transcoder did not stop");
    d.wr(ddi::kFuncCtl + s.trans, 0); // DDI select none
    if (d.gen9()) {
        const uint32_t ps = s.pipe / reg::kPipeStride * reg::kPsPipeStride;
        d.wr(reg::kPsCtrl + ps, 0);
        d.wr(reg::kPsWinSize + ps, 0);
    } else {
        const uint32_t pf = s.pipe / reg::kPipeStride * reg::kPfPipeStride;
        d.wr(reg::kPfCtl + pf, 0);
        d.wr(reg::kPfWinSize + pf, 0);
    }
    if (!is_edp(s)) d.wr(ddi::trans_clk_sel(s.trans / reg::kPipeStride), ddi::kTransClkNone); // EDP always takes DDI A
    const uint32_t buf = d.rd(ddi::buf_ctl(s.port));
    d.wr(ddi::buf_ctl(s.port), buf & ~ddi::kBufEnable);
    d.rmw(ddi::dp_tp_ctl(s.port), ddi::kTpEnable, 0);
    if (buf & ddi::kBufEnable) (void)d.wait(ddi::buf_ctl(s.port), ddi::kBufIdle, ddi::kBufIdle, 100);
    if (is_edp(s)) panel_off(d);
    if (d.icl()) { // IO power, then the clock (ICL vol 12 p.149 steps 5-6, p.152 steps 3-4)
        (void)icl_io_power(d, s.port, false);
        return icl_dpll_off(d, s.port);
    }
    if (d.gen9()) return skl_dpll_off(d, s.port);
    const uint32_t clk = d.rd(ddi::port_clk_sel(s.port)) & ddi::kClkNone;
    d.wr(ddi::port_clk_sel(s.port), ddi::kClkNone);
    if (clock_used(d, clk)) return;
    if (clk == ddi::kClkWrpll1 || clk == ddi::kClkWrpll2) d.rmw(ddi::kWrpllCtl[clk == ddi::kClkWrpll2], 1u << 31, 0);
    if (clk == ddi::kClkSpll) d.rmw(ddi::kSpllCtl, ddi::kSpllEnable, 0);
}

// Pipe source, transcoder timings and the watermarks (BDW vol 11 p.103 step 5f, SKL vol 12 p.112 step 6f)
void timings(Device& d, const modes::ModeTiming& m, const ModeWm& wm) {
    const Display& s = d.disp;
    const uint32_t t = s.trans, pipe = s.pipe / reg::kPipeStride;
    d.wr(reg::kPipeSrc + s.pipe, uint32_t(m.hdisplay - 1) << 16 | uint32_t(m.vdisplay - 1));
    d.wr(reg::kHtotal + t, uint32_t(m.htotal - 1) << 16 | uint32_t(m.hdisplay - 1));
    d.wr(reg::kHblank + t, uint32_t(m.htotal - 1) << 16 | uint32_t(m.hdisplay - 1));
    d.wr(reg::kHsync + t, uint32_t(m.hsync_end - 1) << 16 | uint32_t(m.hsync_start - 1));
    d.wr(reg::kVtotal + t, uint32_t(m.vtotal - 1) << 16 | uint32_t(m.vdisplay - 1));
    d.wr(reg::kVblank + t, uint32_t(m.vtotal - 1) << 16 | uint32_t(m.vdisplay - 1));
    d.wr(reg::kVsync + t, uint32_t(m.vsync_end - 1) << 16 | uint32_t(m.vsync_start - 1));
    d.wr(reg::kVsyncShift + t, 0);
    if (d.icl()) return icl_wm_write(d, wm.skl, wm.buf_cfg, wm.cur_cfg);
    if (d.gen9()) return skl_wm_write(d, wm.skl, wm.buf_cfg, wm.one_pipe);
    d.wr(reg::kWmLinetime + pipe * 4, wm.bdw.linetime);
    d.wr(reg::kWmPipe + pipe * 4, wm.bdw.pipe);
}

uint32_t func_ctl(const Display& s, const modes::ModeTiming& m, uint32_t mode) {
    uint32_t v = ddi::kFuncEnable | s.port << ddi::kFuncPortShift | mode << ddi::kFuncModeShift | ddi::kFuncBpc8 | s.edp_input;
    if (m.flags & modes::kModePVSync) v |= ddi::kFuncVsyncHigh;
    if (m.flags & modes::kModePHSync) v |= ddi::kFuncHsyncHigh;
    return mode == ddi::kModeDpSst ? v | ddi::port_width(s.link.lanes) : v;
}

void trans_on(Device& d) {
    const Display& s = d.disp;
    d.rmw(reg::kPipeConf + s.trans, reg::kTransInterlaceMask, reg::kTransEnable); // progressive
    (void)d.rd(reg::kPipeConf + s.trans);
}

// SKL port PLL and DDI IO power (vol 12 p.111 steps 3-4)
bool skl_port_clock(Device& d, uint32_t ctrl1, uint32_t cfgcr1, uint32_t cfgcr2) {
    return skl_dpll_on(d, d.disp.port, ddi::kCtrl1Override | ctrl1, cfgcr1, cfgcr2) && skl_io_power_on(d, d.disp.port);
}

// ICL port clock: a combo PHY DPLL, then IO power (DP steps 4-5, HDMI steps 3-4)
bool icl_port_clock(Device& d, const intel::combo::PllState& st) {
    return icl_dpll_on(d, d.disp.port, st) && icl_io_power(d, d.disp.port, true);
}

void load_trans(Device& d, bool hdmi) {
    if (d.gen9()) return skl_buf_trans(d, d.disp.port, hdmi);
    ddi::load_buf_trans(d, d.disp.port, ddi::kBdwDp, ddi::kBdwHdmi[ddi::kBdwHdmiDefault]);
}

// HDMI/DVI port clock: a WRPLL on BDW, a DPLL in HDMI mode on SKL (vol 12 p.131)
bool tmds_clock(Device& d, const modes::ModeTiming& m) {
    const Display& s = d.disp;
    if (d.icl()) {
        intel::combo::PllState st;
        if (!intel::combo::wrpll(m.clock, icl_ref_khz(d), false, st)) return d.fail("modeset: no DPLL dividers for the pixel clock");
        return icl_port_clock(d, st);
    }
    if (d.gen9()) {
        SklWrpll w;
        if (!skl_wrpll(m.clock, w)) return d.fail("modeset: no DPLL dividers for the pixel clock");
        return skl_port_clock(d, ddi::kCtrl1Hdmi, w.cfgcr1, w.cfgcr2);
    }
    intel::Wrpll w;
    if (!intel::wrpll(m.clock * 1000, w)) return d.fail("modeset: no WRPLL dividers for the pixel clock");
    const uint32_t n = clock_used(d, ddi::kClkWrpll1) ? 1 : 0;
    if (n && clock_used(d, ddi::kClkWrpll2)) return d.fail("modeset: both WRPLLs in use");
    ddi::wrpll_enable(d, n, w);
    d.wr(ddi::port_clk_sel(s.port), n ? ddi::kClkWrpll2 : ddi::kClkWrpll1);
    return true;
}

// HDMI and DVI enable sequence (BDW vol 11 p.106, SKL vol 12 p.114, ICL vol 12 p.150-151): port clock, transcoder,
// then the port
bool enable_tmds(Device& d, const modes::ModeTiming& m, const ModeWm& wm, uint32_t buf_keep) {
    const Display& s = d.disp;
    if (!tmds_clock(d, m)) return false;
    d.wr(ddi::trans_clk_sel(s.trans / reg::kPipeStride), ddi::trans_clk(s.port));
    timings(d, m, wm);
    d.wr(ddi::kFuncCtl + s.trans, func_ctl(s, m, s.info.hdmi ? ddi::kModeHdmi : ddi::kModeDvi));
    trans_on(d);
    if (d.icl()) { // levels and all lanes up, then the buffer (ICL vol 12 p.151 step 7)
        icl_levels(d, s.port, true, m.clock, 4, nullptr);
        intel::combo::power_up_lanes(d, s.port, 4);
        d.wr(ddi::buf_ctl(s.port), ddi::kBufEnable | buf_keep);
        return icl_buf_wait(d, s.port);
    }
    load_trans(d, true);
    d.wr(ddi::buf_ctl(s.port), ddi::kBufEnable | buf_keep);
    (void)d.rd(ddi::buf_ctl(s.port));
    return true;
}

// DP port clock: an LCPLL output on BDW, a DPLL without SSC on SKL (vol 12 p.130)
bool dp_clock(Device& d, uint32_t rate) {
    if (d.icl()) {
        intel::combo::PllState st;
        if (!intel::combo::dp_pll(rate, icl_ref_khz(d), false, st)) return d.fail("modeset: no DPLL link rate");
        return icl_port_clock(d, st);
    }
    if (d.gen9()) {
        const uint32_t code = ddi::skl_rate_code(rate);
        return code != ~0u ? skl_port_clock(d, code << 1, 0, 0) : d.fail("modeset: no DPLL link rate");
    }
    const uint32_t clk = ddi::dp_port_clk(rate);
    if (clk == ddi::kClkNone) return d.fail("modeset: no LCPLL output for the link rate");
    d.wr(ddi::port_clk_sel(d.disp.port), clk);
    return true;
}

// The ICL combo PHY port of dp_link_train(): DP_TP_CTL with pattern 1 before the first levels, the lanes of the PHY,
// then the DDI buffer (vol 12 p.144-145 step 7); normal before the transcoder (step 7k). No TPS4: at most HBR2.
struct IclDpPort {
    Device& d;
    uint32_t port, buf_keep;
    mutable bool tp_on = false;
    void levels(const intel::DpLink& l) const {
        if (!tp_on) {
            d.wr(ddi::dp_tp_ctl(port), ddi::kTpEnable | ddi::kTpPat1 | (l.enhanced ? ddi::kTpEnhanced : 0));
            (void)d.rd(ddi::dp_tp_ctl(port));
            tp_on = true;
        }
        uint32_t lv[4];
        for (uint32_t ln = 0; ln < 4; ++ln) lv[ln] = intel::combo::dp_level(l.vswing[ln], l.preemph[ln]);
        icl_levels(d, port, false, l.rate, l.lanes, lv);
    }
    void lanes_up(const intel::DpLink& l) const { intel::combo::power_up_lanes(d, port, l.lanes); }
    void enable(const intel::DpLink& l) const {
        d.wr(ddi::buf_ctl(port), ddi::kBufEnable | ddi::port_width(l.lanes) | buf_keep);
        (void)icl_buf_wait(d, port);
    }
    void pattern(uint32_t n) const {
        static constexpr uint32_t kPat[5] = {ddi::kTpNormal, ddi::kTpPat1, ddi::kTpPat2, ddi::kTpPat3, ddi::kTpPat3};
        d.rmw(ddi::dp_tp_ctl(port), ddi::kTpPatMask, kPat[n]);
    }
};

// DP enable sequence (BDW vol 11 p.102-103, SKL vol 12 p.111-112, ICL vol 12 p.144-146): port clock, training,
// then the transcoder
bool enable_dp(Device& d, const modes::ModeTiming& m, const ModeWm& wm, uint32_t buf_keep) {
    Display& s = d.disp;
    if (is_edp(s) && !panel_on(d)) return d.fail("modeset: eDP panel power did not come on");
    if (!dp_clock(d, s.link.rate)) return false;
    bool late_normal = false;
    if (d.icl()) {
        IclDpPort port{d, s.port, buf_keep};
        if (!intel::dp_link_train(d, s.aux, s.link, port)) return false;
    } else {
        load_trans(d, false);
        ddi::DpPort<Device> port{d, s.port, buf_keep};
        port.edp_late_normal = late_normal = !d.gen9();
        if (!intel::dp_link_train(d, s.aux, s.link, port)) return false;
    }
    if (!is_edp(s)) d.wr(ddi::trans_clk_sel(s.trans / reg::kPipeStride), ddi::trans_clk(s.port));
    timings(d, m, wm);
    intel::DpMn mn;
    intel::dp_m_n(m.clock, 24, s.link.lanes, s.link.rate, mn);
    d.wr(reg::kDataM1 + s.trans, (mn.tu - 1) << reg::kTuShift | mn.data_m);
    d.wr(reg::kDataN1 + s.trans, mn.data_n);
    d.wr(reg::kLinkM1 + s.trans, mn.link_m);
    d.wr(reg::kLinkN1 + s.trans, mn.link_n);
    d.wr(ddi::kFuncCtl + s.trans, func_ctl(s, m, ddi::kModeDpSst));
    trans_on(d);
    if (is_edp(s) && late_normal) d.rmw(ddi::dp_tp_ctl(0), ddi::kTpPatMask, ddi::kTpNormal); // BDW step 5k
    if (is_edp(s)) backlight_on(d);
    return true;
}

} // namespace

// Level 0 uses New WM0 if set, else Old WM0 (0.1 us); levels 1-4 count 0.5 us; a latency of 0 leaves the level out.
// WM_LP2/3 take levels 3/4 unless level 4 exceeds its maximum (vol 11 p.187-191).
bool bdw_watermarks(uint64_t sskpd, const modes::ModeTiming& m, uint32_t cdclk_khz, bool one_pipe, BdwWm& out) {
    out = {};
    if (!m.clock || !m.htotal) return false;
    const uint32_t lat0 = static_cast<uint32_t>(sskpd >> 56 & 0xff ? sskpd >> 56 & 0xff : sskpd & 0xf);
    const uint32_t lat10[5] = {lat0, static_cast<uint32_t>(sskpd >> 4 & 0xff) * 5, static_cast<uint32_t>(sskpd >> 12 & 0xff) * 5,
                               static_cast<uint32_t>(sskpd >> 20 & 0x1ff) * 5, static_cast<uint32_t>(sskpd >> 32 & 0x1ff) * 5};
    const uint32_t pri = wm_method1(m.clock, lat10[0]);
    if (pri > kWmPipeMax) return false;
    out.pipe = pri << 16;
    const uint32_t line = (m.htotal * 8000u + m.clock / 2) / m.clock, ips = (m.htotal * 8000u + cdclk_khz / 2) / cdclk_khz;
    out.linetime = (ips > 0x1ff ? 0x1ff : ips) << 16 | (line > 0x1ff ? 0x1ff : line);
    uint32_t val[5]{};
    bool ok[5]{};
    for (uint32_t l = 1; l < 5; ++l) {
        const uint32_t m1 = wm_method1(m.clock, lat10[l]), m2 = wm_method2(m, lat10[l]);
        val[l] = m1 < m2 ? m1 : m2;
        ok[l] = lat10[l] && val[l] <= (one_pipe ? kWmLpMaxOne : kWmLpMaxMany);
    }
    if (!one_pipe) return true;
    const uint32_t level[3] = {1, ok[4] ? 3u : 2u, ok[4] ? 4u : 3u};
    for (uint32_t i = 0; i < 3 && ok[level[i]]; ++i) out.lp[i] = reg::kWmLpEnable | level[i] * 2 << 24 | val[level[i]] << 8;
    return true;
}

uint32_t ddi_max_clock(const Device& d) {
    const Display& s = d.disp;
    const Platform p = d.chip.platform;
    if (p != Platform::kBdw && p != Platform::kSkl && p != Platform::kKbl && p != Platform::kCfl && p != Platform::kIcl) return 0;
    const uint32_t last = p == Platform::kIcl ? 1 : 3; // ICL: the combo PHY ports A and B
    if (!s.info.valid || (is_edp(s) ? s.port != 0 : !s.port || s.port > last)) return 0;
    if (is_dp(s) ? !s.aux.ctl : !s.info.digital) return 0;
    // pipe ratio 1: cdclk (BDW vol 11 p.110, SKL vol 12 p.121), twice cdclk on ICL (vol 12 p.160)
    const uint32_t cdclk = cdclk_khz(d) * (d.icl() ? 2 : 1), port = port_limit(d);
    return port < cdclk ? port : cdclk;
}

namespace {

// SKL: memory latencies, the plane's display buffer and its watermarks; SAGV only with one pipe that hides its block
bool skl_mode_wm(Device& d, const modes::ModeTiming& m, ModeWm& wm) {
    Display& s = d.disp;
    if (!s.lat_read && !(s.lat_read = skl_latencies(d, s.lat10))) return d.fail("modeset: no memory latencies from the mailbox");
    uint32_t alloc = 0;
    if (!skl_ddb(d, wm.one_pipe, wm.buf_cfg, alloc)) return d.fail("modeset: display buffer below the plane minimum");
    if (!skl_watermarks(s.lat10, m, alloc, wm.skl)) return d.fail("modeset: level 0 watermark above the display buffer");
    skl_sagv(d, wm.one_pipe && wm.skl.sagv);
    return true;
}

// ICL: the same latencies; SAGV stays on, so a level must cover its block time. Turning it off needs the QGV point
// masking (vol 12 p.201-204), which the driver does not have.
bool icl_mode_wm(Device& d, const modes::ModeTiming& m, ModeWm& wm) {
    Display& s = d.disp;
    if (!s.lat_read && !(s.lat_read = skl_latencies(d, s.lat10))) return d.fail("modeset: no memory latencies from the mailbox");
    uint32_t alloc = 0;
    if (!icl_ddb(d, wm.one_pipe, wm.buf_cfg, wm.cur_cfg, alloc)) return d.fail("modeset: display buffer below the plane minimum");
    if (!icl_watermarks(s.lat10, m, alloc, wm.skl)) return d.fail("modeset: level 0 watermark above the display buffer");
    if (!wm.skl.sagv) return d.fail("modeset: no watermark covers the SAGV block time");
    return true;
}

} // namespace

bool ddi_modeset(Device& d, const modes::ModeTiming& m) {
    Display& s = d.disp;
    if (!m.clock || !m.htotal || !m.vtotal || (m.flags & modes::kModeInterlace) || m.clock > ddi_max_clock(d))
        return d.fail("modeset: timing not supported on this port");
    ModeWm wm;
    wm.one_pipe = !other_pipes(d);
    if (d.icl()) {
        if (!icl_mode_wm(d, m, wm)) return false;
    } else if (d.gen9()) {
        if (!skl_mode_wm(d, m, wm)) return false;
    } else {
        const uint64_t sskpd = d.rd(reg::kSskpd) | uint64_t{d.rd(reg::kSskpd + 4)} << 32;
        if (!bdw_watermarks(sskpd, m, cdclk_khz(d), wm.one_pipe, wm.bdw))
            return d.fail("modeset: primary watermark above the WM_PIPE maximum");
    }
    if (!s.plane_ctl) s.plane_ctl = d.rd(reg::kPlaneCtl + s.pipe);
    // port reversal and the DDI A lane capability as the firmware set them; EDP input and backlight once
    const uint32_t buf_keep = d.rd(ddi::buf_ctl(s.port)) & (1u << 16 | (s.port || d.icl() ? 0 : ddi::kBufLaneCapA));
    if (is_edp(s) && !s.pp_read) s.backlight = d.rd(reg::kPpControl) & reg::kPpBacklight, s.pp_read = true;
    s.edp_input = is_edp(s) ? d.rd(reg::kDdiFuncCtlEdp) & 7u << 12 : 0;
    const bool pw2 = !is_edp(s) || s.pipe; // SKL pipe A, transcoder EDP and DDI A are in power well 1
    if (d.icl() ? !icl_power_on(d) : d.gen9() ? pw2 && !skl_power_on(d) : !power_well_on(d))
        return d.fail("modeset: display power well did not enable");
    if (!d.gen9()) lp_off(d);
    disable(d);
    bool ok = false;
    if (is_dp(s)) {
        for (uint32_t start = 0; !ok && dp_pick(s, m, start, max_lanes(d)); start = s.link.rate + 1)
            if (!(ok = enable_dp(d, m, wm, buf_keep))) disable(d);
    } else if (!(ok = enable_tmds(d, m, wm, buf_keep))) {
        disable(d);
    }
    if (!ok) return d.fail("modeset: the port did not come up");
    for (uint32_t i = 0; i < 3 && !d.gen9(); ++i) d.wr(reg::kWmLpSpr1 + i * 4, 0), d.wr(reg::kWmLp1 + i * 4, wm.bdw.lp[i]);
    s.timing = m, s.active_w = m.hdisplay, s.active_h = m.vdisplay, s.max_w = m.hdisplay, s.max_h = m.vdisplay;
    s.refresh = modes::mode_refresh(m);
    d.log("modeset: ", uint64_t{m.hdisplay} << 16 | m.vdisplay, " pixel clock kHz ", m.clock);
    return true;
}

} // namespace fb::gen8
