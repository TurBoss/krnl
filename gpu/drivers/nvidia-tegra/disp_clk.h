// NVIDIA Tegra20/30 display clocks: PLL_D/PLL_D2, DC and HDMI clock sources, I2C module clock
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nvidia-tegra/soc.h"

namespace fb::tegra::clk {

// CAR registers (Linux drivers/clk/tegra/clk.h:13-40, clk-tegra30.c:23-69, clk-tegra-periph.c:57-79)
constexpr uint32_t kOscCtrl = 0x50, kPllpBase = 0xa0;
constexpr uint32_t kPlldBase = 0xd0, kPlldMisc = 0xdc, kPlld2Base = 0x4b8, kPlld2Misc = 0x4bc;
constexpr uint32_t kSrcDisp1 = 0x138, kSrcDisp2 = 0x13c, kSrcHdmi = 0x18c;

constexpr uint32_t kPllBypass = 1u << 31, kPllEnable = 1u << 30, kPllLock = 1u << 27;
constexpr uint32_t kPllMiscLockEnable = 1u << 22; // PLLDU_MISC_LOCK_ENABLE

// Clock source parents of DISP1/DISP2/HDMI
enum class Parent : uint8_t { kPllP, kPllM, kPllD, kPllA, kPllC, kPllD2, kClkM, kUnknown };

struct PllCfg {
    uint32_t m = 0, n = 0, p = 0, cpcon = 0; // p as log2 of the post divider
    uint32_t hz = 0;                        // resulting output
};

// Clock enable and reset state of a CAR peripheral (banks L, H, U, V, W)
bool clk_enabled(const Soc& s, uint32_t clk);
bool rst_asserted(const Soc& s, uint32_t clk);

// PLL reference (oscillator divided by PLL_REF_DIV) and PLL_P output, 0 if unknown
uint32_t ref_hz(const Soc& s);
uint32_t pll_p_hz(const Soc& s);

// Linux clk-pll.c table lookup, then _calc_rate (VCO raised to >= 200 * cfreq for 0.5% accuracy)
bool pll_d_calc(Chip chip, uint32_t ref, uint32_t hz, PllCfg& out);

// The display PLL used for HDMI: PLL_D on Tegra20, PLL_D2 on Tegra30 (Linux DT "parent" clock of the HDMI node)
Parent hdmi_pll(const Soc& s);
uint32_t pll_base(Parent p);
// Programs and locks the PLL (disabled while its dividers change, as Linux _program_pll)
bool pll_set(const Soc& s, Parent pll, const PllCfg& cfg);

Parent source_parent(const Soc& s, uint32_t src_reg);
// Rate of a parent as the hardware is programmed (pll_p, pll_d_out0, pll_d2_out0, clk_m), 0 if not known
uint32_t parent_hz(const Soc& s, Parent p);
// Switches a clock source mux; the current parent is started first if it is a stopped display PLL, since the mux only
// switches with both parents running (Ouya hang at the first HDMI modeset under Linux 7.3)
bool source_set(const Soc& s, uint32_t src_reg, Parent p, uint32_t div_x2, bool has_div);

// DC pixel clock and HDMI module clock from the HDMI PLL as Linux tegra_dc_set_clock_rate / tegra_hdmi_encoder_enable:
// PLL = 2 * pclk (out0 is PLL / 2), DC mux on out0 without divider, HDMI 7.1 divider rounded up; returns the HDMI rate
uint32_t hdmi_clocks_set(const Soc& s, uint32_t head, uint32_t pclk_hz);

// I2C module clock: PLL_P with the 16-bit divider rounded up (Linux clk-tegra-periph.c I2C()), rate in Hz
bool i2c_clk_set(const Soc& s, uint32_t src_reg, uint32_t hz);

} // namespace fb::tegra::clk
