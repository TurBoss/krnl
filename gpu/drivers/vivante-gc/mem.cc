// Vivante GC memory of the driver: system pages in the GPU address space
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/vivante-gc/mem.h"
#include "common/ring_client.h"

namespace fb::viv {

namespace {

void shm_release(abi::IoRing& ring, uint32_t id) { usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmUnmap, id, 0, 0, 0, 0)); }

// The next submit flushes the TLB before its commands (Linux etnaviv_buffer_queue flushes once mappings changed)
void tlb_dirty(Device& d) { d.tlb_dirty = true; }

} // namespace

uint32_t map_pages(Device& d, const uint64_t* bus, uint32_t count, uint32_t page, uint32_t align) {
    if (!page || page % kPage || !count) return 0;
    const uint32_t per = page / kPage;
    const uint64_t bytes = uint64_t{count} * page;
    gpu::Vec<uint64_t> small;
    if (bytes > 0xffffffffu || !small.resize(uint64_t{count} * per)) return 0;
    for (uint32_t i = 0; i < count; ++i)
        for (uint32_t j = 0; j < per; ++j) small[uint64_t{i} * per + j] = bus[i] + uint64_t{j} * kPage;
    const uint64_t at = d.va.alloc(bytes, align < kPage ? kPage : align);
    if (!at) return 0;
    const bool ok = d.id.mmu_version() == 1 ? d.v1.map(at, small.data(), static_cast<uint32_t>(small.size()))
                                            : d.v2.map(at, small.data(), static_cast<uint32_t>(small.size()), true);
    if (!ok) return d.va.release(at, bytes), 0;
    tlb_dirty(d);
    return static_cast<uint32_t>(at);
}

void unmap_pages(Device& d, uint32_t gpu, uint64_t bytes) {
    d.id.mmu_version() == 1 ? d.v1.unmap(gpu, bytes) : d.v2.unmap(gpu, bytes);
    d.va.release(gpu, bytes);
    tlb_dirty(d);
}

bool map_at(Device& d, uint32_t gpu, const uint64_t* bus, uint32_t count) {
    const bool ok = d.id.mmu_version() == 1 ? d.v1.map(gpu, bus, count) : d.v2.map(gpu, bus, count, true);
    if (ok) tlb_dirty(d);
    return ok;
}

void unmap_at(Device& d, uint32_t gpu, uint64_t bytes) {
    d.id.mmu_version() == 1 ? d.v1.unmap(gpu, bytes) : d.v2.unmap(gpu, bytes);
    tlb_dirty(d);
}

bool bo_alloc(Device& d, uint32_t bytes, Bo& out, uint32_t align) {
    const uint32_t size = (bytes + kPage - 1) & ~(kPage - 1);
    if (!size || size < bytes) return false;
    abi::IoRing& ring = *d.ring;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, size, abi::kShmDmaPages, 0);
    q.aux[2] = page_limit(d);
    const int32_t id = usr::ring_call(ring, q);
    if (id <= 0) return false;
    uint64_t va = 0;
    q = usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(id), 0, 0, abi::kMapWc, 0);
    q.aux[0] = reinterpret_cast<uintptr_t>(&va);
    gpu::Vec<uint64_t> bus;
    bool ok = usr::ring_call(ring, q) == 0 && va && bus.resize(size / kPage);
    if (ok) {
        q = usr::make_sqe(abi::OpCode::kDmaAlloc, static_cast<uint32_t>(id), 0, size, abi::kDmaShmPages, 0);
        q.aux[0] = reinterpret_cast<uintptr_t>(bus.data());
        ok = usr::ring_call(ring, q) == 0;
    }
    const uint32_t at = ok ? map_pages(d, bus.data(), size / kPage, kPage, align) : 0;
    if (!at) return shm_release(ring, static_cast<uint32_t>(id)), false;
    out = {reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va)), at, size, static_cast<uint32_t>(id)};
    return true;
}

void bo_free(Device& d, Bo& bo) {
    if (!bo.valid()) return;
    unmap_pages(d, bo.gpu, bo.bytes);
    shm_release(*d.ring, bo.shm);
    bo = {};
}

} // namespace fb::viv
