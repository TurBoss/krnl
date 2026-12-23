// Adreno 7xx: the memory of gpu-srv in a GPU address space
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "common/vec.h"
#include "core/util/range_heap.h"
#include "drivers/qcom-adreno/mmu.h"
#include "drivers/qcom-adreno/platform.h"

namespace fb::adreno::mem {

// Offsets from FbDev::pixels are GPU addresses kBase + off: [0, vram) is the display's physically contiguous
// memory, above it the system memory of hw_sys_take and the shared buffers of hw_sys_map.
constexpr uint64_t kBase = 1ull << 32;

class Space {
public:
    Space() = default;
    Space(const Space&) = delete;
    Space& operator=(const Space&) = delete;
    ~Space() { release(); }

    // reach: bytes of address space above the VRAM for system memory
    bool init(const Platform& p, mmu::PageTable& pt, uint32_t asid, uint64_t vram_pa, uint64_t vram_bytes,
              uint64_t reach);
    // Unmaps and frees everything; the GPU must be done with it
    void release();

    static uint64_t iova(uint64_t off) { return kBase + off; }
    uint64_t vram() const { return vram_; }
    uint64_t reach() const { return reach_; }
    // Shared buffers need IO-coherent GPU accesses: the CPU does not flush them
    bool can_share() const { return p_ && p_->dma_coherent; }

    // Zeroed system memory; size: what it holds of the address space; exec: shader code may be fetched from it
    bool take(uint64_t bytes, uint64_t& off, uint8_t*& cpu, uint64_t& size, bool exec = false);
    // Frees system memory of take; returns its size, 0 for an unknown offset
    uint64_t give(uint64_t off);
    // count pages of page bytes at the bus addresses, the CPU mapping cpu
    bool map(const uint64_t* bus, uint32_t count, uint32_t page, uint8_t* cpu, uint64_t& off);
    void unmap(uint64_t off);
    // CPU address of [off, off + bytes) in system memory, nullptr when it is not in one mapping
    uint8_t* cpu(uint64_t off, uint64_t bytes) const;
    uint32_t mappings() const { return static_cast<uint32_t>(maps_.size()); }

private:
    struct Map {
        uint64_t off = 0, size = 0;
        uint8_t* cpu = nullptr;
        DmaBuf buf; // memory of take, empty for shared buffers
    };
    size_t above(uint64_t off) const;
    const Map* at(uint64_t off) const;
    bool add(const Map& m);
    void drop(size_t i);
    uint32_t flags(bool exec = false) const;

    const Platform* p_ = nullptr;
    mmu::PageTable* pt_ = nullptr;
    uint32_t asid_ = 0;
    uint64_t vram_ = 0, reach_ = 0;
    gpu::RangeHeap heap_; // offsets above the VRAM
    usr::Vec<Map> maps_;  // sorted by offset
};

} // namespace fb::adreno::mem
