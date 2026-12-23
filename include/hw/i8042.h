// Intel 8042 keyboard controller of the PC, for drivers and device models
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

inline constexpr uint16_t kPs2Data = 0x60, kPs2Stat = 0x64, kPs2Cmd = 0x64;
inline constexpr uint8_t kPs2StatOutFull = 0x01, kPs2StatInFull = 0x02, kPs2StatSystem = 0x04, kPs2StatUnlocked = 0x10, kPs2StatAux = 0x20, kPs2StatTimeout = 0x40;

inline constexpr uint8_t kPs2CmdReadConfig = 0x20, kPs2CmdWriteConfig = 0x60;
inline constexpr uint8_t kPs2CmdEnableAux = 0xA8, kPs2CmdEnableKbd = 0xAE, kPs2CmdWriteAux = 0xD4;
inline constexpr uint8_t kPs2CmdTest = 0xAA, kPs2TestOk = 0x55, kPs2CmdTestKbd = 0xAB, kPs2CmdWriteOutput = 0xD1;
inline constexpr uint8_t kPs2Resend = 0xFE; // a device's answer, or the controller's for a missing one
inline constexpr uint8_t kPs2CmdReset = 0xFE; // pulses the CPU's reset line
inline constexpr uint8_t kPs2ConfigKbdIrq = 0x01, kPs2ConfigAuxIrq = 0x02, kPs2ConfigKbdOff = 0x10, kPs2ConfigAuxOff = 0x20,
                         kPs2ConfigTranslate = 0x40;

} // namespace hw
