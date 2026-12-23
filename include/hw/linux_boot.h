// Linux x86 boot protocol: offsets in the image and in boot_params, for kexec, the HALs and virtual machines
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

// boot_params
inline constexpr uint32_t kBootParamsSize = 4096;
// screen_info at its start
inline constexpr uint32_t kBpVideoType = 0x00F, kBpLfbWidth = 0x012, kBpLfbHeight = 0x014, kBpLfbDepth = 0x016, kBpLfbBase = 0x018;
inline constexpr uint32_t kBpLfbPitch = 0x024, kBpLfbCaps = 0x036, kBpLfbBaseHigh = 0x03A;
inline constexpr uint8_t kVideoVesa = 0x23, kVideoEfi = 0x70;
inline constexpr uint32_t kLfbCap64Bit = 1u << 1;
inline constexpr uint32_t kBpRsdp = 0x070, kBpExtCmdline = 0x0C8, kBpE820Count = 0x1E8, kBpE820 = 0x2D0;
inline constexpr uint32_t kBpE820Max = 128;

// setup_header, in the image and in boot_params
inline constexpr uint32_t kHdrStart = 0x1F1, kHdrSetupSects = 0x1F1, kHdrSysSize = 0x1F4, kHdrBootFlag = 0x1FE, kHdrJump = 0x200;
inline constexpr uint32_t kHdrMagic = 0x202, kHdrVersion = 0x206, kHdrLoader = 0x210, kHdrLoadflags = 0x211, kHdrCode32 = 0x214;
inline constexpr uint32_t kHdrRamdisk = 0x218, kHdrRamdiskSize = 0x21C, kHdrCmdline = 0x228, kHdrRamdiskMax = 0x22C;
inline constexpr uint32_t kHdrAlignment = 0x230, kHdrRelocatable = 0x234, kHdrCmdlineSize = 0x238, kHdrPrefAddress = 0x258, kHdrInitSize = 0x260;
inline constexpr uint32_t kHdrMagicValue = 0x53726448; // "HdrS"
inline constexpr uint16_t kHdrBootFlagValue = 0xAA55;
inline constexpr uint8_t kHdrLoadedHigh = 0x01, kHdrLoaderOther = 0xFF;

struct [[gnu::packed]] E820Entry {
    uint64_t base, size;
    uint32_t type;
};
inline constexpr uint32_t kE820Ram = 1, kE820Reserved = 2;

} // namespace hw
