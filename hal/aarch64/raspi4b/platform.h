// Raspberry Pi 4B (BCM2711, Cortex-A72, GIC-400) platform support
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/platform.h"
#include "hal/bcm_mbox.h"
#include "hal/fdt.h"
#include "hal/hal.h"
#include "../../common/bcm_pm.h"
#include "../../common/fdt_platform.h"
#include "../../common/pl011.h"

namespace raspi4b {

// BCM2711 Low Peripheral Mode (default on Pi 4B firmware and QEMU raspi4b).
constexpr uint64_t kRamBase    = 0x00000000ULL;
constexpr uint64_t kMmioStart  = 0xFC000000ULL; // Top 64 MiB of [3..4 GiB) is peripheral MMIO
constexpr uint64_t kGenetPhys  = 0xFD580000ULL; // Broadcom GENET v5 Gigabit Ethernet
constexpr uint64_t kMboxPhys   = 0xFE00B880ULL; // VideoCore Property Mailbox
constexpr uint64_t kPmPhys     = 0xFE100000ULL; // Power Manager / Watchdog
constexpr uint64_t kCprmanPhys = 0xFE101000ULL; // Clock Manager (CPRMAN)
constexpr uint64_t kGpioPhys   = 0xFE200000ULL; // BCM2711 GPIO
constexpr uint64_t kUartPhys   = 0xFE201000ULL; // PL011 UART0 (console)
constexpr uint64_t kBtUartPhys = 0xFE201600ULL; // PL011 UART3 / BCM43455 BT HCI UART
constexpr uint64_t kPwm1Phys   = 0xFE20C800ULL; // PWM1 (3.5mm analog stereo audio jack)
constexpr uint64_t kSpi0Phys   = 0xFE204000ULL; // BCM2711 SPI0 master
constexpr uint64_t kSdhciPhys  = 0xFE300000ULL; // Arasan SDHCI (QEMU raspi4b -drive if=sd / real Pi 4B SDIO)
constexpr uint64_t kEmmc2Phys  = 0xFE340000ULL; // EMMC2 SDHCI v3 (real Pi 4B microSD slot)
constexpr uint64_t kBsc1Phys   = 0xFE804000ULL; // BCM2711 BSC1 I2C master (GPIO2/3)
constexpr uint64_t kDwc2Phys   = 0xFE980000ULL; // Synopsys DWC2 USB 2.0 OTG
constexpr uint64_t kHdmiDdcPhys= 0xFEF04500ULL; // BCM2711 HDMI0 DDC BSC I2C master
constexpr uint64_t kV3dPhys    = 0xFEC00000ULL; // V3D hub, core 0 at +0x4000, its AXI bridge at +0x11000
constexpr uint64_t kGicdPhys   = 0xFF841000ULL; // GIC-400 Distributor
constexpr uint64_t kGiccPhys   = 0xFF842000ULL; // GIC-400 CPU Interface

constexpr uint32_t kDwc2Irq    = 32u + 73u;  // GIC SPI 73 = INTID 105
constexpr uint32_t kI2cIrq     = 32u + 117u; // GIC SPI 117 = INTID 149 (BSC I2C)
constexpr uint32_t kSpiIrq     = 32u + 118u; // GIC SPI 118 = INTID 150 (SPI0)
constexpr uint32_t kUartIrq    = 32u + 121u; // GIC SPI 121 = INTID 153
constexpr uint32_t kEmmc2Irq   = 32u + 126u; // GIC SPI 126 = INTID 158
constexpr uint32_t kGenetIrq   = 32u + 157u; // GIC SPI 157 = INTID 189
constexpr uint32_t kV3dIrq     = 32u + 74u;  // GIC SPI 74 = INTID 106, hub and core

inline uint32_t r32(uintptr_t addr) { return *reinterpret_cast<const volatile uint32_t*>(addr); }
inline void w32(uintptr_t addr, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(addr) = v; }

inline void uart_init(uintptr_t direct_base) {
    hal::pl011::init(direct_base + kUartPhys, 26u, 3u); // 48 MHz / (16 * 115200) = 26.04
}

[[noreturn]] inline void reboot(uintptr_t direct_base) {
    hal::bcm::pm_watchdog_reset(direct_base + kPmPhys, 10u);
    for (;;) asm volatile("wfe");
}

using MboxFb = hal::bcm::MboxFb;

struct Mailbox {
    alignas(64) volatile uint32_t buf[36]{};

    static void flush_cache(const volatile void* ptr, size_t bytes) {
        const uintptr_t start = reinterpret_cast<uintptr_t>(ptr) & ~uintptr_t{63};
        const uintptr_t end = reinterpret_cast<uintptr_t>(ptr) + bytes;
        for (uintptr_t a = start; a < end; a += 64) {
            asm volatile("dc civac, %0" : : "r"(a) : "memory");
        }
        asm volatile("dsb sy" ::: "memory");
    }

    bool call(uintptr_t direct_base, uint8_t ch) {
        const uintptr_t va = reinterpret_cast<uintptr_t>(buf);
        const uint64_t pa = va - direct_base;
        auto flush = [this] { flush_cache(buf, sizeof(buf)); };
        return hal::bcm::mbox_call(
            direct_base + kMboxPhys, buf, pa, hal::bcm::kVcBusAliasUncached, ch, r32, w32,
            flush, flush, 100000u, 200000u);
    }

    uint64_t query_arm_memory(uintptr_t direct_base) {
        buf[0] = 8u * 4u;
        buf[1] = 0u;
        buf[2] = hal::bcm::kTagGetArmMemory;
        buf[3] = 8u;
        buf[4] = 0u;
        buf[5] = 0u; // base
        buf[6] = 0u; // size
        buf[7] = 0u; // end tag
        if (!call(direct_base, hal::bcm::kMboxPropCh)) return 0;
        const uint64_t size = buf[6];
        return size;
    }

    bool query_mac_address(uintptr_t direct_base, uint8_t mac[6]) {
        buf[0] = 8u * 4u;
        buf[1] = 0u;
        buf[2] = hal::bcm::kTagGetBoardMac;
        buf[3] = 8u;
        buf[4] = 0u;
        buf[5] = 0u;
        buf[6] = 0u;
        buf[7] = 0u;
        if (!call(direct_base, hal::bcm::kMboxPropCh)) return false;
        const uint32_t w0 = buf[5], w1 = buf[6];
        mac[0] = static_cast<uint8_t>(w0);
        mac[1] = static_cast<uint8_t>(w0 >> 8);
        mac[2] = static_cast<uint8_t>(w0 >> 16);
        mac[3] = static_cast<uint8_t>(w0 >> 24);
        mac[4] = static_cast<uint8_t>(w1);
        mac[5] = static_cast<uint8_t>(w1 >> 8);
        return (w0 | (w1 & 0xFFFFu)) != 0u;
    }

    MboxFb init_fb(uintptr_t direct_base, uint32_t width = 1024u, uint32_t height = 768u) {
        MboxFb fb{};
        (void)hal::bcm::mbox_init_fb(
            buf, width, height, height, 32u,
            [&] { return call(direct_base, hal::bcm::kMboxPropCh); }, fb);
        return fb;
    }
};

inline void enable_bsc1_gpio(uintptr_t direct_base) {
    // Route GPIO2 (SDA1) and GPIO3 (SCL1) to ALT0 (0b100).
    const uintptr_t gpfsel0 = direct_base + kGpioPhys + 0x00u;
    uint32_t v = r32(gpfsel0);
    v = (v & ~((7u << 6) | (7u << 9))) | (4u << 6) | (4u << 9);
    w32(gpfsel0, v);
}

inline void enable_spi0_gpio(uintptr_t direct_base) {
    // Route GPIO7 (CE1_N), GPIO8 (CE0_N), GPIO9 (MISO), GPIO10 (MOSI), GPIO11 (SCLK) to ALT0 (0b100).
    const uintptr_t gpfsel0 = direct_base + kGpioPhys + 0x00u;
    uint32_t v0 = r32(gpfsel0);
    v0 = (v0 & ~((7u << 21) | (7u << 24) | (7u << 27))) | (4u << 21) | (4u << 24) | (4u << 27);
    w32(gpfsel0, v0);
    const uintptr_t gpfsel1 = direct_base + kGpioPhys + 0x04u;
    uint32_t v1 = r32(gpfsel1);
    v1 = (v1 & ~((7u << 0) | (7u << 3))) | (4u << 0) | (4u << 3);
    w32(gpfsel1, v1);
}

inline void enable_pwm_audio(uintptr_t direct_base) {
    // Route GPIO40 (Right, PWM1_0) and GPIO41 (Left, PWM1_1) to ALT0 (0b100).
    const uintptr_t gpfsel4 = direct_base + kGpioPhys + 0x10u;
    uint32_t v = r32(gpfsel4);
    v = (v & ~0x3Fu) | (4u << 0) | (4u << 3);
    w32(gpfsel4, v);
    // Start CPRMAN PWM clock from 54 MHz crystal oscillator (div = 1.0).
    const uintptr_t cm = direct_base + kCprmanPhys;
    constexpr uint32_t kCmPass = 0x5A000000u;
    w32(cm + 0xA0u, kCmPass | 0x01u); // Stop PWM clock (SRC=OSC)
    w32(cm + 0xA4u, kCmPass | (1u << 12)); // DIVI = 1
    w32(cm + 0xA0u, kCmPass | 0x11u); // ENAB | SRC=OSC (54 MHz)
}

constexpr size_t kMaxDevices = 32;
inline hal::PlatformDevice g_devices[kMaxDevices]{};
inline size_t g_device_count = 0;

inline void add_if_missing(const hal::PlatformDevice& dev) {
    for (size_t i = 0; i < g_device_count; ++i) {
        if (g_devices[i].kind == dev.kind && g_devices[i].phys == dev.phys) return;
    }
    if (g_device_count < kMaxDevices) g_devices[g_device_count++] = dev;
    else ++hal::fdt::g_platform_dropped;
}

// Reading the registers of a block that the device tree disables, as QEMU does with those it lacks, is a bus error
inline bool in_tree(const hal::fdt::FdtView& fdt, const char* compatible) {
    bool found = false;
    fdt.walk([&](const hal::fdt::Node& n) { found |= n.is_okay() && n.has_compatible(compatible); });
    return found;
}

inline void register_devices(const hal::fdt::FdtView* fdt, Mailbox& mbox, uintptr_t direct_base) {
    g_device_count = 0;
    if (fdt) {
        (void)hal::fdt::discover_platform_devices(*fdt, g_devices, kMaxDevices, g_device_count);
    }
    // Append BCM2711 mailbox-backed devices and no-DTB (QEMU) fallbacks if absent.
    add_if_missing({.phys = kEmmc2Phys,   .size = 0x1000u,  .irq = kEmmc2Irq, .kind = abi::kPlatformSdhci});
    add_if_missing({.phys = kSdhciPhys,   .size = 0x1000u,  .irq = kEmmc2Irq, .kind = abi::kPlatformSdhci});
    add_if_missing({.phys = kDwc2Phys,    .size = 0x11000u, .irq = kDwc2Irq,  .kind = abi::kPlatformDwc2});
    add_if_missing({.phys = kPwm1Phys,    .size = 0x1000u,  .irq = 0u,        .kind = abi::kPlatformBcmPwmAudio, .clock_khz = 54000u});
    add_if_missing({.phys = kSdhciPhys,   .size = 0x1000u,  .irq = kEmmc2Irq, .kind = abi::kPlatformBcmSdioWifi});
    add_if_missing({.phys = kBtUartPhys,  .size = 0x1000u,  .irq = kUartIrq,  .kind = abi::kPlatformBcmBtUart});
    add_if_missing({.phys = kBsc1Phys,    .size = 0x1000u,  .irq = kI2cIrq,   .kind = abi::kPlatformBcmI2c});
    add_if_missing({.phys = kHdmiDdcPhys, .size = 0x1000u,  .irq = kI2cIrq,   .kind = abi::kPlatformBcmI2c});
    add_if_missing({.phys = kSpi0Phys,    .size = 0x1000u,  .irq = kSpiIrq,   .kind = abi::kPlatformBcmSpi});
    add_if_missing({.phys = kMboxPhys,    .size = 0x1000u,  .irq = 0u,        .kind = abi::kPlatformBcmThermal});
    add_if_missing({.phys = kMboxPhys,    .size = 0x1000u,  .irq = 0u,        .kind = abi::kPlatformBcmVc4Disp});
    if (fdt) {
        if (in_tree(*fdt, "brcm,bcm2711-genet-v5")) {
            hal::PlatformDevice genet{.phys = kGenetPhys, .size = 0x10000u, .irq = kGenetIrq, .kind = abi::kPlatformBcmGenet};
            (void)mbox.query_mac_address(direct_base, genet.mac);
            add_if_missing(genet);
        }
        // Power manager and the window from the hub of the V3D to its AXI bridge
        if (in_tree(*fdt, "brcm,2711-v3d")) {
            hal::PlatformDevice gpu{.phys = kV3dPhys, .size = 0x12000u, .irq = kV3dIrq, .kind = abi::kPlatformBcmV3d};
            hal::fdt::copy_compat_str(gpu.compat, "brcm,2711-v3d");
            add_if_missing(gpu);
            add_if_missing({.phys = kPmPhys, .size = 0x1000u, .irq = 0u, .kind = abi::kPlatformBcmPm});
        }
    }
}

} // namespace raspi4b
