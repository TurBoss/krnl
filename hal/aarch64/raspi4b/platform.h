// Raspberry Pi 4B (BCM2711, Cortex-A72, GIC-400) platform support
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/platform.h"
#include "hal/hal.h"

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
constexpr uint64_t kGicdPhys   = 0xFF841000ULL; // GIC-400 Distributor
constexpr uint64_t kGiccPhys   = 0xFF842000ULL; // GIC-400 CPU Interface

constexpr uint32_t kDwc2Irq    = 32u + 73u;  // GIC SPI 73 = INTID 105
constexpr uint32_t kI2cIrq     = 32u + 117u; // GIC SPI 117 = INTID 149 (BSC I2C)
constexpr uint32_t kSpiIrq     = 32u + 118u; // GIC SPI 118 = INTID 150 (SPI0)
constexpr uint32_t kUartIrq    = 32u + 121u; // GIC SPI 121 = INTID 153
constexpr uint32_t kEmmc2Irq   = 32u + 126u; // GIC SPI 126 = INTID 158
constexpr uint32_t kGenetIrq   = 32u + 157u; // GIC SPI 157 = INTID 189

inline uint32_t r32(uintptr_t addr) { return *reinterpret_cast<const volatile uint32_t*>(addr); }
inline void w32(uintptr_t addr, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(addr) = v; }

inline void uart_init(uintptr_t direct_base) {
    const uintptr_t u = direct_base + kUartPhys;
    w32(u + 0x30u, 0u);     // CR = 0 (disable)
    w32(u + 0x44u, 0x7FFu); // ICR clear all interrupts
    w32(u + 0x24u, 26u);    // IBRD (48 MHz / (16 * 115200) = 26.04)
    w32(u + 0x28u, 3u);     // FBRD
    w32(u + 0x2Cu, 0x70u);  // LCRH: 8N1 + FIFO enable
    w32(u + 0x30u, 0x301u); // CR: UARTEN | TXE | RXE
}

[[noreturn]] inline void reboot(uintptr_t direct_base) {
    const uintptr_t pm = direct_base + kPmPhys;
    constexpr uint32_t kPass = 0x5A000000u;
    w32(pm + 0x24u, kPass | 10u);   // PM_WDOG = 10 ticks
    w32(pm + 0x1Cu, (r32(pm + 0x1Cu) & ~0x30u) | kPass | 0x20u); // PM_RSTC full reset
    for (;;) asm volatile("wfe");
}

struct MboxFb {
    uint64_t phys = 0;
    uint32_t size = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t pitch = 0;
    uint32_t bpp = 0;
};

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
        if (pa >= 0x40000000ULL) return false;
        flush_cache(buf, sizeof(buf));

        const uintptr_t mbox = direct_base + kMboxPhys;
        const uint32_t msg = ((static_cast<uint32_t>(pa) | 0xC0000000u) & ~0xFu) | (ch & 0xFu);
        for (uint32_t i = 0; i < 100000u; ++i) {
            if ((r32(mbox + 0x18u) & 0x80000000u) == 0u) break; // STATUS.FULL
        }
        w32(mbox + 0x20u, msg); // WRITE

        for (uint32_t tries = 0; tries < 200000u; ++tries) {
            if (r32(mbox + 0x18u) & 0x40000000u) continue; // STATUS.EMPTY
            if (r32(mbox + 0x00u) == msg) {
                flush_cache(buf, sizeof(buf));
                return buf[1] == 0x80000000u;
            }
        }
        return false;
    }

    uint64_t query_arm_memory(uintptr_t direct_base) {
        buf[0] = 8u * 4u;
        buf[1] = 0u;
        buf[2] = 0x00010005u; // Get ARM memory
        buf[3] = 8u;
        buf[4] = 0u;
        buf[5] = 0u; // base
        buf[6] = 0u; // size
        buf[7] = 0u; // end tag
        if (!call(direct_base, 8u)) return 0;
        const uint64_t size = buf[6];
        return size;
    }

    bool query_mac_address(uintptr_t direct_base, uint8_t mac[6]) {
        buf[0] = 8u * 4u;
        buf[1] = 0u;
        buf[2] = 0x00010003u; // Get board MAC address
        buf[3] = 8u;
        buf[4] = 0u;
        buf[5] = 0u;
        buf[6] = 0u;
        buf[7] = 0u;
        if (!call(direct_base, 8u)) return false;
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
        buf[0]  = 35u * 4u;
        buf[1]  = 0u;
        buf[2]  = 0x00048003u; // Set physical width/height
        buf[3]  = 8u;
        buf[4]  = 8u;
        buf[5]  = width;
        buf[6]  = height;
        buf[7]  = 0x00048004u; // Set virtual width/height
        buf[8]  = 8u;
        buf[9]  = 8u;
        buf[10] = width;
        buf[11] = height;
        buf[12] = 0x00048009u; // Set virtual offset
        buf[13] = 8u;
        buf[14] = 8u;
        buf[15] = 0u;
        buf[16] = 0u;
        buf[17] = 0x00048005u; // Set depth
        buf[18] = 4u;
        buf[19] = 4u;
        buf[20] = 32u;
        buf[21] = 0x00048006u; // Set pixel order (0 = BGR -> XRGB8888 in LE)
        buf[22] = 4u;
        buf[23] = 4u;
        buf[24] = 0u;
        buf[25] = 0x00040001u; // Allocate framebuffer
        buf[26] = 8u;
        buf[27] = 4u;
        buf[28] = 4096u;
        buf[29] = 0u;
        buf[30] = 0x00040008u; // Get pitch
        buf[31] = 4u;
        buf[32] = 0u;
        buf[33] = 0u;
        buf[34] = 0u;          // End tag

        if (!call(direct_base, 8u)) return fb;
        const uint32_t addr = buf[28] & 0x3FFFFFFFu;
        if (!addr || !buf[33]) return fb;
        fb.phys   = addr;
        fb.size   = buf[29] ? buf[29] : buf[33] * buf[6];
        fb.width  = buf[5];
        fb.height = buf[6];
        fb.pitch  = buf[33];
        fb.bpp    = buf[20];
        return fb;
    }

    uint32_t query_tag_u32(uintptr_t direct_base, uint32_t tag, uint32_t id) {
        buf[0] = 8u * 4u;
        buf[1] = 0u;
        buf[2] = tag;
        buf[3] = 8u;
        buf[4] = 4u;
        buf[5] = id;
        buf[6] = 0u;
        buf[7] = 0u;
        if (!call(direct_base, 8u)) return 0u;
        return buf[6];
    }

    uint32_t query_temperature_mc(uintptr_t direct_base) {
        return query_tag_u32(direct_base, 0x00030006u, 0u);
    }

    uint32_t query_max_temperature_mc(uintptr_t direct_base) {
        return query_tag_u32(direct_base, 0x0003000Au, 0u);
    }

    uint32_t query_arm_clock_hz(uintptr_t direct_base) {
        return query_tag_u32(direct_base, 0x00030002u, 3u);
    }

    uint32_t query_arm_max_clock_hz(uintptr_t direct_base) {
        return query_tag_u32(direct_base, 0x00030004u, 3u);
    }

    uint32_t query_arm_min_clock_hz(uintptr_t direct_base) {
        return query_tag_u32(direct_base, 0x00030007u, 3u);
    }

    uint32_t set_arm_clock_hz(uintptr_t direct_base, uint32_t hz) {
        buf[0] = 9u * 4u;
        buf[1] = 0u;
        buf[2] = 0x00038002u; // Set clock rate
        buf[3] = 12u;
        buf[4] = 12u;
        buf[5] = 3u; // ARM clock ID
        buf[6] = hz;
        buf[7] = 0u; // skip_turbo = 0
        buf[8] = 0u; // end tag
        if (!call(direct_base, 8u)) return 0u;
        return buf[6];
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

inline hal::PlatformDevice g_devices[16]{};
inline uint32_t g_device_count = 0;

inline void register_devices(bool have_dtb, Mailbox& mbox, uintptr_t direct_base) {
    g_device_count = 0;
    g_devices[g_device_count++] = {.phys = kEmmc2Phys,   .size = 0x1000u,  .irq = kEmmc2Irq, .kind = abi::kPlatformSdhci};
    g_devices[g_device_count++] = {.phys = kSdhciPhys,   .size = 0x1000u,  .irq = kEmmc2Irq, .kind = abi::kPlatformSdhci};
    g_devices[g_device_count++] = {.phys = kDwc2Phys,    .size = 0x11000u, .irq = kDwc2Irq,  .kind = abi::kPlatformDwc2};
    g_devices[g_device_count++] = {.phys = kPwm1Phys,    .size = 0x1000u,  .irq = 0u,        .kind = abi::kPlatformBcmPwmAudio, .clock_khz = 54000u};
    g_devices[g_device_count++] = {.phys = kSdhciPhys,   .size = 0x1000u,  .irq = kEmmc2Irq, .kind = abi::kPlatformBcmSdioWifi};
    g_devices[g_device_count++] = {.phys = kBtUartPhys,  .size = 0x1000u,  .irq = kUartIrq,  .kind = abi::kPlatformBcmBtUart};
    g_devices[g_device_count++] = {.phys = kBsc1Phys,    .size = 0x1000u,  .irq = kI2cIrq,   .kind = abi::kPlatformBcmI2c};
    g_devices[g_device_count++] = {.phys = kHdmiDdcPhys, .size = 0x1000u,  .irq = kI2cIrq,   .kind = abi::kPlatformBcmI2c};
    g_devices[g_device_count++] = {.phys = kSpi0Phys,    .size = 0x1000u,  .irq = kSpiIrq,   .kind = abi::kPlatformBcmSpi};
    g_devices[g_device_count++] = {.phys = kMboxPhys,    .size = 0x1000u,  .irq = 0u,        .kind = abi::kPlatformBcmThermal};
    g_devices[g_device_count++] = {.phys = kMboxPhys,    .size = 0x1000u,  .irq = 0u,        .kind = abi::kPlatformBcmVc4Disp};
    if (have_dtb) {
        auto& genet = g_devices[g_device_count++];
        genet = {.phys = kGenetPhys, .size = 0x10000u, .irq = kGenetIrq, .kind = abi::kPlatformBcmGenet};
        (void)mbox.query_mac_address(direct_base, genet.mac);
    }
}

} // namespace raspi4b
