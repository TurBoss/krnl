// Host test of the HSW/BDW WRPLL divider search: reference dividers of Linux 7.3 hsw_ddi_calculate_wrpll()
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-common/wrpll.h"
#include <cstdio>

static unsigned errors;
#define CHECK(c) ((c) ? (void)0 : (void)(++errors, printf("%s:%d: %s\n", __FILE__, __LINE__, #c)))

using fb::intel::Wrpll;
using fb::intel::wrpll;

int main() {
    // pixel Hz, n2, r2, p; 268.5 MHz has a 5000 ppm budget, 106.5 MHz the default one
    static constexpr uint32_t kRef[][4] = {{25175000, 40, 33, 26}, {74250000, 22, 16, 10}, {148500000, 33, 20, 6},
                                           {297000000, 22, 20, 2}, {268500000, 94, 95, 2}, {106500000, 30, 19, 8},
                                           {540000000, 2, 2, 1}};
    for (const auto& r : kRef) {
        Wrpll w;
        CHECK(wrpll(r[0], w) && w.n2 == r[1] && w.r2 == r[2] && w.p == r[3]);
        CHECK(w.ctl == (1u << 31 | 3u << 28 | r[1] << 16 | r[3] << 8 | r[2]));
    }
    Wrpll w;
    CHECK(wrpll(148500000, w) && w.ppm == 0 && !wrpll(0, w));
    for (uint32_t khz = 25000; khz <= 300000; khz += 997) { // the limits of vol 2c WRPLL_CTL and the budget search
        CHECK(wrpll(khz * 1000, w) && w.p % 2 == 0 && w.p >= 2 && w.p <= 64);
        CHECK(48 * w.r2 <= 5400 && 400 * w.r2 > 5400 && 2700 * w.n2 > 2400 * w.r2 && 2700 * w.n2 <= 4800 * w.r2);
    }
    printf("pll: %s, %u errors\n", errors ? "FAIL" : "ok", errors);
    return errors != 0;
}
