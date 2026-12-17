// AMD GCN GART: VM context 0 maps system pages for BOs that video memory has no room for (hw_sys_take/give) and the
// pages of shared buffers (hw_sys_map/unmap)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "core/mem.h"
#include "drivers/amd-gcn/gcn_internal.h"

namespace fb::gcn {

namespace {

constexpr uint64_t kPage = 4096u;
constexpr uint64_t kGartAlign = 2ull << 20; // a whole 4 KiB page of PTEs
constexpr uint64_t kMcLimit = 1ull << 40;

uint32_t rd(const GcnDev* d, uintptr_t reg) { return mmio_r32(d->mmio, reg); }
void wr(const GcnDev* d, uintptr_t reg, uint32_t v) { mmio_w32(d->mmio, reg, v); }

volatile uint32_t* pte_at(const GcnDev* d, uint64_t off) {
    return reinterpret_cast<volatile uint32_t*>(reinterpret_cast<uintptr_t>(d->base.pixels) + d->gart_pt_off +
                                                (off - d->gart_off) / kPage * 8u);
}

// Valid bit last on the way in, first on the way out
void pte_set(const GcnDev* d, uint64_t off, uint64_t v) {
    volatile uint32_t* p = pte_at(d, off);
    if (v) {
        p[1] = abi::cpu_to_le32(static_cast<uint32_t>(v >> 32));
        p[0] = abi::cpu_to_le32(static_cast<uint32_t>(v));
    } else {
        p[0] = 0u;
        p[1] = 0u;
    }
}

// PTE writes through the BAR reach memory, then the VM L1/L2 TLBs drop context 0
void gart_flush(const GcnDev* d) {
    gcn_hdp_flush(d);
    wr(d, kRegVmInvalidateRequest, 1u);
}

void map_drop(GcnDev* d, const GcnSysMap& m) {
    for (uint64_t at = 0u; at < m.size; at += kPage) pte_set(d, m.off + at, 0u);
    gart_flush(d);
    if (m.cpu && !m.shared) gcn_dma_free(d, m.handle);
    d->gart_heap->release(m.off, m.size);
}

size_t map_find(const GcnDev* d, uint64_t off) {
    size_t i = 0u;
    while (i < d->sys_maps.size() && d->sys_maps[i].off != off) ++i;
    return i;
}

void map_erase(GcnDev* d, size_t i) {
    map_drop(d, d->sys_maps[i]);
    d->sys_maps[i] = d->sys_maps.back();
    d->sys_maps.pop();
}

bool sys_take(FbDev* self, uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
    GcnDev* d = reinterpret_cast<GcnDev*>(self);
    const uint64_t size = (bytes + kPage - 1u) & ~(kPage - 1u);
    if (!d->gart_heap || !size || size > d->gart_bytes || self->sys_used + size > self->sys_limit) return false;
    const uint32_t pages = static_cast<uint32_t>(size / kPage);
    gpu::Vec<uint64_t> bus;
    if (!bus.resize(pages)) return false;
    GcnSysMap m;
    m.size = size, m.off = d->gart_heap->alloc(size, kPage);
    if (!m.off) return false;
    m.cpu = gcn_dma_alloc(d, pages, bus.data(), &m.handle);
    bool ok = m.cpu != nullptr;
    for (uint32_t i = 0u; ok && i < pages; ++i) {
        ok = bus[i] && !(bus[i] & (kPage - 1u)) && bus[i] < kMcLimit;
        if (ok) pte_set(d, m.off + uint64_t{i} * kPage, bus[i] | kGcnPteSys);
    }
    if (!ok || !d->sys_maps.push(m)) return map_drop(d, m), false;
    gart_flush(d);
    self->sys_used += size;
    off = m.off, cpu = m.cpu;
    return true;
}

// gpu-srv gives it back once no GPU work uses it
void sys_give(FbDev* self, uint64_t off) {
    GcnDev* d = reinterpret_cast<GcnDev*>(self);
    const size_t i = map_find(d, off);
    if (i == d->sys_maps.size() || d->sys_maps[i].shared) return;
    self->sys_used -= d->sys_maps[i].size;
    map_erase(d, i);
}

// Pages of a shared buffer, `page` bytes each (a CPU page of 8 KiB takes two entries); gpu-srv counts them
bool sys_map(FbDev* self, const uint64_t* bus, uint32_t count, uint32_t page, uint8_t* cpu, uint64_t& off) {
    GcnDev* d = reinterpret_cast<GcnDev*>(self);
    const uint64_t size = uint64_t{count} * page;
    if (!d->gart_heap || !size || page % kPage || size > d->gart_bytes) return false;
    GcnSysMap m;
    m.size = size, m.cpu = cpu, m.shared = true, m.off = d->gart_heap->alloc(size, kPage);
    if (!m.off) return false;
    bool ok = true;
    for (uint64_t at = 0u; ok && at < size; at += kPage) {
        const uint64_t a = bus[at / page] + at % page;
        ok = bus[at / page] && !(a & (kPage - 1u)) && a < kMcLimit;
        if (ok) pte_set(d, m.off + at, a | kGcnPteSys);
    }
    if (!ok || !d->sys_maps.push(m)) return map_drop(d, m), false;
    gart_flush(d);
    off = m.off;
    return true;
}

// Called once the fence of the last work that used it passed
void sys_unmap(FbDev* self, uint64_t off) {
    GcnDev* d = reinterpret_cast<GcnDev*>(self);
    const size_t i = map_find(d, off);
    if (i < d->sys_maps.size() && d->sys_maps[i].shared) map_erase(d, i);
}

void gart_program(const GcnDev* d, uint64_t start) {
    const bool si = d->gen == GcnGen::kSi;
    // L1 TLB on; SYSTEM_ACCESS_MODE 3: the system aperture (VRAM) stays physical, other addresses translate
    wr(d, kRegMcVmMxL1TlbCntl, (rd(d, kRegMcVmMxL1TlbCntl) & ~0x7Fu) | 1u | 1u << 1 | 3u << 3 | 1u << 6);
    // L2: cache, fragments, LRU updates by write, queue size 7, context 1 identity mode; default page out on CIK+
    const uint32_t l2 = 1u | 1u << 1 | 1u << 9 | 1u << 10 | 7u << 15 | 1u << 19 | (si ? 0u : 1u << 11);
    wr(d, kRegVmL2Cntl, si ? l2 : (rd(d, kRegVmL2Cntl) & ~0x1B8E03u) | l2);
    wr(d, kRegVmL2Cntl2, 3u); // invalidate all L1 TLBs and the L2 cache
    // BANK_SELECT and BIGK_FRAGMENT_SIZE 9 (amdgpu_vm_adjust_size default), BIGK associativity
    const uint32_t l3 = 9u | 9u << 15 | 1u << 20;
    wr(d, kRegVmL2Cntl3, si ? l3 : (rd(d, kRegVmL2Cntl3) & ~(0x3Fu | 0xFu << 15 | 1u << 20)) | l3);
    if (d->gen == GcnGen::kVi) wr(d, kRegVmL2Cntl4, rd(d, kRegVmL2Cntl4) & ~0x3FFC0u); // PTE requests not physical/snooped
    wr(d, kRegVmContext0PtStart, static_cast<uint32_t>(start >> 12));
    wr(d, kRegVmContext0PtEnd, static_cast<uint32_t>((start + d->gart_bytes - 1u) >> 12));
    wr(d, kRegVmContext0PtBase, static_cast<uint32_t>((d->vram_mc_base + d->gart_pt_off) >> 12));
    wr(d, kRegVmContext0FaultDefault, static_cast<uint32_t>(d->gart_dummy >> 12));
    wr(d, kRegVmContext0Cntl2, 0u);
    // Flat table; range, dummy, PDE, valid, read and write faults go to the dummy page
    wr(d, kRegVmContext0Cntl, 1u | 1u << 4 | 1u << 7 | 1u << 10 | 1u << 13 | 1u << 16 | 1u << 19);
    wr(d, kRegVmInvalidateRequest, 1u);
}

} // namespace

const char* gcn_gart_init(GcnDev* d, uint64_t want) {
    if (d->gart_heap) return nullptr;
    const uint32_t fb_loc = rd(d, kRegMcVmFbLocation);
    if (!d->base.pixels || !fb_loc || fb_loc == ~0u) return "no FB location";
    const uint64_t fb_end = uint64_t{(fb_loc >> 16) + 1u} << 24;
    const uint64_t ap_lo = uint64_t{rd(d, kRegMcVmSysAperLow)} << 12, ap_end = (uint64_t{rd(d, kRegMcVmSysAperHigh)} + 1u) << 12;
    if (ap_lo > d->vram_mc_base || ap_end < fb_end) return "system aperture does not cover VRAM";
    uint64_t bytes = want < d->base.vram_bytes * 8u ? want : d->base.vram_bytes * 8u; // PTEs take 1/64 of VRAM at most
    bytes &= ~(kGartAlign - 1u);
    if (!bytes) return "no system memory for the GART";
    uint64_t start = ((ap_end > fb_end ? ap_end : fb_end) + kGartAlign - 1u) & ~(kGartAlign - 1u);
    const uint32_t agp_bot = rd(d, kRegMcVmAgpBot), agp_top = rd(d, kRegMcVmAgpTop);
    const uint64_t agp_lo = uint64_t{agp_bot} << 22, agp_end = (uint64_t{agp_top} + 1u) << 22;
    if (agp_bot <= agp_top && start < agp_end && start + bytes > agp_lo) start = agp_end;
    if (start + bytes > kMcLimit) return "MC address space";
    uint64_t dummy = 0u;
    uint32_t dh = 0u;
    if (!gcn_dma_alloc(d, 1u, &dummy, &dh)) return "no dummy page";
    gpu::RangeHeap* heap = gpu::make<gpu::RangeHeap>();
    if (!heap || !heap->init(start - d->vram_mc_base, bytes)) {
        gpu::destroy(heap);
        gcn_dma_free(d, dh);
        return "out of memory";
    }
    const uint64_t table = bytes / kPage * 8u;
    d->gart_heap = heap, d->gart_dummy = dummy, d->gart_dummy_handle = dh;
    d->gart_off = start - d->vram_mc_base, d->gart_bytes = bytes;
    d->gart_pt_off = (d->base.vram_bytes - table) & ~(kPage - 1u);
    d->base.vram_bytes = d->gart_pt_off; // gpu-srv's heap ends below the table
    auto* pt = reinterpret_cast<volatile uint32_t*>(reinterpret_cast<uintptr_t>(d->base.pixels) + d->gart_pt_off);
    for (uint64_t i = 0u; i < table / 4u; ++i) pt[i] = 0u;
    gcn_hdp_flush(d);
    gart_program(d, start);
    d->base.hw_sys_take = sys_take, d->base.hw_sys_give = sys_give;
    d->base.hw_sys_map = sys_map, d->base.hw_sys_unmap = sys_unmap;
    d->base.sys_max_addr = kMcLimit, d->base.sys_reach = bytes;
    return nullptr;
}

volatile uint8_t* gcn_mem_cpu(const GcnDev* d, uint64_t off, uint64_t bytes) {
    const uint64_t vram = d->base.vram_bytes;
    if (d->base.pixels && off <= vram && bytes <= vram - off)
        return reinterpret_cast<volatile uint8_t*>(d->base.pixels) + off;
    for (const GcnSysMap& m : d->sys_maps)
        if (off >= m.off && off - m.off <= m.size && bytes <= m.size - (off - m.off)) return m.cpu + (off - m.off);
    return nullptr;
}

bool gcn_mem_sys(const GcnDev* d, uint64_t off, uint64_t bytes) {
    return bytes && !(off <= d->base.vram_bytes && bytes <= d->base.vram_bytes - off) && gcn_mem_gpu(d, off, bytes);
}

bool gcn_mem_gpu(const GcnDev* d, uint64_t off, uint64_t bytes) {
    if (off <= d->base.vram_bytes && bytes <= d->base.vram_bytes - off) return true;
    for (const GcnSysMap& m : d->sys_maps)
        if (off >= m.off && off - m.off <= m.size && bytes <= m.size - (off - m.off)) return true;
    return false;
}

// CP DMA reads system pages through L2, which may hold what the CPU has changed since
bool gcn_sys_read_sync(GcnDev* d, uint64_t off, uint64_t bytes) {
    if (!gcn_mem_sys(d, off, bytes)) return true;
    if (!gcn_ring_wait_space(d, 8u)) return false;
    gcn_emit_cache_sync(d, kCoherTcActionEna | kCoherTcl1ActionEna | (d->gen == GcnGen::kVi ? kCoherTcWbActionEna : 0u));
    return true;
}

// A fence after the work queued so far, with the caches written back as for gcn_wait_idle; 0: the ring is down
uint64_t gcn_hw_fence(FbDev* self) {
    auto* d = reinterpret_cast<GcnDev*>(self);
    if (!d->ring_ready || !d->wb_va) return 0u;
    if (d->ring_wptr == d->fence_wptr) return d->fence_seq;
    if (!gcn_ring_wait_space(d, 28u)) return 0u;
    const uint32_t seq = ++d->fence_seq, work = d->ring_work;
    auto emit = [d](uint32_t dw) { gcn_ring_emit(d, dw); };
    gcn_emit_cache_sync(d, kCoherAll);
    pm4_event_write_eop(emit, kEventCacheFlushAndInvTs, kEventIdxEop, d->wb_mc + kWbFenceIdx * 4u, 1u, 0u, seq, 0u,
                        gcn_eop_tc_cntl(d));
    gcn_ring_commit(d);
    d->ring_work = work, d->fence_wptr = d->ring_wptr;
    return seq;
}

bool gcn_hw_fence_passed(FbDev* self, uint64_t token) {
    auto* d = reinterpret_cast<GcnDev*>(self);
    const auto* wb = reinterpret_cast<const volatile uint32_t*>(d->wb_va);
    auto passed = [&] { return static_cast<int32_t>(abi::le32_to_cpu(wb[kWbFenceIdx]) - static_cast<uint32_t>(token)) >= 0; };
    if (!wb || passed()) return true;
    gcn_hdp_flush(d);
    return passed();
}

} // namespace fb::gcn
