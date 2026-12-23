// Intel CHV/BSW DPIO PHY: IOSF sideband access and the display PLL of each pipe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// No public CHV document covers the PHY; addresses and sequences follow Linux 7.3 i915 (display/vlv_dpio_phy_regs.h,
// intel_dpll.c, vlv_iosf_sb.c).

#pragma once

#include "gen8.h"
#include "pll.h"

namespace fb::gen8 {

namespace dpio {

// PHY0 (ports B, C) serves pipes A and B on channels 0 and 1, PHY1 (port D) pipe C (intel_dpio_phy.c:687-713)
constexpr uint32_t phy_of(uint32_t pipe) { return pipe == 2 ? 1 : 0; }
constexpr uint32_t ch_of(uint32_t pipe) { return pipe == 1 ? 1 : 0; }

// Sideband addresses (vlv_dpio_phy_regs.h:11-14, 187-275)
constexpr uint32_t pll_dw(uint32_t ch, uint32_t dw) { return 0x8000 + ch * 0x180 + dw * 4; }
constexpr uint32_t cmn_dw(uint32_t cl, uint32_t dw) { return 0x8100 - cl * 0x80 + dw * 4; }
constexpr uint32_t cmn_dw13(uint32_t ch) { return ch ? cmn_dw(1, 0) : cmn_dw(0, 13); } // p1, p2 and lock status
constexpr uint32_t cmn_dw14(uint32_t ch) { return ch ? cmn_dw(1, 1) : cmn_dw(0, 14); } // DCLKP, AFC recalibration

// PLL_DW0 m2 integer, DW1 n and m1, DW2 m2 fraction, DW3 fraction enable and feed forward gain, DW6 loop filter,
// DW8 TDC target count, DW9 lock threshold (vlv_dpio_phy_regs.h:187-223)
constexpr uint32_t kM2Mask = 0xff, kNShift = 8, kNMask = 0xfu << 8, kM1Mask = 7, kM1DivBy2 = 0;
constexpr uint32_t kM2FracMask = 0x3fffff, kFracEnable = 1u << 16, kFeedFwdMask = 0xf;
constexpr uint32_t kTdcMask = 0x3ff, kLockThreshMask = 7u << 1, kLockCoarse = 1u << 0;
constexpr uint32_t kS1Shift = 21, kP1Shift = 13, kP1Mask = 7u << 13, kP2Shift = 8, kP2Mask = 0x1fu << 8, kKShift = 4;
constexpr uint32_t kPllLock = 1u << 0, kAfcRecal = 1u << 14, kDclkpEn = 1u << 13;
constexpr uint32_t loop_filter(uint32_t prop, uint32_t integ, uint32_t gain) { return gain << 16 | integ << 8 | prop; }

} // namespace dpio

// One IOSF sideband message (vlv_iosf_sb.c:88 vlv_sideband_rw); false on a timeout of the doorbell
bool iosf_read(const Device& d, uint32_t port, uint32_t addr, uint32_t& val);
bool iosf_write(const Device& d, uint32_t port, uint32_t addr, uint32_t val);
bool dpio_read(const Device& d, uint32_t phy, uint32_t addr, uint32_t& val);
bool dpio_write(const Device& d, uint32_t phy, uint32_t addr, uint32_t val);

// The dividers of the PLL of a pipe, false when the PLL is off or the sideband fails (intel_dpll.c:544)
bool chv_pll_read(const Device& d, uint32_t pipe, ChvDpll& out);
// Programs and enables the PLL of a pipe whose transcoder is off (intel_dpll.c:2010-2180); false if it does not lock
bool chv_pll_enable(const Device& d, uint32_t pipe, const ChvDpll& c, uint32_t pixel_multiplier);
// Stops the VCO and the clock to the display controller, the reference stays on (intel_dpll.c:2233)
bool chv_pll_disable(const Device& d, uint32_t pipe);

} // namespace fb::gen8
