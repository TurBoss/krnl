// CI20 SD card slot on MSC0
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "soc.h"

namespace ci20 {

constexpr uint32_t kMscCdrCe = 1u << 29, kMscCdrBusy = 1u << 28, kMscCdrStop = 1u << 27, kMscCdrDivMask = 0xFFu;
constexpr uint32_t kMscMaxHz = 50'000'000u;            // ci20.dts:198

// SD card slot, ci20.dts:193-205,603-607 and pinctrl-ingenic.c:1207,1208
constexpr uint32_t kMsc0Base = 0x13450000u, kMsc0Size = 0x1000u, kMsc0Irq = 37u; // jz4780.dtsi mmc0
constexpr uint32_t kMsc0Pins = (1u << 28) | (1u << 29) | (0xFu << 20);         // port E, function 0
constexpr uint32_t kCardDetectPin = 20u;                                        // port F, low with a card

// Opens the gate of a controller and divides its source to the fastest clock up to `max_hz`.
inline uint32_t msc_clock(uint32_t cdr_reg, uint32_t gate, uint32_t source_hz, uint32_t max_hz) {
    if (!source_hz) return 0;
    uint32_t div = (source_hz + 2u * max_hz - 1u) / (2u * max_hz); // the field counts steps of two
    if (div > kMscCdrDivMask + 1u) div = kMscCdrDivMask + 1u;
    const uint32_t cdr = reg_r(kCguBase + cdr_reg) & ~(kMscCdrDivMask | kMscCdrStop);
    reg_w(kCguBase + kCguClkgr0, reg_r(kCguBase + kCguClkgr0) & ~gate);
    reg_w(kCguBase + cdr_reg, cdr | kMscCdrCe | (div - 1u));
    for (uint32_t spin = 0; spin < 1'000'000u && (reg_r(kCguBase + cdr_reg) & kMscCdrBusy); ++spin) {}
    return source_hz / (2u * div);
}

// The source the boot loader chose, or the MPLL without one; it is that of all controllers.
inline uint32_t msc0_clock() {
    const uint32_t cdr = reg_r(kCguBase + kCguMsc0Cdr);
    if (!mux_hz(cdr >> 30))
        reg_w(kCguBase + kCguMsc0Cdr, (cdr & 0x3FFFFFFFu) | (pll_hz(kCguMpll) ? kMuxMpll : kMuxSclkA) << 30);
    return msc_clock(kCguMsc0Cdr, kClkgr0Msc0, mux_hz(reg_r(kCguBase + kCguMsc0Cdr) >> 30), kMscMaxHz);
}

inline bool card_present() { return !(reg_r(gpio_reg(kPortF, kGpioPin)) >> kCardDetectPin & 1u); }

inline void add_sd_slot() {
    const uint32_t hz = msc0_clock();
    if (!hz) return;
    gpio_function(kPortE, kMsc0Pins, 0);
    gpio_input(kPortF, kCardDetectPin);
    hal::PlatformDevice* slot = g_devices.add();
    if (!slot) return;
    hal::PlatformDevice& dev = *slot;
    dev.phys = kMsc0Base;
    dev.size = kMsc0Size;
    dev.irq = kMsc0Irq;
    dev.kind = abi::kPlatformIngenicMmc;
    dev.clock_khz = static_cast<uint16_t>(hz / 1000u);
    dev.media_present = card_present;
}

} // namespace ci20
