// Intel CHV/BSW DPIO PHY: IOSF sideband access and the display PLL of each pipe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "dpio_chv.h"
#include "regs.h"

namespace fb::gen8 {

namespace {

// Opcodes and the device/function of the PHYs (vlv_iosf_sb.c:20-26, :138; i915_reg.h:156-181)
constexpr uint32_t kSbMemRead = 0x00, kSbMemWrite = 0x01, kSbCrRead = 0x06, kSbCrWrite = 0x07, kDpioDevfn = 0;
constexpr uint32_t kIdleUs = 5000, kDoneUs = 10000; // vlv_iosf_sb.c:101, :122
constexpr uint32_t kLockUs = 1000;                   // intel_dpll.c:2126

bool is_dpio(uint32_t port) { return port == reg::kIosfPortDpio || port == reg::kIosfPortDpio2; }

bool sideband(const Device& d, uint32_t port, uint32_t addr, uint32_t& val, bool write) {
    constexpr uint32_t bell = reg::kVlvBase + reg::kIosfDoorbell;
    if (!d.wait(bell, reg::kIosfBusy, 0, kIdleUs)) return false; // an earlier message may still be in flight
    const uint32_t op = is_dpio(port) ? (write ? kSbMemWrite : kSbMemRead) : (write ? kSbCrWrite : kSbCrRead);
    const uint32_t devfn = is_dpio(port) ? kDpioDevfn : 0;
    d.wr(reg::kVlvBase + reg::kIosfAddr, addr);
    d.wr(reg::kVlvBase + reg::kIosfData, write ? val : 0);
    d.wr(bell, devfn << 24 | op << 16 | port << 8 | 0xfu << 4 | reg::kIosfBusy); // all byte enables, BAR 0
    if (!d.wait(bell, reg::kIosfBusy, 0, kDoneUs)) return false;
    if (!write) val = d.rd(reg::kVlvBase + reg::kIosfData);
    return true;
}

// PHY0 answers on IOSF_PORT_DPIO_2 on CHV, PHY1 on IOSF_PORT_DPIO (vlv_sideband.c:76-87)
uint32_t dpio_port(uint32_t phy) { return phy ? reg::kIosfPortDpio : reg::kIosfPortDpio2; }

bool dpio_rmw(const Device& d, uint32_t phy, uint32_t addr, uint32_t clr, uint32_t set) {
    uint32_t v = 0;
    return dpio_read(d, phy, addr, v) && dpio_write(d, phy, addr, (v & ~clr) | set);
}

bool transcoder_off(const Device& d, uint32_t pipe) {
    return !(d.rd(reg::kVlvBase + reg::kPipeConf + reg::kChvPipeOff[pipe]) & reg::kTransEnable);
}

// DPLL with the reference on and VGA mode off; pipes B and C take the integrated CRI clock (intel_dpll.c:1427)
uint32_t dpll_base(uint32_t pipe) {
    return reg::kDpllSscRefChv | reg::kDpllRefClk | reg::kDpllVgaDis | (pipe ? reg::kDpllCriClk : 0u);
}

// Dividers, lock detection and loop filter by the VCO (intel_dpll.c:2010 chv_prepare_pll)
bool prepare(const Device& d, uint32_t pipe, const ChvDpll& c) {
    using namespace dpio;
    const uint32_t phy = phy_of(pipe), ch = ch_of(pipe), frac = c.m2 & kM2FracMask;
    uint32_t filter = loop_filter(4, 9, 3), tdc = 0; // above 6.48 GHz: unsupported, the values of the top range
    if (c.vco_khz == 5400000) filter = loop_filter(3, 8, 1), tdc = 9;
    else if (c.vco_khz <= 6200000) filter = loop_filter(5, 11, 3), tdc = 9;
    else if (c.vco_khz <= 6480000) tdc = 8;
    return dpio_write(d, phy, cmn_dw13(ch), 5u << kS1Shift | c.p1 << kP1Shift | c.p2 << kP2Shift | 1u << kKShift) &&
           dpio_write(d, phy, pll_dw(ch, 0), c.m2 >> 22 & kM2Mask) &&
           dpio_write(d, phy, pll_dw(ch, 1), kM1DivBy2 | c.n << kNShift) &&
           dpio_write(d, phy, pll_dw(ch, 2), frac) &&
           dpio_rmw(d, phy, pll_dw(ch, 3), kFeedFwdMask | kFracEnable, 2u | (frac ? kFracEnable : 0u)) &&
           dpio_rmw(d, phy, pll_dw(ch, 9), kLockThreshMask | kLockCoarse, 5u << 1 | (frac ? 0u : kLockCoarse)) &&
           dpio_write(d, phy, pll_dw(ch, 6), filter) &&
           dpio_rmw(d, phy, pll_dw(ch, 8), kTdcMask, tdc) &&
           dpio_rmw(d, phy, cmn_dw14(ch), 0, kAfcRecal);
}

} // namespace

bool iosf_read(const Device& d, uint32_t port, uint32_t addr, uint32_t& val) { return sideband(d, port, addr, val, false); }
bool iosf_write(const Device& d, uint32_t port, uint32_t addr, uint32_t val) { return sideband(d, port, addr, val, true); }
bool dpio_read(const Device& d, uint32_t phy, uint32_t addr, uint32_t& val) { return iosf_read(d, dpio_port(phy), addr, val); }
bool dpio_write(const Device& d, uint32_t phy, uint32_t addr, uint32_t val) { return iosf_write(d, dpio_port(phy), addr, val); }

bool chv_pll_read(const Device& d, uint32_t pipe, ChvDpll& out) {
    using namespace dpio;
    out = {};
    if (pipe > 2 || !(d.rd(reg::kVlvBase + reg::kChvDpll[pipe]) & reg::kDpllVco)) return false; // DSI or off
    const uint32_t phy = phy_of(pipe), ch = ch_of(pipe);
    uint32_t dw13 = 0, dw0 = 0, dw1 = 0, dw2 = 0, dw3 = 0;
    if (!dpio_read(d, phy, cmn_dw13(ch), dw13) || !dpio_read(d, phy, pll_dw(ch, 0), dw0) || !dpio_read(d, phy, pll_dw(ch, 1), dw1) ||
        !dpio_read(d, phy, pll_dw(ch, 2), dw2) || !dpio_read(d, phy, pll_dw(ch, 3), dw3)) return false;
    if (dw13 == ~0u) return false; // the PHY does not answer, vlv_sideband.c:96
    out.m1 = (dw1 & kM1Mask) == kM1DivBy2 ? 2 : 0;
    out.m2 = (dw0 & kM2Mask) << 22 | (dw3 & kFracEnable ? dw2 & kM2FracMask : 0u);
    out.n = (dw1 & kNMask) >> kNShift;
    out.p1 = (dw13 & kP1Mask) >> kP1Shift, out.p2 = (dw13 & kP2Mask) >> kP2Shift;
    return chv_dpll_clock(out) != 0;
}

// chv_enable_pll (intel_dpll.c:2131): reference first, dividers, the 10-bit clock 100 ns before the VCO, then
// DPLL_MD; pipes B and C reach theirs through DPLLBMD and CBR4 (WaPixelRepeatModeFixForC0:chv)
bool chv_pll_enable(const Device& d, uint32_t pipe, const ChvDpll& c, uint32_t pixel_multiplier) {
    using namespace dpio;
    if (pipe > 2 || c.n != 1 || c.m1 != 2 || !c.p1 || !c.p2 || !pixel_multiplier || pixel_multiplier > 64) return false;
    if (!transcoder_off(d, pipe)) return false;
    const uint32_t phy = phy_of(pipe), ch = ch_of(pipe), dpll = reg::kVlvBase + reg::kChvDpll[pipe];
    d.wr(dpll, dpll_base(pipe));
    if (!prepare(d, pipe, c) || !dpio_rmw(d, phy, cmn_dw14(ch), 0, kDclkpEn)) return false;
    const uint64_t t0 = d.sys.now_us();
    (void)d.wait_for([&] { return d.sys.now_us() - t0 >= 1; }, 10); // over 100 ns, intel_dpll.c:2118
    d.wr(dpll, dpll_base(pipe) | reg::kDpllVco);
    const bool locked = d.wait(dpll, reg::kDpllLock, reg::kDpllLock, kLockUs);
    const uint32_t md = (pixel_multiplier - 1) << reg::kDpllMdMultShift;
    if (pipe) {
        d.wr(reg::kVlvBase + reg::kCbr4, reg::cbr_dpllbmd(pipe));
        d.wr(reg::kVlvBase + reg::kChvDpllMd[1], md);
        d.wr(reg::kVlvBase + reg::kCbr4, 0);
    } else {
        d.wr(reg::kVlvBase + reg::kChvDpllMd[0], md);
        (void)d.rd(reg::kVlvBase + reg::kChvDpllMd[0]);
    }
    return locked;
}

bool chv_pll_disable(const Device& d, uint32_t pipe) {
    if (pipe > 2 || !transcoder_off(d, pipe)) return false;
    const uint32_t dpll = reg::kVlvBase + reg::kChvDpll[pipe];
    d.wr(dpll, dpll_base(pipe));
    (void)d.rd(dpll);
    return dpio_rmw(d, dpio::phy_of(pipe), dpio::cmn_dw14(dpio::ch_of(pipe)), dpio::kDclkpEn, 0);
}

} // namespace fb::gen8
