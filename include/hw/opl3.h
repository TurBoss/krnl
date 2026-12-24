// Yamaha YM3812 (OPL2) and YMF262 (OPL3), for drivers and device models
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

// Ports from the base on: the address (read: the status) and the data of each bank
inline constexpr uint16_t kAdLibBase = 0x388, kOplPorts = 4;

enum OplReg : uint8_t { kOplTest = 0x01, kOplTimer1 = 0x02, kOplTimer2 = 0x03, kOplTimerControl = 0x04 }; // in the first bank
inline constexpr uint8_t kOplTimer1Start = 0x01, kOplTimer2Start = 0x02, kOplTimer2Mask = 0x20, kOplTimer1Mask = 0x40, kOplTimerReset = 0x80;
inline constexpr uint8_t kOplStatusIrq = 0x80, kOplStatusTimer1 = 0x40, kOplStatusTimer2 = 0x20;
inline constexpr uint32_t kOplTimer1Us = 80, kOplTimer2Us = 320; // a step of the timers

} // namespace hw
