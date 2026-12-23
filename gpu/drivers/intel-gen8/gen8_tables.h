// Intel Gen8 to Gen11 display tables: BDW WRPLL divider limits and frequency budgets (generated from Linux i915)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Source: Linux 7.3.0:
//   drivers/gpu/drm/i915/display/intel_dpll_mgr.c:809 LC_FREQ .. VCO_MAX
//   drivers/gpu/drm/i915/display/intel_dpll_mgr.c:826 hsw_wrpll_get_budget_for_freq
// Regenerate with gpu/drivers/intel-gen8/gen/gen8gen.cc; do not edit.
//
// Copyright © 2006-2016 Intel Corporation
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
// FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
// DEALINGS IN THE SOFTWARE.

#pragma once

#include <stdint.h>

namespace fb::gen8::tables {

// MHz, the post divider in steps of 2
inline constexpr uint32_t kWrpllLcMhz = 2700;
inline constexpr uint32_t kWrpllPMin = 2;
inline constexpr uint32_t kWrpllPMax = 64;
inline constexpr uint32_t kWrpllPInc = 2;
inline constexpr uint32_t kWrpllRefMinMhz = 48;
inline constexpr uint32_t kWrpllRefMaxMhz = 400;
inline constexpr uint32_t kWrpllVcoMinMhz = 2400;
inline constexpr uint32_t kWrpllVcoMaxMhz = 4800;

// Allowed deviation in ppm of the pixel clocks listed, else kWrpllBudgetPpm
inline constexpr uint32_t kWrpllBudgetPpm = 1000;
struct WrpllBudget { uint32_t hz, ppm; };
inline constexpr WrpllBudget kWrpllBudgets[] = {
    {25175000, 0}, {25200000, 0}, {27000000, 0}, {27027000, 0},
    {37762500, 0}, {37800000, 0}, {40500000, 0}, {40541000, 0},
    {54000000, 0}, {54054000, 0}, {59341000, 0}, {59400000, 0},
    {72000000, 0}, {74176000, 0}, {74250000, 0}, {81000000, 0},
    {81081000, 0}, {89012000, 0}, {89100000, 0}, {108000000, 0},
    {108108000, 0}, {111264000, 0}, {111375000, 0}, {148352000, 0},
    {148500000, 0}, {162000000, 0}, {162162000, 0}, {222525000, 0},
    {222750000, 0}, {296703000, 0}, {297000000, 0}, {233500000, 1500},
    {245250000, 1500}, {247750000, 1500}, {253250000, 1500}, {298000000, 1500},
    {169128000, 2000}, {169500000, 2000}, {179500000, 2000}, {202000000, 2000},
    {256250000, 4000}, {262500000, 4000}, {270000000, 4000}, {272500000, 4000},
    {273750000, 4000}, {280750000, 4000}, {281250000, 4000}, {286000000, 4000},
    {291750000, 4000}, {267250000, 5000}, {268500000, 5000},
};

} // namespace fb::gen8::tables
