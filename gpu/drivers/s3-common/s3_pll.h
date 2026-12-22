// S3 clock synthesizer: f = 14.31818 MHz * (M + 2) / ((N + 2) * 2^R), the VCO (before 2^R) within limits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The search of the X drivers (S3VCommonCalcClock, SavageCalcClock) in integer arithmetic; the drivers pack
// M, N and R into their SR12/SR13 (and SR29 on the Savage) layouts.

#pragma once

#include <stdint.h>

namespace fb::s3 {

inline constexpr uint64_t kRefHz = 14318180u;

struct PllLimits {
    uint32_t min_m, max_m, min_n, max_n, min_r, max_r;
    uint32_t vco_min_khz, vco_max_khz;
};

// DCLK limits of the X drivers
inline constexpr PllLimits kPllVirge = {1, 127, 1, 31, 0, 3, 135000, 270000};   // ViRGE, DX/GX; MCLK of all
inline constexpr PllLimits kPllVirgeVx = {1, 127, 1, 31, 0, 4, 220000, 440000};
inline constexpr PllLimits kPllVirgeGx2 = {1, 127, 1, 31, 0, 4, 170000, 340000}; // GX2, MX
inline constexpr PllLimits kPllTrio3d = {1, 127, 1, 31, 0, 4, 230000, 460000};
inline constexpr PllLimits kPllSavage = {1, 127, 1, 127, 0, 4, 180000, 360000}; // DCLK; the MCLK as kPllVirge

struct Pll {
    uint32_t m = 0, n = 0, r = 0;
    uint32_t khz = 0; // what the values give
};

// False when no setting reaches the clock within 0.5% (outside of what the VCO and dividers cover)
inline bool pll_calc(uint32_t khz, const PllLimits& l, Pll& out) {
    const uint64_t f = uint64_t{khz} * 1000u;
    bool found = false;
    uint64_t best_num = 0, best_den = 1;
    for (uint32_t r = l.min_r; r <= l.max_r; ++r) {
        for (uint32_t n1 = l.min_n + 2u; n1 <= l.max_n + 2u; ++n1) {
            const uint64_t den = uint64_t{n1} << r;
            const uint64_t m = (f * den + kRefHz / 2u) / kRefHz;
            if (m < l.min_m + 2u || m > l.max_m + 2u) continue;
            const uint64_t vco = kRefHz * m / n1 / 1000u;
            if (vco < l.vco_min_khz || vco > l.vco_max_khz) continue;
            const uint64_t got = kRefHz * m, want = f * den;
            const uint64_t num = got > want ? got - want : want - got; // |error| * den
            if (!found || num * best_den < best_num * den) {
                found = true, best_num = num, best_den = den;
                out.m = static_cast<uint32_t>(m - 2u), out.n = n1 - 2u, out.r = r;
                out.khz = static_cast<uint32_t>((kRefHz * m / den + 500u) / 1000u);
            }
        }
    }
    return found && best_num * 200u <= f * best_den;
}

} // namespace fb::s3
