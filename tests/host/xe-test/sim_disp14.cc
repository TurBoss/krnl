// Meteor Lake display 14 part of the intel-xe simulator: CDCLK PLL crawl and squash, PM demand, DBUF slices, pipe
// power gates, memory subsystem info and latencies, AUX power on the XELPDP AUX channels, CX0 PHYs (message bus,
// C10 registers, C20 SRAM contexts, lane reset, power states, PLL request and acks)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "sim.h"

namespace sim {

namespace {

constexpr uint32_t kDePll = 0x46070, kSquash = 0x46008, kPmd0 = 0x45230, kPmd1 = 0x45234;

constexpr uint32_t kMbusCtl = 0x4438c, kDbox = 0x7003c, kDbufCtl[] = {0x45008, 0x44fe8, 0x44300, 0x44304};
constexpr uint32_t ddi_buf(uint32_t port) { return 0x64000 + port * 0x100; }
constexpr uint32_t port_reg(uint32_t port, uint32_t a, uint32_t u) { return port < 3 ? a + port * 0x100 : u + (port - 3) * 0x200; }

// DDI_BUF_CTL port index of the display 14 ports A, B, TC1..TC4, or -1
int ddi_port(uint32_t reg) {
    for (uint32_t p : {0u, 1u, 3u, 4u, 5u, 6u})
        if (reg == ddi_buf(p)) return static_cast<int>(p);
    return -1;
}

// AUX_CH_CTL of the XELPDP AUX channels: A, B on the DDI range, USBC1..4 at 0x16f210 + 0x200 * n
int aux_port(uint32_t reg) {
    if (reg == 0x64010 || reg == 0x64110) return static_cast<int>((reg - 0x64010) / 0x100);
    if (reg >= 0x16f210 && reg <= 0x16f810 && !((reg - 0x16f210) % 0x200)) return 3 + static_cast<int>((reg - 0x16f210) / 0x200);
    return -1;
}

// CX0 port register kinds; ports A, B at 0x100 stride, TC1..TC4 at 0x200 stride
enum Cx0Kind { kBuf1, kBuf2, kBuf3, kM2p0, kM2p1, kP2m0, kP2m1, kTimer0, kTimer1, kClock, kValFreq, kNone };

Cx0Kind cx0_kind(uint32_t reg, uint32_t& port) {
    static constexpr uint32_t kA[] = {0x64004, 0x64008, 0x6400c, 0x64040, 0x64044, 0x64048, 0x6404c, 0x640d8, 0x640dc, 0x640e0};
    static constexpr uint32_t kU[] = {0x16f200, 0x16f204, 0x16f208, 0x16f240, 0x16f244, 0x16f248, 0x16f24c, 0x16f258, 0x16f25c, 0x16f260};
    for (uint32_t p : {0u, 1u, 3u, 4u, 5u, 6u}) {
        if (reg == 0x64030 + p * 0x100) return port = p, kValFreq;
        for (uint32_t k = 0; k < kValFreq; ++k)
            if (reg == (p < 3 ? kA[k] + p * 0x100 : kU[k] + (p - 3) * 0x200)) return port = p, static_cast<Cx0Kind>(k);
    }
    return kNone;
}

} // namespace

void Sim::cx0_msgbus(uint32_t port, uint32_t lane, uint32_t v) {
    auto& ph = d14.phy[port];
    auto& ln = ph.lane[lane];
    const uint32_t cmd = v >> 27 & 0xf, addr = v & 0xfff;
    const uint8_t data = static_cast<uint8_t>(v >> 16);
    ++ph.transactions;
    const uint32_t timer = (port < 3 ? 0x640d8 + port * 0x100 : 0x16f258 + (port - 3) * 0x200) + lane * 4;
    if ((stored(timer) & 0xffffff) != 0xa000) err("CX0 message bus without the 0xa000 timer");
    if (ln.status & 1u << 31) err("CX0 transaction with an uncleared response");
    const uint32_t ctl2 = stored(port < 3 ? 0x64008 + port * 0x100 : 0x16f204 + (port - 3) * 0x200);
    if (ctl2 & (1u << (31 - lane))) err("CX0 transaction during lane pipe reset");
    if (!tc_owned(port)) err("CX0 transaction on a Type-C PHY the display does not own");
    if (port >= 3 && lane && sinks[port].tc == Sink::kTcDpAlt && sinks[port].pin == 4)
        err("CX0 transaction on PHY lane 1, owned by USB with pin assignment D");
    if (cmd == 3) { // read
        ln.status = 1u << 31 | 4u << 27 | uint32_t{ln.reg[addr]} << 16;
        return;
    }
    if (cmd != 1 && cmd != 2) return err("CX0 unknown message bus command");
    const bool c10 = port < 3;
    if (c10 && ((addr >= 0xc00 && addr < 0xc14) || addr == 0xc20 || addr == 0xc30 || addr == 0xc23 || addr == 0xc31) &&
        !(ln.reg[0xc70] & 4))
        err("C10 register write without message bus access (C10_VDR_CTRL_MSGBUS_ACCESS)");
    if (c10 && addr >= 0xc00 && addr < 0xc14 && lane) err("C10 PLL register written on lane 1");
    ln.reg[addr] = data;
    if (c10 && addr == 0xc70 && (data & 1)) { // update cfg
        ln.reg[addr] = data & ~1u;
        if (data & 2) ph.programmed = true, ++ph.c10_commits;
    }
    if (!c10 && addr == 0xc04 && lane == 0) { // C20 SRAM write on the data low byte
        const uint32_t a = uint32_t{ln.reg[0xc03]} << 8 | ln.reg[0xc02];
        ph.sram[a] = static_cast<uint16_t>(ln.reg[0xc05] << 8 | data);
    }
    if (!c10 && addr == 0xc06 && lane == 0) { // C20 SRAM read address latched on the low byte
        const uint16_t w = ph.sram[uint32_t{ln.reg[0xc07]} << 8 | data];
        ln.reg[0xc09] = static_cast<uint8_t>(w >> 8), ln.reg[0xc08] = static_cast<uint8_t>(w);
    }
    if (!c10 && addr == 0xd00 && lane == 0 && ((data ^ ph.lane[0].reg[0xd0f]) & 1)) {
        ph.lane[0].reg[0xd0f] = data & 1; // last context toggle seen
        ph.programmed = true, ++ph.c20_toggles;
    }
    ln.status = cmd == 2 ? 1u << 31 | 5u << 27 : ln.status;
}

bool Sim::cx0_rd(uint32_t reg, uint32_t& v) {
    uint32_t port = 0;
    const Cx0Kind k = cx0_kind(reg, port);
    if (k == kNone) return false;
    auto& ph = d14.phy[port];
    switch (k) {
    case kBuf1: { // D2D state follows its enable; the PHY leaves idle with the DDI buffer on a running PLL
        const uint32_t c = stored(reg);
        v = c & ~(1u << 24 | 1u << 28 | 1u << 7);
        if (d14.soc_phy_ready) v |= 1u << 24;
        if (c & 1u << 29) v |= 1u << 28;
        v &= ~(1u << 4);
        if (port >= 3 && (c & 1u << 5)) v |= 1u << 4; // TCSS power state follows the request
        if (!(stored(ddi_buf(port)) & 1u << 31) || !cx0_pll_acked(port)) v |= 1u << 7;
        return true;
    }
    case kBuf2: v = (stored(reg) & ~(3u << 28)) | (stored(reg) >> 2 & 3u << 28); return true; // status follows reset
    case kM2p0:
    case kM2p1: v = stored(reg) & ~(1u << 31 | 1u << 15); return true; // transactions complete at once
    case kP2m0:
    case kP2m1: v = ph.lane[k - kP2m0].status; return true;
    case kClock: { // refclk acks follow requests; the PLL acks once the PHY is programmed and the clock selected
        const uint32_t c = stored(reg);
        v = c & ~(1u << 30 | 1u << 28 | 1u << 26 | 1u << 24);
        for (uint32_t l = 0; l < 2; ++l) {
            if (c & 1u << (29 - 4 * l)) v |= 1u << (28 - 4 * l);
            if ((c & 1u << (31 - 4 * l)) && ph.programmed && (c & 0xf000)) v |= 1u << (30 - 4 * l);
        }
        return true;
    }
    default: v = stored(reg); return true;
    }
}

bool Sim::cx0_wr(uint32_t reg, uint32_t v) {
    uint32_t port = 0;
    const Cx0Kind k = cx0_kind(reg, port);
    if (k == kNone) return false;
    auto& ph = d14.phy[port];
    switch (k) {
    case kBuf1:
        if (!(v & 1u << 29) && (stored(reg) & 1u << 29) && (stored(ddi_buf(port)) & 1u << 31))
            err("D2D link disabled with the DDI buffer on");
        if (port < 3 && (v & 3u << 5)) err("TCSS power or PHY ownership on a dedicated PHY");
        if (port >= 3 && (v & 1u << 6) && !(stored(reg) & 1u << 6) && !(rd(reg) & 1u << 4))
            err("Type-C PHY ownership taken without TCSS power");
        if (port >= 3 && !(v & 1u << 6) && (stored(reg) & 1u << 6) && (cx0_pll_acked(port) || (stored(ddi_buf(port)) & 1u << 31)))
            err("Type-C PHY released with the PLL or the DDI buffer on");
        break;
    case kBuf2:
        if ((v & 3u << 30) && !(stored(reg) & 3u << 30)) ph.programmed = false; // lane reset
        if (v & 3u << 24) { // powerdown update: the lanes take the new states
            for (uint32_t l = 0; l < 2; ++l)
                if (v & 1u << (25 - l)) ph.lane[l].pd = v >> (20 - 4 * l) & 0xf;
            ph.pd_log.push_back(ph.lane[0].pd);
            v &= ~(3u << 24);
        }
        break;
    case kM2p0:
    case kM2p1:
        if (v & 1u << 15) ph.lane[k - kM2p0].status = 0;
        else if (v & 1u << 31) cx0_msgbus(port, k - kM2p0, v);
        v &= ~(1u << 31 | 1u << 15);
        break;
    case kP2m0:
    case kP2m1: ph.lane[k - kP2m0].status &= ~(v & (1u << 31 | 1u << 15)); return true;
    case kClock:
        for (uint32_t l = 0; l < 2; ++l)
            if ((v & 1u << (31 - 4 * l)) && !(stored(reg) & 1u << (31 - 4 * l)) && ph.lane[l].pd != 2)
                err("CX0 PLL request outside the P2 ready state");
        if (!(v & (1u << 31 | 1u << 27)) && (stored(ddi_buf(port)) & 1u << 31)) err("CX0 PLL disabled with the DDI buffer on");
        break;
    default: break;
    }
    regs[reg] = v;
    return true;
}

// A Type-C PHY belongs to the display with TCSS power on and the ownership bit set
bool Sim::tc_owned(uint32_t port) {
    const uint32_t b1 = stored(port_reg(port, 0x64004, 0x16f200));
    return port < 3 || ((b1 & 1u << 6) && (b1 & 1u << 5));
}

bool Sim::cx0_pll_acked(uint32_t port) {
    uint32_t c = 0;
    (void)cx0_rd(port_reg(port, 0x640e0, 0x16f260), c);
    return c & (1u << 30 | 1u << 26);
}

// DP transport, DDI buffer, PORT_BUF_CTL1 (10 bit data), the PLL at the link rate (DDI_CLK_VALFREQ) and TRANS_CLK_SEL
bool Sim::dp_source_ok_14(uint32_t port, uint32_t lanes, uint32_t rate, uint32_t pattern, std::string& why) {
    const uint32_t tp = stored(0x60540);
    if (!(tp & 1u << 31)) return why = "DP_TP_CTL disabled", false;
    if ((tp >> 8 & 7) != pattern) return why = "DP_TP_CTL pattern mismatch", false;
    const uint32_t width = (lanes == 3 ? 4 : lanes - 1) << 1, buf = stored(ddi_buf(port));
    if (!(buf & 1u << 31) || (buf & 0xe) != width) return why = "DDI_BUF_CTL not enabled with the lane count", false;
    uint32_t b1 = 0;
    (void)cx0_rd(port_reg(port, 0x64004, 0x16f200), b1);
    if (b1 & 1u << 7) return why = "PORT_BUF_CTL1 PHY idle", false;
    if ((b1 & 0xe) != width || (b1 & 3u << 18)) return why = "PORT_BUF_CTL1 width or data width", false;
    if (!d14.phy[port].programmed || !cx0_pll_acked(port)) return why = "CX0 PLL not running", false;
    if (stored(0x64030 + port * 0x100) != rate) return why = "DDI_CLK_VALFREQ does not match the link rate", false;
    if (stored(0x46140) >> 28 != (port < 3 ? port + 1 : port + 3)) return why = "TRANS_CLK_SEL does not select the PHY", false;
    return true;
}

// Pipe A start on display 14: joined MBUS over all slices, context latency instead of VBLANK_START, the CHICKEN_TRANS
// jitter workaround and PIPE_CHICKEN underrun recovery off
void Sim::pipe14_enable_check() {
    if (!(stored(kMbusCtl) & 1u << 31) || (stored(kMbusCtl) >> 26 & 7) != 7 || !(stored(kMbusCtl) & 1u << 30))
        err("pipe A enabled without the MBUS join (1x4 hashing, no join pipe)");
    if (stored(kDbox) != 0x0103ca4c) err("PIPE_MBUS_DBOX_CTL does not match the joined MBUS");
    for (uint32_t r : kDbufCtl) {
        if (!(rd(r) & 1u << 30)) err("pipe A enabled with a DBUF slice off");
        if ((stored(r) >> 16 & 7) != 3) err("DBUF minimum tracker state service not 3 with the joined MBUS");
    }
    if (!regs.count(0x6007c)) err("TRANS_SET_CONTEXT_LATENCY not written");
    if (stored(0x60010) & 0x1fff) err("TRANS_VBLANK start set on display 14");
    if ((stored(0x604e0) & (1u << 15 | 1u << 4)) != 1u << 15) err("CHICKEN_TRANS FEC BS jitter workaround missing");
    if (!(stored(0x70038) & 1u << 30)) err("PIPE_CHICKEN underrun recovery not disabled");
    if (!(stored(0x60400) & 1u << 31)) err("pipe A enabled before TRANS_DDI_FUNC_CTL");
    if (d14.pmd_reqs.empty() || !(d14.pmd_reqs.back().first >> 6 & 3)) err("pipe A enabled without a PM demand for it");
}

bool Sim::disp14_rd(uint32_t reg, uint32_t& v) {
    if (cx0_rd(reg, v)) return true;
    switch (reg) {
    case kDePll: // lock follows enable, the frequency change ack follows its request
        v = stored(reg) & ~(1u << 30 | 1u << 22);
        if (v & 1u << 31) v |= 1u << 30;
        if (v & 1u << 23) v |= 1u << 22;
        return true;
    case kPmd1: v = stored(reg) & ~(1u << 31); return true; // the Punit answers at once
    case 0x46440: v = 0; return true;                         // DCPR_STATUS_1: nothing in flight
    case 0x44300:
    case 0x44304: // DBUF_CTL S2/S3 state follows request
        v = stored(reg) & ~(1u << 30);
        if (v & 1u << 31) v |= 1u << 30;
        return true;
    case 0x42000: { // FUSE_STATUS: PG0, PG1..PG2 and the pipe gates 6..9 follow the PWR_WELL_CTL2 states
        const uint32_t pw = rd(0x45404);
        v = 1u << 27;
        for (uint32_t idx = 0; idx < 9; ++idx)
            if (pw & 1u << (idx * 2)) v |= 1u << (27 - (idx + 1));
        return true;
    }
    case 0x45700: v = d14.mem_ss_info; return true;
    case 0xc4000: // SDE_ISR: DDI A/B and the legacy Type-C pins
        v = 0;
        for (uint32_t p : {0u, 1u})
            if (sinks[p].kind != Sink::kNone) v |= 1u << (16 + p);
        for (uint32_t t = 0; t < 4; ++t)
            if (sinks[3 + t].kind != Sink::kNone && sinks[3 + t].tc == Sink::kTcLegacy) v |= 1u << (24 + t);
        return true;
    case 0x16fe50: // PICAINTERRUPT_ISR: DP-alt and TBT live status from the IOM
        v = 0;
        for (uint32_t t = 0; t < 4; ++t) {
            if (sinks[3 + t].kind == Sink::kNone) continue;
            if (sinks[3 + t].tc == Sink::kTcDpAlt) v |= 1u << (16 + t);
            if (sinks[3 + t].tc == Sink::kTcTbt) v |= 1u << t;
        }
        return true;
    case 0x161500:
    case 0x161504:
    case 0x161508:
    case 0x16150c: v = 1u << 2; return true; // TCSS_DDI_STATUS ready
    case 0x163880:
    case 0x16e880: { // PORT_TX_DFLEXPA1: pin assignments of the DP-alt sinks, two ports per FIA
        const uint32_t t0 = reg == 0x163880 ? 0 : 2;
        v = 0;
        for (uint32_t i = 0; i < 2; ++i)
            if (sinks[3 + t0 + i].kind != Sink::kNone && sinks[3 + t0 + i].tc == Sink::kTcDpAlt) v |= uint32_t{sinks[3 + t0 + i].pin} << (4 * i);
        return true;
    }
    case 0x45780:
    case 0x45784:
    case 0x45788:
    case 0x4578c: v = d14.latency[(reg - 0x45780) / 4]; return true;
    default: break;
    }
    const int p = aux_port(reg);
    if (p >= 0) { // power status follows the power request
        v = stored(reg) & ~(1u << 18);
        if (v & 1u << 19) v |= 1u << 18;
        return true;
    }
    return false;
}

bool Sim::disp14_wr(uint32_t reg, uint32_t v) {
    if (cx0_wr(reg, v)) return true;
    switch (reg) {
    case 0x45404:
    case 0x45400:
    case 0x45444:
    case 0x45454:
        if (reg != 0x45404 && reg != 0x45400) err("DG1 AUX/DDI power well register on display 14");
        break;
    case 0x420c0: err("DG1 CHICKEN_TRANS written on display 14"); break;
    case 0x700a0: err("CUR_FBC_CTL written on display 14"); break;
    case 0x70008:
        if ((v & 1u << 31) && !(stored(reg) & 1u << 31)) pipe14_enable_check();
        break;
    case 0x70180:
        if ((v >> 10 & 7) == 4) err("Y tiled plane on display 14");
        break;
    case 0x7027c:
    case 0x7017c:
        if ((v >> 16 & 0x1fff) >= (stored(kMbusCtl) & 1u << 31 ? 4096u : 2048u)) err("DDB allocation beyond the pipe's DBUF");
        break;
    case kDePll: {
        const uint32_t old = stored(reg);
        const bool was = old & 1u << 31, now = v & 1u << 31;
        if (was != now && (stored(kSquash) & 1u << 31) && was) err("CDCLK PLL disabled with the squasher on (wa_15010685871)");
        if ((v & 1u << 23) && !(old & 1u << 23)) {
            if (!was || !now) err("CDCLK crawl without a running PLL");
            ++d14.crawls;
        }
        if (now && !was) ++d14.relocks;
        break;
    }
    case kPmd1:
        if (v & 1u << 31) {
            if (stored(kPmd1) & 1u << 31) err("PM demand request while one is pending");
            d14.pmd_reqs.emplace_back(stored(kPmd0), v & ~(1u << 31));
            regs[reg] = v & ~(1u << 31);
            return true;
        }
        break;
    case 0x46000: { // CDCLK_CTL must match the PLL and the squash waveform
        const uint32_t pll = stored(kDePll), sq = stored(kSquash);
        if (!(pll & 1u << 31)) err("CDCLK_CTL written with the CDCLK PLL off");
        static constexpr uint32_t kDiv[] = {2, 3, 4, 8};
        const uint32_t vco = (pll & 0xff) * 38400, div = kDiv[v >> 22 & 3];
        const uint32_t ones = sq & 1u << 31 ? static_cast<uint32_t>(__builtin_popcount(sq & 0xffff)) : 16;
        const uint32_t cdclk = (vco * ones + 8 * div) / (16 * div);
        if ((v & 0x7ff) != (cdclk - 1000 + 250) / 500) err("CDCLK_CTL decimal does not match PLL and squash");
        break;
    }
    default: break;
    }
    const int dp = ddi_port(reg);
    if (dp >= 0 && (v & 1u << 31) && !(stored(reg) & 1u << 31)) { // DDI buffer enable after D2D, width and PLL
        uint32_t b1 = 0;
        const uint32_t port = static_cast<uint32_t>(dp);
        (void)cx0_rd(port_reg(port, 0x64004, 0x16f200), b1);
        if (!(b1 & 1u << 28)) err("DDI buffer enabled without the D2D link");
        if (!tc_owned(port)) err("DDI buffer enabled on a Type-C PHY the display does not own");
        if ((b1 & 0xe) != (v & 0xe)) err("DDI_BUF_CTL width does not match PORT_BUF_CTL1");
        if (!cx0_pll_acked(port)) err("DDI buffer enabled without a running CX0 PLL");
    }
    const int p = aux_port(reg);
    if (p >= 0 && (v & 1u << 31)) {
        if (!(v & 1u << 19)) err("AUX transfer without the AUX power request");
        regs[reg] = v & ~(1u << 31); // keep the power request
        aux_xfer(static_cast<uint32_t>(p), v);
        regs[reg] |= v & 1u << 19;
        return true;
    }
    if (p >= 0) { // status bits write one to clear, the power request is plain
        regs[reg] = (stored(reg) & ~(v & (1u << 30 | 1u << 28 | 1u << 25)) & ~(1u << 19)) | (v & 1u << 19);
        return true;
    }
    return false;
}

} // namespace sim
