// Intel HSW/BDW WRPLL dividers: pixel clock to WRPLL_CTL from the 2700 MHz LCPLL reference
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "wrpll_tables.h"

namespace fb::intel {

// 5 x pixel clock = 2700 MHz * n2 / (r2 * p), n2 and r2 in 7.1 format (BDW vol 2c WRPLL_CTL). HSW has the same
// WRPLL: i915 uses one divider search for both (intel_dpll_mgr.c:4777 hsw_pll_mgr for DDI before display 9).
struct Wrpll {
    uint32_t n2 = 0, r2 = 0, p = 0;
    uint32_t ppm = 0;     // deviation from the pixel clock asked for
    uint32_t ctl = 0;     // WRPLL_CTL with the PLL enabled
};

namespace wrpll_detail {

inline uint32_t budget(uint32_t hz) {
    for (const wrpll_tables::WrpllBudget& b : wrpll_tables::kWrpllBudgets)
        if (b.hz == hz) return b.ppm;
    return wrpll_tables::kWrpllBudgetPpm;
}

struct U128 {
    uint64_t hi, lo;
};

inline U128 mul64(uint64_t a, uint64_t b) {
#ifdef __SIZEOF_INT128__
    const unsigned __int128 p = static_cast<unsigned __int128>(a) * b;
    return {static_cast<uint64_t>(p >> 64), static_cast<uint64_t>(p)};
#else
    const uint64_t a_lo = a & 0xFFFFFFFFu, a_hi = a >> 32;
    const uint64_t b_lo = b & 0xFFFFFFFFu, b_hi = b >> 32;
    const uint64_t p0 = a_lo * b_lo;
    const uint64_t p1 = a_lo * b_hi;
    const uint64_t p2 = a_hi * b_lo;
    const uint64_t p3 = a_hi * b_hi;
    const uint64_t mid = (p0 >> 32) + (p1 & 0xFFFFFFFFu) + (p2 & 0xFFFFFFFFu);
    return {p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32), (p0 & 0xFFFFFFFFu) | (mid << 32)};
#endif
}

inline bool u128_lt(U128 x, U128 y) { return x.hi != y.hi ? x.hi < y.hi : x.lo < y.lo; }
inline bool u128_le(U128 x, U128 y) { return x.hi != y.hi ? x.hi < y.hi : x.lo <= y.lo; }

} // namespace wrpll_detail

// Within the budget the largest reference times VCO wins (the most n2 / r2^2), outside it the smallest deviation;
// false: no divider within the VCO and reference limits
inline bool wrpll(uint32_t pixel_hz, Wrpll& o) {
    using namespace wrpll_tables;
    o = {};
    const uint64_t lc = uint64_t{kWrpllLcMhz} * 1000000;
    const uint64_t budget = wrpll_detail::budget(pixel_hz);
    if (!pixel_hz) return false;
    if (uint64_t{pixel_hz} * 5 == lc) { // the LCPLL itself, without division
        o.n2 = 2, o.r2 = 2, o.p = 1;
    } else {
        bool best_in = false;
        uint64_t best_err = 0, best_den = 1; // deviation best_err / best_den of 5 x pixel_hz * p * r2
        for (uint32_t r2 = 1; kWrpllRefMinMhz * r2 <= 2 * kWrpllLcMhz; ++r2) {
            if (kWrpllRefMaxMhz * r2 <= 2 * kWrpllLcMhz) continue;
            for (uint32_t n2 = 1; n2 * kWrpllLcMhz <= kWrpllVcoMaxMhz * r2; ++n2) {
                if (n2 * kWrpllLcMhz <= kWrpllVcoMinMhz * r2) continue;
                for (uint32_t p = kWrpllPMin; p <= kWrpllPMax; p += kWrpllPInc) {
                    const uint64_t want = uint64_t{pixel_hz} * 5 * p * r2, got = lc * n2;
                    const uint64_t err = want > got ? want - got : got - want;
                    const bool in = wrpll_detail::u128_le(wrpll_detail::mul64(err, 1000000), wrpll_detail::mul64(want, budget));
                    bool take = !o.p;
                    if (!take && in) take = !best_in || uint64_t{n2} * o.r2 * o.r2 > uint64_t{o.n2} * r2 * r2;
                    else if (!take && !best_in) take = wrpll_detail::u128_lt(wrpll_detail::mul64(err, best_den), wrpll_detail::mul64(best_err, want));
                    if (take) o.n2 = n2, o.r2 = r2, o.p = p, best_in = in, best_err = err, best_den = want;
                }
            }
        }
        if (!o.p) return false;
    }
    // ppm = err * 10^6 / want in two steps of 1000: want and err < 2^48, so no 128 bit division (libgcc)
    const uint64_t want = uint64_t{pixel_hz} * 5 * o.p * o.r2, got = lc * o.n2, err = (want > got ? want - got : got - want) * 1000;
    o.ppm = static_cast<uint32_t>(err / want * 1000 + err % want * 1000 / want);
    o.ctl = 1u << 31 | 3u << 28 | o.n2 << 16 | o.p << 8 | o.r2; // enabled, LCPLL 2700 reference
    return true;
}

} // namespace fb::intel
