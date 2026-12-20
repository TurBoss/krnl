// Rockchip RK3326 / R36S Handheld GPIO + SARADC gamepad input driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/input.h"
#include "abi/platform.h"
#include "common/klog.h"
#include "common/pci_client.h"
#include "drivers/hid_drv.h"

namespace hid {
namespace {

// Rockchip GPIO bank stride = 64 KiB (GPIO0=0x00000, GPIO1=0x10000, GPIO2=0x20000, GPIO3=0x30000)
// EXT_PORTA (+0x50) reads current pin levels (active-low buttons on R36S).
constexpr uint32_t kGpioExtPortA = 0x50u;

// RK3326 10-bit SARADC sits at 0xFF288000 = +0x48000 from GPIO0 (0xFF240000).
constexpr uint32_t kSaradcOff    = 0x48000u;
constexpr uint32_t kSaradcData   = 0x00u;
constexpr uint32_t kSaradcStas   = 0x04u;
constexpr uint32_t kSaradcCtrl   = 0x08u;
constexpr uint32_t kSaradcDlyPu  = 0x0Cu;

struct ButtonMap {
    uint8_t bank;     // GPIO bank 0..3
    uint8_t pin;      // pin 0..31 (PA0..PD7)
    uint16_t keycode; // abi::kKey* / ASCII keycode emitted to hid-srv
    uint8_t ascii;
};

// Standard R36S (Odroid Go Advance / RK3326) active-low GPIO button wiring:
//   GPIO1_PB4..PB7 (pins 12..15): D-pad Up, Down, Left, Right
//   GPIO1_PA2/PA5/PA6/PA7 (pins 2,5,6,7): A, B, X, Y
//   GPIO2_PA6/PA7 (pins 6,7): L1, R1; GPIO2_PA2/PA3 (pins 2,3): L2, R2
//   GPIO3_PB1/PB2/PB4 (pins 9,10,12): Select, Start, Fn
constexpr ButtonMap kButtons[] = {
    {1u, 12u, 103u, 0u},   // D-pad Up (KEY_UP)
    {1u, 13u, 108u, 0u},   // D-pad Down (KEY_DOWN)
    {1u, 14u, 105u, 0u},   // D-pad Left (KEY_LEFT)
    {1u, 15u, 106u, 0u},   // D-pad Right (KEY_RIGHT)
    {1u,  2u,  28u, '\n'}, // A (KEY_ENTER)
    {1u,  5u,   1u, 27u},  // B (KEY_ESC)
    {1u,  6u,  45u, 'x'},  // X (KEY_X)
    {1u,  7u,  44u, 'z'},  // Y (KEY_Z)
    {2u,  6u,  16u, 'q'},  // L1 (KEY_Q)
    {2u,  7u,  18u, 'e'},  // R1 (KEY_E)
    {2u,  2u,   2u, '1'},  // L2 (KEY_1)
    {2u,  3u,   3u, '2'},  // R2 (KEY_2)
    {3u,  9u,  15u, '\t'}, // Select (KEY_TAB)
    {3u, 10u,  57u, ' '},  // Start (KEY_SPACE)
    {3u, 12u, 102u, 0u},   // Fn (KEY_HOME)
};

struct RkGamepad {
    HidDev dev{};
    uintptr_t base = 0;
    uint32_t prev_mask = 0;

    uint32_t r32(uint32_t off) const {
        return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(base + off));
    }
    void w32(uint32_t off, uint32_t v) {
        *reinterpret_cast<volatile uint32_t*>(base + off) = abi::cpu_to_le32(v);
    }

    uint16_t read_adc(uint32_t ch) {
        w32(kSaradcOff + kSaradcDlyPu, 8u);
        w32(kSaradcOff + kSaradcCtrl, (1u << 3) | (ch & 7u)); // POWER_CTRL | channel
        for (uint32_t i = 0; i < 10000u; ++i) {
            if ((r32(kSaradcOff + kSaradcStas) & 1u) == 0u) break; // wait not busy
        }
        return static_cast<uint16_t>(r32(kSaradcOff + kSaradcData) & 0x3FFu);
    }
};

void poll_gamepad(HidDev* self, abi::IoRing&, const EventSink& sink) {
    auto* g = reinterpret_cast<RkGamepad*>(self);
    uint32_t banks[4]{};
    for (uint32_t b = 0; b < 4u; ++b) banks[b] = g->r32(b * 0x10000u + kGpioExtPortA);

    uint32_t cur_mask = 0;
    constexpr size_t kCount = sizeof(kButtons) / sizeof(kButtons[0]);
    for (size_t i = 0; i < kCount; ++i) {
        const bool down = (banks[kButtons[i].bank] & (1u << kButtons[i].pin)) == 0u; // active-low
        if (down) cur_mask |= (1u << i);
        const bool was = (g->prev_mask & (1u << i)) != 0u;
        if (down != was && sink.push_kbd) {
            abi::InputEvent ev{};
            ev.type = static_cast<uint16_t>(abi::InputEvType::kKey);
            ev.code = kButtons[i].keycode;
            ev.value = down ? 1 : 0;
            ev.ascii = down ? kButtons[i].ascii : 0u;
            sink.push_kbd(sink.ctx, ev);
        }
    }
    g->prev_mask = cur_mask;

    // Poll left analog stick (SARADC ch1=LX, ch2=LY) with center=512, deadzone=96 -> relative mouse movement.
    if (sink.push_mouse) {
        const int32_t lx = static_cast<int32_t>(g->read_adc(1u)) - 512;
        const int32_t ly = static_cast<int32_t>(g->read_adc(2u)) - 512;
        const int32_t dx = (lx > 96 || lx < -96) ? (lx / 64) : 0;
        const int32_t dy = (ly > 96 || ly < -96) ? (ly / 64) : 0;
        if (dx != 0) {
            abi::InputEvent ev{};
            ev.type = static_cast<uint16_t>(abi::InputEvType::kRel);
            ev.code = 0u;
            ev.value = dx;
            sink.push_mouse(sink.ctx, ev);
        }
        if (dy != 0) {
            abi::InputEvent ev{};
            ev.type = static_cast<uint16_t>(abi::InputEvType::kRel);
            ev.code = 1u;
            ev.value = dy;
            sink.push_mouse(sink.ctx, ev);
        }
    }
}

} // namespace

HidDev* probe_rk_gamepad(abi::IoRing& ring) {
    abi::PlatformDevInfo found{};
    bool ok = false;
    usr::for_each_platform_dev(ring, [&](uint32_t, const abi::PlatformDevInfo& info) {
        found = info;
        ok = true;
        return false;
    }, abi::kPlatformRkGamepad);
    if (!ok || !found.mmio_va || found.mmio_size < 0x49000u) return nullptr;

    static RkGamepad pad{};
    pad.base = static_cast<uintptr_t>(found.mmio_va);
    pad.prev_mask = 0;
    pad.dev.name = "rk3326-r36s-gamepad";
    pad.dev.hw_present = true;
    pad.dev.poll_ms = 16u;
    pad.dev.poll_hw = poll_gamepad;
    usr::KlogLine(ring).s("rk-gamepad: R36S GPIO + SARADC gamepad ready");
    return &pad.dev;
}

} // namespace hid
