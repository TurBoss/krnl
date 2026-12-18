// Reusable PowerVR SGX5xx / SGX535 2D/3D GPU core interface
// Completely bus- and display-agnostic (zero PCI or Intel display dependencies).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/pvr-sgx/hw.h"
#include "drivers/pvr-sgx/mmu.h"
#include <stddef.h>
#include <stdint.h>

namespace pvr::sgx {

struct PlatformOps {
    uintptr_t mmio_base = 0;
    size_t    mmio_size = 0;
    void*     ctx = nullptr;

    uint64_t (*now_us)(void* ctx) = nullptr;
    void     (*delay_us)(void* ctx, uint32_t us) = nullptr;
    bool     (*dma_alloc_page)(void* ctx, uint32_t& out_pa, uintptr_t& out_va) = nullptr;
    void     (*dma_free_page)(void* ctx, uintptr_t va) = nullptr;
    void     (*cache_clean)(void* ctx, const void* addr, size_t bytes) = nullptr;
    void     (*cache_invalidate)(void* ctx, const void* addr, size_t bytes) = nullptr;
};

class Device {
public:
    bool init(const PlatformOps& ops);
    void stop();

    // Map physical 4 KiB pages into the SGX linear surface window (kSurfaceBaseVa + offset).
    // Call commit_mmu() after mapping a batch of pages to invalidate the BIF TLB.
    bool map_surface_page(uint32_t surface_off, uint32_t phys_addr, bool cached = false);
    bool map_surface_range(uint32_t surface_off, uint32_t phys_base, uint32_t bytes, bool cached = false);
    void commit_mmu();

    // Hardware 2D blitter operations (offsets are relative to kSurfaceBaseVa).
    bool twod_fill(uint32_t dst_off, uint32_t stride_bytes,
                   uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                   uint32_t bpp_bytes, uint32_t pixel);
    bool twod_copy(uint32_t dst_off, uint32_t dst_stride,
                   uint32_t src_off, uint32_t src_stride,
                   uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                   uint32_t w, uint32_t h, uint32_t bpp_bytes);
    bool twod_wait_idle();

    bool        ready() const { return ready_; }
    bool        twod_ready() const { return twod_ready_; }
    uint32_t    core_id() const { return core_id_; }
    uint32_t    core_rev() const { return core_rev_; }
    const char* core_name() const;
    uint32_t    twod_jobs() const { return twod_jobs_; }
    uint32_t    fault_count() const { return fault_count_; }
    uint32_t    last_fault_addr() const { return last_fault_addr_; }
    uint32_t    last_fault_stat() const { return last_fault_stat_; }

private:
    bool twod_push(const uint32_t* words, uint32_t count);
    bool twod_is_idle() const;
    uint32_t twod_read_fence() const;
    bool twod_submit_with_fence(const uint32_t* words, uint32_t count);
    bool twod_self_test();
    void check_and_clear_faults();

    PlatformOps ops_{};
    HwEnv       env_{};
    Mmu         mmu_{};

    bool        ready_ = false;
    bool        twod_ready_ = false;
    uint32_t    core_id_ = 0;
    uint32_t    core_rev_ = 0;
    uint8_t     vopt_[kVoptCount]{};

    uintptr_t   fence_va_ = 0;
    uint32_t    fence_pa_ = 0;
    uint32_t    twod_seq_ = 0;
    bool        twod_pending_ = false;
    uint32_t    twod_jobs_ = 0;
    uint32_t    fault_count_ = 0;
    uint32_t    last_fault_addr_ = 0;
    uint32_t    last_fault_stat_ = 0;
};

} // namespace pvr::sgx
