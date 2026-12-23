// NVIDIA Tegra20/30 GPU device: memory in the device address space, command streams, channels
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "core/util/range_heap.h"
#include "drivers/nvidia-tegra/host1x.h"
#include "drivers/nvidia-tegra/mmu.h"

namespace fb::tegra {

// System pages: bus address per 4 KiB page, CPU mapping write-combining (the clients do not snoop the CPU caches)
struct PageSource {
    void* ctx = nullptr;
    bool (*alloc)(void* ctx, uint32_t bytes, uint8_t*& cpu, uint64_t* bus, uint32_t& handle) = nullptr;
    void (*release)(void* ctx, uint32_t handle) = nullptr;
};

struct Bo {
    uint8_t* cpu = nullptr;
    uint32_t iova = 0;
    uint32_t bytes = 0;
    uint32_t handle = 0;
    bool valid() const { return cpu != nullptr; }
};

// Words of one client job, gathered from where they are written
struct Stream {
    uint32_t* cpu = nullptr;
    uint32_t iova = 0;
    uint32_t cap = 0, n = 0;
    uint32_t incrs = 0;
    uint32_t chunk = 0;
    bool overflow = false;
    void push(uint32_t w) {
        if (n < cap) cpu[n++] = abi::cpu_to_le32(w);
        else overflow = true;
    }
    uint32_t room() const { return cap - n; }
};

struct Device {
    Soc soc;
    Host1x host;
    Iommu mmu;
    gpu::RangeHeap iova;
    PageSource pages;
    Channel gr2d, gr3d;
    Bo pb2d, pb3d;
    // Command chunks with the fence of their last use on the channel
    struct Chunk {
        Bo bo;
        Channel* ch = nullptr;
        uint32_t fence = 0;
        bool busy = false; // between stream_begin and stream_submit
    };
    gpu::Vec<Chunk> chunks;
    uint32_t chunk_bytes = 64u << 10;
};

bool bo_alloc(Device& d, uint32_t bytes, Bo& out, uint32_t align = kPage);
void bo_free(Device& d, Bo& bo);

// Sync points of the channels (host1x01 has 32; Linux reserves the first ones for vblank)
constexpr uint32_t kSyncpt2d = 18, kSyncpt3d = 19;
constexpr uint32_t kChannel2d = 2, kChannel3d = 3;

// Memory, address space, channels; host1x and the GPU blocks powered and clocked by the caller (driver.cc)
bool device_init(Device& d, uint32_t pb_bytes = 4096);
void device_fini(Device& d);

// A stream of at least words words, in a chunk the GPU is done with
bool stream_begin(Device& d, Stream& s, uint32_t words);
// Ends the job with an OP_DONE increment of the channel's sync point and submits it; fence to wait for
bool stream_submit(Device& d, Channel& ch, uint32_t cls, Stream& s, uint32_t& fence);
bool wait_fence(Device& d, const Channel& ch, uint32_t fence, uint32_t timeout_us = 1000000);

} // namespace fb::tegra
