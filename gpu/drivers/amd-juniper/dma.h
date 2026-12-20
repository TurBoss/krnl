// Evergreen asynchronous DMA engine. See Linux radeon/{r600,evergreen}_dma.c.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "common/ring_client.h"
#include "drivers/common/gpu_util.h"
#include "status.h"

namespace fb::juniper {

// The boot options reserve this BAR0 range outside the active scanout.
constexpr uint32_t kScratch = 128u << 20, kRingWords = 16384;
constexpr uint32_t kControl = 0xd000, kRead = 0xd008, kWrite = 0xd00c, kStatus = 0xd034;
constexpr uint32_t kFlush = 0x5480, kCount = 0xfffff;

template<size_t N>
inline bool requested(abi::IoRing& ring, const char (&opt)[N]) {
    char buf[1024];
    const int fd = usr::p9_open(ring, "/proc/cmdline", abi::kOpenRead);
    if (fd < 0) return false;
    const int n = usr::p9_read(ring, fd, buf, sizeof(buf));
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, fd, 0, 0, 0, 108));
    if (n >= int(sizeof(buf))) return false;
    for (int i = 0; i < n;) {
        while (i < n && buf[i] <= ' ') ++i;
        int start = i;
        while (i < n && buf[i] > ' ') ++i;
        if (i - start == int(sizeof(opt) - 1) && !__builtin_memcmp(buf + start, opt, sizeof(opt) - 1)) return true;
    }
    return false;
}

inline void emit(Device& d, uint32_t word) {
    d.queue[d.tail] = abi::cpu_to_le32(word);
    d.tail = (d.tail + 1) & (kRingWords - 1);
}

inline void packet(Device& d, uint64_t dst, uint64_t src, uint32_t count, uint32_t pixel, bool copy) {
    emit(d, (copy ? 0x30000000u : 0xd0000000u) | count);
    emit(d, uint32_t(dst));
    emit(d, copy ? uint32_t(src) : pixel);
    emit(d, uint32_t(dst >> 32) << (copy ? 0 : 16));
    if (copy) emit(d, uint32_t(src >> 32));
}

inline void stop(FbDev* dev) {
    auto& d = *static_cast<Device*>(dev);
    mmio_w32(d.mmio, kControl, 14u << 1);
    (void)mmio_r32(d.mmio, kControl);
    d.hw_2d_accel = false;
    d.hw_info = "dma-stopped";
}

// One submission at a time. Both the command ring and fence live in VRAM.
// Disable interrupt delivery and never use inherited system-memory writeback.
inline bool submit(Device& d) {
    const uint64_t fence = d.mc + kScratch + kRingWords * 4;
    emit(d, 0x60000000);
    emit(d, uint32_t(fence));
    emit(d, uint32_t(fence >> 32));
    emit(d, ++d.seq);
    emit(d, 0x90000000);
    emit(d, 0xf0000 | (kFlush >> 2));
    emit(d, 1);
    while (d.tail & 15) emit(d, 0xf0000000);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    mmio_w32(d.mmio, kFlush, 1);
    (void)mmio_r32(d.mmio, kFlush);
    mmio_w32(d.mmio, kWrite, d.tail * 4);
    for (unsigned i = 0; i < 200000; ++i) {
        if (abi::le32_to_cpu(d.queue[kRingWords]) == d.seq &&
            (mmio_r32(d.mmio, kRead) & 0x3fffc) == d.tail * 4) return true;
    }
    stop(&d);
    d.hw_info = "dma-timeout";
    return false;
}

struct Span { uint64_t first, end; };

inline bool span(Area a, uint32_t w, uint32_t h, size_t size, Span& s) {
    if (!w || !h || ((a.off | a.pitch) & 3) || a.off >= size ||
        uint64_t{a.x} + w > a.pitch / 4 || uint64_t{a.y} + h > UINT32_MAX) return false;
    const uint64_t last = uint64_t{a.y + h - 1} * a.pitch + (uint64_t{a.x} + w) * 4;
    if (last > size - a.off) return false;
    s = {a.off + uint64_t{a.y} * a.pitch + uint64_t{a.x} * 4, a.off + last};
    return true;
}

inline bool transfer(FbDev* dev, Area dst, const Area* src, uint32_t w, uint32_t h, uint32_t pixel, bool flip_y = false) {
    auto& d = *static_cast<Device*>(dev);
    Span to{}, from{};
    auto valid = [&](Area a, Span& range) {
        // The inherited Linux allocations and private graphics ring are
        // between scanout and the BO heap. Neither is a legal 2D operand.
        const bool heap = d.vram_heap_start && a.off >= d.vram_heap_start;
        return span(a, w, h, heap ? d.vram_bytes : d.fb_bytes, range);
    };
    if (!d.hw_2d_accel || !valid(dst, to)) return false;
    if (src && (!valid(*src, from) ||
                (from.first < to.end && to.first < from.end))) return false;
    const uint64_t base = d.mc + d.boot_offset;
    if (flip_y && src) from.first += uint64_t{h - 1} * src->pitch;
    if (!flip_y && dst.pitch == w * 4 && (!src || src->pitch == dst.pitch)) {
        w *= h;
        h = 1;
    }
    // Keep space for the fence, flush, padding and one unused ring slot.
    if (uint64_t{h} * ((w + kCount - 1) / kCount) > (kRingWords - 32) / 5) return false;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; x += kCount) {
            packet(d, base + to.first + x * 4, base + from.first + x * 4,
                   w - x > kCount ? kCount : w - x, pixel, src != nullptr);
        }
        to.first += dst.pitch;
        if (src && y + 1 < h) {
            if (flip_y) from.first -= src->pitch;
            else from.first += src->pitch;
        }
    }
    if (!submit(d)) return false;
    ++(src ? d.copies : d.fills);
    return true;
}

inline void attach_dma(Device& d, abi::IoRing& ring, const abi::PciBar& bar) {
    constexpr uint32_t end = kScratch + (128u << 10);
    if (d.mmio_bytes < 0xd0c0 || bar.map_size < end || bar.va > UINTPTR_MAX - end ||
        (bar.va & 3) || d.boot_offset + d.fb_bytes > kScratch || !requested(ring, "juniper.dma=128")) return;
    const auto m = d.mmio;
    const uint32_t loc = mmio_r32(m, 0x2024);
    d.hw_info = "dma-range";
    d.mc = uint64_t{loc & 0xffff} << 24;
    if (loc == UINT32_MAX || d.mc + end > (uint64_t{(loc >> 16) + 1} << 24)) return;
    d.queue = reinterpret_cast<volatile uint32_t*>(uintptr_t(bar.va) + kScratch);
    d.hw_info = "dma-busy";
    if ((mmio_r32(m, kRead) & 0x3fffc) != (mmio_r32(m, kWrite) & 0x3fffc) ||
        !(mmio_r32(m, kStatus) & 1)) return;

    mmio_w32(m, kControl, mmio_r32(m, kControl) & ~1u);
    mmio_w32(m, 0xd044, 0);
    mmio_w32(m, 0xd048, 0);
    mmio_w32(m, kControl, 14u << 1);
    mmio_w32(m, kRead, 0);
    mmio_w32(m, kWrite, 0);
    mmio_w32(m, 0xd004, uint32_t((d.mc + kScratch) >> 8));
    mmio_w32(m, 0xd024, 1);
    mmio_w32(m, 0xd02c, mmio_r32(m, 0xd02c) & ~0x1000001fu);
    mmio_w32(m, 0xd0bc, 1);
    mmio_w32(m, kWrite, 0);
    mmio_w32(m, kControl, (14u << 1) | 1);

    // Verify two guarded ranges before exposing any scanout operation.
    d.queue[kRingWords] = 0;
    constexpr unsigned test = kRingWords + 64;
    constexpr uint32_t pattern = 0x1234abcd;
    for (unsigned i = 0; i < 128; ++i) d.queue[test + i] = 0;
    const uint64_t a = d.mc + kScratch + (test + 1) * 4;
    packet(d, a, 0, 62, pattern, false);
    if (!submit(d)) return;
    packet(d, a + 256, a, 62, 0, true);
    if (!submit(d)) return;
    for (unsigned i = 0; i < 128; ++i) {
        const uint32_t expected = i % 64 == 0 || i % 64 == 63 ? 0 : pattern;
        if (abi::le32_to_cpu(d.queue[test + i]) != expected) {
            stop(&d);
            d.hw_info = "dma-mismatch";
            return;
        }
    }
    d.hw_info = "evergreen-dma";
    d.hw_2d_accel = true;
    d.hw_stop = stop;
    d.hw_fill_area = [](FbDev* f, const Area& a, uint32_t w, uint32_t h, uint32_t b, uint32_t px) {
        return b == 4 && transfer(f, a, nullptr, w, h, px);
    };
    d.hw_copy_area = [](FbDev* f, const Area& a, const Area& b, uint32_t w, uint32_t h, uint32_t bytes) {
        return bytes == 4 && transfer(f, a, &b, w, h, 0);
    };
    d.hw_fill_rect = [](FbDev* f, uint32_t off, uint32_t p, uint32_t x, uint32_t y,
                        uint32_t w, uint32_t h, uint32_t rgb) {
        return p <= UINT32_MAX / 4 && transfer(f, {off, p * 4, x, y}, nullptr, w, h, rgb);
    };
    d.hw_blit_2d = [](FbDev* f, uint32_t dst, uint32_t src, uint32_t p, uint32_t dx, uint32_t dy,
                      uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
        Area s{src, p * 4, sx, sy};
        return p <= UINT32_MAX / 4 && transfer(f, {dst, p * 4, dx, dy}, &s, w, h, 0);
    };
}

} // namespace fb::juniper
