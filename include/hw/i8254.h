// Intel 8254 interval timer of the PC, for drivers and device models
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

inline constexpr uint64_t kPitBaseHz = 1'193'182;
inline constexpr uint16_t kPitCh0 = 0x40, kPitCh1 = 0x41, kPitCh2 = 0x42, kPitCmd = 0x43;

// kPitCmd: channel in bits 6-7, access, mode in bits 1-3
inline constexpr uint8_t pit_channel(uint32_t n) { return static_cast<uint8_t>(n << 6); }
inline constexpr uint8_t kPitReadBack = 0xC0;
inline constexpr uint8_t kPitLatch = 0x00, kPitLow = 0x10, kPitHigh = 0x20, kPitLowHigh = 0x30;
inline constexpr uint8_t kPitOneShot = 0x00, kPitRate = 0x04, kPitSquare = 0x06;

// System control port B gates channel 2 and shows its output.
inline constexpr uint16_t kPort61 = 0x61;
inline constexpr uint8_t kPort61Gate2 = 0x01, kPort61Speaker = 0x02, kPort61Refresh = 0x10, kPort61Out2 = 0x20;

} // namespace hw
