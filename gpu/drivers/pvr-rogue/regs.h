// PowerVR Rogue register and identification constants
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/pvr-rogue/device_info.h"
#include <stdint.h>

namespace pvr::rogue {

// Default GPU register aperture on JH7110 (VisionFive 2).
constexpr uint32_t kMmioSize = 0x100000u;
constexpr uint32_t kIrq = 82;

// PBVNC identification registers: two 32-bit little-endian words.
constexpr uint32_t kPbvncLo = 0x20u;
constexpr uint32_t kPbvncHi = 0x24u;

// Default JH7110 BXE-4-32 product: B=36, V=50, N=54, C=182.
constexpr uint32_t kBvncB = 36;
constexpr uint32_t kBvncV = 50;
constexpr uint32_t kBvncN = 54;
constexpr uint32_t kBvncC = 182;
constexpr uint64_t kExpectedBvnc = bvnc_pack(kBvncB, kBvncV, kBvncN, kBvncC);
static_assert(kExpectedBvnc == 0x00240032003600B6ULL);

// Additional B-Series and A-Series Rogue BVNCs.
constexpr uint64_t kBvncBxe2_32   = bvnc_pack(36, 29,  52, 182);
constexpr uint64_t kBvncBxe4_32   = kExpectedBvnc;
constexpr uint64_t kBvncBxm4_64   = bvnc_pack(36, 52, 104, 182);
constexpr uint64_t kBvncBxm4_64V2 = bvnc_pack(36, 56, 104, 183);
constexpr uint64_t kBvncBxs4_64   = bvnc_pack(36, 53, 104, 796);
constexpr uint64_t kBvncAxe1_16M  = bvnc_pack(33, 15,  11,   3);

constexpr uint64_t bvnc_from_id(uint32_t lo, uint32_t hi) {
    return (uint64_t{hi} << 32) | lo;
}

} // namespace pvr::rogue
