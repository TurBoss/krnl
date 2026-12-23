// NVIDIA Tegra20/30 driver on krnl: register access, system pages, block mapping
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nvidia-tegra/mem_krnl.h"
#include "common/pci_client.h"
#include "common/ring_client.h"

namespace fb::tegra {

namespace {

abi::IoRing* g_ring = nullptr;

uint32_t io_rd(uintptr_t a) { return *reinterpret_cast<volatile uint32_t*>(a); }
void io_wr(uintptr_t a, uint32_t v) {
    // Writes to system pages (tables, push buffers) reach memory before the register write starts a client
#if defined(__arm__)
    asm volatile("mcr p15, 0, %0, c7, c10, 4" : : "r"(0) : "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
    *reinterpret_cast<volatile uint32_t*>(a) = v;
}
void io_delay(uint32_t us) {
    const uint64_t end = usr::clock_us(*g_ring) + us;
    while (usr::clock_us(*g_ring) <= end) {}
}

bool pages_alloc(void* ctx, uint32_t bytes, uint8_t*& cpu, uint64_t* bus, uint32_t& handle) {
    abi::IoRing& ring = *static_cast<abi::IoRing*>(ctx);
    abi::Sqe q = usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, bytes, abi::kShmDmaPages, 0x7e1);
    q.aux[2] = uint64_t{1} << 32; // every client address is 32 bits
    const int32_t id = usr::ring_call(ring, q);
    if (id <= 0) return false;
    uint64_t va = 0;
    q = usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(id), 0, 0, abi::kMapWc, 0x7e2);
    q.aux[0] = reinterpret_cast<uintptr_t>(&va);
    bool ok = usr::ring_call(ring, q) == 0 && va;
    if (ok) {
        q = usr::make_sqe(abi::OpCode::kDmaAlloc, static_cast<uint32_t>(id), 0, bytes, abi::kDmaShmPages, 0x7e3);
        q.aux[0] = reinterpret_cast<uintptr_t>(bus);
        ok = usr::ring_call(ring, q) == 0;
    }
    if (!ok) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmUnmap, static_cast<uint32_t>(id), 0, 0, 0, 0x7e4));
        return false;
    }
    cpu = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va));
    handle = static_cast<uint32_t>(id);
    return true;
}

void pages_release(void* ctx, uint32_t handle) {
    usr::ring_call(*static_cast<abi::IoRing*>(ctx), usr::make_sqe(abi::OpCode::kShmUnmap, handle, 0, 0, 0, 0x7e5));
}

bool table_alloc(void* ctx, TablePage& out) {
    uint8_t* cpu = nullptr;
    uint32_t handle = 0;
    if (!pages_alloc(ctx, kPage, cpu, &out.bus, handle)) return false;
    out.cpu = reinterpret_cast<uint32_t*>(cpu);
    return true;
}

} // namespace

void krnl_io_install(abi::IoRing& ring) {
    g_ring = &ring;
    g_io = {io_rd, io_wr, io_delay};
}

PageSource krnl_pages(abi::IoRing& ring) { return {&ring, pages_alloc, pages_release}; }
TableAlloc krnl_tables(abi::IoRing& ring) { return {&ring, table_alloc}; }

bool find_block(abi::IoRing& ring, const char* suffix, bool t30, abi::PlatformDevInfo& out) {
    char compat[32] = "nvidia,tegra20-";
    if (t30) compat[13] = '3';
    size_t n = 15;
    for (size_t i = 0; suffix[i] && n + 1 < sizeof compat; ++i) compat[n++] = suffix[i];
    compat[n] = '\0';
    bool found = false;
    usr::for_each_platform_dev(ring, [&](uint32_t, const abi::PlatformDevInfo& dev) {
        if (!usr::dt_compat_is(dev, compat) || !dev.mmio_va) return true;
        out = dev;
        found = true;
        return false;
    }, abi::kPlatformTegra);
    return found;
}

} // namespace fb::tegra
