// Read back a linear, write-combined PCI aperture.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "drivers/fb_drv.h"
#if defined(__x86_64__)
#include <cpuid.h>
#endif

namespace fb {

#if defined(__x86_64__)
// A streaming load lets the CPU collect a whole WC line in one bus transaction.
// Only use it on a WC aperture after the device has completed all earlier writes.
__attribute__((target("sse4.1")))
inline void wc_copy_aligned(void* dst, const uint8_t* src, size_t bytes) {
    using V = long long __attribute__((vector_size(16)));
    auto* out = static_cast<uint8_t*>(dst);
    for (size_t i = 0; i < bytes; i += 16) {
        V v;
        asm volatile("movntdqa %1, %0" : "=x"(v) : "m"(*reinterpret_cast<const V*>(src + i)));
        __builtin_memcpy(out + i, &v, sizeof(v));
    }
}

inline bool wc_read_rect(FbDev* dev, uint64_t off, uint32_t level, uint32_t pitch, uint32_t x, uint32_t y,
                         uint32_t w, uint32_t h, uint32_t* out) {
    const uint64_t row = uint64_t{w} * 4u;
    if (!w || !h || off >= dev->vram_bytes || level >= dev->vram_bytes - off || row + uint64_t{x} * 4u > pitch)
        return false;
    const uint64_t start = uint64_t{y} * pitch + uint64_t{x} * 4u;
    const uint64_t left = dev->vram_bytes - off - level;
    if (start >= left || (h - 1ull) * pitch + row > left - start) return false;
    uintptr_t src = reinterpret_cast<uintptr_t>(dev->pixels) + off + level + start;
    if ((src | pitch | row) & 15u) return false;
    if (dev->hw_wait_idle) dev->hw_wait_idle(dev);
    if (dev->hw_lost) return false;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (uint32_t j = 0; j < h; ++j, src += pitch) {
        wc_copy_aligned(out, reinterpret_cast<const uint8_t*>(src), row);
        out += w;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return true;
}
#endif

inline void attach_wc_read(FbDev& dev, const abi::PciBar& bar) {
#if defined(__x86_64__)
    unsigned a, b, c, d;
    if ((bar.flags & abi::kPciBarWc) && __get_cpuid(1, &a, &b, &c, &d) && (c & bit_SSE4_1))
        dev.hw_read_rect = wc_read_rect;
#else
    (void)dev;
    (void)bar;
#endif
}

} // namespace fb
