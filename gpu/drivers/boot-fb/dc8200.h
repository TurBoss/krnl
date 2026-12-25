// StarFive JH7110 DC8200 display controller scanout page flips
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/platform.h"
#include "common/klog.h"
#include "drivers/fb_drv.h"
#include "abi/vdso.h"

namespace fb::dc8200 {

// DC8200 VOUT registers (offsets from the 0x29400000 register block).
// U-Boot leaves the frame 0 plane scanning out the boot framebuffer;
// we only change its Y address and keep the rest of the mode setup intact.
struct Mixer {
    static constexpr uint32_t kAddress = 0x1400; // DC_FRAMEBUFFER_ADDRESS
    static constexpr uint32_t kStride = 0x1408;  // DC_FRAMEBUFFER_STRIDE
    static constexpr uint32_t kDisplayH = 0x1430; // hactive | htotal << 16
    static constexpr uint32_t kDisplayV = 0x1440; // vactive | vtotal << 16
    static constexpr uint32_t kConfigEx = 0x1CC0; // bit 12: shadow register enable
    static constexpr uint32_t kPanelConfigEx = 0x2518;

    volatile uint32_t* regs = nullptr;
    bool failed = false;
    uint32_t cfg_ex = 0;

    static constexpr uint32_t kIntAck = 0x10; // AQ_INTR_ACKNOWLEDGE: bit 0 pulses at vsync

    uint32_t read(uint32_t offset) const { return regs[offset / 4u]; }
    void write(uint32_t offset, uint32_t value) { regs[offset / 4u] = value; }

    void wait_vblank() const {
        (void)regs[kIntAck / 4u]; // drop any stale event, then wait for the next edge
        uint64_t t0 = 0, now = 0;
        (void)abi::vdso_monotonic_us(&t0);
        for (;;) {
            if (regs[kIntAck / 4u] & 1u) return;
            (void)abi::vdso_monotonic_us(&now);
            if (now - t0 > 50000u) return;
        }
    }

    bool show(const FbDev& fb, uint32_t off) {
        if (failed) return false;
        uint64_t addr = 0;
        if (off == 0u) {
            addr = fb.fb_dma;
        } else {
            if (off < fb.fb_bytes || !fb.scanout_span) return false;
            const uint64_t rel = off - fb.fb_bytes;
            if ((rel % fb.scanout_span) != 0u || rel / fb.scanout_span >= fb.scanout_count) return false;
            addr = fb.scanout_dma + rel;
        }
        if (addr == 0u || addr >= (1ULL << 32u)) return false;
        // Same sequencing as the Linux DC8200 driver commit: disable the
        // shadow registers, write the plane address, then enable them so the
        // new address is latched at the next frame boundary.  Wait for that
        // boundary before returning so the next frame renders into the buffer
        // that is no longer displayed.
        const uint32_t ex = regs[kConfigEx / 4u];
        const uint32_t panel = regs[kPanelConfigEx / 4u];
        regs[kConfigEx / 4u] = ex & ~(1u << 12u);
        regs[kPanelConfigEx / 4u] = panel | 1u;
        regs[kAddress / 4u] = static_cast<uint32_t>(addr);
        regs[kConfigEx / 4u] = ex | (1u << 12u);
        regs[kPanelConfigEx / 4u] = panel & ~1u;
        wait_vblank();
        return true;
    }
};

inline Mixer mixer{};

inline void attach(abi::IoRing& ring, FbDev& fb, uint64_t spare, uint32_t span, uint32_t count) {
    constexpr uint64_t limit = 1ULL << 32;
    if (count < 2u || count > 4u || !fb.fb_dma || !spare || fb.bpp != 32u ||
        fb.width == 0u || fb.height == 0u || fb.pitch != fb.width * 4u ||
        fb.fb_bytes != ((uint64_t{fb.pitch} * fb.height + 4095u) & ~4095ULL) ||
        span < fb.fb_bytes || span > (limit - fb.fb_bytes) / count || ((fb.fb_dma | spare | span) & 4095u) ||
        fb.fb_dma > limit - fb.fb_bytes || spare > limit - count * span ||
        (spare < fb.fb_dma + fb.fb_bytes && spare + count * span > fb.fb_dma))
        return;

    for (uint32_t i = 0;; ++i) {
        abi::PlatformDevInfo info{};
        auto sqe = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&info),
                                 sizeof(info), abi::kDevMapPlatform, 112);
        sqe.aux[0] = i;
        sqe.aux[1] = abi::kPlatformStarFiveDc8200;
        const int32_t rc = usr::ring_call(ring, sqe);
        if (rc == abi::kErrNoEnt) return;
        if (rc || info.kind != abi::kPlatformStarFiveDc8200) continue;
        if (!info.mmio_va || info.mmio_size < Mixer::kPanelConfigEx + 4u) return;
        mixer.regs = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(info.mmio_va));
        const uint32_t addr = mixer.read(Mixer::kAddress);
        const uint32_t stride = mixer.read(Mixer::kStride);
        const uint32_t h = mixer.read(Mixer::kDisplayH) & 0xffffu;
        const uint32_t v = mixer.read(Mixer::kDisplayV) & 0xffffu;
        if (addr != static_cast<uint32_t>(fb.fb_dma) || stride != fb.pitch ||
            h != fb.width || v != fb.height) {
            usr::KlogLine(ring).s("[dc8200] incompatible scanout addr=0x").x(addr)
                .s(" stride=").u(stride).s(" h=").u(h).s(" v=").u(v);
            return;
        }
        mixer.cfg_ex = mixer.read(Mixer::kConfigEx);
        if (!(mixer.cfg_ex & (1u << 12u))) {
            mixer.write(Mixer::kConfigEx, mixer.cfg_ex | (1u << 12u));
            mixer.cfg_ex |= 1u << 12u;
        }
        fb.scanout_dma = spare;
        fb.scanout_span = span;
        fb.scanout_count = count;
        fb.vram_bytes = fb.fb_bytes + uint64_t{count} * span;
        fb.hw_set_scanout = [](FbDev* self, uint32_t off, bool) { return mixer.show(*self, off); };
        usr::KlogLine(ring).s("[dc8200] scanout page flips enabled addr=0x").x(addr)
            .s(" spare=0x").x(static_cast<uint32_t>(spare)).s(" span=").u(span)
            .s(" cfg_ex=0x").x(mixer.cfg_ex);
        return;
    }
}

} // namespace fb::dc8200
