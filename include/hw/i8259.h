// Intel 8259A interrupt controllers of the PC, for drivers and device models
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

inline constexpr uint16_t kPic1Cmd = 0x20, kPic1Data = 0x21;
inline constexpr uint16_t kPic2Cmd = 0xA0, kPic2Data = 0xA1;
inline constexpr uint16_t kElcr1 = 0x4D0, kElcr2 = 0x4D1; // edge/level control of EISA and PCI chipsets
inline constexpr uint32_t kPicCascadeIrq = 2;             // the second controller on the first

inline constexpr uint8_t kPicIcw1 = 0x10, kPicIcw1Icw4 = 0x01, kPicIcw1Single = 0x02; // kPicCmd: starts initialization
inline constexpr uint8_t kPicIcw4X86 = 0x01, kPicIcw4AutoEoi = 0x02;
inline constexpr uint8_t kPicOcw3 = 0x08, kPicReadIrr = 0x0A, kPicReadIsr = 0x0B;
inline constexpr uint8_t kPicEoi = 0x20, kPicEoiSpecific = 0x60; // OCW2, the latter with the line in bits 0-2

} // namespace hw
