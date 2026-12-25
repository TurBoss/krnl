// Broadcom Wi-Fi chips: silicon backplane (AXI/BCMA) and firmware commands that the SDIO and PCIe drivers share
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace net::brcm {

// Linux drivers/net/wireless/broadcom/brcm80211/brcmfmac/chip.c and include/linux/bcma/bcma_regs.h
constexpr uint32_t kChipCommonBase     = 0x18000000u;
constexpr uint32_t kChipCommonEromPtr  = 0x00FCu;
constexpr uint32_t kAiIoCtrl           = 0x0408u;
constexpr uint32_t kAiResetCtrl        = 0x0800u;
constexpr uint32_t kSicfClockEn        = 0x0001u;
constexpr uint32_t kSicfFgc            = 0x0002u;
constexpr uint32_t kSicfCpuHalt        = 0x0020u;
constexpr uint32_t kAircReset          = 0x0001u;

// Core IDs (EROM)
enum BrcmCoreId : uint16_t {
    kCoreChipCommon = 0x800u,
    kCoreSocRam     = 0x80Eu,
    kCore80211      = 0x812u,
    kCorePmu        = 0x827u,
    kCoreSdio       = 0x829u,
    kCoreArmCm3     = 0x82Au,
    kCorePcie2      = 0x83Cu,
    kCoreArmCr4     = 0x83Eu,
    kCoreGci        = 0x840u,
    kCoreArmCa7     = 0x847u,
    kCoreSysMem     = 0x849u,
};

// Firmware commands, brcmfmac/fwil.h
constexpr uint32_t kWlcGetVersion      = 1u;
constexpr uint32_t kWlcUp              = 2u;
constexpr uint32_t kWlcDown            = 3u;
constexpr uint32_t kWlcGetRate         = 12u;
constexpr uint32_t kWlcSetInfra        = 20u;
constexpr uint32_t kWlcSetSsid         = 26u;
constexpr uint32_t kWlcSetRadio        = 38u;
constexpr uint32_t kWlcDisassoc        = 52u;
constexpr uint32_t kWlcSetPm           = 86u;
constexpr uint32_t kWlcGetRssi         = 127u;
constexpr uint32_t kWlcSetScanChannelTime = 185u;
constexpr uint32_t kWlcSetScanUnassocTime = 187u;
constexpr uint32_t kWlcSetFakeFrag     = 219u;
constexpr uint32_t kWlcSetScanPassiveTime = 258u;
constexpr uint32_t kWlcGetVar          = 262u;
constexpr uint32_t kWlcSetVar          = 263u;

} // namespace net::brcm
