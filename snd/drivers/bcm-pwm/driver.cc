// BCM2711 / Raspberry Pi 4B PWM1 stereo analog 3.5mm audio jack driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "common/klog.h"
#include "common/pci_client.h"
#include "drivers/snd_drv.h"

namespace snd {
namespace {

// BCM2711 PWM1 registers (base 0xFE20C800, 4 KiB; GPIO40=Right PWM1_0, GPIO41=Left PWM1_1)
constexpr uint32_t kPwmCtl  = 0x00u;
constexpr uint32_t kPwmSta  = 0x04u;
constexpr uint32_t kPwmRng1 = 0x10u;
constexpr uint32_t kPwmFif1 = 0x18u;
constexpr uint32_t kPwmRng2 = 0x20u;

constexpr uint32_t kCtlPwen1 = 1u << 0;
constexpr uint32_t kCtlUsef1 = 1u << 5;
constexpr uint32_t kCtlClrf  = 1u << 6;
constexpr uint32_t kCtlPwen2 = 1u << 8;
constexpr uint32_t kCtlUsef2 = 1u << 13;
constexpr uint32_t kStaFull1 = 1u << 0;

struct BcmPwmDev : SndDev {
    volatile uint32_t* regs = nullptr;
    uint32_t range = 1125u; // 54 MHz / 48 kHz = 1125 counts

    uint32_t r32(uint32_t off) const { return abi::le32_to_cpu(regs[off / 4u]); }
    void w32(uint32_t off, uint32_t v) { regs[off / 4u] = abi::cpu_to_le32(v); }

    uint32_t encode_sample(int16_t s) const {
        const int32_t scaled = (static_cast<int32_t>(s) * static_cast<int32_t>(volume)) / 100;
        const uint32_t u = static_cast<uint32_t>(scaled + 32768);
        return (u * range) >> 16;
    }
};

int32_t pwm_write_pcm(SndDev* self, abi::IoRing&, const void* pcm, size_t bytes) {
    auto* d = static_cast<BcmPwmDev*>(self);
    if (!pcm || bytes < 4u) return 0;
    const auto* src = static_cast<const uint8_t*>(pcm);
    const size_t frames = bytes / 4u;
    size_t written = 0;
    for (size_t i = 0; i < frames; ++i) {
        // Wait briefly for FIFO room (2 entries per stereo frame: ch1=Right, ch2=Left).
        bool ready = false;
        for (uint32_t spin = 0; spin < 4000u; ++spin) {
            if ((d->r32(kPwmSta) & kStaFull1) == 0u) {
                ready = true;
                break;
            }
        }
        if (!ready) break;
        const int16_t left  = static_cast<int16_t>(abi::rd_le16(src + i * 4u));
        const int16_t right = static_cast<int16_t>(abi::rd_le16(src + i * 4u + 2u));
        d->w32(kPwmFif1, d->encode_sample(right)); // PWM1_0 (GPIO40 = Right)
        for (uint32_t spin = 0; spin < 4000u; ++spin) {
            if ((d->r32(kPwmSta) & kStaFull1) == 0u) break;
        }
        d->w32(kPwmFif1, d->encode_sample(left));  // PWM1_1 (GPIO41 = Left)
        ++written;
    }
    d->frames_played += written;
    return static_cast<int32_t>(written * 4u);
}

bool pwm_set_volume(SndDev* self, uint8_t vol) {
    self->volume = vol > 100u ? 100u : vol;
    return true;
}

uint32_t pwm_set_rate(SndDev* self, abi::IoRing&, uint32_t rate) {
    auto* d = static_cast<BcmPwmDev*>(self);
    if (rate < 8000u) rate = 8000u;
    if (rate > 48000u) rate = 48000u;
    const uint32_t rng = 54'000'000u / rate;
    d->range = rng > 64u ? rng : 64u;
    d->w32(kPwmRng1, d->range);
    d->w32(kPwmRng2, d->range);
    d->sample_rate = 54'000'000u / d->range;
    return d->sample_rate;
}

} // namespace

SndDev* probe_bcm_pwm_audio(abi::IoRing& ring) {
    static BcmPwmDev dev{};
    abi::PlatformDevInfo found{};
    bool ok = false;
    usr::for_each_platform_dev(ring, [&](uint32_t, const abi::PlatformDevInfo& info) {
        found = info;
        ok = true;
        return false;
    }, abi::kPlatformBcmPwmAudio);
    if (!ok || !found.mmio_va || found.mmio_size < 0x28u) return nullptr;

    dev.regs = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(found.mmio_va));
    const uint32_t clk_hz = found.clock_hz ? found.clock_hz : 54'000'000u;
    dev.range = clk_hz / 48000u;
    dev.w32(kPwmCtl, kCtlClrf);
    dev.w32(kPwmRng1, dev.range);
    dev.w32(kPwmRng2, dev.range);
    dev.w32(kPwmCtl, kCtlPwen1 | kCtlUsef1 | kCtlPwen2 | kCtlUsef2);

    dev.name = "bcm2711-pwm-audio";
    dev.hw_present = true;
    dev.sample_rate = clk_hz / dev.range;
    dev.channels = 2u;
    dev.bits = 16u;
    dev.volume = 85u;
    dev.write_pcm = pwm_write_pcm;
    dev.set_volume = pwm_set_volume;
    dev.set_rate = pwm_set_rate;
    usr::KlogLine(ring).s("bcm-pwm: Raspberry Pi 4B 3.5mm analog audio ready (").u(dev.sample_rate).s(" Hz)");
    return &dev;
}

} // namespace snd
