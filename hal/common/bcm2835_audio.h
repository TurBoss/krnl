// Headphone jack of the Raspberry Pi 1 to 4: its pins, the clock of the PWM block behind it and a DMA channel
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "abi/platform.h"
#include "bcm2835_gpio.h"
#include "fdt_platform.h"
#include "hal/bcm_mbox.h"
#include "hal/fdt.h"
#include "hal/hal.h"

namespace hal::bcm {

struct AudioJack {
    uint8_t left = 0, right = 0; // GPIO pins, both 0 without a jack
    bool pwm1 = false;           // the second PWM block, BCM2711 only
    bool present() const { return left != 0; }
    // Channel 1 of either block is GPIO 40.
    const char* compat() const { return left == 40u ? abi::kBcmAudioLeftRight : abi::kBcmAudioRightLeft; }
};

// By the revision code from the mailbox: bit 23 marks codes with a type field. The Zeros and compute modules have no jack.
constexpr AudioJack audio_jack(uint32_t revision) {
    constexpr AudioJack kFirst{40, 45}, kPlus{45, 40}, kPi3{41, 40}, kPi4{41, 40, true};
    if (revision & 1u << 23) {
        switch (revision >> 4 & 0xFFu) {
        case 0x00: case 0x01: return kFirst;             // A, B
        case 0x02: case 0x03: case 0x04: return kPlus;   // A+, B+, 2B
        case 0x08: case 0x0D: case 0x0E: return kPi3;    // 3B, 3B+, 3A+
        case 0x11: return kPi4;                          // 4B
        default: return {};
        }
    }
    const uint32_t code = revision & 0xFFFFu; // above it is the overvoltage bit
    if (code >= 0x02u && code <= 0x0Fu) return kFirst;
    return code == 0x10u || code == 0x12u || code == 0x13u || code == 0x15u ? kPlus : AudioJack{};
}

// Clock manager: Linux drivers/clk/bcm/clk-bcm2835.c:85,122-142,206-272,560-617, BCM2835 ARM Peripherals 6.3
template <typename Read32, typename Write32>
uint32_t start_pwm_clock(uintptr_t cm, uint32_t crystal_hz, bool bcm2711, Read32 rd32, Write32 wr32) {
    constexpr uint32_t kControl = 0x0A0u, kDivider = 0x0A4u, kPassword = 0x5A000000u, kEnable = 1u << 4, kBusy = 1u << 7;
    constexpr uint32_t kOscillator = 1u, kPllD = 6u, kPrescaler = 1u << 14;
    constexpr uint32_t kMaxHz = 125'000'000u;
    const uint32_t ctl = rd32(cm + 0x1140u), frac = rd32(cm + 0x1240u) & 0xFFFFFu, post = rd32(cm + 0x1540u) & 0xFFu;
    const uint32_t shift = !bcm2711 && (rd32(cm + 0x1054u) & kPrescaler) ? 1u : 0u, pre = ctl >> 12 & 7u;
    const uint64_t pll = pre ? (uint64_t{crystal_hz} * (((uint64_t{ctl & 0x3FFu} << 20) + frac) << shift) / pre) >> 20 : 0u;
    const uint32_t per = static_cast<uint32_t>(pll / (post ? post : 256u));
    const uint32_t source = per >= kMaxHz ? kPllD : kOscillator, from = per >= kMaxHz ? per : crystal_hz;
    const uint32_t divider = (from + kMaxHz - kMaxHz / 100u) / kMaxHz; // the PLL may be a few Hz above its nominal rate

    wr32(cm + kControl, kPassword | (rd32(cm + kControl) & 0xFu)); // the source stays until it stands still
    for (uint32_t i = 0; rd32(cm + kControl) & kBusy; ++i) if (i > 1'000'000u) return 0;
    wr32(cm + kDivider, kPassword | divider << 12);
    wr32(cm + kControl, kPassword | source);
    wr32(cm + kControl, kPassword | source | kEnable);
    return from / divider;
}

// Of those the firmware leaves to the ARM: a lite one is fast enough and leaves the others to 2D and wide transfers.
constexpr uint32_t audio_dma_channel(uint32_t free) {
    const uint32_t lite = free & 0x780u, any = lite ? lite : free & 0x7Fu;
    return any ? 31u - static_cast<uint32_t>(__builtin_clz(any)) : 32u;
}

// Adds the PWM block and its DMA channel as devices for the sound driver. `peri`: the peripherals, physical and mapped.
template <typename Tag, typename Add, typename Read32, typename Write32>
void setup_audio(uint64_t peri, const Gpio& gpio, uintptr_t map, uint32_t crystal_hz, bool bcm2711, Tag tag, Add add, Read32 rd32, Write32 wr32) {
    constexpr uint32_t kDma = 0x007000u, kDmaEnable = 0xFF0u, kClocks = 0x101000u, kPwm = 0x20C000u;
    uint32_t revision[2] = {}, channels[2] = {};
    if (!tag(kTagGetBoardRevision, revision) || !tag(kTagGetDmaChannels, channels)) return;
    const AudioJack jack = audio_jack(revision[0]);
    const uint32_t channel = audio_dma_channel(channels[0]);
    if (!jack.present() || channel >= 32u) return;
    const uint32_t hz = start_pwm_clock(map + kClocks, crystal_hz, bcm2711, rd32, wr32);
    if (!hz) return;
    gpio.function(jack.left, Gpio::kAlt0);
    gpio.function(jack.right, Gpio::kAlt0);
    wr32(map + kDma + kDmaEnable, rd32(map + kDma + kDmaEnable) | 1u << channel);

    hal::PlatformDevice pwm{.phys = peri + kPwm + (jack.pwm1 ? 0x800u : 0u), .size = 0x28u, .irq = 0u, .kind = abi::kPlatformBcmPwmAudio};
    pwm.clock_khz = hz / 1000u;
    hal::fdt::copy_compat_str(pwm.compat, jack.compat());
    add(pwm);
    add(hal::PlatformDevice{.phys = peri + kDma + channel * 0x100u, .size = 0x100u, .irq = 0u, .kind = abi::kPlatformBcmAudioDma});
}

} // namespace hal::bcm
