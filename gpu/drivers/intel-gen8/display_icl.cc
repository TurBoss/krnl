// Intel Ice Lake DDI mode set parts on the combo PHY ports A and B: power wells, data buffer, watermarks, DPLLs,
// IO and AUX power and signal levels; references are to the ICL PRM (1.20) vol 12 unless noted
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gen8.h"
#include "regs.h"
#include "drivers/intel-common/combo_phy.h"
#include "drivers/intel-common/ddi.h"

namespace fb::gen8 {

namespace combo = intel::combo;

namespace {

constexpr uint32_t kSliceBlocks = 1024;  // p.270: DBUF_S1 blocks 0-1023, DBUF_S2 1024-2047
constexpr uint32_t kCursorBlocks = 32;   // p.271 single pipe
constexpr uint32_t kMinBlocks = 8;       // p.270 linear and X tiled planes
constexpr uint32_t kBlockBytes = 512;    // p.366
constexpr uint32_t kMaxLines = 31;       // p.368
constexpr uint32_t kSagvBlock10 = 100;   // p.373: 10 us
constexpr uint32_t kPowerUs = 20, kAuxPowerUs = 10, kDbufUs = 10; // p.217, p.361, p.144
constexpr uint32_t kPllPowerUs = 10, kPllLockUs = 600;           // p.173-174: power at once, lock in 600 us
constexpr uint32_t kBufIdleUs = 500;     // p.146 step 7h, p.151 step 7d

uint64_t ceil_div(uint64_t a, uint64_t b) { return (a + b - 1) / b; }

// The DPLL whose clock DDI `port` takes, or ~0u if its clock is off
uint32_t port_pll(const Device& d, uint32_t port) {
    const uint32_t v = d.rd(reg::kDpclkaCfgcr0);
    return v & reg::dpclka_off(port) ? ~0u : v >> 2 * port & 3;
}

bool pll_used(const Device& d, uint32_t n, uint32_t port) {
    for (uint32_t p = 0; p < 2; ++p)
        if (p != port && port_pll(d, p) == n) return true;
    return false;
}

// Power well n of the driver's request, after the wells below it (p.216-217)
bool well_on(Device& d, uint32_t n) {
    const uint32_t req = reg::icl_pw_req(n);
    if ((d.rd(reg::kPwrWellCtl2) & (req | req >> 1)) != (req | req >> 1)) {
        d.rmw(reg::kPwrWellCtl2, 0, req);
        if (!d.wait(reg::kPwrWellCtl2, req >> 1, req >> 1, kPowerUs)) return d.fail("modeset: power well did not enable");
    }
    if (!d.wait(reg::kFuseStatus, reg::icl_fuse_pg(n), reg::icl_fuse_pg(n), kPowerUs)) return d.fail("modeset: power gate fuses not distributed");
    return true;
}

} // namespace

// Display11 watermarks of one linear XRGB8888 plane of the mode's width, unscaled (p.365-369); levels in 0.1 us,
// 0 invalid from level 1 up; sagv tells whether an enabled level covers the SAGV block time
bool icl_watermarks(const uint16_t lat10[8], const modes::ModeTiming& m, uint32_t alloc, SklWm& out) {
    out = {};
    if (!m.clock || !m.htotal || !m.hdisplay) return false;
    out.linetime = static_cast<uint32_t>(ceil_div(uint64_t{m.htotal} * 8000, m.clock));
    if (out.linetime > 0x1ff) out.linetime = 0x1ff;
    const uint64_t bytes = uint64_t{m.hdisplay} * 4, bpl = ceil_div(bytes, kBlockBytes) + 1;
    const bool tiny = uint64_t{m.htotal} * 4 < kBlockBytes && bytes < kBlockBytes;
    for (uint32_t l = 0; l < 8; ++l) {
        if (l && !lat10[l]) break;
        // method 1 = lat * rate * 4 / 512 + 1 as num1 / kDen1; method 2 = ceil(lat * rate / htotal) * blocks per line
        constexpr uint64_t kDen1 = kBlockBytes * 10000;
        const uint64_t num1 = uint64_t{lat10[l]} * m.clock * 4 + kDen1;
        const uint64_t m2 = ceil_div(uint64_t{lat10[l]} * m.clock, uint64_t{10000} * m.htotal) * bpl;
        const bool use2 = tiny || alloc >= bpl || uint64_t{lat10[l]} * m.clock >= uint64_t{m.htotal} * 10000;
        const uint64_t blocks = (use2 ? m2 : ceil_div(num1, kDen1)) + 1;
        const uint64_t lines = use2 ? ceil_div(m2, bpl) : ceil_div(num1, kDen1 * bpl);
        if (blocks >= alloc || lines > kMaxLines || ceil_div(blocks * 11, 10) >= alloc) break;
        out.level[l] = reg::kSklWmEnable | static_cast<uint32_t>(lines) << reg::kSklWmLinesShift | static_cast<uint32_t>(blocks);
        if (lat10[l] >= kSagvBlock10) out.sagv = true;
    }
    return out.level[0] != 0;
}

// The display buffer of the pipe's plane 1 (p.269-273). One pipe: all of one slice but 32 cursor blocks, DBUF_S1 for
// pipes A and B, DBUF_S2 for pipe C (the pipe ratio table allows one slice at any ratio); else the firmware's share.
bool icl_ddb(const Device& d, bool one_pipe, uint32_t& buf_cfg, uint32_t& cur_cfg, uint32_t& alloc) {
    if (one_pipe) {
        const uint32_t first = d.disp.index == 2 ? kSliceBlocks : 0, end = first + kSliceBlocks - kCursorBlocks;
        alloc = kSliceBlocks - kCursorBlocks, buf_cfg = (end - 1) << 16 | first;
        cur_cfg = (first + kSliceBlocks - 1) << 16 | end;
        return true;
    }
    buf_cfg = d.rd(reg::kPlaneBufCfg + d.disp.pipe), cur_cfg = 0;
    const uint32_t start = buf_cfg & 0x7ff, end = buf_cfg >> 16 & 0x7ff; // vol 2c part 2 p.399: 11 bits
    alloc = end >= start ? end - start + 1 : 0;
    return alloc >= kMinBlocks;
}

// Buffer, watermarks and line time before the plane turns on; PLANE_SURF arms them (p.369 step 5C). The transition
// watermark stays off: the driver does not enable IPC.
void icl_wm_write(Device& d, const SklWm& wm, uint32_t buf_cfg, uint32_t cur_cfg) {
    const uint32_t pipe = d.disp.pipe;
    d.wr(reg::kWmLinetime + pipe / reg::kPipeStride * 4, wm.linetime);
    d.wr(reg::kPlaneBufCfg + pipe, buf_cfg);
    if (cur_cfg) d.wr(reg::kCurBufCfg + pipe, cur_cfg);
    for (uint32_t l = 0; l < 8; ++l) d.wr(reg::kPlaneWm + pipe + l * 4, wm.level[l]);
    d.wr(reg::kPlaneWmTrans + pipe, 0);
}

// The power wells of the pipe and transcoder, left on (p.215-217): PG1 holds pipe A, transcoder EDP and DDI A; PG3
// transcoders A-C, pipe B and DDI B-F; PG4 pipe C. Pipe C takes DBUF_S2 (p.270).
bool icl_power_on(Device& d) {
    const Display& s = d.disp;
    const uint32_t top = s.index == 2 ? 4 : s.index == 1 || s.trans != reg::kTransEdp ? 3 : 1;
    for (uint32_t n = 1; n <= top; ++n)
        if (!well_on(d, n)) return false;
    if (s.index != 2 || (d.rd(reg::kDbufCtlS2) & reg::kDbufState)) return true;
    d.rmw(reg::kDbufCtlS2, 0, reg::kDbufReq);
    return d.wait(reg::kDbufCtlS2, reg::kDbufState, reg::kDbufState, kDbufUs) || d.fail("modeset: DBUF_S2 did not power up");
}

// Combo PHY initialization (p.334-335): PHY A, the comp master, before PHY B
void icl_phy_init(Device& d, uint32_t port) {
    for (uint32_t phy = 0; phy <= port; ++phy) combo::init(d, phy, true, phy == 0, false);
}

// AUX IO power of a combo PHY port (p.361): request, Lane Enable AUX, then the state within 10 us
bool icl_aux_power_on(Device& d, uint32_t port) {
    const uint32_t req = 2u << 2 * port;
    if ((d.rd(reg::kPwrWellCtlAux2) & (req | req >> 1)) == (req | req >> 1)) return true;
    icl_phy_init(d, port);
    d.rmw(reg::kPwrWellCtlAux2, 0, req);
    d.rmw(combo::base(port) + combo::kClDw12, 0, combo::kClAuxLaneEnable);
    return d.wait(reg::kPwrWellCtlAux2, req >> 1, req >> 1, kAuxPowerUs) || d.fail("modeset: AUX IO power did not enable");
}

// DDI IO power (DP step 5, HDMI step 4) after the port PLL; off after the port (DP step 5, HDMI step 3 of disabling)
bool icl_io_power(Device& d, uint32_t port, bool on) {
    const uint32_t req = 2u << 2 * port;
    if (!on) return d.rmw(reg::kPwrWellCtlDdi2, req, 0), true;
    icl_phy_init(d, port);
    d.rmw(reg::kPwrWellCtlDdi2, 0, req);
    return d.wait(reg::kPwrWellCtlDdi2, req >> 1, req >> 1, kPowerUs) || d.fail("modeset: DDI IO power did not enable");
}

// A DPLL for `port` (p.173-176): the one the other combo port runs with the same setup, else a free one, DPLL0
// first. No SSC; the DDI clocks stay at most 594 MHz, so the voltage level follows cdclk alone (p.191) and needs no
// change. The clock select and the clock enable are separate writes.
bool icl_dpll_on(Device& d, uint32_t port, const combo::PllState& st) {
    const uint32_t cfgcr1 = st.cfgcr1 | combo::kCfgcr1Central8400; // the default the PRM keeps (vol 2c part 1 p.491)
    uint32_t n = ~0u;
    for (uint32_t i = 0; i < 2 && n == ~0u; ++i)
        if (pll_used(d, i, port) && (d.rd(reg::icl_dpll_enable(i)) & combo::kPllLock) && d.rd(reg::icl_dpll_cfgcr0(i)) == st.cfgcr0 &&
            d.rd(reg::icl_dpll_cfgcr1(i)) == cfgcr1)
            n = i;
    for (uint32_t i = 0; i < 2 && n == ~0u; ++i)
        if (!pll_used(d, i, port)) n = i;
    if (n == ~0u) return d.fail("modeset: no free DPLL");
    const uint32_t en = reg::icl_dpll_enable(n);
    if (!pll_used(d, n, port)) {
        if (d.rd(en) & combo::kPllEnable) { // reprogrammed only while off
            d.rmw(en, combo::kPllEnable, 0);
            (void)d.wait(en, combo::kPllLock, 0, kPllPowerUs);
        }
        d.rmw(en, 0, combo::kPllPowerEnable);
        if (!d.wait(en, combo::kPllPowerState, combo::kPllPowerState, kPllPowerUs)) return d.fail("modeset: DPLL power did not enable");
        d.wr(reg::icl_dpll_cfgcr0(n), st.cfgcr0);
        d.wr(reg::icl_dpll_cfgcr1(n), cfgcr1);
        (void)d.rd(reg::icl_dpll_cfgcr1(n));
        d.rmw(en, 0, combo::kPllEnable);
        if (!d.wait(en, combo::kPllLock, combo::kPllLock, kPllLockUs)) return d.fail("modeset: DPLL did not lock");
    }
    d.rmw(reg::kDpclkaCfgcr0, 3u << 2 * port, n << 2 * port);
    d.rmw(reg::kDpclkaCfgcr0, reg::dpclka_off(port), 0);
    return true;
}

// The port's clock off; its DPLL off and unpowered unless the other port uses it (p.174)
void icl_dpll_off(Device& d, uint32_t port) {
    const uint32_t n = port_pll(d, port);
    d.rmw(reg::kDpclkaCfgcr0, 0, reg::dpclka_off(port));
    if (n > 1 || pll_used(d, n, port)) return;
    const uint32_t en = reg::icl_dpll_enable(n);
    d.rmw(en, combo::kPllEnable, 0);
    if (!d.wait(en, combo::kPllLock, 0, kPllPowerUs)) d.log("modeset: DPLL did not unlock");
    d.rmw(en, combo::kPllPowerEnable, 0);
    (void)d.wait(en, combo::kPllPowerState, 0, kPllPowerUs);
}

// The DPLL reference by DSSM (vol 2c part 1 p.614)
uint32_t icl_ref_khz(const Device& d) {
    static constexpr uint32_t kRef[] = {24000, 19200, 38400};
    const uint32_t r = d.rd(reg::kDssm) >> 29;
    return r < 3 ? kRef[r] : 0;
}

// Signal levels of each lane (p.335-339): DP levels of the DP table, also for eDP until the VBT tells a low swing
// panel; HDMI at its default without a VBT level. port_clock in kHz.
void icl_levels(Device& d, uint32_t port, bool hdmi, uint32_t port_clock, uint32_t lanes, const uint32_t* levels) {
    if (hdmi) {
        const uint32_t lv[4] = {combo::kHdmiDefault, combo::kHdmiDefault, combo::kHdmiDefault, combo::kHdmiDefault};
        return combo::set_levels(d, port, combo::kHdmi, sizeof(combo::kHdmi) / sizeof(combo::kHdmi[0]), false, port_clock, 4, lv, false);
    }
    combo::set_levels(d, port, combo::kIclDp, sizeof(combo::kIclDp) / sizeof(combo::kIclDp[0]), true, port_clock, lanes, levels, false);
}

bool icl_buf_wait(Device& d, uint32_t port) {
    return d.wait(intel::ddi::buf_ctl(port), intel::ddi::kBufIdle, 0, kBufIdleUs) || d.fail("modeset: DDI buffer stays idle");
}

} // namespace fb::gen8
