// JZ4780 I2C master for the supplies that the CI20 HAL switches
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "soc.h"

namespace ci20 {

// jz4780.dtsi i2c0, ci20.dts:287-293, jz4780-cgu.c:385,572 and pinctrl-ingenic.c (i2c0-data, function 0)
constexpr uint32_t kI2c0Base = 0x10050000u, kClkgr0I2c0 = 1u << 5, kI2c0Pins = 1u << 30 | 1u << 31; // port D
constexpr uint32_t kI2cHz = 400'000u;

// drivers/i2c/busses/i2c-jz4780.c:31-128
constexpr uint32_t kI2cCtrl = 0x00u, kI2cTar = 0x04u, kI2cDc = 0x10u, kI2cFhcnt = 0x1Cu, kI2cFlcnt = 0x20u, kI2cIntm = 0x30u;
constexpr uint32_t kI2cCintr = 0x40u, kI2cEnb = 0x6Cu, kI2cSta = 0x70u, kI2cTxAbort = 0x80u, kI2cSdasu = 0x94u;
constexpr uint32_t kI2cEnsta = 0x9Cu, kI2cSdahd = 0xD0u;
constexpr uint32_t kI2cHoldStop = 1u << 7, kI2cNoSlave = 1u << 6, kI2cRestart = 1u << 5, kI2cFast = 1u << 2, kI2cMaster = 1u << 0;
constexpr uint32_t kI2cBusy = 1u << 5, kI2cRxReady = 1u << 3, kI2cTxEmpty = 1u << 2;
constexpr uint32_t kI2cDcRead = 1u << 8, kI2cHoldEnable = 1u << 8;

inline uint32_t apb_hz() {
    const uint32_t cc = reg_r(kCguBase + kCguClockControl);
    return mux_hz(cc >> 24 & 3u) / ((cc >> 16 & 0xFu) + 1u);
}

class I2c0 {
public:
    bool start() {
        const uint32_t khz = apb_hz() / 1000u;
        if (!khz) return false;
        reg_w(kCguBase + kCguClkgr0, reg_r(kCguBase + kCguClkgr0) & ~kClkgr0I2c0);
        gpio_function(kPortD, kI2c0Pins, 0);
        if (!enable(false)) return false;
        // i2c-jz4780.c:231: 600 of 1900 ns high; 450 ns of data setup and hold
        const uint32_t period = khz / (kI2cHz / 1000u), high = period * 600u / 1900u, low = period - high;
        const uint32_t setup = 450u * khz / 1'000'000u + 1u, hold = 450u * khz / 1'000'000u;
        w(kI2cCtrl, kI2cFast | kCtrl);
        w(kI2cFhcnt, high < 14u ? 6u : high - 8u);
        w(kI2cFlcnt, low < 9u ? 8u : low - 1u);
        w(kI2cSdasu, setup > 255u ? 255u : setup);
        w(kI2cSdahd, hold ? (hold > 256u ? 255u : hold - 1u) | kI2cHoldEnable : 0u);
        w(kI2cIntm, 0u);
        return true;
    }

    bool read(uint32_t chip, uint8_t reg, uint8_t* val) {
        const uint32_t cmds[] = {reg, kI2cDcRead};
        return transfer(chip, cmds, val);
    }
    bool write(uint32_t chip, uint8_t reg, uint8_t val) {
        const uint32_t cmds[] = {reg, val};
        return transfer(chip, cmds, nullptr);
    }

private:
    static constexpr uint32_t kCtrl = kI2cRestart | kI2cNoSlave | kI2cMaster;

    uint32_t r(uint32_t reg) { return reg_r(kI2c0Base + reg) & 0xFFFFu; }
    void w(uint32_t reg, uint32_t v) { reg_w(kI2c0Base + reg, v); }

    template <class Done> bool wait(Done done) {
        for (uint32_t i = 0; i < 1000u; ++i) {
            if (done()) return true;
            delay_us(10);
        }
        return done();
    }
    bool enable(bool on) {
        w(kI2cEnb, on ? 1u : 0u);
        return wait([&] { return (r(kI2cEnsta) & 1u) == (on ? 1u : 0u); });
    }

    // The FIFO holds both commands; the stop condition follows once it may.
    bool transfer(uint32_t chip, const uint32_t (&cmds)[2], uint8_t* in) {
        const auto idle = [&] { return (r(kI2cSta) & (kI2cBusy | kI2cTxEmpty)) == kI2cTxEmpty; };
        bool ok = enable(true) && wait(idle);
        if (ok) {
            w(kI2cTar, chip);
            w(kI2cCtrl, r(kI2cCtrl) | kI2cHoldStop);
            for (const uint32_t c : cmds) w(kI2cDc, c);
            w(kI2cCtrl, r(kI2cCtrl) & ~kI2cHoldStop);
            if (in) {
                ok = wait([&] { return r(kI2cSta) & kI2cRxReady; });
                if (ok) *in = static_cast<uint8_t>(r(kI2cDc));
            }
            ok = wait(idle) && ok && r(kI2cTxAbort) == 0u; // without an answer of the chip the transfer is aborted
        }
        (void)r(kI2cCintr);
        return enable(false) && ok;
    }
};

} // namespace ci20
