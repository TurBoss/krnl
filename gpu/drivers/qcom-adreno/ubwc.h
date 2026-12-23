// Qualcomm Adreno 7xx UBWC (bandwidth compression) mode registers from the SoC's UBWC parameters
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "drivers/qcom-adreno/platform.h"

// Field derivation as Linux a6xx_set_ubwc_config() with include/linux/soc/qcom/ubwc.h; the a7xx GPU accepts
// highest bank bits from 13 up, split into a two bit low and a one bit high part.
namespace fb::adreno::ubwc {

constexpr uint32_t kVersion1_0 = 0x10000000u, kVersion3_0 = 0x30000000u, kVersion3_1 = 0x30010000u,
                   kVersion4_0 = 0x40000000u;

struct Regs {
    uint32_t rb_nc_mode, tpl1_nc_mode, sp_nc_mode, gras_nc_mode, uche_mode, rbbm_nc_mode;
};

constexpr bool valid(const Ubwc& u) { return u.version && u.highest_bank_bit >= 13 && u.highest_bank_bit <= 20; }

constexpr Regs regs(const Ubwc& u) {
    const uint32_t hbb = u.highest_bank_bit - 13, hbb_lo = hbb & 3u, hbb_hi = (hbb >> 2) & 1u;
    const uint32_t mode = u.version == kVersion1_0, min_acc_64b = u.version == kVersion1_0;
    const uint32_t lvl2_dis = u.version != kVersion1_0 && !u.level2_swizzle;
    const uint32_t amsbc = u.version >= kVersion3_0, rgb565_pred = u.version >= kVersion4_0;
    const uint32_t uav_flag_prd_inv = 2; // a650 family and later
    Regs r{};
    r.rb_nc_mode = lvl2_dis << 12 | rgb565_pred << 11 | hbb_hi << 10 | amsbc << 4 | min_acc_64b << 3 | hbb_lo << 1 |
                   mode;
    r.tpl1_nc_mode = lvl2_dis << 6 | hbb_hi << 4 | min_acc_64b << 3 | hbb_lo << 1 | mode;
    r.sp_nc_mode = lvl2_dis << 12 | hbb_hi << 10 | uav_flag_prd_inv << 4 | min_acc_64b << 3 | hbb_lo << 1 | mode;
    r.gras_nc_mode = hbb_lo << 5;
    r.uche_mode = min_acc_64b << 23 | hbb_lo << 21;
    r.rbbm_nc_mode = u.version >= kVersion3_1; // 8 channel macrotiling
    return r;
}

} // namespace fb::adreno::ubwc
