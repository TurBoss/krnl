// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Shared Allwinner Display Engine 2.0 (DE2) mixer register definitions & scanout helpers.
#pragma once

#include <stdint.h>

#include "abi/endian.h"
#include "common/klog.h"

namespace fb::sunxi_de2 {

// DE2 Mixer Global registers (+0x0000 relative to Mixer base)
inline constexpr uint32_t kGlbCtl      = 0x0000u;
inline constexpr uint32_t kGlbDbuffer  = 0x0008u;
inline constexpr uint32_t kGlbSize     = 0x000Cu;

// DE2 Mixer Blender registers (+0x1000 relative to Mixer base)
inline constexpr uint32_t kBldFillCtl  = 0x1000u;
inline constexpr uint32_t kBldChIsize0 = 0x1008u;
inline constexpr uint32_t kBldChOff0   = 0x100Cu;
inline constexpr uint32_t kBldRoute    = 0x1080u;
inline constexpr uint32_t kBldPremul   = 0x1084u;
inline constexpr uint32_t kBldBkColor  = 0x1088u;
inline constexpr uint32_t kBldOutSize  = 0x108Cu;
inline constexpr uint32_t kBldMode0    = 0x1090u;
inline constexpr uint32_t kBldOutCtl   = 0x10FCu;

// DE2 Mixer UI Channel 1 registers (+0x3000 relative to Mixer base)
inline constexpr uint32_t kUiBase      = 0x3000u;
inline constexpr uint32_t kUiAttrCtl   = kUiBase + 0x00u;
inline constexpr uint32_t kUiMbSize    = kUiBase + 0x04u;
inline constexpr uint32_t kUiCoor      = kUiBase + 0x08u;
inline constexpr uint32_t kUiPitch     = kUiBase + 0x0Cu;
inline constexpr uint32_t kUiTopLaddr  = kUiBase + 0x10u;
inline constexpr uint32_t kUiBotLaddr  = kUiBase + 0x14u;
inline constexpr uint32_t kUiFillColor = kUiBase + 0x18u;
inline constexpr uint32_t kUiTopHaddr  = kUiBase + 0x80u;
inline constexpr uint32_t kUiBotHaddr  = kUiBase + 0x84u;
inline constexpr uint32_t kUiOvlSize   = kUiBase + 0x88u;

// UI layer pixel format: XRGB8888 (format 4 in bits 12:8)
inline constexpr uint32_t kXrgb8888    = 4u << 8;

inline uint32_t rd32(volatile uint32_t* base, uint32_t off) {
    return abi::le32_to_cpu(base[off / 4u]);
}

inline void wr32(volatile uint32_t* base, uint32_t off, uint32_t val) {
    base[off / 4u] = abi::cpu_to_le32(val);
}

inline void dma_fence() {
#if defined(__riscv)
    asm volatile("fence rw, ow" ::: "memory");
#elif defined(__aarch64__)
    asm volatile("dsb oshst" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
}

inline bool wait_dbuffer_idle(volatile uint32_t* mixer, abi::IoRing* ring, uint32_t timeout_ms = 50u) {
    if (!mixer) return false;
    for (uint32_t ms = 0; ms < timeout_ms; ++ms) {
        if (!(rd32(mixer, kGlbDbuffer) & 1u)) return true;
        if (ring) usr::sleep_ms(*ring, 1);
    }
    return !(rd32(mixer, kGlbDbuffer) & 1u);
}

inline void commit_scanout(volatile uint32_t* mixer, uint64_t pa, bool write_high = true) {
    dma_fence();
    wr32(mixer, kUiTopLaddr, static_cast<uint32_t>(pa));
    if (write_high) {
        wr32(mixer, kUiTopHaddr, static_cast<uint32_t>((pa >> 32) & 0xFFu));
    }
    wr32(mixer, kGlbDbuffer, 1u);
}

} // namespace fb::sunxi_de2
