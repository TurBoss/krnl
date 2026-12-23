// Intel Skylake, Kaby Lake and Coffee Lake DDI mode set parts: power wells, DPLLs, buffer translations, display
// buffer allocation, watermarks and SAGV
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gen8.h"
#include "regs.h"
#include "drivers/intel-common/ddi.h"

namespace fb::gen8 {

namespace ddi = intel::ddi;

namespace {

constexpr uint32_t kDdbBlocks = 892;          // vol 12 p.164: blocks 0-891 for the driver
constexpr uint32_t kCursorBlocks = 32;        // p.165 single pipe
constexpr uint32_t kMinBlocks = 8;            // linear and X tiled planes
constexpr uint32_t kMaxLines = 31;            // p.194
constexpr uint32_t kSagvBlock10 = 300;        // p.200: 30 us
constexpr uint32_t kPcodeUs = 150, kSagvUs = 1000, kLatencyUs = 100; // p.198-199
constexpr uint32_t kLockUs = 5000;            // the PRM gives no lock timeout

uint64_t ceil_div(uint64_t a, uint64_t b) { return (a + b - 1) / b; }

// One GT driver mailbox command, data0 in and out; false on a timeout or an error code
bool pcode(Device& d, uint32_t cmd, uint32_t& data0, uint32_t timeout_us) {
    if (!d.wait(reg::kPcodeMailbox, reg::kPcodeBusy, 0, kPcodeUs)) return false;
    d.wr(reg::kPcodeData0, data0);
    d.wr(reg::kPcodeData1, 0);
    d.wr(reg::kPcodeMailbox, reg::kPcodeBusy | cmd);
    if (!d.wait(reg::kPcodeMailbox, reg::kPcodeBusy, 0, timeout_us) || d.rd(reg::kPcodeMailbox)) return false;
    data0 = d.rd(reg::kPcodeData0);
    return true;
}

// A DPLL that another enabled DDI takes its clock from
bool dpll_used(const Device& d, uint32_t n, uint32_t port) {
    const uint32_t ctrl2 = d.rd(ddi::kDpllCtrl2);
    for (uint32_t p = 0; p < 5; ++p)
        if (p != port && (ctrl2 >> p * 3 & 1) && !(ctrl2 & ddi::ctrl2_off(p)) && (ctrl2 >> (p * 3 + 1) & 3) == n) return true;
    return false;
}

} // namespace

// Vol 12 p.193-195 for one linear XRGB8888 plane of the mode's width: levels in 0.1 us, 0 invalid from level 1 up
bool skl_watermarks(const uint16_t lat10[8], const modes::ModeTiming& m, uint32_t alloc, SklWm& out) {
    out = {};
    if (!m.clock || !m.htotal || !m.hdisplay) return false;
    out.linetime = static_cast<uint32_t>(ceil_div(uint64_t{m.htotal} * 8000, m.clock));
    if (out.linetime > 0x1ff) out.linetime = 0x1ff;
    const uint64_t bpl = ceil_div(uint64_t{m.hdisplay} * 4, 512);
    uint64_t blocks0 = 0, lines0 = 0;
    for (uint32_t l = 0; l < 8; ++l) {
        if (l && !lat10[l]) break;
        // method 1 = lat * rate * 4 / 512 as num1 / kDen1, method 2 = ceil(lat * rate / htotal) * blocks per line
        constexpr uint64_t kDen1 = 512 * 10000;
        const uint64_t num1 = uint64_t{lat10[l]} * m.clock * 4;
        const uint64_t m2 = ceil_div(uint64_t{lat10[l]} * m.clock, uint64_t{10000} * m.htotal) * bpl;
        uint64_t blocks, lines;
        if (alloc >= bpl && m2 * kDen1 < num1) blocks = m2 + 1, lines = ceil_div(m2, bpl);
        else blocks = ceil_div(num1, kDen1) + 1, lines = ceil_div(num1, kDen1 * bpl);
        if (l) {
            ++blocks;
            if (blocks < blocks0) blocks = blocks0;
            if (lines < lines0) lines = lines0;
        } else {
            blocks0 = blocks, lines0 = lines;
        }
        if (blocks >= alloc || lines > kMaxLines) break;
        out.level[l] = reg::kSklWmEnable | static_cast<uint32_t>(lines) << reg::kSklWmLinesShift | static_cast<uint32_t>(blocks);
        if (lat10[l] >= kSagvBlock10) out.sagv = true;
    }
    return out.level[0] != 0;
}

// Memory latencies from the mailbox (vol 12 p.199-200), with 2 us more on each valid level when level 0 reads 0
bool skl_latencies(Device& d, uint16_t lat10[8]) {
    for (uint32_t set = 0; set < 2; ++set) {
        uint32_t v = set;
        if (!pcode(d, reg::kPcodeReadLatency, v, kLatencyUs)) return false;
        for (uint32_t i = 0; i < 4; ++i) lat10[set * 4 + i] = static_cast<uint16_t>((v >> i * 8 & 0xff) * 10);
    }
    uint32_t valid = 1; // a level of 0 from 1 up makes it and all above invalid
    while (valid < 8 && lat10[valid]) ++valid;
    const uint16_t add = lat10[0] ? 0 : 20;
    for (uint32_t l = 0; l < 8; ++l) lat10[l] = l < valid ? static_cast<uint16_t>(lat10[l] + add) : 0;
    return true;
}

// Off before planes that cannot hide its 30 us block time, else on (vol 12 p.197-198)
void skl_sagv(Device& d, bool on) {
    if (on) {
        uint32_t v = 3;
        if (d.wait(reg::kPcodeMailbox, reg::kPcodeBusy, 0, kPcodeUs)) {
            d.wr(reg::kPcodeData0, v);
            d.wr(reg::kPcodeData1, 0);
            d.wr(reg::kPcodeMailbox, reg::kPcodeBusy | reg::kPcodeSagv); // no wait for completion
        }
        return;
    }
    const uint64_t end = d.sys.now_us() + kSagvUs;
    do {
        uint32_t v = 0;
        if (pcode(d, reg::kPcodeSagv, v, kPcodeUs) && (v & 1)) return;
    } while (d.sys.now_us() < end);
    d.log("modeset: SAGV did not disable");
}

// The display buffer of the pipe's plane 1: all but the cursor's blocks with one pipe (vol 12 p.165), else the
// firmware's share as it stands; false if below the minimum
bool skl_ddb(const Device& d, bool one_pipe, uint32_t& buf_cfg, uint32_t& alloc) {
    if (one_pipe) {
        alloc = kDdbBlocks - kCursorBlocks, buf_cfg = (alloc - 1) << 16;
        return true;
    }
    buf_cfg = d.rd(reg::kPlaneBufCfg + d.disp.pipe);
    const uint32_t start = buf_cfg & 0x3ff, end = buf_cfg >> 16 & 0x3ff;
    alloc = end >= start ? end - start + 1 : 0;
    return alloc >= kMinBlocks;
}

// Buffer, watermarks and line time before the plane turns on; PLANE_SURF arms them (vol 12 p.195 step 5C)
void skl_wm_write(Device& d, const SklWm& wm, uint32_t buf_cfg, bool one_pipe) {
    const uint32_t pipe = d.disp.pipe;
    d.wr(reg::kWmLinetime + pipe / reg::kPipeStride * 4, wm.linetime);
    d.wr(reg::kPlaneBufCfg + pipe, buf_cfg);
    if (one_pipe) d.wr(reg::kCurBufCfg + pipe, (kDdbBlocks - 1) << 16 | (kDdbBlocks - kCursorBlocks));
    for (uint32_t l = 0; l < 8; ++l) d.wr(reg::kPlaneWm + pipe + l * 4, wm.level[l]);
    d.wr(reg::kPlaneWmTrans + pipe, 0); // the driver does not enable IPC
}

// Power well 2 for transcoders A-C (vol 12 p.111 step 1), left on: AUX of DDI B-D is in it too
bool skl_power_on(Device& d) {
    if ((d.rd(reg::kPwrWellCtl2) & (reg::kPw2Req | reg::kPw2State)) != (reg::kPw2Req | reg::kPw2State)) {
        d.rmw(reg::kPwrWellCtl2, 0, reg::kPw2Req);
        if (!d.wait(reg::kPwrWellCtl2, reg::kPw2State, reg::kPw2State, 20)) return d.fail("modeset: power well 2 did not enable");
    }
    if (!d.wait(reg::kFuseStatus, reg::kFusePg2Done, reg::kFusePg2Done, 1)) return d.fail("modeset: power gate 2 fuses not distributed");
    return true;
}

// DDI IO power (step 4), after the port PLL
bool skl_io_power_on(Device& d, uint32_t port) {
    const uint32_t req = reg::io_power_req(port);
    d.rmw(reg::kPwrWellCtl2, 0, req);
    if (!d.wait(reg::kPwrWellCtl2, req >> 1, req >> 1, 20)) return d.fail("modeset: DDI IO power did not enable");
    return true;
}

// A DPLL for `port` (vol 12 p.127-131): DPLL0 for eDP at its link rate, else one another DDI runs with the same
// setup, else a free one, in the order DPLL1, 3, 2. DPLL0 clocks cdclk and is never reprogrammed. cfgcr1/2 only for
// HDMI mode.
bool skl_dpll_on(Device& d, uint32_t port, uint32_t ctrl1, uint32_t cfgcr1, uint32_t cfgcr2) {
    const bool hdmi = ctrl1 & ddi::kCtrl1Hdmi;
    uint32_t n = 0;
    const uint32_t dpll0 = d.rd(ddi::kDpllCtrl1) >> ddi::ctrl1_shift(0) & 0x3f;
    const bool on0 = port == 0 && !hdmi && (dpll0 & 0x3e) == (ctrl1 & 0x3e) && (d.rd(ddi::kSklPllCtl[0]) & ddi::kSklPllEnable);
    for (uint32_t i = 0; i < 3 && !n && !on0; ++i) {
        const uint32_t c = ddi::kSklDpOrder[i];
        if (!dpll_used(d, c, port)) continue;
        const bool same = (d.rd(ddi::kDpllCtrl1) >> ddi::ctrl1_shift(c) & 0x3f) == ctrl1 &&
                          (!hdmi || (d.rd(ddi::dpll_cfgcr1(c)) == cfgcr1 && d.rd(ddi::dpll_cfgcr2(c)) == cfgcr2));
        if (same && (d.rd(ddi::kSklPllCtl[c]) & ddi::kSklPllEnable)) n = c;
    }
    for (uint32_t i = 0; i < 3 && !n && !on0; ++i)
        if (!dpll_used(d, ddi::kSklDpOrder[i], port)) n = ddi::kSklDpOrder[i];
    if (!n && !on0) return d.fail("modeset: no free DPLL");
    if (n && (!(d.rd(ddi::kSklPllCtl[n]) & ddi::kSklPllEnable) || !dpll_used(d, n, port))) {
        d.rmw(ddi::kSklPllCtl[n], ddi::kSklPllEnable, 0); // reprogrammed only while off
        d.rmw(ddi::kDpllCtrl1, 0x3fu << ddi::ctrl1_shift(n), ctrl1 << ddi::ctrl1_shift(n));
        (void)d.rd(ddi::kDpllCtrl1);
        if (hdmi) {
            d.wr(ddi::dpll_cfgcr1(n), cfgcr1);
            d.wr(ddi::dpll_cfgcr2(n), cfgcr2);
            (void)d.rd(ddi::dpll_cfgcr1(n)), (void)d.rd(ddi::dpll_cfgcr2(n));
        }
        d.rmw(ddi::kSklPllCtl[n], 0, ddi::kSklPllEnable);
        if (!d.wait(ddi::kDpllStatus, ddi::dpll_lock(n), ddi::dpll_lock(n), kLockUs)) return d.fail("modeset: DPLL did not lock");
    }
    d.rmw(ddi::kDpllCtrl2, ddi::ctrl2_mask(port) | ddi::ctrl2_off(port), ddi::ctrl2_map(port, n));
    return true;
}

// The port's clock off; its DPLL too unless another DDI uses it or it is DPLL0 (vol 12 p.130)
void skl_dpll_off(Device& d, uint32_t port) {
    const uint32_t ctrl2 = d.rd(ddi::kDpllCtrl2);
    d.wr(ddi::kDpllCtrl2, ctrl2 | ddi::ctrl2_off(port));
    if (!(ctrl2 >> port * 3 & 1) || (ctrl2 & ddi::ctrl2_off(port))) return;
    const uint32_t n = ctrl2 >> (port * 3 + 1) & 3;
    if (n && !dpll_used(d, n, port)) d.rmw(ddi::kSklPllCtl[n], ddi::kSklPllEnable, 0);
}

// DP entries 0-8, the HDMI entry 9 and the I_boost of the port's mode (vol 12 p.181-183, KBL vol 12 p.187-188).
// CFL takes the KBL values as i915 does (intel_ddi_buf_trans.c:1826-1838); eDP low swing waits for the VBT.
void skl_buf_trans(Device& d, uint32_t port, bool hdmi) {
    const Segment seg = segment_for(d.chip.device);
    const bool kbl = d.chip.platform == Platform::kKbl || d.chip.platform == Platform::kCfl;
    const ddi::SklDpTrans& dp = seg == Segment::kY ? (kbl ? ddi::kKblDpY : ddi::kSklDpY)
                              : seg == Segment::kU ? (kbl ? ddi::kKblDpU : ddi::kSklDpU)
                                                   : (kbl ? ddi::kKblDpHs : ddi::kSklDpHs);
    const ddi::BufTrans& h = seg == Segment::kY ? ddi::kSklHdmiY[ddi::kSklHdmiDefault] : ddi::kSklHdmi[ddi::kSklHdmiDefault];
    ddi::load_buf_trans(d, port, dp.e, h);
    const uint32_t hdmi_iboost = seg == Segment::kY ? ddi::kSklHdmiYIboost : ddi::kSklHdmiIboost;
    ddi::skl_iboost(d, port, hdmi ? hdmi_iboost : dp.iboost, port == 0 && (d.rd(ddi::buf_ctl(0)) & ddi::kBufLaneCapA));
}

} // namespace fb::gen8
