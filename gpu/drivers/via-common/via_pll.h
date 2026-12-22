// VIA primary display PLL (IGA1): the divisor tables and register encodings of viafb hw.c and via_clock.c
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/vga_io.h"
#include <stdint.h>

namespace fb::via {

// kCle266: CLE266, KM400; kK800: K8M800, PM800, CN700; kCx700: CX700, P4M890, P4M900, VX800; kVx855: VX855, VX900
enum class PllFamily : uint8_t { kCle266, kK800, kCx700, kVx855 };

struct Pll {
    uint16_t mul = 0;
    uint8_t div = 1, rshift = 0;
};

struct PllLimit {
    uint16_t mul_min, mul_max;
    uint8_t div, rshift;
};

inline constexpr uint32_t kPllRefHz = 14318180;

inline constexpr PllLimit kCle266Pll[] = {
    {19, 19, 4, 0},   {26, 102, 5, 0},  {53, 112, 6, 0},  {41, 100, 7, 0}, {83, 108, 8, 0},  {87, 118, 9, 0},  {95, 115, 12, 0},
    {108, 108, 13, 0}, {83, 83, 17, 0}, {67, 98, 20, 0},  {121, 121, 24, 0}, {99, 99, 29, 0}, {33, 33, 3, 1},  {15, 23, 4, 1},
    {37, 121, 5, 1},  {82, 82, 6, 1},   {31, 84, 7, 1},   {83, 83, 8, 1},  {76, 127, 9, 1},  {33, 121, 4, 2}, {91, 118, 5, 2},
    {83, 109, 6, 2},  {90, 90, 7, 2},   {93, 93, 2, 3},   {53, 53, 3, 3},  {73, 117, 4, 3},  {101, 127, 5, 3}, {99, 99, 7, 3},
};
inline constexpr PllLimit kK800Pll[] = {
    {22, 22, 2, 0},   {28, 28, 3, 0},   {81, 112, 3, 1},  {86, 166, 4, 1}, {109, 153, 5, 1}, {66, 116, 3, 2},
    {93, 137, 4, 2},  {117, 208, 5, 2}, {30, 30, 2, 3},   {69, 125, 3, 3}, {89, 161, 4, 3},  {121, 208, 5, 3},
    {66, 66, 2, 4},   {85, 85, 3, 4},   {141, 161, 4, 4}, {177, 177, 5, 4},
};
inline constexpr PllLimit kCx700Pll[] = {
    {98, 98, 3, 1},   {86, 86, 4, 1},   {109, 208, 5, 1}, {68, 68, 2, 2},  {95, 116, 3, 2},  {93, 166, 4, 2},
    {110, 206, 5, 2}, {174, 174, 7, 2}, {82, 109, 3, 3},  {117, 161, 4, 3}, {112, 208, 5, 3}, {141, 202, 5, 4},
};
inline constexpr PllLimit kVx855Pll[] = {
    {86, 86, 4, 1}, {108, 208, 5, 1}, {110, 208, 5, 2}, {83, 112, 3, 3}, {103, 161, 4, 3}, {112, 209, 5, 3}, {142, 161, 4, 4}, {141, 176, 5, 4},
};

inline uint32_t pll_rate(const Pll& p) { return static_cast<uint32_t>((uint64_t{kPllRefHz} * p.mul / p.div) >> p.rshift); }

// The setting nearest to clock_hz; the caller judges the error
inline Pll pll_find(PllFamily f, uint32_t clock_hz) {
    const PllLimit* t = f == PllFamily::kCle266 ? kCle266Pll : f == PllFamily::kK800 ? kK800Pll : f == PllFamily::kCx700 ? kCx700Pll : kVx855Pll;
    const uint32_t n = f == PllFamily::kCle266 ? sizeof(kCle266Pll) / sizeof(PllLimit)
                       : f == PllFamily::kK800 ? sizeof(kK800Pll) / sizeof(PllLimit)
                       : f == PllFamily::kCx700 ? sizeof(kCx700Pll) / sizeof(PllLimit)
                                                : sizeof(kVx855Pll) / sizeof(PllLimit);
    Pll best;
    uint32_t best_err = ~0u;
    for (uint32_t i = 0; i < n; ++i) {
        const PllLimit& l = t[i];
        uint64_t m = ((uint64_t{clock_hz} * l.div << l.rshift) + kPllRefHz / 2) / kPllRefHz;
        m = m < l.mul_min ? l.mul_min : m > l.mul_max ? l.mul_max : m;
        const Pll p{static_cast<uint16_t>(m), l.div, l.rshift};
        const uint32_t r = pll_rate(p), err = r > clock_hz ? r - clock_hz : clock_hz - r;
        if (err < best_err) best = p, best_err = err;
    }
    return best;
}

// The PLL registers: SR46-SR47 on CLE266 and KM400, SR44-SR46 later; held in reset by SR40[1] while written
inline void pll_apply(const vga::Io& io, PllFamily f, const Pll& p) {
    io.sr_rmw(0x40, 0xfd, 0x02);
    if (f == PllFamily::kCle266) {
        io.sr(0x46, static_cast<uint8_t>(p.rshift << 6 | p.div));
        io.sr(0x47, static_cast<uint8_t>(p.mul));
    } else {
        const uint32_t sub = f == PllFamily::kVx855 ? 0u : 2u;
        io.sr(0x44, static_cast<uint8_t>(p.mul - sub));
        io.sr(0x45, static_cast<uint8_t>(p.rshift << 2 | ((p.mul - sub) >> 8 & 3u)));
        io.sr(0x46, static_cast<uint8_t>(p.div - sub));
    }
    io.sr_rmw(0x40, 0xfd, 0);
    io.misc(static_cast<uint8_t>(io.misc() | 0x0cu)); // external clock
}

} // namespace fb::via
