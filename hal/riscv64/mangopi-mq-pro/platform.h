// Platform device discovery and clocks for Allwinner D1 / MangoPi MQ-Pro (sun20i-d1)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "../common/platform.h"
#include "abi/platform.h"
#include "hal/fdt.h"
#include "hal/hal.h"

namespace d1 {

// Allwinner D1 / D1s (sun20i-d1) peripheral MMIO bases (all below 1 GiB direct MMIO map).
constexpr uint64_t kPioBase     = 0x02000000;
constexpr uint64_t kCcuBase     = 0x02001000;
constexpr uint64_t kTwi0Base    = 0x02502000;
constexpr uint64_t kTwi3Base    = 0x02502C00;
constexpr uint64_t kMmc0Base    = 0x04020000;
constexpr uint64_t kUsb0Phy     = 0x04100400; // OTG/PHY0 sysctl (route at +0x20, PHY_CTL at +0x410)
constexpr uint64_t kUsb0Ehci    = 0x04101000;
constexpr uint64_t kUsb0Ohci    = 0x04101400;
constexpr uint64_t kUsb0Pmu     = 0x04101800; // HCI_ICR (+0x00)
constexpr uint64_t kUsb1Ehci    = 0x04200000;
constexpr uint64_t kUsb1Ohci    = 0x04200400;
constexpr uint64_t kUsb1Pmu     = 0x04200800; // HCI_ICR (+0x00), PHY_CTL (+0x10)
constexpr uint64_t kEmacBase    = 0x04500000;
constexpr uint64_t kDe2Base     = 0x05000000; // DE2 top (+0), Mixer0 (+0x100000), TCON-TOP (+0x460000), TCON-TV0 (+0x470000), DW-HDMI (+0x500000)
constexpr uint32_t kDe2Span     = 0x00600000; // 0x05000000..0x055FFFFF
constexpr uint64_t kRtcBase     = 0x07090000;

struct Platform {
    hal::PlatformDevice devices[16]{}; // MMC0, USB0/1 EHCI+OHCI, EMAC, TWI0..3, DE2
    uint32_t count = 0;
    uint64_t rtc_base = kRtcBase;
    bool has_de2 = false;

    void on_node(const hal::fdt::Node& node) {
        if (!node.is_okay()) return;
        if (node.has_compatible("allwinner,sun20i-d1-rtc")) {
            uint64_t base = 0, size = 0;
            if (node.get_reg(0, base, size) && base) rtc_base = base;
            return;
        }
        if (count == sizeof(devices) / sizeof(devices[0])) return;

        if (node.has_compatible("allwinner,sun20i-d1-display-engine") ||
            node.has_compatible("allwinner,sun20i-d1-de2") ||
            node.has_compatible("allwinner,sun20i-d1-de2-mixer-0")) {
            if (!has_de2) {
                has_de2 = true;
                devices[count++] = {kDe2Base, kDe2Span, 0, abi::kPlatformSunxiDe2};
            }
            return;
        }

        uint32_t kind = 0;
        if (node.has_compatible("allwinner,sun20i-d1-mmc")) kind = abi::kPlatformSunxiMmc;
        else if (node.has_compatible("allwinner,sun20i-d1-ehci") || node.has_compatible("generic-ehci"))
            kind = abi::kPlatformEhci;
        else if (node.has_compatible("allwinner,sun20i-d1-ohci") || node.has_compatible("generic-ohci"))
            kind = abi::kPlatformOhci;
        else if (node.has_compatible("allwinner,sun20i-d1-emac")) kind = abi::kPlatformSun8iEmac;
        else if (node.has_compatible("allwinner,sun20i-d1-i2c") ||
                 node.has_compatible("allwinner,sun6i-a31-i2c") ||
                 node.has_compatible("marvell,mv64xxx-i2c"))
            kind = abi::kPlatformSunxiTwi;
        else return;

        uint64_t base = 0, size = 0;
        uint32_t irq = 0;
        if (!node.get_reg(0, base, size) || !base || !size || size > 0x10000) return;
        // Only MMC0 is the microSD socket. MMC1 (0x04021000) is wired to the SDIO Wi-Fi module.
        if (kind == abi::kPlatformSunxiMmc && (base != kMmc0Base || size != 0x1000)) return;
        if (kind == abi::kPlatformEhci && base != kUsb0Ehci && base != kUsb1Ehci) return;
        if (kind == abi::kPlatformOhci && base != kUsb0Ohci && base != kUsb1Ohci) return;
        if (kind == abi::kPlatformSun8iEmac && base != kEmacBase) return;
        if (kind == abi::kPlatformSunxiTwi &&
            (base < kTwi0Base || base > kTwi3Base || ((base - kTwi0Base) & 0x3FFu) != 0 || size > 0x1000))
            return;
        if (kind != abi::kPlatformSunxiTwi && (!node.first_irq(irq) || !irq)) return;
        if (kind == abi::kPlatformSunxiTwi) (void)node.first_irq(irq);

        auto& dev = devices[count++];
        dev = {base, static_cast<uint32_t>(size), irq, kind};
        if (kind == abi::kPlatformSun8iEmac) {
            uint32_t len = 0;
            const auto* mac = node.prop("local-mac-address", &len);
            if (!mac || len != sizeof(dev.mac)) mac = node.prop("mac-address", &len);
            if (mac && len == sizeof(dev.mac)) {
                for (size_t i = 0; i < len; ++i) dev.mac[i] = mac[i];
            }
        }
    }

    static volatile uint32_t* reg32(uint64_t pa) {
        return reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(pa));
    }

    static void update(uint64_t pa, uint32_t clear, uint32_t set) {
        volatile uint32_t* r = reg32(pa);
        *r = (*r & ~clear) | set;
    }

    static uint32_t apb1_khz() {
        // APB1_CLK_REG (+0x524): [25:24] src (0=HOSC 24M, 3=PLL_PERI_1X 600M), [9:8] N (2^N), [4:0] M-1.
        const uint32_t reg = *reg32(kCcuBase + 0x524);
        const uint32_t src = (reg >> 24) & 3u;
        const uint32_t n = 1u << ((reg >> 8) & 3u);
        const uint32_t m = (reg & 0x1Fu) + 1u;
        const uint32_t div = n * m;
        if (!div) return 24000u;
        if (src == 0u) return 24000u / div;
        if (src == 3u) return 600000u / div;
        return 24000u;
    }

    void enable() {
        // Ensure the fixed D1 DE2 / TCON-TV0 / DW-HDMI subsystem is exposed even if U-Boot's DTB omits it.
        if (!has_de2 && count < sizeof(devices) / sizeof(devices[0])) {
            has_de2 = true;
            devices[count++] = {kDe2Base, kDe2Span, 0, abi::kPlatformSunxiDe2};
        }

        uint32_t usb = 0;
        uint32_t twi = 0;
        bool ethernet = false;
        bool display = false;
        for (uint32_t i = 0; i < count; ++i) {
            auto& dev = devices[i];
            if (dev.kind == abi::kPlatformSunxiMmc) {
                // NCAT2 PIO: bank stride 0x30; Port F = bank 5 (PF0..PF5 = SDC0 func 2, PF6 = active-low CD input).
                constexpr uint64_t pf = kPioBase + 5 * 0x30;
                update(pf + 0x00, 0x0fffffffu, 0x00222222u); // PF0..PF5 func 2, PF6 input (0)
                update(pf + 0x14, 0x00ffffffu, 0x00222222u); // PF0..PF5 drive level 2 (30 mA)
                update(pf + 0x24, 0x00003fffu, 0x00001555u); // PF0..PF6 pull-up (NCAT2 PULL0 at +0x24)
                dev.media_present = [] {
                    return !(*reg32(kPioBase + 5 * 0x30 + 0x10) & (1u << 6));
                };

                // SMHC_BGR_REG (+0x84C): bit 0 = SMHC0 gate, bit 16 = SMHC0 reset.
                constexpr uint32_t kGate = 1u << 0, kRst = 1u << 16;
                update(kCcuBase + 0x84c, kRst, 0);
                update(kCcuBase + 0x84c, 0, kGate);

                // PLL_PERI_CTRL_REG (+0x020): 2X = 24 MHz * N / (M * (P0 + 1)); 1X = 2X / 2.
                // Use PLL_PERI(1X) / 6 = 100 MHz (50 MHz card clock after /2) if locked at 600 MHz, else HOSC 24 MHz (12 MHz).
                const uint32_t pll = *reg32(kCcuBase + 0x020);
                const uint32_t n = ((pll >> 8) & 0xffu) + 1u;
                const uint32_t m = ((pll >> 1) & 1u) + 1u;
                const uint32_t p0 = ((pll >> 16) & 7u) + 1u;
                constexpr uint32_t kEn = 1u << 31, kLock = 1u << 28;
                const bool fast = (pll & (kEn | kLock)) == (kEn | kLock) && (n == 50u * m * p0);
                // SMHC0_CLK_REG (+0x830): bit 31 = gating, [25:24] = src (0=HOSC, 1=PLL_PERI_1X), [3:0] = M-1.
                update(kCcuBase + 0x830, ~0u, kEn | (fast ? ((1u << 24) | 5u) : 0u));
                dev.clock_khz = fast ? 50000 : 12000;
                asm volatile("fence iorw, iorw" ::: "memory");
                update(kCcuBase + 0x84c, 0, kRst);
            } else if (dev.kind == abi::kPlatformSun8iEmac) {
                ethernet = true;
            } else if (dev.kind == abi::kPlatformEhci || dev.kind == abi::kPlatformOhci) {
                usb |= (dev.phys < kUsb1Ehci) ? 1u : 2u;
            } else if (dev.kind == abi::kPlatformSunxiTwi) {
                const uint32_t idx = static_cast<uint32_t>((dev.phys - kTwi0Base) / 0x400u);
                if (idx < 4u) twi |= (1u << idx);
                dev.clock_khz = apb1_khz();
            } else if (dev.kind == abi::kPlatformSunxiDe2) {
                display = true;
            }
        }

        if (usb) {
            // USB0_CLK_REG (+0xA70) / USB1_CLK_REG (+0xA74): bit 31 = OHCI 12M gate, bit 30 = PHY reset, bit 24 = 24M/2.
            if (usb & 1u) update(kCcuBase + 0xa70, 0, (1u << 31) | (1u << 30) | (1u << 24));
            if (usb & 2u) update(kCcuBase + 0xa74, 0, (1u << 31) | (1u << 30) | (1u << 24));
            // USB_BGR_REG (+0xA8C): OHCI0/1 gate [1:0], EHCI0/1 gate [5:4], OHCI0/1 rst [17:16], EHCI0/1 rst [21:20].
            const uint32_t bgr = usb | (usb << 4) | (usb << 16) | (usb << 20);
            update(kCcuBase + 0xa8c, 0, bgr);

            // Route PHY0 to HCI (clear bit 0 of USB0_PHY_ROUTE at +0x420), release SIDDQ (bit 3) and enable AHB bursts.
            if (usb & 1u) {
                update(kUsb0Phy + 0x020, 1u, 0);
                update(kUsb0Phy + 0x410, 1u << 3, 0); // PHY0 SIDDQ = 0
                update(kUsb0Pmu + 0x000, 0, (7u << 8) | 1u); // ULPI bypass + AHB INCR bursts
            }
            if (usb & 2u) {
                update(kUsb1Pmu + 0x010, 1u << 3, 0); // PHY1 SIDDQ = 0
                update(kUsb1Pmu + 0x000, 0, (7u << 8) | 1u); // ULPI bypass + AHB INCR bursts
            }
        }

        if (ethernet) {
            // EMAC_BGR_REG (+0x97C): bit 0 = EMAC gate, bit 16 = EMAC reset. Keep U-Boot PHY/RGMII setup.
            update(kCcuBase + 0x97c, 0, (1u << 0) | (1u << 16));
        }

        if (twi) {
            // TWI_BGR_REG (+0x91C): gate bits [3:0], reset bits [19:16].
            update(kCcuBase + 0x91c, 0, twi | (twi << 16));
        }

        if (display) {
            // DE_CLK_REG (+0x600): if not already gated on by firmware, select PLL_PERI(2X)/4 (~300 MHz).
            if (!(*reg32(kCcuBase + 0x600) & (1u << 31))) {
                update(kCcuBase + 0x600, ~0u, (1u << 31) | (1u << 24) | 3u);
            }
            // DE_BGR_REG (+0x60C): bit 0 = DE gate, bit 16 = DE reset.
            update(kCcuBase + 0x60c, 0, (1u << 0) | (1u << 16));
            // DPSS_TOP_BGR_REG (+0xABC): bit 0 = DPSS_TOP gate, bit 16 = DPSS_TOP reset (TCON-TOP).
            update(kCcuBase + 0xabc, 0, (1u << 0) | (1u << 16));
            // TCON_TV_CLK_REG (+0xB80) & TCON_TV_BGR_REG (+0xB9C): bit 31 gate, bit 0 bus gate, bit 16 reset.
            update(kCcuBase + 0xb80, 0, 1u << 31);
            update(kCcuBase + 0xb9c, 0, (1u << 0) | (1u << 16));
            // HDMI_CLK_REG (+0xB00), HDMI_24M_CLK_REG (+0xB04), HDMI_BGR_REG (+0xB1C): gate + main/sub resets.
            update(kCcuBase + 0xb00, 0, 1u << 31);
            update(kCcuBase + 0xb04, 0, 1u << 31);
            update(kCcuBase + 0xb1c, 0, (1u << 0) | (1u << 16) | (1u << 17));
        }

        asm volatile("fence iorw, iorw" ::: "memory");
    }
};

} // namespace d1
