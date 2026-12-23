// Rockchip RK3326 / R36S Handheld (4x Cortex-A35, GIC-400, Mali-G31) platform quirks & fallbacks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/platform.h"
#include "hal/fdt.h"
#include "hal/hal.h"
#include "../../common/fdt_platform.h"

namespace rk3326 {

// RK3326 physical memory map (RAM at 0x00000000, SoC MMIO in [0xFF000000..0xFFFFFFFF])
constexpr uint64_t kRamBase      = 0x00000000ULL;
constexpr uint64_t kMmioStart    = 0xFF000000ULL;
constexpr uint64_t kI2s1Phys     = 0xFF070000ULL; // I2S1 (RK817 audio codec)
constexpr uint64_t kGicdPhys     = 0xFF131000ULL; // GIC-400 Distributor
constexpr uint64_t kGiccPhys     = 0xFF132000ULL; // GIC-400 CPU Interface
constexpr uint64_t kUart2Phys    = 0xFF160000ULL; // DW-APB UART2 (debug console)
constexpr uint64_t kI2c0Phys     = 0xFF180000ULL; // I2C0 (RK817 PMIC / audio codec at 0x20)
constexpr uint64_t kPwmPhys      = 0xFF200000ULL; // PWM0..3 (LCD backlight on PWM1)
constexpr uint64_t kGpio0Phys    = 0xFF240000ULL; // GPIO0..3 + SARADC (0xFF240000..0xFF28FFFF)
constexpr uint64_t kDwc2Phys     = 0xFF300000ULL; // Synopsys DWC2 USB 2.0 OTG
constexpr uint64_t kSdmmc0Phys   = 0xFF370000ULL; // DW-MMC0 (TF1 OS microSD slot)
constexpr uint64_t kSdmmc1Phys   = 0xFF380000ULL; // DW-MMC1 (TF2 ROMs microSD slot)
constexpr uint64_t kMaliPhys     = 0xFF400000ULL; // ARM Mali-G31 MP2 (Bifrost)
constexpr uint64_t kVopbPhys     = 0xFF460000ULL; // VOPB Display Controller

constexpr uint32_t kUart2Irq     = 32u + 17u; // SPI 17 = INTID 49
constexpr uint32_t kMaliJobIrq   = 32u + 40u; // SPI 40 = INTID 72
constexpr uint32_t kVopbIrq      = 32u + 46u; // SPI 46 = INTID 78
constexpr uint32_t kDwc2Irq      = 32u + 62u; // SPI 62 = INTID 94
constexpr uint32_t kSdmmc0Irq    = 32u + 64u; // SPI 64 = INTID 96
constexpr uint32_t kSdmmc1Irq    = 32u + 65u; // SPI 65 = INTID 97

constexpr size_t kMaxDevices = 16;
inline hal::PlatformDevice g_devices[kMaxDevices]{};
inline size_t g_device_count = 0;

inline void add_if_missing(const hal::PlatformDevice& dev) {
    for (size_t i = 0; i < g_device_count; ++i) {
        if (g_devices[i].kind == dev.kind && g_devices[i].phys == dev.phys) return;
    }
    if (g_device_count < kMaxDevices) g_devices[g_device_count++] = dev;
    else ++hal::fdt::g_platform_dropped;
}

inline void init_clocks_and_devices(uintptr_t direct_base, const hal::fdt::FdtView* fdt) {
    // Ensure PWM1 LCD backlight is enabled (preserve U-Boot setting if already active).
    auto* pwm1 = reinterpret_cast<volatile uint32_t*>(direct_base + kPwmPhys + 0x10u);
    if ((pwm1[3] & 1u) == 0u) {
        pwm1[1] = 25000u; // period
        pwm1[2] = 20000u; // 80% duty
        pwm1[3] = 0x09u;  // continuous + enable
    }

    g_device_count = 0;
    if (fdt) {
        (void)hal::fdt::discover_platform_devices(*fdt, g_devices, kMaxDevices, g_device_count);
    }

    // Combined GPIO0..3 + SARADC gamepad window (R36S board quirk) and DTB-absent fallbacks.
    add_if_missing({.phys = kGpio0Phys,  .size = 0x50000u, .irq = 0u,          .kind = abi::kPlatformRkGamepad});
    add_if_missing({.phys = kSdmmc0Phys, .size = 0x4000u,  .irq = kSdmmc0Irq,  .kind = abi::kPlatformDwMmc, .clock_khz = 50000u});
    add_if_missing({.phys = kSdmmc1Phys, .size = 0x4000u,  .irq = kSdmmc1Irq,  .kind = abi::kPlatformDwMmc, .clock_khz = 50000u});
    add_if_missing({.phys = kDwc2Phys,   .size = 0x40000u, .irq = kDwc2Irq,    .kind = abi::kPlatformDwc2});
    add_if_missing({.phys = kI2s1Phys,   .size = 0x1000u,  .irq = 0u,          .kind = abi::kPlatformRk817Audio});
    add_if_missing({.phys = kI2c0Phys,   .size = 0x1000u,  .irq = 0u,          .kind = abi::kPlatformRk817Audio});
    add_if_missing({.phys = kVopbPhys,   .size = 0x4000u,  .irq = kVopbIrq,    .kind = abi::kPlatformRkVop});
    add_if_missing({.phys = kPwmPhys,    .size = 0x1000u,  .irq = 0u,          .kind = abi::kPlatformRkVop});
    add_if_missing({.phys = kMaliPhys,   .size = 0x4000u,  .irq = kMaliJobIrq, .kind = abi::kPlatformMaliBifrost});
}

} // namespace rk3326
