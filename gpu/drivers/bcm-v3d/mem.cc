// Broadcom V3D memory of the driver: system pages in the GPU address space
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/mem.h"
#include "common/ring_client.h"
#include "core/vec.h"

namespace fb::v3d {

namespace {

void shm_release(abi::IoRing& ring, uint32_t id) {
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmUnmap, id, 0, 0, 0, 0));
}

} // namespace

bool bo_alloc(Device& d, uint32_t bytes, Bo& out, uint32_t align) {
    const uint32_t size = (bytes + pte::kPage - 1) & ~(pte::kPage - 1);
    if (!size || size < bytes) return false;
    const uint32_t pages = size / pte::kPage;
    abi::IoRing& ring = *d.ring;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, size, abi::kShmDmaPages, 0x3d2);
    q.aux[2] = d.id.pa_width && d.id.pa_width < 64 ? uint64_t{1} << d.id.pa_width : pte::kMaxBus;
    const int32_t id = usr::ring_call(ring, q);
    if (id <= 0) return false;
    uint64_t va = 0;
    q = usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(id), 0, 0, abi::kMapWc, 0x3d3);
    q.aux[0] = reinterpret_cast<uintptr_t>(&va);
    gpu::Vec<uint64_t> bus;
    bool ok = usr::ring_call(ring, q) == 0 && va && bus.resize(pages);
    if (ok) {
        q = usr::make_sqe(abi::OpCode::kDmaAlloc, static_cast<uint32_t>(id), 0, size, abi::kDmaShmPages, 0x3d4);
        q.aux[0] = reinterpret_cast<uintptr_t>(bus.data());
        ok = usr::ring_call(ring, q) == 0;
    }
    const uint64_t at = ok ? d.va.alloc(size, align < pte::kPage ? pte::kPage : align) : 0;
    if (!at || !d.table.map(at, bus.data(), pages, pte::kPage, true)) {
        if (at) d.va.release(at, size);
        shm_release(ring, static_cast<uint32_t>(id));
        return false;
    }
    (void)mmu_flush(d);
    out = {reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va)), static_cast<uint32_t>(at), size, static_cast<uint32_t>(id)};
    return true;
}

void bo_free(Device& d, Bo& bo) {
    if (!bo.valid()) return;
    d.table.unmap(bo.gpu, bo.bytes);
    (void)mmu_flush(d);
    d.va.release(bo.gpu, bo.bytes);
    shm_release(*d.ring, bo.shm);
    bo = {};
}

} // namespace fb::v3d
