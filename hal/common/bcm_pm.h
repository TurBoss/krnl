// BCM2835 / BCM2711 Power Manager (PM) Watchdog full reset
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hal::bcm {

inline constexpr uint32_t kPmRstc      = 0x1Cu;
inline constexpr uint32_t kPmWdog      = 0x24u;
inline constexpr uint32_t kPmPassword  = 0x5A000000u;
inline constexpr uint32_t kPmRstcReset = 0x20u;
inline constexpr uint32_t kPmRstcMask  = 0x30u;

inline void pm_watchdog_reset(uintptr_t pm_base, uint32_t ticks = 16u) {
    auto* rstc_reg = reinterpret_cast<volatile uint32_t*>(pm_base + kPmRstc);
    auto* wdog_reg = reinterpret_cast<volatile uint32_t*>(pm_base + kPmWdog);
    const uint32_t rstc = *rstc_reg;
    *wdog_reg = kPmPassword | (ticks & 0x000FFFFFu);
    *rstc_reg = kPmPassword | (rstc & ~kPmRstcMask) | kPmRstcReset;
}

} // namespace hal::bcm
