// Reusable PowerVR SGX535 / SGX540 2D/3D GPU core interface
// Completely bus- and display-agnostic (zero PCI or Intel display dependencies).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/pvr-sgx/frame.h"
#include "drivers/pvr-sgx/hw.h"
#include "drivers/pvr-sgx/mmu.h"
#include <stddef.h>
#include <stdint.h>

namespace pvr::sgx {

struct PlatformOps {
    const CoreDesc* core = &kSgx535; // the generation of the platform's core, confirmed by its id
    uintptr_t mmio_base = 0;
    size_t    mmio_size = 0;
    void*     ctx = nullptr;

    uint64_t (*now_us)(void* ctx) = nullptr;
    void     (*delay_us)(void* ctx, uint32_t us) = nullptr;
    bool     (*dma_alloc_page)(void* ctx, uint32_t& out_pa, uintptr_t& out_va) = nullptr;
    void     (*dma_free_page)(void* ctx, uintptr_t va) = nullptr;
    // Optional multi-page scatter-gather DMA buffer allocator (contiguous CPU VA, <4 GiB PAs).
    // Required for 3D rendering; if nullptr, 2D-only mode is used.
    bool     (*dma_alloc_buf)(void* ctx, uint32_t pages, uint32_t* out_pas,
                              uintptr_t& out_va, uint32_t& out_handle, bool want_wc) = nullptr;
    void     (*dma_free_buf)(void* ctx, uint32_t handle, uintptr_t va, uint32_t pages) = nullptr;
    void     (*cache_clean)(void* ctx, const void* addr, size_t bytes) = nullptr;
    void     (*cache_invalidate)(void* ctx, const void* addr, size_t bytes) = nullptr;
    bool     page_wc = false;     // dma_alloc_page maps write-combined: a fence publishes a write
    bool     stale_reads = false; // any mapping, write-combined ones too, needs cache_invalidate before a read of GPU output
};

struct DmaBuf {
    uintptr_t cpu_va = 0u;
    uint32_t  gpu_va = 0u;
    uint32_t  pages  = 0u;
    uint32_t  handle = 0u;
    bool      wc     = false;

    bool     valid() const { return cpu_va != 0u && pages != 0u; }
    uint32_t bytes() const { return pages * kMmuPageBytes; }
    uint8_t* ptr()   const { return reinterpret_cast<uint8_t*>(cpu_va); }
    uint32_t* u32()  const { return reinterpret_cast<uint32_t*>(cpu_va); }
};

class Device {
public:
    bool init(const PlatformOps& ops);
    bool init_3d();
    void stop();

    // Map physical 4 KiB pages into the SGX linear surface window (Layout::surface + offset).
    // Call commit_mmu() after mapping a batch of pages to invalidate the BIF TLB.
    bool map_surface_page(uint32_t surface_off, uint32_t phys_addr, bool cached = false);
    bool map_surface_range(uint32_t surface_off, uint32_t phys_base, uint32_t bytes, bool cached = false);
    void commit_mmu();
    uint32_t surface_mapped_bytes() const { return surface_mapped_bytes_; }

    // Hardware 2D blitter operations (offsets are relative to Layout::surface).
    bool twod_fill(uint32_t dst_off, uint32_t stride_bytes,
                   uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                   uint32_t bpp_bytes, uint32_t pixel);
    bool twod_copy(uint32_t dst_off, uint32_t dst_stride,
                   uint32_t src_off, uint32_t src_stride,
                   uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                   uint32_t w, uint32_t h, uint32_t bpp_bytes, bool wait = true);
    bool twod_wait_idle();

    // Copies between 32-bit linear surfaces (offsets as above, the render target included): the 2D block, or a transfer
    // render on a core without one.
    bool copy_ready() const { return twod_ready_ || (core().transfer_copy && threed_ready_); }
    bool copy_surface(uint32_t dst_off, uint32_t dst_stride, uint32_t src_off, uint32_t src_stride,
                      const CopyConfig& rect, bool wait);
    bool copy_wait_idle();
    uint32_t target_surface_off() const { return core().layout->target - core().layout->surface; }
    // Bytes of a linear 32-bit target. A copy reads whole tiles of it.
    uint32_t target_bytes_for(uint32_t stride_px, uint32_t height) const {
        return stride_px * (core().transfer_copy ? (height + 15u) & ~15u : height) * 4u;
    }
    // Row and buffer sizes of targets the passes allocate
    uint32_t color_stride_px(uint32_t w) const { return align_px(w, 32u); }
    uint32_t depth_stride_px(uint32_t w) const { return align_px(w, core().depth_align); }
    uint64_t depth_bytes_for(uint32_t w, uint32_t h, uint32_t samples) const {
        return uint64_t{depth_stride_px(w)} * align_px(h, 16u) * 4u * samples;
    }
    // Where the CPU sees the surface window, for the cache maintenance of what the GPU renders into it.
    void set_surface_cpu(const volatile void* va) { surface_cpu_ = const_cast<const void*>(va); }

    // Hardware 3D scene submission and buffer accessors.
    bool ensure_target_buf(uint32_t min_bytes);
    bool ensure_depth_buf(uint32_t min_bytes);
    bool submit_3d(const FrameConfig& cfg, const FrameDrawDesc* draws, uint32_t ndraws);
    bool submit_3d_async(const FrameConfig& cfg, const FrameDrawDesc* draws, uint32_t ndraws);
    bool threed_wait_idle();
    bool threed_poll_idle(bool& out_ok);
    bool threed_pending() const { return threed_pending_; }
    uint64_t vistest_accum(uint32_t reg) const {
        return (reg < kIspVistestRegs) ? vistest_accum_[reg] : 0u;
    }

    uint32_t* usse_buf()   const { return usse_buf_.u32(); }
    uint8_t*  vtx_buf()    const { return vtx_buf_.ptr(); }
    uint8_t*  tex_buf()    const { return tex_buf_.ptr(); }
    uint32_t  tex_bytes()  const { return tex_buf_.bytes(); }
    uint8_t*  target_buf() const { return target_buf_.ptr(); }
    uint32_t  target_bytes() const { return target_buf_.bytes(); }
    uint8_t*  depth_buf()  const { return depth_buf_.ptr(); }
    uint32_t  depth_bytes() const { return depth_buf_.bytes(); }
    void      clean_cache(const void* addr, size_t bytes) const;
    void      clean_tex(size_t off, size_t bytes) const;
    void      inval_cache(const void* addr, size_t bytes) const;

    bool        ready() const { return ready_; }
    bool        twod_ready() const { return twod_ready_; }
    bool        threed_ready() const { return threed_ready_; }
    uint32_t    core_id() const { return core_id_; }
    uint32_t    core_rev() const { return core_rev_; }
    const CoreDesc& core() const { return *ops_.core; }
    const char* core_name() const { return core().name; }
    uint32_t    twod_jobs() const { return twod_jobs_; }
    uint32_t    threed_frames() const { return threed_frames_; }
    uint32_t    threed_ooms() const { return threed_ooms_; }
    uint32_t    last_3d_err() const { return last_3d_err_; }
    uint32_t    self_test_outside() const { return self_test_outside_; }
    uint32_t    self_test_inside() const { return self_test_inside_; }
    uint32_t    fault_count() const { return fault_count_; }
    uint32_t    last_fault_addr() const { return last_fault_addr_; }
    uint32_t    last_fault_stat() const { return last_fault_stat_; }
    uint64_t    time_us() const { return env_.time_us(); }
    uint32_t    prof_ta_avg_us() const { return threed_frames_ ? static_cast<uint32_t>(prof_ta_us_ / threed_frames_) : 0u; }
    uint32_t    prof_ras_avg_us() const { return threed_frames_ ? static_cast<uint32_t>(prof_ras_us_ / threed_frames_) : 0u; }
    uint32_t    prof_max_ntemps() const { return prof_max_ntemps_; }
    uint32_t    prof_max_vs_insns() const { return prof_max_vs_insns_; }
    uint32_t    prof_max_vs_ntemps() const { return prof_max_vs_ntemps_; }
    uint32_t    prof_fast_draws() const { return prof_fast_draws_; }
    uint32_t    prof_slow_draws() const { return prof_slow_draws_; }
    uint32_t    prof_rmw_draws() const { return prof_rmw_draws_; }
    uint32_t    prof_load_col() const { return prof_load_col_; }
    uint32_t    prof_load_z() const { return prof_load_z_; }
    uint32_t    prof_store_z() const { return prof_store_z_; }
    uint32_t    prof_rb_w() const { return prof_rb_w_; }
    uint32_t    prof_rb_h() const { return prof_rb_h_; }

private:
    static uint32_t align_px(uint32_t v, uint32_t a) { return (v + a - 1u) & ~(a - 1u); }
    bool alloc_dma_buf(DmaBuf& buf, uint32_t gpu_va, uint32_t bytes, bool cached = false, bool want_wc = false);
    void clean_buf(const DmaBuf& buf, size_t off, size_t bytes) const;
    void free_dma_buf(DmaBuf& buf);
    bool oom_cycle(const FrameStreams& streams, uint32_t& fire_flags);
    void recover_3d();
    bool threed_self_test();
    bool dpm_load();
    bool transfer_copy(const CopyConfig& cfg, uint32_t dst_off);
    bool transfer_retire();
    void inval_surface(uint32_t off, uint32_t bytes) const;

    bool twod_push(const uint32_t* words, uint32_t count);
    bool twod_is_idle() const;
    uint32_t twod_read_fence() const;
    bool twod_submit_with_fence(const uint32_t* words, uint32_t count);
    bool twod_self_test();
    void check_and_clear_faults();
    void harvest_vistest();

    PlatformOps ops_{};
    HwEnv       env_{};
    Mmu         mmu_{};

    bool        ready_ = false;
    bool        twod_ready_ = false;
    bool        threed_ready_ = false;
    uint32_t    core_id_ = 0;
    uint32_t    core_rev_ = 0;

    uintptr_t   fence_va_ = 0;
    uint32_t    fence_pa_ = 0;
    uint32_t    twod_seq_ = 0;
    bool        twod_pending_ = false;
    bool        threed_pending_ = false;
    bool        threed_vistest_ = false;
    uint64_t    threed_ras_t0_ = 0;
    bool        threed_inval_cpu_ = false;
    uint32_t    threed_rt_bytes_ = 0;
    bool        threed_to_surface_ = false;
    uint32_t    threed_surface_off_ = 0;
    const void* surface_cpu_ = nullptr;
    bool        copy_pending_ = false;
    uint32_t    copy_off_ = 0, copy_bytes_ = 0; // surface rows the pending copy writes
    uint32_t    copy_saved_[kRasterStreamDwords / 2u]{}; // the registers of its stream before it
    uint32_t    copy_stream_[kRasterStreamDwords]{};
    uint64_t    vistest_accum_[kIspVistestRegs]{};
    uint32_t    twod_jobs_ = 0;
    uint32_t    threed_frames_ = 0;
    uint32_t    threed_ooms_ = 0;
    uint32_t    last_3d_err_ = 0;
    uint32_t    self_test_outside_ = 0;
    uint32_t    self_test_inside_ = 0;
    uint32_t    fault_count_ = 0;
    uint32_t    last_fault_addr_ = 0;
    uint32_t    last_fault_stat_ = 0;
    uint64_t    prof_ta_us_ = 0;
    uint64_t    prof_ras_us_ = 0;
    uint32_t    prof_max_ntemps_ = 0;
    uint32_t    prof_max_vs_insns_ = 0;
    uint32_t    prof_max_vs_ntemps_ = 0;
    uint32_t    prof_fast_draws_ = 0;
    uint32_t    prof_slow_draws_ = 0;
    uint32_t    prof_rmw_draws_ = 0;
    uint32_t    prof_load_col_ = 0;
    uint32_t    prof_load_z_ = 0;
    uint32_t    prof_store_z_ = 0;
    uint32_t    prof_rb_w_ = 0;
    uint32_t    prof_rb_h_ = 0;
    uint32_t    surface_mapped_bytes_ = 0;

    // 3D DMA buffers and scene/DPM state
    DmaBuf      param_buf_{};
    DmaBuf      dpm_pt_buf_{};
    DmaBuf      oom_pt_buf_{};
    DmaBuf      scene_buf_{};
    DmaBuf      heap_buf_{};
    DmaBuf      usse_buf_{};
    DmaBuf      rastgeom_buf_{};
    DmaBuf      vtx_buf_{};
    DmaBuf      tex_buf_{};
    DmaBuf      target_buf_{};
    DmaBuf      depth_buf_{};

    SceneEnv    scene_env_{};
    bool        dpm_loaded_ = false;
    bool        dpm_free_late_ = false; // a forced free has not answered yet
    uint32_t    dpm_cookie_[16]{};
    uint32_t    scene_w_ = 0u;
    uint32_t    scene_h_ = 0u;
    uint32_t    scene_samples_ = 1u;
    uint32_t    scene_cookie_[kCookieDwords]{};
    uint32_t    scene_need_ = 0u;
    uint32_t    scene_clear_start_ = 0u;
    uint32_t    scene_clear_pages_ = 0u;
};

} // namespace pvr::sgx
