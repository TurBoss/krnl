// PIIX4-compatible SMBus controller IDs (generated from Linux i2c-piix4)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Source: linux (Linux 7.2.10) drivers/i2c/busses/i2c-piix4.c include/linux/pci_ids.h
// Regenerate with i2c/tools/gen_ids.cc; do not edit.
//
// Copyright (c) 1998 - 2002 Frodo Looijaard <frodol@dds.nl> and
// Philip Edelbrock <phil@netroedge.com>

#pragma once

#include <stdint.h>

namespace i2c::piix4 {

// PCI IDs the driver logic distinguishes (pci_ids.h names)
inline constexpr uint16_t kDeviceIdAmdHudson2Smbus = 0x780b;
inline constexpr uint16_t kDeviceIdAmdKernczSmbus = 0x790b;
inline constexpr uint16_t kDeviceIdAtiIxp200Smbus = 0x4353;
inline constexpr uint16_t kDeviceIdAtiIxp300Smbus = 0x4363;
inline constexpr uint16_t kDeviceIdAtiIxp400Smbus = 0x4372;
inline constexpr uint16_t kDeviceIdAtiSbx00Smbus = 0x4385;
inline constexpr uint16_t kDeviceIdEfarSlc90e663 = 0x9463;
inline constexpr uint16_t kDeviceIdIntel82371ab3 = 0x7113;
inline constexpr uint16_t kDeviceIdIntel82443mx3 = 0x719b;
inline constexpr uint16_t kDeviceIdServerworksCsb5 = 0x0201;
inline constexpr uint16_t kDeviceIdServerworksCsb6 = 0x0203;
inline constexpr uint16_t kDeviceIdServerworksHt1000sb = 0x0205;
inline constexpr uint16_t kDeviceIdServerworksHt1100ld = 0x0408;
inline constexpr uint16_t kDeviceIdServerworksOsb4 = 0x0200;
inline constexpr uint16_t kVendorIdAmd = 0x1022;
inline constexpr uint16_t kVendorIdAti = 0x1002;
inline constexpr uint16_t kVendorIdEfar = 0x1055;
inline constexpr uint16_t kVendorIdHygon = 0x1d94;
inline constexpr uint16_t kVendorIdIntel = 0x8086;
inline constexpr uint16_t kVendorIdServerworks = 0x1166;

struct Id {
    uint16_t vendor;
    uint16_t device;
    const char* name;
};

// piix4_ids[]
inline constexpr Id kIds[] = {
    {0x8086, 0x7113, "INTEL_82371AB_3"},
    {0x8086, 0x719b, "INTEL_82443MX_3"},
    {0x1055, 0x9463, "EFAR_SLC90E66_3"},
    {0x1002, 0x4353, "ATI_IXP200_SMBUS"},
    {0x1002, 0x4363, "ATI_IXP300_SMBUS"},
    {0x1002, 0x4372, "ATI_IXP400_SMBUS"},
    {0x1002, 0x4385, "ATI_SBX00_SMBUS"},
    {0x1022, 0x780b, "AMD_HUDSON2_SMBUS"},
    {0x1022, 0x790b, "AMD_KERNCZ_SMBUS"},
    {0x1d94, 0x790b, "AMD_KERNCZ_SMBUS"},
    {0x1166, 0x0200, "SERVERWORKS_OSB4"},
    {0x1166, 0x0201, "SERVERWORKS_CSB5"},
    {0x1166, 0x0203, "SERVERWORKS_CSB6"},
    {0x1166, 0x0205, "SERVERWORKS_HT1000SB"},
    {0x1166, 0x0408, "SERVERWORKS_HT1100LD"},
};

} // namespace i2c::piix4
