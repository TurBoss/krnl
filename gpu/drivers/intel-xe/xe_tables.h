// Intel DG1 forcewake, MOCS, DDI, CDCLK, DPLL, PHY and LRC tables (generated from Linux i915)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Source: Linux 7.2.10:
//   drivers/gpu/drm/i915/intel_uncore.c:1361 __gen12_fw_ranges
//   drivers/gpu/drm/i915/intel_uncore.c:1053 gen12_shadowed_regs
//   drivers/gpu/drm/i915/gt/intel_mocs.c:318 dg1_mocs_table
//   drivers/gpu/drm/i915/display/intel_ddi_buf_trans.c:462 _icl_combo_phy_trans_hdmi
//   drivers/gpu/drm/i915/display/intel_ddi_buf_trans.c:555 _dg1_combo_phy_trans_dp_rbr_hbr
//   drivers/gpu/drm/i915/display/intel_ddi_buf_trans.c:574 _dg1_combo_phy_trans_dp_hbr2_hbr3
//   drivers/gpu/drm/i915/display/intel_cdclk.c:1348 icl_cdclk_table
//   drivers/gpu/drm/i915/display/intel_dpll_mgr.c:2646 icl_dp_combo_pll_24MHz_values
//   drivers/gpu/drm/i915/display/intel_dpll_mgr.c:2675 icl_dp_combo_pll_19_2MHz_values
//   drivers/gpu/drm/i915/display/intel_combo_phy.c:34 icl_procmon_values
//   drivers/gpu/drm/i915/gt/intel_lrc.c:227 gen12_xcs_offsets
// Regenerate with gpu/drivers/intel-xe/gen/xegen.cc; do not edit.
//
// Copyright © 2006-2016 Intel Corporation
// Copyright © 2006-2017 Intel Corporation
// Copyright © 2013 Intel Corporation
// Copyright © 2014 Intel Corporation
// Copyright © 2015 Intel Corporation
// Copyright © 2018 Intel Corporation
// Copyright © 2020 Intel Corporation
//
// Permission is hereby granted, free of charge, to any person obtaining a
// copy of this software and associated documentation files (the "Software"),
// to deal in the Software without restriction, including without limitation
// the rights to use, copy, modify, merge, publish, distribute, sublicense,
// and/or sell copies of the Software, and to permit persons to whom the
// Software is furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice (including the next
// paragraph) shall be included in all copies or substantial portions of the
// Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
// THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
// FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
// IN THE SOFTWARE.

#pragma once

#include <stdint.h>

namespace fb::xe::tables {

inline constexpr uint32_t kFwRender = 1u << 0, kFwGt = 1u << 1, kFwVdbox0 = 1u << 2, kFwVdbox2 = 1u << 3,
                          kFwVebox0 = 1u << 4;

struct FwRange { uint32_t start, end, domains; };
struct MmioRange { uint32_t start, end; };
struct MocsEntry { uint32_t index, control, l3cc; };
struct ComboBufTrans { uint8_t dw2_swing_sel, dw7_n_scalar, dw4_cursor_coeff, dw4_post_cursor_2, dw4_post_cursor_1; };
struct CdclkVals { uint32_t refclk, cdclk; uint32_t divider, ratio; };
struct ComboPll { uint32_t clock, dco_integer, dco_fraction, pdiv, kdiv, qdiv_mode, qdiv_ratio; };
struct Procmon { uint32_t dw1, dw9, dw10; };

// Gen12 forcewake domains per MMIO range (__gen12_fw_ranges).
inline constexpr FwRange kFwRanges[] = {
    {0x0, 0x1fff, 0},
    {0x2000, 0x26ff, kFwRender},
    {0x2700, 0x27ff, kFwGt},
    {0x2800, 0x2aff, kFwRender},
    {0x2b00, 0x2fff, kFwGt},
    {0x3000, 0x3fff, kFwRender},
    {0x4000, 0x51ff, kFwGt},
    {0x5200, 0x7fff, kFwRender},
    {0x8000, 0x813f, kFwGt},
    {0x8140, 0x815f, kFwRender},
    {0x8160, 0x81ff, 0},
    {0x8200, 0x82ff, kFwGt},
    {0x8300, 0x84ff, kFwRender},
    {0x8500, 0x94cf, kFwGt},
    {0x94d0, 0x955f, kFwRender},
    {0x9560, 0x97ff, 0},
    {0x9800, 0xafff, kFwGt},
    {0xb000, 0xb3ff, kFwRender},
    {0xb400, 0xcfff, kFwGt},
    {0xd000, 0xd7ff, 0},
    {0xd800, 0xd8ff, kFwRender},
    {0xd900, 0xdbff, kFwGt},
    {0xdc00, 0xefff, kFwRender},
    {0xf000, 0x147ff, kFwGt},
    {0x14800, 0x1ffff, kFwRender},
    {0x20000, 0x20fff, kFwVdbox0},
    {0x21000, 0x21fff, kFwVdbox2},
    {0x22000, 0x23fff, kFwGt},
    {0x24000, 0x2417f, 0},
    {0x24180, 0x249ff, kFwGt},
    {0x24a00, 0x251ff, kFwRender},
    {0x25200, 0x255ff, kFwGt},
    {0x25600, 0x2567f, kFwVdbox0},
    {0x25680, 0x259ff, kFwVdbox2},
    {0x25a00, 0x25a7f, kFwVdbox0},
    {0x25a80, 0x2ffff, kFwVdbox2},
    {0x30000, 0x3ffff, kFwGt},
    {0x40000, 0x1bffff, 0},
    {0x1c0000, 0x1c3fff, kFwVdbox0},
    {0x1c4000, 0x1c7fff, 0},
    {0x1c8000, 0x1cbfff, kFwVebox0},
    {0x1cc000, 0x1cffff, kFwVdbox0},
    {0x1d0000, 0x1d3fff, kFwVdbox2},
};

// Gen12 shadowed registers: written without forcewake (gen12_shadowed_regs).
inline constexpr MmioRange kShadowedRegs[] = {
    {0x2030, 0x2030},
    {0x2510, 0x2550},
    {0xa008, 0xa00c},
    {0xa188, 0xa188},
    {0xa278, 0xa278},
    {0xa540, 0xa56c},
    {0xc4c8, 0xc4c8},
    {0xc4d4, 0xc4d4},
    {0xc600, 0xc600},
    {0x22030, 0x22030},
    {0x22510, 0x22550},
    {0x1c0030, 0x1c0030},
    {0x1c0510, 0x1c0550},
    {0x1c4030, 0x1c4030},
    {0x1c4510, 0x1c4550},
    {0x1c8030, 0x1c8030},
    {0x1c8510, 0x1c8550},
    {0x1d0030, 0x1d0030},
    {0x1d0510, 0x1d0550},
    {0x1d4030, 0x1d4030},
    {0x1d4510, 0x1d4550},
    {0x1d8030, 0x1d8030},
    {0x1d8510, 0x1d8550},
    {0x1e0030, 0x1e0030},
    {0x1e0510, 0x1e0550},
    {0x1e4030, 0x1e4030},
    {0x1e4510, 0x1e4550},
    {0x1e8030, 0x1e8030},
    {0x1e8510, 0x1e8550},
    {0x1f0030, 0x1f0030},
    {0x1f0510, 0x1f0550},
    {0x1f4030, 0x1f4030},
    {0x1f4510, 0x1f4550},
    {0x1f8030, 0x1f8030},
    {0x1f8510, 0x1f8550},
};

// DG1 MOCS entries {index, control (LE), l3cc} (dg1_mocs_table).
inline constexpr MocsEntry kDg1Mocs[] = {
    {1, 0x00000000, 0x0010},
    {5, 0x00000000, 0x0030},
    {6, 0x00000000, 0x0033},
    {7, 0x00000000, 0x0037},
    {8, 0x00000000, 0x003f},
    {48, 0x00000000, 0x0030},
    {49, 0x00000000, 0x0010},
    {60, 0x00000000, 0x0010},
    {61, 0x00000000, 0x0010},
    {62, 0x00000000, 0x0010},
    {63, 0x00000000, 0x0010},
};

// Combo PHY HDMI levels, used by DG1 (_icl_combo_phy_trans_hdmi).
inline constexpr ComboBufTrans kHdmiTrans[] = {
    {0x0a, 0x60, 0x3f, 0x00, 0x00},
    {0x0b, 0x73, 0x36, 0x00, 0x09},
    {0x06, 0x7f, 0x31, 0x00, 0x0e},
    {0x0b, 0x73, 0x3f, 0x00, 0x00},
    {0x06, 0x7f, 0x37, 0x00, 0x08},
    {0x06, 0x7f, 0x3f, 0x00, 0x00},
    {0x06, 0x7f, 0x35, 0x00, 0x0a},
};

inline constexpr uint32_t kHdmiTransDefault = 6; // hdmi_default_entry

// DG1 DP levels up to HBR (_dg1_combo_phy_trans_dp_rbr_hbr).
inline constexpr ComboBufTrans kDpTransRbrHbr[] = {
    {0x0a, 0x32, 0x3f, 0x00, 0x00},
    {0x0a, 0x48, 0x35, 0x00, 0x0a},
    {0x0c, 0x63, 0x2f, 0x00, 0x10},
    {0x06, 0x7f, 0x2c, 0x00, 0x13},
    {0x0a, 0x43, 0x3f, 0x00, 0x00},
    {0x0c, 0x60, 0x36, 0x00, 0x09},
    {0x06, 0x7f, 0x30, 0x00, 0x0f},
    {0x0c, 0x60, 0x3f, 0x00, 0x00},
    {0x06, 0x7f, 0x37, 0x00, 0x08},
    {0x06, 0x7f, 0x3f, 0x00, 0x00},
};

// DG1 DP levels for HBR2/HBR3 (_dg1_combo_phy_trans_dp_hbr2_hbr3).
inline constexpr ComboBufTrans kDpTransHbr2Hbr3[] = {
    {0x0a, 0x32, 0x3f, 0x00, 0x00},
    {0x0a, 0x48, 0x35, 0x00, 0x0a},
    {0x0c, 0x63, 0x2f, 0x00, 0x10},
    {0x06, 0x7f, 0x2c, 0x00, 0x13},
    {0x0a, 0x43, 0x3f, 0x00, 0x00},
    {0x0c, 0x60, 0x36, 0x00, 0x09},
    {0x06, 0x7f, 0x30, 0x00, 0x0f},
    {0x0c, 0x58, 0x3f, 0x00, 0x00},
    {0x06, 0x7f, 0x35, 0x00, 0x0a},
    {0x06, 0x7f, 0x3f, 0x00, 0x00},
};

// CDCLK PLL ratios per reference clock (icl_cdclk_table, used for display version 12).
inline constexpr CdclkVals kCdclkTable[] = {
    {19200, 172800, 0, 18},
    {19200, 192000, 0, 20},
    {19200, 307200, 0, 32},
    {19200, 326400, 0, 68},
    {19200, 556800, 0, 58},
    {19200, 652800, 0, 68},
    {24000, 180000, 0, 15},
    {24000, 192000, 0, 16},
    {24000, 312000, 0, 26},
    {24000, 324000, 0, 54},
    {24000, 552000, 0, 46},
    {24000, 648000, 0, 54},
    {38400, 172800, 0, 9},
    {38400, 192000, 0, 10},
    {38400, 307200, 0, 16},
    {38400, 326400, 0, 34},
    {38400, 556800, 0, 29},
    {38400, 652800, 0, 34},
};

// DP link rates for the combo PLL (icl_dp_combo_pll_24MHz_values), register field values.
inline constexpr ComboPll kDpComboPll24[] = {
    {540000, 0x151, 0x4000, 2, 1, 0, 0},
    {270000, 0x151, 0x4000, 2, 2, 0, 0},
    {162000, 0x151, 0x4000, 4, 2, 0, 0},
    {324000, 0x151, 0x4000, 4, 1, 0, 0},
    {216000, 0x168, 0x0, 1, 2, 1, 2},
    {432000, 0x168, 0x0, 1, 2, 0, 0},
    {648000, 0x195, 0x0, 2, 1, 0, 0},
    {810000, 0x151, 0x4000, 1, 1, 0, 0},
};

// DP link rates for the combo PLL (icl_dp_combo_pll_19_2MHz_values), register field values.
inline constexpr ComboPll kDpComboPll192[] = {
    {540000, 0x1a5, 0x7000, 2, 1, 0, 0},
    {270000, 0x1a5, 0x7000, 2, 2, 0, 0},
    {162000, 0x1a5, 0x7000, 4, 2, 0, 0},
    {324000, 0x1a5, 0x7000, 4, 1, 0, 0},
    {216000, 0x1c2, 0x0, 1, 2, 1, 2},
    {432000, 0x1c2, 0x0, 1, 2, 0, 0},
    {648000, 0x1fa, 0x2000, 2, 1, 0, 0},
    {810000, 0x1a5, 0x7000, 1, 1, 0, 0},
};

// Combo PHY procmon reference values {dw1, dw9, dw10} by PROCMON_* index (icl_procmon_values).
inline constexpr Procmon kProcmon[] = {
    {0x00000000, 0x62ab67bb, 0x51914f96}, // PROCMON_0_85V_DOT_0
    {0x00000000, 0x86e172c7, 0x77ca5eab}, // PROCMON_0_95V_DOT_0
    {0x00000000, 0x93f87fe1, 0x8ae871c5}, // PROCMON_0_95V_DOT_1
    {0x00000000, 0x98fa82dd, 0x89e46dc1}, // PROCMON_1_05V_DOT_0
    {0x00440000, 0x9a00ab25, 0x8ae38ff1}, // PROCMON_1_05V_DOT_1
};

// Gen12 xCS context image layout bytes for set_offsets() (gen12_xcs_offsets).
inline constexpr uint8_t kGen12XcsOffsets[] = {
    0x81, 0x4d, 0x81, 0x11, 0x0d, 0x0c, 0x0e, 0x0f, 0x5a, 0x50, 0x44, 0x70,
    0x71, 0x72, 0x60, 0x81, 0x2d, 0x85, 0x49, 0x81, 0x6a, 0x81, 0x23, 0x81,
    0x22, 0x81, 0x21, 0x81, 0x20, 0x81, 0x1f, 0x81, 0x1e, 0x81, 0x1d, 0x81,
    0x1c, 0x00,
};

} // namespace fb::xe::tables
