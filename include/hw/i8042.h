// Intel 8042 keyboard controller of the PC, for drivers and device models
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

inline constexpr uint16_t kPs2Data = 0x60, kPs2Stat = 0x64, kPs2Cmd = 0x64;
inline constexpr uint8_t kPs2StatOutFull = 0x01, kPs2StatInFull = 0x02, kPs2StatAux = 0x20;

inline constexpr uint8_t kPs2CmdReadConfig = 0x20, kPs2CmdWriteConfig = 0x60;
inline constexpr uint8_t kPs2CmdEnableAux = 0xA8, kPs2CmdEnableKbd = 0xAE, kPs2CmdWriteAux = 0xD4;
inline constexpr uint8_t kPs2CmdReset = 0xFE; // pulses the CPU's reset line
inline constexpr uint8_t kPs2ConfigKbdIrq = 0x01, kPs2ConfigAuxIrq = 0x02, kPs2ConfigTranslate = 0x40;

} // namespace hw
