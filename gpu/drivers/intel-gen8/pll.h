// Intel Gen8 to Gen11 display PLL dividers, pure arithmetic for the host test
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::gen8 {

// SKL vol 12 HDMI and DVI DPLL Programming: AFE clock = DCO / (P0 * P1 * P2), 24 MHz reference
struct SklWrpll {
    uint32_t central_mhz = 0; // 8400, 9000 or 9600
    uint64_t dco_khz = 0;
    uint32_t p0 = 0, p1 = 0, p2 = 0;
    uint32_t cfgcr1 = 0, cfgcr2 = 0; // DPLL_CFGCR1 and DPLL_CFGCR2 (SKL vol 2c)
};

// false: no divider meets +1% / -6% of a central frequency
bool skl_wrpll(uint32_t symbol_khz, SklWrpll& out);

} // namespace fb::gen8
