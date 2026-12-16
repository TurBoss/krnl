// Intel Gen6 to Gen7.5 global GTT: entries, the pool behind FbDev::pixels and driver memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gen6.h"
#include "regs.h"

namespace fb::gen6 {

namespace {

// snb_pte_encode(), ivb_pte_encode(), hsw_pte_encode(): address bits 39:32 (38:32 on Haswell) sit in bits 11:4.
uint32_t pte(const Device& d, uint64_t pa, Cache c) {
    const uint32_t lo = static_cast<uint32_t>(pa) | 1u;
    if (d.hsw()) return lo | (static_cast<uint32_t>(pa >> 28) & 0x7f0u) | (c == Cache::kLlc ? 2u << 1 : 0u);
    return lo | (static_cast<uint32_t>(pa >> 28) & 0xff0u) | (c == Cache::kLlc ? 2u << 1 : 1u << 1);
}

uint64_t pte_addr(const Device& d, uint32_t v) {
    return (v & ~0xfffu) | static_cast<uint64_t>(v & (d.hsw() ? 0x7f0u : 0xff0u)) << 28;
}

void set_pte(const Device& d, uint32_t gtt, uint32_t v) { d.wr(d.pte_base + gtt / kPage * 4u, v); }
uint32_t get_pte(const Device& d, uint32_t gtt) { return d.rd(d.pte_base + gtt / kPage * 4u); }

void gtt_flush(Device& d) {
    (void)get_pte(d, 0);
    d.wr(reg::kGfxFlushCntl, 1);
    (void)d.rd(reg::kGfxFlushCntl);
    if (d.bcs) d.bcs->stale_tlb = true;
    if (d.rcs) d.rcs->stale_tlb = true;
}

} // namespace

// Dirty lines of pages the engines access uncached would overwrite their results later.
void cache_flush([[maybe_unused]] const uint8_t* p, [[maybe_unused]] size_t n) {
#if defined(__i386__) || defined(__x86_64__)
    for (size_t i = 0; i < n; i += 64) asm volatile("clflush %0" : : "m"(p[i]));
#endif
    wmb();
}

bool gtt_init(Device& d, uint32_t gmch, uint32_t bdsm) {
    d.gtt_size = static_cast<uint64_t>(gmch >> 8 & 3u) * (1u << 20) / 4u * kPage;
    d.stolen = bdsm & ~0xfffffu;
    d.stolen_size = static_cast<uint64_t>(gmch >> 3 & 0x1fu) << 25;
    d.log("gtt: bytes ", d.gtt_size, " stolen memory at ", d.stolen);
    d.log("gtt: stolen bytes ", d.stolen_size, " reserved ", d.rd(reg::kStolenReserved));
    return d.gtt_size ? true : d.fail("gtt: no GTT memory");
}

// The pool starts at the firmware framebuffer, whose entries stay. Stolen memory follows, then system memory.
bool pool_init(Device& d, uint32_t fb_off, uint32_t fb_bytes, uint64_t aperture, uint64_t ram) {
    const uint32_t fb_end = fb_off + ((fb_bytes + kPage - 1) & ~(kPage - 1));
    uint64_t end = aperture < d.gtt_size ? aperture : d.gtt_size;
    if (d.snb()) {
        if (d.gtt_size / kPage * 4 > d.pte_base || end < uint64_t{fb_off} + fb_bytes)
            return d.fail("pool: invalid Sandy Bridge GTT size");
        for (uint32_t at = fb_off; at < fb_end; at += kPage)
            if (!(get_pte(d, at) & 1)) return d.fail("pool: unmapped firmware page");
    }
    if (fb_end >= end) return d.fail("pool: framebuffer outside the aperture");
    const uint32_t first = get_pte(d, fb_off), last = get_pte(d, fb_end - kPage);
    d.log("pool: framebuffer entries ", first, " to ", last);
    if (!(first & last & 1u)) return d.fail("pool: framebuffer without GTT entries");

    uint64_t next = 0, stolen_end = 0;
    if (d.stolen && d.stolen_size && pte_addr(d, first) >= d.stolen && pte_addr(d, last) < d.stolen + d.stolen_size) {
        next = pte_addr(d, last) + kPage;
        const uint32_t res = d.rd(reg::kStolenReserved);
        stolen_end = res & 1u ? res & (d.gen7() ? 0x3fffu << 18 : 0xfffu << 20) : d.stolen + d.stolen_size - (1u << 20);
        if (stolen_end <= next || stolen_end > d.stolen + d.stolen_size) stolen_end = next;
    }
    const uint64_t from_stolen = stolen_end - next;

    // System memory for the rest of the aperture, at most an eighth of it all.
    uint64_t want = end - fb_end > from_stolen ? end - fb_end - from_stolen : 0;
    if (want > ram / 8) want = ram / 8 & ~uint64_t{kPage - 1};
    uint8_t* cpu = nullptr;
    gpu::Vec<uint64_t> bus;
    for (; want >= 1u << 20; want = want / 2 & ~uint64_t{kPage - 1}) {
        const uint32_t n = static_cast<uint32_t>(want / kPage);
        if (bus.resize(n) && (cpu = d.sys.dma_alloc(n, bus.data()))) break;
    }
    if (!cpu) want = 0;
    else cache_flush(cpu, want);

    uint32_t at = fb_end;
    for (; next < stolen_end && at < end; next += kPage, at += kPage) set_pte(d, at, pte(d, next, Cache::kNone));
    for (uint64_t i = 0; i < want / kPage && at < end; ++i, at += kPage) set_pte(d, at, pte(d, bus[i], Cache::kNone));
    gtt_flush(d);
    d.pool = fb_off;
    d.vram_bytes = at - fb_off;
    d.log("pool: bytes ", at - fb_off, " from system memory ", want);

    const uint64_t behind = aperture < d.gtt_size ? aperture : 0;
    if (!behind || !d.gtt_heap.init(behind, d.gtt_size - behind - kPage)) return d.fail("gtt: no space behind the aperture");
    return true;
}

bool sysmem_alloc(Device& d, Mem& m, uint64_t bytes, Cache cache) {
    const uint32_t n = static_cast<uint32_t>((bytes + kPage - 1) / kPage);
    const uint64_t at = d.gtt_heap.alloc(uint64_t{n} * kPage, kPage);
    gpu::Vec<uint64_t> bus;
    uint32_t handle = 0;
    uint8_t* cpu = at && bus.resize(n) ? d.sys.dma_alloc(n, bus.data(), &handle) : nullptr;
    if (!cpu) {
        if (at) d.gtt_heap.release(at, uint64_t{n} * kPage);
        return false;
    }
    if (cache == Cache::kNone) cache_flush(cpu, n * kPage);
    for (uint32_t i = 0; i < n; ++i) set_pte(d, static_cast<uint32_t>(at) + i * kPage, pte(d, bus[i], cache));
    gtt_flush(d);
    m = Mem{cpu, at, uint64_t{n} * kPage, handle, false};
    return true;
}

// The engines must be done with it.
void sysmem_free(Device& d, Mem& m) {
    for (uint64_t i = 0; i < m.size; i += kPage) set_pte(d, static_cast<uint32_t>(m.gtt + i), 0);
    gtt_flush(d);
    d.gtt_heap.release(m.gtt, m.size);
    d.sys.dma_free(m.handle);
    m = Mem{};
}

} // namespace fb::gen6
