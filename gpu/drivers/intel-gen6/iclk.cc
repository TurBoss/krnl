// Intel Lynx Point display clocks: the sideband to iCLK and the FDI mPHY, CLKOUT_DP for FDI, the VGA pixel clock
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// HSW PRM vol. 11a "Side Band Interface" and "Display iCLK Programming"; SBI registers vol. 2c p.792-796.

#include "drivers/intel-common/ddi.h"
#include "gen6.h"
#include "regs.h"

namespace fb::gen6 {

namespace {

constexpr uint32_t kSbiUs = 100;

// SBI_ADDR offsets: target ID in 15:8, register start in 7:0
constexpr uint16_t kSscCtl1 = 0x020c, kSscDivIntPhase5 = 0x0600, kSscAuxDiv5 = 0x0610, kSscCtl5 = 0x060c;
constexpr uint16_t kGen0LptH = 0x2a00, kGen0LptLp = 0x1f00;
constexpr uint32_t kSscDisable = 1u << 0, kSscPatHalt = 1u << 3, kSscPropagate = 1u << 0, kFinalDiv2 = 1u << 4;
constexpr uint32_t kGen0Enable = 1u << 0;

// FDI mPHY register programming (vol. 11a "FDI mPHY Register Programming"): offset, field, value
struct MphyField {
    uint16_t off;
    uint32_t mask, val;
};
constexpr MphyField kMphy[] = {
    {0x8008, 0xffu << 24, 0x12u << 24},
    {0x2008, 1u << 11, 1u << 11}, {0x2108, 1u << 11, 1u << 11},
    {0x206c, 1u << 24 | 1u << 21 | 1u << 18, 1u << 24 | 1u << 21 | 1u << 18},
    {0x216c, 1u << 24 | 1u << 21 | 1u << 18, 1u << 24 | 1u << 21 | 1u << 18},
    {0x2080, 7u << 13, 5u << 13}, {0x2180, 7u << 13, 5u << 13},
    {0x208c, 0xffu, 0x1cu}, {0x218c, 0xffu, 0x1cu},
    {0x2098, 0xffu << 16, 0x1cu << 16}, {0x2198, 0xffu << 16, 0x1cu << 16},
    {0x20c4, 1u << 27, 1u << 27}, {0x21c4, 1u << 27, 1u << 27},
    {0x20ec, 0xfu << 28, 4u << 28}, {0x21ec, 0xfu << 28, 4u << 28},
};

bool sbi_xfer(Device& d, uint16_t addr, uint32_t op, uint32_t& v) {
    if (!d.wait(reg::kSbiCtl, reg::kSbiBusy, 0, kSbiUs)) return d.fail("display: sideband busy");
    d.wr(reg::kSbiAddr, uint32_t{addr} << 16);
    if (op == reg::kSbiIoWr || op == reg::kSbiCrWr) d.wr(reg::kSbiData, v);
    const uint32_t dest = op == reg::kSbiIoRd || op == reg::kSbiIoWr ? reg::kSbiMphy : 0;
    d.wr(reg::kSbiCtl, dest | op | reg::kSbiBusy);
    if (!d.wait(reg::kSbiCtl, reg::kSbiBusy, 0, kSbiUs)) return d.fail("display: sideband timed out");
    if (d.rd(reg::kSbiCtl) & reg::kSbiStatusMask) return d.fail("display: sideband transaction failed");
    if (op == reg::kSbiIoRd || op == reg::kSbiCrRd) v = d.rd(reg::kSbiData);
    return true;
}

bool sbi_rmw(Device& d, uint16_t addr, uint32_t clr, uint32_t set, bool mphy = false) {
    uint32_t v = 0;
    if (!sbi_xfer(d, addr, mphy ? reg::kSbiIoRd : reg::kSbiCrRd, v)) return false;
    v = (v & ~clr) | set;
    return sbi_xfer(d, addr, mphy ? reg::kSbiIoWr : reg::kSbiCrWr, v);
}

uint16_t gen0(const Device& d) { return d.disp.pch == Pch::kLptLp ? kGen0LptLp : kGen0LptH; }

} // namespace

// "Frequency Calculation": 172.8 GHz virtual root over a divisor of 64 PI steps each, 20 MHz a corner case
bool vga_divs(uint32_t khz, VgaDivs& o) {
    constexpr uint64_t kRootKhz = 172800000;
    if (khz == 20000) return o = {0x41, 0x20, true}, true;
    if (khz < 20000 || khz > 180000) return false;
    const auto div = static_cast<uint32_t>((kRootKhz + khz / 2) / khz);
    if (div / 64 - 2 > 0x7f) return false;
    o = {static_cast<uint8_t>(div / 64 - 2), static_cast<uint8_t>(div % 64), false};
    return true;
}

// "Sequence to enable CLKOUT_DP for FDI usage and configure PCH FDI I/O", off: "Sequence to disable CLKOUT_DP"
bool clkout_dp_fdi(Device& d, bool on) {
    if (!on) {
        if (!sbi_rmw(d, gen0(d), kGen0Enable, 0) || !sbi_rmw(d, kSscCtl1, 0, kSscPatHalt)) return false;
        d.delay_us(32); // the spread pattern returns to neutral
        return sbi_rmw(d, kSscCtl1, 0, kSscDisable);
    }
    if (!sbi_rmw(d, kSscCtl1, kSscDisable, kSscPatHalt)) return false;
    d.delay_us(24);
    if (!sbi_rmw(d, kSscCtl1, kSscPatHalt, 0)) return false;
    d.rmw(reg::kSouthChicken2, 0, reg::kMphyReset);
    if (!d.wait(reg::kSouthChicken2, reg::kMphyResetDone, reg::kMphyResetDone, 100)) return d.fail("display: FDI mPHY reset not asserted");
    d.rmw(reg::kSouthChicken2, reg::kMphyReset, 0);
    if (!d.wait(reg::kSouthChicken2, reg::kMphyResetDone, 0, 100)) return d.fail("display: FDI mPHY reset not released");
    for (const MphyField& f : kMphy)
        if (!sbi_rmw(d, f.off, f.mask, f.val, true)) return false;
    return sbi_rmw(d, gen0(d), 0, kGen0Enable);
}

// "Sequence to enable VGA pixel clock", khz 0: "Sequence to disable VGA pixel clock"; gated until it has warmed up
bool vga_clock(Device& d, uint32_t khz) {
    d.wr(reg::kPixclkGate, 0);
    if (!khz) return sbi_rmw(d, kSscCtl5, 0, kSscDisable);
    VgaDivs v;
    if (!vga_divs(khz, v)) return d.fail("display: VGA pixel clock out of range");
    if (!sbi_rmw(d, kSscDivIntPhase5, 0x7fu << 8 | 0x7fu << 1, uint32_t{v.phaseinc} << 8 | uint32_t{v.divsel} << 1 | kSscPropagate) ||
        !sbi_rmw(d, kSscAuxDiv5, kFinalDiv2, v.div2 ? kFinalDiv2 : 0) || !sbi_rmw(d, kSscCtl5, kSscDisable, 0))
        return false;
    d.delay_us(24);
    d.wr(reg::kPixclkGate, 1);
    return true;
}

// Whether an enabled SPLL or WRPLL runs on the PCH SSC reference (SPLL_CTL / WRPLL_CTL 29:28 = 01b)
bool pch_ssc_used(const Device& d) {
    const auto ssc = [&](uint32_t r) { const uint32_t v = d.rd(r); return v >> 31 && (v >> 28 & 3) == 1; };
    return ssc(intel::ddi::kSpllCtl) || ssc(intel::ddi::kWrpllCtl[0]) || ssc(intel::ddi::kWrpllCtl[1]);
}

} // namespace fb::gen6
