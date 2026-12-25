// Pixel clock of the JZ4780 LCD controller that feeds HDMI: VPLL settings and the sequence that changes them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "abi/ring.h"

namespace ci20 {

// Registers: JZ4780 Programming Manual 18.1.2.6 (LP0CDR), 18.1.2.30 (CPVPCR); Linux jz4780-cgu.c:311,426
constexpr uint32_t kLp0Cdr = 0x10000054u, kVpllCtl = 0x1000001Cu;
constexpr uint32_t kLp0SourceVpll = 2u << 30, kLp0Ce = 1u << 28, kLp0Busy = 1u << 27, kLp0Stop = 1u << 26;
constexpr uint32_t kVpllM = 0x1FFFu << 19, kVpllN = 0x3Fu << 13, kVpllOd = 0xFu << 9;
constexpr uint32_t kVpllOn = 1u << 4, kVpllBypass = 1u << 1, kVpllEnable = 1u << 0;
constexpr uint32_t kLcdc0Ctrl = 0x13050030u, kLcdc0Enable = 1u << 3;

// The PLL runs without an output divider from EXCLK / 4: every CEA rate is a multiple of 12 MHz over the divider. Some
// other rates above 100 MHz are too far off there and take a slower reference.
// The oscillator has 300 to 1500 MHz; up to the 1200 MHz that the MPLL of this board runs at are used.
constexpr uint32_t kVpllExtHz = 48'000'000u, kVpllMinHz = 300'000'000u, kVpllMaxHz = 1'200'000'000u;
constexpr uint32_t kVpllFirstN = 4u, kVpllLastN = 16u;
constexpr uint32_t kPixelDivMax = 256u;

struct PixelPll {
    uint32_t m = 0, n = 0, div = 0;
    uint32_t hz() const { return (kVpllExtHz / n * m + div / 2u) / div; }
};

// Nearest setting, of equal ones that with the fastest oscillator; false beyond 0.5 %, the tolerance of HDMI sinks.
inline bool pixel_pll(uint32_t khz, PixelPll& out) {
    if (!khz || khz > kVpllMaxHz / 1000u) return false;
    const uint32_t hz = khz * 1000u;
    for (uint32_t n = kVpllFirstN; n <= kVpllLastN; n *= 2u) {
        const uint32_t step = kVpllExtHz / n;
        uint64_t best = 0; // error in Hz times the divider
        out = PixelPll{};
        for (uint32_t m = kVpllMaxHz / step; m * step >= kVpllMinHz; --m) {
            const uint32_t vco = m * step, div = (vco + hz / 2u) / hz;
            if (!div || div > kPixelDivMax) continue;
            const uint64_t want = uint64_t{hz} * div, err = want > vco ? want - vco : vco - want;
            if (!out.div || err * out.div < best * div) out = {m, n, div}, best = err;
        }
        if (out.div && best * 200u <= uint64_t{hz} * out.div) return true;
    }
    return false;
}

template <typename Io>
bool pixel_divider(Io& io, uint32_t cdr) {
    io.write(kLp0Cdr, cdr);
    for (uint32_t us = 0; us < 1000u; ++us) {
        if (!(io.read(kLp0Cdr) & kLp0Busy)) return true;
        io.delay_us(1);
    }
    return false;
}

// Io: read(addr), write(addr, value), delay_us(us). The multiplexer is not free of glitches, so the clock stands
// still while the PLL and the source change. Bounded, as it runs with interrupts off.
template <typename Io>
int32_t set_pixel_clock(Io& io, uint32_t khz, uint32_t& hz) {
    PixelPll p;
    if (!pixel_pll(khz, p)) return abi::kErrInval;
    if (io.read(kLcdc0Ctrl) & kLcdc0Enable) return abi::kErrBusy;
    (void)pixel_divider(io, io.read(kLp0Cdr) | kLp0Ce | kLp0Stop); // stays busy without a running source

    const uint32_t keep = io.read(kVpllCtl) & ~(kVpllM | kVpllN | kVpllOd | kVpllBypass | kVpllEnable);
    const uint32_t ctl = keep | (p.m - 1u) << 19 | (p.n - 1u) << 13;
    io.write(kVpllCtl, ctl);
    io.write(kVpllCtl, ctl | kVpllEnable);
    uint32_t us = 0;
    while (!(io.read(kVpllCtl) & kVpllOn)) {
        if (us == 10000u) return abi::kErrIo;
        io.delay_us(10);
        us += 10u;
    }
    if (!pixel_divider(io, kLp0SourceVpll | kLp0Ce | kLp0Stop | (p.div - 1u)) ||
        !pixel_divider(io, kLp0SourceVpll | kLp0Ce | (p.div - 1u))) {
        io.write(kLp0Cdr, kLp0SourceVpll | kLp0Ce | kLp0Stop | (p.div - 1u));
        return abi::kErrIo;
    }
    hz = p.hz();
    return 0;
}

} // namespace ci20
