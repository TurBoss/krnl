// Calendar arithmetic of the kernel, the HAL and the servers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

// Howard Hinnant's civil-from-days inverse: UTC (Y, M, D, hh, mm, ss) -> Unix epoch seconds.
inline uint64_t civil_to_unix(uint32_t y, uint32_t m, uint32_t d,
                              uint32_t hh, uint32_t mm, uint32_t ss) {
    if (y < 1970u || m < 1u || m > 12u || d < 1u || d > 31u) return 0u;
    int64_t yr = static_cast<int64_t>(y) - (m <= 2u ? 1 : 0);
    const int64_t era = (yr >= 0 ? yr : yr - 399) / 400;
    const uint32_t yoe = static_cast<uint32_t>(yr - era * 400);
    const uint32_t doy = (153u * (m + (m > 2u ? static_cast<uint32_t>(-3) : 9u)) + 2u) / 5u + d - 1u;
    const uint32_t doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    const int64_t days = era * 146097 + static_cast<int64_t>(doe) - 719468;
    if (days < 0) return 0u;
    return static_cast<uint64_t>(days) * 86400ULL +
           static_cast<uint64_t>(hh) * 3600ULL +
           static_cast<uint64_t>(mm) * 60ULL +
           static_cast<uint64_t>(ss);
}

} // namespace abi
