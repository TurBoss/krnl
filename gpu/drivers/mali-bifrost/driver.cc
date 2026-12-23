// ARM Mali-G31 MP2 (Bifrost JM v7) 3D GPU driver for Rockchip RK3326 / R36S
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bifrost_regs.h"
#include "drivers/mali-common/mmu.h"
#include "drivers/mali-common/power.h"
#include "abi/drm.h"
#include "abi/endian.h"
#include "abi/platform.h"
#include "common/klog.h"
#include "drivers/common/raster.h"
#include "drivers/fb_drv.h"

namespace fb::bifrost {
namespace {

inline void dma_barrier() {
#if defined(__aarch64__)
    asm volatile("dsb osh" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

// Leaf attributes of the GPU mappings (AS0): normal memory in MEMATTR slot 0, inner shareable, read-write.
constexpr uint64_t kPteRw = kPteAccess | kPteShInner | kPteUnpriv | pte_attr_index(0);

// DMA workspace layout (single contiguous 256 KiB DMA allocation):
//   0x00000..0x06FFF: first page table pages, further ones are DMA pages of their own
//   0x07000..0x07FFF: job descriptors and scratch (WriteValueJob, FragmentJob, MFBD, RTD)
//   0x08000..0x3FFFF: free for the tiler heap and staging
constexpr uint32_t kDmaPoolBytes   = 256u * 1024u;
constexpr uint32_t kOffJobs        = 0x7000u;
constexpr uint32_t kOffScratch     = 0x7F00u;

bool dma_alloc_pool(abi::IoRing& ring, uint32_t bytes, uint64_t& pa, uint8_t*& va) {
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes, 0, 151);
    uint64_t v = 0;
    pa = 0;
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    sqe.aux[1] = reinterpret_cast<uintptr_t>(&v);
    if (usr::ring_call(ring, sqe) != 0 || !pa || !v) return false;
    va = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(v));
    return true;
}

struct MaliBifrost {
    abi::IoRing* ring = nullptr;
    Mmio mmio{};
    uint8_t* dma_va = nullptr;
    uint64_t dma_pa = 0;
    uint32_t gpu_id = 0;
    uint32_t shader_mask = 0;
    uint32_t shader_cores = 0;
    uint32_t l2_bytes = 0;
    uint64_t jobs_submitted = 0;
    uint64_t clears_done = 0;
    uint32_t fb_mapped_pages = 0;
    uint64_t fb_pa = 0;
    uint32_t table_next = 0;
    bool ready = false;

    uint32_t rd32(uint32_t off) const { return mmio.rd(off); }
    void wr32(uint32_t off, uint32_t val) const { mmio.wr(off, val); }

    void yield_brief() const {
        if (ring) (void)usr::ring_call(*ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 150));
    }

    bool soft_reset() const {
        wr32(kGpuIrqClear, 0xFFFFFFFFu);
        wr32(kGpuIrqMask, 0u);
        wr32(kJobIrqClear, 0xFFFFFFFFu);
        wr32(kJobIrqMask, 0u);
        wr32(kMmuIrqClear, 0xFFFFFFFFu);
        wr32(kMmuIrqMask, 0u);

        wr32(kGpuCommand, kGpuCmdSoftReset);
        return wait_gpu_irq(mmio, kGpuIrqResetCompleted, 20000u, [this] { yield_brief(); });
    }

    bool power_on_cores() {
        const auto yield = [this] { yield_brief(); };
        if (!power_on(mmio, kL2Domain, 20000u, yield)) return false;
        if (!power_on(mmio, kTilerDomain, 20000u, yield)) return false;
        if (!power_on(mmio, kShaderDomain, 20000u, yield)) return false;
        wr32(kGpuIrqClear, kGpuIrqPowerChanged);
        shader_mask = rd32(kShaderPresentLo);
        shader_cores = 0;
        for (uint32_t m = shader_mask; m; m >>= 1) shader_cores += (m & 1u);
        const uint32_t l2_feat = rd32(kL2Features);
        const uint32_t log2_size = (l2_feat >> 16) & 0xFFu;
        l2_bytes = (log2_size >= 10u && log2_size <= 24u) ? (1u << log2_size) : 0u;
        return shader_mask != 0;
    }

    // Table pages come from the start of the pool, then from DMA pages of their own.
    static bool table_page(void* ctx, TablePage& out) {
        auto& g = *static_cast<MaliBifrost*>(ctx);
        uint8_t* va = nullptr;
        uint64_t pa = 0;
        if (g.table_next + 4096u <= kOffJobs) {
            va = g.dma_va + g.table_next, pa = g.dma_pa + g.table_next;
            g.table_next += 4096u;
        } else if (!dma_alloc_pool(*g.ring, 4096u, pa, va)) {
            return false;
        }
        for (uint32_t i = 0; i < 4096u; ++i) va[i] = 0;
        out = {reinterpret_cast<uint64_t*>(va), pa};
        return true;
    }

    // Map the DMA pool and the display at GPU VA = PA in AS0.
    bool init_mmu_as0(PageTable& pt, uint64_t display_fb_pa, size_t display_fb_bytes) {
        if (!dma_va || !dma_pa) return false;
        for (uint32_t i = 0; i < kOffJobs; ++i) dma_va[i] = 0;
        table_next = 0;
        if (!pt.init(table_page, nullptr, this)) return false;
        if (!pt.map(dma_pa, dma_pa, kDmaPoolBytes, kPteRw)) return false;
        if (display_fb_pa && display_fb_bytes) {
            const uint32_t fb_pages = static_cast<uint32_t>((display_fb_bytes + 4095u) / 4096u);
            fb_pa = display_fb_pa;
            fb_mapped_pages = fb_pages;
            const uint64_t base = display_fb_pa & ~0xFFFULL;
            if (!pt.map(base, base, uint64_t(fb_pages) * 4096u, kPteRw)) return false;
        }

        dma_barrier();

        // Normal Write-Back/Write-Allocate (0xFF) in slot 0, Non-Cacheable (0x44) in slot 1.
        as_setup(mmio, 0, pt.root_bus(), 0x000044FFu, kTranscfgAarch64_4k | kAsTranscfgPtAccessReadWrite);
        as_command(mmio, 0, kAsCmdUpdate, 10000u);
        as_command(mmio, 0, kAsCmdFlushMem, 10000u);
        return rd32(kAsBase + kAsFaultStatus) == 0u;
    }

    bool submit_job_sync(uint32_t slot, uint64_t job_va) {
        if (slot > 2u || !job_va) return false;
        const uint32_t js = kJsBase + slot * kJsStride;
        const uint32_t done_bit = 1u << slot;
        const uint32_t fail_bit = 1u << (slot + 16u);

        wr32(kJobIrqClear, done_bit | fail_bit);
        dma_barrier();

        wr32(js + kJsHeadNextLo, static_cast<uint32_t>(job_va & 0xFFFFFFFFULL));
        wr32(js + kJsHeadNextHi, static_cast<uint32_t>(job_va >> 32));
        wr32(js + kJsAffinityNextLo, shader_mask ? shader_mask : 1u);
        wr32(js + kJsAffinityNextHi, 0u);
        wr32(js + kJsConfigNext, kJsCfgStartFlushCleanInv | kJsCfgEndFlushCleanInv | kJsCfgThreadPri(8u));
        wr32(js + kJsCommandNext, kJsCmdStart);

        for (uint32_t i = 0; i < 40000u; ++i) {
            const uint32_t irq = rd32(kJobIrqRawstat);
            if ((irq & fail_bit) != 0) {
                wr32(kJobIrqClear, fail_bit);
                return false;
            }
            if ((irq & done_bit) != 0) {
                wr32(kJobIrqClear, done_bit);
                ++jobs_submitted;
                return true;
            }
            if ((i & 255u) == 255u) yield_brief();
        }
        return false;
    }

    // Verify live Bifrost JM + MMU execution using a WRITE_VALUE(ZERO) job on JS1.
    bool verify_jm() {
        auto* scratch = reinterpret_cast<volatile uint64_t*>(dma_va + kOffScratch);
        *scratch = 0xDEADBEEFCAFEBABEULL;

        auto* job = reinterpret_cast<WriteValueJob*>(dma_va + kOffJobs);
        *job = WriteValueJob{};
        job->flags = static_cast<uint16_t>(1u | (static_cast<uint16_t>(kJobTypeWriteValue) << 1));
        job->index = 1u;
        job->address = dma_pa + kOffScratch;
        job->value_type = 3u; // WRITE_VALUE_TYPE_ZERO

        if (!submit_job_sync(1u, dma_pa + kOffJobs)) return false;
        dma_barrier();
        return *scratch == 0ULL;
    }

    void flush_caches() const {
        wr32(kGpuIrqClear, kGpuIrqCleanCachesDone);
        wr32(kGpuCommand, kGpuCmdCleanInvCaches);
        (void)wait_gpu_irq(mmio, kGpuIrqCleanCachesDone, 10000u, [] {});
    }
};

MaliBifrost g_gpu{};
PageTable g_tables;

void append_str(gpu::Vec<char>& out, const char* s) {
    while (s && *s) (void)out.push(*s++);
}

void append_u64(gpu::Vec<char>& out, uint64_t v) {
    char buf[24];
    unsigned n = 0;
    do {
        buf[n++] = static_cast<char>('0' + (v % 10u));
        v /= 10u;
    } while (v && n < sizeof(buf));
    while (n) (void)out.push(buf[--n]);
}

void append_hex32(gpu::Vec<char>& out, uint32_t v) {
    static constexpr char kHex[] = "0123456789abcdef";
    for (int shift = 28; shift >= 0; shift -= 4) {
        (void)out.push(kHex[(v >> shift) & 0xFu]);
    }
}

void bifrost_wait_idle(FbDev*) {
    if (!g_gpu.ready || !g_gpu.mmio.base) return;
    g_gpu.flush_caches();
}

void bifrost_status(FbDev*, gpu::Vec<char>& out) {
    append_str(out, " gpu=mali-g31 id=0x");
    append_hex32(out, g_gpu.gpu_id);
    append_str(out, " cores=");
    append_u64(out, g_gpu.shader_cores);
    append_str(out, " l2_kb=");
    append_u64(out, g_gpu.l2_bytes / 1024u);
    append_str(out, " jobs=");
    append_u64(out, g_gpu.jobs_submitted);
}

// Hardware-accelerated MFBD tile clear on JS0 for linear 32-bit targets mapped in AS0.
FbDev::RasterResult bifrost_raster_clear(FbDev*, const gpu::pipe::State& st, const gpu::pipe::Clear& cl) {
    if (!g_gpu.ready || !g_gpu.fb_pa) return FbDev::RasterResult::kDeclined;
    if ((cl.mask & abi::kPipeClearColor) == 0 || (cl.mask & ~abi::kPipeClearColor) != 0) {
        return FbDev::RasterResult::kDeclined;
    }
    if (st.ncolor != 1u || !raster32::valid_surface(st.color[0])) {
        return FbDev::RasterResult::kDeclined;
    }
    const auto& rt = st.color[0];
    if (rt.fmt != abi::PipeFmt::kB8G8R8A8Unorm && rt.fmt != abi::PipeFmt::kR8G8B8A8Unorm) {
        return FbDev::RasterResult::kDeclined;
    }
    // Only accelerate full-framebuffer clears on the mapped scanout target; decline others cleanly.
    if (rt.width > 1024u || rt.height > 1024u) return FbDev::RasterResult::kDeclined;
    const uint32_t tile_w = (rt.width + 15u) / 16u;
    const uint32_t tile_h = (rt.height + 15u) / 16u;
    if (!tile_w || !tile_h) return FbDev::RasterResult::kDeclined;

    auto* mfbd = reinterpret_cast<MfbdDescriptor*>(g_gpu.dma_va + kOffJobs + 0x100u);
    auto* rtd = reinterpret_cast<RenderTargetDescriptor*>(g_gpu.dma_va + kOffJobs + 0x140u);
    auto* fjob = reinterpret_cast<FragmentJob*>(g_gpu.dma_va + kOffJobs);
    *mfbd = MfbdDescriptor{};
    *rtd = RenderTargetDescriptor{};
    *fjob = FragmentJob{};

    // Pack RGBA8 clear color for Bifrost RTD.
    auto to_u8 = [](float f) -> uint32_t {
        if (f <= 0.0f) return 0u;
        if (f >= 1.0f) return 255u;
        return static_cast<uint32_t>(f * 255.0f + 0.5f);
    };
    const uint32_t r = to_u8(cl.color[0]);
    const uint32_t g = to_u8(cl.color[1]);
    const uint32_t b = to_u8(cl.color[2]);
    const uint32_t a = to_u8(cl.color[3]);
    const bool bgra = (rt.fmt == abi::PipeFmt::kB8G8R8A8Unorm);
    const uint32_t clear_rgba = bgra ? ((a << 24) | (r << 16) | (g << 8) | b)
                                     : ((a << 24) | (b << 16) | (g << 8) | r);

    // Populate MFBD (16x16 tiles, 1 color render target, writeback enabled).
    mfbd->words[2] = ((rt.width - 1u) & 0xFFFFu) | (((rt.height - 1u) & 0xFFFFu) << 16);
    mfbd->words[5] = 1u << 8; // 1 render target

    // Populate RTD (linear BGRA8/RGBA8 writeback to display scanout PA, clear enabled).
    rtd->words[0] = (1u << 24) | (1u << 26); // write_enable | clean_pixel_write_enable
    rtd->words[2] = static_cast<uint32_t>(g_gpu.fb_pa & 0xFFFFFFFFULL);
    rtd->words[3] = static_cast<uint32_t>(g_gpu.fb_pa >> 32);
    rtd->words[4] = rt.pitch;
    rtd->words[8] = clear_rgba;

    fjob->flags = static_cast<uint16_t>(1u | (static_cast<uint16_t>(kJobTypeFragment) << 1));
    fjob->index = 1u;
    fjob->bound_min = 0u;
    fjob->bound_max = ((tile_w - 1u) & 0xFFFu) | (((tile_h - 1u) & 0xFFFu) << 16);
    fjob->fbd_pointer = (g_gpu.dma_pa + kOffJobs + 0x100u) | 1ULL; // bit 0 = MFBD tag

    if (!g_gpu.submit_job_sync(0u, g_gpu.dma_pa + kOffJobs)) {
        return FbDev::RasterResult::kDeclined;
    }
    ++g_gpu.clears_done;
    return FbDev::RasterResult::kSubmitted;
}

} // namespace
} // namespace fb::bifrost

namespace fb {

void attach_mali_bifrost(abi::IoRing& ring, FbDev& display) {
    using namespace bifrost;
    for (uint32_t i = 0; i < 4u; ++i) {
        abi::PlatformDevInfo info{};
        abi::Sqe map = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&info),
                                     sizeof(info), abi::kDevMapPlatform, 152);
        map.aux[0] = i;
        map.aux[1] = abi::kPlatformMaliBifrost;
        const int32_t rc = usr::ring_call(ring, map);
        if (rc == abi::kErrNoEnt) return;
        if (rc != 0 || info.kind != abi::kPlatformMaliBifrost || info.mmio_size < 0x3000u) continue;

        g_gpu = MaliBifrost{};
        g_gpu.ring = &ring;
        g_gpu.mmio.base = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(info.mmio_va));

        const uint32_t gpu_id = g_gpu.rd32(kGpuId);
        const uint32_t arch_major = gpu_arch_major(gpu_id);
        const uint32_t arch_minor = gpu_arch_minor(gpu_id);
        const uint32_t arch_rev   = gpu_arch_rev(gpu_id);
        g_gpu.gpu_id = gpu_id;

        if (arch_major < 6u || gpu_id == 0xFFFFFFFFu) {
            usr::KlogLine(ring).s("[mali-bifrost] unexpected GPU_ID=0x").x(gpu_id, 8);
            return;
        }

        usr::KlogLine(ring).s("[mali-bifrost] found Bifrost GPU_ID=0x").x(gpu_id, 8)
            .s(" arch=").u(arch_major).s(".").u(arch_minor).s(".").u(arch_rev);

        if (!g_gpu.soft_reset()) {
            usr::KlogLine(ring).s("[mali-bifrost] soft reset timeout");
            return;
        }
        if (!g_gpu.power_on_cores()) {
            usr::KlogLine(ring).s("[mali-bifrost] core power-on failed");
            return;
        }

        if (!dma_alloc_pool(ring, kDmaPoolBytes, g_gpu.dma_pa, g_gpu.dma_va)) {
            usr::KlogLine(ring).s("[mali-bifrost] DMA pool alloc failed");
            return;
        }
        if (!g_gpu.init_mmu_as0(g_tables, display.fb_dma, display.vram_bytes)) {
            usr::KlogLine(ring).s("[mali-bifrost] MMU AS0 setup failed");
            return;
        }

        display.hw_info = "mali-g31-detected";
        if (g_gpu.verify_jm()) {
            g_gpu.ready = true;
            display.hw_info = "mali-g31-bifrost";
            display.hw_wait_idle = bifrost_wait_idle;
            display.pipe_raster_clear = bifrost_raster_clear;
            if (!display.hw_status) display.hw_status = bifrost_status;
            usr::KlogLine(ring).s("[mali-bifrost] JM+MMU verified, cores=").u(g_gpu.shader_cores)
                .s(" L2=").u(g_gpu.l2_bytes / 1024u).s("KiB");
        } else {
            usr::KlogLine(ring).s("[mali-bifrost] JM verification failed");
        }
        return;
    }
}

} // namespace fb
