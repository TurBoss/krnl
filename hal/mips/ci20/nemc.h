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

} // namespace ci20
