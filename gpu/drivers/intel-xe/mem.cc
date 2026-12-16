// Intel Xe (DG1) local memory: LMEM layout from GSMBASE/DSMBASE, CPU-visible and GPU-only heaps, GGTT mappings
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "xe.h"
#include "regs.h"

namespace fb::xe {

namespace {

// gen8_ggtt_pte_encode(): LMEM pages carry GEN12_GGTT_PTE_LM (intel_ggtt.c:281-291, intel_gtt.h:97-100).
constexpr uint64_t kGgttPresent = 1, kGgttLm = 2, kGgttAddrMask = 0x00003ffffffff000ull;

uint64_t ggtt_pte(uint64_t lmem) { return (lmem & kGgttAddrMask) | kGgttLm | kGgttPresent; }

void write_ptes(Device& d, uint64_t gtt, uint64_t lmem, uint64_t size) {
    for (uint64_t off = 0; off < size; off += kPage)
        d.mmio.wr64(static_cast<uint32_t>(kGsmOffset + ((gtt + off) >> 12) * 8), ggtt_pte(lmem + off));
}

// Large allocations start on a large page, so that the PPGTT can map them with few entries.
uint64_t map_align(uint64_t size, uint64_t align) {
    const uint64_t least = size >= kBigPage ? kBigPage : kPage;
    return align < least ? least : align;
}

} // namespace

// LMEM is [0, GSMBASE) with the stolen DSM at its top; [0, 1 MiB) is legacy low memory
// (intel_region_lmem.c:153-254, i915_gem_stolen.c:930-992).
bool lmem_init(Device& d) {
    d.gsm_base = d.mmio.rd64(reg::kGsmBase);
    d.dsm_base = d.mmio.rd64(reg::kDsmBase) & reg::kBdsmMask;
    d.lmem_size = d.gsm_base;
    if (d.lmem_size <= 2 * kLmemReserved || (d.lmem_size & (kPage - 1))) return d.fail("lmem: implausible GSMBASE");
    const uint64_t end = d.dsm_base > kLmemReserved && d.dsm_base < d.gsm_base ? d.dsm_base : d.gsm_base;
    d.lmem_end = end;
    if (d.lmem_bar > end) d.lmem_bar = end;
    if (d.lmem_bar <= kLmemReserved) return d.fail("lmem: BAR2 window too small");
    if (!d.cpu_heap.init(kLmemReserved, d.lmem_bar - kLmemReserved)) return d.fail("lmem: heap init failed");
    if (end > d.lmem_bar && !d.gpu_heap.init(d.lmem_bar, end - d.lmem_bar)) return d.fail("lmem: heap init failed");
    d.log("lmem: size ", d.lmem_size, " DSM ", d.dsm_base);
    d.log("lmem: CPU-visible bytes ", d.lmem_bar, " usable end ", end);
    return true;
}

// The GSM window is the upper half of BAR0 (intel_ggtt.c:1181-1215); every PTE starts at a zeroed scratch page.
// GGTT offset 0 and the last page stay unused (pin_bias, scratch tail; intel_ggtt.c:861-958).
bool ggtt_init(Device& d, uint64_t gsm_bytes) {
    d.ggtt_size = gsm_bytes / 8 * kPage;
    if (d.ggtt_size < 64 * kPage) return d.fail("ggtt: GSM window too small");
    d.scratch = lmem_alloc(d, kPage, kPage, true);
    if (!d.scratch) return d.fail("ggtt: no scratch page");
    for (uint64_t i = 0; i < kPage; i += 4) *reinterpret_cast<volatile uint32_t*>(cpu_ptr(d, d.scratch.lmem) + i) = 0;
    const uint64_t pte = ggtt_pte(d.scratch.lmem);
    for (uint64_t e = 0; e < d.ggtt_size / kPage; ++e) d.mmio.wr64(static_cast<uint32_t>(kGsmOffset + e * 8), pte);
    ggtt_flush(d);
    if (!d.ggtt_heap.init(kPage, d.ggtt_size - 2 * kPage)) return d.fail("ggtt: heap init failed");
    d.log("ggtt: size ", d.ggtt_size);
    return true;
}

Mem lmem_alloc(Device& d, uint64_t size, uint64_t align, bool cpu_visible) {
    Mem m;
    size = (size + kPage - 1) & ~(kPage - 1);
    align = map_align(size, align);
    uint64_t at = cpu_visible ? 0 : d.gpu_heap.alloc(size, align);
    if (!at) at = d.cpu_heap.alloc(size, align); // GPU-only requests fall back to the CPU-visible window
    if (!at) return m;
    m.lmem = at, m.size = size;
    return m;
}

void lmem_free(Device& d, Mem& m) {
    if (!m) return;
    if (m.sys) {
        d.base.hw_sys_give(&d.base, m.gtt - pool_gtt(d));
        m = Mem{};
        return;
    }
    if (m.pooled) {
        d.base.vram_give(&d.base, m.lmem - d.scanout.lmem, m.size);
        m = Mem{};
        return;
    }
    if (m.gtt) {
        for (uint64_t off = 0; off < m.size; off += kPage)
            d.mmio.wr64(static_cast<uint32_t>(kGsmOffset + ((m.gtt + off) >> 12) * 8), ggtt_pte(d.scratch.lmem));
        ggtt_flush(d);
        d.ggtt_heap.release(m.gtt, m.size);
        for (size_t i = 0; i < d.maps.size(); ++i)
            if (d.maps[i].gtt == m.gtt) {
                d.maps[i] = d.maps.back();
                d.maps.pop();
                break;
            }
        if (d.on_unmap) d.on_unmap(d, m);
    }
    (m.lmem < d.lmem_bar ? d.cpu_heap : d.gpu_heap).release(m.lmem, m.size);
    m = Mem{};
}

bool ggtt_map(Device& d, Mem& m, uint64_t align) {
    if (!m || m.gtt) return static_cast<bool>(m);
    const uint64_t at = d.ggtt_heap.alloc(m.size, map_align(m.size, align));
    if (!at) return false;
    m.gtt = at;
    write_ptes(d, m.gtt, m.lmem, m.size);
    ggtt_flush(d);
    if (!d.maps.push(m)) return false;
    return !d.on_map || d.on_map(d, m);
}

// The GSM is mapped uncached, no GFX_FLSH_CNTL write on DG1 (intel_ggtt.c:217-230); a read posts the PTE writes.
void ggtt_flush(Device& d) { (void)d.mmio.rd(kGsmOffset); }

// The driver's share of the CPU-visible window is small and serves the objects that stay.
Mem mem_alloc(Device& d, uint64_t bytes, bool cpu_visible) {
    if (!cpu_visible && bytes >= kBigPage && d.lmem_end <= d.lmem_bar) return Mem{};
    Mem m = lmem_alloc(d, bytes, kPage, cpu_visible);
    if (m && !ggtt_map(d, m)) lmem_free(d, m), m = Mem{};
    return m;
}

} // namespace fb::xe
