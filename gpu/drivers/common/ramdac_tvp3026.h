// TI TVP3026 and TVP3030 RAMDACs: indexed registers, identification, the pixel and loop PLL values and their
// programming. Shared by the boards that have one (matrox-mga, 3dlabs-glint); the board's register access, its
// depth tables and its memory PLL use stay with the driver. Values: xf86-video-mga mga_dac3026.c, Linux
// matroxfb_Ti3026.c, X ramdac TI.c / TI.h (xorg-server 1.19); no TVP3026 datasheet is at hand.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::tvp3026 {

// Indexed registers (TI.h)
constexpr uint8_t kRev = 0x01, kCurCtl = 0x06, kLatch = 0x0f, kTrueColor = 0x18, kMux = 0x19, kClk = 0x1a, kPalPage = 0x1c,
                  kGenCtl = 0x1d, kMisc = 0x1e, kGenIoCtl = 0x2a, kGenIoData = 0x2b, kPllAddr = 0x2c, kPixPll = 0x2d,
                  kMemPll = 0x2e, kLoopPll = 0x2f, kColKey = 0x30, kColKeyCtl = 0x38, kMemPllCtl = 0x39, kSense = 0x3a,
                  kId = 0x3f;
constexpr uint8_t kId3026 = 0x26, kId3030 = 0x30, kPllLocked = 0x40;
constexpr uint32_t kVcoRefHz = 114545440u; // 8 * 14.31818 MHz

// PLL N, M and P as the registers take them: 65 - N, 65 - M, P
struct Pll {
    uint8_t n, m, p;
};

// The output of a setting in kHz
inline uint32_t pll_khz(const Pll& s) { return static_cast<uint32_t>(uint64_t{kVcoRefHz} * (65u - s.m) / ((65u - s.n) * 1000u) >> s.p); }

// VCO = 8 * 14.31818 MHz * (65 - M) / (65 - N) from 110 to 220 MHz, divided by 2^P; 65 - N from 3 to 25 and 65 - M to
// 64 as the X drivers (mga_dac3026.c:188-264 MGATi3026CalcClock, TI.c TIramdacCalculateMNPForClock), Linux swaps the
// ranges (matroxfb_Ti3026.c:546-551). The closest within 2 %: near a VCO of 110 MHz the steps are coarse.
inline bool pixel_pll(uint32_t khz, Pll& out) {
    uint64_t best = ~uint64_t{0};
    for (uint32_t post = 0; post < 4u; ++post)
        for (uint32_t nd = 3; nd <= 25u; ++nd)
            for (uint32_t md = 3; md <= 64u; ++md) {
                const uint64_t vco = uint64_t{kVcoRefHz} * md / nd;
                if (vco < 110000000u || vco > 220000000u) continue;
                const uint64_t o = vco >> post, want = uint64_t{khz} * 1000u, d = o > want ? o - want : want - o;
                if (d < best) best = d, out = {static_cast<uint8_t>(65u - nd), static_cast<uint8_t>(65u - md), static_cast<uint8_t>(post)};
            }
    return best <= uint64_t{khz} * 20u;
}

// Loop PLL of the pixel bus: N:M = ln:4 with ln = 4 * bus bits / bits per pixel, P and the divider Q after it so that the
// VCO stays in range (mga_dac3026.c:366-475 MGATi3026SetPCLK); register values with N | 0xc0 and P | 0xf0
struct Loop {
    uint8_t n, m, p, q;
};
inline Loop loop_pll(uint32_t pix_khz, uint32_t ln) {
    const uint32_t z = 2750u * ln * 1000u / (pix_khz ? pix_khz : 1u); // 100 * z
    return {static_cast<uint8_t>((65u - ln) | 0xc0u), 65u - 4u,
            static_cast<uint8_t>((z <= 200u ? 0u : z <= 400u ? 1u : z <= 800u ? 2u : 3u) | 0xf0u),
            static_cast<uint8_t>(z > 1600u ? z / 1600u : 0u)};
}

// Loop PLL as the X GLINT driver sets it: N:M = ln:4, P and the divider Q the first that bring the VCO of the pixel
// clock to 110 MHz (tx_dac.c:266-285); register values as loop_pll, Q for the clock control register
inline bool loop_pll_x(uint32_t clock_khz, uint32_t ln, Loop& l) {
    if (!ln || ln > 64u) return false;
    for (uint32_t q = 0; q < 8u; ++q)
        for (uint32_t p = q ? 3u : 0u; p < 4u; ++p)
            if ((uint64_t{clock_khz} * (q + 1) * 4u / ln) << (p + 1) >= 110000u)
                return l = {static_cast<uint8_t>((65u - ln) | 0xc0u), 65u - 4u, static_cast<uint8_t>(p | 0xf0u), static_cast<uint8_t>(q)}, true;
    return false;
}

// The board's way to the indexed registers and a clock for the lock wait
struct Io {
    void* ctx;
    uint8_t (*rd)(void* ctx, uint8_t index);
    void (*wr)(void* ctx, uint8_t index, uint8_t v);
    uint64_t (*now_us)(void* ctx);
    void (*udelay)(void* ctx, uint32_t us);
};

// N, M, P from PLL address 0 of the data register `data`
inline void write_pll(const Io& io, uint8_t data, uint8_t n, uint8_t m, uint8_t p) {
    io.wr(io.ctx, kPllAddr, 0x00);
    io.wr(io.ctx, data, n), io.wr(io.ctx, data, m), io.wr(io.ctx, data, p);
}

// The lock bit of a PLL's status, within 0.2 s (Linux: the Millennium PLL locks within 0.15 s)
inline bool pll_locked(const Io& io, uint8_t data) {
    io.wr(io.ctx, kPllAddr, 0x3f);
    const uint64_t start = io.now_us(io.ctx);
    do {
        if (io.rd(io.ctx, data) & kPllLocked) return true;
        io.udelay(io.ctx, 10u);
    } while (io.now_us(io.ctx) - start < 200000u);
    return false;
}

} // namespace fb::tvp3026
