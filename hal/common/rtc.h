// Shared calendar date-to-Unix-epoch conversion helpers for hardware RTCs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hal {

inline uint8_t bcd_to_bin(uint8_t v) {
    return static_cast<uint8_t>((v & 0x0Fu) + ((v >> 4) * 10u));
}

inline bool is_leap_year(uint32_t y) {
    return ((y % 4u) == 0u && (y % 100u) != 0u) || ((y % 400u) == 0u);
}

// Convert UTC calendar date (year >= 1970) to Unix epoch seconds (32-bit safe, no 64-bit div).
inline uint64_t ymd_to_epoch(uint32_t year, uint32_t month, uint32_t day,
                             uint32_t hour, uint32_t min, uint32_t sec) {
    if (year < 1970u || month < 1u || month > 12u || day < 1u || day > 31u) {
        return 1767225600ULL; // 2026-01-01 00:00:00 UTC fallback
    }
    static constexpr uint16_t kMonthDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    uint32_t days = 0;
    for (uint32_t y = 1970u; y < year; ++y) {
        days += is_leap_year(y) ? 366u : 365u;
    }
    for (uint32_t m = 1u; m < month; ++m) {
        days += kMonthDays[m - 1u];
        if (m == 2u && is_leap_year(year)) ++days;
    }
    days += (day - 1u);
    return static_cast<uint64_t>(days) * 86400ULL +
           static_cast<uint64_t>(hour) * 3600ULL +
           static_cast<uint64_t>(min) * 60ULL +
           static_cast<uint64_t>(sec);
}

} // namespace hal
