// Intel Xe (DG1) combo PHY DPLLs: HDMI WRPLL and DP link rate dividers, enable/disable and DDI clock routing
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "display.h"
#include "drivers/intel-common/combo_phy.h"
#include "abi/syscall.h"

namespace fb::xe {

namespace combo = intel::combo;

// icl_calc_wrpll(), icl_calc_dp_combo_pll() and icl_ddi_combo_pll_get_freq() (intel_dpll_mgr.c:2537-2912) with
// Display WA #22010492432: the fraction halved at a 38.4 MHz reference
bool wrpll_calc(uint32_t port_clock, uint32_t ref_khz, PllState& out) {
    return combo::wrpll(port_clock, ref_khz, ref_khz == 38400, out);
}

bool dp_pll_calc(uint32_t link_rate, uint32_t ref_khz, PllState& out) {
    return combo::dp_pll(link_rate, ref_khz, ref_khz == 38400, out);
}

uint32_t pll_freq(const PllState& s, uint32_t ref_khz) { return combo::pll_freq(s, ref_khz, ref_khz == 38400); }

// combo_pll_enable(): power, dividers, enable and lock; CDCLK already covers the voltage (intel_dpll_mgr.c:3961-4033).
bool dpll_enable(Device& d, uint32_t pll, const PllState& s) {
    const uint32_t en = reg::dg1_dpll_enable(pll);
    d.rmw(en, 0, combo::kPllPowerEnable);
    if (!d.wait(en, combo::kPllPowerState, combo::kPllPowerState, 1000)) return d.fail("dpll: power state timeout");
    d.wr(reg::dg1_dpll_cfgcr0(pll), s.cfgcr0);
    d.wr(reg::dg1_dpll_cfgcr1(pll), s.cfgcr1);
    (void)d.rd(reg::dg1_dpll_cfgcr1(pll));
    d.rmw(en, 0, combo::kPllEnable);
    if (!d.wait(en, combo::kPllLock, combo::kPllLock, 1000)) return d.fail("dpll: lock timeout");
    return true;
}

// icl_pll_disable() (intel_dpll_mgr.c:4081-4110).
void dpll_disable(Device& d, uint32_t pll) {
    const uint32_t en = reg::dg1_dpll_enable(pll);
    d.rmw(en, combo::kPllEnable, 0);
    (void)d.wait(en, combo::kPllLock, 0, 1000);
    d.rmw(en, combo::kPllPowerEnable, 0);
    (void)d.wait(en, combo::kPllPowerState, 0, 1000);
}

// dg1_ddi_enable_clock(): select, then clear CLK_OFF in a separate write (intel_ddi.c:1559-1573, 1690-1713).
void ddi_clock_enable(Device& d, uint32_t phy, uint32_t pll) {
    const uint32_t r = reg::dg1_dpclka_cfgcr0(phy), sh = reg::dg1_dpclka_sel_shift(phy);
    d.rmw(r, 3u << sh, (pll % 2) << sh);
    d.rmw(r, reg::dg1_dpclka_off(phy), 0);
}

void ddi_clock_disable(Device& d, uint32_t phy) { d.rmw(reg::dg1_dpclka_cfgcr0(phy), 0, reg::dg1_dpclka_off(phy)); }

} // namespace fb::xe
