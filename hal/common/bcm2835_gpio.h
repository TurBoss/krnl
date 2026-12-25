// GPIO pins of the BCM2835 to BCM2711, and the pin settings a device tree gives for them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "hal/fdt.h"

namespace hal::bcm {

// Revision code of the first B boards (0x02 and 0x03, and an overvoltage bit): their header has I2C 0 on GPIO 0 and 1.
constexpr bool first_header(uint32_t revision) { return (revision & 0x80FFFFu) == 0x02u || (revision & 0x80FFFFu) == 0x03u; }

// Offsets: BCM2835 ARM Peripherals 6.1, BCM2711 ARM Peripherals 5.2, Linux drivers/pinctrl/bcm/pinctrl-bcm2835.c:48-61
struct Gpio {
    uintptr_t base = 0;
    uint32_t pins = 54;
    bool pull_fields = false;             // BCM2711: two bits a pin, else the clocked sequence
    void (*wait_us)(uint32_t) = nullptr;

    // Values of a function select, as brcm,function has them
    enum Function : uint32_t { kIn = 0, kOut = 1, kAlt5 = 2, kAlt4 = 3, kAlt0 = 4, kAlt1 = 5, kAlt2 = 6, kAlt3 = 7 };
    enum Pull : uint32_t { kNone = 0, kDown = 1, kUp = 2 }; // brcm,pull and GPPUD
    static constexpr uint32_t kFsel = 0x00u, kSet = 0x1Cu, kClear = 0x28u, kPud = 0x94u, kPudClock = 0x98u, kPullFields = 0xE4u;

    volatile uint32_t& reg(uint32_t off) const { return *reinterpret_cast<volatile uint32_t*>(base + off); }

    void function(uint32_t pin, uint32_t fn) const {
        volatile uint32_t& r = reg(kFsel + pin / 10u * 4u);
        const uint32_t at = pin % 10u * 3u, old = r;
        r = (old & ~(7u << at)) | (fn & 7u) << at;
    }
    uint32_t function(uint32_t pin) const { return reg(kFsel + pin / 10u * 4u) >> pin % 10u * 3u & 7u; }

    void pull(uint32_t pin, uint32_t p) const {
        if (pull_fields) {
            volatile uint32_t& r = reg(kPullFields + pin / 16u * 4u);
            const uint32_t at = pin % 16u * 2u, value = p == kUp ? 1u : p == kDown ? 2u : 0u, old = r;
            r = (old & ~(3u << at)) | value << at;
            return;
        }
        reg(kPud) = p & 3u;
        wait_us(1); // 150 cycles of the core clock for set-up and hold
        reg(kPudClock + pin / 32u * 4u) = 1u << pin % 32u;
        wait_us(1);
        reg(kPudClock + pin / 32u * 4u) = 0u;
        reg(kPud) = 0u;
    }

    void drive(uint32_t pin, bool high) const {
        reg((high ? kSet : kClear) + pin / 32u * 4u) = 1u << pin % 32u;
        function(pin, kOut);
    }

    // A node with brcm,pins: one function and pull for all of them or one each
    bool apply(const fdt::Node& n) const {
        uint32_t pins_len = 0, fn_len = 0, pull_len = 0;
        const uint8_t* const list = n.prop("brcm,pins", &pins_len);
        const uint8_t* const fn = n.prop("brcm,function", &fn_len);
        const uint8_t* const pud = n.prop("brcm,pull", &pull_len);
        if (!list) return false;
        const auto value = [](const uint8_t* p, uint32_t len, uint32_t i) { return abi::rd_be32(p + (len >= (i + 1u) * 4u ? i * 4u : 0u)); };
        for (uint32_t i = 0; i < pins_len / 4u; ++i) {
            const uint32_t pin = abi::rd_be32(list + i * 4u);
            if (pin >= pins) continue;
            if (fn && fn_len >= 4u) function(pin, value(fn, fn_len, i));
            if (pud && pull_len >= 4u) pull(pin, value(pud, pull_len, i));
        }
        return true;
    }

    // The default state of a device: the nodes in its pinctrl-0
    void apply_default(const fdt::Node& device) const {
        uint32_t len = 0;
        const uint8_t* const refs = device.prop("pinctrl-0", &len);
        for (uint32_t i = 0; refs && i + 4u <= len; i += 4u) {
            fdt::Node pins_node;
            if (device.by_phandle(abi::rd_be32(refs + i), pins_node)) (void)apply(pins_node);
        }
    }
};

} // namespace hal::bcm
