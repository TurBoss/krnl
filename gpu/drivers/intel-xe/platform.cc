// Intel Xe-LP and Xe2 platforms of the intel-xe driver: device IDs from the PRMs, otherwise by device ID range
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "xe.h"
#include "drivers/intel-common/devid.h"

namespace fb::xe {

namespace {

constexpr PlatformInfo kDg1{Platform::kDg1, "dg1", 12, true};
constexpr PlatformInfo kTgl{Platform::kTgl, "tgl", 12, false};
constexpr PlatformInfo kRkl{Platform::kRkl, "rkl", 12, false};
constexpr PlatformInfo kAdlS{Platform::kAdlS, "adl-s", 12, false};
constexpr PlatformInfo kAdlP{Platform::kAdlP, "adl-p", 13, false};
constexpr PlatformInfo kAdlN{Platform::kAdlN, "adl-n", 13, false};
constexpr PlatformInfo kRplS{Platform::kRplS, "rpl-s", 12, false};
constexpr PlatformInfo kRplP{Platform::kRplP, "rpl-p", 13, false};
constexpr PlatformInfo kBmg{Platform::kBmg, "bmg", 14, true};

// First match wins: IDs the PRMs list (DG1 and TGL vol 4 "SKUs and Device IDs", RKL vol 3), then platform ranges
// spanning the IDs of Linux 7.3 include/drm/intel/pciids.h (docs/intel-xe.md).
constexpr intel::IdRange<const PlatformInfo*> kIds[] = {
    {0x4905, 0x4905, &kDg1}, {0x4907, 0x4907, &kDg1},
    {0x9a40, 0x9a40, &kTgl}, {0x9a49, 0x9a49, &kTgl}, {0x9a60, 0x9a60, &kTgl}, {0x9a68, 0x9a68, &kTgl},
    {0x9a70, 0x9a70, &kTgl}, {0x9a78, 0x9a78, &kTgl},
    {0x4c81, 0x4c9e, &kRkl},
    {0xe212, 0xe212, &kBmg}, {0xe223, 0xe223, &kBmg},
    {0x4905, 0x4909, &kDg1},
    {0x9a40, 0x9af8, &kTgl},
    {0x4c80, 0x4c9e, &kRkl},
    {0x4680, 0x4693, &kAdlS},
    {0x4626, 0x462a, &kAdlP}, {0x46a0, 0x46c3, &kAdlP},
    {0x46d0, 0x46d4, &kAdlN},
    {0xa780, 0xa78b, &kRplS},
    {0xa720, 0xa721, &kRplP}, {0xa7a0, 0xa7ad, &kRplP},
};
static_assert(intel::ids_ok(kIds));

} // namespace

const PlatformInfo* platform_for(uint16_t device) { return intel::match_id(kIds, device); }

} // namespace fb::xe

namespace fb {
bool intel_xe_claims(uint16_t device) { return xe::platform_for(device) || xe::mtl_device(device); }
} // namespace fb
