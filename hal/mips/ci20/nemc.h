// Ingenic JZ4780: external bus timing (NEMC)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "soc.h"

namespace ci20 {

constexpr uint32_t kNemcBase = 0x13410000u;
constexpr uint32_t kSmcrSmt = 1u << 0, kSmcrBwMask = 3u << 6;                    // drivers/memory/jz4780-nemc.c:27-40

// Bus cycles of a time; tBP and tAW take the steps of drivers/memory/jz4780-nemc.c:168-185.
inline uint32_t nemc_cycles(uint32_t ns, uint32_t period_ps, uint32_t max, bool stepped) {
    uint32_t c = (ns * 1000u + period_ps - 1u) / period_ps;
    if (stepped) c = c <= 10u ? c : c <= 12u ? 11u : c <= 15u ? 12u : c <= 20u ? 13u : c <= 25u ? 14u : 15u;
    return c < max ? c : max;
}

struct NemcTiming {
    uint32_t tas, tah, tbp, taw, strv; // ns, as the ingenic,nemc-* properties
};

// SMCR of chip selects 1 to 6 for a static 8-bit bus, drivers/memory/jz4780-nemc.c:155-260
inline void nemc_timing(uint32_t cs, const NemcTiming& t, uint32_t bus_hz) {
    const uint32_t reg = kNemcBase + 0x14u + (cs - 1u) * 4u, ps = static_cast<uint32_t>(1'000'000'000'000ull / bus_hz);
    uint32_t smcr = reg_r(reg) & ~(kSmcrSmt | kSmcrBwMask) & 0xFFu;
    smcr |= nemc_cycles(t.tas, ps, 15u, false) << 8 | nemc_cycles(t.tah, ps, 15u, false) << 12;
    smcr |= nemc_cycles(t.tbp, ps, 15u, true) << 16 | nemc_cycles(t.taw, ps, 15u, true) << 20;
    smcr |= nemc_cycles(t.strv, ps, 63u, false) << 24;
    reg_w(reg, smcr);
}

} // namespace ci20
