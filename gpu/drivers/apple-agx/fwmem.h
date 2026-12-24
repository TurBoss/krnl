// Apple AGX memory: DMA buffers in 16 KiB pages, UAT table pages and address range heaps of a GPU VM
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "core/util/range_heap.h"
#include "core/vec.h"
#include "drivers/apple-agx/uat.h"

namespace fb::apple_agx {

// Zeroed memory of 16 KiB pages, each physically contiguous, mapped contiguously for the CPU
struct DmaBuf {
    uint8_t* cpu = nullptr;
    uint64_t bytes = 0;
    gpu::Vec<uint64_t> pages; // physical address of each 16 KiB page
    uint32_t handle = 0;
};

// What the driver needs of the system; host tests supply a fake
struct Platform {
    void* ctx = nullptr;
    // wc: write-combined CPU mapping, for structures the firmware reads uncached
    bool (*dma_alloc)(void* ctx, uint64_t bytes, bool wc, DmaBuf& out) = nullptr;
    void (*dma_free)(void* ctx, DmaBuf& b) = nullptr;
    // Broadcast TLB invalidation the UAT observes: asid 0xFFFF all, bytes 0 the whole ASID
    void (*tlbi)(void* ctx, uint32_t asid, uint64_t va, uint64_t bytes) = nullptr;
    void (*delay_us)(void* ctx, uint32_t us) = nullptr;
    uint64_t (*now_us)(void* ctx) = nullptr;
};

// Firmware VM layout; m1n1's HwDataB blob holds the timestamp base and the unknown page (mmu.rs:123-160,
// gpu.rs IOVA_KERN_*, m1n1 rust/src/gpu/initdata.rs:442-443)
namespace iova {
constexpr uint64_t kKernBase = 0xffffffa000000000ull, kKernTop = 0xffffffb000000000ull;
constexpr uint64_t kPriv = 0xffffffa000000000ull, kPrivTop = 0xffffffa600000000ull;
constexpr uint64_t kGpuRo = 0xffffffa600000000ull, kGpuRoTop = 0xffffffa800000000ull;
constexpr uint64_t kShared = 0xffffffa800000000ull, kSharedTop = 0xffffffaa00000000ull;
constexpr uint64_t kSharedRo = 0xffffffaa00000000ull, kSharedRoTop = 0xffffffac00000000ull;
constexpr uint64_t kGpu = 0xffffffac00000000ull, kGpuTop = 0xffffffae00000000ull;
constexpr uint64_t kRtkit = 0xffffffae00000000ull, kRtkitTop = 0xffffffae10000000ull;
constexpr uint64_t kTimestamp = 0xffffffae10000000ull, kTimestampTop = 0xffffffae14000000ull;
constexpr uint64_t kMmio = 0xffffffaf00000000ull, kMmioTop = 0xffffffb000000000ull;
constexpr uint64_t kBufMgrLow = 0x2000000000ull, kBufMgrHigh = 0xffffffaeffff0000ull;
constexpr uint64_t kUserBase = uat::kPage, kUserTop = 1ull << uat::kIas;
constexpr uint64_t kUnkPage = kUserTop - 2 * uat::kPage;
} // namespace iova

// Table pages of all UAT tables of the driver, with their CPU views
class TablePool {
public:
    TablePool() = default;
    TablePool(const TablePool&) = delete;
    TablePool& operator=(const TablePool&) = delete;
    ~TablePool() { release(); }

    void init(const Platform& p) { p_ = &p; }
    void release();
    // Pages the driver did not allocate, such as the bootloader's firmware VM tables in reserved memory: readable,
    // never handed out or freed
    bool adopt(uint64_t pa, uint8_t* cpu);
    uat::TableOps ops() { return {this, &TablePool::cpu_of, &TablePool::alloc_of, &TablePool::free_of}; }
    uint32_t pages_in_use() const { return used_; }

private:
    struct Page {
        uint64_t pa;
        uint8_t* cpu;
        bool free, owned;
    };
    static uint64_t* cpu_of(void* ctx, uint64_t pa);
    static bool alloc_of(void* ctx, uint64_t& pa);
    static void free_of(void* ctx, uint64_t pa);

    const Platform* p_ = nullptr;
    gpu::Vec<DmaBuf*> bufs_;
    gpu::Vec<Page> pages_; // adopted and allocated, sorted by pa
    uint32_t used_ = 0;
};

// Objects in one address range of a VM, mapped with one protection; grows by DMA arenas, objects never cross one
class Heap {
public:
    Heap() = default;
    Heap(const Heap&) = delete;
    Heap& operator=(const Heap&) = delete;
    ~Heap() { release(); }

    // arena: least DMA allocation; wc: CPU mapping for structures shared uncached with the firmware
    bool init(const Platform& p, uat::PageTable& pt, uint32_t asid, uint64_t base, uint64_t top, uat::Prot prot,
              bool wc, uint64_t arena = 256 * 1024);
    // Unmaps and frees every arena; the GPU must be done with them
    void release();
    static constexpr uint32_t kMaxAlign = 1u << 20;
    // Zeroed object; align a power of two up to kMaxAlign
    bool alloc(uint64_t bytes, uint32_t align, uint8_t*& cpu, uint64_t& va);
    void free(uint64_t va, uint64_t bytes);
    bool va_of(const uint8_t* cpu, uint64_t& va) const;
    // CPU view of [va, va + bytes) inside one arena, nullptr otherwise
    uint8_t* cpu(uint64_t va, uint64_t bytes = 1) const;
    bool contains(uint64_t va) const { return va >= base_ && va < top_; }
    uint64_t mapped_bytes() const { return mapped_; }

private:
    struct Arena {
        uint64_t va = 0, bytes = 0;
        DmaBuf* buf = nullptr;
        gpu::RangeHeap free; // addresses inside the arena
    };
    bool grow(uint64_t bytes, uint32_t align);
    const Arena* arena_of(uint64_t va) const;

    const Platform* p_ = nullptr;
    uat::PageTable* pt_ = nullptr;
    uint32_t asid_ = 0;
    uint64_t base_ = 0, top_ = 0, arena_ = 0, mapped_ = 0;
    uat::Prot prot_{};
    bool wc_ = false;
    gpu::RangeHeap va_; // address ranges of arenas
    gpu::Vec<Arena*> arenas_;
};

} // namespace fb::apple_agx
