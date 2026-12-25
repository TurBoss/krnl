// Ingenic JZ4780 LCD controller: kDevMapPlatformCall ops of the kPlatformIngenicLcdc device
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

// The clock registers are shared with the whole SoC, so the HAL alone writes them.
enum LcdcCall : uint32_t {
    kLcdcInfo = 1, // ret[0] = highest pixel clock in kHz the bus clock of the controller allows, 0 when it is not known
    // Pixel clock arg[0] in kHz; ret[0] = the clock in Hz it became. kErrBusy while the controller is enabled, kErrInval
    // for a clock the PLL does not reach within 0.5 %, kErrIo when the PLL does not lock: the clock is stopped then.
    kLcdcPixelClock = 2,
};

} // namespace abi
