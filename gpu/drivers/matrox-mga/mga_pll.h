// matrox-mga: pixel PLL settings of the G200 family
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::mga {

// The PLL kinds of the G200 and its server variants (Linux mgag200 per-chip calculators)
enum class MgaPll : uint8_t { kG200, kSe00, kSe04, kWb, kEw3, kEv, kEh, kEh3, kEh5, kEr };

// The values of the M, N and P registers
struct MgaPllRegs {
    uint8_t m = 0, n = 0, p = 0;
};

constexpr uint32_t kMgaG200PclkMin = 50000, kMgaG200PclkMax = 230000; // kHz, without a BIOS PInS

// Registers for clock kHz within 0.5 % (VESA); ref_khz is the G200's reference clock, the others have fixed ones.
// False if no setting of the chip comes that close.
bool mga_pll_calc(MgaPll pll, uint32_t clock, uint32_t ref_khz, MgaPllRegs& out);
// Output clock in Hz of G200 PLL registers
uint64_t mga_g200_pll_hz(uint32_t ref_khz, uint8_t m, uint8_t n, uint8_t p);

} // namespace fb::mga
