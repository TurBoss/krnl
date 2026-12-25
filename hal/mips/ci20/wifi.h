// CI20 Wi-Fi: BCM4330 on MSC1, its supplies, reset and 32 kHz clock
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "i2c.h"
#include "sd_slot.h"

namespace ci20 {

// jz4780.dtsi mmc1, ci20.dts:207-240, jz4780-cgu.c:441-459 and pinctrl-ingenic.c (mmc1-data-4bit-d, mmc1-clk-cmd-d, function 0)
constexpr uint32_t kMsc1Base = 0x13460000u, kMsc1Size = 0x1000u, kMsc1Irq = 36u;
constexpr uint32_t kCguMsc1Cdr = 0xA4u, kClkgr0Msc1 = 1u << 11;
constexpr uint32_t kMsc1Pins = 0x3Fu << 20;                                     // port D: data, clock 24, command 25
constexpr uint32_t kMsc1MaxHz = 25'000'000u;
constexpr uint32_t kWifiPowerPin = 19u, kWifiResetPin = 7u, kWifiWakePin = 9u;  // ports B, F (active low), D

// The 32 kHz clock comes out of the RTC: rtc-jz4740.c:33,53,97 and JZ4780 programming manual 25.2.12
constexpr uint32_t kRtcCtrl = 0x00u, kRtcWenr = 0x3Cu, kRtcCkpcr = 0x40u;
constexpr uint32_t kRtcReady = 1u << 7, kRtcWriteMagic = 0xA55Au, kRtcWritable = 1u << 31;
constexpr uint32_t kClk32kOut = 1u << 4 | 3u << 1; // no pull-up, always on

// ACT8600, act8865-regulator.c:103,164-206: LDO6 supplies the I/O pads. The other outputs feed the processor and the memory.
constexpr uint32_t kPmicAddr = 0x5Au;
constexpr uint8_t kLdo6Vset = 0x60u, kLdo6Ctrl = 0x61u, kLdoEnable = 0x80u, kVselMask = 0x3Fu, kVsel1800mV = 0x24u;

inline bool rtc_write(uint32_t reg, uint32_t val) {
    const auto wait = [](uint32_t at, uint32_t bit) {
        for (uint32_t i = 0; i < 1000u; ++i) {
            if (reg_r(kRtcBase + at) & bit) return true;
            delay_us(100);
        }
        return false;
    };
    if (!wait(kRtcCtrl, kRtcReady)) return false;
    reg_w(kRtcBase + kRtcWenr, kRtcWriteMagic);
    if (!wait(kRtcWenr, kRtcWritable) || !wait(kRtcCtrl, kRtcReady)) return false;
    reg_w(kRtcBase + reg, val);
    return wait(kRtcCtrl, kRtcReady);
}

inline bool wifi_io_supply() {
    I2c0 bus;
    uint8_t v = 0;
    return bus.start() && bus.read(kPmicAddr, kLdo6Vset, &v) &&
           bus.write(kPmicAddr, kLdo6Vset, static_cast<uint8_t>((v & ~kVselMask) | kVsel1800mV)) &&
           bus.read(kPmicAddr, kLdo6Ctrl, &v) && bus.write(kPmicAddr, kLdo6Ctrl, v | kLdoEnable);
}

inline void add_wifi() {
    // MSC0CDR has the source of all three controllers, add_sd_slot() has chosen it
    const uint32_t hz = msc_clock(kCguMsc1Cdr, kClkgr0Msc1, mux_hz(reg_r(kCguBase + kCguMsc0Cdr) >> 30), kMsc1MaxHz);
    if (!hz) return;
    // clock on and reset low before the supplies, reset high after them (Linux pwrseq_simple.c); settling times of ci20.dts
    gpio_output(kPortF, kWifiResetPin, false);
    if (!rtc_write(kRtcCkpcr, kClk32kOut)) return print("wifi: the RTC does not give the 32 kHz clock\n");
    gpio_output(kPortB, kWifiPowerPin, true);
    delay_us(1400);
    if (!wifi_io_supply()) {
        gpio_output(kPortB, kWifiPowerPin, false);
        return print("wifi: no answer from the ACT8600 on I2C0\n");
    }
    delay_us(150'000);
    gpio_function(kPortD, kMsc1Pins, 0);
    gpio_input(kPortD, kWifiWakePin); // the card interrupt on DAT1 does its work, as a level
    gpio_output(kPortF, kWifiResetPin, true);
    delay_us(10'000);

    hal::PlatformDevice* slot = g_devices.add();
    if (!slot) return;
    hal::PlatformDevice& dev = *slot;
    dev.phys = kMsc1Base;
    dev.size = kMsc1Size;
    dev.irq = kMsc1Irq;
    dev.kind = abi::kPlatformBcmSdioWifi;
    dev.clock_khz = static_cast<uint16_t>(hz / 1000u);
    __builtin_memcpy(dev.compat, "ingenic,jz4780-mmc", 19);
}

} // namespace ci20
