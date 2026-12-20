// Rockchip RK3326 / R36S Handheld (4x Cortex-A35, GIC-400, Mali-G31) platform support
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/platform.h"
#include "hal/fdt.h"
#include "hal/hal.h"

namespace rk3326 {

// RK3326 physical memory map (RAM at 0x00000000, SoC MMIO in [0xFF000000..0xFFFFFFFF])
constexpr uint64_t kRamBase      = 0x00000000ULL;
constexpr uint64_t kMmioStart    = 0xFF000000ULL;
constexpr uint64_t kI2s1Phys     = 0xFF070000ULL; // I2S1 (RK817 audio codec)
constexpr uint64_t kGicdPhys     = 0xFF131000ULL; // GIC-400 Distributor
constexpr uint64_t kGiccPhys     = 0xFF132000ULL; // GIC-400 CPU Interface
constexpr uint64_t kGrfPhys      = 0xFF140000ULL; // General Register Files
constexpr uint64_t kUart2Phys    = 0xFF160000ULL; // DW-APB UART2 (debug console)
constexpr uint64_t kI2c0Phys     = 0xFF180000ULL; // I2C0 (RK817 PMIC / audio codec at 0x20)
constexpr uint64_t kPwmPhys      = 0xFF200000ULL; // PWM0..3 (LCD backlight on PWM1)
constexpr uint64_t kGpio0Phys    = 0xFF240000ULL; // GPIO0..3 (0xFF240000..0xFF27FFFF, 256 KiB span)
constexpr uint64_t kSaradcPhys   = 0xFF288000ULL; // 10-bit SARADC (analog thumbsticks + battery)
constexpr uint64_t kCruPhys      = 0xFF2B0000ULL; // Clock & Reset Unit
constexpr uint64_t kDwc2Phys     = 0xFF300000ULL; // Synopsys DWC2 USB 2.0 OTG
constexpr uint64_t kSdmmc0Phys   = 0xFF370000ULL; // DW-MMC0 (TF1 OS microSD slot)
constexpr uint64_t kSdmmc1Phys   = 0xFF380000ULL; // DW-MMC1 (TF2 ROMs microSD slot)
constexpr uint64_t kMaliPhys     = 0xFF400000ULL; // ARM Mali-G31 MP2 (Bifrost)
constexpr uint64_t kDsiPhys      = 0xFF450000ULL; // DW MIPI-DSI Host
constexpr uint64_t kVopbPhys     = 0xFF460000ULL; // VOPB Display Controller

constexpr uint32_t kUart2Irq     = 32u + 17u; // SPI 17 = INTID 49
constexpr uint32_t kMaliJobIrq   = 32u + 40u; // SPI 40 = INTID 72
constexpr uint32_t kVopbIrq      = 32u + 46u; // SPI 46 = INTID 78
constexpr uint32_t kDwc2Irq      = 32u + 62u; // SPI 62 = INTID 94
constexpr uint32_t kSdmmc0Irq    = 32u + 64u; // SPI 64 = INTID 96
constexpr uint32_t kSdmmc1Irq    = 32u + 65u; // SPI 65 = INTID 97

struct BootFb {
    uint64_t phys = 0;
    uint32_t size = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t pitch = 0;
    uint32_t bpp = 0;

    void discover(const hal::fdt::FdtView& fdt) {
        fdt.walk([&](const hal::fdt::Node& n) {
            if (!n.is_okay() || !n.has_compatible("simple-framebuffer")) return;
            uint64_t base = 0, sz = 0;
            if (!n.get_reg(0, base, sz) || !base || !sz) return;
            phys = base;
            size = static_cast<uint32_t>(sz);
            width = n.prop_u32("width", 640u);
            height = n.prop_u32("height", 480u);
            pitch = n.prop_u32("stride", width * 4u);
            bpp = 32u;
        });
    }
};

inline hal::PlatformDevice g_devices[10]{};
inline uint32_t g_device_count = 0;

inline void init_clocks_and_devices(uintptr_t direct_base, const hal::fdt::FdtView* fdt) {
    // Enable PWM1 LCD backlight at full brightness (if U-Boot left it enabled, preserve or ensure on).
    auto* pwm1 = reinterpret_cast<volatile uint32_t*>(direct_base + kPwmPhys + 0x10u);
    const uint32_t ctrl = pwm1[3];
    if ((ctrl & 1u) == 0u) {
        pwm1[1] = 25000u; // period
        pwm1[2] = 20000u; // 80% duty
        pwm1[3] = 0x09u;  // continuous + enable
    }

    g_device_count = 0;
    uint64_t sd0 = kSdmmc0Phys, sd1 = kSdmmc1Phys, dwc2 = kDwc2Phys;
    uint64_t vop = kVopbPhys, mali = kMaliPhys;
    uint32_t sd0_irq = kSdmmc0Irq, sd1_irq = kSdmmc1Irq, dwc2_irq = kDwc2Irq;
    uint32_t vop_irq = kVopbIrq, mali_irq = kMaliJobIrq;

    if (fdt) {
        fdt->walk([&](const hal::fdt::Node& n) {
            if (!n.is_okay()) return;
            uint64_t a = 0, s = 0;
            uint32_t irq = 0;
            if (n.has_compatible("rockchip,rk3288-dw-mshc") && n.get_reg(0, a, s)) {
                if (a == kSdmmc0Phys) { sd0 = a; if (n.first_irq(irq) && irq) sd0_irq = irq; }
                else if (a == kSdmmc1Phys) { sd1 = a; if (n.first_irq(irq) && irq) sd1_irq = irq; }
            } else if ((n.has_compatible("rockchip,rk3326-usb") || n.has_compatible("snps,dwc2")) && n.get_reg(0, a, s)) {
                dwc2 = a; if (n.first_irq(irq) && irq) dwc2_irq = irq;
            } else if (n.has_compatible("rockchip,px30-vop-big") && n.get_reg(0, a, s)) {
                vop = a; if (n.first_irq(irq) && irq) vop_irq = irq;
            } else if ((n.has_compatible("rockchip,px30-mali") || n.has_compatible("arm,mali-bifrost")) && n.get_reg(0, a, s)) {
                mali = a; if (n.first_irq(irq) && irq) mali_irq = irq;
            }
        });
    }

    // TF1 (OS) and TF2 (ROMs) DW-MMC slots
    g_devices[g_device_count++] = {.phys = sd0,  .size = 0x4000u,  .irq = sd0_irq,  .kind = abi::kPlatformDwMmc, .clock_khz = 50000u};
    g_devices[g_device_count++] = {.phys = sd1,  .size = 0x4000u,  .irq = sd1_irq,  .kind = abi::kPlatformDwMmc, .clock_khz = 50000u};
    // USB-C OTG (Synopsys DWC2)
    g_devices[g_device_count++] = {.phys = dwc2, .size = 0x40000u, .irq = dwc2_irq, .kind = abi::kPlatformDwc2};
    // R36S GPIO0..3 (0xFF240000..0xFF27FFFF) + SARADC (0xFF288000) in one 320 KiB window
    g_devices[g_device_count++] = {.phys = kGpio0Phys, .size = 0x50000u, .irq = 0u, .kind = abi::kPlatformRkGamepad};
    // RK817 audio: I2S1 (0xFF070000) + I2C0 (0xFF180000) — map I2S1 and I2C0 separately
    g_devices[g_device_count++] = {.phys = kI2s1Phys, .size = 0x1000u, .irq = 0u, .kind = abi::kPlatformRk817Audio};
    g_devices[g_device_count++] = {.phys = kI2c0Phys, .size = 0x1000u, .irq = 0u, .kind = abi::kPlatformRk817Audio};
    // Rockchip VOPB + PWM backlight (map VOPB and PWM1)
    g_devices[g_device_count++] = {.phys = vop,  .size = 0x4000u, .irq = vop_irq,  .kind = abi::kPlatformRkVop};
    g_devices[g_device_count++] = {.phys = kPwmPhys, .size = 0x1000u, .irq = 0u,   .kind = abi::kPlatformRkVop};
    // ARM Mali-G31 MP2 (Bifrost) GPU
    g_devices[g_device_count++] = {.phys = mali, .size = 0x4000u, .irq = mali_irq, .kind = abi::kPlatformMaliBifrost};
}

} // namespace rk3326
