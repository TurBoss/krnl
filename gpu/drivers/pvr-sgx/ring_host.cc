// pvr-sgx: host services over the kernel ring
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-sgx/ring_host.h"
#include "common/ring_client.h"

namespace pvr::sgx {

namespace {

constexpr uint64_t kDmaLimit = uint64_t{1} << 32; // page table entries hold 32-bit physical addresses

abi::IoRing& ring_of(void* ctx) { return *static_cast<abi::IoRing*>(ctx); }

uint64_t now_us(void* ctx) { return usr::clock_us(ring_of(ctx)); }

void delay_us(void* ctx, uint32_t us) {
    abi::IoRing& ring = ring_of(ctx);
    if (us >= 1000u) return usr::sleep_ms(ring, (us + 999u) / 1000u);
    const uint64_t start = usr::clock_us(ring);
    while (usr::clock_us(ring) - start <= us) {}
}

template <uint32_t kFlags>
bool alloc_page(void* ctx, uint32_t& out_pa, uintptr_t& out_va) {
    uint64_t pa = 0, va = 0;
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, kMmuPageBytes, kFlags, 141);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    sqe.aux[1] = reinterpret_cast<uintptr_t>(&va);
    sqe.aux[2] = kDmaLimit;
    if (usr::ring_call(ring_of(ctx), sqe) != 0 || !pa || !va || pa + kMmuPageBytes > kDmaLimit) return false;
    out_pa = static_cast<uint32_t>(pa);
    out_va = static_cast<uintptr_t>(va);
    return true;
}

void free_page(void* ctx, uintptr_t va) {
    if (va) (void)usr::ring_call(ring_of(ctx), usr::make_sqe(abi::OpCode::kUnmap, 0, va, kMmuPageBytes, 0, 142));
}

// Writes back and invalidates the lines, also those of the other cores
void kernel_cache_flush(void* ctx, const void* addr, size_t bytes) {
    if (!addr || !bytes) return;
    (void)usr::ring_call(ring_of(ctx), usr::make_sqe(abi::OpCode::kAdvise, 0, reinterpret_cast<uintptr_t>(addr),
                                                     static_cast<uint32_t>(bytes), abi::kAdvCacheFlush, 145));
}

void free_buf(void* ctx, uint32_t handle, uintptr_t, uint32_t) {
    if (handle) usr::shm_unmap(ring_of(ctx), handle);
}

} // namespace

bool ring_dma_alloc_buf(void* ctx, uint32_t pages, uint32_t* out_pas, uintptr_t& out_va, uint32_t& out_handle, bool want_wc) {
    abi::IoRing& ring = ring_of(ctx);
    const uint64_t bytes = uint64_t{pages} * kMmuPageBytes;
    if (!pages || !out_pas || bytes > 0xFFFFFFFFull) return false;

    abi::Sqe create = usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, static_cast<uint32_t>(bytes), abi::kShmDmaPages, 143);
    create.aux[2] = kDmaLimit;
    const int32_t id = usr::ring_call(ring, create);
    if (id <= 0) return false;

    const uint32_t handle = static_cast<uint32_t>(id);
    const uintptr_t va = usr::shm_map(ring, handle, static_cast<uint32_t>(bytes), want_wc ? abi::kMapWc : 0u);
    bool ok = va != 0;
    uint64_t pas[abi::kDmaAllocMaxPages]{};
    for (uint32_t done = 0; ok && done < pages;) {
        const uint32_t batch = pages - done < abi::kDmaAllocMaxPages ? pages - done : abi::kDmaAllocMaxPages;
        abi::Sqe pin = usr::make_sqe(abi::OpCode::kDmaAlloc, handle, 0, batch * kMmuPageBytes, abi::kDmaShmPages, 144);
        pin.offset = uint64_t{done} * kMmuPageBytes;
        pin.aux[0] = reinterpret_cast<uintptr_t>(pas);
        pin.aux[2] = kDmaLimit;
        ok = usr::ring_call(ring, pin) == 0;
        for (uint32_t i = 0; ok && i < batch; ++i) {
            ok = pas[i] && pas[i] + kMmuPageBytes <= kDmaLimit;
            out_pas[done + i] = static_cast<uint32_t>(pas[i]);
        }
        done += batch;
    }
    if (!ok) {
        usr::shm_unmap(ring, handle);
        return false;
    }
    out_va = va;
    out_handle = handle;
    return true;
}

void cpu_cache_flush(void*, const void* addr, size_t bytes) {
    if (!addr || !bytes) return;
#if defined(__i386__) || defined(__x86_64__)
    const uintptr_t end = reinterpret_cast<uintptr_t>(addr) + bytes;
    for (uintptr_t p = reinterpret_cast<uintptr_t>(addr) & ~uintptr_t{63}; p < end; p += 64u) {
        asm volatile("clflush (%0)" :: "r"(p) : "memory");
    }
    asm volatile("mfence" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

void ring_host_ops(PlatformOps& ops, abi::IoRing& ring, bool snooped) {
    ops.ctx              = &ring;
    ops.now_us           = now_us;
    ops.delay_us         = delay_us;
    ops.dma_alloc_page   = snooped ? alloc_page<0> : alloc_page<abi::kDmaWc>;
    ops.dma_free_page    = free_page;
    ops.dma_alloc_buf    = ring_dma_alloc_buf;
    ops.dma_free_buf     = free_buf;
    ops.cache_clean      = snooped ? cpu_cache_flush : kernel_cache_flush;
    ops.cache_invalidate = ops.cache_clean;
    ops.page_wc          = !snooped;
    ops.stale_reads      = !snooped;
}

void append_status(gpu::Vec<char>& out, const Device& dev, const Pipe& pipe) {
    if (!dev.ready()) return;
    (void)out.fmt(" sgx=%s rev=0x%08x twod=%u threed=%u jobs=%u frames=%u oom=%u", dev.core_name(), dev.core_rev(),
                  dev.twod_ready() ? 1u : 0u, dev.threed_ready() ? 1u : 0u, dev.twod_jobs(), dev.threed_frames(), dev.threed_ooms());
    if (dev.last_3d_err()) (void)out.fmt(" err3d=%u", dev.last_3d_err());
    (void)out.fmt(" faults=%u", dev.fault_count());
    if (pipe.decline_mask()) (void)out.fmt(" dec=0x%08x/0x%08x", pipe.decline_mask(), pipe.decline_detail());
    if (!pipe.prof_frames()) return;
    (void)out.fmt(" prof=%u(%u)/%u/%u/%u/%u", pipe.prof_geom_avg_us(), pipe.prof_vs_avg_us(), pipe.prof_tex_avg_us(),
                  pipe.prof_submit_avg_us(), pipe.prof_present_avg_us(), pipe.prof_zup_avg_us());
    (void)out.fmt(" sgx=%u/%u/%u wait3d=%u/0x%08x fs=%u/%u/%u", dev.prof_ta_avg_us(), dev.prof_ras_avg_us(), dev.prof_max_ntemps(),
                  pipe.prof_wait3d_avg_us(), pipe.prof_wait3d_who(), dev.prof_fast_draws(), dev.prof_slow_draws(), dev.prof_rmw_draws());
    (void)out.fmt(" zls=%u/%u/%u rb=%ux%u tcl=%u/%u", dev.prof_load_col(), dev.prof_load_z(), dev.prof_store_z(), dev.prof_rb_w(),
                  dev.prof_rb_h(), pipe.prof_tcl_hw(), pipe.prof_tcl_sw());
    if (dev.prof_max_vs_insns()) {
        (void)out.fmt(" vs=%u/%u mvp=%u/%u", dev.prof_max_vs_insns(), dev.prof_max_vs_ntemps(), pipe.prof_mvp_hits(), pipe.prof_mvp_misses());
    }
    if (pipe.prof_tcl_bail()) (void)out.fmt(" tb=0x%08x", pipe.prof_tcl_bail());
    (void)out.fmt(" fvs=%u/%u", pipe.prof_fvs_hits(), pipe.prof_fvs_misses());
    if (pipe.prof_slow_bail()) (void)out.fmt(" bail=0x%08x", pipe.prof_slow_bail());
}

} // namespace pvr::sgx
