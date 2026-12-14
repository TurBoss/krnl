// amd-temp PCI IDs and Tctl offsets (generated from Linux k10temp)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Source: linux (Linux 7.2.10) drivers/hwmon/k10temp.c include/linux/pci_ids.h
// Regenerate with hwmon/cpu/tools/gen_tables.cc; do not edit.
//
// Copyright (c) 2009 Clemens Ladisch <clemens@ladisch.de>
// Copyright (c) 2020 Guenter Roeck <linux@roeck-us.net>

#pragma once

#include <stdint.h>

namespace hwmon::amd_temp {

// Northbridge / data fabric function 3 devices amd-temp binds to
struct PciId {
    uint16_t vendor;
    uint16_t device;
};

inline constexpr PciId kPciIds[] = {
    {0x1022, 0x1203}, // PCI_DEVICE_ID_AMD_10H_NB_MISC
    {0x1022, 0x1303}, // PCI_DEVICE_ID_AMD_11H_NB_MISC
    {0x1022, 0x1703}, // PCI_DEVICE_ID_AMD_CNB17H_F3
    {0x1022, 0x1603}, // PCI_DEVICE_ID_AMD_15H_NB_F3
    {0x1022, 0x1403}, // PCI_DEVICE_ID_AMD_15H_M10H_F3
    {0x1022, 0x141d}, // PCI_DEVICE_ID_AMD_15H_M30H_NB_F3
    {0x1022, 0x1573}, // PCI_DEVICE_ID_AMD_15H_M60H_NB_F3
    {0x1022, 0x15b3}, // PCI_DEVICE_ID_AMD_15H_M70H_NB_F3
    {0x1022, 0x1533}, // PCI_DEVICE_ID_AMD_16H_NB_F3
    {0x1022, 0x1583}, // PCI_DEVICE_ID_AMD_16H_M30H_NB_F3
    {0x1022, 0x1463}, // PCI_DEVICE_ID_AMD_17H_DF_F3
    {0x1022, 0x15eb}, // PCI_DEVICE_ID_AMD_17H_M10H_DF_F3
    {0x1022, 0x1493}, // PCI_DEVICE_ID_AMD_17H_M30H_DF_F3
    {0x1022, 0x13f3}, // PCI_DEVICE_ID_AMD_17H_M40H_DF_F3
    {0x1022, 0x144b}, // PCI_DEVICE_ID_AMD_17H_M60H_DF_F3
    {0x1022, 0x1443}, // PCI_DEVICE_ID_AMD_17H_M70H_DF_F3
    {0x1022, 0x1663}, // PCI_DEVICE_ID_AMD_17H_M90H_DF_F3
    {0x1022, 0x1727}, // PCI_DEVICE_ID_AMD_17H_MA0H_DF_F3
    {0x1022, 0x1653}, // PCI_DEVICE_ID_AMD_19H_DF_F3
    {0x1022, 0x14b0}, // PCI_DEVICE_ID_AMD_19H_M10H_DF_F3
    {0x1022, 0x167c}, // PCI_DEVICE_ID_AMD_19H_M40H_DF_F3
    {0x1022, 0x166d}, // PCI_DEVICE_ID_AMD_19H_M50H_DF_F3
    {0x1022, 0x14e3}, // PCI_DEVICE_ID_AMD_19H_M60H_DF_F3
    {0x1022, 0x14f3}, // PCI_DEVICE_ID_AMD_19H_M70H_DF_F3
    {0x1022, 0x12fb}, // PCI_DEVICE_ID_AMD_19H_M78H_DF_F3
    {0x1022, 0x12c3}, // PCI_DEVICE_ID_AMD_1AH_M00H_DF_F3
    {0x1022, 0x16fb}, // PCI_DEVICE_ID_AMD_1AH_M20H_DF_F3
    {0x1022, 0x12cb}, // PCI_DEVICE_ID_AMD_1AH_M50H_DF_F3
    {0x1022, 0x124b}, // PCI_DEVICE_ID_AMD_1AH_M60H_DF_F3
    {0x1022, 0x12bb}, // PCI_DEVICE_ID_AMD_1AH_M70H_DF_F3
    {0x1022, 0x127b}, // PCI_DEVICE_ID_AMD_1AH_M90H_DF_F3
    {0x1d94, 0x1463}, // PCI_DEVICE_ID_AMD_17H_DF_F3
};

// Family and model string fragment -> Tctl offset (mC) reported as Tdie = Tctl - offset
struct TctlOffset {
    uint8_t     family;
    const char* id;
    int32_t     offset;
};

inline constexpr TctlOffset kTctlOffsets[] = {
    {0x17, "AMD Ryzen 5 1600X", 20000},
    {0x17, "AMD Ryzen 7 1700X", 20000},
    {0x17, "AMD Ryzen 7 1800X", 20000},
    {0x17, "AMD Ryzen 7 2700X", 10000},
    {0x17, "AMD Ryzen Threadripper 19", 27000},
    {0x17, "AMD Ryzen Threadripper 29", 27000},
};

} // namespace hwmon::amd_temp
