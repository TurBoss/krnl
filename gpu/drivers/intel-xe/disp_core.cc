// Intel Xe (DG1) display core cold init: DC states off, PCH handshake, combo PHYs, power wells, CDCLK, DBUF, MBUS
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "display.h"
#include "xe_tables.h"

namespace fb::xe {

namespace {

using namespace reg;

uint32_t phy_rd(Device& d, uint32_t phy, uint32_t off) { return d.rd(combo_phy_base(phy) + off); }
void phy_wr(Device& d, uint32_t phy, uint32_t off, uint32_t v) { d.wr(combo_phy_base(phy) + off, v); }
void phy_rmw(Device& d, uint32_t phy, uint32_t off, uint32_t clr, uint32_t set) {
    d.rmw(combo_phy_base(phy) + off, clr, set);
}

// DG1 has PHY_MISC for PHY A/B only; A drives B and C drives D (intel_combo_phy.c:130-216).
bool has_phy_misc(uint32_t phy) { return phy < 2; }
bool phy_is_master(uint32_t phy) { return phy == 0 || phy == 2; }

// icl_get_procmon_ref_values(): COMP_DW3 process/voltage, unknown values fall back to 0.85V dot0.
const tables::Procmon& procmon(Device& d, uint32_t phy) {
    switch (phy_rd(d, phy, kPhyCompDw3) & kProcessVoltageMask) {
    case 0x01000000: return tables::kProcmon[1];
    case 0x05000000: return tables::kProcmon[2];
    case 0x02000000: return tables::kProcmon[3];
    case 0x06000000: return tables::kProcmon[4];
    default: return tables::kProcmon[0];
    }
}

// icl_combo_phy_verify_state() (intel_combo_phy.c:151-258).
bool phy_initialized(Device& d, uint32_t phy) {
    if (has_phy_misc(phy) && (d.rd(phy_misc(phy)) & kDeIoCompPwrDown)) return false;
    if (!(phy_rd(d, phy, kPhyCompDw0) & kCompInit)) return false;
    const uint32_t tx8 = phy_rd(d, phy, phy_tx_ln(0) + 8 * 4);
    if (!(tx8 & kOdccClkSel) || (tx8 & kOdccDivSelMask) != kOdccDivSel2) return false;
    if (phy_rd(d, phy, kPhyPcsDw1Ln0) & kDccModeSelectMask) return false;
    const tables::Procmon& pm = procmon(d, phy);
    if ((phy_rd(d, phy, kPhyCompDw1) & 0x00ff00ff) != pm.dw1 || phy_rd(d, phy, kPhyCompDw9) != pm.dw9 ||
        phy_rd(d, phy, kPhyCompDw10) != pm.dw10)
        return false;
    if (phy_is_master(phy) && !(phy_rd(d, phy, kPhyCompDw8) & kIrefgen)) return false;
    return (phy_rd(d, phy, kPhyClDw5) & kClPowerDownEnable) != 0;
}

uint32_t cdclk_decimal(uint32_t khz) { return (khz - 1000 + 250) / 500; } // DIV_ROUND_CLOSEST(cdclk - 1000, 500)

// tgl_calc_voltage_level() (intel_cdclk.c:1682-1694).
uint32_t voltage_level(uint32_t cdclk) {
    static constexpr uint32_t kMax[] = {312000, 326400, 556800, 652800};
    for (uint32_t i = 0; i < 4; ++i)
        if (cdclk <= kMax[i]) return i;
    return 3;
}

// bxt_cdclk_cd2x_div_sel(): DIV_ROUND_CLOSEST(vco, cdclk) 2/3/4/8 -> 0/1/2/3 (intel_cdclk.c:1961-1993).
bool cd2x_sel(uint32_t vco, uint32_t cdclk, uint32_t& sel) {
    switch ((vco + cdclk / 2) / cdclk) {
    case 2: sel = 0; return true;
    case 3: sel = 1; return true;
    case 4: sel = 2; return true;
    case 8: sel = 3; return true;
    default: return false;
    }
}

// mbus and BW_BUDDY are per ABOX 1 and 2 on display version 12 (abox_mask GENMASK(2,1) plus ABOX0).
void mbus_init(Device& d) {
    static constexpr uint32_t kAbox[] = {kMbusAbox0, kMbusAbox1, kMbusAbox2};
    for (uint32_t r : kAbox) d.rmw(r, kMbusAboxMask, kMbusAboxValue);
}

// tgl_bw_buddy_init() without a matching DRAM page mask table entry disables the buddy logic.
// The pcode DRAM query (mbox 0xd) is not implemented, see docs/intel-xe.md.
void bw_buddy_init(Device& d) {
    d.wr(kBwBuddy1Ctl, kBwBuddyDisable);
    d.wr(kBwBuddy2Ctl, kBwBuddyDisable);
}

// gen9_dbuf_slice_set(): request, settle 10 us, check state (intel_display_power.c:1069-1133).
// Both slices: a lone pipe A uses S1|S2 (tgl_allowed_dbufs, skl_watermark.c:815-926).
bool dbuf_enable(Device& d) {
    bool ok = true;
    static constexpr uint32_t kSlices[] = {kDbufCtlS0, kDbufCtlS1};
    for (uint32_t r : kSlices) {
        d.rmw(r, 0, kDbufPowerRequest);
        (void)d.rd(r);
        uint32_t v = 0;
        for (uint32_t us = 0; us < 200 && !(v & kDbufPowerState); us += 10) {
            d.delay_us(10);
            v = d.rd(r);
        }
        if (!(v & kDbufPowerState)) d.log("display: DBUF_CTL ", r, " power state off, reads ", v), ok = false;
    }
    return ok;
}

} // namespace

// gen9_set_dc_state(DC_STATE_DISABLE): rewrite until six consecutive reads agree (intel_display_power_well.c:729-867).
void dc_states_off(Device& d) {
    const uint32_t want = d.rd(kDcStateEn) & ~kDcStateMask;
    uint32_t rewrites = 0, same = 0;
    d.wr(kDcStateEn, want);
    while (rewrites < 100 && same < 6) {
        if (d.rd(kDcStateEn) != want) {
            d.wr(kDcStateEn, want);
            ++rewrites, same = 0;
        } else {
            ++same;
        }
    }
}

// icl_combo_phys_init() for PHY A..D (intel_combo_phy.c:309-373).
void combo_phy_init(Device& d) {
    for (uint32_t phy = 0; phy < 4; ++phy) {
        if (phy_initialized(d, phy)) continue;
        if (has_phy_misc(phy)) d.rmw(phy_misc(phy), kDeIoCompPwrDown, 0);
        uint32_t v = phy_rd(d, phy, phy_tx_ln(0) + 8 * 4);
        v = (v & ~kOdccDivSelMask) | kOdccClkSel | kOdccDivSel2;
        phy_wr(d, phy, kPhyTxGrp + 8 * 4, v);
        phy_wr(d, phy, kPhyPcsDw1Grp, phy_rd(d, phy, kPhyPcsDw1Ln0) & ~kDccModeSelectMask);
        const tables::Procmon& pm = procmon(d, phy);
        phy_rmw(d, phy, kPhyCompDw1, 0xffu << 16 | 0xff, pm.dw1);
        phy_wr(d, phy, kPhyCompDw9, pm.dw9);
        phy_wr(d, phy, kPhyCompDw10, pm.dw10);
        if (phy_is_master(phy)) phy_rmw(d, phy, kPhyCompDw8, 0, kIrefgen);
        phy_rmw(d, phy, kPhyCompDw0, 0, kCompInit);
        phy_rmw(d, phy, kPhyClDw5, 0, kClPowerDownEnable);
    }
}

// hsw_power_well_enable(): fuse PG wait, request, state, fuse PG of the well (intel_display_power_well.c:339-468).
// pg is the power gate number (PW n = PG n), 0 for wells without fuses.
bool power_well_enable(Device& d, uint32_t ctl, uint32_t idx, uint32_t pg) {
    if (pg == 1 && !d.wait(kFuseStatus, fuse_pg(0), fuse_pg(0), 1000)) return d.fail("display: PG0 fuse timeout");
    if ((d.rd(ctl) & (pw_req(idx) | pw_state(idx))) == (pw_req(idx) | pw_state(idx))) return true;
    d.rmw(ctl, 0, pw_req(idx));
    if (!d.wait(ctl, pw_state(idx), pw_state(idx), 1000)) {
        d.log("display: power well state timeout ctl ", ctl, " idx ", idx);
        return false;
    }
    if (pg && !d.wait(kFuseStatus, fuse_pg(pg), fuse_pg(pg), 1000)) {
        d.log("display: power gate fuse timeout pg ", pg);
        return false;
    }
    return true;
}

void power_well_disable(Device& d, uint32_t ctl, uint32_t idx) {
    d.rmw(ctl, pw_req(idx), 0);
    (void)d.wait(ctl, pw_state(idx), 0, 1000);
}

// intel_pixel_rate_to_cdclk() for version 12: two pixels per clock (intel_cdclk.c:2897-2926).
uint32_t cdclk_for_pixclk(uint32_t pixel_khz) { return (pixel_khz + 1) / 2; }

// bxt_set_cdclk() with the PLL disabled and relocked at the new VCO, CD2X pipe none (intel_cdclk.c:1873-2310).
bool cdclk_set(Device& d, uint32_t min_khz) {
    Display& ds = disp(d);
    const tables::CdclkVals* best = nullptr;
    for (const auto& v : tables::kCdclkTable)
        if (v.refclk == ds.ref_khz && v.cdclk >= min_khz && (!best || v.cdclk < best->cdclk)) best = &v;
    if (!best) return d.fail("cdclk: no frequency for the reference clock");
    const uint32_t vco = ds.ref_khz * best->ratio;
    uint32_t sel = 0;
    if (!cd2x_sel(vco, best->cdclk, sel)) return d.fail("cdclk: bad divider");
    uint32_t volt = voltage_level(best->cdclk);
    if (ds.port_clock > 594000 && volt < 2) volt = 2; // intel_ddi.c:3893-3899
    if (ds.cdclk_khz == best->cdclk && ds.cdclk_vco == vco && ds.voltage >= volt) return true;

    if (!pcode_request(d, kPcodeCdclkControl, kCdclkPrepareForChange, kCdclkReadyForChange, kCdclkReadyForChange, 3))
        return d.fail("cdclk: pcode did not accept the change");
    if (d.rd(kDePllEnable) & kDePllPllEnable) {
        d.rmw(kDePllEnable, kDePllPllEnable, 0);
        if (!d.wait(kDePllEnable, kDePllLock, 0, 1000)) return d.fail("cdclk: PLL unlock timeout");
    }
    d.wr(kDePllEnable, best->ratio);
    d.wr(kDePllEnable, best->ratio | kDePllPllEnable);
    if (!d.wait(kDePllEnable, kDePllLock, kDePllLock, 1000)) return d.fail("cdclk: PLL lock timeout");
    d.wr(kCdclkCtl, sel << kCd2xDivShift | kCd2xPipeNone | cdclk_decimal(best->cdclk));
    (void)d.rd(kCdclkCtl);
    uint32_t v = volt;
    if (!pcode_rw(d, kPcodeCdclkControl, v, nullptr, 1)) d.log("cdclk: pcode voltage level write failed");
    ds.cdclk_khz = best->cdclk;
    ds.cdclk_vco = vco;
    ds.voltage = volt;
    return true;
}

// icl_display_core_init() followed by the POWER_DOMAIN_INIT wells and the init-time display WAs
// (intel_display_power.c:1654-1733, 1955-1957; intel_display_driver.c:89-97).
bool display_core_init(Device& d) {
    Display& ds = disp(d);
    if (!(d.rd(kGuCntlProtected) & kDePresent)) return d.fail("display: DEPRESENT fuse clear, no display engine");
    if (d.rd(kDfsm) & kDfsmPipeADisable) return d.fail("display: pipe A fused off");
    d.wr(kPchRawclkFreq, kDg1RawclkValue);

    dc_states_off(d);
    d.rmw(kNdeRstwrnOpt, 0, kResetPchHandshake);
    combo_phy_init(d);
    if (!power_well_enable(d, kPwrWellCtlMain, 0, 1)) return d.fail("display: PW1 enable failed");

    switch ((d.rd(kDssm) & kDssmRefMask) >> kDssmRefShift) {
    case 1: ds.ref_khz = 19200; break;
    case 2: ds.ref_khz = 38400; break;
    default: ds.ref_khz = 24000; break;
    }
    ds.cdclk_khz = ds.cdclk_vco = 0;
    if (!cdclk_set(d, 0)) return false;

    d.rmw(kDbufCtlS0, kDbufTrackerMask, 8u << 19);
    d.rmw(kDbufCtlS1, kDbufTrackerMask, 8u << 19);
    (void)dbuf_enable(d);
    mbus_init(d);
    bw_buddy_init(d);
    d.rmw(kChickenDcpr2, 0, 0xfu << 24); // Wa_14011508470

    // PW2..PW5 (idx 1..4, power gates 2..5) as POWER_DOMAIN_INIT holds them; DC states stay off without DMC.
    for (uint32_t idx = 1; idx <= 4; ++idx)
        if (!power_well_enable(d, kPwrWellCtlMain, idx, idx + 1)) return d.fail("display: PW2-PW5 enable failed");
    // hsw_power_well_sync_hw(): move BIOS requests into the driver register (intel_display_power_well.c:982-998).
    if (const uint32_t bios = d.rd(kPwrWellCtlMainBios)) {
        d.rmw(kPwrWellCtlMain, 0, bios & 0xaaaaaaaa);
        d.wr(kPwrWellCtlMainBios, bios & ~0xaaaaaaaau);
    }

    d.rmw(kClkreqPolicy, kClkreqPolicyMemUpOvrd, 0); // Wa_14013723622
    d.rmw(kClkgateDis0, 0, kDarbfGatingDis);         // Wa_14010480278
    d.wr(kCpuVgaCntrl, kVgaDispDisable);
    (void)d.rd(kCpuVgaCntrl);
    ds.core_ok = true;
    d.log("display: core up, ref kHz ", ds.ref_khz, " cdclk kHz ", ds.cdclk_khz);
    return true;
}

} // namespace fb::xe
