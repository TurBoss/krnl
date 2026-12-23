// ABI for boot-discovered platform devices
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

// kDevMap with a boot-discovered device index in aux[0].
inline constexpr uint32_t kDevMapPlatform = 18;
// Read the platform slot switch without mapping the shared GPIO bank. Returns
// 0 or 1, or kErrNotImpl when there is no switch.
inline constexpr uint32_t kDevMapMediaPresent = 19;
// Optional DMA frames after the two fixed boot scanouts. aux[0] selects
// slot 0/1, aux[1] selects query, acquire or release. addr returns DMA PA.
inline constexpr uint32_t kDevMapScanout = 20;
enum class ScanoutOp : uint32_t { Query, Acquire, Release };
enum PlatformDeviceKind : uint32_t {
    kPlatformOhci = 1, kPlatformEhci, kPlatformSun8iEmac,
    kPlatformA64AudioDai, kPlatformA64AudioDigital, kPlatformA64AudioAnalog, kPlatformA64AudioDma,
    kPlatformMali400, kPlatformA64De2Mixer1,
    kPlatformSunxiMmc = 12,
    kPlatformSdhci = 13,
    kPlatformDwc2 = 14,
    kPlatformBcmGenet = 15,
    kPlatformBcmPwmAudio = 16,
    kPlatformBcmSdioWifi = 17,
    kPlatformBcmBtUart = 18,
    kPlatformBcmI2c = 20,
    kPlatformBcmSpi = 21,
    kPlatformBcmThermal = 22,
    kPlatformBcmVc4Disp = 23,
    kPlatformSunxiDe2 = 30,
    kPlatformSunxiTwi = 31,
    kPlatformDwMmc = 40,
    kPlatformRkGamepad = 41,
    kPlatformRk817Audio = 42,
    kPlatformRkVop = 43,
    kPlatformMaliBifrost = 44,
    kPlatformPvrRogue = 45,
    kPlatformStarFiveGmac = 46,
    kPlatformEspScsi = 47,
    kPlatformJh7110I2c = 48,
    kPlatformSunFfb = 49, // Sun Creator/Creator3D (SUNW,ffb) and Elite3D (SUNW,afb) on UPA
    kPlatformSgiImpact = 50,  // XIO widget part 0xc003, mmio_va: its small window
    kPlatformSgiOdyssey = 51, // XIO widget part 0xc013
    kPlatformBcmV3d = 52,     // Broadcom V3D: hub, core 0 and its AXI bridge or power sequencer, compat names the SoC
    kPlatformBcmPm = 53,      // BCM2711/2712 power manager, for the V3D power domain
    kPlatformQcomAdreno = 54, // Adreno GPU node, compat: its compatible (qcom,adreno-*)
    kPlatformMaliValhall = 55, // Arm Mali CSF (arm,mali-valhall-csf), first irq: job
};

struct PlatformDevInfo {
    uint64_t mmio_va;
    uint32_t mmio_size;
    uint32_t irq;
    uint32_t kind;
    uint8_t mac[6];
    uint8_t reserved[2];
    uint32_t clock_hz; // Module input clock, or zero if unspecified.
    char compat[32];   // Matched Devicetree compatible string (NUL-terminated, empty if static).
};
static_assert(sizeof(PlatformDevInfo) == 64);

} // namespace abi
