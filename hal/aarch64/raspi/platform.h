// Devices of the Raspberry Pi 3, 4 and 5: from the device tree, or the ones QEMU has when it passes none
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/platform.h"
#include "board.h"
#include "../../common/fdt_platform.h"
#include "../../common/percpu.h"

namespace raspi4b {

using raspi::r32, raspi::w32;
constexpr uint64_t kGpioPhys = 0xFE200000u, kCprmanPhys = 0xFE101000u;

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

} // namespace raspi4b

namespace raspi {

using hal::fdt::FdtView;
using hal::fdt::Node;

// Reading the registers of a block that the device tree disables, as QEMU does with those it lacks, is a bus error
inline bool in_tree(const FdtView& fdt, const char* compatible) {
    bool found = false;
    fdt.walk([&](const Node& n) { found |= n.is_okay() && n.has_compatible(compatible); });
    return found;
}

inline bool find(const FdtView& fdt, const char* compatible, Node& out) {
    bool found = false;
    fdt.walk([&](const Node& n) {
        if (!found && n.is_okay() && n.has_compatible(compatible)) out = n, found = true;
    });
    return found;
}

// fn(parent, child) for the children of okay nodes with this compatible string
template <class Fn>
inline void for_each_child_of(const FdtView& fdt, const char* parent_compatible, Fn&& fn) {
    fdt.walk([&](const Node& n) {
        Node parent;
        if (n.depth > 1 && n.is_okay() && n.ancestor(n.depth - 1u, parent) && parent.is_okay() && parent.has_compatible(parent_compatible))
            fn(parent, n);
    });
}

struct Platform {
    hal::PlatformDevice* devices = nullptr;
    size_t count = 0, capacity = 0;
    uintptr_t direct = 0;
    Mailbox* mbox = nullptr;
    uint64_t console = 0; // physical address of its UART

    hal::PlatformDevice* add(const hal::PlatformDevice& dev) {
        for (size_t i = 0; i < count; ++i)
            if (devices[i].kind == dev.kind && devices[i].phys == dev.phys) return &devices[i];
        if (count == capacity) {
            ++hal::fdt::g_platform_dropped;
            return nullptr;
        }
        return &(devices[count++] = dev);
    }

    // An output named by a "...-gpios" property: of the GPIO block, or of the expander behind the firmware
    void drive(const Node& owner, const char* prop, bool active) const {
        uint32_t len = 0;
        const uint8_t* const ref = owner.prop(prop, &len);
        Node ctl;
        if (!ref || len < 12u || !owner.by_phandle(abi::rd_be32(ref), ctl)) return;
        const uint32_t pin = abi::rd_be32(ref + 4);
        const bool high = active != ((abi::rd_be32(ref + 8) & 1u) != 0); // GPIO_ACTIVE_LOW
        if (ctl.has_compatible("raspberrypi,firmware-gpio")) (void)mbox->drive_expander(direct, pin, high);
        else if (ctl.has_compatible("brcm,bcm2835-gpio") || ctl.has_compatible("brcm,bcm2711-gpio")) gpio(direct).drive(pin, high);
    }

    // Files of the wireless chip are named after the board. On the BCM2711 the line belongs to the host of the card slot, too.
    static void wireless(const FdtView& fdt, hal::PlatformDevice& dev) {
        dev.kind = abi::kPlatformBcmSdioWifi;
        if (is(Soc::kBcm2711)) dev.irq = 0;
        fdt.walk([&](const Node& n) {
            uint32_t len = 0;
            const uint8_t* const name = n.offset == 0 ? n.prop("compatible", &len) : nullptr;
            if (name && len) hal::fdt::copy_compat_str(dev.compat, reinterpret_cast<const char*>(name));
        });
    }

    // The slow clock of the wireless chip on GPCLK2, 19.2 MHz / 585.9375. The firmware normally has it running.
    // BCM2835 ARM Peripherals 6.3, Linux drivers/clk/bcm/clk-bcm2835.c:77
    void slow_clock() const {
        const uintptr_t cm = direct + g_board->peripherals + 0x101000u;
        constexpr uint32_t kPass = 0x5A000000u, kEnable = 1u << 4, kMash1 = 1u << 9, kOscillator = 1u;
        if (!is(Soc::kBcm2837) || (r32(cm + 0x80u) & kEnable)) return;
        w32(cm + 0x84u, kPass | 585u << 12 | 3840u);
        w32(cm + 0x80u, kPass | kMash1 | kOscillator);
        w32(cm + 0x80u, kPass | kMash1 | kEnable | kOscillator);
    }

    void discover_tree(const FdtView& fdt) {
        const uint32_t core_khz = is(Soc::kBcm2712) ? 0 : mbox->clock_hz(direct, hal::bcm::kClockCore) / 1000u;
        if (g_board->peripherals) {
            const hal::bcm::Gpio pins = gpio(direct);
            fdt.walk([&](const Node& n) {
                if (n.is_okay()) pins.apply_default(n);
                if (hal::fdt::detail::str_eq(n.name, "audio_pins")) (void)pins.apply(n); // firmware's tree: no device refers to them
            });
        }
        (void)hal::fdt::discover_platform_devices(fdt, devices, capacity, count, [&](const Node& n, hal::PlatformDevice& dev) {
            switch (dev.kind) {
            case abi::kPlatformBcmThermal:  // the driver asks the firmware
            case abi::kPlatformBcmV3d:
                return false;
            case abi::kPlatformBcmVc4Disp:
                dev.fdt_node = 0;
                return !is(Soc::kBcm2712);
            case abi::kPlatformBcmGenet:
                (void)mbox->query_mac_address(direct, dev.mac);
                break;
            case abi::kPlatformBcmI2c:
            case abi::kPlatformBcmSpi:      // clock-frequency there is that of the bus
                dev.clock_khz = core_khz;
                break;
            case abi::kPlatformBcmPwmAudio:
                return false;
            case abi::kPlatformBcmSdhost: {
                // The firmware changes the core clock with the load, so the card gets the divider for its maximum.
                uint32_t v[2]{hal::bcm::kClockCore, 0};
                if (mbox->tag(direct, hal::bcm::kTagGetMaxClockRate, v, 2)) dev.clock_khz = v[1] / 1000u;
                break;
            }
            case abi::kPlatformSdhci:
                dev.clock_khz = mbox->clock_hz(direct, n.has_compatible("brcm,bcm2711-emmc2") ? hal::bcm::kClockEmmc2 : hal::bcm::kClockEmmc) / 1000u;
                // The host of the wireless chip: the firmware's tree does not list the chip itself
                if (n.has_compatible("brcm,bcm2835-sdhci") && n.prop("non-removable")) wireless(fdt, dev);
                break;
            default:
                break;
            }
            return true;
        });
        constexpr const char* kSdioHosts[] = {"brcm,bcm2835-sdhci", "brcm,bcm2712-sdhci"};
        for (const char* host : kSdioHosts) {
            for_each_child_of(fdt, host, [&](const Node& parent, const Node& child) {
                if (!child.has_compatible("brcm,bcm4329-fmac")) return;
                uint64_t base = 0, size = 0;
                if (!parent.get_reg_phys(0, base, size)) return;
                for (size_t i = 0; i < count; ++i)
                    if (devices[i].phys == base && devices[i].kind == abi::kPlatformSdhci) wireless(fdt, devices[i]);
                Node power;
                if (!parent.by_phandle(parent.prop_u32("mmc-pwrseq"), power)) return;
                slow_clock();
                drive(power, "reset-gpios", true);
                wait_us(10000);
                drive(power, "reset-gpios", false);
                wait_us(power.prop_u32("post-power-on-delay-ms") * 1000u);
            });
        }
        for_each_child_of(fdt, "arm,pl011", [&](const Node& parent, const Node& child) {
            uint64_t base = 0, size = 0;
            uint32_t irq = 0;
            if (!hal::fdt::detail::str_starts_with(child.name, "bluetooth") || !parent.get_reg_phys(0, base, size) || base == console) return;
            (void)parent.first_irq(irq);
            drive(child, "shutdown-gpios", true);
            hal::PlatformDevice bt{.phys = base, .size = static_cast<uint32_t>(size), .irq = irq, .kind = abi::kPlatformBcmBtUart,
                                   .clock_khz = mbox->clock_hz(direct, hal::bcm::kClockUart) / 1000u};
            bt.fdt_node = parent.offset + 1u;
            (void)add(bt);
        });
    }

    // The peripherals of the BCM2835 and its successors at their place in this one
    void add_vc(uint32_t offset, uint32_t size, uint32_t irq, uint32_t kind, uint32_t clock_khz = 0) {
        (void)add({.phys = g_board->peripherals + offset, .size = size, .irq = irq, .kind = kind, .clock_khz = clock_khz});
    }

    // fdt: null when it has no devices, as the one of "make run"
    void discover(const FdtView* fdt, uintptr_t direct_base, Mailbox& mailbox, hal::MemMap& mem, uint64_t limit) {
        direct = direct_base;
        mbox = &mailbox;
        capacity = 24; // those below, that no tree describes
        if (fdt) fdt->walk([&](const Node& n) { capacity += n.is_okay() && hal::fdt::match_platform_kind(n) != 0; });
        devices = static_cast<hal::PlatformDevice*>(mem.alloc(capacity * sizeof(hal::PlatformDevice), limit));
        if (!devices) {
            hal::fdt::g_platform_dropped = capacity;
            capacity = 0;
            return;
        }
        if (fdt) discover_tree(*fdt);
        if (is(Soc::kBcm2712)) return;

        uint32_t usb_on[2]{hal::bcm::kPowerUsb, 3u}; // on, and wait for it
        (void)mbox->tag(direct, hal::bcm::kTagSetPowerState, usb_on, 2);
        const bool pi4 = is(Soc::kBcm2711);
        // QEMU disables what it lacks, and has the card of its Raspberry Pi 4 at the host of the wireless chip
        for (size_t i = 0; fdt && pi4 && i < count; ++i) {
            if (devices[i].kind != abi::kPlatformBcmSdioWifi || in_tree(*fdt, "brcm,bcm2711-genet-v5")) continue;
            devices[i].kind = abi::kPlatformSdhci;
            devices[i].irq = 32u + 126u;
        }
        const uint32_t core_khz = mbox->clock_hz(direct, hal::bcm::kClockCore) / 1000u;
        const uint32_t i2c_irq = pi4 ? 32u + 117u : 53u;
        if (!fdt) {
            const uint32_t sdhci_irq = pi4 ? 32u + 126u : 62u;
            if (pi4) add_vc(0x340000u, 0x1000u, sdhci_irq, abi::kPlatformSdhci, mbox->clock_hz(direct, hal::bcm::kClockEmmc2) / 1000u);
            add_vc(0x300000u, 0x1000u, sdhci_irq, abi::kPlatformSdhci, mbox->clock_hz(direct, hal::bcm::kClockEmmc) / 1000u);
        }
        add_vc(0x980000u, 0x11000u, pi4 ? 32u + 73u : 9u, abi::kPlatformDwc2);
        add_vc(0x804000u, 0x1000u, i2c_irq, abi::kPlatformBcmI2c, core_khz); // GPIO 2 and 3
        if (pi4) add_vc(0xF04500u, 0x100u, i2c_irq, abi::kPlatformBcmI2c, core_khz); // of the first HDMI port
        add_vc(0x204000u, 0x1000u, pi4 ? 32u + 118u : 54u, abi::kPlatformBcmSpi, core_khz);
        add_vc(0x00B880u, 0x40u, 0u, abi::kPlatformBcmVc4Disp);
        const hal::bcm::Gpio pins = gpio(direct);
        constexpr uint8_t kHeaderPins[] = {2, 3, 7, 8, 9, 10, 11}; // I2C 1 and SPI 0
        for (const uint32_t pin : kHeaderPins) pins.function(pin, hal::bcm::Gpio::kAlt0);
        if (pi4) {
            raspi4b::enable_pwm_audio(direct);
            add_vc(0x20C800u, 0x28u, 0u, abi::kPlatformBcmPwmAudio, 54000u);
            add_vc(0x00B880u, 0x40u, 0u, abi::kPlatformBcmThermal);
        }
        if (fdt && pi4) discover_v3d(*fdt);
    }

    // Power manager and the window from the hub of the V3D to its AXI bridge
    void discover_v3d(const FdtView& fdt) {
        Node n;
        uint32_t irq = 0;
        if (!find(fdt, "brcm,2711-v3d", n) || !n.first_irq(irq)) return;
        hal::PlatformDevice gpu{.phys = 0xFEC00000u, .size = 0x12000u, .irq = irq, .kind = abi::kPlatformBcmV3d};
        hal::fdt::copy_compat_str(gpu.compat, "brcm,2711-v3d");
        (void)add(gpu);
        (void)add({.phys = g_board->pm, .size = 0x1000u, .irq = 0u, .kind = abi::kPlatformBcmPm});
    }
};

} // namespace raspi
