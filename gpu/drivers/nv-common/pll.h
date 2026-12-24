// NVIDIA NV30 to Fermi PLLs: VBIOS limits, NV04 two-stage and GT215 fractional coefficient search, programming
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-common/bios.h"

namespace fb::nv {

inline constexpr uint32_t kPllCore = 0x01, kPllShader = 0x02, kPllMemory = 0x04, kPllVdec = 0x05;
inline constexpr uint32_t kPllVpll0 = 0x80, kPllVpll1 = 0x81;

struct PllVco {
    uint32_t min = 0, max = 0, in_min = 0, in_max = 0; // kHz
    uint8_t min_m = 0, max_m = 0, min_n = 0, max_n = 0;
};

// nvbios_pll: vco2 is set by the two-stage table versions 0x20/0x21/0x30 only.
struct PllLimits {
    uint32_t type = 0, reg = 0, refclk = 0; // kHz
    PllVco vco1, vco2;
    uint8_t min_p = 0, max_p = 0, max_p_usable = 0, bias_p = 0;
};

struct PllCoef {
    int n = 0, fn = 0, m = 0, p = 0;   // single stage / GT215
    int n2 = 1, m2 = 1;                // second stage of the NV04 two-stage PLL
};

// `id` is a PLL type (< 0x100) or a register address as used by VBIOS scripts.
bool pll_limits(const Bios& b, PllMap map, uint32_t id, uint32_t crystal, PllLimits& out);
// gt215_pll_calc() with fractional N; false when no coefficient fits.
bool pll_calc_gt215(const PllLimits& l, uint32_t khz, PllCoef& c);
// nv04_pll_calc(): single or two-stage search; returns the achieved clock in kHz, 0 on failure.
uint32_t pll_calc_nv04(const PllLimits& l, uint8_t bios_chip, uint8_t bios_major, uint32_t khz, PllCoef& c);

// Per-generation PLL programming (devinit pll_set) for ChipOps::pll_prog.
bool pll_prog_nv04(Gpu& g, const Bios& b, const PllLimits& l, uint32_t khz);
bool pll_prog_nv50(Gpu& g, const Bios& b, const PllLimits& l, uint32_t khz);
bool pll_prog_gt215(Gpu& g, const Bios& b, const PllLimits& l, uint32_t khz);
bool pll_prog_gf100(Gpu& g, const Bios& b, const PllLimits& l, uint32_t khz);

// VBIOS limits lookup plus ChipOps::pll_prog.
bool pll_set(Gpu& g, const Bios& b, uint32_t id, uint32_t khz);

} // namespace fb::nv
