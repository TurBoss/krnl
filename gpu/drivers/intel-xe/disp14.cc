// Intel Xe display version 14 (Meteor Lake) core: power wells, PM demand, CDCLK crawl and squash, DBUF, BW buddy,
// watermark latencies and AUX power
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "display.h"
#include "xe_tables.h"

namespace fb::xe {

namespace {

using namespace reg;

constexpr uint32_t kVcoUnknown = ~0u;     // forces a full PLL disable and enable (cdclk_pll_is_unknown)
constexpr uint32_t kDbufSlices = 4;       // XE_LPDP_FEATURES dbuf.slice_mask S1..S4
constexpr uint32_t kAboxes = 2;           // XE_LPDP_FEATURES abox_mask GENMASK(1, 0)
constexpr uint32_t kPipes = 4;

uint32_t get(uint32_t v, uint32_t hi, uint32_t lo) { return v >> lo & ((2u << (hi - lo)) - 1); }
uint32_t put(uint32_t v, uint32_t hi, uint32_t lo, uint32_t f) {
    const uint32_t m = ((2u << (hi - lo)) - 1) << lo;
    return (v & ~m) | (f << lo & m);
}
uint32_t max(uint32_t a, uint32_t b) { return a > b ? a : b; }

// intel_pmdemand_check_prev_transaction(): no request pending and none in flight, 10 ms each.
bool pmd_idle(Device& d) {
    return d.wait(kPmdemandReq1, kPmdemandReqEnable, 0, 10000) && d.wait(kDcprStatus1, kPmdemandInflight, 0, 10000);
}

// The request completes when the Punit clears REQ_ENABLE (polled as intel_pmdemand_poll() does).
bool pmd_kick(Device& d) {
    d.rmw(kPmdemandReq1, 0, kPmdemandReqEnable);
    if (d.wait(kPmdemandReq1, kPmdemandReqEnable, 0, 10000)) return true;
    d.log("display: PM demand request not answered, reads ", d.rd(kPmdemandReq1));
    return false;
}

// intel_pmdemand_init_pmdemand_params() field layout (intel_display_regs.h:1603-1616).
Pmdemand pmd_decode(uint32_t r0, uint32_t r1) {
    Pmdemand p;
    p.qclk_gv_bw = get(r0, 31, 16), p.voltage = get(r0, 14, 12), p.qclk_gv_index = get(r0, 11, 8);
    p.pipes = get(r0, 7, 6), p.dbufs = get(r0, 5, 4), p.phys = get(r0, 2, 0);
    p.cdclk_mhz = get(r1, 30, 20), p.ddiclk_mhz = get(r1, 18, 8), p.scalers = get(r1, 6, 4), p.plls = get(r1, 2, 0);
    return p;
}

void pmd_encode(const Pmdemand& p, uint32_t& r0, uint32_t& r1) {
    r0 = put(r0, 31, 16, p.qclk_gv_bw > 0xffff ? 0xffff : p.qclk_gv_bw);
    r0 = put(r0, 14, 12, p.voltage), r0 = put(r0, 11, 8, p.qclk_gv_index);
    r0 = put(r0, 7, 6, p.pipes), r0 = put(r0, 5, 4, p.dbufs), r0 = put(r0, 2, 0, p.phys);
    r1 = put(r1, 30, 20, p.cdclk_mhz), r1 = put(r1, 18, 8, p.ddiclk_mhz);
    r1 = put(r1, 6, 4, p.scalers), r1 = put(r1, 2, 0, p.plls);
}

Pmdemand pmd_max(const Pmdemand& a, const Pmdemand& b) {
    Pmdemand m;
    m.qclk_gv_bw = max(a.qclk_gv_bw, b.qclk_gv_bw), m.voltage = max(a.voltage, b.voltage);
    m.qclk_gv_index = max(a.qclk_gv_index, b.qclk_gv_index), m.phys = max(a.phys, b.phys);
    m.pipes = max(a.pipes, b.pipes), m.dbufs = max(a.dbufs, b.dbufs), m.cdclk_mhz = max(a.cdclk_mhz, b.cdclk_mhz);
    m.ddiclk_mhz = max(a.ddiclk_mhz, b.ddiclk_mhz), m.scalers = max(a.scalers, b.scalers), m.plls = max(a.plls, b.plls);
    return m;
}

// rplu_calc_voltage_level(), the display 14 CDCLK voltage levels (intel_cdclk.c:1696-1708).
uint32_t voltage_level(uint32_t cdclk) {
    static constexpr uint32_t kMax[] = {312000, 480000, 556800, 652800};
    for (uint32_t i = 0; i < 4; ++i)
        if (cdclk <= kMax[i]) return i;
    return 3;
}

uint32_t squash_div(uint16_t w) { return __builtin_popcount(w ? w : 0xffffu); }

// cdclk_divider(): 2 * cd2x divider (intel_cdclk.c:1590-1596).
uint32_t cdclk_divider(uint32_t cdclk, uint32_t vco, uint16_t w) {
    const uint64_t den = uint64_t{cdclk} * 16;
    return static_cast<uint32_t>((uint64_t{vco} * squash_div(w) + den / 2) / den);
}

bool cd2x_sel(uint32_t div, uint32_t& sel) {
    switch (div) {
    case 2: sel = 0; return true;
    case 3: sel = 1; return true;
    case 4: sel = 2; return true;
    case 8: sel = 3; return true;
    default: return false;
    }
}

const tables::CdclkSquash* cdclk_entry(uint32_t ref, uint32_t cdclk) {
    for (const auto& e : tables::kMtlCdclkTable)
        if (e.refclk == ref && e.cdclk == cdclk) return &e;
    return nullptr;
}

// bxt_cdclk_ctl() for display 14: CD2X divider, CD2X pipe none, decimal frequency (intel_cdclk.c:2172-2212).
bool cdclk_ctl(uint32_t cdclk, uint32_t vco, uint16_t w, uint32_t& out) {
    uint32_t sel = 0;
    if (!cd2x_sel(cdclk_divider(cdclk, vco, w), sel)) return false;
    out = sel << kCd2xDivShift | kCd2xPipeNone | ((cdclk - 1000 + 250) / 500);
    return true;
}

// bxt_get_cdclk(): VCO from the PLL ratio, frequency from the divider and the squash waveform (intel_cdclk.c:1741-1847).
void cdclk_read(Device& d) {
    Display& ds = disp(d);
    const uint32_t pll = d.rd(kDePllEnable);
    ds.cdclk_vco = (pll & kDePllPllEnable) && (pll & kDePllLock) ? (pll & kDePllRatioMask) * ds.ref_khz : 0;
    ds.cdclk_waveform = 0;
    if (!ds.cdclk_vco) {
        ds.cdclk_khz = ds.ref_khz / 2;
        return;
    }
    static constexpr uint32_t kDiv[] = {2, 3, 4, 8};
    const uint32_t div = kDiv[(d.rd(kCdclkCtl) & kCd2xDivMask) >> kCd2xDivShift];
    const uint32_t sq = d.rd(kCdclkSquashCtl);
    if (sq & kSquashEnable) {
        const uint32_t size = get(sq, 27, 24) + 1;
        const uint16_t w = static_cast<uint16_t>((sq & 0xffff) >> (16 - size));
        ds.cdclk_waveform = static_cast<uint16_t>(sq & 0xffff);
        ds.cdclk_khz = (__builtin_popcount(w) * ds.cdclk_vco + size * div / 2) / (size * div);
    } else {
        ds.cdclk_khz = (ds.cdclk_vco + div / 2) / div;
    }
}

// bxt_sanitize_cdclk(): keep a table frequency at its VCO with the expected CDCLK_CTL, else reprogram from scratch.
void cdclk_sanitize(Device& d) {
    Display& ds = disp(d);
    cdclk_read(d);
    const tables::CdclkSquash* e = ds.cdclk_vco ? cdclk_entry(ds.ref_khz, ds.cdclk_khz) : nullptr;
    uint32_t want = 0;
    if (e && e->ratio * ds.ref_khz == ds.cdclk_vco && e->waveform == ds.cdclk_waveform &&
        cdclk_ctl(e->cdclk, ds.cdclk_vco, e->waveform, want)) {
        const uint32_t ctl = d.rd(kCdclkCtl) | kCd2xPipeNone; // the pipe field is ignored
        if ((ctl & ~kCdclkDecimalMask) == (want & ~kCdclkDecimalMask)) {
            if (ctl != want) d.wr(kCdclkCtl, want);
            return;
        }
    }
    ds.cdclk_khz = 0, ds.cdclk_vco = kVcoUnknown;
}

void squash_program(Device& d, uint16_t w) { d.wr(kCdclkSquashCtl, w ? kSquashEnable | kSquashWindow16 | w : 0); }

// _bxt_set_cdclk() with CDCLK crawl and squash (intel_cdclk.c:1873-1935, 2214-2243).
bool cdclk_program(Device& d, uint32_t cdclk, uint32_t vco, uint16_t w) {
    Display& ds = disp(d);
    uint32_t ctl = 0;
    if (!cdclk_ctl(cdclk, vco, w, ctl)) return d.fail("cdclk: bad divider");
    const uint32_t ratio = vco / ds.ref_khz;
    const bool known = ds.cdclk_vco && ds.cdclk_vco != kVcoUnknown;
    if (known && vco) {
        if (ds.cdclk_vco != vco) { // adlp_cdclk_pll_crawl()
            d.wr(kDePllEnable, ratio | kDePllPllEnable);
            d.wr(kDePllEnable, ratio | kDePllPllEnable | kDePllFreqReq);
            const bool ok = d.wait(kDePllEnable, kDePllLock | kDePllFreqReqAck, kDePllLock | kDePllFreqReqAck, 1000);
            d.wr(kDePllEnable, ratio | kDePllPllEnable);
            if (!ok) return d.fail("cdclk: PLL crawl not acknowledged");
        }
    } else {
        if (known) squash_program(d, 0); // wa_15010685871
        if (ds.cdclk_vco && ds.cdclk_vco != vco) {
            d.rmw(kDePllEnable, kDePllPllEnable, 0);
            if (!d.wait(kDePllEnable, kDePllLock, 0, 1000)) return d.fail("cdclk: PLL unlock timeout");
        }
        if (ds.cdclk_vco != vco) {
            d.wr(kDePllEnable, ratio);
            d.wr(kDePllEnable, ratio | kDePllPllEnable);
            if (!d.wait(kDePllEnable, kDePllLock, kDePllLock, 1000)) return d.fail("cdclk: PLL lock timeout");
        }
    }
    ds.cdclk_vco = vco;
    squash_program(d, w);
    d.wr(kCdclkCtl, ctl);
    (void)d.rd(kCdclkCtl);
    ds.cdclk_khz = cdclk, ds.cdclk_waveform = w;
    return true;
}

// gen9_dbuf_slices_update(): request each slice, settle 10 us, check the state (intel_display_power.c:1069-1133).
bool dbuf_slices(Device& d, uint32_t mask) {
    bool ok = true;
    for (uint32_t s = 0; s < kDbufSlices; ++s) {
        const bool on = mask >> s & 1;
        d.rmw(dbuf_ctl(s), kDbufPowerRequest, on ? kDbufPowerRequest : 0);
        (void)d.rd(dbuf_ctl(s));
        d.delay_us(10);
        if (((d.rd(dbuf_ctl(s)) & kDbufPowerState) != 0) != on) d.log("display: DBUF slice ", s, " power timeout"), ok = false;
    }
    disp(d).dbuf_slices = mask;
    return ok;
}

// xelpdp_get_dram_info() type codes to enum intel_dram_type (intel_dram.c:759-803).
bool dram_info(Device& d) {
    Display& ds = disp(d);
    const uint32_t v = d.rd(kMemSsInfoGlobal);
    switch (v & 0xf) {
    case 0: ds.dram_type = tables::kDramDdr4; break;
    case 1: ds.dram_type = tables::kDramDdr5; break;
    case 2: ds.dram_type = tables::kDramLpddr5; break;
    case 3: ds.dram_type = tables::kDramLpddr4; break;
    case 4: ds.dram_type = tables::kDramDdr3; break;
    case 5: ds.dram_type = tables::kDramLpddr3; break;
    default: ds.dram_type = 0; d.log("display: unknown DRAM type in MEM_SS_INFO_GLOBAL ", v); return false;
    }
    ds.dram_channels = static_cast<uint8_t>(get(v, 7, 4));
    ds.qgv_points = static_cast<uint8_t>(get(v, 11, 8));
    return true;
}

// tgl_bw_buddy_init(): page mask by DRAM type and channels, else the buddy logic off (intel_display_power.c:1612-1652).
void bw_buddy_init(Device& d) {
    const Display& ds = disp(d);
    uint32_t mask = 0;
    for (const auto& e : tables::kBuddyPageMasks)
        if (e.type == ds.dram_type && e.channels == ds.dram_channels) mask = e.page_mask;
    for (uint32_t a = 0; a < kAboxes; ++a) {
        if (mask) d.wr(bw_buddy_page_mask(a), mask);
        else d.wr(bw_buddy_ctl(a), kBwBuddyDisable);
    }
    if (!mask) d.log("display: unknown memory configuration, BW buddy disabled");
}

} // namespace

// intel_pmdemand_program_params(): before a change the larger of old and new, after it the new values
// (intel_pmdemand.c:517-628); one owner, so the current register fields are not merged in.
bool pmdemand_program(Device& d, const Pmdemand& next, bool pre) {
    Display& ds = disp(d);
    if (!pmd_idle(d)) return d.fail("display: previous PM demand request still pending");
    const Pmdemand p = pre ? pmd_max(ds.pmd, next) : next;
    uint32_t r0 = d.rd(kPmdemandReq0), r1 = d.rd(kPmdemandReq1);
    const uint32_t o0 = r0, o1 = r1;
    pmd_encode(p, r0, r1);
    if (r0 != o0) d.wr(kPmdemandReq0, r0);
    if (r1 != o1) d.wr(kPmdemandReq1, r1);
    if (!pre) ds.pmd = next;
    return (r0 == o0 && r1 == o1) || pmd_kick(d);
}

// intel_pmdemand_atomic_check() for the active pipes and the active port (intel_pmdemand.c:319-389).
Pmdemand pmdemand_for(Device& d, uint32_t pipes, uint32_t port_clock, bool dedicated_phy, uint32_t cdclk_khz,
                      uint32_t slices) {
    const Display& ds = disp(d);
    Pmdemand p;
    if (!cdclk_khz) cdclk_khz = ds.cdclk_khz;
    if (!slices) slices = ds.dbuf_slices;
    p.qclk_gv_bw = 0xffff; // no SAGV: all ones disable pcode SAGV (intel_bw.c:1103-1112)
    const uint32_t dbufs = __builtin_popcount(slices);
    p.dbufs = dbufs < 3 ? dbufs : 3;
    p.pipes = pipes < 3 ? pipes : 3;
    p.voltage = max(voltage_level(cdclk_khz), port_clock > 594000 ? 1 : 0); // icl_ddi_min_voltage_level()
    p.cdclk_mhz = (cdclk_khz + 999) / 1000;
    p.ddiclk_mhz = (port_clock + 999) / 1000;
    p.phys = dedicated_phy ? 1 : 0; // only non-TC PHYs count (intel_pmdemand_update_phys_mask)
    p.plls = p.phys + 1;            // the CDCLK PLL plus one per active PHY
    p.scalers = 7;
    return p;
}

// bxt_calc_cdclk(): the first table frequency at or above the minimum, 0 if none (intel_cdclk.c:1598-1612).
uint32_t cdclk_pick_14(const Device& d, uint32_t min_khz) {
    for (const auto& v : tables::kMtlCdclkTable)
        if (v.refclk == disp(d).ref_khz && v.cdclk >= min_khz) return v.cdclk;
    return 0;
}

// MBUS join of the single pipe A over all four DBUF slices: slices, MBUS_CTL, PIPE_MBUS_DBOX_CTL, then the minimum
// tracker state service (MDCLK/CDCLK ratio 2, doubled when joined); leaving it reverses the order and keeps S1
// (skl_watermark.c:3394-3695, adlp_allowed_dbufs).
void mbus_join_14(Device& d, bool join) {
    auto tracker = [&](uint32_t v) {
        for (uint32_t s = 0; s < kDbufSlices; ++s) d.rmw(dbuf_ctl(s), kDbufMinTrackerMask, v << 16);
    };
    if (join) {
        (void)dbuf_slices(d, 0xf);
        d.rmw(kMbusCtl, kMbusJoin | kMbusHashing1x4 | kMbusJoinPipeMask, kMbusJoin | kMbusHashing1x4 | kMbusJoinPipeNone);
        d.wr(kPipeMbusDboxCtlA, kMbusDbox14Joined);
        tracker(3);
        return;
    }
    tracker(1);
    d.rmw(kMbusCtl, kMbusJoin | kMbusHashing1x4 | kMbusJoinPipeMask, kMbusJoinPipeNone);
    (void)dbuf_slices(d, 1);
}

// bxt_set_cdclk() for display 14 (no pcode), with the crawl/squash midpoint (intel_cdclk.c:2090-2160, 2245-2330).
bool cdclk_set_14(Device& d, uint32_t min_khz) {
    Display& ds = disp(d);
    const tables::CdclkSquash* e = nullptr;
    for (const auto& v : tables::kMtlCdclkTable)
        if (v.refclk == ds.ref_khz && v.cdclk >= min_khz) {
            e = &v;
            break;
        }
    if (!e) return d.fail("cdclk: no frequency for the reference clock");
    const uint32_t vco = e->ratio * ds.ref_khz;
    if (ds.cdclk_khz == e->cdclk && ds.cdclk_vco == vco) return true;
    const uint16_t ow = ds.cdclk_waveform, nw = e->waveform;
    const uint32_t ovco = ds.cdclk_vco;
    if (ovco && ovco != kVcoUnknown && ovco != vco && ow != nw &&
        cdclk_divider(ds.cdclk_khz, ovco, ow) == cdclk_divider(e->cdclk, vco, nw)) {
        // squash first when going up, crawl first when going down
        const uint32_t div = cdclk_divider(e->cdclk, vco, nw);
        const bool up = squash_div(nw) > squash_div(ow);
        const uint32_t mvco = up ? ovco : vco;
        const uint16_t mw = up ? nw : ow;
        const uint32_t mid = (squash_div(mw) * mvco + 8 * div) / (16 * div);
        if (!cdclk_program(d, mid, mvco, mw)) return false;
    }
    if (!cdclk_program(d, e->cdclk, vco, nw)) return false;
    ds.voltage = voltage_level(e->cdclk);
    return true;
}

// xelpdp_aux_power_well_enable/disable(): the power status cannot be polled, wait 600 us (intel_display_power_well.c:1900-1950).
void aux_power_14(Device& d, const PortInfo& p, bool on) {
    d.rmw(p.aux, kAuxXelpdpPowerRequest, on ? kAuxXelpdpPowerRequest : 0);
    d.delay_us(on ? 600 : 10);
}

// mtl_read_wm_latency() and adjust_wm_latency(): six levels, 6 us read latency when level 0 reads 0
// (skl_watermark.c:3174-3313); SAGV block time from MTL_LATENCY_SAGV, 0 with one QGV point where SAGV is not controlled
// (skl_watermark.c:105-160, intel_bw.c:577-580).
void wm_read_latency_14(Device& d) {
    Display& ds = disp(d);
    ds.wm_levels = 6;
    ds.hw_sagv_wm = true;
    ds.ddb_blocks = 4096; // pipe A alone joins MBUS over S1..S4 (skl_watermark.c:1044-1050)
    uint32_t* wm = ds.mem_latency_us;
    for (uint32_t l = 0; l < 8; ++l) wm[l] = 0;
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t v = d.rd(kMtlLatency[i]);
        wm[2 * i] = get(v, 12, 0), wm[2 * i + 1] = get(v, 28, 16);
    }
    uint32_t l = 1;
    while (l < 6 && wm[l]) ++l;
    for (uint32_t k = l + 1; k < 6; ++k) wm[k] = 0;
    for (l = 1; l < 6 && wm[l]; ++l)
        if (wm[l] < wm[l - 1]) wm[l] = wm[l - 1];
    if (!wm[0]) {
        wm[0] += 6;
        for (l = 1; l < 6 && wm[l]; ++l) wm[l] += 6;
    }
    ds.sagv_block_us = ds.qgv_points > 1 ? get(d.rd(kMtlLatencySagv), 12, 0) : 0;
    d.log("display: WM latency us L0 ", wm[0], " L1 ", wm[1]);
}

// icl_display_core_init() for display version 14 with the POWER_DOMAIN_INIT wells (intel_display_power.c:1654-1733,
// intel_display_power_map.c:1436-1531); DC states stay off without DMC.
bool display_core_init_14(Device& d) {
    Display& ds = disp(d);
    if (d.disp_ip / 100 != 14) return d.fail("display: no display version 14 engine in GMD_ID");
    if (d.rd(kDfsm) & kDfsmPipeADisable) return d.fail("display: pipe A fused off");

    dc_states_off(d);
    d.rmw(kSouthDspclkGateD, 0, kPchDpmgunitGateDis); // Wa_14011294188
    d.rmw(kNdeRstwrnOpt, 0, kResetPchHandshake | kResetPicaHandshake);
    if (!power_well_enable(d, kPwrWellCtlMain, 0, 1)) return d.fail("display: PW1 enable failed");
    d.rmw(kDcStateEn, kHoldPhyLatches, 0);

    switch ((d.rd(kDssm) & kDssmRefMask) >> kDssmRefShift) {
    case 1: ds.ref_khz = 19200; break;
    case 2: ds.ref_khz = 38400; break;
    default: ds.ref_khz = 24000; break;
    }
    cdclk_sanitize(d);
    if ((!ds.cdclk_khz || !ds.cdclk_vco) && !cdclk_set_14(d, 0)) return false;
    ds.voltage = voltage_level(ds.cdclk_khz);

    (void)dram_info(d);
    if (d.disp_ip == 1400 && d.disp_step < 8) d.rmw(kChickenDcpr3, 0, kDmdRspTimeoutDisable); // Wa_14016740474
    if (!pmd_idle(d)) return d.fail("display: PM demand busy at init");
    ds.pmd = pmd_decode(d.rd(kPmdemandReq0), d.rd(kPmdemandReq1));

    // gen9_dbuf_enable(): S1 plus what the firmware powered, announced to the Punit first (intel_pmdemand_program_dbuf)
    uint32_t slices = 1;
    for (uint32_t s = 0; s < kDbufSlices; ++s)
        if (d.rd(dbuf_ctl(s)) & kDbufPowerState) slices |= 1u << s;
    const uint32_t dbufs = __builtin_popcount(slices) < 3 ? __builtin_popcount(slices) : 3;
    d.rmw(kPmdemandReq0, 3u << 4, dbufs << 4);
    if (!pmd_kick(d)) return d.fail("display: PM demand for DBUF failed");
    ds.pmd.dbufs = dbufs;
    (void)dbuf_slices(d, slices);
    bw_buddy_init(d);

    if (!power_well_enable(d, kPwrWellCtlMain, 1, 2)) return d.fail("display: PW2 enable failed");
    for (uint32_t pipe = 0; pipe < kPipes; ++pipe) {
        const uint32_t idx = kPwIdxPipeA + pipe;
        if (!power_well_enable(d, kPwrWellCtlMain, idx, idx + 1)) return d.fail("display: pipe power well enable failed");
        d.rmw(kClkgateDisDssdsc, dss_pipe_gating_dis(pipe), 0); // Wa_22021048059
    }
    // hsw_power_well_sync_hw(): move BIOS requests into the driver register (intel_display_power_well.c:982-998)
    if (const uint32_t bios = d.rd(kPwrWellCtlMainBios)) {
        d.rmw(kPwrWellCtlMain, 0, bios & 0xaaaaaaaa);
        d.wr(kPwrWellCtlMainBios, bios & ~0xaaaaaaaau);
    }
    d.wr(kCpuVgaCntrl, kVgaDispDisable);
    (void)d.rd(kCpuVgaCntrl);
    ds.core_ok = true;
    d.log("display: core up, ref kHz ", ds.ref_khz, " cdclk kHz ", ds.cdclk_khz);
    d.log("display: DBUF slices ", slices);
    return true;
}

} // namespace fb::xe
