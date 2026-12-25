// CI20 NAND flash on chip select 1 of the NEMC, with the BCH engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "abi/ingenic_nand.h"
#include "nemc.h"

namespace ci20 {

// Data at 0, commands at 4 MiB, addresses at 8 MiB: jz4780.dtsi:489-500 and ingenic_nand_drv.c:473-477
constexpr uint32_t kNemcCs1 = 0x1B000000u, kNandWindow = 0x00801000u, kNemcSize = 0x1000u;
constexpr uint32_t kBchBase = 0x134D0000u, kBchSize = 0x1000u; // jz4780.dtsi:572-579

// Data, FRD and FWE, CS1; CLE and ALE are the address pins 0 and 1: pinctrl-ingenic.c, U-Boot board/imgtec/ci20/ci20.c. The
// data and address pins are those of the DM9000, which has strobes of its own, RD and WE: neither takes the other's cycles.
constexpr uint32_t kNandPinsA = 0xFFu | (3u << 18) | (1u << 21), kNandPinsB = 3u;
// U-Boot drivers/mtd/nand/jz4780_nand.c (ready is high) and board/imgtec/ci20/ci20.c (WP#); ci20.dts does not name them
constexpr uint32_t kNandReadyPin = 20u, kNandProtectPin = 22u; // ports A, F
constexpr NemcTiming kNandTiming{10u, 5u, 10u, 15u, 100u};     // ci20.dts:420-424

// NFCSR for chip select 1, drivers/memory/jz4780-nemc.c:42-44
constexpr uint32_t kNemcNfcsr = 0x50u, kNfcsrNand = 1u << 0, kNfcsrSelect = 1u << 1, kNfcsrToggle = 1u << 16;

// drivers/clk/ingenic/jz4780-cgu.c:530-537; the rate of jz4780_bch.c:57
constexpr uint32_t kCguBchCdr = 0xACu, kBchCdrDivMask = 0xFu, kBchMaxHz = 200'000'000u, kClkgr0Bch = 1u << 1;
constexpr uint32_t kBchCdrCe = 1u << 29, kBchCdrBusy = 1u << 28, kBchCdrStop = 1u << 27;

inline bool bch_clock() {
    uint32_t cdr = reg_r(kCguBase + kCguBchCdr);
    if (!mux_hz(cdr >> 30)) cdr = (cdr & 0x3FFFFFFFu) | (pll_hz(kCguMpll) ? kMuxMpll : kMuxSclkA) << 30;
    const uint32_t parent = mux_hz(cdr >> 30), div = (parent + kBchMaxHz - 1u) / kBchMaxHz;
    if (!parent || div > kBchCdrDivMask + 1u) return false;
    reg_w(kCguBase + kCguClkgr0, reg_r(kCguBase + kCguClkgr0) & ~kClkgr0Bch);
    reg_w(kCguBase + kCguBchCdr, (cdr & ~(kBchCdrDivMask | kBchCdrStop)) | kBchCdrCe | (div - 1u));
    for (uint32_t spin = 0; spin < 1'000'000u; ++spin)
        if (!(reg_r(kCguBase + kCguBchCdr) & kBchCdrBusy)) return true;
    return false;
}

inline void add_nand() {
    gpio_output(kPortF, kNandProtectPin, false);
    const uint32_t bus_hz = ahb2_hz();
    if (!bus_hz || !bch_clock()) return;
    reg_w(kCguBase + kCguClkgr0, reg_r(kCguBase + kCguClkgr0) & ~kClkgr0Nemc);
    gpio_function(kPortA, kNandPinsA, 0);
    gpio_function(kPortB, kNandPinsB, 0);
    gpio_irq_high(kPortA, kNandReadyPin);
    nemc_timing(1u, kNandTiming, bus_hz);
    reg_w(kNemcBase + kNemcNfcsr, (reg_r(kNemcBase + kNemcNfcsr) & ~(kNfcsrSelect | kNfcsrToggle)) | kNfcsrNand);

    static constexpr hal::PlatformRegion kRegions[] = {{kNemcBase, kNemcSize, hal::kMapDevice}, {kBchBase, kBchSize, hal::kMapDevice}};
    hal::PlatformDevice* slot = g_devices.add();
    if (!slot) return;
    hal::PlatformDevice& dev = *slot;
    dev.phys = kNemcCs1;
    dev.size = kNandWindow;
    dev.irq = kGpioIrqBase + kPortA * 32u + kNandReadyPin;
    dev.kind = abi::kPlatformIngenicNand;
    dev.regions = kRegions;
    dev.region_count = sizeof(kRegions) / sizeof(kRegions[0]);
}

inline int32_t nand_call(const abi::PlatformCall& call) {
    if (call.op != abi::kIngenicNandProtect) return abi::kErrNotImpl;
    if (call.arg[0] > 1u || call.data_len) return abi::kErrInval;
    gpio_output(kPortF, kNandProtectPin, !call.arg[0]);
    return abi::kErrOk;
}

} // namespace ci20
