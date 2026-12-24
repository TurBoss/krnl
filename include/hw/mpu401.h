// Roland MPU-401 MIDI interface in its UART mode, for drivers and device models
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

inline constexpr uint16_t kMpuBase = 0x330, kMpuBase2 = 0x300;
inline constexpr uint16_t kMpuData = 0, kMpuStatus = 1, kMpuCommand = 1, kMpuPorts = 2;
inline constexpr uint8_t kMpuNoInput = 0x80, kMpuBusy = 0x40; // of the status
inline constexpr uint8_t kMpuUart = 0x3F, kMpuReset = 0xFF, kMpuAck = 0xFE;

} // namespace hw
