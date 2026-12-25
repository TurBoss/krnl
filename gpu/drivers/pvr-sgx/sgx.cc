// Reusable PowerVR SGX535 / SGX540 2D/3D GPU core implementation
// Bus- and display-agnostic; zero PCI or Intel display dependencies.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-sgx/sgx.h"

namespace pvr::sgx {

namespace {

constexpr uint32_t kTwodSurfaceBias   = 0x00100000u; // the surface window lies 1 MiB past the 2D requestor's base
constexpr uint32_t kTwodTimeoutUs     = 200000u;   // 200 ms
constexpr uint32_t kFireTimeoutUs     = 1000000u;  // 1000 ms
constexpr uint32_t kParamDefaultBytes = 32u * 1024u * 1024u; // 32 MiB (8192 pages; DPM gets 2048 pages = 1:4 ratio)
constexpr uint32_t kParamMinBytes     = 16u * 1024u * 1024u; // 16 MiB fallback
constexpr uint32_t kSceneMaxBytes     = 2u * 1024u * 1024u;  // 2 MiB (covers up to 2048x2048 @ 4x MSAA)
constexpr uint32_t kTexPoolBytes      = 16u * 1024u * 1024u; // 16 MiB texture staging pool
constexpr uint32_t kTargetMaxBytes    = 16u * 1024u * 1024u; // 16 MiB target slot
constexpr uint32_t kDepthMaxBytes     = 16u * 1024u * 1024u; // 16 MiB depth slot
constexpr uint32_t kMaxOomRecoveries  = 8u;

} // namespace

void Device::clean_cache(const void* addr, size_t bytes) const {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (ops_.cache_clean && addr && bytes > 0u) {
        ops_.cache_clean(ops_.ctx, addr, bytes);
    }
}

void Device::inval_cache(const void* addr, size_t bytes) const {
    if (ops_.cache_invalidate && addr && bytes > 0u) {
        ops_.cache_invalidate(ops_.ctx, addr, bytes);
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

void Device::clean_buf(const DmaBuf& buf, size_t off, size_t bytes) const {
    if (!buf.valid() || bytes == 0u) return;
    if (buf.wc) {
        // Write-combining mapping bypasses CPU cache; drain WC fill buffers with a store fence.
#if defined(__i386__) || defined(__x86_64__)
        asm volatile("sfence" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
        return;
    }
    clean_cache(buf.ptr() + off, bytes);
}

void Device::clean_tex(size_t off, size_t bytes) const {
    clean_buf(tex_buf_, off, bytes);
}

bool Device::alloc_dma_buf(DmaBuf& buf, uint32_t gpu_va, uint32_t bytes, bool cached, bool want_wc) {
    if (!ops_.dma_alloc_buf || !mmu_.valid() || bytes == 0u) return false;
    const uint32_t pages = (bytes + kMmuPageBytes - 1u) >> kMmuPteShift;
    if (pages == 0u) return false;

    gpu::Vec<uint32_t> pas;
    if (!pas.resize(pages)) return false;
    uintptr_t cpu_va = 0u;
    uint32_t handle = 0u;
    if (!ops_.dma_alloc_buf(ops_.ctx, pages, pas.data(), cpu_va, handle, want_wc) || cpu_va == 0u) {
        return false;
    }

    for (uint32_t i = 0; i < pages; ++i) {
        if (!mmu_.map_page(gpu_va + i * kMmuPageBytes, pas[i], cached)) {
            for (uint32_t j = 0; j < i; ++j) {
                mmu_.unmap_page(gpu_va + j * kMmuPageBytes);
            }
            if (ops_.dma_free_buf) ops_.dma_free_buf(ops_.ctx, handle, cpu_va, pages);
            return false;
        }
    }

    buf.cpu_va = cpu_va;
    buf.gpu_va = gpu_va;
    buf.pages  = pages;
    buf.handle = handle;
    buf.wc     = want_wc;
    // Flush dirty WB cache lines left by kernel zero-fill so later CPU L2 evictions
    // cannot overwrite non-coherent DMA writes in RAM or alias WC writes.
    clean_cache(buf.ptr(), static_cast<size_t>(pages) * kMmuPageBytes);
    return true;
}

void Device::free_dma_buf(DmaBuf& buf) {
    if (!buf.valid()) return;
    for (uint32_t i = 0; i < buf.pages; ++i) {
        mmu_.unmap_page(buf.gpu_va + i * kMmuPageBytes);
    }
    if (ops_.dma_free_buf) {
        ops_.dma_free_buf(ops_.ctx, buf.handle, buf.cpu_va, buf.pages);
    }
    buf = DmaBuf{};
}

bool Device::init(const PlatformOps& ops) {
    ops_ = ops;
    ready_ = false;
    twod_ready_ = false;
    threed_ready_ = false;
    twod_pending_ = false;
    dpm_loaded_ = false;
    twod_seq_ = 0u;
    twod_jobs_ = 0u;
    threed_frames_ = 0u;
    threed_ooms_ = 0u;
    fault_count_ = 0u;
    last_fault_addr_ = 0u;
    last_fault_stat_ = 0u;
    scene_w_ = 0u;
    scene_h_ = 0u;

    if (!ops_.mmio_base || ops_.mmio_size < core().mmio_bytes || !ops_.dma_alloc_page) {
        return false;
    }

    env_.mmio     = ops_.mmio_base;
    env_.ctx      = ops_.ctx;
    env_.now_us   = ops_.now_us;
    env_.delay_us = ops_.delay_us;
    env_.use_ctrl = 0xFFFFu;
    env_.core     = ops_.core;
    env_.errata   = 0u;
    copy_pending_ = false;
    dpm_free_late_ = false;

    // 1. Probe silicon ID and revision before touching reset/MMU registers.
    core_id_  = env_.rd(core().reg_core_id);
    core_rev_ = env_.rd(core().reg_core_rev);
    if (core_id_ >> 16 != core().id) return false;
    env_.errata = core().errata(core_rev_);

    // 2. Initialize SGX two-level MMU and allocate the 2D block's fence page.
    MmuAllocOps mmu_ops{};
    mmu_ops.ctx         = ops_.ctx;
    mmu_ops.alloc_page  = ops_.dma_alloc_page;
    mmu_ops.free_page   = ops_.dma_free_page;
    mmu_ops.cache_clean = ops_.page_wc ? nullptr : ops_.cache_clean;
    if (!mmu_.init(mmu_ops)) {
        return false;
    }

    if (core().twod) {
        if (!ops_.dma_alloc_page(ops_.ctx, fence_pa_, fence_va_)) {
            mmu_.teardown();
            return false;
        }
        auto* fz = reinterpret_cast<volatile uint32_t*>(fence_va_);
        for (uint32_t i = 0; i < kMmuPageBytes / 4u; ++i) fz[i] = 0u;
        clean_cache(reinterpret_cast<const void*>(fence_va_), kMmuPageBytes);

        if (!mmu_.map_page(core().layout->twod, fence_pa_, false)) {
            stop();
            return false;
        }
    }

    // 3. Bring up SGX core: cold reset, requestor bases, MMU enable, vopt/USE init, arm directory.
    cold_init(env_, mmu_.pd_phys());
    mmu_enable_requestors(env_);
    env_.use_ctrl = core().hw_init(env_, env_.rd(core().reg_core_rev));
    mmu_point(env_, mmu_.pd_phys());

    ready_ = true;

    // 4. Verify 2D blitter path end-to-end (MMU translation + slave port + fence writeback).
    twod_ready_ = core().twod && twod_self_test();
    return true;
}

bool Device::init_3d() {
    if (!ready_ || !ops_.dma_alloc_buf) return false;
    if (threed_ready_) return true;
    const Layout& va = *core().layout;

    // Allocate fixed SGX 3D DMA buffers and map into their dedicated hardware requestor windows.
    // Write-only GPU-read buffers use PAT write-combining (WC) to eliminate per-frame clflush overhead.
    if (!alloc_dma_buf(param_buf_, va.param, kParamDefaultBytes, false, false)) {
        if (!alloc_dma_buf(param_buf_, va.param, kParamMinBytes, false, false)) return false;
    }
    const uint32_t pt_bytes = dpm_pt_bytes(core(), param_buf_.pages);
    if (!alloc_dma_buf(dpm_pt_buf_, va.dpm_pt, pt_bytes, false, true) ||
        !alloc_dma_buf(oom_pt_buf_, va.oom_pt, kMmuPageBytes, false, false) ||
        !alloc_dma_buf(scene_buf_, va.scene, kSceneMaxBytes, false, true) ||
        !alloc_dma_buf(heap_buf_, va.heap, kHeapBytes, false, true) ||
        !alloc_dma_buf(usse_buf_, va.usse, kUsseBytes, false, true) ||
        !alloc_dma_buf(rastgeom_buf_, va.rastgeom, kRastgeomBytes, false, true) ||
        !alloc_dma_buf(vtx_buf_, va.vtx, kVtxBytes, false, true) ||
        !alloc_dma_buf(tex_buf_, va.tex, kTexPoolBytes, false, true)) {
        return false;
    }

    // Populate dummy 32x32 white texture at Layout::tex + 0 (first 4 KiB).
    auto* tex0 = tex_buf_.u32();
    for (uint32_t i = 0; i < 1024u; ++i) tex0[i] = 0xFFFFFFFFu;
    clean_buf(tex_buf_, 0u, 4096u);

    // Initialize static USSE system slots + state/vertex copy programs.
    frame_init_usse(core(), usse_buf_.u32(), 0xFF000000u);
    clean_buf(usse_buf_, 0u, kUsseFragPoolOff);

    // Commit all new MMU mappings to the BIF.
    commit_mmu();

    scene_env_.k              = env_;
    scene_env_.alloc_mode     = 0u;
    scene_env_.isp_reset      = true;
    scene_env_.zls            = false;
    scene_env_.oom_page_table = va.oom_pt;
    scene_env_.regions        = reinterpret_cast<volatile uint32_t (*)[2]>(oom_pt_buf_.cpu_va);
    scene_env_.sync           = ops_.stale_reads ? ops_.cache_invalidate : nullptr;

    // Run end-to-end 3D self-test (DPM heap load + clear + colored triangle + pixel readback).
    threed_ready_ = threed_self_test();
    return threed_ready_;
}

void Device::stop() {
    if (ready_) {
        (void)threed_wait_idle();
        (void)copy_wait_idle();
        env_.wrb(kRegEventHostEnable, 0u);
        env_.wrb(kRegEventHostEnable2, 0u);
        env_.wrb(kRegSoftReset, core().reset_all);
        env_.sleep_us(1000u);
        env_.wrb(kRegSoftReset, 0u);
    }
    ready_ = false;
    twod_ready_ = false;
    threed_ready_ = false;
    twod_pending_ = false;
    copy_pending_ = false;
    threed_pending_ = false;
    dpm_loaded_ = false;

    free_dma_buf(depth_buf_);
    free_dma_buf(target_buf_);
    free_dma_buf(tex_buf_);
    free_dma_buf(vtx_buf_);
    free_dma_buf(rastgeom_buf_);
    free_dma_buf(usse_buf_);
    free_dma_buf(heap_buf_);
    free_dma_buf(scene_buf_);
    free_dma_buf(oom_pt_buf_);
    free_dma_buf(dpm_pt_buf_);
    free_dma_buf(param_buf_);

    if (fence_va_ && ops_.dma_free_page) {
        ops_.dma_free_page(ops_.ctx, fence_va_);
        fence_va_ = 0;
        fence_pa_ = 0;
    }
    mmu_.teardown();
}

bool Device::ensure_target_buf(uint32_t min_bytes) {
    if (min_bytes == 0u || min_bytes > kTargetMaxBytes) return false;
    if (target_buf_.valid() && target_buf_.bytes() >= min_bytes) return true;
    if (!transfer_retire()) return false; // it may read the old one
    free_dma_buf(target_buf_);
    const uint32_t alloc_bytes = (min_bytes + 0xFFFFFu) & ~0xFFFFFu; // 1 MiB granularity
    const uint32_t clamped = (alloc_bytes > kTargetMaxBytes) ? kTargetMaxBytes : alloc_bytes;
    if (!alloc_dma_buf(target_buf_, core().layout->target, clamped, false)) return false;
    commit_mmu();
    return true;
}

bool Device::ensure_depth_buf(uint32_t min_bytes) {
    if (min_bytes == 0u || min_bytes > kDepthMaxBytes) return false;
    if (depth_buf_.valid() && depth_buf_.bytes() >= min_bytes) return true;
    free_dma_buf(depth_buf_);
    const uint32_t alloc_bytes = (min_bytes + 0xFFFFFu) & ~0xFFFFFu;
    const uint32_t clamped = (alloc_bytes > kDepthMaxBytes) ? kDepthMaxBytes : alloc_bytes;
    if (!alloc_dma_buf(depth_buf_, core().layout->depth, clamped, false)) return false;
    commit_mmu();
    return true;
}

bool Device::oom_cycle(const FrameStreams& streams, uint32_t& fire_flags) {
    uint32_t bca = 0u, rca = 0u, oflags = 0u;
    env_.wr(kRegTaZlsBase, core().layout->scene + scene_cookie_[9]);
    oom_abort(scene_env_, scene_cookie_, bca, rca, oflags);
    fire_flags |= oflags;
    if (bca != kActionRasterBlock || rca != kActionTa) return false;

    if (!wait_event_no_oom(env_, kEvTaTerminate, kFireTimeoutUs)) return false;

    for (uint32_t pass = 0; pass < 2u; ++pass) {
        fire_raster(scene_env_, 0u, streams.raster, kRasterStreamDwords,
                    scene_cookie_, core().layout->scene, streams.oom, kOomStreamDwords,
                    fire_flags, rca);
        if (!wait_event_no_oom(env_, kEvEndRender, kFireTimeoutUs)) return false;
        if (threed_vistest_) harvest_vistest();
        if (rca != kActionRaster && !wait_event_no_oom(env_, kEvDpm3dMemFree, kFireTimeoutUs)) {
            return false;
        }
        isp_reset_after(env_);
        if (rca == kActionTa) break;
        if (rca != kActionRaster) return false;
    }
    if (rca != kActionTa) return false;

    scene_switch_fire(scene_env_, fire_flags, 0u, scene_cookie_, core().layout->scene,
                      kSceneEngineTa,
                      kSceneFlagSetup | kSceneFlagSetupOnly | kSceneFlagDirty | kSceneFlagComplete,
                      nullptr, 0u, rca);
    return true;
}

// 1:2 ratio: 10 MiB active TA + 16 MiB overrun headroom
bool Device::dpm_load() {
    const CoreDesc& c = core();
    uint32_t dp = param_buf_.pages / 2u;
    if (dp <= 0x61Fu) dp = 0x680u;
    if (dp > param_buf_.pages) {
        last_3d_err_ = 7u;
        return false;
    }
    uint32_t dummy_sz = 0u;
    if (!ta_mem_info(dp, dpm_cookie_, dummy_sz)) {
        last_3d_err_ = 8u;
        return false;
    }
    if (c.host_dpm_pt) {
        // Pages of the last scene must be back before its list is replaced
        if (dpm_free_late_) (void)wait_event(env_, kEvDpm3dMemFree, kKickTimeoutUs);
        else env_.wr(kRegEventHostClear, kEvDpm3dMemFree);
        dpm_free_late_ = false;
        dpm_pt_build(c, dpm_pt_buf_.u32(), dpm_cookie_[2]);
        clean_buf(dpm_pt_buf_, 0u, dpm_pt_buf_.bytes());
    } else {
        clean_cache(dpm_pt_buf_.ptr(), dpm_pt_buf_.bytes());
    }
    if (!ta_mem_load(env_, c.layout->dpm_pt, c.layout->param,
                     kDpmMemFlagTa | kDpmMemFlagRaster | kDpmMemFlagHosta |
                     kDpmMemFlagHostd | kDpmMemFlagInit, dpm_cookie_)) {
        check_and_clear_faults();
        last_3d_err_ = 9u;
        return false;
    }
    dpm_loaded_ = true;
    return true;
}

bool Device::submit_3d_async(const FrameConfig& cfg, const FrameDrawDesc* draws, uint32_t ndraws) {
    if (!ready_ || !param_buf_.valid() || !scene_buf_.valid() || !target_buf_.valid()) {
        last_3d_err_ = 1u;
        return false;
    }
    if (!threed_wait_idle() || !transfer_retire()) return false;

    // 1. Update scene cookie when render target dimensions or MSAA sample count change.
    const uint32_t samples = (cfg.samples == kMsaa4x) ? kMsaa4x : kMsaa1x;
    const uint32_t msaa_axis = (samples == kMsaa4x) ? 2u : 1u;
    if (scene_w_ != cfg.width || scene_h_ != cfg.height || scene_samples_ != samples) {
        if (!scene_info_ms(cfg.width, cfg.height, msaa_axis, msaa_axis, scene_cookie_,
                           scene_need_, scene_clear_start_, scene_clear_pages_)) {
            last_3d_err_ = 3u;
            return false;
        }
        if (scene_need_ > scene_buf_.bytes()) {
            last_3d_err_ = 4u;
            return false;
        }
        scene_w_ = cfg.width;
        scene_h_ = cfg.height;
        scene_samples_ = samples;
    }

    // 2. Build frame (heap, rastgeom, VDM records, register streams, USE base registers).
    UseRegs use_regs{};
    FrameStreams streams{};
    if (!frame_build(cfg, draws, ndraws,
                     heap_buf_.u32(), rastgeom_buf_.u32(),
                     usse_buf_.u32(), vtx_buf_.u32(),
                     use_regs, streams)) {
        last_3d_err_ = 5u;
        return false;
    }

    // 3. Clear scene region-header pages before TA runs (prevents DPM page leaks).
    if (scene_clear_pages_ > 0u) {
        const uint32_t at = scene_clear_start_ << kMmuPteShift;
        const uint32_t bytes = scene_clear_pages_ << kMmuPteShift;
        if (at + bytes > scene_buf_.bytes()) {
            last_3d_err_ = 6u;
            return false;
        }
        __builtin_memset(scene_buf_.ptr() + at, 0, bytes);
        clean_buf(scene_buf_, at, bytes);
    }

    // 4. Flush CPU caches (or drain WC buffers) for dirty regions of GPU-read buffers.
    clean_buf(heap_buf_, 0u, 0x0380u);
    clean_buf(heap_buf_, 0x43E0u, 0x4540u - 0x43E0u);
    if (ndraws > 0u) {
        clean_buf(heap_buf_, kHeapDrawBaseOff, ndraws * kHeapDrawSlotBytes);
    }
    clean_buf(rastgeom_buf_, 0u, 0x120u);
    if (core().sec_kick) clean_buf(heap_buf_, kHeapSecKickOff, (kSecKickData + 2u) * 4u);
    if (core().pbe_line_stride) clean_buf(usse_buf_, 0u, 16u); // scale of the end-of-tile emit
    clean_buf(usse_buf_, 0x0040u, 64u); // Patched clear color instruction
    if (cfg.usse_dirty_bytes > 0u) {
        clean_buf(usse_buf_, kUsseFragPoolOff, cfg.usse_dirty_bytes);
    }
    if (cfg.vtx_usse_dirty_bytes > 0u) {
        clean_buf(usse_buf_, kUsseVtxPoolOff, cfg.vtx_usse_dirty_bytes);
    }
    // VDM draw records (2 setup + ndraws + terminator)
    clean_buf(vtx_buf_, 0u, (2u + ndraws) * 28u + 16u);
    if (cfg.vtx_dirty_bytes > 0u) {
        clean_buf(vtx_buf_, kVtxDataOff, cfg.vtx_dirty_bytes);
    } else if (ndraws > 0u) {
        clean_buf(vtx_buf_, kVtxDataOff, kVtxIdxOff - kVtxDataOff);
    }
    if (cfg.idx_dirty_bytes > 0u) {
        clean_buf(vtx_buf_, kVtxIdxOff, cfg.idx_dirty_bytes);
    } else if (ndraws > 0u) {
        clean_buf(vtx_buf_, kVtxIdxOff, kVtxBytes - kVtxIdxOff);
    }

    // 5. Arm USE code base registers.
    use_regs.arm(env_);

    // 6. DPM parameter heap: once per boot, or before every scene where the host builds its free list.
    if ((!dpm_loaded_ || core().host_dpm_pt) && !dpm_load()) return false;

    // Track fragment temp count, RMW draws, ZLS/loadback counts, and RENDBOX size for telemetry.
    if (!cfg.clear_color_en) ++prof_load_col_;
    if (cfg.load_depth) ++prof_load_z_;
    if (cfg.store_depth) ++prof_store_z_;
    prof_rb_w_ = (cfg.scissor_en && cfg.sc_w > 0u) ? cfg.sc_w : cfg.width;
    prof_rb_h_ = (cfg.scissor_en && cfg.sc_h > 0u) ? cfg.sc_h : cfg.height;
    for (uint32_t i = 0; i < ndraws; ++i) {
        if (draws[i].frag_ntemps > prof_max_ntemps_) prof_max_ntemps_ = draws[i].frag_ntemps;
        if (draws[i].frag_ntemps <= 8u) ++prof_fast_draws_;
        else ++prof_slow_draws_;
        if (draws[i].blend_rmw) ++prof_rmw_draws_;
        if (draws[i].hw_tcl) {
            const uint32_t vi = draws[i].vtx_usse_size / 8u;
            if (vi > prof_max_vs_insns_) prof_max_vs_insns_ = vi;
            if (draws[i].vtx_ntemps > prof_max_vs_ntemps_) prof_max_vs_ntemps_ = draws[i].vtx_ntemps;
        }
    }

    // 7. Fire TA pass and handle DPM out-of-memory partial-render cycles if needed.
    threed_vistest_ = cfg.vistest;
    const uint64_t t_ta0 = env_.time_us();
    scene_env_.k = env_;
    scene_env_.dms_pix = (samples == kMsaa4x) ? core().dms_pix_msaa : core().dms_pix;
    uint32_t fire_flags = kFireFlagRasterDealloc;
    uint32_t rca = 0u;
    fire_ta(scene_env_, 0u, streams.ta, kTaStreamDwords,
            scene_cookie_, core().layout->scene, streams.oom, kOomStreamDwords,
            fire_flags, rca);

    uint32_t ooms = 0u;
    for (;;) {
        const int wr = wait_event_oom(env_, kEvTaFinished, kFireTimeoutUs);
        if (wr == 0) break;
        if (wr < 0) {
            check_and_clear_faults();
            last_3d_err_ = 10u;
            recover_3d();
            return false;
        }
        if (++ooms > kMaxOomRecoveries) {
            check_and_clear_faults();
            last_3d_err_ = 11u;
            recover_3d();
            return false;
        }
        if (!oom_cycle(streams, fire_flags)) {
            check_and_clear_faults();
            last_3d_err_ = 12u;
            recover_3d();
            return false;
        }
        ++threed_ooms_;
    }
    prof_ta_us_ += env_.time_us() - t_ta0;

    // 8. Wait for any in-flight 2D present blit reading target_buf_ before 3D overwrites it,
    //    then fire 3D raster pass asynchronously (caller completes via threed_wait_idle()).
    if (!twod_wait_idle()) {
        last_3d_err_ = 2u;
        return false;
    }
    threed_ras_t0_    = env_.time_us();
    threed_inval_cpu_ = cfg.inval_target_cpu;
    threed_rt_bytes_  = cfg.stride_px * cfg.height * 4u;
    threed_surface_off_ = cfg.target_va - core().layout->surface;
    threed_to_surface_  = threed_surface_off_ < target_surface_off();
    fire_raster(scene_env_, 0u, streams.raster, kRasterStreamDwords,
                scene_cookie_, core().layout->scene, streams.oom, kOomStreamDwords,
                fire_flags, rca);
    threed_pending_ = true;
    return true;
}

bool Device::threed_wait_idle() {
    if (!threed_pending_) return true;
    threed_pending_ = false;
    const bool vistest = threed_vistest_;
    threed_vistest_ = false;

    if (!wait_event(env_, kEvEndRender, kFireTimeoutUs)) {
        if (vistest) harvest_vistest();
        check_and_clear_faults();
        last_3d_err_ = 13u;
        recover_3d();
        return false;
    }
    if (vistest) harvest_vistest();
    (void)wait_event(env_, kEvDpm3dMemFree, kFireTimeoutUs);
    dpm_free_late_ = !render_done(env_);
    prof_ras_us_ += env_.time_us() - threed_ras_t0_;

    // Invalidate CPU cache on rendered surface(s) only when CPU readback will read target_buf_.
    if (threed_inval_cpu_) {
        inval_cache(target_buf_.ptr(), threed_rt_bytes_);
    }
    if (threed_to_surface_) inval_surface(threed_surface_off_, threed_rt_bytes_);

    check_and_clear_faults();
    ++threed_frames_;
    return true;
}

bool Device::threed_poll_idle(bool& out_ok) {
    if (!threed_pending_) {
        out_ok = true;
        return true;
    }
    const bool done = (env_.rd(kRegEventStatus) & kEvEndRender) != 0u;
    const bool timed_out = (env_.time_us() - threed_ras_t0_) >= kFireTimeoutUs;
    if (!done && !timed_out) return false;
    out_ok = threed_wait_idle();
    return true;
}

void Device::harvest_vistest() {
    if (!ready_) return;
    for (uint32_t i = 0; i < kIspVistestRegs; ++i) {
        vistest_accum_[i] += env_.rd(kRegIspVistestVisible0 + 4u * i);
    }
    env_.wrb(kRegIspVistestCtrl, kIspVistestClearAll);
}

bool Device::submit_3d(const FrameConfig& cfg, const FrameDrawDesc* draws, uint32_t ndraws) {
    if (!submit_3d_async(cfg, draws, ndraws)) return false;
    return threed_wait_idle();
}

void Device::recover_3d() {
    if (!ready_) return;
    cold_init(env_, mmu_.pd_phys());
    mmu_point(env_, mmu_.pd_phys());
    mmu_enable_requestors(env_);
    if (core().recovery_init) env_.use_ctrl = core().hw_init(env_, core_rev_);
    if (core().twod) env_.wrb(kRegBifTwodReqBase, core().layout->twod);
    copy_pending_ = false;
    dpm_free_late_ = false;
    dpm_loaded_ = false;
    scene_w_ = 0u;
    scene_h_ = 0u;
    scene_samples_ = 1u;
    twod_pending_ = false;
    threed_pending_ = false;
    threed_vistest_ = false;
}

bool Device::threed_self_test() {
    constexpr uint32_t kW = 32u, kH = 32u, kStride = 32u;
    constexpr uint32_t kClear = 0xFF123456u;
    if (!ensure_target_buf(kStride * kH * 4u)) return false;
    if (!ensure_depth_buf(kStride * kH * 4u)) return false;

    // Upload simple color passthrough fragment shader.
    CompiledFrag cf{};
    BlendDesc no_blend{};
    if (!build_frag_color(no_blend, 0u, false, cf)) return false;
    uint32_t frag_cursor = kUsseFragPoolOff;
    uint32_t frag_size = 0u;
    const uint32_t frag_off = frame_upload_frag(usse_buf_.u32(), frag_cursor, cf.code, cf.ninsns, frag_size);
    if (!frag_off) return false;

    // Emit one bright red triangle covering (4,4)-(28,4)-(4,28) in vtx_buf_.
    auto* v = reinterpret_cast<float*>(vtx_buf_.ptr() + kVtxDataOff);
    auto put_v = [&](uint32_t i, float x, float y) {
        float* o = v + i * 11u;
        o[0] = x;    o[1] = y;    o[2] = 0.5f; o[3] = 1.0f;
        o[4] = 1.0f; o[5] = 0.0f; o[6] = 0.0f; o[7] = 1.0f; // R=1, G=0, B=0, A=1 (SGX PBE packs RGBA -> BGRA8888)
        o[8] = 0.0f; o[9] = 0.0f; o[10] = 1.0f;
    };
    put_v(0u, 4.0f,  4.0f);
    put_v(1u, 28.0f, 4.0f);
    put_v(2u, 4.0f,  28.0f);

    auto* idx = reinterpret_cast<uint16_t*>(vtx_buf_.ptr() + kVtxIdxOff);
    idx[0] = 0u; idx[1] = 1u; idx[2] = 2u;

    FrameDrawDesc draw{};
    draw.vtx_byte_off   = kVtxDataOff;
    draw.vtx_floats     = 11u;
    draw.idx_byte_off   = kVtxIdxOff;
    draw.idx_count      = 3u;
    draw.prim_type      = 0u;
    draw.isp_ff.a       = 0x01D00000u; // depth off
    draw.frag_usse_off  = frag_off;
    draw.frag_usse_size = frag_size;
    draw.frag_ntemps    = cf.ntemps;

    FrameConfig cfg{};
    cfg.core             = &core();
    cfg.width            = kW;
    cfg.height           = kH;
    cfg.usse_dirty_bytes = frag_cursor - kUsseFragPoolOff;
    cfg.stride_px      = kStride;
    cfg.target_fmt     = kFmt8888;
    cfg.target_va      = core().layout->target;
    cfg.depth_va       = core().layout->depth;
    cfg.dummy_tex_va   = core().layout->tex;
    cfg.clear_color_en = true;
    cfg.clear_color    = kClear;
    cfg.clear_depth_en   = true;
    cfg.clear_depth      = 1.0f;
    cfg.vtx_dirty_bytes  = 3u * 11u * sizeof(float);
    cfg.idx_dirty_bytes  = 3u * sizeof(uint16_t);
    cfg.usse_dirty_bytes = 64u;
    cfg.inval_target_cpu = true;

    const uint32_t faults_before = fault_count_;
    if (!submit_3d(cfg, &draw, 1u)) return false;
    if (fault_count_ != faults_before) return false;

    const auto* px = target_buf_.u32();
    const uint32_t outside = abi::le32_to_cpu(px[30u * kStride + 30u]);
    const uint32_t inside  = abi::le32_to_cpu(px[8u * kStride + 8u]);
    self_test_outside_ = outside;
    self_test_inside_  = inside;
    return (outside == kClear) && (inside != kClear);
}

bool Device::map_surface_page(uint32_t surface_off, uint32_t phys_addr, bool cached) {
    if (!mmu_.valid()) return false;
    const uint32_t aligned = surface_off & ~0xFFFu;
    if (aligned >= target_surface_off()) return false;
    if (!mmu_.map_page(core().layout->surface + aligned, phys_addr, cached)) return false;
    if (aligned + kMmuPageBytes > surface_mapped_bytes_) {
        surface_mapped_bytes_ = aligned + kMmuPageBytes;
    }
    return true;
}

bool Device::map_surface_range(uint32_t surface_off, uint32_t phys_base, uint32_t bytes, bool cached) {
    if (!mmu_.valid()) return false;
    const uint32_t aligned = surface_off & ~0xFFFu;
    const uint32_t end = aligned + ((bytes + 0xFFFu) & ~0xFFFu);
    if (end > target_surface_off()) return false;
    if (!mmu_.map_range(core().layout->surface + aligned, phys_base, bytes, cached)) return false;
    if (end > surface_mapped_bytes_) surface_mapped_bytes_ = end;
    return true;
}

void Device::commit_mmu() {
    if (!ready_ || !mmu_.valid()) return;
    mmu_point(env_, mmu_.pd_phys());
}

void Device::check_and_clear_faults() {
    const uint32_t stat = env_.rd(kRegBifIntStat);
    if (stat == 0u) return;
    last_fault_stat_ = stat;
    last_fault_addr_ = env_.rd(kRegBifFault) & ~0xFFFu;
    ++fault_count_;
    bif_clear_fault(env_);
}

bool Device::twod_is_idle() const {
    return (env_.rd(kReg2dBlitStatus) & k2dStatusBusy) == 0u &&
           (env_.rd(kReg2dSocif) & k2dSocifFreeMask) == k2dSocifEmpty;
}

uint32_t Device::twod_read_fence() const {
    const auto* p = reinterpret_cast<const volatile uint32_t*>(fence_va_ + kTwodFencePixelOff);
    if (ops_.cache_invalidate) {
        ops_.cache_invalidate(ops_.ctx, const_cast<const uint32_t*>(reinterpret_cast<const uint32_t*>(fence_va_ + kTwodFencePixelOff)), sizeof(uint32_t));
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return abi::le32_to_cpu(*p);
}

bool Device::twod_push(const uint32_t* words, uint32_t count) {
    const uint64_t start = env_.time_us();
    uint32_t spins = 0u;
    while (count > 0u) {
        const uint32_t chunk = (count < k2dFifoChunk) ? count : k2dFifoChunk;
        while ((env_.rd(kReg2dSocif) & k2dSocifFreeMask) < chunk) {
            if (env_.now_us) {
                if ((env_.time_us() - start) >= kTwodTimeoutUs) return false;
            } else if (++spins > 200000u) {
                return false;
            }
            env_.sleep_us(20u);
        }
        for (uint32_t i = 0; i < chunk; ++i) {
            env_.wr(kReg2dSlavePort + i * 4u, words[i]);
        }
        (void)env_.rd(kReg2dSlavePort + (chunk - 1u) * 4u);
        words += chunk;
        count -= chunk;
    }
    return true;
}

bool Device::twod_submit_with_fence(const uint32_t* words, uint32_t count) {
    if (!ready_ || !fence_va_) return false;
    if ((env_.rd(kRegBifCtrl) & kBifMmuErMask) != 0u) {
        mmu_enable_requestors(env_);
    }
    if (env_.rd(kRegBifTwodReqBase) != core().layout->twod) {
        env_.wrb(kRegBifTwodReqBase, core().layout->twod);
    }

    uint32_t seq = ++twod_seq_;
    if (seq == 0u) seq = ++twod_seq_;

    uint32_t trailer[8];
    twod_build_trailer(trailer, kTwodFencePixelOff, seq);

    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    env_.wr(kRegEventHostClear, kEvTwodComplete);

    if (count > 0u && !twod_push(words, count)) {
        check_and_clear_faults();
        return false;
    }
    if (!twod_push(trailer, 8u)) {
        check_and_clear_faults();
        return false;
    }
    twod_pending_ = true;
    ++twod_jobs_;
    return true;
}

bool Device::twod_wait_idle() {
    if (!ready_ || !twod_pending_) return true;

    const uint64_t start = env_.time_us();
    uint32_t spins = 0u;
    uint32_t idle_seen = 0u;
    for (;;) {
        if (twod_read_fence() == twod_seq_) {
            env_.wr(kRegEventHostClear, kEvTwodComplete);
            twod_pending_ = false;
            check_and_clear_faults();
            return true;
        }
        if ((env_.rd(kRegEventStatus) & kEvTwodComplete) != 0u) {
            env_.wr(kRegEventHostClear, kEvTwodComplete);
            if (twod_read_fence() == twod_seq_) {
                twod_pending_ = false;
                check_and_clear_faults();
                return true;
            }
        }
        if (twod_is_idle()) {
            if (++idle_seen >= 64u) {
                twod_pending_ = false;
                check_and_clear_faults();
                return twod_read_fence() == twod_seq_;
            }
        } else {
            idle_seen = 0u;
        }
        if (env_.now_us) {
            if ((spins >= kEventSpinMax || (spins & 0xFFu) == 0u) &&
                (env_.time_us() - start) >= kTwodTimeoutUs) {
                twod_pending_ = false;
                check_and_clear_faults();
                return false;
            }
        } else if (spins > 400000u) {
            twod_pending_ = false;
            check_and_clear_faults();
            return false;
        }
        ++spins;
        if (spins >= kEventSpinMax) env_.sleep_us(50u);
    }
}

bool Device::twod_self_test() {
    if (!twod_submit_with_fence(nullptr, 0u)) return false;
    if (!twod_wait_idle()) return false;
    return fault_count_ == 0u;
}

bool Device::twod_fill(uint32_t dst_off, uint32_t stride_bytes,
                       uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                       uint32_t bpp_bytes, uint32_t pixel) {
    if (!twod_ready_ || w == 0u || h == 0u) return false;
    const uint32_t fmt = twod_format_for_bpp(bpp_bytes);
    if (fmt == 0u) return false;
    if (stride_bytes == 0u || (stride_bytes & 3u) != 0u || stride_bytes > k2dSurfStrideMask) return false;
    if (x + w > k2dCoordMax + 1u || y + h > k2dCoordMax + 1u) return false;
    if ((dst_off & 3u) != 0u || dst_off >= k2dReach - kTwodSurfaceBias) return false;

    const uint32_t req_off = kTwodSurfaceBias + dst_off;
    uint32_t cmd[6];
    cmd[0] = twod_surf_word(k2dDstSurfBh, fmt, stride_bytes);
    cmd[1] = req_off & k2dAddrMask;
    cmd[2] = k2dBlitBh | k2dRotNone | k2dCopyOrderTl2Br | k2dUseFill | twod_rop3(k2dRopPatCopy);
    cmd[3] = pixel;
    cmd[4] = twod_xy(x, y);
    cmd[5] = twod_xy(w, h);

    if (!twod_submit_with_fence(cmd, 6u)) return false;
    return twod_wait_idle();
}

bool Device::twod_copy(uint32_t dst_off, uint32_t dst_stride,
                       uint32_t src_off, uint32_t src_stride,
                       uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                       uint32_t w, uint32_t h, uint32_t bpp_bytes, bool wait) {
    if (!twod_ready_ || w == 0u || h == 0u) return false;
    const uint32_t fmt = twod_format_for_bpp(bpp_bytes);
    if (fmt == 0u) return false;
    if (dst_stride == 0u || (dst_stride & 3u) != 0u || dst_stride > k2dSurfStrideMask) return false;
    if (src_stride == 0u || (src_stride & 3u) != 0u || src_stride > k2dSurfStrideMask) return false;
    if (dx + w > k2dCoordMax + 1u || dy + h > k2dCoordMax + 1u) return false;
    if (sx + w > k2dCoordMax + 1u || sy + h > k2dCoordMax + 1u) return false;
    if ((dst_off & 3u) != 0u || dst_off >= k2dReach - kTwodSurfaceBias) return false;
    if ((src_off & 3u) != 0u || src_off >= k2dReach - kTwodSurfaceBias) return false;

    bool xback = false;
    bool yback = false;
    if (dst_off == src_off) {
        if (dy > sy) {
            yback = true;
        } else if (dy == sy && dx > sx) {
            xback = true;
        }
    }
    const uint32_t order = xback ? (yback ? k2dCopyOrderBr2Tl : k2dCopyOrderTr2Bl)
                                 : (yback ? k2dCopyOrderBl2Tr : k2dCopyOrderTl2Br);
    const uint32_t dst_x = xback ? (dx + w - 1u) : dx;
    const uint32_t dst_y = yback ? (dy + h - 1u) : dy;
    const uint32_t src_x = xback ? (sx + w - 1u) : sx;
    const uint32_t src_y = yback ? (sy + h - 1u) : sy;

    uint32_t cmd[9];
    cmd[0] = twod_surf_word(k2dDstSurfBh, fmt, dst_stride);
    cmd[1] = (kTwodSurfaceBias + dst_off) & k2dAddrMask;
    cmd[2] = twod_surf_word(k2dSrcSurfBh, fmt, src_stride);
    cmd[3] = (kTwodSurfaceBias + src_off) & k2dAddrMask;
    cmd[4] = k2dSrcOffBh | twod_xy(src_x, src_y);
    cmd[5] = k2dBlitBh | k2dRotNone | order | k2dUseFill | twod_rop3(k2dRopSrcCopy);
    cmd[6] = 0u;
    cmd[7] = twod_xy(dst_x, dst_y);
    cmd[8] = twod_xy(w, h);

    if (!twod_submit_with_fence(cmd, 9u)) return false;
    return wait ? twod_wait_idle() : true;
}

void Device::inval_surface(uint32_t off, uint32_t bytes) const {
    if (!ops_.stale_reads || !surface_cpu_ || !bytes) return;
    inval_cache(static_cast<const uint8_t*>(surface_cpu_) + off, bytes);
}

bool Device::copy_surface(uint32_t dst_off, uint32_t dst_stride, uint32_t src_off, uint32_t src_stride,
                          const CopyConfig& rect, bool wait) {
    if (core().twod) {
        return twod_copy(dst_off, dst_stride, src_off, src_stride, rect.dx, rect.dy, rect.sx, rect.sy, rect.w, rect.h, 4u, wait);
    }
    if (!copy_ready() || (dst_stride & 3u) || (src_stride & 3u) || dst_off >= target_surface_off()) return false;
    CopyConfig cfg = rect;
    cfg.core = &core();
    cfg.dst_va = core().layout->surface + dst_off, cfg.dst_stride_px = dst_stride / 4u;
    cfg.src_va = core().layout->surface + src_off, cfg.src_stride_px = src_stride / 4u;
    // Whole tiles are sampled and written before the clip, so both surfaces have to reach that far
    const uint32_t x0 = cfg.dx & ~15u, y0 = cfg.dy & ~15u;
    const uint32_t x1 = (cfg.dx + cfg.w + 15u) & ~15u, y1 = (cfg.dy + cfg.h + 15u) & ~15u;
    if (cfg.sx < cfg.dx - x0 || cfg.sy < cfg.dy - y0) return false;
    const uint32_t src_x1 = cfg.sx + (x1 - cfg.dx), src_y1 = cfg.sy + (y1 - cfg.dy);
    if (x1 > cfg.dst_stride_px || src_x1 > cfg.src_stride_px) return false;
    const uint64_t src_end = uint64_t{src_off} + uint64_t{src_y1} * src_stride;
    const bool from_target = src_off >= target_surface_off();
    if (src_end > (from_target ? uint64_t{target_surface_off()} + target_buf_.bytes() : surface_mapped_bytes_)) return false;
    if (uint64_t{dst_off} + uint64_t{y1} * dst_stride > surface_mapped_bytes_) return false;
    cfg.src_h = src_y1;
    return transfer_copy(cfg, dst_off) && (!wait || transfer_retire());
}

bool Device::transfer_copy(const CopyConfig& cfg, uint32_t dst_off) {
    if (!threed_wait_idle() || !transfer_retire()) return false;
    UseRegs use{};
    if (!frame_build_copy(cfg, heap_buf_.u32(), rastgeom_buf_.u32(), use, copy_stream_)) return false;
    clean_buf(heap_buf_, kHeapCopyOff, kHeapCopyBytes);
    clean_buf(heap_buf_, kHeapSecKickOff, (kSecKickData + 2u) * 4u);
    clean_buf(rastgeom_buf_, kRastgeomCopyOff, kRastgeomRecBytes);
    use.arm(env_);
    // The end-of-tile emit is the frame's own program, back at one sample
    usse_buf_.u32()[2] &= ~(3u << 22);
    clean_buf(usse_buf_, 0u, 16u);

    for (uint32_t i = 0; i < kRasterStreamDwords / 2u; ++i) copy_saved_[i] = env_.rd(copy_stream_[2u * i]);
    bif_clear_fault(env_);
    env_.wr(kRegEventHostClear, kEvEndRender);
    env_.wr(kRegDpmContext, 0u); // no pages to free
    apply_stream(env_, copy_stream_, kRasterStreamDwords);
    kick_render(env_);
    copy_pending_ = true;
    copy_off_ = dst_off + cfg.dy * cfg.dst_stride_px * 4u;
    copy_bytes_ = cfg.h * cfg.dst_stride_px * 4u;
    threed_ras_t0_ = env_.time_us();
    return true;
}

bool Device::transfer_retire() {
    if (!copy_pending_) return true;
    copy_pending_ = false;
    if (!wait_event(env_, kEvEndRender, kFireTimeoutUs)) {
        check_and_clear_faults();
        last_3d_err_ = 14u;
        recover_3d();
        return false;
    }
    (void)render_done(env_);
    env_.wr(kRegEventHostClear, kEvDpm3dMemFree);
    for (uint32_t i = kRasterStreamDwords / 2u; i-- > 0u;) env_.wr(copy_stream_[2u * i], copy_saved_[i]);
    inval_surface(copy_off_, copy_bytes_);
    check_and_clear_faults();
    return true;
}

bool Device::copy_wait_idle() {
    return core().twod ? twod_wait_idle() : transfer_retire();
}

} // namespace pvr::sgx
