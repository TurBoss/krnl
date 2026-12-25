// Samples through a PWM block of the BCM2835 to BCM2711, which a DMA channel feeds from a ring
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace snd::bcm {

struct Config {
    uintptr_t pwm = 0, dma = 0;  // registers, the latter of the channel
    uint32_t  clock_hz = 0;
    uint32_t  fifo_bus = 0;      // of the PWM block, as the DMA sees it
    uint32_t  request = 0;       // its line to the DMA
    bool      right_first = false;
    uint8_t*  ring = nullptr;    // kBytes, uncached; behind them kControlBytes
    uint32_t  ring_bus = 0;
};

class Player {
public:
    static constexpr uint32_t kFrame = 8; // two words
    static constexpr uint32_t kBlock = 16384, kBlocks = 8, kBytes = kBlock * kBlocks, kControlBytes = kBlocks * 32u; // 341 ms at 48 kHz

    bool init(const Config& c); // false without the hardware
    bool set_rate(uint32_t hz);
    uint32_t rate() const { return _rate; }
    uint32_t write(const uint8_t* pcm, uint32_t frames, uint8_t volume); // 16-bit stereo; how many fit
    bool poll();                // makes silence of what was heard; true while it wants to be called again
    uint32_t underruns() const { return _underruns; }

private:
    static constexpr uint32_t kSoon = kBytes / 4u; // samples within this time come too late

    void start(bool ramp);
    void halt();
    void put(uint32_t at, uint32_t first, uint32_t second);
    void silence(uint32_t from, uint32_t bytes);
    uint32_t position() const;
    void advance();

    Config _c{};
    uint32_t _rate = 0, _range = 0;
    uint32_t _heard = 0;        // offset up to which the ring is silent again
    uint32_t _ready = 0;        // bytes behind it that have samples
    uint32_t _quiet = 0;        // bytes of silence since the last of them, up to kSoon
    uint32_t _error[2]{};       // of the rounding, goes into the next sample
    uint32_t _underruns = 0;
    bool _running = false, _dry = true;
};

} // namespace snd::bcm
