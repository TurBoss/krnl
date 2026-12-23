// Elapsed time before timer interrupts run: HPET, or PIT channel 2 without one
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "acpi.h"
#include "hw/i8254.h"

namespace hal::x86 {

class Stopwatch {
public:
    explicit Stopwatch(const HpetState& hpet) : hpet_(hpet) {
        if (hpet_.active) {
            start_ = hpet_read_counter(hpet_);
            return;
        }
        out8(hw::kPort61, static_cast<uint8_t>((in8(hw::kPort61) & ~(hw::kPort61Gate2 | hw::kPort61Speaker)) | hw::kPort61Gate2));
        out8(hw::kPitCmd, hw::pit_channel(2) | hw::kPitLowHigh | hw::kPitRate);
        out8(hw::kPitCh2, 0);
        out8(hw::kPitCh2, 0);
        last_ = pit_count();
    }

    // With the PIT, call at least every 50 ms. A missed period only makes the wait longer.
    uint32_t us() {
        if (hpet_.active) {
            const uint64_t fs = (hpet_read_counter(hpet_) - start_) * hpet_.period_fs;
            return static_cast<uint32_t>(fs / 1000000000u);
        }
        const uint16_t now = pit_count();
        const uint16_t delta = static_cast<uint16_t>(last_ - now);
        last_ = now;
        same_ = delta ? 0 : same_ + 1;
        ticks_ += same_ > 1000u ? 1u : delta; // a stopped PIT must not stop the caller: a poll takes about one tick
        return static_cast<uint32_t>((ticks_ * 1000000u) / hw::kPitBaseHz);
    }

private:
    static void out8(uint16_t port, uint8_t v) { asm volatile("outb %0, %1" : : "a"(v), "Nd"(port)); }
    static uint8_t in8(uint16_t port) {
        uint8_t v;
        asm volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
        return v;
    }
    static uint16_t pit_count() {
        out8(hw::kPitCmd, hw::pit_channel(2) | hw::kPitLatch);
        const uint8_t lo = in8(hw::kPitCh2);
        return static_cast<uint16_t>(lo | (in8(hw::kPitCh2) << 8));
    }

    const HpetState& hpet_;
    uint64_t start_ = 0, ticks_ = 0;
    uint32_t same_ = 0;
    uint16_t last_ = 0;
};

} // namespace hal::x86
