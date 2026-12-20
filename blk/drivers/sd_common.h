// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Shared SD card CSD capacity decoding for SDHCI and Allwinner MMC hosts.
#pragma once

#include <stdint.h>

namespace blk {

// Decodes 512-byte sector count from standard SD CSD bits [127:96] (high), [95:64] (mid), [63:32] (low).
inline uint64_t sd_csd_sectors(uint32_t high, uint32_t mid, uint32_t low, bool block_addressed) {
    if (block_addressed) {
        if ((high >> 30) != 1u) return 0;
        const uint32_t size = ((mid & 63u) << 16) | (low >> 16);
        return (static_cast<uint64_t>(size) + 1ULL) << 10;
    }
    const uint32_t len = (mid >> 16) & 15u;
    const uint32_t mult = (low >> 15) & 7u;
    if ((high >> 30) != 0u || len < 9u || len > 11u) return 0;
    const uint32_t size = ((mid & 1023u) << 2) | (low >> 30);
    const uint64_t count = static_cast<uint64_t>(size + 1u) << (len - 9u + mult + 2u);
    return count <= (1ULL << 23) ? count : 0; // 32-bit byte address limit for SDSC
}

} // namespace blk
