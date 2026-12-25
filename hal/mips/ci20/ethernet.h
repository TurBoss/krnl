// CI20 Ethernet: DM9000 on the NEMC, MAC address from the EFUSE
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "nemc.h"

namespace ci20 {

// DM9000 on chip select 6 of the NEMC, ci20.dts:70-79,477-501 and jz4780.dtsi:489-500
constexpr uint32_t kNemcCs6 = 0x16000000u, kNemcSmcr6 = 0x14u + 5u * 4u;
constexpr uint32_t kDm9000Size = 4u;                   // index port at 0, data port at 2
constexpr uint32_t kNemcPinsA = 0xFFu | (3u << 16) | (1u << 26), kNemcPinsB = 3u; // data, RD and WE, CS6; address 0 and 1
constexpr uint32_t kEthPowerPin = 25u, kEthResetPin = 12u, kEthIrqPin = 19u;      // ports B, F (active low), E
constexpr uint32_t kNemcTasNs = 15u, kNemcTahNs = 10u, kNemcTbpNs = 20u, kNemcTawNs = 50u, kNemcStrvNs = 100u;

// EFUSE inside the NEMC range holds the MAC address, drivers/nvmem/jz4780-efuse.c:39-60 and jz4780.dtsi:506-517
constexpr uint32_t kEfuseBase = kNemcBase + 0xD0u, kEfuCtrl = 0x0u, kEfuCfg = 0x4u, kEfuState = 0x8u, kEfuData = 0xCu;
constexpr uint32_t kEfuMacChunk = 0x20u, kEfuMacOffset = 2u, kEfuReadLen = 31u, kEfuRdEn = 1u << 0, kEfuRdDone = 1u << 0;

// The address is programmed at the factory; the read strobe timing follows jz4780-efuse.c:171-186.
inline void efuse_mac(uint32_t bus_hz, uint8_t mac[6]) {
    const uint32_t adj = bus_hz / 153846154u, strobe_end = bus_hz / 28571429u + 1u;
    const uint32_t strobe = strobe_end > 5u + adj ? strobe_end - 5u - adj : 0u;
    if (adj > 15u || strobe > 15u) return;
    reg_w(kEfuseBase + kEfuCfg, (reg_r(kEfuseBase + kEfuCfg) & ~(0xFFu << 16)) | adj << 20 | strobe << 16);
    reg_w(kEfuseBase + kEfuCtrl, kEfuMacChunk << 21 | kEfuReadLen << 16 | kEfuRdEn);
    for (uint32_t waited = 0; !(reg_r(kEfuseBase + kEfuState) & kEfuRdDone); waited += 100u) {
        if (waited >= 50000u) return;
        delay_us(100);
    }
    for (uint32_t i = 0; i < 6u; ++i) {
        const uint32_t at = kEfuMacOffset + i;
        mac[i] = static_cast<uint8_t>(reg_r(kEfuseBase + kEfuData + (at & ~3u)) >> ((at & 3u) * 8u));
    }
}

inline void add_ethernet() {
    const uint32_t bus_hz = ahb2_hz();
    if (!bus_hz) return;
    reg_w(kCguBase + kCguClkgr0, reg_r(kCguBase + kCguClkgr0) & ~kClkgr0Nemc);
    gpio_function(kPortA, kNemcPinsA, 0);
    gpio_function(kPortB, kNemcPinsB, 0);
    const uint32_t ps = static_cast<uint32_t>(1'000'000'000'000ull / bus_hz);
    uint32_t smcr = reg_r(kNemcBase + kNemcSmcr6) & ~(kSmcrSmt | kSmcrBwMask) & 0xFFu;
    smcr |= nemc_cycles(kNemcTasNs, ps, 15u, false) << 8 | nemc_cycles(kNemcTahNs, ps, 15u, false) << 12;
    smcr |= nemc_cycles(kNemcTbpNs, ps, 15u, true) << 16 | nemc_cycles(kNemcTawNs, ps, 15u, true) << 20;
    smcr |= nemc_cycles(kNemcStrvNs, ps, 63u, false) << 24;
    reg_w(kNemcBase + kNemcSmcr6, smcr);

    // supply on, then the reset low for over 1 ms and 3 ms for the chip to start (dm9000.c:1455-1459)
    gpio_output(kPortB, kEthPowerPin, true);
    gpio_output(kPortF, kEthResetPin, false);
    delay_us(2000);
    gpio_output(kPortF, kEthResetPin, true);
    delay_us(4000);
    // the chip holds its line high until served: taken as a level, a rising edge could pass while masked
    gpio_irq_high(kPortE, kEthIrqPin);

    hal::PlatformDevice* slot = g_devices.add();
    if (!slot) return;
    hal::PlatformDevice& dev = *slot;
    dev.phys = kNemcCs6;
    dev.size = kDm9000Size;
    dev.irq = kGpioIrqBase + kPortE * 32u + kEthIrqPin;
    dev.kind = abi::kPlatformDavicomDm9000;
    efuse_mac(bus_hz, dev.mac);
}

} // namespace ci20
