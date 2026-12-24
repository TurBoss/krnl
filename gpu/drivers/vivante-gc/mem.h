// Vivante GC memory of the driver: system pages in the GPU address space
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/vivante-gc/device.h"

namespace fb::viv {

// Pages the CPU maps write-combining (the GPU does not snoop the CPU caches) and the MMU maps at gpu
struct Bo {
    uint8_t* cpu = nullptr;
    uint32_t gpu = 0;
    uint32_t bytes = 0;
    uint32_t shm = 0;
    bool valid() const { return cpu != nullptr; }
};

bool bo_alloc(Device& d, uint32_t bytes, Bo& out, uint32_t align = kPage);
// The GPU must be done with it
void bo_free(Device& d, Bo& bo);
// Maps pages of `page` bytes at bus[i] into the GPU address space; 0 when it cannot
uint32_t map_pages(Device& d, const uint64_t* bus, uint32_t count, uint32_t page, uint32_t align = kPage);
void unmap_pages(Device& d, uint32_t gpu, uint64_t bytes);
// Maps count 4 KiB pages at a GPU address the caller has taken from Device::va; false when it cannot
bool map_at(Device& d, uint32_t gpu, const uint64_t* bus, uint32_t count);
void unmap_at(Device& d, uint32_t gpu, uint64_t bytes);
// Highest end address of a page the MMU entries take
inline uint64_t page_limit(const Device& d) { return d.id.mmu_version() == 1 ? uint64_t{1} << 32 : uint64_t{1} << 40; }

} // namespace fb::viv
