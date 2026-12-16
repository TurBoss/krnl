// Intel GPU drivers: polled register access, timeouts and console log
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/intel-xe/mmio.h"

namespace fb::intel {

constexpr uint32_t masked_en(uint32_t b) { return b << 16 | b; }
constexpr uint32_t masked_dis(uint32_t b) { return b << 16; }

struct Io {
    xe::Mmio mmio;
    xe::Sys sys;
    const char* tag = "";
    const char* status = "probe";

    [[nodiscard]] uint32_t rd(uint32_t reg) const { return mmio.rd(reg); }
    void wr(uint32_t reg, uint32_t v) const { mmio.wr(reg, v); }
    void rmw(uint32_t reg, uint32_t clr, uint32_t set) const { wr(reg, (rd(reg) & ~clr) | set); }

    // Spins, then yields for up to 20 ms, then sleeps scheduler ticks.
    template <class Cond> bool wait_for(Cond&& cond, uint32_t timeout_us) const {
        constexpr uint32_t kSpins = 256, kClockPolls = 64, kYieldPolls = 1u << 20, kYieldUs = 20000, kSleepMs = 10;
        for (uint32_t i = 0; i < kSpins; ++i) if (cond()) return true;
        const uint32_t budget = timeout_us < kYieldUs ? timeout_us : kYieldUs;
        uint64_t t0 = 0;
        for (uint32_t i = 1; i < kYieldPolls; ++i) {
            sys.yield();
            if (cond()) return true;
            if (i % kClockPolls) continue;
            const uint64_t t = sys.now_us();
            if (!t0) t0 = t;
            if (t - t0 >= budget) break;
        }
        for (uint32_t ms = (timeout_us - budget + 999) / 1000; ms;) {
            const uint32_t n = ms < kSleepMs ? ms : kSleepMs;
            sys.sleep_ms(n);
            if (cond()) return true;
            ms -= n;
        }
        return cond();
    }
    bool wait(uint32_t reg, uint32_t mask, uint32_t val, uint32_t timeout_us) const {
        return wait_for([&] { return (rd(reg) & mask) == val; }, timeout_us);
    }

    void log(const char* a, uint64_t v = ~0ull, const char* b = nullptr, uint64_t w = ~0ull) const;
    bool fail(const char* why);
};

} // namespace fb::intel
