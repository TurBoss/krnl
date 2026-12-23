// CRC32C (Castagnoli) of file system metadata, four bytes at a time
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include <stddef.h>

namespace usr {

struct Crc32cTables {
    uint32_t t[4][256];
    constexpr Crc32cTables() : t{} {
        for (uint32_t i = 0; i < 256u; ++i) {
            uint32_t c = i;
            for (int b = 0; b < 8; ++b) c = (c >> 1) ^ (0x82F63B78u & (0u - (c & 1u)));
            t[0][i] = c;
        }
        for (uint32_t i = 0; i < 256u; ++i)
            for (int k = 1; k < 4; ++k) t[k][i] = (t[k - 1][i] >> 8) ^ t[0][t[k - 1][i] & 255u];
    }
};
inline constexpr Crc32cTables kCrc32c{};

// Without inversion before or after
inline uint32_t crc32c(uint32_t crc, const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    const auto& t = kCrc32c.t;
    for (; len >= 4u; len -= 4u, p += 4) {
        crc ^= abi::rd_le32(p);
        crc = t[3][crc & 255u] ^ t[2][crc >> 8 & 255u] ^ t[1][crc >> 16 & 255u] ^ t[0][crc >> 24];
    }
    for (; len; --len) crc = (crc >> 8) ^ t[0][(crc ^ *p++) & 255u];
    return crc;
}

} // namespace usr
